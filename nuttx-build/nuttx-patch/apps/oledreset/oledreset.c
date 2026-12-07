/* oledreset.c - 用 GPIO 逐位敲 I2C，把卡死的 SH1107 拉回来
 *
 * ## 为什么不用 /dev/i2c0
 *
 * 实测过两条路，都不行：
 *
 *   1. 直接 `I2CIOC_TRANSFER` → 每条命令都返回 **19 = ENODEV**（20 ms
 *      传输超时）。面板一个 ACK 都不给。
 *   2. 先 `I2CIOC_RESET` 把控制器重建一遍再发 → 同样 ENODEV。
 *      而且那个 ioctl 还有个副作用：`rp23xx_i2c_reset()` 里写的是
 *
 *          sda_gpio = pin;  scl_gpio = pin + 1;
 *
 *      它假设 SCL = SDA+1。这块板子 SDA=20、SCL=17，于是它认定的 "SCL"
 *      是 **GPIO21** —— SID 的 IC# 复位脚，最后一步会把 21 切成 I2C 功能。
 *
 * 所以本程序**完全绕开 I2C 外设**，用 GPIO 自己产生时序。驱动的超时、
 * 状态机、FIFO 全部不参与，能通不能通一次就看得出来。
 *
 * ## 电气上怎么模拟 I2C
 *
 * 开漏：要拉低就把管脚配成输出低；要放高就把管脚配成**输入**，靠外部
 * 上拉。这样两个方向都不会打架。
 *
 * 引脚（和 nuttx-build/tmp/nuttx-v116.config 一致）：
 *
 *     SDA = GPIO20     SCL = GPIO17     地址 0x3C
 *
 * ## 它做三件事
 *
 *   1. 解锁：SDA 被从机拉着时敲最多 9 个 SCL 脉冲，再发 START+STOP。
 *   2. 25 条初始化：0xAE(关屏) → 配置 → 0xAF(开屏)。
 *   3. 清 GRAM：16 页 × 128 列写 0。
 *
 * 每一步都检查 ACK。第一条命令就没 ACK 的话会明确打印出来 —— 那种情况
 * 说明面板本身断电或坏了，只能真的拔电，软件救不回来。
 *
 * ## 用法
 *
 *     nsh> /mnt/xipfs/oledreset        一遍
 *     nsh> /mnt/xipfs/oledreset 3      连做 3 遍
 *
 * 跑之前最好先 `kill` 掉 oled_ui：它在用硬件 I2C 外设，两边同时动同一组
 * 引脚会互相破坏时序。本程序退出时会把引脚交还给 I2C 功能，之后再起
 * oled_ui 就行。
 */
#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>

#define OLED_ADDR   0x3c
#define OLED_COLS   128
#define OLED_PAGES  16

/* ---- 实际接线 ---- */

#define PIN_SDA     20
#define PIN_SCL     17
#define PIN_SID_IC  21    /* 顺手确认它没被 I2C 抢走 */

/* ---- 寄存器直写（同 enc.c 的写法）---- */

#define IO_BANK0_BASE    0x40028000ul
#define IO_BANK0_CTRL(n) (IO_BANK0_BASE + 0x004ul + (n) * 8ul)
#define PADS_BANK0_BASE  0x40038000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x004ul + (n) * 4ul)

#define SIO_BASE         0xd0000000ul
#define SIO_GPIO_IN      (SIO_BASE + 0x004ul)
#define SIO_GPIO_OUT_SET (SIO_BASE + 0x018ul)
#define SIO_GPIO_OUT_CLR (SIO_BASE + 0x020ul)
#define SIO_GPIO_OE_SET  (SIO_BASE + 0x038ul)
#define SIO_GPIO_OE_CLR  (SIO_BASE + 0x040ul)

#define PAD_ISO     (1u << 8)
#define PAD_OD      (1u << 7)
#define PAD_IE      (1u << 6)
#define PAD_PUE     (1u << 3)
#define PAD_SCHMITT (1u << 1)

#define FUNCSEL_SIO 5
#define FUNCSEL_I2C 3

/* 100 kHz 是 I2C 标准模式。半周期 5 µs，留余量用 6 µs。
 * usleep 在这个系统上最小粒度是 1 个 tick（10 ms），所以只能用
 * 忙等 —— busy_loop 的标定量按 150 MHz 主频估，宁可慢不可快。 */

#define HALF_US 5

