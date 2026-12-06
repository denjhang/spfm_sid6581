/* rp23xx_blackbox.c - 崩溃黑匣子（统一走 /mnt/xipfs，不分区）
 *
 * ## 为什么需要它
 *
 * 看门狗咬下去的那一刻，软件**收不到任何通知**：它是硬件复位，没有回调、
 * 没有 panic notifier、串口也来不及打一行。所以黑匣子不能是"崩溃时写"，
 * 只能是**"平时滚着记，复位后落地"**。
 *
 * 另外 `CHIP_RESET` 在这块板子上完全没用（`docs/NuttX_整机重启排查.md` §2.3
 * 实测：上电 / 软复位 / 看门狗复位一律读成 0x00010000 = POR），所以"死因"
 * 只能靠我们自己留下的心跳。
 *
 * ## 两个介质，各有各的不可替代性
 *
 *   POWMAN_SCRATCH0..7（硬件寄存器，0x401000b0）
 *     跨三种复位全部保留（§2.4 实测）。运行时每 500 ms 滚一次，零磨损。
 *     它存在的理由恰恰是：**如果坏的就是文件系统本身，文件也会一起没。**
 *     所以"最后一句话"必须放在这里，不能放在 xipfs。
 *
 *   /mnt/xipfs/BBOX（现有卷里的一个普通文件）
 *     完整记录，能 `cat`、能 `put` 回 PC。**不新建分区、不新建挂载点**。
 *
 * 两者不是分区关系：SCRATCH 是 32 字节的状态寄存器，BBOX 是一个文件。
 * 存储还是统一在 xipfs 里，没动它一根毫毛。
 *
 * ## SCRATCH 的 8 个字怎么分
 *
 *   S0 0xb0  magic | 本固件第一次跑时写 0x42425831 ("BBX1")
 *   S1 0xb4  boot 计数（每启动 +1）
 *   S2 0xb8  usbguard 心跳（500 ms +1）        —— Core 0 的调度还活着吗
 *   S3 0xbc  usbguard flags（枚举/spawn/运行）
 *   S4 0xc0  Core 1 的调度回合数               —— 定时核还活着吗
 *   S5 0xc4  Core 1 进过几次 park              —— 是不是在擦 flash
 *   S6 0xc8  Core 1 的 fault pc                —— 出事时的指令地址
 *   S7 0xcc  干净关机标记（BB_CLEAN）           —— 正常 reboot 前由 board_reset 置位
 *
 * 判读：
 *
 *   S2 冻住、S4 还在涨  -> Core 0 被饿死（看门狗咬的就是它）
 *   S2 在涨、S4 冻住    -> Core 1 出事，但狗是 Core 0 喂的，不会复位它
 *                          ⇒ 那就不是软件复位，去查电源/接触（CHIP_RESET BOR）
 *   两个都在涨还响两声 -> 同上的硬件原因，BBOX 里会记下来
 *
 * ## BBOX 的账怎么算（这是"会不会占满 flash"的答案）
 *
 * **固定一个文件，固定上限 2048 行，环形覆盖最老的。**
 *
 *   - 只有确实跑过一整轮（SCRATCH 里有 magic）才写，**正常冷启动一条不写**；
 *   - 一个文件、一个路径、一个挂载点，**没有第二套管理**；
 *   - 2048 行 × 约 64 字节 ≈ 128 KB，占 15.5 MB 卷的 0.8%；
 *   - 最坏情况每分钟崩一次 = 1440 行/天，2048 条 **够 1.4 天**；
 *     现实里每小时崩一次，够 85 天。
 *
 * 磨损：xipfs 是写一次不可改，所以每次落地是 unlink + create + 整文件重写
 * （约 128 KB / 4 KB 块 = 32 块）。最坏 1440 次/天 × 32 块 ÷ 32 个扇区
 * ≈ 1440 次/扇区/天。BY25Q128AS 标称 10 万次 ⇒ **连崩 69 天**用完。
 * 这是极端值；正常速率下是几十年量级。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <debug.h>

#include "rp23xx_blackbox.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BB_POWMAN     0x40100000u
#define BB_SCR(n)     (BB_POWMAN + 0xb0u + 4u * (n))

#define BB_MAGIC      0x42425831u     /* "BBX1" */
#define BB_CLEAN      0x434c4e31u     /* "CLN1"，正常关机时写进 S7 */

