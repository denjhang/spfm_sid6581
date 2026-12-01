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
 *
 *   oled_console /dev/ol &        流模式：常驻，把 /dev/ol 当终端
 *   oled_console --follow <path>  强制流模式（路径不在 /dev/ 下时用）
 *
 * 流模式是为"屏幕显示 NSH 输出"准备的：
 *
 *   <任意命令> > /dev/ol
 *
 * 屏幕只重推内容真的变了的页，所以一次 ls / ps 只有两三页过 I2C，
 * 不会每行都全屏刷一遍。
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include <nuttx/fs/fs.h>
#include <sys/stat.h>

#include "sh1107.h"
#include "oled_font.h"

/****************************************************************************
 * 几何：5x7 字形放在 6x8 的格子里
 ****************************************************************************/

#define CELL_W       6
#define CELL_H       8
#define COLS         (OLED_COLUMN_NUMBER / CELL_W)   /* 21 */
#define ROWS         (OLED_LINE_NUMBER / CELL_H)     /* 16 */

#define MAX_LINES    256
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
 * 流模式：把屏幕当成一个终端
 *
 * 两个细节决定这个模式的可用性：
 *
 * 1. **只推变化的页**。一次 `ps` 输出 30 行，按全屏推是 16 页 × 130 次
 *    I2C 事务 ≈ 2080 次；按差异推通常只有 2–3 页。I2C0 上还有个面板在
 *    400 kHz 上拉线，差别是 30 ms 和 300 ms 的差别。
 *
 * 2. **自己握住 FIFO 的写端**（O_RDWR）。NuttX 的 FIFO 在没有写者时
 *    read() 返回 0（等于 EOF），而且在没有读者时 O_WRONLY 的 open 会
 *    一直阻塞。自己开 O_RDWR 同时占住两端，`ps > /dev/ol` 立刻就能打开，
 *    我们的 read 也永远不会被当成 EOF 而退出。
 ****************************************************************************/

#define STREAM_CAP   2048

static uint8_t s_shadow[OLED_PAGE_NUMBER][OLED_COLUMN_NUMBER];
static char    s_stream[STREAM_CAP + 1];
static int     s_slen;

static int push_diff(void)
{
  uint8_t page;
  int npushed = 0;

  for (page = 0; page < OLED_PAGE_NUMBER; page++)
    {
      if (memcmp(s_shadow[page], s_fb[page], OLED_COLUMN_NUMBER) != 0)
        {
          oled_page(page, s_fb[page]);
          memcpy(s_shadow[page], s_fb[page], OLED_COLUMN_NUMBER);
          npushed++;
        }
    }

  return npushed;
}

static void render_stream(void)
{
  const char *text = s_stream;
  int first;
  int i;
  int npushed;

  /* add_text 的历史容量是 MAX_LINES × COLS = 64 × 21 = 1344 字符，
   * 流缓冲比它大，所以只把最后这一段交给排版 —— 屏幕上永远是最新内容。
   */

  if (s_slen > MAX_LINES * COLS)
    {
      text = s_stream + (s_slen - MAX_LINES * COLS);
    }

  add_text(text);

  memset(s_fb, 0, sizeof(s_fb));

  first = s_nlines > ROWS ? s_nlines - ROWS : 0;

  for (i = 0; i < ROWS; i++)
    {
      int li = first + i;

      if (li < s_nlines)
        {
          draw_line(0, i * CELL_H, s_lines[li], COLS);
        }
    }

  npushed = push_diff();

  if (npushed > 0)
    {
      int shown = s_nlines - first;

      printf("stream: %d bytes, %d lines, %d shown, %d pages\n",
             s_slen, s_nlines, shown, npushed);

      /* 把上屏的 16 行原样打到串口。屏幕上的内容没法读回来，这是唯一
       * 能核对"屏幕上到底显示了什么"的办法（脚本化验收就靠这段）。
       */

      printf("+--------------------------------+\n");

      for (i = 0; i < ROWS; i++)
        {
          int li = first + i;

          printf("|%-21s|\n", li < s_nlines ? s_lines[li] : "");
        }

      printf("+--------------------------------+\n");
    }
}

/* ANSI 转义和回车直接从流里剔掉：屏幕上没有光标控制，留着只会占位置。
 * NSH 每条命令结束会发 ESC[K，不滤掉的话每行都是乱码。 */

static void stream_append(const char *buf, int n)
{
  static int esc;
  int i;

  for (i = 0; i < n; i++)
    {
      char c = buf[i];

      if (esc == 1)
        {
          esc = (c == '[') ? 2 : 0;
          continue;
        }

      if (esc == 2)
        {
          if ((c >= '0' && c <= '9') || c == ';')
            {
              continue;
            }

          esc = 0;
          continue;
        }

      if (c == 0x1b)
        {
          esc = 1;
          continue;
        }

      if (c == '\r')
        {
          continue;
        }

      if (s_slen >= STREAM_CAP)
        {
          /* 缓冲满了就丢掉最旧的一半。屏幕只有 16 行，留着 1 KB 历史
           * 已经足够，不用做环形队列。 */

          int keep = STREAM_CAP / 2;

          memmove(s_stream, s_stream + (s_slen - keep), keep);
          s_slen = keep;
        }

      s_stream[s_slen++] = c;
    }

  s_stream[s_slen] = '\0';
}

