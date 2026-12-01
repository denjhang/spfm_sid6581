/****************************************************************************
 * encscan.c - 全引脚扫描：转旋钮的时候，到底哪根线在动
 *
 * 为什么需要它：encprobe 已经把 CLK=18 / DT=19 判成"被外部硬拉低"，
 * SW=22 稳定高。也就是说这三根线上没有编码器的信号。与其猜接错到哪，
 * 不如把所有能安全当输入的 GPIO 全开成带上拉输入，一边扫一边等人转旋钮，
 * 谁动了谁就是真的那一根。
 *
 * 安全边界（这些脚绝对不碰，否则会把系统搞哑）：
 *   12, 13  UART0 TX/RX —— 控制台，碰了就没有 nsh
 *   23, 24  SMPS 模式 / VBUS 检测 —— 复位时采样
 *   29      VSYS 分压
 *   20, 17  I2C0 SDA/SCL —— 屏，扫它没意义还会打断显示
 *
 * 用法：
 *   /mnt/xipfs/encscan           扫 30 秒
 *   /mnt/xipfs/encscan 60        扫 60 秒
 *
 * 日志写 /mnt/xipfs/ENCLOG（rpfm_fs get 取回），同时打串口。
 ****************************************************************************/

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>

#include <nuttx/ioexpander/gpio.h>

#ifndef GPIO_INPUT_PIN_PULLUP
#  define GPIO_INPUT_PIN_PULLUP 1
#endif

#define IO_BANK0_BASE     0x40028000ul
#define IO_BANK0_CTRL(n)  (IO_BANK0_BASE + 0x004ul + (n) * 8ul)
#define PADS_BANK0_BASE   0x40038000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x004ul + (n) * 4ul)

#define PAD_IE      (1u << 6)
#define PAD_PUE     (1u << 3)
#define PAD_SCHMITT (1u << 1)
#define FUNCSEL_SIO 5

#define MAXPINS 32

static inline uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

static FILE *s_log;

static void logf_(const char *fmt, ...)
{
  va_list ap;

  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);

  if (s_log)
    {
      va_start(ap, fmt);
      vfprintf(s_log, fmt, ap);
      va_end(ap);
      fflush(s_log);
    }
}

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* 这些脚绝对不能碰。
 *
 * 前六个是功能脚：碰了控制台或屏幕就没了。
 *
 * 6 / 14 / 25 是**另一个驱动注册的**：board 自己的 src/rp23xx_gpio.c 里
 * gpin_ops / gpint_ops / gpout_ops 三个 go_setpintype 都是 NULL（板级那份
 * 只支持读/写/中断，不支持改 pintype）。drivers/ioexpander/gpio.c 的
 * GPIOC_SETPINTYPE 分支里有
 *
 *     DEBUGASSERT(dev->gp_ops->go_setpintype != NULL);
 *
 * 换成别的 pintype 时这条断言必然命中 → panic → USB 掉线。
 * 之前那次 encscan 一启动板子就没反应，就是这个原因。
 *
 * 判断谁归谁：/proc/gpio 里排在最前面那三行（gpio25 / gpio6 / gpio14）
 * 就是板级那一份注册的，剩下的才是有完整 ops 的 rp23xx_gpio_dev.c。
 */
static bool pin_allowed(int pin)
{
  if (pin < 0 || pin > 28)
    {
      return false;
    }

  switch (pin)
    {
      case 6:             /* 板级注册，无 go_setpintype */
      case 12:            /* UART0 TX —— 控制台 */
      case 13:            /* UART0 RX —— 控制台 */
      case 14:            /* 板级注册，无 go_setpintype */
      case 17:            /* I2C0 SCL */
      case 20:            /* I2C0 SDA */
      case 23:            /* SMPS 模式 */
      case 24:            /* VBUS 检测 */
      case 25:            /* 板级注册（LED），无 go_setpintype */
        return false;
      default:
        return true;
    }
}

static void pin_setup_input(int pin)
{
  wr32(PADS_BANK0_PAD(pin), PAD_IE | PAD_PUE | PAD_SCHMITT);
  wr32(IO_BANK0_CTRL(pin), (rd32(IO_BANK0_CTRL(pin)) & ~0x1ful) | FUNCSEL_SIO);
}

