/* sh1107_page.c - SH1107 128x128 页刷新（给 LUMEN 的 lm_port_t.flush 用）
 *
 * 与 oled_term 的 sh1107.c 是同一套原语（逐字节 I2C 事务，照 refs 里三份
 * 参考代码），只是这里按 LUMEN 的约定只收「脏页位掩码」：
 *
 *     flush(ctx, fb, pages)      pages 的第 p 位 = 第 p 页要重画
 *
 * 为什么是整页而不是列段：上一轮试过列级局部刷新，页地址模式把一页拆成
 * 几段各自定位时落点会错位，屏幕上是裂开的字。整页写是参考代码唯一的
 * 写法，稳定第一。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <time.h>

#include <nuttx/i2c/i2c_master.h>

#include "enc.h"
#include "sh1107_page.h"

#define OLED_ADDR   0x3c
#define OLED_COLS   128
#define OLED_PAGES  16

static int s_fd = -1;
static int s_errors;
static bool s_suspended;
static uint32_t s_retry_ms;

static void txn2(uint8_t ctrl, uint8_t byte)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t buf[2];

  if (s_fd < 0)
    {
      return;
    }

  buf[0] = ctrl;
  buf[1] = byte;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 2;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

static void cmd3(uint8_t a, uint8_t b)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t buf[3];

  if (s_fd < 0)
    {
      return;
    }

  buf[0] = 0x00;
  buf[1] = a;
  buf[2] = b;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 3;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

/* 一页 128 字节，分 16 段每次 8 个数据字节灌进去。
 *
 * 为什么不是一条 129 字节的大消息：rp23xx_i2c_send() 填 FIFO 时是
 *
 *     for (i = 0; i < msg->length - 1; i++)
 *       while (!(i2c_reg_read(...STATUS) & TFNF)) ;
 *
 * 这个 while **没有超时**，看门狗只在写最后一个字节前才启动。硬件 FIFO 深度
 * 是 16，只要消息长度 ≥ 18 就必须等硬件腾位置；从机一旦把 SCL 拉住，循环
 * 永远不退出，应用直接挂死 —— 这就是"操作几次之后卡死"。
 *
 * 取 8 个数据字节（消息长 9）就永远填不满 FIFO，那条自旋一次都不会执行，
 * 每一段都只走"启动看门狗 → 写最后一字节 → 等信号量"这条有超时的路径。
 * 代价是一页 16 次 ioctl，仍比逐字节的 130 次少一个数量级。
 */
#define PAGE_CHUNK 8

static void page_burst(uint8_t page, const uint8_t *src)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t cmd[4];
  uint8_t buf[1 + PAGE_CHUNK];
  int off;

  if (s_fd < 0)
    {
      return;
    }

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  xfer.msgv     = &msg;
  xfer.msgc     = 1;

  /* 页号 + 列地址 0，一条控制字节串搞定 */
  cmd[0] = 0x00;
  cmd[1] = (uint8_t)(0xb0 | page);
  cmd[2] = 0x10;
  cmd[3] = 0x00;

  msg.buffer = cmd;
  msg.length = 4;
  if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) < 0)
    {
      /* 总线这一轮已经不健康了，剩下的段不必再试 */
      s_errors++;
      return;
    }

  /* 数据按 16 字节一段；页地址模式会自动递增列 */
  for (off = 0; off < OLED_COLS; off += PAGE_CHUNK)
    {
      int n = OLED_COLS - off;
      int i;

      if (n > PAGE_CHUNK)
        {
          n = PAGE_CHUNK;
        }

      buf[0] = 0x40;
      for (i = 0; i < n; i++)
        {
          buf[1 + i] = src ? src[off + i] : 0x00;
        }

      /* 段与段之间就是采样点：此刻 CPU 在等 I2C，读两个 SIO 位不要钱。
       * 一页 16 段 → 5 kHz 上下的采样率，转多快都不会漏格。 */
      enc_pump_hw();

      msg.buffer = buf;
      msg.length = 1 + n;
      if (ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer) < 0)
        {
          s_errors++;
          return;
        }
    }
}

int sh1107_errors(void)
{
  return s_errors;
}

/* 参考代码的 25 条初始化命令，顺序一致 */
static const uint8_t g_init[] =
{
  0xae,
  0xd5, 0x50,
  0xa8, 0x7f,
  0xd3, 0x00,
  0x40,
  0x8d, 0x14,
  0x20, 0x02,
  0xa0,
  0xc0,
  0xda, 0x12,
  0x81, 0x50,      /* 对比度：0x7f 是满档，白屏啸叫最响；0x50 折中 */
  0xd9, 0x22,
  0xdb, 0x37,
  0xa4,
  0xa6,
  0xaf,
};

int sh1107_open(void)
{
  size_t i;

  if (s_fd >= 0)
    {
      return 0;
    }

  s_fd = open("/dev/i2c0", O_RDWR);
  if (s_fd < 0)
    {
      printf("sh1107: open /dev/i2c0: %d\n", errno);
      return -1;
    }

  for (i = 0; i < sizeof(g_init); i++)
    {
      txn2(0x00, g_init[i]);
    }

  return 0;
}

void sh1107_close(void)
{
  if (s_fd >= 0)
    {
      close(s_fd);
      s_fd = -1;
    }
}

void sh1107_contrast(uint8_t v)
{
  cmd3(0x81, v);
}

/* 0xAE = 面板休眠（保持 GRAM），0xAF = 点亮。
 * LUMEN 在"长按回主页"和自动休眠时会把 panel_power 关掉，如果不真的发
 * 这条命令，屏会停在最后一帧不动 —— 看上去和卡死一模一样。 */
void sh1107_display(int on)
{
  txn2(0x00, on ? 0xaf : 0xae);
}

void sh1107_clear(void)
{
  uint8_t page;

  for (page = 0; page < OLED_PAGES; page++)
    {
      page_burst(page, NULL);
    }
}

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* 只写 pages 位掩码里点到的页。整页 128 字节写满，一次定位。
 *
 * 失败 3 次就暂停写入：I2C 一旦进入"每笔都等满 20 ms 看门狗"的状态，
 * 一页 16 笔 × 20 ms = 320 ms，整屏 16 页 5 秒，看上去就是应用死了，
 * 而实际上主循环还在转。
 *
 * **暂停必须是暂停，不能永久锁死。** 早先这里写成一旦 s_errors>=3 就永远
 * return，结果只要开机阶段碰到一次瞬时错误，这一整次运行就再也不写屏了：
 * 应用活着、屏幕定在最后一帧，从外面看就是"卡死"。现在改成停 1 秒之后
 * 放行一次试探，坏的总线最多让画面变卡，不会变哑。 */
void sh1107_flush_pages(const uint8_t *fb, uint8_t pages)
{
  uint8_t p;

  if (s_fd < 0)
    {
      return;
    }

  if (s_suspended)
    {
      if ((uint32_t)(now_ms() - s_retry_ms) < 1000u)
        {
          return;
        }

      s_suspended = false;
      s_errors    = 0;
    }

  for (p = 0; p < OLED_PAGES; p++)
    {
      if ((pages & (1u << p)) == 0)
        {
          continue;
        }

      page_burst(p, fb + (size_t)p * OLED_COLS);

      if (s_errors >= 3)
        {
          printf("sh1107: %d i2c errors, panel paused 1s\n", s_errors);
          s_suspended = true;
          s_retry_ms  = now_ms();
          return;
        }
    }
}
