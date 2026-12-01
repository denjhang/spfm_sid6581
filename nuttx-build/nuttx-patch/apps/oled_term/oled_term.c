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

/* 只推变化的页。
 *
 * 曾经试过再细一层：扫到列级，只写连续变化的列段（一个字符 6 列），
 * 想把事务数从 130 降到 8。**上板后出现裂开的不完整的字，已退回。**
 * 原因不能确定，最可能是页地址模式的自动递增列在这些模块上不可靠：
 * 先定一页一次写满 128 字节是对的（参考代码一直是这么做的），
 * 但把一个页拆成几段、每段重新定列，段与段之间的落点会错位，
 * 表现就是文字被横向切开。
 *
 * 所以这里保持整页写：只跳过完全没变的页，变了的页整页重写。
 */

static int push_diff(void)
{
  uint8_t page;
  int npushed = 0;

  for (page = 0; page < OT_OLED_PAGE_NUMBER; page++)
    {
      if (memcmp(s_shadow[page], s_fb[page], OT_OLED_COLUMN_NUMBER) != 0)
        {
          ot_oled_page(page, s_fb[page]);
          memcpy(s_shadow[page], s_fb[page], OT_OLED_COLUMN_NUMBER);
          npushed++;
        }
    }

  return npushed;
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

  /* 起手必须真清一次面板。
   *
   * 只靠 flush() 是不够的：清屏后 s_fb 和 s_shadow 都是全 0，
   * 差异刷新会认为"没有任何变化"，一个字节都不发。于是上电后 GRAM 里的
   * 随机内容、或者上一个 app（oled_console / 上一个 oled_term）留下的
   * 字，会和新的文字叠在一起 —— 屏幕上就是"裂开的不完整的字"。
   *
   * ot_oled_clear() 是整屏 16 页全写 0，一次 2000 多个事务（约 50 ms），
   * 只在启动时做一次；之后靠整页差异刷新。 */

  ot_oled_clear();
  memset(s_shadow, 0, sizeof(s_shadow));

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
