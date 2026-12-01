/****************************************************************************
 * oled_term.c - SH1107 128x128 上的终端（读 /dev/conmon）
 *
 * 与 oled_console 的分工：
 *
 *   /dev/conmon   内核在串口层抄一份控制台输出，什么格式都不改
 *   oled_term     这里把那份字节流当成一个真正的终端来解析
 *
 * 所以 nsh> 提示符、用户敲进去的字符（tty 回显）、ls 的输出、退格、
 * ANSI 清行/清屏/光标移动，全都按终端的规矩显示，不用上位机配合。
 *
 * 用法：
 *   oled_term            常驻，21 列 x 16 行，8x8 字体
 *   oled_term 90         旋转
 *   oled_term --once N   读 N 毫秒就退出（自检用）
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>

#include "sh1107.h"
#include "oled_font.h"

/****************************************************************************
 * 几何
 ****************************************************************************/

#define CELL_W       6
#define CELL_H       8
#define COLS         (OT_OLED_COLUMN_NUMBER / CELL_W)   /* 21 */
#define ROWS         (OT_OLED_LINE_NUMBER / CELL_H)     /* 21 */

#define MON_PATH     "/dev/conmon"

/****************************************************************************
 * 终端状态
 ****************************************************************************/

static int      s_rot;
static uint8_t  s_fb[OT_OLED_PAGE_NUMBER][OT_OLED_COLUMN_NUMBER];
static uint8_t  s_shadow[OT_OLED_PAGE_NUMBER][OT_OLED_COLUMN_NUMBER];

static char     s_screen[ROWS][COLS];
static int      s_cx;
static int      s_cy;

/* 解析状态 */

static int      s_esc;        /* 0 没有, 1 收到 ESC, 2 收到 CSI 参数中 */
static int      s_param;
static int      s_hasparam;

/****************************************************************************
 * 逻辑坐标 -> 物理 (page, col, bit)
 ****************************************************************************/

static void set_pixel(int x, int y)
{
  int page;
  int col;
  int bit;

  if (x < 0 || x >= OT_OLED_COLUMN_NUMBER || y < 0 || y >= OT_OLED_LINE_NUMBER)
    {
      return;
    }

  switch (s_rot)
    {
      case 90:
        page = x >> 3;
        col  = OT_OLED_COLUMN_NUMBER - 1 - y;
        bit  = x & 7;
        break;

      case 180:
        page = (OT_OLED_LINE_NUMBER - 1 - y) >> 3;
        col  = OT_OLED_COLUMN_NUMBER - 1 - x;
        bit  = (OT_OLED_LINE_NUMBER - 1 - y) & 7;
        break;

      case 270:
        page = (OT_OLED_COLUMN_NUMBER - 1 - x) >> 3;
        col  = y;
        bit  = (OT_OLED_COLUMN_NUMBER - 1 - x) & 7;
        break;

      default:
        page = y >> 3;
        col  = x;
        bit  = y & 7;
        break;
    }

  if (page < 0 || page >= OT_OLED_PAGE_NUMBER ||
      col < 0 || col >= OT_OLED_COLUMN_NUMBER)
    {
      return;
    }

  s_fb[page][col] |= (uint8_t)(1u << bit);
}

/* 8x8 字体：每格 8 列，每列 8 位（bit0 在最上）。
 * oled_font.h 的 FONT6X8 是 5x7，这里按 8x8 的排布取用：前 5 列有效，
 * 第 6 列留空做字距，7、8 列不用。 */

