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
};

/* 内核态取地址（getreport 用）。未注册时返回 NULL。 */
FAR struct mshm_s *mirror_shm_get(void);

/* 板级初始化时调用，注册 /dev/mirrorshm。 */
int mirror_shm_initialize(void);

/* ioctl 命令：取结构体指针。
 * NuttX 的 _IOC 是两参数形式（type, nr），不是 Linux 的三参数 _IOR ——
 * 见 include/nuttx/tee.h 的用法。 */
#define MIRRORIOC_GETBUF   _IOC(0x4D << 8, 1)

#endif /* MIRROR_SHM_H */
