/* rp23xx_core1.c - 启动 Core 1、让它能在擦 flash 时停下、并暴露它的心跳。
 *
 * ## 这一步只做"房子"，不搬"家具"
 *
 * 目标是把"Core 1 归裸机"这件事**先立住**：起来了、活着、能在擦 flash 时
 * 停、能被看见。SID 那套（sched.c / sid_hw.c）是下一步往上装的家具。
 * 所以这里的 Core 1 主循环只做一件事：数数 + 响应 park。
 *
 * 分开做的理由：这一层的失败模式全是"静默打死板子"（擦 flash 时取指
 * HardFault、栈盖掉 .time_critical、向量表跑进 NuttX 的分发），和 SID 的
 * 时序问题完全无关。混在一起出问题就分不清是谁的锅。
 *
 * ## 三个必须自己来的东西
 *
 * ### 1. launch 协议
 *
 * SDK 的 `multicore_launch_core1()` 会把栈放在 `.stack1` 段，而 NuttX 的
 * linker script 里那个段是空的、位置正是 SCRATCH_X —— 和 `.time_critical`
 * （flash 擦写期间唯一能跑的代码）撞在一起。所以这里**手写 launch**：
 * Core 1 上电后 ROM 会让它停在 SIO FIFO 上等三个字（顺序 0/0/1 握手），
 * 然后跳 sp。我们自己发这六个字，栈指到自己划的数组。
 *
 * ### 2. 向量表
 *
 * 继承 Core 0 的 VTOR 是错的：那张表里每个中断都进 NuttX 的 `arm_doirq`，
 * 而那套代码假设单核（`g_current_regs`、`this_cpu()` 在 Core 1 上会算出
 * 越界）。这里给 Core 1 一张自己的最小表，只有 IRQ 25（SIO FIFO）有入口，
 * 其余全部指向一个死循环 —— 宁可见到明确的 hang，也不要静默跑进别人的栈。
 *
 * ### 3. park（擦 flash）—— 全程必须在 RAM 里
 *
 * NuttX 的 `rp23xx_flash_mtd.c` 里，park 另一个核的代码在 `#ifdef CONFIG_SMP`
 * 里，我们 NCPUS=1 用不上。所以 flash 驱动改成调用本文件的两个弱符号。
 *
 * **这里的第一版是错的，错法很典型，记在这。** 第一版照 SDK 的思路用 SIO
 * FIFO 发消息 + FIFO 中断握手，代码全在 flash。结果：Core 0 擦一块 flash，
 * XIP 就关了（`flash_exit_xip()`），而 Core 1 那一刻正**从 flash 取指**执行
 * park 的等待循环 —— 下一条指令读回来是垃圾，HardFault，处理程序又在 flash，
 * 于是自己把自己锁死。接着 Core 0 每次 park 继续往 FIFO 推，Core 1 已经死了
 * 没人收，FIFO 深度 8 一满，`sio_fifo_push` 的自旋就永远转下去 ⇒ **整个板子
 * 卡死，必须断 VBUS 才能救**。现象是"写 xipfs 一下就死"，看着像文件系统，
 * 其实是 park 路径自己的问题。
 *
 * 现行做法（= SDK `multicore_lockout` 的原理，手写一份）：
 *
 *   - 不用中断，不用 FIFO，只用 RAM 里的两个标志 `g_park_req` / `g_park_ack`；
 *   - Core 1 主循环每轮看一眼标志，发现要 park 就跳进 `core1_park_spin()`，
 *     而**这个函数整段放在 `.time_critical`** —— NuttX 链接脚本把它放进 RAM
 *     （`memmap_default.ld` 里 `*(.time_critical*)` 在 `.data` 段），所以擦写
 *     期间它照样能取指；
 *   - `g_park_ack` 由 RAM 里的代码写，Core 0 看到 ack 就说明 Core 1 **已经进
 *     RAM 了**，此时才敢擦；两边都带超时，任何一边挂了都不会把另一边钉死。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/irq.h>
#include <nuttx/kmalloc.h>
#include <nuttx/fs/fs.h>

#include <arch/board/board.h>

#include "chip.h"
#include "hardware/rp23xx_memorymap.h"
#include "hardware/rp23xx_sio.h"
#include "hardware/rp23xx_psm.h"
#include "hardware/rp23xx_timer.h"

#include "rp23xx_core1.h"
#include "rp23xx_led.h"
#include "rp23xx_sched.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Core 1 的栈。放主 RAM 的 bss —— **不能放 SCRATCH_X**（那里是
 * .time_critical），也不能小：Core 1 起来之后要跑 sched.c 的自旋和
 * PIO 写，8 KB 是裸机那棵树实测够用的量（那边 PICO_CORE1_STACK_SIZE
 * 默认 4 KB，我们多留一倍，因为 NuttX 这边栈对齐/中断没有额外保护）。 */

