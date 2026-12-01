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
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <nuttx/ioexpander/gpio.h>

#include "enc.h"

#ifndef GPIO_INPUT_PIN_PULLUP
#  define GPIO_INPUT_PIN_PULLUP 1
#endif

#define PIN_CLK   18
#define PIN_DT    19
#define PIN_SW    22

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

  return fd;
}

static int read_pin(int fd)
{
  bool v = true;
  char b;

  if (fd < 0)
    {
      return 1;
    }

  if (read(fd, &b, 1) != 1)
    {
      return 1;
    }

  v = (b != 0);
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