static int read_pin(int fd)
{
  bool v = true;

  if (fd < 0)
    {
      return -1;
    }

  if (ioctl(fd, GPIOC_READ, (unsigned long)(uintptr_t)&v) < 0)
    {
      return -1;
    }

  return v ? 1 : 0;
}

int main(int argc, char **argv)
{
  int fd[MAXPINS];
  int pins[MAXPINS];
  int npins = 0;
  int prev[MAXPINS];
  uint32_t nchg[MAXPINS];
  uint32_t tfirst[MAXPINS];
  int secs = 30;
  uint32_t t0;
  int i;

  if (argc > 1)
    {
      secs = atoi(argv[1]);
      if (secs <= 0 || secs > 600)
        {
          secs = 30;
        }
    }

  memset(fd, 0xff, sizeof(fd));
  memset(prev, 0xff, sizeof(prev));
  memset(nchg, 0, sizeof(nchg));
  memset(tfirst, 0, sizeof(tfirst));

  s_log = fopen("/mnt/xipfs/ENCLOG", "wb");
  if (s_log == NULL)
    {
      printf("encscan: open ENCLOG failed: %d\n", errno);
    }

  for (i = 0; i <= 28; i++)
    {
      char path[32];

      if (!pin_allowed(i))
        {
          continue;
        }

      snprintf(path, sizeof(path), "/dev/gpio%d", i);

      fd[npins] = open(path, O_RDONLY);
      if (fd[npins] < 0)
        {
          continue;
        }

      if (ioctl(fd[npins], GPIOC_SETPINTYPE,
                (unsigned long)GPIO_INPUT_PIN_PULLUP) < 0)
        {
          close(fd[npins]);
          fd[npins] = -1;
          continue;
        }

      pin_setup_input(i);
      pins[npins] = i;
      npins++;
    }

  logf_("encscan: %d pins armed (pull-up input), sampling %d s\n", npins, secs);
  logf_("TURN THE KNOB AND PRESS THE SWITCH NOW\n");

  /* 先记一遍基线，两遍读确认稳定 */
  usleep(20 * 1000);
  for (i = 0; i < npins; i++)
    {
      prev[i] = read_pin(fd[i]);
    }

  logf_("idle levels: ");
  for (i = 0; i < npins; i++)
    {
      logf_("%d=%d ", pins[i], prev[i]);
    }
  logf_("\n");

  t0 = now_ms();

  while ((uint32_t)(now_ms() - t0) < (uint32_t)secs * 1000u)
    {
      uint32_t el = now_ms() - t0;

      for (i = 0; i < npins; i++)
        {
          int v = read_pin(fd[i]);

          if (v < 0)
            {
              continue;
            }

          if (v != prev[i])
            {
              if (nchg[i] == 0)
                {
                  tfirst[i] = el;
                }

              nchg[i]++;
              logf_("[%6lu ms] gpio%-2d %d -> %d\n",
                    (unsigned long)el, pins[i], prev[i], v);
              prev[i] = v;
            }
        }

      usleep(3 * 1000);
    }

  logf_("-- summary --\n");
  logf_("pins that moved:");
  for (i = 0; i < npins; i++)
    {
      if (nchg[i])
        {
          logf_(" gpio%d(%lu)", pins[i], (unsigned long)nchg[i]);
        }
    }
  logf_("\n");

  if (npins > 0)
    {
      int any = 0;

      for (i = 0; i < npins; i++)
        {
          if (nchg[i])
            {
              any = 1;
            }
        }

      logf_("verdict: %s\n", any
            ? "found live lines -- the knob is on the pins listed above"
            : "NOTHING MOVED -- check the wiring: VCC to 3V3, GND to GND, and that\n"
              "         CLK/DT/SW actually reach the header pins (not just the module)");
    }

  for (i = 0; i < npins; i++)
    {
      if (fd[i] >= 0)
        {
          close(fd[i]);
        }
    }

  if (s_log)
    {
      fclose(s_log);
    }

  printf("encscan: done\n");
  return 0;
}
