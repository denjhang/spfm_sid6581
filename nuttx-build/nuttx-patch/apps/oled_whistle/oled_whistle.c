/****************************************************************************
 * oled_whistle.c - 试三种「让面板发声」的路子，比谁最响
 *
 * 背景（实测现象）：
 *   白屏时能听到一个非常高频、刺耳的声音，远比我们调制出来的低音更响。
 *   那个刺耳音是模块上升压（电荷泵/DC-DC）的开关频率 —— 全屏白时负载
 *   电流最大，开关纹波最强，所以最响。
 *
 *   之前 oled_music 做的是「对比度调制」：0x81 反复在 0xff/0x00 之间跳。
 *   那是给这个开关频率做幅度调制，听到的是边带（低音），音量自然小。
 *
 * 这个程序试三条路，让耳朵判断哪条能把那个响的载体变成音阶：
 *
 *   scan           慢速扫 0xD5（内部振荡器分频/频率）。如果刺耳音的音高
 *                  跟着变，说明载体频率可调 —— 那就直接调它出音阶，
 *                  音量会远大于现在的低音。
 *
 *   gate <hz>      用 0xAE/0xAF 按 hz 把整屏开/关。这等于把最响的那部分
 *                  整个切掉再放开，调制幅度比对比度 0xff/0x00 大得多。
 *
 *   contrast <hz>  现在 oled_music 用的办法，作为对照。
 *
 *   d5 <hz>        直接按 hz 在 0xD5 = 0x50 / 0xf0 之间跳（载体频率调制）。
 *
 * 安全性：0xAE/0xAF 高频反复和 0xD5 大幅摆动都会给面板一点应力，
 * 所以默认只跑 3 秒，结束一律恢复到出厂值 0xD5 = 0x50、0x81 = 0x7f、
 * 显示打开。别改成长时间连跑。
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh1107.h"

/* RP2350 固定 150 MHz，一个 nop 循环约 15~20 ns，1 µs 约 50~65 次。 */

static volatile unsigned long g_spin_per_us = 60;

static inline void spin_us(unsigned long us)
{
  unsigned long n = us * g_spin_per_us;

  while (n-- > 0)
    {
      __asm__ volatile ("nop");
    }
}

/****************************************************************************
 * 收尾：把面板恢复到出厂设置
 ****************************************************************************/

static void restore(void)
{
  ow_oled_cmd3(0xd5, 0x50);      /* 时钟分频/振荡频率，参考代码原值 */
  ow_oled_cmd3(0x81, 0x7f);      /* 对比度原值 */
  ow_oled_send_cmd(0xaf);        /* 显示打开 */
}

/****************************************************************************
 * scan：慢速扫 0xD5，听音高变不变
 ****************************************************************************/

static void do_scan(void)
{
  unsigned v;

  printf("oled_whistle: scanning 0xd5 (oscillator) 0x00..0xf0\n");
  printf("  listen: does the piercing pitch move with the value?\n");

  ow_oled_full();

  for (v = 0; v <= 0xf0; v += 0x10)
    {
      printf("  d5 = 0x%02x\n", v);
      ow_oled_cmd3(0xd5, (unsigned char)v);
      spin_us(500000);          /* 0.5 s 每个值 */
    }

  restore();
  printf("oled_whistle: scan done, restored\n");
}

/****************************************************************************
 * 一个音的通用调制循环
 *
 * mode 0: 对比度 0xff / 0x00
 * mode 1: 显示开 / 关（0xaf / 0xae）
 * mode 2: 振荡器 0x50 / 0xf0
 ****************************************************************************/

static void modulate(unsigned hz, unsigned ms, int mode)
{
  unsigned long period_us;
  unsigned long half_us;
  unsigned long total_us;
  unsigned long t;

  if (hz == 0)
    {
      return;
    }

  period_us = 1000000UL / hz;
  half_us   = period_us / 2;

  if (half_us < 80)
    {
      return;                 /* 比一次事务还短，没意义 */
    }

  total_us = (unsigned long)ms * 1000UL;

  for (t = 0; t < total_us; t += period_us)
    {
      switch (mode)
        {
          case 1:
            ow_oled_send_cmd(0xaf);
            spin_us(half_us);
            ow_oled_send_cmd(0xae);
            spin_us(half_us);
            break;

          case 2:
            ow_oled_cmd3(0xd5, 0x50);
            spin_us(half_us);
            ow_oled_cmd3(0xd5, 0xf0);
            spin_us(half_us);
            break;

          default:
            ow_oled_cmd3(0x81, 0xff);
            spin_us(half_us);
            ow_oled_cmd3(0x81, 0x00);
            spin_us(half_us);
            break;
        }
    }
}

/****************************************************************************
 * 音阶，用来做三种方式的 A/B 对比
 ****************************************************************************/

static const unsigned short g_scale[] =
{
  262, 294, 330, 349, 392, 440, 494,
  523, 587, 659, 698, 784, 880, 988, 1046,
};

static void do_scale(int mode)
{
  unsigned i;

  ow_oled_full();

  for (i = 0; i < sizeof(g_scale) / sizeof(g_scale[0]); i++)
    {
      printf("  %u Hz\n", (unsigned)g_scale[i]);
      modulate(g_scale[i], 400, mode);
      spin_us(40000);
    }
}

/****************************************************************************
 * main
 ****************************************************************************/

int main(int argc, char **argv)
{
  const char *what = (argc > 1) ? argv[1] : "scan";
  int mode;
  unsigned hz = 0;
  unsigned ms = 3000;

  if (argc > 2)
    {
      hz = (unsigned)atoi(argv[2]);
    }

  if (strcmp(what, "gate") == 0)
    {
      mode = 1;
    }
  else if (strcmp(what, "d5") == 0)
    {
      mode = 2;
    }
  else if (strcmp(what, "contrast") == 0)
    {
      mode = 0;
    }
  else
    {
      mode = -1;                /* scan */
    }

  if (ow_oled_init() < 0)
    {
      return 1;
    }

  /* 先铺满白：电荷泵满负荷，载体最响。对比才公平。 */

  ow_oled_full();

  if (mode < 0)
    {
      do_scan();
    }
  else if (hz != 0)
    {
      printf("oled_whistle: %s %u Hz for %u ms\n", what, hz, ms);
      modulate(hz, ms, mode);
      restore();
    }
  else
    {
      printf("oled_whistle: %s over the scale, 400 ms each\n", what);
      do_scale(mode);
      restore();
    }

  printf("oled_whistle: done\n");
  ow_oled_close();
  return 0;
}
