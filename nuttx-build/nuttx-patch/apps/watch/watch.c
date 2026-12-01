/****************************************************************************
 * watch.c - is anything re-writing the LED output latch?
 *
 * Reads SIO_OUT every half second for six seconds and prints it whenever it
 * changes.  If the bit for GPIO25 comes back after being cleared, something
 * in the system is writing it, and this says when.
 ****************************************************************************/

#include <stdio.h>
#include <stdint.h>
#include <unistd.h>

#define SIO_GPIO_OUT (0xd0000000ul + 0x10)
#define SIO_GPIO_OE  (0xd0000000ul + 0x30)

static inline uint32_t rd(uint32_t a) { return *(volatile uint32_t *)a; }

int main(int argc, char **argv)
{
  uint32_t prev_out = rd(SIO_GPIO_OUT);
  uint32_t prev_oe  = rd(SIO_GPIO_OE);
  int i;

  printf("t=0    OUT=0x%08lx OE=0x%08lx\n",
         (unsigned long)prev_out, (unsigned long)prev_oe);

  for (i = 1; i <= 12; i++)
    {
      uint32_t out;
      uint32_t oe;

      usleep(500000);

      out = rd(SIO_GPIO_OUT);
      oe  = rd(SIO_GPIO_OE);

      if (out != prev_out || oe != prev_oe)
        {
          printf("t=%-4d OUT=0x%08lx OE=0x%08lx  (changed)\n",
                 i * 500, (unsigned long)out, (unsigned long)oe);
          prev_out = out;
          prev_oe  = oe;
        }
    }

  printf("final  OUT=0x%08lx OE=0x%08lx\n",
         (unsigned long)prev_out, (unsigned long)prev_oe);
  return 0;
}