#define CORE1_STACK_WORDS   (8 * 1024 / 4)

/* 心跳周期。不追求精度，只要"它还在动"。 */
#define CORE1_TICK_US       1000u

/* launch 握手的六个字（和 SDK 的 multicore_launch_core1_raw 一致）。 */
#define SEQPRI_LAUNCH       0
#define SEQ_ZERO            0
#define SEQ_ONE             1

/* park 的握手只是两个 RAM 里的字。**不再用 SIO FIFO 传 park 消息**：
 * FIFO 中断要从 flash 取指，而 park 的全部意义就是"擦写期间不许从 flash
 * 取指"。0xA5 只是让状态可读时一眼认出来，不是协议的一部分。 */

#define CORE1_PARK_ENTER    0xa5a50001u
#define CORE1_PARK_EXIT     0xa5a50002u

/* park 最多等多久。
 *
 * 不能只按"擦一页 flash 是毫秒级"来定，因为 Core 1 可能正处在一个**长
 * 服务**里：`sid_hw_ic_reset()` 的 IC# 脉冲是两个 50 ms 的等待，加起来
 * 100 ms。Core 0 恰好在这期间擦 flash，50 ms 会超时，然后它带着还在 flash
 * 里跑的 Core 1 去擦 —— 那就是 HardFault + 整板复位。
 *
 * 所以给它 200 ms：盖住 100 ms 脉冲还有一倍余量。正常情况下 ack 是微秒级，
 * 这个上限只在异常时才会碰到。 */

#define CORE1_PARK_TIMEOUT_US  (200 * 1000)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* 栈必须 8 字节对齐，且不能被优化掉。 */
static uint64_t g_core1_stack[CORE1_STACK_WORDS / 2]
  __attribute__((aligned(8), used));

/* Core 1 的向量表：16 个 ARMv8-M 异常入口 + 若干个外部中断。
 *
 * **唯一的例外是 timer1 的 alarm 0（IRQ 4）**，那是调度器的"远处唤醒"。
 * 其余全部 core1_fault：Core 1 不跑 NuttX，多出来的中断都是接线错误，
 * 应该立刻显形，而不是静默跑进别人的分发表。
 *
 * 那个 ISR 自己也在 flash 里，这没问题 —— 擦写期间 Core 1 已经 `cpsid i`
 * 了，中断投递不进来；等 XIP 回来、`cpsie i` 之后挂起的 alarm 才真正触发。
 * 前提是**进 park 一定先关中断**，见 core1_park_spin()。 */

extern void core1_entry(void);
extern void core1_fault(void);
extern void core1_timer1_isr(void);

#define CORE1_VECTORS  48

static void *const g_core1_vectors[CORE1_VECTORS]
  __attribute__((aligned(256), used)) =
{
  [0]  = (void *)0x20000000u,  /* 初始 MSP（launch 时会被覆盖） */
  [1]  = (void *)core1_entry,  /* Reset */
  [2]  = (void *)core1_fault,
  [3]  = (void *)core1_fault,
  [4]  = (void *)core1_fault,
  [5]  = (void *)core1_fault,
  [6]  = (void *)core1_fault,
  [7]  = (void *)core1_fault,
  [8]  = (void *)core1_fault,
  [9]  = (void *)core1_fault,
  [10] = (void *)core1_fault,
  [11] = (void *)core1_fault,
  [12] = (void *)core1_fault,
  [13] = (void *)core1_fault,
  [14] = (void *)core1_fault,
  [15] = (void *)core1_fault,
  /* IRQ 0 起：只放开 timer1 alarm 0（IRQ 4） */
  [16 + 4] = (void *)core1_timer1_isr,
};

volatile uint32_t g_core1_parks;
volatile uint32_t g_core1_state = CORE1_STATE_OFF;

/* 这两个**必须同时被两个核看到**，而且它们自己就在 RAM 里（.bss），
 * 擦写期间照样可读写。 */

static volatile uint32_t g_park_req;    /* Core 0 写，Core 1 看 */
static volatile uint32_t g_park_ack;    /* Core 1 写，Core 0 看 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* ---- SIO FIFO 的最小封装（不打 SDK） --------------------------------
 *
 * 现在只剩 launch 握手在用（Core 1 还没起来，flash 好着）。
 * **park 不走这里** —— 原因见文件头第 3 节。 */

