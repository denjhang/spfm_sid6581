/* wdtest.c - 验证 usbguard 的硬件看门狗到底会不会真的复位芯片
 *
 * 背景：屏幕会随机"整机重启"（USB 响两声、uptime 归零）。怀疑对象是
 * boards/arm/rp23xx/common/src/rp23xx_usbguard.c 里的 10 秒看门狗
 * （USBGUARD_WDT_TIMEOUT_MS 10000，每 1 秒喂一次）。
 *
 * 用法：
 *   wdtest          只读状态，绝不复位，安全
 *   wdtest hang     关中断空转 12 秒。看门狗若真在跑，第 10 秒整机硬复位
 *                   （这就复现了"USB 响两声"）；若没在跑则 12 秒后正常退出。
 *
 * 两个坑，都踩过了：
 *
 *   1. **不能数循环当计时。** 第一版写 `for (i<30000000)` 以为能跑 15 秒，
 *      实际不到 1 秒就出来了，"看门狗没武装"那个结论是假的。
 *   2. **关中断时不能用 clock_gettime。** 它的时基靠 tick，中断关了时间
 *      就不走了。这里直接读 RP2350 的硬件 TIMER0（1 MHz 自由计数器，
 *      MMIO 读不依赖中断）。
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <nuttx/timers/watchdog.h>

#define WD_PATH          "/dev/watchdog0"

/* RP2350 TIMER0: TIMERAWL 是 32 位只读的低位计数，1 MHz */
#define TIMER0_TIMERAWL  0x400b0028u

#define CHIP_RESET_REG   0x4010002cu

static void wd_info(void)
{
  struct watchdog_status_s st;
  int fd = open(WD_PATH, O_RDONLY);

  if (fd < 0)
    {
      printf("open %s: %d\n", WD_PATH, errno);
      return;
    }

  memset(&st, 0, sizeof(st));

  if (ioctl(fd, WDIOC_GETSTATUS, (unsigned long)&st) < 0)
    {
      printf("WDIOC_GETSTATUS failed: %d\n", errno);
    }
  else
    {
      printf("watchdog: flags=0x%08lx timeout=%lu ms timeleft=%lu ms "
             "running=%d\n",
             (unsigned long)st.flags,
             (unsigned long)st.timeout,
             (unsigned long)st.timeleft,
             (st.flags & WDFLAGS_ACTIVE) != 0 ? 1 : 0);
    }

  close(fd);
}

static unsigned timer_us(void)
{
  return *(volatile unsigned *)TIMER0_TIMERAWL;
}

static void wd_hang(void)
{
  unsigned t0;
  unsigned el;

  printf("interrupts off for 12 s now; a watchdog armed at 10 s resets "
         "the chip\n");

  t0 = timer_us();

  __asm__ __volatile__ ("cpsid i" ::: "memory");

  do
    {
      el = timer_us() - t0;
    }
  while (el < 12000000u);

  __asm__ __volatile__ ("cpsie i" ::: "memory");

  printf("survived %u.%03u s with interrupts off -> watchdog did NOT fire\n",
         el / 1000000u, (el % 1000000u) / 1000u);
}

int main(int argc, char **argv)
{
  (void)argv;

  wd_info();

  if (argc > 1 && strcmp(argv[1], "hang") == 0)
    {
      wd_hang();
    }

  printf("CHIP_RESET=%08x\n", *(volatile unsigned *)CHIP_RESET_REG);
  return 0;
}
