/* enc.c - 旋转编码器（GPIO18=CLK, GPIO19=DT, GPIO22=SW）
 *
 * 接法（全部内部上拉，低有效）：
 *
 *     CLK -> GPIO18     DT -> GPIO19     SW -> GPIO22     GND -> GND
 *
 * 每相到 GND 并一颗 100 nF 是硬件去抖；软件这边还有一档四状态表，
 * 触点抖动不会变成跳格。
 *
 * 用 /dev/gpioN 而不是改固件：注册时 GPIO 驱动不碰 pad，第一次
 * GPIOC_SETPINTYPE 才把脚配成输入带上拉。所以编码器插不插都不影响别的外设。
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>

#include <nuttx/ioexpander/gpio.h>

#include "enc.h"

#ifndef GPIO_INPUT_PIN_PULLUP
#  define GPIO_INPUT_PIN_PULLUP 1
#endif

#define PIN_CLK   18
#define PIN_DT    19
#define PIN_SW    22

/* RP2350 的寄存器直写。
 *
 * 内核的 /dev/gpioN 下半截（rp23xx_gpio_dev.c）改 pintype 时只动 PADS 的上拉
 * 位和 SIO 的方向位，**不碰 IO_BANK0 的 FUNCSEL**。复位后 FUNCSEL = 0x1f
 * (NULL)，也就是说这颗 pad 根本没接到 SIO，GPIOC_READ 读 SIO_GPIO_IN 永远
 * 得到 0。这就是旋钮"完全没用"的第二个原因：即使是修好了 read() 的 EOF 问题，
 * 三根线也全是常量。
 *
 * 输出脚没这个问题，因为 gpio_write 会走 rp23xx_gpio_init() 顺便设 FUNCSEL。
 * 输入脚没有这条路径，所以只能在这里补。
 */

#define IO_BANK0_BASE    0x40028000ul
#define IO_BANK0_CTRL(n) (IO_BANK0_BASE + 0x004ul + (n) * 8ul)
#define PADS_BANK0_BASE  0x40038000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x004ul + (n) * 4ul)

#define PAD_ISO   (1u << 8)   /* 隔离：必须清 */
#define PAD_OD    (1u << 7)   /* 输出禁止：输入时置 1 */
#define PAD_IE    (1u << 6)   /* 输入使能 */
#define PAD_PUE   (1u << 3)
#define PAD_PDE   (1u << 2)
#define PAD_SCHMITT (1u << 1) /* 施密特触发，机械触点必需 */
#define FUNCSEL_SIO 5

static inline uint32_t rd32(uint32_t a)
{
  return *(volatile uint32_t *)a;
}

static inline void wr32(uint32_t a, uint32_t v)
{
  *(volatile uint32_t *)a = v;
}

/* 把一颗 pad 接成 SIO 输入带上拉。幂等。 */
static void pin_to_sio_input(int pin)
{
  wr32(PADS_BANK0_PAD(pin),
       PAD_IE | PAD_PUE | PAD_SCHMITT);   /* 清 ISO / OD / PDE */

  wr32(IO_BANK0_CTRL(pin),
       (rd32(IO_BANK0_CTRL(pin)) & ~0x1ful) | FUNCSEL_SIO);
}

static int s_fd[3] = { -1, -1, -1 };

/* 四状态表：把 (上次AB, 这次AB) 映射成 -1/0/+1。
 * 只认合法的一步（00->01->11->10 循环），跳两步说明漏了中间态，丢弃。 */

static const int8_t g_quad[16] =
{
   0, -1,  1,  0,
   1,  0,  0, -1,
  -1,  0,  0,  1,
   0,  1, -1,  0,
};

#define ENC_STEPS_PER_DETENT 2

static uint8_t s_prev_ab = 3;      /* 上拉，两相都高 */
static int     s_accum;

static int open_pin(int pin)
{
  char path[32];
  int fd;
  unsigned long type = GPIO_INPUT_PIN_PULLUP;

  snprintf(path, sizeof(path), "/dev/gpio%d", pin);

  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      printf("enc: open %s: %d\n", path, errno);
      return -1;
    }

  if (ioctl(fd, GPIOC_SETPINTYPE, type) < 0)
    {
      printf("enc: %s setpintype: %d\n", path, errno);
      close(fd);
      return -1;
    }

  /* 内核只配了上拉和方向，FUNCSEL 还是 NULL，补上 */
  pin_to_sio_input(pin);

  return fd;
}

/* 必须用 GPIOC_READ，不能用 read()。
 *
 * NuttX 的 gpio_read() 在 filep->f_pos > 0 时直接返回 0（EOF），也就是同一个
 * fd 只能成功读到一次电平，之后永远返回 0 字节。之前用 read() 的写法在
 * enc_open() 里读了一次之后，所有后续读都是失败路径，read_pin() 一律返回 1
 * —— 旋钮永远看到 CLK=1 DT=1 SW=1，一个边沿都不会产生，所以"完全没用"。
 *
 * GPIOC_READ 直接调 go_read，不参与文件位置。
 */

