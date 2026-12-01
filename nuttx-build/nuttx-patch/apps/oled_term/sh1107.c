/* sh1107.c - SH1107 128x128 显示驱动
 *
 * 这份文件是参考代码的直接移植，不是自创。参考目录：
 *   refs/rp2350/模块-4针蓝板模块-SH1107/1.5寸4针参考代码/1.5GME128128-01-IIC4P
 * 其中 C51 / STM32 / Arduino 三个版本的发送原语完全一致：
 *
 *   void OLED_send_cmd(unsigned char c) { start(); write(0x00); write(c); stop(); }
 *   void OLED_send_data(unsigned char d){ start(); write(0x40); write(d); stop(); }
 *   void Column_set(unsigned char c)    { send_cmd(0x10|(c>>4)); send_cmd(0x00|(c&0x0f)); }
 *   void Page_set(unsigned char p)      { send_cmd(0xb0|p); }
 *
 * 下面把这些函数一一对应搬过来，start/write/stop 换成一次 NuttX
 * I2CIOC_TRANSFER（一次事务两个字节，和参考代码一模一样）。
 *
 * 为什么必须逐字节，不能攒成 1+128 的长包 —— 这是之前字形被横切的根因：
 *   NuttX 的 rp23xx I2C 驱动给每一次传输都挂 20 ms 看门狗
 *   （arch/arm/src/rp23xx/rp23xx_i2c.c:58）。
 *   一页 129 字节的长包只要触发一次超时，中断里就发 STOP，
 *   这一页只写进了前面一部分，屏幕上的表现就是"一行字被横切成两截"。
 *   参考代码的每次事务只有 2 个字节，从原理上不会踩这个坑。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <nuttx/i2c/i2c_master.h>

#include "sh1107.h"

/****************************************************************************
 * 与参考代码逐字对应的初始化命令表（25 条，顺序一致）
 ****************************************************************************/

static const uint8_t g_init_cmd[] =
{
  0xae,        /* 关闭显示 */
  0xd5, 0x50,  /* 时钟分频 / 振荡频率 */
  0xa8, 0x7f,  /* 驱动路数 */
  0xd3, 0x00,  /* 显示偏移 */
  0x40,        /* 显示开始行 */
  0x8d, 0x14,  /* 电荷泵开 */
  0x20, 0x02,  /* 内存地址模式：页模式 */
  0xa0,        /* 段重定义 */
  0xc0,        /* COM 扫描方向 */
  0xda, 0x12,  /* COM 硬件引脚配置 */
  0x81, 0x7f,  /* 对比度 */
  0xd9, 0x22,  /* 预充电周期 */
  0xdb, 0x37,  /* VCOMH 电压倍率 */
  0xa4,        /* 全局显示开启 */
  0xa6,        /* 正常显示（非反相） */
  0xaf,        /* 开启显示 */
};

static int s_fd = -1;

/****************************************************************************
 * 一次完整的 I2C 事务：START + 控制字节 + 数据字节 + STOP
 * 对应参考代码 OLED_send_cmd / OLED_send_data 里的 start/write/write/stop。
 ****************************************************************************/

static void i2c_txn(uint8_t ctrl, uint8_t byte)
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
  msg.addr      = OT_OLED_ADDR;
  msg.frequency = 400000;   /* 必须非零，见 docs/NuttX_底层一次性基线.md */
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 2;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

/****************************************************************************
 * 参考代码的四个原语，名字和语义都保持一致
 ****************************************************************************/

void ot_oled_send_cmd(uint8_t cmd)
{
  i2c_txn(0x00, cmd);
}

void ot_oled_send_data(uint8_t data)
{
  i2c_txn(0x40, data);
}

void ot_column_set(uint8_t column)
{
  column += OT_OLED_COLUMN_OFFSET;
  ot_oled_send_cmd((uint8_t)(0x10 | (column >> 4)));     /* 列地址高位 */
  ot_oled_send_cmd((uint8_t)(0x00 | (column & 0x0f)));   /* 列地址低位 */
}

void ot_page_set(uint8_t page)
{
  page += OT_OLED_LINE_OFFSET / 8;
  ot_oled_send_cmd((uint8_t)(0xb0 | page));
}

/* 一条带参数的命令，一次事务发完。
 * 参考代码是 send_cmd(0x81) + send_cmd(0x7f) 两次事务，这里合成
 * [0x00, 0x81, 0x7f] 一次 —— 3 字节约 68 µs @400 kHz。
 * 只对"命令 + 紧跟一个参数"的成对命令有效（0x81 对比度、0xd5 时钟分频等）。 */