#define BB_PATH       "/mnt/xipfs/BBOX"
#define BB_TMP        "/mnt/xipfs/BBOXT"

/* 记录行上限。超过就从最老的开始丢。2048 条 = 最坏 1.4 天。 */

#define BB_MAX_REC    2048
#define BB_LINE_MAX   127

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* 上一次运行留下的现场，在 rp23xx_blackbox_boot() 里读出来。 */

static uint32_t g_prev_boot;
static uint32_t g_prev_ug_hb;
static uint32_t g_prev_ug_flags;
static uint32_t g_prev_c1_ticks;
static uint32_t g_prev_c1_parks;
static uint32_t g_prev_c1_pc;

static uint32_t g_boot_no;

/* 待落地的记录。BBOX 在挂载之后才可写，所以这里先存着。 */

static bool     g_pending;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static inline void bb_wr(int n, uint32_t v)
{
  *(volatile uint32_t *)BB_SCR(n) = v;
}

static inline uint32_t bb_rd(int n)
{
  return *(volatile uint32_t *)BB_SCR(n);
}

/* 把现有 BBOX 抄进新的 BBOX，并追加这一行。
 *
 * **流式，不在 RAM 里存整份历史。** 第一版把整个文件读进一个 256 KB 的
 * static 缓冲，那在 512 KB 的板上是灾难。现在是两遍扫描：
 *
 *   第一遍  数行数（512 字节一块，只看见 '\n' 就 ++）
 *   第二遍  从"第 (行数 - 上限 + 1) 行"开始逐块抄到新文件，最后补一行
 *
 * 全程只有一个 512 字节的块缓冲，和一行记录。
 *
 * 为什么要 unlink 重建而不是改名：xipfs 是**写一次不可改**的（见
 * fs/xipfs/Kconfig），已存在的文件既不能追加也不能替换。
 *
 * 读不进来（首次启动、文件损坏）就当空的，从头开始 —— 黑匣子本身不能
 * 成为新的故障点。 */

#define BB_CHUNK 512

