/* mirror_shm.h - 投屏用的共享内存（板端内核 + ELF app + getreport 三方共用）
 *
 * ## 为什么是共享内存而不是设备文件
 *
 * `rpfm_getreport()` 跑在 **EP0 SETUP 中断**里（见 drivers/usbdev/hiddev.h
 * 的注释："getreport() runs in the same context"），中断里不能 open/read，
 * 不能拿睡眠锁。所以 HID 上行这一侧只能读内存，不能走 VFS。
 *
 * ## 三方怎么拿到这块内存
 *
 *   oled_ui (ELF)  ──open("/dev/mirrorshm") + ioctl(GETBUF)──┐
 *   mirror   (ELF) ──open("/dev/mirrorshm") + ioctl(GETBUF)──┼─→ 同一块
 *   rpfm_getreport ──mirror_shm_get()（内核态直接调）────────┘
 *
 * `CONFIG_BUILD_FLAT=y`，所有 ELF 和内核共用一个地址空间，所以 ioctl 返回的
 * 指针在 app 里可以直接解引用。**不需要固定地址，也不需要改 g_mod_symtab。**
 *
 * ## 谁写谁读
 *
 *   oled_ui    写 frame[] + frame_seq（每帧一次，2048 字节 memcpy）
 *   mirror.elf 读 frame[]，把 chunk 塞进 ring[]
 *   getreport  从 ring[] 弹一个给主机
 *
 * mirror.elf 不跑的时候 ring 空着，getreport 就什么都不给 —— 这就是"关了"。
 */
#ifndef MIRROR_SHM_H
#define MIRROR_SHM_H

#include <stdint.h>

/* **这个头两份编译器都要能吃**：板子上是 NuttX 的 arm-none-eabi-gcc，
 * PC 模拟器是 MinGW 的 gcc。所以 NuttX 专有的东西（sys/ioctl.h、FAR、
 * _IOC）都加守卫，缺了就补一个等价定义。
 *
 * 模拟器要这个头的原因是：**结构体只能有一份定义**。复制一份到
 * simimgui/ 下就变成两份实现，字段一改就分叉 —— 那正是这个项目反复
 * 踩的坑（oled_ui.c 是直接编板上原文件，结构体也必须同理）。 */
#if defined(__NuttX__)
#  include <nuttx/config.h>
#  include <sys/ioctl.h>
#endif

#ifndef FAR
#  define FAR
#endif

#define MSHM_MAGIC      0x4D53484Du     /* "MSHM" */
#define MSHM_VERSION    10              /* 10 = tune_digi / tune_digi_rate（digi 类型） */

#define MSHM_FRAME_BYTES  2048          /* 128 x 16 页 */
#define MSHM_PAYLOAD_MAX  44            /* 上行报告 20..63 */
#define MSHM_RING_SLOTS   256           /* 环形深度：256 个 chunk ≈ 4.7 帧 */
#define MSHM_KEY_SLOTS    32            /* 按键环：16 深度就够，取整好算 */
#define MSHM_NAV_SLOTS    16            /* 板 → 主机：旋钮/按键意图 */
#define MSHM_SID_REGS     32            /* $D400..$D41F 影子寄存器（每芯片） */
#define MSHM_SID_CHIPS     10           /* 最多几块 SID。取值跟 WebSid（base.h:51
                                         * MAX_SIDS 10）和 JSIDPlay2（默认
                                         * jsidplay2.pla.max_sids=10）一致。
                                         * 实测 Nutcracker_10SID 就是 10 块、
                                         * The_Tuneful_Eight_8SID 是 8 块
                                         * （`nSidFlags` 从 **0x7A** 起读，
                                         * 从 124 起会各少一块）。
                                         * 注意 SPFM 总线只有 4 根片选，
                                         * 硬件上限 4；这里是屏幕显示上限。 */
