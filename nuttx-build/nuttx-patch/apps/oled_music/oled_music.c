/****************************************************************************
 * oled_music.c - 让 SH1107 面板自己发出声音
 *
 * 原理不是"驱动扬声器"，是利用面板本身的机电耦合：
 *
 *   SH1107 的 VCC 由模块上的开关电源（电荷泵）产生，输出端是 MLCC。
 *   陶瓷电容在交变电场下有压电效应，会随负载电流机械振动、发出声音。
 *
 *   对比度寄存器 0x81 直接控制 segment 电流源的大小。所以反复改变对比度，
 *   就是反复改变整屏的负载电流，也就反复激励了那些电容 —— 于是能听到音调。
 *
 * 两个前提：
 *   1. 屏幕必须先铺满白色。像素全亮时负载电流最大，调制幅度才最大。
 *      这就是 --test 自检时白屏啸叫特别响的原因。
 *   2. 刷新要足够快。一次设置对比度只需一次 3 字节 I2C 事务：
 *        [0x00, 0x81, value]     控制字节 + 命令 + 参数
 *      400 kHz 下 3 字节约 68 µs，所以能覆盖到 kHz 级的调制频率。
 *
 * 这玩意儿的天性（不是 bug，是物理限制）：
 *   - 音量极小，正常桌面距离勉强能听
 *   - 音色完全由面板机械谐振决定，改不了
 *   - 低频发闷、贴近面板谐振点（几 kHz）最响，再高就衰减
 *   - 屏幕会跟着闪，因为对比度确实在变
 *
 * 用法：
 *   oled_music                  弹一个 C 大调音阶（C4 到 C6）
 *   oled_music <spin>           同上，手工指定自旋系数（默认 60）
 *   oled_music <spin> <hz>      只发一个音，持续 3 秒，用来校准音准
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh1107.h"

/****************************************************************************
 * 自旋系数：每微秒空转多少次
 *
 * RP2350 固定 150 MHz，一个 nop 循环体 2~3 个周期，约 15~20 ns，
 * 所以 1 µs 大约 50~65 次。写 60，音不准就用命令行参数调：
 * 听上去偏高就把系数调大，偏低就调小。
 ****************************************************************************/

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
 * 设置对比度：一次 3 字节事务
 ****************************************************************************/

static void set_contrast(uint8_t v)
{
  om_oled_cmd3(0x81, v);
}

/****************************************************************************
 * 发一个音
 *
 * 半个周期点亮、半个周期压暗。音高 = 调制频率的 1/2 —— 一个完整的
 * "亮-暗" 才是一个声波周期。
 ****************************************************************************/

static void play(unsigned hz, unsigned ms)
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

  if (half_us < 70)
    {
      /* 比一次 I2C 事务还短就没意义了，直接跳过 */
      return;
    }

  total_us = (unsigned long)ms * 1000UL;

  for (t = 0; t < total_us; t += period_us)
    {
      set_contrast(0xff);
      spin_us(half_us);
      set_contrast(0x00);
      spin_us(half_us);
    }

  /* 停在中间亮度，别让屏幕一直全黑 */

  set_contrast(0x7f);
}

/****************************************************************************
 * C 大调音阶，C4 到 C6
 ****************************************************************************/

static const unsigned short g_scale[] =
{
  262, 294, 330, 349, 392, 440, 494,   /* C4 D4 E4 F4 G4 A4 B4 */
  523, 587, 659, 698, 784, 880, 988,   /* C5 ...                */
  1046,                                 /* C6                    */
};

int main(int argc, char **argv)
{
  unsigned i;

  if (argc > 1)
    {
      long v = atol(argv[1]);

      if (v > 0)
        {
          g_spin_per_us = (unsigned long)v;
        }
    }

  if (om_oled_init() < 0)
    {
      return 1;
    }

  /* 铺满白色：负载电流最大，调制幅度最大 */

  om_oled_full();

  if (argc > 2)
    {
      unsigned hz = (unsigned)atoi(argv[2]);

      printf("oled_music: spin=%lu single %u Hz for 3 s\n",
             g_spin_per_us, hz);
      play(hz, 3000);
      om_oled_close();
      return 0;
    }

  printf("oled_music: spin=%lu scale %u notes\n",
         g_spin_per_us, (unsigned)(sizeof(g_scale) / sizeof(g_scale[0])));

  for (i = 0; i < sizeof(g_scale) / sizeof(g_scale[0]); i++)
    {
      printf("  %u Hz\n", (unsigned)g_scale[i]);
      play(g_scale[i], 400);
      spin_us(60000);          /* 60 ms 音符间隔 */
    }

  printf("oled_music: done\n");

  om_oled_close();
  return 0;
}
