/****************************************************************************
 * oled_console.c - SH1107 128x128 文本控制台（热加载 ELF app）
 *
 * 显示驱动在 sh1107.c，那是参考代码的逐行移植：每次 I2C 事务只发一个
 * 数据字节，和 C51 / STM32 / Arduino 三份参考完全一致。
 *
 * 这个文件只负责：把文本按 21 列折行、只显示最后 16 行、把字写进
 * 16 个页缓冲，然后整页整页地推给面板。
 *
 * 用法：
 *   oled_console                  内置示例文本，旋转 0
 *   oled_console <file>           显示文件，旋转 0
 *   oled_console <file> <rot>     旋转 0 / 90 / 180 / 270
 *   oled_console --test           自检图案：每页一条横线 + 页号
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include "sh1107.h"
#include "oled_font.h"

/****************************************************************************
 * 几何：5x7 字形放在 6x8 的格子里
 ****************************************************************************/

#define CELL_W       6
#define CELL_H       8
#define COLS         (OLED_COLUMN_NUMBER / CELL_W)   /* 21 */
#define ROWS         (OLED_LINE_NUMBER / CELL_H)     /* 16 */

#define MAX_LINES    64
#define LINE_LEN     40

static int      s_rot;
static uint8_t  s_fb[OLED_PAGE_NUMBER][OLED_COLUMN_NUMBER];
static char     s_lines[MAX_LINES][LINE_LEN];
static int      s_nlines;

/****************************************************************************
 * 逻辑坐标 -> 物理 (page, col, bit)
 *
 * 逻辑画布永远是 128x128、文字从左到右。旋转只影响落点，不改排版。
 ****************************************************************************/

static void set_pixel(int x, int y)
{
  int page;
  int col;
  int bit;

  if (x < 0 || x >= OLED_COLUMN_NUMBER || y < 0 || y >= OLED_LINE_NUMBER)
    {
      return;
    }

  switch (s_rot)
    {
      case 90:
        page = x >> 3;
        col  = OLED_COLUMN_NUMBER - 1 - y;
        bit  = x & 7;
        break;

      case 180:
        page = (OLED_LINE_NUMBER - 1 - y) >> 3;
        col  = OLED_COLUMN_NUMBER - 1 - x;
        bit  = (OLED_LINE_NUMBER - 1 - y) & 7;
        break;

      case 270:
        page = (OLED_COLUMN_NUMBER - 1 - x) >> 3;
        col  = y;
        bit  = (OLED_COLUMN_NUMBER - 1 - x) & 7;
        break;

      default:
        page = y >> 3;
        col  = x;
        bit  = y & 7;
        break;
    }

  if (page < 0 || page >= OLED_PAGE_NUMBER ||
      col < 0 || col >= OLED_COLUMN_NUMBER)
    {
      return;
    }

  s_fb[page][col] |= (uint8_t)(1u << bit);
}

static void draw_char(int x, int y, char c)
{
  int idx = font_index(c);
  int col;
  int row;

  if (idx < 0)
    {
      return;                 /* 表外字符画空白，绝不画实心块 */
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
 * 文本模型：折行存进 s_lines
 ****************************************************************************/

static void add_text(const char *text)
{
  int idx = 0;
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

          col = 0;
          s_lines[idx][0] = '\0';
          continue;
        }

      if (col >= COLS)
        {
          if (idx < MAX_LINES - 1)
            {
              idx++;
            }

          col = 0;
          s_lines[idx][0] = '\0';
        }

      if (col < LINE_LEN - 1)
        {
          s_lines[idx][col]     = c;
          s_lines[idx][col + 1] = '\0';
        }

      col++;
    }

  s_nlines = idx + 1;
}

/****************************************************************************
 * 屏幕：整页推送
 ****************************************************************************/

static void push_all(void)
{
  uint8_t page;

  for (page = 0; page < OLED_PAGE_NUMBER; page++)
    {
      oled_page(page, s_fb[page]);
    }
}

/****************************************************************************
 * 自检图案：每页全亮，只在该页第 page*8 列留一条暗缝。
 *
 * 16 页各有一条暗缝，位置从第 0 列等差排到第 120 列。屏上是 16 条宽带，
 * 每条带里一道缺口 —— 缺口位置和页号一致就说明页寻址全对；某两页缺口
 * 跑错位置、或者某条带宽窄不一，就是那一页的数据没写完整。
 ****************************************************************************/