#define MSHM_TITLE_MAX    40
#define MSHM_DIR_MAX      40
#define MSHM_SUB_SLOTS    16            /* 子曲名列表最多 16 条 */
#define MSHM_FILE_SLOTS   64            /* 文件列表最多 64 首（目录里扫出来的） */
#define MSHM_SUB_NAME     64            /* 每条名字缓存上限（HVSC 最长 81 字符，
                                         * 截到这个长度还能留出滚动空间） */

/* ---- 板 → 主机：播放器页上的旋钮/按键意图 ----
 *
 * 板上没有 SD 卡，曲库在 PC 上。所以"旋钮切子曲 / 按住 SW 再转切文件"
 * 最终必须变成一条回给上位机的命令。走这条环而不是 EP0：中断 IN 每
 * 1 ms 就有一份报告，rpfm_sid 已经在读它的报文头（取队列水位），顺手
 * 多读这两个 index 是零额外开销。
 */
#define MSHM_NAV_SUBSONG  1             /* 参数 = ±1 */
#define MSHM_NAV_FILE     2             /* 参数 = ±1 */
#define MSHM_NAV_PLAY     3             /* 参数 = 子曲下标（0 基）：SW 确认选中项 */
#define MSHM_NAV_FILE_AT  4             /* 参数 = 文件下标（0 基）：文件列表里 SW 确认 */

/* 主机 -> 板端 ui_req 的取值 */
#define MSHM_UI_REQ_PLAYER 1            /* 按操作逻辑走到播放器页 */

/* 环里存的是**已经拼好的 payload**（6 字节 chunk 头 + 数据），
 * getreport 只做 memcpy，不认识协议。这样协议改动只影响 mirror.elf。 */
struct mshm_chunk_s
{
  uint8_t len;                          /* payload 有效字节数 1..44 */
  uint8_t payload[MSHM_PAYLOAD_MAX];
};

struct mshm_s
{
  /* ---- 身份（驱动初始化时写一次）---- */
  uint32_t magic;
  uint32_t version;
  uint32_t reserved0;

  /* ---- oled_ui 写，任何人读 ---- */
  volatile uint32_t frame_seq;          /* 每写一帧 +1 */
  volatile uint8_t  rot;                /* 当前旋转角 */
  volatile uint8_t  display_on;
  uint16_t          reserved1;
  uint8_t           frame[MSHM_FRAME_BYTES];

  /* ---- 生产者 / 消费者统计（调试用）---- */
  volatile uint32_t frames_in;          /* oled_ui 写了几帧 */
  volatile uint32_t chunks_out;         /* getreport 弹了几个 */

  /* ---- mirror.elf 写，getreport 读：chunk 环 ---- */
  volatile uint32_t ring_head;          /* 生产者：mirror.elf */
  volatile uint32_t ring_tail;          /* 消费者：getreport */
  struct mshm_chunk_s ring[MSHM_RING_SLOTS];

  /* ---- mirror.elf 自己的状态 ---- */
  volatile uint32_t consumer_run;       /* 1 = mirror.elf 在跑 */
  volatile uint32_t consumer_drops;     /* 环满丢弃的 chunk 数 */
  volatile uint32_t chunk_seq;          /* 生产者写，getreport 读：chunk 序号 */
  volatile uint32_t frame_seq_cur;      /* 当前正在发的是哪一帧 */

  /* ---- 主机 → 板端按键（遥控）----
   *
   * 方向和投屏相反：主机的 SET_REPORT 落进 **EP0 中断**（rxreport），
   * 中断里不能读 GPIO、不能睡眠，所以只能把事件字节塞进这个环；
   * oled_ui 的主循环每轮抽干它，走**和本地编码器完全一样**的那条路
   * （lm_ui_post），所以遥控不是第二套 UI 逻辑，只是换了个按键来源。
   *
   * 一个字节编一个事件：低 4 位 key（0 PREV / 1 NEXT / 2 OK / 3 BACK），
   * 高 4 位 kind（0 PRESS / 1 LONG）。和 lm_input.h 的枚举顺序一致。
   */
  volatile uint32_t key_head;           /* 生产者：rxreport（中断） */
  volatile uint32_t key_tail;           /* 消费者：oled_ui */
  uint8_t           keys[MSHM_KEY_SLOTS];
  volatile uint32_t keys_in;            /* 累计收到（调试） */
  volatile uint32_t keys_drops;         /* 环满丢弃 */

