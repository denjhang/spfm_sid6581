#!/usr/bin/env python3
"""Bound the I2C FIFO waits so a stuck slave can never hang the CPU.

The defect
==========

arch/arm/src/rp23xx/rp23xx_i2c.c, rp23xx_i2c_send():

    for (i = 0; i < msg->length - 1; i++)
      {
        while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
                 & RP23XX_I2C_IC_STATUS_TFNF))
          ;
        ...
      }

Both that loop and the identical one just before the final byte spin with
no bound and no sleep.  If the slave holds SCL low - a loose jumper, a
brown-out on the panel, a device that is simply slow to release the bus -
the CPU never leaves.  The result is an oled_ui task that never returns
from ioctl(I2CIOC_TRANSFER): the panel freezes on its last frame and the
app is stuck for good.  That is the "freeze", not a reboot.

Note what this spin is NOT: it is not inside a critical section.  The
enter_critical_section() in this file only wraps the last byte (line 493)
and the receive path.  So interrupts still run and the watchdog thread
still gets scheduled.  An earlier note claimed otherwise; it was wrong.
See docs/NuttX_整机重启排查.md section 4.

The fix
=======

Replace both waits with a bounded poll.  A healthy FIFO drains in a few
microseconds, so the bound is two orders of magnitude of slack: 10 ms.
On expiry we return -ETIMEDOUT, which makes ioctl(I2CIOC_TRANSFER) fail;
sh1107_page.c already has a three-strike breaker and a one-second retry,
so the visible effect is "one frame dropped, retry in a second" instead
of "app stuck forever".

Time base: RP23XX_TIMER_TIMERAWL (0x400b0028), the 1 MHz free-running
hardware counter.  It is a plain MMIO read, so it keeps counting even
with interrupts off - which is exactly why it is used instead of
clock_gettime() here.
"""
import io
import sys

I2C_C = "/home/administrator/nuttx-ws/nuttx/arch/arm/src/rp23xx/rp23xx_i2c.c"

MARKER = "/* bounded FIFO wait, see nuttx-patch/rp23xx_i2c_fifo_bound.py */"

HELPER = """
/* Bounded FIFO wait.

 * Returns 0 when the transmit FIFO has room, -ETIMEDOUT otherwise.  The
 * unbounded `while (!(STATUS & TFNF));` that used to live here never
 * returned if the slave held SCL low, which froze the whole application.
 *
 * TIMERAWL is the 1 MHz free-running hardware counter; reading it does not
 * depend on interrupts or on the scheduler tick, so the bound holds even in
 * a critical section.
 */

#define RP23XX_TIMERAWL  (RP23XX_TIMER0_BASE + 0x28)
#define I2C_FIFO_WAIT_US 10000

static int rp23xx_i2c_wait_tfnf(struct rp23xx_i2cdev_s *priv)
{
  uint32_t start = getreg32(RP23XX_TIMERAWL);

  while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
           & RP23XX_I2C_IC_STATUS_TFNF))
    {
      if ((uint32_t)(getreg32(RP23XX_TIMERAWL) - start) > I2C_FIFO_WAIT_US)
        {
          return -ETIMEDOUT;
        }
    }

  return OK;
}
"""

OLD_SEND = """static int rp23xx_i2c_send(struct rp23xx_i2cdev_s *priv, int last)
{
  struct i2c_msg_s *msg = priv->msgs;
  ssize_t i;
  irqstate_t flags;

  DEBUGASSERT(msg != NULL);

  for (i = 0; i < msg->length - 1; i++)
    {
      while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
               & RP23XX_I2C_IC_STATUS_TFNF))
        ;

      i2c_reg_write(priv, RP23XX_I2C_IC_DATA_CMD_OFFSET,
                    (uint32_t)msg->buffer[i]);
    }

  while (!(i2c_reg_read(priv, RP23XX_I2C_IC_STATUS_OFFSET)
           & RP23XX_I2C_IC_STATUS_TFNF))
    ;
"""

NEW_SEND = """static int rp23xx_i2c_send(struct rp23xx_i2cdev_s *priv, int last)
{
  struct i2c_msg_s *msg = priv->msgs;
  ssize_t i;
  irqstate_t flags;
  int ret;

  DEBUGASSERT(msg != NULL);

  for (i = 0; i < msg->length - 1; i++)
    {
      ret = rp23xx_i2c_wait_tfnf(priv);
      if (ret < 0)
        {
          return ret;
        }

      i2c_reg_write(priv, RP23XX_I2C_IC_DATA_CMD_OFFSET,
                    (uint32_t)msg->buffer[i]);
    }

  ret = rp23xx_i2c_wait_tfnf(priv);
  if (ret < 0)
    {
      return ret;
    }
"""


def main():
    s = io.open(I2C_C, encoding="utf-8").read()

    if MARKER in s:
        print("  rp23xx_i2c.c: already patched")
        return

    assert OLD_SEND in s, "send() body not found - upstream changed?"

    # Insert the helper right before rp23xx_i2c_send()'s comment block so it
    # lands after i2c_reg_read()/i2c_reg_write() and after RP23XX_TIMER0_BASE
    # is available (it comes in through rp23xx_memorymap.h via chip.h).
    anchor = """/****************************************************************************
 * Name: rp23xx_i2c_send
"""
    assert anchor in s, "send() header comment not found"
    s = s.replace(anchor, MARKER + HELPER + "\n" + anchor, 1)

    s = s.replace(OLD_SEND, NEW_SEND, 1)

    # rp23xx_i2c_receive() has the same shape for the TX FIFO?  No - it fills
    # DATA_CMD without waiting on TFNF, so nothing to do there.

    io.open(I2C_C, "w", encoding="utf-8", newline="\n").write(s)
    print("  rp23xx_i2c.c: FIFO wait bounded to 10 ms")


if __name__ == "__main__":
    sys.exit(main())