static void bb_flush(void)
{
  char line[BB_LINE_MAX + 1];
  char chunk[BB_CHUNK];
  int src = -1;
  int dst;
  int lines = 0;
  int drop;
  int seen = 0;
  ssize_t n;

  /* ---- 第一遍：数行 ---- */

  src = open(BB_PATH, O_RDONLY);
  if (src >= 0)
    {
      while ((n = read(src, chunk, sizeof(chunk))) > 0)
        {
          ssize_t i;

          for (i = 0; i < n; i++)
            {
              if (chunk[i] == '\n')
                {
                  lines++;
                }
            }
        }

      if (lseek(src, 0, SEEK_SET) < 0)
        {
          close(src);
          src = -1;
        }
    }

  /* ---- 打开新文件 ---- */

  unlink(BB_PATH);
  dst = open(BB_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (dst < 0)
    {
      _err("blackbox: open %s: %d\n", BB_PATH, errno);

      if (src >= 0)
        {
          close(src);
        }

      return;
    }

  /* ---- 第二遍：把还留得下的旧行抄过去 ---- */

  drop = (lines > BB_MAX_REC - 1) ? (lines - (BB_MAX_REC - 1)) : 0;

  if (src >= 0 && drop < lines)
    {
      while ((n = read(src, chunk, sizeof(chunk))) > 0)
        {
          ssize_t i;
          ssize_t start = 0;

          for (i = 0; i < n; i++)
            {
              if (chunk[i] == '\n' && seen < drop)
                {
                  seen++;
                  start = i + 1;
                }
            }

          if (start < n)
            {
              ssize_t w = n - start;

              if (write(dst, chunk + start, w) != w)
                {
                  _err("blackbox: short write of history\n");
                  break;
                }
            }
        }
    }

  if (src >= 0)
    {
      close(src);
    }

  /* ---- 这一行就是"上一次运行死在哪" ---- */

  snprintf(line, sizeof(line),
           "b=%lu c1=%lu p=%lu pc=%08lx ug=%lu f=%lx\n",
           (unsigned long)g_prev_boot,
           (unsigned long)g_prev_c1_ticks,
           (unsigned long)g_prev_c1_parks,
           (unsigned long)g_prev_c1_pc,
           (unsigned long)g_prev_ug_hb,
           (unsigned long)g_prev_ug_flags);

  if (write(dst, line, strlen(line)) != (ssize_t)strlen(line))
    {
      _err("blackbox: short write of record\n");
    }

  close(dst);

  finfo("blackbox: recorded boot %lu\n", (unsigned long)g_prev_boot);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* 开机**第一件事**，必须排在 usbguard 写 SCRATCH 之前。
 *
 * 不这么做的话，旧现场会在 500 ms 内被新心跳覆盖 —— 这正是现在"响了
 * 两声却查不出是谁"的原因。 */

void rp23xx_blackbox_boot(void)
{
  uint32_t magic = bb_rd(0);

  if (magic == BB_MAGIC)
    {
      g_prev_boot     = bb_rd(1);
      g_prev_ug_hb    = bb_rd(2);
      g_prev_ug_flags = bb_rd(3);
      g_prev_c1_ticks = bb_rd(4);
      g_prev_c1_parks = bb_rd(5);
      g_prev_c1_pc    = bb_rd(6);

      g_boot_no = g_prev_boot + 1;

      /* **只有"上一次没干净关机"才值得记一行。**
       *
       * 干净关机 = 有人正常 `reboot` 或 `poweroff`，S7 里有 BB_CLEAN。
       * 那种情况什么都不用写 —— 这是"正常跑一天不动 flash"的那道闸。
       *
       * 反之 S7 不是 BB_CLEAN，就说明上一次是被看门狗/掉电/崩溃打断的，
       * 那个现场才要落盘。 */

      g_pending = (bb_rd(7) != BB_CLEAN);
    }
  else
    {
      g_boot_no    = 1;
      g_pending    = false;
    }

  /* 立刻占住 S0/S1，并把自己这一轮的心跳清零。S2 起由各自的持有者写。 */

  bb_wr(0, BB_MAGIC);
  bb_wr(1, g_boot_no);
  bb_wr(2, 0);
  bb_wr(3, 0);
  bb_wr(4, 0);
  bb_wr(5, 0);
  bb_wr(6, 0);
  bb_wr(7, 0);          /* 清掉旧的"干净"标记：这一轮还没干净结束 */
}

/* 正常关机前调用，让下一次启动知道"别记这一条"。 */

void rp23xx_blackbox_mark_clean(void)
{
  bb_wr(7, BB_CLEAN);
}

/* xipfs 挂好之后调用。没有上一次的现场就什么都不做 —— 正常冷启动
 * 一个字节都不写，这是"不会占满 flash"的第一道闸。 */

void rp23xx_blackbox_after_mount(void)
{
  if (!g_pending)
    {
      return;
    }

  g_pending = false;
  bb_flush();
}

/* 各线程往 SCRATCH 里滚心跳。都是单条 store，不阻塞、不碰 flash。 */

void rp23xx_blackbox_ug_beat(uint32_t hb, uint32_t flags)
{
  bb_wr(2, hb);
  bb_wr(3, flags);
}

void rp23xx_blackbox_core1_beat(uint32_t ticks, uint32_t parks)
{
  bb_wr(4, ticks);
  bb_wr(5, parks);
}

void rp23xx_blackbox_core1_fault(uint32_t pc)
{
  bb_wr(6, pc);
}

uint32_t rp23xx_blackbox_boot_no(void)
{
  return g_boot_no;
}