  /* ---- 主机 → 板端 SW 电平（遥控的“按住”状态）----
   *
   * **为什么不能只发离散事件。** LUMEN 的 SW 是**有状态**的：
   *   - lm_keys_hold() 用 keys.stable 这个**电平**算按住进度；
   *   - lm_keys_scan() 靠电平降沿判 OK / BACK，靠电平持续时长判回主页；
   *   - 页面底部那条进度条（lm_ui.c render() 里的 lm_hold_progress）
   *     就是按这个进度画的。
   * 而物理按键是 port_keys() **每帧返回一个电平掩码**。
   *
   * 遥控原来只推“按下 / 松开”两个离散事件，板上因此从来没有“正在按住”
   * 这个状态：进度条恒为 0，三档判定也只能由主机按阈值猜 —— 用户看到的
   * 就是“长按看不见动画条、按键特别不稳定”。
   *
   * 所以主机把 SW 的当前电平也写在这里，板子每帧把它和物理按键 OR 起来
   * 交给 LUMEN。遥控 SW 和真按键走的是**同一条**状态机，不是近似。
   *
   * 语义：1 = 按下（等价物理键闭合），0 = 松开。
   */
  volatile uint32_t sw_level;
  volatile uint32_t sw_seq;             /* 每变一次 +1，便于看出抖动 */

  /* ---- 主机 → 板端：播放信息（播放器下发，oled_ui 读）----
   *
   * **全部走共享内存，不走 EP0。** EP0 有已知缺陷（累计 4.5k~26k 次控制
   * 传输后丢完成中断），播放器每帧发一次 SET_REPORT 会直接把它推过阈值。
   * 这几项是低频的（开播一次 + 每 10 s 校时），但同样不该占 EP0 配额。
   *
   * 写入方是 rpfm_rxreport()（EP0 中断上下文），所以只做 memcpy，
   * 最后 info_seq++ 表示"这一批字段是完整的"。
   */
  volatile uint32_t info_seq;           /* 每更新一次 +1 */
  volatile uint32_t unix_time;          /* UTC 秒；0 = 还没收到过 */
  volatile int32_t  tz_off_min;         /* 时区偏移（分钟），东八区 = 480 */
  char              title[MSHM_TITLE_MAX];   /* 曲名，UTF-8，NUL 结尾 */
  char              dirname[MSHM_DIR_MAX];   /* 目录名，UTF-8，NUL 结尾 */
  /* 序号：主机知道自己在播第几首/第几子曲，板上只负责显示。1 基。 */
  volatile uint16_t subsong_cur, subsong_n;
  volatile uint16_t file_cur,    file_n;
  /* 这首已经放了多少秒（进度条用）。0..300，到 300 主机就换曲。 */
  volatile uint16_t elapsed_s;
  volatile uint16_t len_s;              /* 这首的目标时长，现在恒 300 */

  /* ---- 文件本身的属性（播放器页顶部那一行）----
   *
   * 原来那一行显示的是目录名（"sid/games"），信息量为零 —— 用户点名要
   * 换成"型号 / 格式 / 中断源"三件真正有意义的事。
   *
   *   model  0 = MOS6581，1 = MOS8580，-1 = 文件头没写
   *   format 0 = PSID，1 = RSID，-1 = 其它
   *   speed  0 = VBI（垂直回扫，50/60 Hz），1 = CIA 定时器
   */
  volatile int8_t   tune_format;
  volatile int8_t   tune_speed;

