/****************************************************************************
 * gpiodump.c - dump the registers that decide whether a pin can be driven
 *
 * hot-loaded diagnostic: no firmware change.  Prints, for a set of pins,
 * the three things that together decide the pad level:
 *
 *   SIO_GPIO_OE      -- is the output driver enabled at all
 *   SIO_GPIO_OUT     -- what the output driver is being told to drive
 *   IO_BANK0 CTRL    -- FUNCSEL: only SIO (5) routes the SIO output to the pad
 *   PADS_BANK0 PAD   -- IE/OD/PUE/PDE
 *
 * If FUNCSEL is not 5, writes to SIO_GPIO_OUT go nowhere and the pad level is
 * whatever the pad's pulls make it, which reads back as "the write did not
 * stick".
 ****************************************************************************/

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define SIO_BASE        0xd0000000ul
#define SIO_GPIO_OUT    (SIO_BASE + 0x010)
#define SIO_GPIO_OE     (SIO_BASE + 0x030)

#define IO_BANK0_BASE   0x40028000ul
#define IO_BANK0_CTRL(n) (IO_BANK0_BASE + 0x004 + (n) * 8)

#define PADS_BANK0_BASE 0x40028000ul
#define PADS_BANK0_PAD(n) (PADS_BANK0_BASE + 0x04 + (n) * 4)

static inline uint32_t rd(uint32_t a)
{
  return *(volatile uint32_t *)a;
}

static const char *funcsel_name(uint32_t f)
{
  switch (f)
    {
      case 0:  return "XIP/SPI";
      case 1:  return "SPI";
      case 2:  return "UART";
      case 3:  return "I2C";
      case 4:  return "PWM";
      case 5:  return "SIO";
      case 6:  return "PIO0";
      case 7:  return "PIO1";
      case 8:  return "PIO2";
      case 9:  return "GPCK";
      case 10: return "USB";
      default: return "?";
    }
}

int main(int argc, char **argv)
{
  uint32_t out = rd(SIO_GPIO_OUT);
  uint32_t oe  = rd(SIO_GPIO_OE);
  int pin;

  printf("SIO_OUT = 0x%08lx\n", (unsigned long)out);
  printf("SIO_OE  = 0x%08lx\n", (unsigned long)oe);

  for (pin = 0; pin < 30; pin++)
    {
      if (pin != 16 && pin != 17 && pin != 18 && pin != 19 && pin != 20 &&
          pin != 22 && pin != 25)
        {
          continue;
        }

      uint32_t ctrl = rd(IO_BANK0_CTRL(pin));
      uint32_t pad  = rd(PADS_BANK0_PAD(pin));
      uint32_t fs   = ctrl & 0x1f;

      printf("gpio%-2d OUT=%lu OE=%lu funcsel=%lu(%s) pad=0x%05lx "
             "[IE=%lu OD=%lu PUE=%lu PDE=%lu ISO=%lu]\n",
             pin,
             (out >> pin) & 1, (oe >> pin) & 1,
             (unsigned long)fs, funcsel_name(fs),
             (unsigned long)(pad & 0x1ff),
             (pad >> 6) & 1, (pad >> 7) & 1,
             (pad >> 2) & 1, (pad >> 3) & 1,
             (pad >> 8) & 1);
    }

  return 0;
}