/* 流模式主循环。fifo 为真时按 FIFO 读（自己建、自己占写端），否则按
 * 普通文件 tail。
 *
 * 合帧：一条命令的输出是分几次 write 进来的（`ps` 实测 5 段）。
 * 每段都渲染一次的话，屏幕会先显示半屏、再滚一次、再滚一次……
 * 一次 `ps` 要推 5 × 16 页 ≈ 1 万次 I2C 事务，看起来像在闪。
 * 所以读到 EAGAIN 之后先等 60 ms 再确认一次，确认真的没有后续数据
 * 才渲染 —— 一条命令只刷一屏。
 */

#define IDLE_HOLD_MS   60

static int run_stream(const char *path, int fifo)
{
  char buf[96];
  int fd;
  ssize_t n;
  int dirty = 0;
  int ret;

  if (fifo)
    {
      ret = mkfifo(path, 0666);
      if (ret < 0 && errno != EEXIST)
        {
          printf("oled_console: mkfifo %s: %d\n", path, errno);
          return 1;
        }

      fd = open(path, O_RDWR | O_NONBLOCK);
    }
  else
    {
      fd = open(path, O_RDONLY | O_NONBLOCK);
    }

  if (fd < 0)
    {
      printf("oled_console: open %s: %d\n", path, errno);
      return 1;
    }

  oled_clear();
  memset(s_shadow, 0, sizeof(s_shadow));

  for (; ; )
    {
      n = read(fd, buf, sizeof(buf));

      if (n > 0)
        {
          stream_append(buf, (int)n);
          dirty = 1;
          continue;      /* 还有数据就接着读，不睡 */
        }

      if (n < 0 && errno == EINTR)
        {
          /* kill 打断的是睡眠/读，不是死循环的理由 —— 收到信号就退。
           * 不写这一段，`kill` 看起来完全无效，同一个 FIFO 上会越积
           * 越多读者，后来的输出被几个任务分着读走，屏幕上就乱套。 */

          printf("oled_console: interrupted, exiting\n");
          break;
        }

      if (n < 0 && errno != EAGAIN)
        {
          printf("oled_console: read %s: %d\n", path, errno);
          break;
        }

      /* 读空了。先等一会，看还有没有后续数据。 */

      if (dirty)
        {
          usleep(IDLE_HOLD_MS * 1000);
          if (errno == EINTR)
            {
              printf("oled_console: interrupted, exiting\n");
              break;
            }

          n = read(fd, buf, sizeof(buf));
          if (n > 0)
            {
              stream_append(buf, (int)n);
              continue;
            }
          else if (n < 0 && errno != EAGAIN)
            {
              printf("oled_console: read %s: %d\n", path, errno);
              break;
            }

          render_stream();
          dirty = 0;
        }

      usleep(40 * 1000);
      if (errno == EINTR)
        {
          printf("oled_console: interrupted, exiting\n");
          break;
        }
    }

  close(fd);
  return 0;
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
  int follow = 0;
  const char *path = NULL;
  int first;
  int i;

  if (argc > 2 && strcmp(argv[1], "--follow") == 0)
    {
      follow = 1;
      path = argv[2];
      if (argc > 3)
        {
          int r = atoi(argv[3]);

          if (r == 90 || r == 180 || r == 270)
            {
              s_rot = r;
            }
        }
    }
  else if (argc > 1 && strcmp(argv[1], "--off") == 0)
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
  else
    {
      if (argc > 1)
        {
          path = argv[1];
        }

      if (argc > 2)
        {
          int r = atoi(argv[2]);

          if (r == 90 || r == 180 || r == 270)
            {
              s_rot = r;
            }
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
  else if (follow || (path != NULL && strncmp(path, "/dev/", 5) == 0))
    {
      /* 流模式：路径在 /dev/ 下就自动当 FIFO 建，否则当普通文件 tail。
       * 这是"屏幕上直接看 NSH 输出"那条路：
       *
       *     oled_console /dev/ol &
       *     ps > /dev/ol
       *
       * --follow 只是强制进流模式（路径不在 /dev/ 下时用），
       * 是否建 FIFO 永远只看路径前缀 —— 对普通文件建 FIFO 会覆盖它。
       */

      int fifo = (path != NULL && strncmp(path, "/dev/", 5) == 0);

      printf("oled_console: following %s (fifo=%d)\n", path, fifo);
      run_stream(path, fifo);
    }
  else
    {
      if (path != NULL)
        {
          int n = read_file(path, text, sizeof(text));

          if (n < 0)
            {
              printf("oled_console: %s: %d\n", path, -n);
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
                   "To mirror the shell:\n"
                   "     oled_console /dev/ol &\n"
                   "     ps > /dev/ol\n"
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