  /* digi 类型（WebSid 的 DigiDetector 分类，主机写、板端读）
   *
   * 用户 2026-12-12："FM digi 在那个中断类型后面要有标注 digi 类型，
   * 用 FM digi 还是普通的 D418 digi。这个好像 WebSid 有明确区分这两类，
   * 一共有几个数字类型都可以做清楚。"
   *
   * WebSid 分五类（digi.cpp 的 _typeDesc 表）：
   *
   *   0 NONE   没有 digi
   *   1 D418   经典 4 位 $D418 音量调制
   *   2 M418   Mahoney 的 6~7 位 $D418（比 4 位干净）
   *   3 FM     8 位频率调制（Vicious SID 2、LMan Vortex…）
   *   4 PWM    老的脉冲宽度调制
   *   5 PWMT   测试位 PWM（上游非 DEBUG 版也显示成 PWM）
   *
   * **-1 = 未知**（还没开播，或者当前核心不是 WebSid —— 这是
   * libsidplayfp/reSIDfp 的已知短板：它不做 FM/PWM 重建，这类曲子
   * 在它那里会退化成噪声）。
   *
   * 写入顺序照旧：先写值，最后 info_seq++。 */
  volatile int8_t   tune_digi;
  volatile uint16_t tune_digi_rate;     /* digi 采样率 Hz；0 = 未知 */

  /* ---- 子曲名列表（主机写，板端读）----
   *
   * HVSC 的 STIL.txt 里有子曲名，
   * Songlengths.md5 里有子曲时长。不是每首
   * 都有——没有就 sub_n = 0，页面不画列表。
   *
   * 写入顺序：先写文本，再写 sub_n，最后 sub_seq++。
   * 读方只看 sub_seq，所以不会读到半截的名字。
   */
  volatile uint32_t sub_seq;            /* 每更新一次 +1 */
  volatile uint8_t  sub_n;              /* 有几条（0 = 没有子曲名资料） */
  char              sub_name[MSHM_SUB_SLOTS][MSHM_SUB_NAME];
  volatile uint16_t sub_len_s[MSHM_SUB_SLOTS];   /* 0 = 时长未知 */

  /* ---- 文件列表（和子曲列表同一套 UI，长按 SW 切换）----
   *
   * 用户要求"长按 SW 0.5~1 s 把子曲列表切成文件列表"。文件列表没有时长，
   * 只有文件名（去掉 .sid 后缀）。
   *
   * 同样：先写文本，再写 file_n，最后 file_seq++。
   */
  volatile uint32_t file_seq;
  volatile uint8_t  file_list_n;
  char              file_name[MSHM_FILE_SLOTS][MSHM_SUB_NAME];

  /* ---- 板端 SID 影子寄存器（rpfm_rxreport 顺手写，oled_ui 读）----
   *
   * 每一次 $D400-$D41F 的写都经过 rxreport，所以维护这份影子是免费的
   * （一次 store）。oled_ui 用它画 88 键钢琴和 $D418 音量条，**不需要
   * 在板上重跑一遍 SID**。
   *
   * **按芯片分组**：0 = 主芯片（$D400），1..3 = 第 2..4 块。
   * 原来只有一份 32 字节，多芯片曲子（PSID v3/v4 的 2SID/3SID）里
   * 第 2、3 块的寄存器会被主芯片的覆盖掉 —— 钢琴上看不到它们的音高。
   *
   * 板端把片选号直接当组号用（本板 `cs_select()` 恒 0，多片时才分流，
   * 见 docs/ 的"片选是常量"）。
   */
  volatile uint8_t  sid_reg[MSHM_SID_CHIPS][MSHM_SID_REGS];
  volatile uint32_t sid_reg_seq;        /* 每写一次 +1，便于判"这帧有没有变" */

