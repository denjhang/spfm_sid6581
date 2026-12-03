/* scrtest.c - 测 POWMAN_SCRATCH 是否跨复位保留
 *
 * 为什么需要这个：自发重启（USB 响两声）查不出原因，因为 CHIP_RESET
 * 在 up_systemreset() 之后一律读成 0x00010000(POR)，看门狗复位和软件
 * 复位分不开。如果 POWMAN_SCRATCH0..7（0x401000b0..）跨复位保留，就能
 * 在喂狗线程里每拍写一个时间戳，复位后读出来看它停在哪 —— 这是唯一
 * 能在不烧固件的前提下给"谁在动"留下证据的办法。
 *
 * 用法：
 *   scrtest write <值>    往 SCRATCH0..3 写标记
 *   scrtest               读回来
 * 复位请用 NSH 自己的 reboot，本程序**不能**调 board_reset():
 * 那个符号不在热加载模块的符号表里，引用了整个 ELF 都加载不起来
 * （NSH 只会报 command not found，看不出真因）。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#define SCRATCH0   0x401000b0u
#define SCRATCH1   0x401000b4u
#define SCRATCH2   0x401000b8u
#define SCRATCH3   0x401000bcu
#define CHIP_RESET 0x4010002cu

static void show(void)
{
  printf("SCRATCH = %08x %08x %08x %08x\n",
         *(volatile unsigned *)SCRATCH0,
         *(volatile unsigned *)SCRATCH1,
         *(volatile unsigned *)SCRATCH2,
         *(volatile unsigned *)SCRATCH3);
  printf("CHIP_RESET = %08x\n", *(volatile unsigned *)CHIP_RESET);
}

static void write_mark(unsigned v)
{
  *(volatile unsigned *)SCRATCH0 = v;
  *(volatile unsigned *)SCRATCH1 = v ^ 0x5a5a5a5au;
  *(volatile unsigned *)SCRATCH2 = 0xdeadbeefu;
  *(volatile unsigned *)SCRATCH3 = 0x12345678u;
  printf("wrote %08x %08x deadbeef 12345678\n", v, v ^ 0x5a5a5a5au);
}

int main(int argc, char **argv)
{
  if (argc > 1 && strcmp(argv[1], "write") == 0)
    {
      write_mark((unsigned)strtoul(argc > 2 ? argv[2] : "1", NULL, 0));
    }

  show();
  return 0;
}
