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

/* 解码表照抄 PaulStoffregen/Encoder（MegaMIDI 用的就是它，硬件实测十几年）。
 *
 * 索引 = (本次AB << 2) | 上次AB，AB = (CLK << 1) | DT，值 = 四分之一步。
 *
 * 和原来那张 4x4 表的关键差别只有一条：**漏采中间态时不再丢弃**。
 * 原来 00 -> 11 返回 0，等于"这一格没发生"；采样点挂在 I2C 段之间，
 * 间隔本来就不均匀，手慢转时很容易正好跳过 01。丢掉的那一格就再也补不
 * 回来了 —— 表现就是"扭一下没反应，再扭一下才过去"，末端最明显因为那里
 * 转得最慢。这张表在同一位置给的是 +2/-2（"assume pin1 edges only"），
 * 漏一个中间态照样把整格算上。
 *
 *           新   新   旧   旧
 *           pin2 pin1 pin2 pin1  值
 *           0    0    0    0      0
 *           0    0    0    1     +1
 *           0    0    1    0     -1
 *           0    0    1    1     +2   <- 跳过了一个中间态
 *           0    1    0    0     -1
 *           0    1    0    1      0
 *           0    1    1    0     -2   <- 跳过了一个中间态
 *           0    1    1    1     +1
 *           1    0    0    0     +1
 *           1    0    0    1     -2
 *           1    0    1    0      0
 *           1    0    1    1     -1
 *           1    1    0    0     +2
 *           1    1    0    1     -1
 *           1    1    1    0     +1
 *           1    1    1    1      0
 */

static const int8_t g_quad[16] =
{
   0, +1, -1, +2,
  -1,  0, -2, +1,
  +1, -2,  0, -1,
  +2, -1, +1,  0,
};

/* EC11 一格机械定位 = 一个完整四相周期 = 4 个四分之一步。
 *
 * 关键在于这张表是**路径积分**：把一格的四次跳变加起来一定等于 ±4，
 * 与中途有没有漏采无关。举例，顺时针一圈 11→01→00→10→11：
 *
 *     11→01  idx=7   +1
 *     01→00  idx=1   +1
 *     00→10  idx=8   +1
 *     10→11  idx=14  +1      合计 +4
 *
 * 如果漏采了 01，只看到 11→00→10→11：
 *
 *     11→00  idx=3   +2      （"跳过了一个中间态"的补偿项）
 *     00→10  idx=8   +1
 *     10→11  idx=14  +1      合计 +4，一格仍然是一格
 *
 * 所以阈值必须是 4。旧代码阈值写 2、表里把跳态判 0，一格平均只累积到 2，
 * 看起来能用，但漏采不均匀时就会"扭一下动、扭一下不动" —— 显示在列表
 * 末端被注意到，只是因为那里手转得最慢、漏采最不均匀。
 *
 * 位置 s_pos 是四分之一步的整数累计，s_emitted 记已上报的整数，
 * 差值 /4 就是要补的事件数；余数留在账上，下一格继续凑，永不丢账。 */

#define QUARTERS_PER_DETENT 4

static uint8_t s_prev_ab = 3;      /* 上拉，两相都高 */
static int32_t s_pos;              /* 累计四分之一步 */
static int32_t s_emitted;          /* 已经发出去的四分之一步 */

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

/* 采样一次，返回"应当上报、但还没上报"的格数（-N..+N）。
 *
 * 位置 s_pos 是四分之一步的累计整数；s_emitted 记录已经换算成事件报出去
 * 的四分之一步。两者之差就是欠账：(s_pos - s_emitted) / 4 就是该发的格数，
 * 余数留在账上，下一格继续凑 —— 这就是原来 s_accum = 0 硬清零丢掉的东西。
 *
 * 一格里如果只采到 3 个四分之一步（漏了一个），账上少 1，下一格自然补齐；
 * 如果能采到 5 个（抖动多一个），账上多 1，下一格少算 1。长期不失步。
 */

int enc_poll(void)
{
  uint8_t ab;
  int d;
  int32_t due;
  int32_t steps;

  if (s_fd[0] < 0 || s_fd[1] < 0)
    {
      return 0;
    }

  ab = (uint8_t)((read_pin(s_fd[0]) << 1) | read_pin(s_fd[1]));

  if (ab != s_prev_ab)
    {
      d = g_quad[((unsigned)ab << 2) | s_prev_ab];
      s_prev_ab = ab;
      s_pos += d;
    }

  due = s_pos - s_emitted;

  if (due >= QUARTERS_PER_DETENT)
    {
      steps = due / QUARTERS_PER_DETENT;
      s_emitted += steps * QUARTERS_PER_DETENT;
      return (int)steps;
    }

  if (due <= -QUARTERS_PER_DETENT)
    {
      steps = due / QUARTERS_PER_DETENT;   /* 负数向零截断，正好 */
      s_emitted += steps * QUARTERS_PER_DETENT;
      return (int)steps;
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
  int k;

  if (step == 0)
    {
      return;
    }

  /* 一次可能欠好几格（快转），逐格入队，别把 N 压成 1 丢掉其余的。 */

  for (k = 0; k < (step > 0 ? step : -step); k++)
    {
      int h = s_q_head;
      int n = (h + 1) % ENC_Q_LEN;

      if (n == s_q_tail)      /* 队列满就丢，绝不阻塞刷屏路径 */
        {
          return;
        }

      s_q[h] = step > 0 ? 1 : -1;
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