  /* ---- 本曲用到几块 SID（主机写，界面读）----
   *
   * 0 = 未知/单芯片（显示成 1x）；1..4 = 实际块数。
   * 用户要求"多芯片显示 2xMOS6581 / 3xMOS6581"。
   *
   * 第 2..4 块**只在钢琴上画音高**，不画通道行/音量/滤波器 —— 屏幕只有
   * 128 px，三行通道参数已经占满，再塞三行会把钢琴挤没。 */
  volatile uint8_t  sid_chip_n;
  /* 每块芯片的型号（0=6581 1=8580 -1=没写），界面按块显示。 */
  volatile int8_t   sid_chip_model[MSHM_SID_CHIPS];

  /* ---- 板 → 主机：旋钮/按键意图（oled_ui 写，rpfm_sid 读）----
   *
   * 一个字节编一条：op 在低 4 位，参数在下一个字节。为了简单，这里是
   * [op, arg_lo, arg_hi] 三字节一条，nv_head/nv_tail 以"条"为单位。
   */
  volatile uint32_t nav_head;           /* 生产者：oled_ui */
  volatile uint32_t nav_tail;           /* 消费者：rpfm_sid */
  uint8_t           nav[MSHM_NAV_SLOTS * 3];
  volatile uint32_t nav_in;             /* 累计产生（调试） */
  volatile uint32_t nav_drops;          /* 环满丢弃 */

  /* ---- 主机 -> 板端：界面请求 ----
   *
   * 主机"开始播放"时写 UI_REQ_PLAYER，oled_ui 主循环看到就**按操作逻辑**
   * 走到播放器页：先退出所在页面（退页动画），再一格一格转轮播，最后按
   * OK 进入 —— 不瞬移。这样用户看到的和"自己转过去按下去"完全一样。
   *
   * 只用一个字：写方（主机/中断）置值，读方（oled_ui）清零。
   */
  volatile uint32_t ui_req;
};

/* 内核态取地址（getreport 用）。未注册时返回 NULL。 */
FAR struct mshm_s *mirror_shm_get(void);

/* 板级初始化时调用，注册 /dev/mirrorshm。 */
int mirror_shm_initialize(void);

/* ioctl 命令：取结构体指针。
 * NuttX 的 _IOC 是两参数形式（type, nr），不是 Linux 的三参数 _IOR ——
 * 见 include/nuttx/tee.h 的用法。
 *
 * PC 模拟器不需要 ioctl（host_sidstate.c 直接给结构体指针），所以只在
 * NuttX 下定义；否则这个宏在 MinGW 上根本编不过（没有 _IOC）。 */
#if defined(__NuttX__)
#  define MIRRORIOC_GETBUF   _IOC(0x4D << 8, 1)
#else
#  define MIRRORIOC_GETBUF   0x4D01
#endif

/* ioctl 第三个参数的宽度。
 *
 * **板上是 32 位指针 + 32 位 unsigned long，PC 上是 64 位指针。**
 * 写成 (unsigned long)(uintptr_t)&p 在 PC 上会把地址截断成 32 位，
 * 内核侧解引用立刻 SIGSEGV（GDB 实测：r8 = 0xaf4c5668，高 32 位没了）。
 * 所以统一走这个宏，谁的目标平台就按谁的宽度给。
 */
#if defined(__NuttX__)
#  define MSHM_IOCTL_ARG(p)  ((unsigned long)(uintptr_t)(p))
#else
#  define MSHM_IOCTL_ARG(p)  ((uint64_t)(uintptr_t)(p))
#endif

/* ===== 板 → 主机：nav 环的读写 =====
 *
 * 生产者是 oled_ui（任务上下文），消费者是 rpfm_sid（主机侧读报文头后
 * 直接看 nav_head/nav_tail）。两边都不是中断，所以不需要无锁技巧，
 * 只要**先写数据再动 head**。 */