static inline uint32_t sio_fifo_st(void)
{
  return getreg32(RP23XX_SIO_FIFO_ST);
}

static void sio_fifo_drain(void)
{
  putreg32(0, RP23XX_SIO_FIFO_ST);          /* 清 ROE/WOF */

  while (sio_fifo_st() & RP23XX_SIO_FIFO_ST_VLD)
    {
      (void)getreg32(RP23XX_SIO_FIFO_RD);
    }
}

static int sio_fifo_push(uint32_t word)
{
  while (!(sio_fifo_st() & RP23XX_SIO_FIFO_ST_RDY))
    {
      __asm__ volatile ("sev");
    }

  putreg32(word, RP23XX_SIO_FIFO_WR);
  __asm__ volatile ("sev");
  return 0;
}

static int sio_fifo_pop(uint32_t *word, uint32_t timeout_us)
{
  uint32_t t0 = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);  /* TIMERAWL */

  while (!(sio_fifo_st() & RP23XX_SIO_FIFO_ST_VLD))
    {
      if ((uint32_t)(getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET) - t0) > timeout_us)
        {
          return -ETIMEDOUT;
        }
    }

  *word = getreg32(RP23XX_SIO_FIFO_RD);
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* ---- Core 1 自己的代码 ---------------------------------------------- */

/* fault 取证。
 *
 * 没有调试器，唯一的观测手段就是 /dev/core1，所以 HardFault 不能只是"停下
 * 来"——必须留下**哪个异常、卡在哪条指令**。这三个数就够了：
 *
 *   ipsr  xPSR 的异常号：3=HardFault 4=MemManage 5=BusFault 6=UsageFault
 *         16+N=外部中断 N（比如 20 = IRQ4 = timer1 alarm）
 *   pc    出错的那条指令
 *   lr    谁调过来的（异常返回地址）
 *
 * 读异常帧必须用 naked——C 函数的序言会把栈指针挪开，r0-r3 也已经不是
 * 异常帧里的值了。naked 里只做"从 MSP 取三个字，交给 C"这一件事。 */

volatile uint32_t g_core1_fault_ipsr;
volatile uint32_t g_core1_fault_pc;
volatile uint32_t g_core1_fault_lr;

/* 必须 noinline + used：唯一的调用者在 naked 函数的汇编里，编译器看不见
 * 那个引用，会把它当死代码删掉，链接时就报 undefined reference。 */

static void core1_fault_report(uint32_t ipsr, uint32_t pc, uint32_t lr)
  __attribute__((noinline, used));

static void core1_fault_report(uint32_t ipsr, uint32_t pc, uint32_t lr)
{
  g_core1_fault_ipsr = ipsr & 0x1ffu;
  g_core1_fault_pc   = pc;
  g_core1_fault_lr   = lr;
  g_core1_state      = CORE1_STATE_PARKED;

  for (;;)
    {
      __asm__ volatile ("nop");
    }
}

void core1_fault(void) __attribute__((naked, used));
void core1_fault(void)
{
  __asm__ volatile
  (
    "mrs   r0, msp          \n"   /* 异常帧在 MSP 上（线程模式，无 FP 扩展栈） */
    "ldr   r1, [r0, #24]    \n"   /* stacked PC */
    "ldr   r2, [r0, #20]    \n"   /* stacked LR */
    "ldr   r3, [r0, #28]    \n"   /* xPSR */
    "mov   r0, r3            \n"  /* ipsr 作第一个参数 */
    "bl    core1_fault_report\n"
    "b     .                \n"
  );
}

/* park 自旋。**整段必须在 RAM 里**（`.time_critical` 被 NuttX 的链接脚本
 * 放进 `.data`，即 RAM），因为进到这里之后 flash 随时会被 Core 0 关掉 XIP。
 *
 * 里面只碰 RAM 里的两个标志，不打印、不调用任何函数 —— 反汇编确认过：
 * 编译出来在 0x20000000，`ldr` 的常量池也在同一段里。 */

bool core1_park_requested(void)
{
  return g_park_req == CORE1_PARK_ENTER;
}

void core1_park_poll(void)
  __attribute__((noinline, used, section(".time_critical.core1_park_poll")));

