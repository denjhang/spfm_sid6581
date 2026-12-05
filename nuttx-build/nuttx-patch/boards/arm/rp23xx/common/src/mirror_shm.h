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
#include <sys/ioctl.h>

#define MSHM_MAGIC      0x4D53484Du     /* "MSHM" */
#define MSHM_VERSION    1

#define MSHM_FRAME_BYTES  2048          /* 128 x 16 页 */
#define MSHM_PAYLOAD_MAX  44            /* 上行报告 20..63 */
#define MSHM_RING_SLOTS   256           /* 环形深度：256 个 chunk ≈ 4.7 帧 */
#define MSHM_KEY_SLOTS    32            /* 按键环：16 深度就够，取整好算 */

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
};

/* 内核态取地址（getreport 用）。未注册时返回 NULL。 */
FAR struct mshm_s *mirror_shm_get(void);

/* 板级初始化时调用，注册 /dev/mirrorshm。 */
int mirror_shm_initialize(void);

/* ioctl 命令：取结构体指针。
 * NuttX 的 _IOC 是两参数形式（type, nr），不是 Linux 的三参数 _IOR ——
 * 见 include/nuttx/tee.h 的用法。 */
#define MIRRORIOC_GETBUF   _IOC(0x4D << 8, 1)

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