static int read_pin(int fd)
{
  bool v = true;

  if (fd < 0)
    {
      return 1;
    }

  if (ioctl(fd, GPIOC_READ, (unsigned long)(uintptr_t)&v) < 0)
    {
      return 1;
    }

  return v ? 1 : 0;
}

int enc_open(void)
{
  s_fd[0] = open_pin(PIN_CLK);
  s_fd[1] = open_pin(PIN_DT);
  s_fd[2] = open_pin(PIN_SW);

  if (s_fd[0] < 0 || s_fd[1] < 0)
    {
      printf("enc: CLK/DT unavailable, knob disabled\n");
    }

  s_prev_ab = (uint8_t)((read_pin(s_fd[0]) << 1) | read_pin(s_fd[1]));

  printf("enc: CLK=%d DT=%d SW=%d\n",
         read_pin(s_fd[0]), read_pin(s_fd[1]), read_pin(s_fd[2]));

  return (s_fd[0] >= 0 && s_fd[1] >= 0) ? 0 : -1;
}

void enc_close(void)
{
  int i;

  for (i = 0; i < 3; i++)
    {
      if (s_fd[i] >= 0)
        {
          close(s_fd[i]);
          s_fd[i] = -1;
        }
    }
}

int enc_poll(void)
{
  uint8_t ab;
  int d;

  if (s_fd[0] < 0 || s_fd[1] < 0)
    {
      return 0;
    }

  ab = (uint8_t)((read_pin(s_fd[0]) << 1) | read_pin(s_fd[1]));

  if (ab == s_prev_ab)
    {
      return 0;
    }

  d = g_quad[(s_prev_ab << 2) | ab];
  s_prev_ab = ab;

  if (d == 0)
    {
      return 0;
    }

  /* 一格机械定位通常走 4 个合法边沿，但也有只走 2 个的型号。
   * 阈值放在 2，一格仍然只算一步；转得快时也跟得上。 */

  s_accum += d;

  if (s_accum >= ENC_STEPS_PER_DETENT)
    {
      s_accum = 0;
      return 2;
    }

  if (s_accum <= -ENC_STEPS_PER_DETENT)
    {
      s_accum = 0;
      return -2;
    }

  return 0;
}

int enc_sw_pressed(void)
{
  return read_pin(s_fd[2]) == 0;
}

/****************************************************************************
 * 采样点：挂在刷屏的空隙里
 *
 * 为什么不能靠 sleep 做定时：这颗固件的系统 tick 是 10 ms
 * （CONFIG_USEC_PER_TICK=10000），nxsched_usleep() 实际是
 * ticksleep(USEC2TICK(usec))，所以 usleep(500) 被取整成 **0 个 tick**，
 * 立刻返回；usleep(5000) 也是 1 个 tick = 10 ms。也就是说在这个系统上
 * 根本拿不到亚毫秒的睡眠粒度，起一个"500 µs 采样线程"只会变成空转，
 * 而单核情况下空转就是在偷 UI 的时间。
 *
 * 真正的空隙在刷屏里：一页 16 段 I2C，每段 200 µs 左右，段与段之间
 * 刚好是采样点。所以 sh1107_page.c 每发一段之前调一次 enc_pump_hw()，
 * 采样率自然变成 ~5 kHz，而且完全不占额外 CPU。
 *
 * 转得快时一格只有几百微秒的边沿，这个采样率的余量是十几倍。
 ****************************************************************************/

#define ENC_Q_LEN 32

static int s_q[ENC_Q_LEN];
static int s_q_head;      /* 生产者写 */
static int s_q_tail;      /* 消费者写 */

void enc_pump_hw(void)
{
  int step = enc_poll();

  if (step == 0)
    {
      return;
    }

  int h = s_q_head;
  int n = (h + 1) % ENC_Q_LEN;

  if (n != s_q_tail)      /* 队列满就丢新的，绝不阻塞刷屏路径 */
    {
      s_q[h] = step;
      s_q_head = n;
    }
}

int enc_step_pop(void)
{
  int t = s_q_tail;
  int v;

  if (t == s_q_head)
    {
      return 0;
    }

  v = s_q[t];
  s_q_tail = (t + 1) % ENC_Q_LEN;
  return v > 0 ? 1 : -1;
}

/* 画面完全静止时没有刷屏，也就没有采样点，却恰恰是"慢慢转一格"的时候。
 * 这段用 clock_gettime 做忙采样，长度由调用方给（主循环给 500 µs）。
 *
 * 循环里**不能**用 usleep 让出 CPU：这颗固件的 tick 是 10 ms，
 * USEC2TICK 向上取整，usleep(50) 也会变成 1 个 tick = 10 ms，
 * 一个"500 µs 采样窗"就膨胀成 10 ms，把主循环拖到 100 Hz。 */
void enc_burst_us(int us)
{
  struct timespec ts;
  int64_t end;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  end = (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 + us;

  for (;;)
    {
      enc_pump_hw();

      clock_gettime(CLOCK_MONOTONIC, &ts);
      if ((int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 >= end)
        {
          break;
        }
    }
}