static void draw_char(int x, int y, char c)
{
  int idx = font_index(c);
  int col;
  int row;

  if (idx < 0)
    {
      return;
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

/****************************************************************************
 * 屏幕内容 -> 帧缓冲
 ****************************************************************************/

static void compose(void)
{
  int r;
  int c;

  memset(s_fb, 0, sizeof(s_fb));

  for (r = 0; r < ROWS; r++)
    {
      for (c = 0; c < COLS; c++)
        {
          char ch = s_screen[r][c];

          if (ch != '\0' && ch != ' ')
            {
              draw_char(c * CELL_W, r * CELL_H, ch);
            }
        }
    }
}

/* 只推变化的列段。
 *
 * 按页比对（memcmp 整页）已经能省掉大部分，但一页里只有一个字符变了
 * 也会重写 128 字节 = 130 次 I2C 事务。每次事务都让面板的驱动电流抖
 * 一下，连着发就是耳朵贴上去听到的那阵"咔"声。
 *
 * 所以扫到列级：找出连续变化的列段，每段只定位一次、只写这几个字节。
 * 打一个字符通常就是 6 列（一个 6x8 格子）；光标闪烁是 8 字节。
 * 没有任何列变化时一个字节都不发 —— 静止画面完全不产生 I2C 流量。
 */

static int push_diff(void)
{
  uint8_t page;
  int ntxn = 0;

  for (page = 0; page < OT_OLED_PAGE_NUMBER; page++)
    {
      int col = 0;

      if (memcmp(s_shadow[page], s_fb[page], OT_OLED_COLUMN_NUMBER) == 0)
        {
          continue;
        }

      while (col < OT_OLED_COLUMN_NUMBER)
        {
          int start;
          int end;

          /* 跳过相同的列 */

          while (col < OT_OLED_COLUMN_NUMBER &&
                 s_shadow[page][col] == s_fb[page][col])
            {
              col++;
            }

          if (col >= OT_OLED_COLUMN_NUMBER)
            {
              break;
            }

          start = col;

          /* 吃掉这一段连续不同的列 */

          while (col < OT_OLED_COLUMN_NUMBER &&
                 s_shadow[page][col] != s_fb[page][col])
            {
              col++;
            }

          end = col - 1;

          ot_oled_page_range(page, s_fb[page],
                             (uint8_t)start, (uint8_t)end);

          memcpy(&s_shadow[page][start], &s_fb[page][start],
                 (size_t)(end - start + 1));

          ntxn += 2 + (end - start + 1);   /* 2 条定位 + 数据 */
        }
    }

  return ntxn;
}

static void flush(void)
{
  compose();
  push_diff();
}

/* 把屏幕内容写进文件，不是写串口 —— 串口就是 /dev/conmon 的来源，
 * 往那儿写等于把自己的输出又喂回给自己，画面会一直自我翻滚。
 * 验收时用 rpfm_fs get 把这个文件拿回来看。 */

#define DUMP_PATH "/mnt/xipfs/TERMLOG"

static void dump_screen(void)
{
  char line[COLS + 8];
  int fd;
  int r;

  fd = open(DUMP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0)
    {
      return;
    }

  for (r = 0; r < ROWS; r++)
    {
      int n = snprintf(line, sizeof(line), "|%.*s|\n", COLS, s_screen[r]);

      if (n > 0)
        {
          write(fd, line, n);
        }
    }

  snprintf(line, sizeof(line), "cx=%d cy=%d\n", s_cx, s_cy);
  write(fd, line, strlen(line));
  close(fd);
}

/****************************************************************************
 * 终端操作
 ****************************************************************************/

static void clear_screen(void)
{
  memset(s_screen, ' ', sizeof(s_screen));
  s_cx = 0;
  s_cy = 0;
}

static void scroll_up(void)
{
  memmove(s_screen[0], s_screen[1], (ROWS - 1) * COLS);
  memset(s_screen[ROWS - 1], ' ', COLS);
}

static void newline(void)
{
  s_cx = 0;
  s_cy++;

  if (s_cy >= ROWS)
    {
      scroll_up();
      s_cy = ROWS - 1;
    }
}

static void putch(char c)
{
  if (s_cx >= COLS)
    {
      newline();
    }

  s_screen[s_cy][s_cx++] = c;

  if (s_cx >= COLS)
    {
      newline();
    }
}

static void backspace(void)
{
  if (s_cx > 0)
    {
      s_cx--;
    }
  else if (s_cy > 0)
    {
      s_cy--;
      s_cx = COLS - 1;
    }

  s_screen[s_cy][s_cx] = ' ';
}

/* CSI 终结符 */

static void csi_final(char f)
{
  int n = s_hasparam ? s_param : 1;

  if (n <= 0)
    {
      n = 1;
    }

  switch (f)
    {
      case 'K':                      /* 清行 */
        if (s_param == 0 || !s_hasparam)
          {
            int c;
            for (c = s_cx; c < COLS; c++) s_screen[s_cy][c] = ' ';
          }
        else if (s_param == 1)
          {
            int c;
            for (c = 0; c <= s_cx && c < COLS; c++) s_screen[s_cy][c] = ' ';
          }
        else
          {
            memset(s_screen[s_cy], ' ', COLS);
          }
        break;

      case 'J':                      /* 清屏 */
        if (s_param == 2 || s_param == 3)
          {
            clear_screen();
          }
        else
          {
            int r;
            int c;

            for (c = s_cx; c < COLS; c++) s_screen[s_cy][c] = ' ';
            for (r = s_cy + 1; r < ROWS; r++)
              {
                memset(s_screen[r], ' ', COLS);
              }
          }
        break;

      case 'A':                      /* 上移 */
        s_cy -= n;
        if (s_cy < 0) s_cy = 0;
        break;

      case 'B':                      /* 下移 */
        s_cy += n;
        if (s_cy >= ROWS) s_cy = ROWS - 1;
        break;

      case 'C':                      /* 右移 */
        s_cx += n;
        if (s_cx >= COLS) s_cx = COLS - 1;
        break;

      case 'D':                      /* 左移 */
        s_cx -= n;
        if (s_cx < 0) s_cx = 0;
        break;

      case 'H':
      case 'f':                      /* 光标定位，1 起 */
        s_cy = (s_hasparam ? s_param : 1) - 1;
        s_cx = 0;
        if (s_cy < 0) s_cy = 0;
        if (s_cy >= ROWS) s_cy = ROWS - 1;
        break;

      default:
        break;                       /* 颜色、属性一律忽略 */
    }

  s_esc = 0;
  s_param = 0;
  s_hasparam = 0;
}

/* 喂一个字节进终端。返回 1 表示画面需要重画。 */

static int term_feed(char c)
{
  if (s_esc == 1)
    {
      if (c == '[')
        {
          s_esc = 2;
          s_param = 0;
          s_hasparam = 0;
          return 0;
        }

      s_esc = 0;
      return 0;
    }

  if (s_esc == 2)
    {
      if (c >= '0' && c <= '9')
        {
          s_param = s_param * 10 + (c - '0');
          s_hasparam = 1;
          return 0;
        }

      if (c == ';')
        {
          s_param = 0;
          s_hasparam = 0;
          return 0;
        }

      csi_final(c);
      return 1;
    }

  switch (c)
    {
      case 0x1b:
        s_esc = 1;
        return 0;

      case '\r':
        s_cx = 0;
        return 0;

      case '\n':
        newline();
        return 1;

      case '\b':
      case 0x7f:
        backspace();
        return 1;

      case '\t':
        {
          int next = (s_cx / 8 + 1) * 8;
          while (s_cx < next && s_cx < COLS)
            {
              putch(' ');
            }
          return 1;
        }

      default:
        if ((unsigned char)c < 0x20)
          {
            return 0;
          }

        putch(c);
        return 1;
    }
}

/****************************************************************************
 * main
 ****************************************************************************/

/* `kill` 在这套配置下没有默认动作（CONFIG_SIG_DEFAULT=n），所以
 * 不回处理信号就永远退不出去，同一个 /dev/conmon 上越积越多读者。 */

static volatile sig_atomic_t s_quit;

static void term_signal(int signo)
{
  s_quit = 1;
}

int main(int argc, char **argv)
{
  char buf[64];
  int once_ms = 0;
  int dump = 0;
  int contrast = -1;
  int chargepump = -1;
  int fd;
  int i;

  for (i = 1; i < argc; i++)
    {
      if (strcmp(argv[i], "--once") == 0 && i + 1 < argc)
        {
          once_ms = atoi(argv[++i]);
        }
      else if (strcmp(argv[i], "--dump") == 0)
        {
          dump = 1;
        }
      else if (strcmp(argv[i], "--contrast") == 0 && i + 1 < argc)
        {
          contrast = (int)strtol(argv[++i], NULL, 0);
        }
      else if (strcmp(argv[i], "--chargepump") == 0 && i + 1 < argc)
        {
          chargepump = (int)strtol(argv[++i], NULL, 0);
        }
      else if (atoi(argv[i]) == 90 || atoi(argv[i]) == 180 ||
               atoi(argv[i]) == 270)
        {
          s_rot = atoi(argv[i]);
        }
    }

  if (ot_oled_init() < 0)
    {
      return 1;
    }

  /* 啸叫可以靠这两档压。顺序无所谓，都在 0xaf 之后发也能生效。 */

  if (contrast >= 0)
    {
      ot_oled_set_contrast((uint8_t)contrast);
    }

  if (chargepump >= 0)
    {
      ot_oled_set_chargepump((uint8_t)chargepump);
    }

  signal(SIGINT, term_signal);
  signal(SIGTERM, term_signal);
  signal(SIGHUP, term_signal);

  clear_screen();
  flush();

  fd = open(MON_PATH, O_RDONLY | O_NONBLOCK);
  if (fd < 0)
    {
      printf("oled_term: open %s: %d\n", MON_PATH, errno);
      ot_oled_close();
      return 1;
    }

  printf("oled_term: %dx%d, rot=%d, contrast=%d, pump=%d, source %s\n",
         COLS, ROWS, s_rot, contrast, chargepump, MON_PATH);

  /* 起手先清一次：/dev/conmon 里是开机以来的历史，直接倒出来会把
   * 启动日志全糊在屏幕上。清空后再跟新的。 */

  {
    char junk[128];
    while (read(fd, junk, sizeof(junk)) > 0)
      {
      }
  }

  {
    int elapsed = 0;
    int dirty = 0;

    for (; !s_quit; )
      {
        ssize_t n = read(fd, buf, sizeof(buf));

        if (n > 0)
          {
            int k;

            for (k = 0; k < n; k++)
              {
                if (term_feed(buf[k]))
                  {
                    dirty = 1;
                  }
              }

            elapsed = 0;
            continue;
          }

        if (n < 0 && errno == EINTR)
          {
            continue;               /* 信号处理函数已经置了 s_quit */
          }

        if (n < 0 && errno != EAGAIN)
          {
            printf("oled_term: read: %d\n", errno);
            break;
          }

        if (dirty)
          {
            flush();
            dirty = 0;

            if (dump)
              {
                dump_screen();
              }
          }

        usleep(50 * 1000);
        elapsed += 50;

        if (once_ms > 0 && elapsed >= once_ms)
          {
            break;
          }
      }
  }

  flush();
  close(fd);
  ot_oled_close();

  printf("oled_term: exit\n");
  return 0;
}