void ot_oled_cmd3(uint8_t cmd, uint8_t arg)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;
  uint8_t buf[3];

  if (s_fd < 0)
    {
      return;
    }

  buf[0] = 0x00;
  buf[1] = cmd;
  buf[2] = arg;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OT_OLED_ADDR;
  msg.frequency = 400000;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = 3;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

/****************************************************************************
 * 整屏操作（照搬参考代码 OLED_clear / OLED_full）
 ****************************************************************************/

void ot_oled_clear(void)
{
  uint8_t page;
  uint8_t column;

  for (page = 0; page < OT_OLED_PAGE_NUMBER; page++)
    {
      ot_page_set(page);
      ot_column_set(0);

      for (column = 0; column < OT_OLED_COLUMN_NUMBER; column++)
        {
          ot_oled_send_data(0x00);
        }
    }
}

void ot_oled_full(void)
{
  uint8_t page;
  uint8_t column;

  for (page = 0; page < OT_OLED_PAGE_NUMBER; page++)
    {
      ot_page_set(page);
      ot_column_set(0);

      for (column = 0; column < OT_OLED_COLUMN_NUMBER; column++)
        {
          ot_oled_send_data(0xff);
        }
    }
}

/* 写一页 128 字节。这是参考代码 Picture_display() 的单页版本：
 * 先 Page_set + Column_set(0)，再逐字节 send_data。 */
void ot_oled_page(uint8_t page, const uint8_t *data)
{
  uint8_t column;

  ot_page_set(page);
  ot_column_set(0);

  for (column = 0; column < OT_OLED_COLUMN_NUMBER; column++)
    {
      ot_oled_send_data(data[column]);
    }
}

/* 只写一页里 [col0, col1] 这一段。
 *
 * 页地址模式下面板会自动递增列，所以定位一次就能连写一段，
 * 不必每字节重新定位。这既是省事务数，也是省那阵"咔"声：
 * 每次 I2C 事务都会让面板的驱动电流抖一下，128 次连发就是可闻的
 * 连续咔声；只写真正变了的列，通常一个字符 6 列就够。
 */

void ot_oled_page_range(uint8_t page, const uint8_t *data,
                        uint8_t col0, uint8_t col1)
{
  uint8_t column;

  if (col1 >= OT_OLED_COLUMN_NUMBER)
    {
      col1 = OT_OLED_COLUMN_NUMBER - 1;
    }

  if (col0 > col1)
    {
      return;
    }

  ot_page_set(page);
  ot_column_set(col0);

  for (column = col0; column <= col1; column++)
    {
      ot_oled_send_data(data[column]);
    }
}

/****************************************************************************
 * 对比度与电荷泵
 *
 * 压电啸叫的物理来源是面板上的陶瓷电容（MLCC）随驱动电流变化而形变。
 * 电流由三样东西决定：点亮像素数、对比度（0x81）、电荷泵档位（0x8d）。
 * 前两样降低最有效，而且不影响读写 —— 0x7f 是参考代码的默认满档。
 ****************************************************************************/

void ot_oled_set_contrast(uint8_t value)
{
  ot_oled_cmd3(0x81, value);
}

void ot_oled_set_chargepump(uint8_t value)
{
  ot_oled_cmd3(0x8d, value);
}

/****************************************************************************
 * 只打开设备，不跑初始化
 *
 * --off / --on 只改显示开关这一位，绝不能在中间把 25 条初始化命令全发一遍
 * —— 那样等于把面板复位重来，屏幕会闪一下再恢复，就不叫"关掉"了。
 ****************************************************************************/

int ot_oled_open(void)
{
  if (s_fd >= 0)
    {
      return 0;
    }

  s_fd = open("/dev/i2c0", O_RDWR);
  if (s_fd < 0)
    {
      printf("sh1107: open /dev/i2c0 failed: %d\n", errno);
      return -1;
    }

  return 0;
}

/****************************************************************************
 * 初始化（照搬参考代码 OLED_init：依次发 25 条命令）
 ****************************************************************************/

int ot_oled_init(void)
{
  size_t i;

  if (ot_oled_open() < 0)
    {
      return -1;
    }

  for (i = 0; i < sizeof(g_init_cmd); i++)
    {
      ot_oled_send_cmd(g_init_cmd[i]);
    }

  return 0;
}

void ot_oled_close(void)
{
  if (s_fd >= 0)
    {
      close(s_fd);
      s_fd = -1;
    }
}
