/****************************************************************************
 * oled_console.c - SH1107 128x128 text console, as a hot-loaded ELF app
 *
 * Everything the screen does lives in this file.  Nothing here needs a
 * firmware reflash: change the font, the line width, the scroll direction or
 * the rotation and you rebuild this 4 KB module, put it on the board and run
 * it.  The firmware only provides /dev/i2c0.
 *
 * Usage:
 *
 *   oled_console                      built-in demo text, rotation 0
 *   oled_console <file>               display a file, rotation 0
 *   oled_console <file> <rot>         rotation 0 / 90 / 180 / 270
 *
 * Rotation is a runtime argument on purpose.  It is the thing you change
 * most often while mounting a panel, and it must not cost a rebuild.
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

/****************************************************************************
 * Geometry
 ****************************************************************************/

#define OLED_ADDR    0x3c
#define OLED_W       128
#define OLED_PAGES   16
#define OLED_FB_LEN  (OLED_PAGES * OLED_W)

/* 5x7 glyph in a 6x8 cell: 128/6 = 21 columns, 128/8 = 16 rows. */

#define CELL_W       6
#define CELL_H       8
#define COLS         (OLED_W / CELL_W)      /* 21 */
#define ROWS         (OLED_W / CELL_H)      /* 16 */

/* Scrollback: enough history that a long log keeps its last screenful. */

#define MAX_LINES    64
#define LINE_LEN     40

/****************************************************************************
 * State (static: the ELF task stack is 2 KB)
 ****************************************************************************/

static int      s_fd = -1;
static int      s_rot;                      /* 0 / 90 / 180 / 270 */
static uint8_t  s_fb[OLED_FB_LEN];
static uint8_t  s_shadow[OLED_FB_LEN];
static char     s_lines[MAX_LINES][LINE_LEN];
static int      s_nlines;

/****************************************************************************
 * Transport
 ****************************************************************************/

static int oled_write(const uint8_t *buf, size_t len)
{
  struct i2c_msg_s msg;
  struct i2c_transfer_s xfer;

  memset(&msg, 0, sizeof(msg));

  msg.addr      = OLED_ADDR;
  msg.frequency = 400000;    /* must be non-zero, see the baseline doc */
  msg.flags     = 0;
  msg.buffer    = (uint8_t *)buf;
  msg.length    = len;

  xfer.msgv = &msg;
  xfer.msgc = 1;

  return ioctl(s_fd, I2CIOC_TRANSFER, (unsigned long)&xfer);
}

static int oled_cmd(uint8_t c)
{
  uint8_t b[2] = { 0x00, c };
  return oled_write(b, 2);
}

static int oled_page(uint8_t page, const uint8_t *d)
{
  static uint8_t buf[1 + OLED_W];

  oled_cmd((uint8_t)(0xb0 | page));
  oled_cmd((uint8_t)(0x10 | 0));
  oled_cmd((uint8_t)(0x00 | 0));

  buf[0] = 0x40;
  memcpy(buf + 1, d, OLED_W);
  return oled_write(buf, 1 + OLED_W);
}

/****************************************************************************
 * Drawing: logical (x,y) -> physical (page,col,bit)
 *
 * The logical canvas is always 128x128 with text running left to right.  The
 * rotation maps that onto the panel, so mounting the panel in another
 * orientation is a command-line argument rather than a code change.
 ****************************************************************************/

static void set_pixel(int x, int y)
{
  int page;
  int col;
  int bit;

  if (x < 0 || x >= OLED_W || y < 0 || y >= OLED_W)
    {
      return;
    }

  switch (s_rot)
    {
      case 90:
        page = x >> 3;
        col  = OLED_W - 1 - y;
        bit  = x & 7;
        break;

      case 180:
        page = (OLED_W - 1 - y) >> 3;
        col  = OLED_W - 1 - x;
        bit  = (OLED_W - 1 - y) & 7;
        break;

      case 270:
        page = (OLED_W - 1 - x) >> 3;
        col  = y;
        bit  = (OLED_W - 1 - x) & 7;
        break;

      default:
        page = y >> 3;
        col  = x;
        bit  = y & 7;
        break;
    }

  if (page < 0 || page >= OLED_PAGES || col < 0 || col >= OLED_W)
    {
      return;
    }

  /* Page mode: each byte is 8 vertical pixels, bit 0 at the top. */

  s_fb[page * OLED_W + col] |= (uint8_t)(1u << bit);
}

static void draw_char(int x, int y, char c)
{
  int idx = font_index(c);
  int col;
  int row;

  if (idx < 0)
    {
      return;                 /* unknown glyph draws nothing, never a block */
    }

  for (col = 0; col < 5; col++)
    {
      uint8_t bits = FONT6X8[idx][col];

      for (row = 0; row < 7; row++)
        {
          if (bits & (1 << row))
            {
              set_pixel(x + col, y + row);
            }
        }
    }
}

static void draw_line(int x, int y, const char *s, int maxchars)
{
  int n = 0;

  while (*s != '\0' && n < maxchars)
    {
      draw_char(x + n * CELL_W, y, *s);
      s++;
      n++;
    }
}

/****************************************************************************
 * Text model: wrap into s_lines, keep only the last ROWS for display
 ****************************************************************************/

static void push_char_to_lines(int idx, int pos, char c)
{
  if (idx < MAX_LINES && pos < LINE_LEN - 1)
    {
      s_lines[idx][pos] = c;
      s_lines[idx][pos + 1] = '\0';
    }
}