void core1_park_poll(void)
{
  /* **先关本核中断，再 ACK。**
   *
   * 第 1 步之后 Core 1 上有 timer1 的 alarm 中断，它的入口在 flash。park
   * 期间 XIP 是关的，这时候来一个中断就是从 flash 取指 ⇒ HardFault，而
   * HardFault 处理程序也在 flash ⇒ 和当初 FIFO 那个坑一模一样。
   *
   * `cpsid i` 本身是一条寄存器写，在 RAM 里执行没问题。退出时再 `cpsie i`，
   * 那时 Core 0 已经擦完、XIP 回来了，任何挂起的中断安全触发。 */

  __asm__ volatile ("cpsid i" ::: "memory");

  g_core1_parks++;
  __asm__ volatile ("dmb" ::: "memory");
  g_park_ack = CORE1_PARK_ENTER;   /* "我已经在 RAM 里了，你可以擦" */

  /* 等 Core 0 放人。**不能用 wfe**：wfe 醒来要靠事件，而 ev 的代码如果
   * 在 flash 里就没有人给我们事件；用一个纯自旋的读，任何时刻都能醒来。 */

  while (g_park_req == CORE1_PARK_ENTER)
    {
    }

  __asm__ volatile ("dmb" ::: "memory");
  g_park_ack = CORE1_PARK_EXIT;

  __asm__ volatile ("cpsie i" ::: "memory");
}

void core1_entry(void)
{
  /* 第 0 步这里是"数数 + 响应 park"的自旋循环。第 1 步把数数换成了
   * sched_run()：Core 1 现在有自己的总定时器，park 的响应散在它的
   * 自旋/睡眠路径里（见 rp23xx_sched.c 文件头第二节）。
   *
   * **g_core1_ticks 的语义随之改变**：以前是"1 ms 心跳次数"，现在是
   * "alarm 唤醒次数"。空闲时调度器按 20 ms 上限睡，所以空闲读数约 50/s，
   * 播放密集时更高。它仍然是"核还活着"的证据，只是不再标定成 1 ms。 */

  g_core1_state = CORE1_STATE_RUNNING;

  sched_run();                      /* 永不返回 */
}

/* ---- 启动 ------------------------------------------------------------ */

int rp23xx_core1_start(void)
{
  uint32_t sp = (uint32_t)((uintptr_t)g_core1_stack +
                           sizeof(g_core1_stack));
  uint32_t entry = (uint32_t)((uintptr_t)core1_entry);
  uint32_t vtor = (uint32_t)((uintptr_t)g_core1_vectors);
  uint32_t msg[6];
  int i;

  if (g_core1_state != CORE1_STATE_OFF)
    {
      return OK;                      /* 已经起来了 */
    }

  /* 复位 Core 1（PSM），让它停在 ROM 的 FIFO 等待点。 */

  setbits_reg32(RP23XX_PSM_PROC1, RP23XX_PSM_FRCE_OFF);
  while (!(getreg32(RP23XX_PSM_FRCE_OFF) & RP23XX_PSM_PROC1))
    {
    }

  clrbits_reg32(RP23XX_PSM_PROC1, RP23XX_PSM_FRCE_OFF);

  /* 六个字：0, 0, 1, VTOR, SP, PC —— ROM 逐字回显，对不上就重来。 */

  msg[0] = SEQ_ZERO;
  msg[1] = SEQ_ZERO;
  msg[2] = SEQ_ONE;
  msg[3] = vtor;
  msg[4] = sp;
  msg[5] = entry;

  for (i = 0; i < 6; )
    {
      uint32_t echo;

      if (i == 0 || msg[i] == SEQ_ZERO)
        {
          sio_fifo_drain();
        }

      sio_fifo_push(msg[i]);

      if (sio_fifo_pop(&echo, 100000u) < 0 || echo != msg[i])
        {
          i = 0;                        /* 序列错，从头再来 */
          continue;
        }

      i++;
    }

  /* 等 Core 1 真的开始跑（它自己会把 state 置 RUNNING）。
   * 3 秒都不报，说明跳过去的代码有问题 —— 返回错误而不是假装成功。 */

  {
    uint32_t t0 = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);

    while (g_core1_state != CORE1_STATE_RUNNING)
      {
        if ((uint32_t)(getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET) - t0) > 3000000u)
          {
            _err("ERROR: Core 1 did not report RUNNING\n");
            return -ETIMEDOUT;
          }
      }
  }

  _info("Core 1 running, stack at %08lx, vectors at %08lx\n",
        (unsigned long)sp, (unsigned long)vtor);
  return OK;
}

/* ---- flash 擦写的 park / unpark -------------------------------------- */

