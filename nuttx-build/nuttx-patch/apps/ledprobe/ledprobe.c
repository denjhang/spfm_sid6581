/****************************************************************************
 * ledprobe.c - clear the LED, then watch the latch without leaving the task
 *
 * The previous attempt cleared the output latch, exited, and found the bit
 * back on by the time the next program ran -- so either something restores
 * it on task exit, or the clear never took effect and the earlier read was
 * of a different register.  This stays in the same task and polls, which
 * separates those two: a flip logged at "after clear, t=0ms" is not exit
 * related, a flip that only appears after the program returns is.
 ****************************************************************************/

#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

#define SIO_BASE         0xd0000000ul
#define SIO_GPIO_OUT     (SIO_BASE + 0x10)
#define SIO_GPIO_OUT_SET (SIO_BASE + 0x18)
#define SIO_GPIO_OUT_CLR (SIO_BASE + 0x20)
#define SIO_GPIO_OE      (SIO_BASE + 0x30)
#define SIO_GPIO_OE_CLR  (SIO_BASE + 0x40)

#define LED 25

static inline uint32_t rd(uint32_t a)          { return *(volatile uint32_t *)a; }
static inline void wr(uint32_t a, uint32_t v)  { *(volatile uint32_t *)a = v; }

int main(int argc, char **argv)
{
  uint32_t out_before = rd(SIO_GPIO_OUT);
  uint32_t prev;
  int i;
  int fd;

  printf("start OUT=0x%08lx OE=0x%08lx\n",
         (unsigned long)out_before, (unsigned long)rd(SIO_GPIO_OE));

  /* 1. black out the WS2812 chain first, so any light is the single LED */

  fd = open("/dev/leds0", O_WRONLY);
  if (fd >= 0)
    {
      uint8_t zero[16];
      memset(zero, 0, sizeof(zero));
      printf("leds0 write=%d errno=%d\n", write(fd, zero, sizeof(zero)), errno);
      close(fd);
    }

  /* 2. drive out low, then release, then prove both stuck */

  wr(SIO_GPIO_OUT_CLR, 1ul << LED);
  wr(SIO_GPIO_OE_CLR, 1ul << LED);

  prev = rd(SIO_GPIO_OUT);
  printf("cleared OUT=0x%08lx OE=0x%08lx  bit25=%lu\n",
         (unsigned long)prev, (unsigned long)rd(SIO_GPIO_OE),
         (unsigned long)((prev >> LED) & 1));

  /* 3. poll hard for three seconds.  A restore-on-exit cannot show up here. */

  for (i = 0; i < 300; i++)
    {
      uint32_t out;
      uint32_t oe;

      usleep(10000);

      out = rd(SIO_GPIO_OUT);
      oe  = rd(SIO_GPIO_OE);

      if (out != prev)
        {
          printf("  CHANGED at %d ms: OUT=0x%08lx OE=0x%08lx bit25=%lu\n",
                 i * 10, (unsigned long)out, (unsigned long)oe,
                 (unsigned long)((out >> LED) & 1));
          prev = out;
        }
    }

  printf("end   OUT=0x%08lx OE=0x%08lx\n",
         (unsigned long)rd(SIO_GPIO_OUT), (unsigned long)rd(SIO_GPIO_OE));
  return 0;
}