static void draw_selftest(void)
{
  uint8_t page;
  uint8_t column;

  for (page = 0; page < OLED_PAGE_NUMBER; page++)
    {
      for (column = 0; column < OLED_COLUMN_NUMBER; column++)
        {
          s_fb[page][column] = 0xff;
        }

      s_fb[page][page * 8] = 0x00;
    }
}

/****************************************************************************
 * main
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
  int test = 0;
  int off = 0;
  int on = 0;
  int first;
  int i;

  if (argc > 1 && strcmp(argv[1], "--off") == 0)
    {
      off = 1;
    }
  else if (argc > 1 && strcmp(argv[1], "--on") == 0)
    {
      on = 1;
    }
  else if (argc > 1 && strcmp(argv[1], "--test") == 0)
    {
      test = 1;
    }
  else if (argc > 2)
    {
      int r = atoi(argv[2]);

      if (r == 90 || r == 180 || r == 270)
        {
          s_rot = r;
        }
    }

  if (off || on)
    {
      /* 只开设备，不发初始化命令 —— 关显示只需改 0xAE/0xAF 这一位，
       * 重跑 25 条初始化等于复位面板，屏幕会闪一下，那不叫关掉。 */

      if (oled_open() < 0)
        {
          return 1;
        }
    }
  else if (oled_init() < 0)
    {
      return 1;
    }

  if (off)
    {
      /* 0xAE 关显示：面板不再扫描，像素全灭、电荷泵空载。
       * 这是"把屏幕关掉"的正规做法 —— 比清屏省电得多，
       * 而且关掉之后那阵白屏啸叫也一起消失。
       *
       * 注意不要用 oled_clear() 代替：清屏只是把像素写成黑，
       * 面板仍然在扫描，电荷泵仍然在工作。 */

      oled_send_cmd(0xae);
      printf("oled_console: display off (0xae)\n");
      oled_close();
      return 0;
    }

  if (on)
    {
      /* 0xAF 开显示。内容还留在 GRAM 里，所以打开就是关之前那一屏。 */

      oled_send_cmd(0xaf);
      printf("oled_console: display on (0xaf)\n");
      oled_close();
      return 0;
    }

  if (test)
    {
      printf("oled_console: selftest, 16 pages of 0xff\n");

      /* 先用参考代码的 OLED_full 铺满，再整页推自检图案。
       * 两件事分开做，谁出问题一眼能分辨。 */

      oled_full();
      sleep(1);
      oled_clear();
      sleep(1);

      draw_selftest();
      push_all();
    }
  else
    {
      if (argc > 1)
        {
          int n = read_file(argv[1], text, sizeof(text));

          if (n < 0)
            {
              printf("oled_console: %s: %d\n", argv[1], -n);
              oled_close();
              return 1;
            }
        }
      else
        {
          snprintf(text, sizeof(text),
                   "NuttX on RP2350\n"
                   "SH1107 128x128 via /dev/i2c0\n"
                   "\n"
                   "This text is long on purpose so that wrapping and "
                   "scrolling can be seen: it keeps going past the end of "
                   "the line and past the bottom of the screen.\n"
                   "\n"
                   "rotation is an argument\n"
                   "try: oled_console /mnt/xipfs/ps 90\n"
                   "     oled_console /mnt/xipfs/ps 180\n"
                   "     oled_console /mnt/xipfs/ps 270\n"
                   "\n"
                   "end of demo\n");
        }

      add_text(text);

      memset(s_fb, 0, sizeof(s_fb));

      /* 只显示最后 ROWS 行 —— 滚动在排版时就算好，没有运行期滚动逻辑 */

      first = s_nlines > ROWS ? s_nlines - ROWS : 0;

      for (i = 0; i < ROWS; i++)
        {
          int li = first + i;

          if (li < s_nlines)
            {
              draw_line(0, i * CELL_H, s_lines[li], COLS);
            }
        }

      oled_clear();
      push_all();

      printf("oled_console: rot=%d lines=%d shown=%d\n",
             s_rot, s_nlines, s_nlines - first);
    }

  oled_close();
  return 0;
}
