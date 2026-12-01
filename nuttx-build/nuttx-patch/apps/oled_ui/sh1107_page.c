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

#include <nuttx/i2c/i2c_master.h>

#include "sh1107_page.h"

#define OLED_ADDR   0x3c
#define OLED_COLS   128
#define OLED_PAGES  16

static int s_fd = -1;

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

void sh1107_clear(void)
{
  uint8_t page;
  uint8_t col;

  for (page = 0; page < OLED_PAGES; page++)
    {
      txn2(0x00, (uint8_t)(0xb0 | page));
      txn2(0x00, 0x10);
      txn2(0x00, 0x00);

      for (col = 0; col < OLED_COLS; col++)
        {
          txn2(0x40, 0x00);
        }
    }
}

/* 只写 pages 位掩码里点到的页。整页 128 字节写满，一次定位。 */
void sh1107_flush_pages(const uint8_t *fb, uint8_t pages)
{
  uint8_t p;

  if (s_fd < 0)
    {
      return;
    }

  for (p = 0; p < OLED_PAGES; p++)
    {
      uint8_t col;
      const uint8_t *src;

      if ((pages & (1u << p)) == 0)
        {
          continue;
        }

      src = fb + (size_t)p * OLED_COLS;

      txn2(0x00, (uint8_t)(0xb0 | p));
      txn2(0x00, 0x10);
      txn2(0x00, 0x00);

      for (col = 0; col < OLED_COLS; col++)
        {
          txn2(0x40, src[col]);
        }
    }
}
