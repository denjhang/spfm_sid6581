/****************************************************************************
 * oled_sh1107.c - SH1107 128x128 over /dev/i2c0, as a hot-loaded ELF app
 *
 * This is the port of rp2350/src/oled.c (branch wip/hotload-v1.11) from the
 * bare-metal pico-sdk to NuttX.  Only the transport changed: instead of
 * i2c_write_timeout_us() it issues I2CIOC_TRANSFER on /dev/i2c0.  Everything
 * that made the bare-metal version work is kept verbatim, because each of
 * those details was arrived at by watching the panel stay black:
 *
 *   1. 0x8D,0x14 -- charge pump on.  Without it the panel is black and
 *      reports nothing.
 *   2. Column address is two commands (0x10|hi, 0x00|lo).  SH1107 is not an
 *      SSD1306; there is no 16-bit column address write.
 *   3. A page is sent as one 128-byte run.  An earlier version capped the
 *      run at 64 and then asked for 128, so the whole screen got zero bytes
 *      written -- the panel showed power-on RAM noise.
 *   4. 0xA8,0x7F (1/128 duty) and 0xDA,0x12 (COM pins) must not be changed.
 *
 * No reflash is involved: put this ELF on the board and run it.  Printing is
 * the whole point here, so the program draws whatever it is given on argv.
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>

#include <nuttx/i2c/i2c_master.h>

#include "oled_font.h"

#define OLED_ADDR    0x3c
#define OLED_W       128
#define OLED_PAGES   16
#define OLED_FB_LEN  (OLED_PAGES * OLED_W)

static int s_fd = -1;

/****************************************************************************
 * Transport
 ****************************************************************************/

static int oled_write(const uint8_t *buf, size_t len)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;

  memset(&msg, 0, sizeof(msg));
  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;    /* must be set: 0 makes the driver pick a clock
                              * divisor from garbage and long runs abort */
  msg.flags     = 0;
  msg.buffer    = (uint8_t *)buf;
  msg.length    = len;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  return ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

static int oled_cmd(uint8_t c)
{
  uint8_t b[2] = { 0x00, c };    /* control byte 0x00 = command */
  return oled_write(b, 2);
}

/* One run of pixel data on one page: control byte 0x40 then n data bytes. */

static int oled_data(uint8_t page, uint8_t col, const uint8_t *d, uint32_t n)
{
  /* Static, not on the stack: the ELF task stack is CONFIG_ELF_STACKSIZE
   * (2048 bytes on this board) and a 129-byte frame on top of the caller's
   * already leaves very little room.
   */

  static uint8_t buf[1 + OLED_W];

  if (n == 0 || n > OLED_W)
    {
      return -EINVAL;
    }

  /* Page mode: 0xB0|page selects the page, then the column as two nibbles. */

  oled_cmd((uint8_t)(0xb0 | page));
  oled_cmd((uint8_t)(0x10 | (col >> 4)));
  oled_cmd((uint8_t)(0x00 | (col & 0x0f)));

  buf[0] = 0x40;
  memcpy(buf + 1, d, n);
  return oled_write(buf, n + 1);
}

/****************************************************************************
 * Init
 ****************************************************************************/

static int oled_init(void)
{
  static const uint8_t seq[] =
  {
    0xae,             /* display off                          */
    0xd5, 0x50,       /* clock divide                         */
    0xa8, 0x7f,       /* 1/128 duty                           */
    0xd3, 0x00,       /* display offset 0                     */
    0x40,             /* start line 0                         */
    0x8d, 0x14,       /* charge pump ON -- the black screen    */
    0x20, 0x02,       /* page addressing mode                 */
    0xa0,             /* segment remap                        */
    0xc0,             /* COM scan direction                   */
    0xda, 0x12,       /* COM pins                             */
    0x81, 0x7f,       /* contrast                             */
    0xd9, 0x22,       /* precharge                            */
    0xdb, 0x37,       /* VCOMH                                */
    0xa4,             /* display follows RAM                  */
    0xa6,             /* normal, not inverted                 */
    0xaf,             /* display on                           */
  };

  size_t i;

  s_fd = open("/dev/i2c0", O_RDWR);
  if (s_fd < 0)
    {
      printf("oled: open /dev/i2c0 failed: %d\n", errno);
      return -errno;
    }

  for (i = 0; i < sizeof(seq); i++)
    {
      if (oled_cmd(seq[i]) < 0)
        {
          printf("oled: init command %zu (0x%02x) failed: %d\n",
                 i, seq[i], errno);
          close(s_fd);
          s_fd = -1;
          return -errno;
        }
    }

  return 0;
}

/****************************************************************************
 * Drawing
 ****************************************************************************/

/* Page-mode buffer: byte (page*128 + col), bit 0 at the top of the page. */

static void draw_char(uint8_t *fb, int x, int y, char c)
{
  int idx = font_index(c);
  int col;

  if (idx < 0)
    {
      return;              /* Unknown glyph draws nothing, not a block */
    }

  if (y < 0 || y + 8 > OLED_W)
    {
      return;
    }

  for (col = 0; col < 5; col++)
    {
      int px = x + col;
      uint8_t bits = FONT6X8[idx][col];

      if (px < 0 || px >= OLED_W)
        {
          continue;
        }

      fb[(y >> 3) * OLED_W + px] |= (uint8_t)(bits << (y & 7));

      if ((y & 7) != 0 && (y >> 3) + 1 < OLED_PAGES)
        {
          fb[((y >> 3) + 1) * OLED_W + px] |= (uint8_t)(bits >> (8 - (y & 7)));
        }
    }
}

static void draw_text(uint8_t *fb, int x, int y, const char *s)
{
  while (*s != '\0')
    {
      draw_char(fb, x, y, *s);
      x += 6;
      s++;
    }
}

int main(int argc, char **argv)
{
  /* 2 KB on a 2 KB task stack overflows before the first printf.  Frame
   * buffers live in .bss so the stack only carries locals.
   */

  static uint8_t fb[OLED_FB_LEN];
  int page;
  int i;

  memset(fb, 0, sizeof(fb));

  /* A pattern that proves each of the three failure modes is gone:
   * a full-width band (column addressing), text at the top (font), and a
   * filled column at the right edge (the 128-byte run limit).
   */

  draw_text(fb, 2, 2, "NuttX SH1107");
  draw_text(fb, 2, 12, "via /dev/i2c0");
  draw_text(fb, 2, 22, "no reflash");

  for (i = 0; i < OLED_W; i++)
    {
      fb[6 * OLED_W + i] = 0x18;    /* horizontal band on page 6 */
    }

  for (i = 0; i < OLED_PAGES; i++)
    {
      fb[i * OLED_W + 127] = 0xff;  /* right edge column */
    }

  if (argc > 1)
    {
      memset(fb, 0, sizeof(fb));
      draw_text(fb, 2, 2, argv[1]);
    }

  if (oled_init() < 0)
    {
      return 1;
    }

  for (page = 0; page < OLED_PAGES; page++)
    {
      if (oled_data((uint8_t)page, 0, fb + page * OLED_W, OLED_W) < 0)
        {
          printf("oled: page %d failed: %d\n", page, errno);
          close(s_fd);
          return 1;
        }
    }

  printf("oled: 16 pages pushed to 0x%02x\n", OLED_ADDR);
  close(s_fd);
  return 0;
}