static inline uint32_t rd32(uint32_t a)
{
  return *(volatile uint32_t *)a;
}

static inline void wr32(uint32_t a, uint32_t v)
{
  *(volatile uint32_t *)a = v;
}

/* 忙等 ~1 µs（150 MHz 下一条 nop 约 6.7 ns，150 次约 1 µs）。 */

static void delay_us(int us)
{
  volatile int i;

  while (us-- > 0)
    {
      for (i = 0; i < 150; i++)
        {
          __asm__ volatile ("nop");
        }
    }
}

static void set_func(int pin, uint32_t func)
{
  wr32(IO_BANK0_CTRL(pin),
       (rd32(IO_BANK0_CTRL(pin)) & ~0x1ful) | func);
}

/* 开漏：输出低 = 输出模式拉低；放高 = 输入模式（靠上拉）。 */

static void sda_low(void)
{
  wr32(SIO_GPIO_OE_SET, 1u << PIN_SDA);
  wr32(SIO_GPIO_OUT_CLR, 1u << PIN_SDA);
}

static void sda_release(void)
{
  wr32(SIO_GPIO_OE_CLR, 1u << PIN_SDA);
}

static void scl_low(void)
{
  wr32(SIO_GPIO_OE_SET, 1u << PIN_SCL);
  wr32(SIO_GPIO_OUT_CLR, 1u << PIN_SCL);
}

static void scl_release(void)
{
  wr32(SIO_GPIO_OE_CLR, 1u << PIN_SCL);
}

static int sda_read(void)
{
  return (rd32(SIO_GPIO_IN) >> PIN_SDA) & 1u;
}

static int scl_read(void)
{
  return (rd32(SIO_GPIO_IN) >> PIN_SCL) & 1u;
}

/* ---- 位级操作 ---- */

static void i2c_start(void)
{
  sda_release();
  scl_release();
  delay_us(HALF_US);

  sda_low();              /* SCL 高时 SDA 下降 = START */
  delay_us(HALF_US);
  scl_low();
  delay_us(HALF_US);
}

static void i2c_stop(void)
{
  sda_low();
  delay_us(HALF_US);
  scl_release();
  delay_us(HALF_US);
  sda_release();          /* SCL 高时 SDA 上升 = STOP */
  delay_us(HALF_US);
}

/* 发一个字节，返回 1 = 收到 ACK，0 = 没有 ACK。 */

static int i2c_write_byte(uint8_t b)
{
  int i;
  int ack;

  for (i = 7; i >= 0; i--)
    {
      if (b & (1u << i))
        {
          sda_release();
        }
      else
        {
          sda_low();
        }

      delay_us(HALF_US);
      scl_release();
      delay_us(HALF_US);
      scl_low();
      delay_us(HALF_US);
    }

  /* 第 9 个时钟：释放 SDA，读从机是否拉低 */

  sda_release();
  delay_us(HALF_US);
  scl_release();
  delay_us(HALF_US);

  ack = (sda_read() == 0);

  scl_low();
  delay_us(HALF_US);

  return ack;
}

/* ---- 引脚准备 / 交还 ---- */

static void pins_to_gpio(void)
{
  int i;

  for (i = 0; i < 2; i++)
    {
      int pin = i ? PIN_SCL : PIN_SDA;

      wr32(PADS_BANK0_PAD(pin), PAD_IE | PAD_PUE | PAD_SCHMITT);
      set_func(pin, FUNCSEL_SIO);
    }

  sda_release();
  scl_release();
  delay_us(10);
}

static void pins_to_i2c(void)
{
  /* SID 的 IC# 可能被 I2CIOC_RESET 抢成 I2C 过，先抢回来。 */

  wr32(PADS_BANK0_PAD(PIN_SID_IC), PAD_IE | PAD_PUE | PAD_SCHMITT);
  set_func(PIN_SID_IC, FUNCSEL_SIO);
  wr32(SIO_GPIO_OE_SET, 1u << PIN_SID_IC);
  wr32(SIO_GPIO_OUT_SET, 1u << PIN_SID_IC);

  set_func(PIN_SDA, FUNCSEL_I2C);
  set_func(PIN_SCL, FUNCSEL_I2C);

  wr32(PADS_BANK0_PAD(PIN_SDA), PAD_IE | PAD_PUE | PAD_SCHMITT);
  wr32(PADS_BANK0_PAD(PIN_SCL), PAD_IE | PAD_PUE | PAD_SCHMITT);
}

/* ---- 总线解锁 ---- */