static void add_text(const char *text)
{
  int idx = 0;
  int pos = 0;
  int col = 0;

  s_nlines = 0;
  s_lines[0][0] = '\0';

  while (*text != '\0')
    {
      char c = *text++;

      if (c == '\r')
        {
          continue;
        }

      if (c == '\n')
        {
          if (idx < MAX_LINES - 1)
            {
              idx++;
            }

          pos = 0;
          col = 0;

          if (idx < MAX_LINES)
            {
              s_lines[idx][0] = '\0';
            }

          continue;
        }

      /* Wrap: a full line starts a new one, preserving the character. */

      if (col >= COLS)
        {
          if (idx < MAX_LINES - 1)
            {
              idx++;
            }

          pos = 0;
          col = 0;

          if (idx < MAX_LINES)
            {
              s_lines[idx][0] = '\0';
            }
        }

      push_char_to_lines(idx, pos, c);
      pos++;
      col++;
    }

  s_nlines = idx + 1;
  if (s_nlines > MAX_LINES)
    {
      s_nlines = MAX_LINES;
    }
}

/****************************************************************************
 * Init
 ****************************************************************************/

static int oled_init(void)
{
  static const uint8_t seq[] =
  {
    0xae,
    0xd5, 0x50,
    0xa8, 0x7f,
    0xd3, 0x00,
    0x40,
    0x8d, 0x14,       /* charge pump: without this the panel is black */
    0x20, 0x02,
    0xa0,
    0xc0,
    0xda, 0x12,
    0x81, 0x7f,
    0xd9, 0x22,
    0xdb, 0x37,
    0xa4,
    0xa6,
    0xaf,
  };

  size_t i;

  s_fd = open("/dev/i2c0", O_RDWR);
  if (s_fd < 0)
    {
      printf("oled_console: open /dev/i2c0 failed: %d\n", errno);
      return -1;
    }

  for (i = 0; i < sizeof(seq); i++)
    {
      if (oled_cmd(seq[i]) < 0)
        {
          printf("oled_console: init cmd %zu failed: %d\n", i, errno);
          close(s_fd);
          s_fd = -1;
          return -1;
        }
    }

  return 0;
}

/****************************************************************************
 * Push: only send pages whose bytes actually changed
 ****************************************************************************/

static int push_frame(void)
{
  int page;
  int sent = 0;

  for (page = 0; page < OLED_PAGES; page++)
    {
      const uint8_t *src = s_fb + page * OLED_W;
      uint8_t *shadow = s_shadow + page * OLED_W;

      if (memcmp(shadow, src, OLED_W) == 0)
        {
          continue;
        }

      if (oled_page((uint8_t)page, src) < 0)
        {
          return -1;
        }

      memcpy(shadow, src, OLED_W);
      sent++;
    }

  return sent;
}

/****************************************************************************
 * Input
 ****************************************************************************/

static int read_file(const char *path, char *out, int cap)
{
  int fd;
  int total = 0;
  int n;

  fd = open(path, O_RDONLY);
  if (fd < 0)
    {
      return -errno;
    }

  while (total < cap - 1)
    {
      n = read(fd, out + total, cap - 1 - total);
      if (n <= 0)
        {
          break;
        }

      total += n;
    }

  close(fd);
  out[total] = '\0';
  return total;
}

int main(int argc, char **argv)
{
  static char text[MAX_LINES * LINE_LEN];
  int first;
  int i;

  if (argc > 2)
    {
      int r = atoi(argv[2]);

      if (r == 90 || r == 180 || r == 270)
        {
          s_rot = r;
        }
    }

  if (argc > 1)
    {
      int n = read_file(argv[1], text, sizeof(text));

      if (n < 0)
        {
          printf("oled_console: %s: %d\n", argv[1], -n);
          return 1;
        }

      printf("oled_console: read %d bytes from %s\n", n, argv[1]);
    }
  else
    {
      snprintf(text, sizeof(text),
               "NuttX on RP2350\n"
               "SH1107 128x128 via /dev/i2c0\n"
               "\n"
               "This text is long on purpose so that wrapping and scrolling "
               "can be seen: it keeps going past the end of the line and past "
               "the bottom of the screen.\n"
               "\n"
               "rotation is an argument\n"
               "try: oled_console /mnt/xipfs/ps 90\n"
               "     oled_console /mnt/xipfs/ps 180\n"
               "     oled_console /mnt/xipfs/ps 270\n"
               "\n"
               "end of demo\n");
    }

  add_text(text);

  if (oled_init() < 0)
    {
      return 1;
    }

  memset(s_fb, 0, sizeof(s_fb));
  memset(s_shadow, 0, sizeof(s_shadow));

  /* Show the last ROWS lines: that is the scroll, done at compose time so it
   * is cheap and has no scroll artefacts to debug.
   */

  first = s_nlines > ROWS ? s_nlines - ROWS : 0;

  for (i = 0; i < ROWS; i++)
    {
      int li = first + i;

      if (li < s_nlines)
        {
          draw_line(0, i * CELL_H, s_lines[li], COLS);
        }
    }

  i = push_frame();
  if (i < 0)
    {
      printf("oled_console: push failed: %d\n", errno);
      close(s_fd);
      return 1;
    }

  printf("oled_console: rot=%d lines=%d shown=%d pages=%d\n",
         s_rot, s_nlines, s_nlines - first, i);

  close(s_fd);
  return 0;
}