static inline int mshm_nav_push(FAR struct mshm_s *shm, uint8_t op, int16_t arg)
{
  uint32_t head;
  uint32_t next;

  if (shm == NULL)
    {
      return -1;
    }

  head = shm->nav_head;
  next = head + 1;

  if (next - shm->nav_tail > MSHM_NAV_SLOTS)
    {
      shm->nav_drops++;
      return -1;
    }

  shm->nav[(head % MSHM_NAV_SLOTS) * 3 + 0] = op;
  shm->nav[(head % MSHM_NAV_SLOTS) * 3 + 1] = (uint8_t)((uint16_t)arg & 0xff);
  shm->nav[(head % MSHM_NAV_SLOTS) * 3 + 2] = (uint8_t)(((uint16_t)arg >> 8) & 0xff);
  shm->nav_head = next;
  shm->nav_in++;
  return 0;
}

/* 消费者取一条。返回 1 = 取到，0 = 环空。 */
static inline int mshm_nav_pop(FAR struct mshm_s *shm, uint8_t *op, int16_t *arg)
{
  uint32_t tail;

  if (shm == NULL)
    {
      return 0;
    }

  tail = shm->nav_tail;
  if (tail == shm->nav_head)
    {
      return 0;
    }

  if (op)
    {
      *op = shm->nav[(tail % MSHM_NAV_SLOTS) * 3 + 0];
    }

  if (arg)
    {
      *arg = (int16_t)(shm->nav[(tail % MSHM_NAV_SLOTS) * 3 + 1] |
                       (shm->nav[(tail % MSHM_NAV_SLOTS) * 3 + 2] << 8));
    }

  shm->nav_tail = tail + 1;
  return 1;
}

/* ===== 遥控按键编码（主机 SET_REPORT 下发，oled_ui 主循环消费）=====
 *
 *   bit 3..0  key   0 PREV / 1 NEXT / 2 OK / 3 BACK
 *   bit 7..4  kind  0 PRESS / 1 LONG
 *
 * 数值故意和 lm_input.h 的 `lm_key_t` / `lm_kind_t` 顺序一致，
 * 这样 oled_ui 里只要 (key_t)e 就是 LUMEN 认识的事件，不做映射表。
 */
#define MSHM_KEY_PREV     0
#define MSHM_KEY_NEXT     1
#define MSHM_KEY_OK       2
#define MSHM_KEY_BACK     3

#define MSHM_KIND_PRESS   0
#define MSHM_KIND_LONG    1

#define MSHM_KEYMAKE(k, kind) ((uint8_t)(((kind) << 4) | ((k) & 0x0f)))

/* 中断侧推一个按键（rxreport 调）。返回 0 成功、-1 环满丢弃。
 * 放在头文件里是因为它是**唯一**允许在中断里跑的按键入队实现，
 * 并且要和 key_head/key_tail 的顺序严格配对（先写数据再动 head）。 */
static inline int mshm_key_push(FAR struct mshm_s *shm, uint8_t ev)
{
  uint32_t head;
  uint32_t next;

  if (shm == NULL)
    {
      return -1;
    }

  head = shm->key_head;
  next = head + 1;

  if (next - shm->key_tail > MSHM_KEY_SLOTS)
    {
      shm->keys_drops++;
      return -1;
    }

  shm->keys[head & (MSHM_KEY_SLOTS - 1)] = ev;
  shm->key_head = next;
  shm->keys_in++;
  return 0;
}

/* 任务侧取一个按键（oled_ui 主循环调）。返回 -1 表示环空。 */
static inline int mshm_key_pop(FAR struct mshm_s *shm)
{
  uint32_t tail;

  if (shm == NULL)
    {
      return -1;
    }

  tail = shm->key_tail;
  if (tail == shm->key_head)
    {
      return -1;
    }

  shm->key_tail = tail + 1;
  return (int)shm->keys[tail & (MSHM_KEY_SLOTS - 1)];
}

#endif /* MIRROR_SHM_H */
