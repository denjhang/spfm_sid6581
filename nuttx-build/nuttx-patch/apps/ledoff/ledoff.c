/****************************************************************************
 * ledoff.c - turn the onboard LED and the WS2812 chain off, and prove it
 *
 * Everything here is done through registers / a device node, so it is a
 * hot-loaded app: no firmware change and no reflash.
 *
 * The reason this exists rather than just `gpio -o 0 /dev/gpio25`:
 * that command writes the pin and then reads it back through SIO_GPIO_IN,
 * which reports the pad level, not the value the driver is holding.  When
 * the pad's output is disabled the readback says 0 while the LED stays lit,
 * so "Verify: Value=0" is not evidence of anything.  This prints SIO_OUT
 * and SIO_OE directly so the state of the output latch is visible.
 ****************************************************************************/

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

/* SIO register offsets, from arch/arm/src/rp23xx/hardware/rp23xx_sio.h.
 * The SET/CLR/XOR aliases do not follow one another in the order you would
 * guess: OUT is 0x10, OUT_SET 0x18, OUT_CLR 0x20; OE is 0x30, OE_SET 0x38,
 * OE_CLR 0x40.  Writing 1<<25 to 0x18 SETS the bit, which is how an earlier
 * version of this file "turned the LED off" by turning it on again.
 */

#define SIO_BASE         0xd0000000ul
#define SIO_GPIO_OUT     (SIO_BASE + 0x10)
#define SIO_GPIO_OUT_CLR (SIO_BASE + 0x20)
#define SIO_GPIO_OE      (SIO_BASE + 0x30)
#define SIO_GPIO_OE_CLR  (SIO_BASE + 0x40)

#define LED_PIN 25

static inline uint32_t rd(uint32_t a)          { return *(volatile uint32_t *)a; }
static inline void wr(uint32_t a, uint32_t v)  { *(volatile uint32_t *)a = v; }

static void show(const char *when)
{
  printf("  %-8s OUT=0x%08lx OE=0x%08lx  led25: out=%lu oe=%lu\n",
         when, (unsigned long)rd(SIO_GPIO_OUT),
         (unsigned long)rd(SIO_GPIO_OE),
         (rd(SIO_GPIO_OUT) >> LED_PIN) & 1,
         (rd(SIO_GPIO_OE)  >> LED_PIN) & 1);
}

int main(int argc, char **argv)
{
  int fd;
  uint8_t zero[16];
  int n;

  show("before");

  /* Drive the output latch low, then let go of the pad entirely so nothing
   * holds the line.  Order matters only in that the level is set before the
   * driver is disabled, so there is no moment where the pin floats high.
   */

  wr(SIO_GPIO_OUT_CLR, 1ul << LED_PIN);
  show("out=0");
  wr(SIO_GPIO_OE_CLR, 1ul << LED_PIN);
  show("oe=0");

  /* WS2812: latch all four pixels to black.  Each pixel is 4 bytes,
   * WWRRGGBB, so 16 zero bytes is black on all of them.
   */

  memset(zero, 0, sizeof(zero));
  fd = open("/dev/leds0", O_WRONLY);
  if (fd < 0)
    {
      printf("  leds0 open failed: %d\n", errno);
    }
  else
    {
      n = write(fd, zero, sizeof(zero));
      printf("  leds0 write %d bytes, errno %d\n", n, errno);
      close(fd);
    }

  return 0;
}
