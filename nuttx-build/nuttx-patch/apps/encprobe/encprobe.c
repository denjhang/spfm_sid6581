/****************************************************************************
 * encprobe.c - 旋转编码器引脚诊断（CLK=18 DT=19 SW=22）
 *
 * 目的：把"软件没接对"和"线没接对"分开。只做三件事，不改任何业务：
 *
 *   1. 线检：把 CLK / DT 各驱动成高电平，再回读。
 *        回读 = 1  → 这条线是自由的，外部没有硬拉低
 *        回读 = 0  → 有人把它按住（编码器常闭触点、对地短路、外部下拉）
 *
 *   2. 采样：5 ms 一次读三根线的电平，任何一个变化都连时间戳写进日志。
 *
 *   3. 汇总：结束时给出每个电平各出现过多少次、总共多少次变化。
 *        全是同一个电平且 0 次变化 → 旋钮的电气信号根本没到这根线。
 *
 * 为什么不用 /dev/gpioN 的 read()：那个 fd 读一次之后 filep->f_pos > 0，
 * 之后永远返回 0（EOF）。必须用 GPIOC_READ ioctl。
 *
 * 为什么还要自己写 FUNCSEL：内核的 rp23xx_gpio_dev.c 改 pintype 时只动
 * PADS 的上拉位和 SIO 方向位，不碰 IO_BANK0 的 FUNCSEL。复位后 FUNCSEL
 * = 0x1f(NULL)，pad 压根没接到 SIO，GPIOC_READ 永远读到 0。
 *
 * 用法：
 *   /mnt/xipfs/encprobe                 采样 60 秒，日志 /mnt/xipfs/ENCLOG
 *   /mnt/xipfs/encprobe 120             采样 120 秒
 *
 * 输出同时写串口（人看得见）和文件（rpfm_fs get 取回来）。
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
#ifndef GPIO_OUTPUT_PIN
#  define GPIO_OUTPUT_PIN 3
#endif

#define PIN_CLK   18
#define PIN_DT    19
#define PIN_SW    22

#define IO_BANK0_BASE     0x40028000ul
#define IO_BANK0_CTRL(n)  (IO_BANK0_BASE + 0x004ul + (n) * 8ul)
#define PADS_BANK0_BASE   0x40038000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x004ul + (n) * 4ul)

#define PAD_ISO     (1u << 8)
#define PAD_OD      (1u << 7)
#define PAD_IE      (1u << 6)
#define PAD_PUE     (1u << 3)
#define PAD_PDE     (1u << 2)
#define PAD_SCHMITT (1u << 1)
#define FUNCSEL_SIO 5

static inline uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

static FILE *s_log;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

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

static void pin_funcsel_sio(int pin)
{
  wr32(IO_BANK0_CTRL(pin), (rd32(IO_BANK0_CTRL(pin)) & ~0x1ful) | FUNCSEL_SIO);
}

static void pad_input_pullup(int pin)
{
  wr32(PADS_BANK0_PAD(pin), PAD_IE | PAD_PUE | PAD_SCHMITT);
  pin_funcsel_sio(pin);
}

static void pad_output(int pin)
{
  wr32(PADS_BANK0_PAD(pin), PAD_IE | PAD_SCHMITT);
  pin_funcsel_sio(pin);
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

static void write_pin(int fd, bool v)
{
  if (fd >= 0)
    {
      ioctl(fd, GPIOC_WRITE, v ? 1ul : 0ul);
    }
}

/* 驱动成高再回读。返回 1 = 线是自由的，0 = 被外部拉低。 */
static int line_test(int fd, int pin, const char *name)
{
  int back;

  ioctl(fd, GPIOC_SETPINTYPE, (unsigned long)GPIO_OUTPUT_PIN);
  pad_output(pin);
  write_pin(fd, true);

  usleep(2000);
  back = read_pin(fd);

  /* 换成输入带上拉，之后采样用这个状态 */
  ioctl(fd, GPIOC_SETPINTYPE, (unsigned long)GPIO_INPUT_PIN_PULLUP);
  pad_input_pullup(pin);
  usleep(2000);

  logf_("  %s: drive high -> read back %d  %s\n", name, back,
        back == 1 ? "(line free)" : "(HELD LOW externally)");

  return back;
}

int main(int argc, char **argv)
{
  static const int   pins[3] = { PIN_CLK, PIN_DT, PIN_SW };
  static const char *names[3] = { "CLK", "DT", "SW" };
  int fd[3];
  int secs = 60;
  int i;
  int prev = -1;
  int changes = 0;
  uint32_t t0;
  uint32_t hist[3][2];

  if (argc > 1)
    {
      secs = atoi(argv[1]);
      if (secs <= 0 || secs > 600)
        {
          secs = 60;
        }
    }

  memset(hist, 0, sizeof(hist));

  s_log = fopen("/mnt/xipfs/ENCLOG", "wb");
  if (s_log == NULL)
    {
      printf("encprobe: open /mnt/xipfs/ENCLOG failed: %d (logging to console only)\n", errno);
    }

  logf_("encprobe: CLK=%d DT=%d SW=%d, sampling %d s\n",
        PIN_CLK, PIN_DT, PIN_SW, secs);

  for (i = 0; i < 3; i++)
    {
      char path[32];

      snprintf(path, sizeof(path), "/dev/gpio%d", pins[i]);

      fd[i] = open(path, O_RDONLY);
      if (fd[i] < 0)
        {
          logf_("  %s: open %s failed: %d\n", names[i], path, errno);
        }
    }

  logf_("-- line test --\n");
  for (i = 0; i < 2; i++)          /* SW 是按键，不做驱动测试 */
    {
      if (fd[i] >= 0)
        {
          line_test(fd[i], pins[i], names[i]);
        }
    }

  for (i = 0; i < 3; i++)
    {
      if (fd[i] >= 0)
        {
          ioctl(fd[i], GPIOC_SETPINTYPE, (unsigned long)GPIO_INPUT_PIN_PULLUP);
          pad_input_pullup(pins[i]);
        }
    }

  logf_("-- sampling (turn the knob now) --\n");

  t0 = now_ms();

  while ((uint32_t)(now_ms() - t0) < (uint32_t)secs * 1000u)
    {
      int cur = 0;

      for (i = 0; i < 3; i++)
        {
          int v = read_pin(fd[i]);

          if (v < 0)
            {
              v = 0;
            }

          hist[i][v]++;
          cur = (cur << 1) | v;
        }

      if (cur != prev)
        {
          if (prev >= 0)
            {
              changes++;
            }

          logf_("[%6lu ms] CLK=%d DT=%d SW=%d  (raw 0x%x)\n",
                (unsigned long)(now_ms() - t0),
                (cur >> 2) & 1, (cur >> 1) & 1, cur & 1, cur);
          prev = cur;
        }

      usleep(5 * 1000);
    }

  logf_("-- summary --\n");
  for (i = 0; i < 3; i++)
    {
      logf_("  %s: low=%lu high=%lu\n", names[i],
            (unsigned long)hist[i][0], (unsigned long)hist[i][1]);
    }

  logf_("  width changes: %d\n", changes);
  logf_("  verdict: %s\n",
        changes == 0
          ? "NO ELECTRICAL CHANGE -- the knob's signal never reached these pins"
          : "line is alive");

  for (i = 0; i < 3; i++)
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

  printf("encprobe: log at /mnt/xipfs/ENCLOG\n");
  return 0;
}