static void bus_unwedge(void)
{
  int i;

  printf("oledreset: idle SDA=%d SCL=%d (want 1/1)\n", sda_read(), scl_read());

  for (i = 0; i < 9; i++)
    {
      if (sda_read())
        {
          break;
        }

      scl_low();
      delay_us(HALF_US);
      scl_release();

      {
        int n = 200;

        while (!scl_read() && --n > 0)
          {
            delay_us(HALF_US);
          }
      }
    }

  printf("oledreset: %d clocks, SDA=%d SCL=%d\n", i, sda_read(), scl_read());

  i2c_start();
  i2c_stop();
}

/* ---- 一条命令 / 一段数据 ---- */

/* ctrl 0x00 = 命令流，0x40 = 数据流。返回 0 成功。 */

static int xfer(uint8_t ctrl, const uint8_t *bytes, int n)
{
  int i;

  i2c_start();

  if (!i2c_write_byte((uint8_t)(OLED_ADDR << 1)))
    {
      i2c_stop();
      return -1;                       /* 地址都没 ACK：面板没在线 */
    }

  if (!i2c_write_byte(ctrl))
    {
      i2c_stop();
      return -2;
    }

  for (i = 0; i < n; i++)
    {
      if (!i2c_write_byte(bytes[i]))
        {
          i2c_stop();
          return -3;
        }
    }

  i2c_stop();
  return 0;
}

/* 和 oled_ui/sh1107_page.c 里那份逐字相同。 */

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
  0x81, 0x50,
  0xd9, 0x22,
  0xdb, 0x37,
  0xa4,
  0xa6,
  0xaf,
};

static int one_pass(void)
{
  uint8_t zero[OLED_COLS];
  uint8_t page_cmd[3];
  int i;
  int p;
  int ret;

  memset(zero, 0, sizeof(zero));

  pins_to_gpio();
  bus_unwedge();

  /* 先探一下：地址有没有 ACK。这一步决定"软件能不能救"。 */

  i2c_start();
  if (!i2c_write_byte((uint8_t)(OLED_ADDR << 1)))
    {
      i2c_stop();
      printf("oledreset: NO ACK from 0x%02x -- panel is not responding\n",
             OLED_ADDR);
      printf("oledreset: this needs a real power cycle\n");
      pins_to_i2c();
      return -1;
    }

  i2c_stop();
  printf("oledreset: ACK from 0x%02x\n", OLED_ADDR);

  /* 25 条初始化，逐条发（每条一个完整事务，时序最稳）。 */

  for (i = 0; i < (int)sizeof(g_init); i++)
    {
      ret = xfer(0x00, &g_init[i], 1);
      if (ret != 0)
        {
          printf("oledreset: init byte %d (0x%02x) failed: %d\n",
                 i, g_init[i], ret);
          pins_to_i2c();
          return -1;
        }
    }

  printf("oledreset: init sent (%d bytes)\n", (int)sizeof(g_init));

  /* 清 GRAM：定页 + 列地址 0，然后写 128 个 0。 */

  for (p = 0; p < OLED_PAGES; p++)
    {
      page_cmd[0] = (uint8_t)(0xb0 | p);
      page_cmd[1] = 0x10;
      page_cmd[2] = 0x00;

      ret = xfer(0x00, page_cmd, 3);
      if (ret != 0)
        {
          printf("oledreset: page %d address failed: %d\n", p, ret);
          pins_to_i2c();
          return -1;
        }

      ret = xfer(0x40, zero, OLED_COLS);
      if (ret != 0)
        {
          printf("oledreset: page %d clear failed: %d\n", p, ret);
          pins_to_i2c();
          return -1;
        }
    }

  printf("oledreset: GRAM cleared (%d pages)\n", OLED_PAGES);

  pins_to_i2c();
  return 0;
}

int main(int argc, char **argv)
{
  int passes = 1;
  int k;
  int ok = 0;

  if (argc > 1)
    {
      passes = atoi(argv[1]);
      if (passes < 1) passes = 1;
      if (passes > 10) passes = 10;
    }

  for (k = 0; k < passes; k++)
    {
      if (passes > 1)
        {
          printf("--- pass %d/%d\n", k + 1, passes);
        }

      if (one_pass() == 0)
        {
          ok++;
        }

      delay_us(1000);
    }

  printf("oledreset: %d/%d pass(es) ok\n", ok, passes);
  return ok == passes ? 0 : 1;
}