void board_flash_park_core1(void)
{
  uint32_t t0;

  if (g_core1_state != CORE1_STATE_RUNNING)
    {
      return;                          /* 没起来，没什么可停 */
    }

  g_park_ack = 0;
  g_park_req = CORE1_PARK_ENTER;
  __asm__ volatile ("dmb" ::: "memory");

  /* **顺带 sev。** Core 1 可能正睡在 `wfe` 里（空闲时调度器按 20 ms 上限
   * 睡），不把它叫醒的话 park 请求要等到那个 alarm 到期才被看见。事件
   * 寄存器是粘性的，所以即使 sev 落在"检查完标志、还没进 wfe"之间也不会丢。 */

  __asm__ volatile ("sev" ::: "memory");

  /* 等 Core 1 报到。它报到的那个写**发生在 RAM 里的函数里**，所以"看到
   * ack"就等于"Core 1 已经从 flash 搬到 RAM 了"，此后擦 flash 不会打断它。
   * 这是整个 handshake 唯一需要保证的事。 */

  t0 = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);

  while (g_park_ack != CORE1_PARK_ENTER)
    {
      if ((uint32_t)(getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET) - t0) >
          CORE1_PARK_TIMEOUT_US)
        {
          /* 超时说明 Core 1 已经不在了（崩了或还没进主循环）。这时候
           * 只能放弃 park、继续擦 —— 继续擦确实有风险，但不擦就是整块
           * 文件系统永远写不动。错误留给日志，别把板子钉在这里。 */

          _err("ERROR: Core 1 park timed out; flash op goes ahead anyway\n");
          g_park_req = 0;
          __asm__ volatile ("dmb" ::: "memory");
          return;
        }
    }

  __asm__ volatile ("dmb" ::: "memory");
}

void board_flash_unpark_core1(void)
{
  uint32_t t0;

  if (g_core1_state != CORE1_STATE_RUNNING)
    {
      return;
    }

  if (g_park_req != CORE1_PARK_ENTER)
    {
      return;                          /* 本来就没停 */
    }

  g_park_req = 0;
  __asm__ volatile ("dmb" ::: "memory");

  /* 等它回 EXIT，这样 unpark 返回时 Core 1 一定已经离开 park 循环。
   * 不等也"能跑"，但下一次 park 就会撞上一个还没爬起来的核 —— 那种
   * 竞态只在连续两次擦写时出现，事后极难查。 */

  t0 = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);

  while (g_park_ack != CORE1_PARK_EXIT)
    {
      if ((uint32_t)(getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET) - t0) >
          CORE1_PARK_TIMEOUT_US)
        {
          _err("ERROR: Core 1 unpark timed out\n");
          return;
        }
    }

  __asm__ volatile ("dmb" ::: "memory");
}

/* ---- /dev/core1 ------------------------------------------------------ */

static ssize_t core1_read(FAR struct file *filep, FAR char *buffer,
                          size_t buflen)
{
  char line[112];
  int n;

  /* **必须尊重文件位置，否则 cat 读不到 EOF。**
   *
   * 第一版不看 filep->f_pos，`cat /dev/core1` 就永远一行接一行地印同一句
   * 话，直到按 Ctrl-C —— 在 NSH 上它会把控制台占死，后面的命令一个都进
   * 不来（实测就是被这个卡住的）。
   *
   * 现在第一次 read 给整行，之后再 read 返回 0（EOF）。要看新值就重新
   * cat 一次。 */

  if (filep->f_pos > 0)
    {
      return 0;
    }

  n = snprintf(line, sizeof(line),
               "state=%s ticks=%lu parks=%lu fault=%lu/%08lx/%08lx\n",
               g_core1_state == CORE1_STATE_RUNNING ? "RUNNING" :
               g_core1_state == CORE1_STATE_PARKED  ? "PARKED"  : "OFF",
               (unsigned long)g_core1_ticks,
               (unsigned long)g_core1_parks,
               (unsigned long)g_core1_fault_ipsr,
               (unsigned long)g_core1_fault_pc,
               (unsigned long)g_core1_fault_lr);

  if (n > (int)buflen)
    {
      n = (int)buflen;
    }

  memcpy(buffer, line, (size_t)n);
  filep->f_pos += n;
  return n;
}

static const struct file_operations g_core1_fops =
{
  .open  = NULL,
  .close = NULL,
  .read  = core1_read,
};

int rp23xx_core1_register(void)
{
  return register_driver("/dev/core1", &g_core1_fops, 0444, NULL);
}
