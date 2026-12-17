/* oled_ui.c - SH1107 128x128 上的一套完整 LUMEN 界面
 *
 * 页面：
 *   开机动画 -> 图标轮播（主菜单）-> Console  终端（读 /dev/conmon）
 *                               -> Status   实时状态（跑马灯/滚动数字/进度）
 *                               -> Settings 设置菜单（开关/选项/滑条/对话框）
 *                               -> Display  显示子菜单
 *                               -> About    关于
 *
 * 用的都是 LUMEN 自带的东西：弹簧轮播 + 图标沿弧线飞入、slide/zoom/fade
 * 三种页面切换、声明式菜单、toast/dialog/sheet 三种 overlay、滚动数字、
 * 跑马灯、开关、滚动条、矢量图标（选中会转）、状态栏电池与 Wi-Fi 图标。
 *
 * 输入是旋转编码器（CLK=GPIO18, DT=GPIO19, SW=GPIO22），走 3 键布局：
 *   旋一格 = 上/下     短按 SW = OK
 *   按住 400ms = BACK  按住 1200ms = 回主页
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>

#include "lm_ui.h"
#include "lm_menu.h"
#include "lm_overlay.h"
#include "lm_widgets.h"
#include "lm_icons.h"
#include "lm_fonts.h"
#include "lm_math.h"

#include "sh1107_page.h"
#include "enc.h"

/* 板级投屏共享内存（boards/arm/rp23xx/common/src/mirror_shm.h）。
 * 老固件没有这个头，用 __has_include 兜一下：没有就完全不编译这段，
 * 保证这个 app 在两种固件上都能编。
 */
#if defined(__has_include)
#  if __has_include("mirror_shm.h")
#    ifndef SPFM_MPY
#      include <sys/ioctl.h>
#    endif
#    include "mirror_shm.h"
#    define HAVE_MIRROR_SHM 1
#  endif
#endif

/* 没接共享内存时（PC 模拟器裸模式、或老固件）也要有这几个常量：
 * 曲名缓冲是编译期定大小的。**数值必须和 mirror_shm.h 一致**，
 * 它只是一份布局约定，不是两份实现。 */
#ifndef MSHM_TITLE_MAX
#  define MSHM_TITLE_MAX 40
#endif

/* 子曲名/条数的布局约定，同样必须和 mirror_shm.h 一致（板端没有共享
 * 内存时也要能编）。 */
#ifndef MSHM_SUB_NAME
#  define MSHM_SUB_NAME 64
#endif

/* 芯片数上限：PSID v4 最多 3 块，SPFM 总线 4 个卡槽。 */
#ifndef MSHM_SID_CHIPS
#  define MSHM_SID_CHIPS 4
#endif
#ifndef MSHM_SID_REGS
#  define MSHM_SID_REGS 32
#endif

/* 子曲列表一次显示几行：y=99 起、行距 7、屏底 128。 */
#define ST_SUB_ROWS 4

/****************************************************************************
 * 设置项
 *
 * 框架自己的 id 从 0 开始，应用自己的必须从 LM_S_USER 往后编。
 * 默认值必须按 id 顺序给满：LM_S_MOTION 拿到 0 等于动画速度 0%，
 * 页面会永远停在入场第一帧。
 ****************************************************************************/

enum
{
  S_SOUND = LM_S_USER,
  S_ROTATION,
  S_OUTPUT,
  S_COUNT
};

static const int32_t g_defaults[S_COUNT] =
{
  [LM_S_BRIGHTNESS] = 80,
  [LM_S_INVERT]     = 0,
  [LM_S_AUTOSLEEP]  = 0,
  [LM_S_MOTION]     = 100,
  [LM_S_VIBRATE]    = 0,
  [S_SOUND]         = 1,
  [S_ROTATION]      = 0,
  [S_OUTPUT]        = 0,
};

/* 当前面板旋转角度。菜单改动它，flush 和编码器方向各自去读。
 *
 * 放在设置里而不是单独一个变量，是为了让它和 Invert / Brightness 一样
 * 走同一条 lm_setting_set 通道；读取点只有两处（port_flush、pump_encoder），
 * 都是每帧读一次整数，开销可以忽略。 */
static lm_ui_t s_ui;

/* 共享内存指针。**必须在最前面声明**：状态页（约 500 行）要读 SID 影子和
 * 播放信息，而 mirror_publish 那一节在 2000 行之后。 */
#ifdef HAVE_MIRROR_SHM
static struct mshm_s *s_mirror_shm;
#endif

static int g_start_rot;   /* --rot=NN，命令行起手角度 */

static int ui_rot(void)
{
  return (int)lm_get(&s_ui.settings, S_ROTATION);
}

/* 换角度必须整屏重发。
 *
 * present() 只重画"逻辑页哈希变了"的页，而旋转是在**落盘那一步**才做的：
 * 换了角度之后，面板上每一个像素都还停在旧角度上，可逻辑页一个都没变，
 * 于是一页都不会重发。画面上于是混着两种朝向 —— 几条新写的字是正的，
 * 状态栏和图标的另一半还是旧角度，看着就像"状态栏跑到中间、图标被切开"。
 *
 * 这个坑在 --walk 里看不到：walk_dump() 每次都强制 0xffff 整屏发，
 * 正好把平时的脏页路径整个盖住。所以走查里另加了 WK_SNAP，专门在
 * 切完角度之后、不做任何强制刷新，直接核对面板里到底是不是一帧完整的
 * 新朝向。 */
static void app_setting_changed(void *ctx, int id, int32_t old_v, int32_t new_v)
{
  (void)ctx;
  (void)old_v;
  (void)new_v;

  if (id == S_ROTATION)
    {
      s_ui.force_full = true;
    }
}

/****************************************************************************
 * 状态栏
 ****************************************************************************/

/* No invented date at boot. Continue from the last PC sync when unplugged. */
static unsigned s_vsys_mv;
static bool s_usb_power;
static bool s_usb_link;

static bool port_rtc_get(void *ctx, lm_datetime_t *dt)
{
#ifdef HAVE_MIRROR_SHM
  static uint32_t anchor, anchor_ms;
  uint32_t sec;
  int32_t  off;
  int64_t  t;
  int      days;
  int      wday;

  (void)ctx;

  if (s_mirror_shm == NULL)
    {
      return false;
    }

  sec = s_mirror_shm->unix_time;
  if (sec == 0)
    {
      return false;
    }

  if (anchor != sec)
    {
      anchor = sec;
      anchor_ms = s_ui.ms;
    }
  uint32_t elapsed = s_ui.ms - anchor_ms;
  sec += elapsed / 1000u;
  off = s_mirror_shm->tz_off_min;
  t   = (int64_t)sec + (int64_t)off * 60;

  if (t < 0)
    {
      return false;
    }

  days   = (int)(t / 86400);
  t     %= 86400;

  dt->hour = (uint8_t)(t / 3600);
  dt->min  = (uint8_t)(t / 60 % 60);
  dt->sec  = (uint8_t)(t % 60);
  dt->ms   = (uint16_t)(elapsed % 1000u);

  /* 1970-01-01 是星期四。LUMEN 的 wday 0 = Monday。 */
  wday = (days + 3) % 7;          /* 0 = Monday */
  dt->wday = (uint8_t)wday;

  /* civil_from_days（Howard Hinnant 的算法，无分支常数表） */
  {
    int z   = days + 719468;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    int doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y   = yoe + era * 400;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp  = (5 * doy + 2) / 153;

    dt->day   = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
    dt->month = (uint8_t)(mp < 10 ? mp + 3 : mp - 9);
    dt->year  = (uint16_t)(y + (dt->month <= 2 ? 1 : 0));
  }

  return true;
#else
  (void)ctx;
  (void)dt;
  return false;
#endif
}

static void draw_usb(lm_gfx_t *g, float x, float y)
{
  /* USB trident. VBUS alone has a hollow root, a live session fills it. */
  lm_frame(g, x, y + 3, 3, 3);
  if (s_usb_link) lm_pixel(g, x + 1, y + 4);
  lm_hline(g, x + 3, y + 4, 12);
  lm_line(g, x + 4, y + 4, x + 7, y + 1);
  lm_hline(g, x + 7, y + 1, 3);
  lm_box(g, x + 9, y, 2, 2);
  lm_line(g, x + 6, y + 4, x + 8, y + 6);
  lm_box(g, x + 9, y + 6, 2, 2);
  lm_line(g, x + 12, y + 2, x + 14, y + 4);
  lm_line(g, x + 12, y + 6, x + 14, y + 4);
}

static void status_bar(lm_ui_t *ui, lm_gfx_t *g, float y)
{
  lm_datetime_t now;
  char t[16];

  (void)ui;
  bool synced = port_rtc_get(NULL, &now);
  if (synced) snprintf(t, sizeof(t), "%02u:%02u", now.hour, now.min);

  lm_font(g, LM_FONT_TINY);
  lm_text(g, 2, y + 1, synced ? t : "--:--");
  if (s_usb_power || s_usb_link) draw_usb(g, LM_W - 62, y);
  if (s_vsys_mv)
    {
      unsigned cv = (s_vsys_mv + 5) / 10;
      snprintf(t, sizeof(t), "VSYS %u.%02uV", cv / 100, cv % 100);
    }
  lm_text_right(g, LM_W - 2, y + 1, s_vsys_mv ? t : "VSYS --.--V");
}

/****************************************************************************
 * 终端页
 ****************************************************************************/

#define MON_PATH   "/dev/conmon"
#define T_CELL_W   6
#define T_CELL_H   8
#define T_COLS     (LM_W / T_CELL_W)
#define T_ROWS     ((LM_H - 10) / T_CELL_H)

/* 控制台：一个 64 行的滚屏环 + 14 行的当前视口。
 *
 * 历史怎么存的：`/dev/conmon` 是 4096 字节的**流**，读过就没了；屏幕只有
 * T_COLS x T_ROWS 个字符。所以主循环每轮把 conmon 抽干、字节立刻喂进终端
 * 状态机；`t_scroll()` 把顶行挤出视口时，那一行**存进滚屏环**而不是丢掉。
 * 于是"最近 64 行"是真的保存下来了，Console 页任何时候进去都有内容，
 * 旋钮上下翻的就是这个环。
 *
 * 为什么只有一个环、没有第二份"历史缓冲"：早先实现过 hist[2048] + sb[192行]
 * 两份，bss 从 16.9 KB 涨到 23.2 KB，NuttX 的 ELF 装载器直接拒收
 * （表现是 `command not found`，一点错误都不报）。合并成一份之后同样能翻
 * 64 行，bss 只增加不到 1 KB。
 */
#define SB_LINES   64

static char s_sb[SB_LINES][T_COLS + 1];
static int  s_sb_count;     /* 环里现有多少行，<= SB_LINES */
static int  s_sb_head;      /* 下一个写入槽 */

static char s_scr[T_ROWS][T_COLS + 1];   /* 当前视口 */
static int  s_cx;
static int  s_cy;
static int  s_monfd = -1;
static int  s_scroll;       /* 从最新往回翻多远，0 = 跟随最新 */

static int  s_esc;
static int  s_param;
static int  s_hasparam;

static void t_feed(char ch);

/* 把 conmon 抽干，字节直接喂进终端。主循环每轮调用 —— 这就是"一直存着"
 * 的实现：不需要在进页面时才去抢一次。 */
static void hist_pump(void)
{
  char buf[64];
  ssize_t n;
  int i;

  if (s_monfd < 0)
    {
      return;
    }

  while ((n = read(s_monfd, buf, sizeof(buf))) > 0)
    {
      for (i = 0; i < n; i++)
        {
          t_feed(buf[i]);
        }
    }
}

static void t_scroll(void)
{
  /* 顶行挤出去之前先存进滚屏历史，不要直接丢掉 —— 这是 Console 页
   * 上下翻页的数据来源。 */
  memcpy(s_sb[s_sb_head], s_scr[0], (size_t)(T_COLS + 1));
  s_sb_head = (s_sb_head + 1) % SB_LINES;
  if (s_sb_count < SB_LINES)
    {
      s_sb_count++;
    }

  memmove(s_scr[0], s_scr[1], (size_t)(T_ROWS - 1) * (T_COLS + 1));
  memset(s_scr[T_ROWS - 1], ' ', T_COLS);
  s_scr[T_ROWS - 1][T_COLS] = '\0';
}

static void t_newline(void)
{
  s_cx = 0;

  if (++s_cy >= T_ROWS)
    {
      t_scroll();
      s_cy = T_ROWS - 1;
    }
}

static void t_putc(char c)
{
  if (s_cx >= T_COLS) t_newline();

  s_scr[s_cy][s_cx++] = c;

  if (s_cx >= T_COLS) t_newline();
}

static void t_csi(char f)
{
  int n = (s_hasparam && s_param > 0) ? s_param : 1;
  int c;
  int r;

  switch (f)
    {
      case 'K':
        if (!s_hasparam || s_param == 0)
          {
            for (c = s_cx; c < T_COLS; c++) s_scr[s_cy][c] = ' ';
          }
        else if (s_param == 1)
          {
            for (c = 0; c <= s_cx && c < T_COLS; c++) s_scr[s_cy][c] = ' ';
          }
        else
          {
            memset(s_scr[s_cy], ' ', T_COLS);
          }
        break;

      case 'J':
        if (s_param == 2 || s_param == 3)
          {
            memset(s_scr, ' ', sizeof(s_scr));
            s_cx = s_cy = 0;
          }
        else
          {
            for (c = s_cx; c < T_COLS; c++) s_scr[s_cy][c] = ' ';
            for (r = s_cy + 1; r < T_ROWS; r++) memset(s_scr[r], ' ', T_COLS);
          }
        break;

      case 'A': s_cy -= n; if (s_cy < 0) s_cy = 0; break;
      case 'B': s_cy += n; if (s_cy >= T_ROWS) s_cy = T_ROWS - 1; break;
      case 'C': s_cx += n; if (s_cx >= T_COLS) s_cx = T_COLS - 1; break;
      case 'D': s_cx -= n; if (s_cx < 0) s_cx = 0; break;

      case 'H':
      case 'f':
        s_cy = n - 1;
        s_cx = 0;
        if (s_cy < 0) s_cy = 0;
        if (s_cy >= T_ROWS) s_cy = T_ROWS - 1;
        break;

      default:
        break;
    }

  s_esc = 0;
  s_param = 0;
  s_hasparam = 0;
}

static void t_feed(char ch)
{
  if (s_esc == 1)
    {
      if (ch == '[') { s_esc = 2; s_param = 0; s_hasparam = 0; }
      else           { s_esc = 0; }
      return;
    }

  if (s_esc == 2)
    {
      if (ch >= '0' && ch <= '9') { s_param = s_param * 10 + (ch - '0'); s_hasparam = 1; }
      else if (ch == ';')         { s_param = 0; s_hasparam = 0; }
      else                        { t_csi(ch); }
      return;
    }

  switch (ch)
    {
      case 0x1b: s_esc = 1; break;
      case '\r': s_cx = 0; break;
      case '\n': t_newline(); break;

      case '\b':
      case 0x7f:
        if (s_cx > 0) s_cx--;
        else if (s_cy > 0) { s_cy--; s_cx = T_COLS - 1; }
        s_scr[s_cy][s_cx] = ' ';
        break;

      case '\t':
        {
          int next = (s_cx / 8 + 1) * 8;
          while (s_cx < next && s_cx < T_COLS) t_putc(' ');
        }
        break;

      default:
        if ((unsigned char)ch >= 0x20) t_putc(ch);
        break;
    }
}

static void term_enter(lm_page_t *p)
{
  int r;

  (void)p;

  /* 设备在 main() 里已经打开了，这里**不要**再关/再开 —— 关一次就把
   * 主循环期间攒下的积压丢掉一部分，而且 fd 一换，hist_pump 的连续性就断了。 */
  if (s_monfd < 0)
    {
      s_monfd = open(MON_PATH, O_RDONLY | O_NONBLOCK);
    }

  memset(s_scr, ' ', sizeof(s_scr));
  for (r = 0; r < T_ROWS; r++) s_scr[r][T_COLS] = '\0';

  s_cx = s_cy = 0;
  s_esc = s_param = s_hasparam = 0;
  s_scroll = 0;              /* 进来时盯最新，历史还在环里，转上去才看 */
}

static void term_leave(lm_page_t *p)
{
  /* **不要 close(s_monfd)**。
   *
   * 这个 fd 是 main() 打开的全局抽水管，主循环每轮都从它读。以前在 leave 里
   * 关掉，结果离开 Console 页之后主循环就再也抽不到东西了，下次进来只能看到
   * 空白 —— 这正是"控制台一直空"的另一半原因。 */
  (void)p;
}

static void term_update(lm_page_t *p, float dt)
{
  (void)p;
  (void)dt;

  /* 翻页越界就地夹紧：滚屏环里有 s_sb_count 行，最多只能往回翻这么多行。 */
  if (s_scroll > s_sb_count)
    {
      s_scroll = s_sb_count;
    }
  if (s_scroll < 0)
    {
      s_scroll = 0;
    }
}

/* 旋钮：上 = 往回翻（看更早的），下 = 往新翻。翻到 0 就跟着最新输出走。 */
static bool term_key(lm_page_t *p, lm_event_t e)
{
  (void)p;

  if (!lm_ev_step(e))
    {
      return false;
    }

  if (e.key == LM_KEY_PREV)          /* 上 */
    {
      if (s_scroll < s_sb_count)
        {
          s_scroll++;
        }
      return true;
    }

  if (e.key == LM_KEY_NEXT)          /* 下 */
    {
      if (s_scroll > 0)
        {
          s_scroll--;
        }
      return true;
    }

  return false;
}

/* 取"逻辑第 idx 行"（0 = 保留的最早一行，未翻页时窗口对准末尾）。
 * 逻辑流 = 滚屏历史(s_sb_count 行) + 当前一屏(T_ROWS 行)。 */
static const char *t_line(int idx)
{
  if (idx < s_sb_count)
    {
      int slot = (s_sb_head - s_sb_count + idx + SB_LINES) % SB_LINES;
      return s_sb[slot];
    }

  idx -= s_sb_count;
  if (idx < T_ROWS)
    {
      return s_scr[idx];
    }

  return NULL;
}

static void term_render(lm_page_t *p, lm_gfx_t *g)
{
  int total = s_sb_count + T_ROWS;
  int first = total - T_ROWS - s_scroll;
  int r;
  int c;
  char one[2] = { 0, 0 };

  if (first < 0)
    {
      first = 0;
    }

  status_bar(p->ui, g, 0);
  lm_dotted_hline(g, 0, 8, LM_W, 2);

  lm_font(g, LM_FONT_TINY);

  for (r = 0; r < T_ROWS; r++)
    {
      const char *line = t_line(first + r);

      if (line == NULL)
        {
          continue;
        }

      for (c = 0; c < T_COLS; c++)
        {
          if (line[c] == ' ' || line[c] == '\0') continue;
          one[0] = line[c];
          lm_text(g, (float)(c * T_CELL_W), (float)(10 + r * T_CELL_H), one);
        }
    }

  if (s_monfd < 0)
    {
      lm_text_center(g, LM_W / 2.f, LM_H / 2.f, "no /dev/conmon");
    }

  /* 光标只在跟随最新时画；翻页看历史时不画，否则会指到错的行上。 */
  if (s_scroll == 0)
    {
      lm_hline(g, (float)(s_cx * T_CELL_W),
               (float)(10 + s_cy * T_CELL_H + T_CELL_H - 1), (float)T_CELL_W);
    }
  else
    {
      /* 翻页指示：右上角画个小三角 + 回退行数，免得用户以为卡住了 */
      char ind[8];

      snprintf(ind, sizeof(ind), "-%d", s_scroll);
      lm_text(g, LM_W - 4 - lm_text_w(g, ind), 9, ind);
    }
}

static const lm_page_ops_t term_ops =
{
  term_enter, NULL, term_leave, term_key, term_update, term_render, NULL, NULL
};

static lm_page_t term_page = { &term_ops, "Console", NULL, 0 };

/****************************************************************************
 * 状态页（播放器页）
 *
 * 布局（128x128，y 从 0 往下）：
 *
 *    0..7    status_bar（时间来自 PC）
 *    8       dotted line
 *   10..18   曲名跑马灯
 *   20..51   三个通道的 72 键钢琴（每块 10 行 + 1 行间隔，126px 宽）
 *   56..64   $D418 音量条（和钢琴等宽 126px）
 *   68..77   进度条（保持原样，曲长不明）
 *   82..90   目录名
 *   94..104  子曲序号
 *
 * 数据全部来自 /dev/mirrorshm（见 mirror_shm.h）：
 *   unix_time / tz_off_min  时间
 *   title / dirname         曲名与目录
 *   sid_reg[32]             $D400..$D41F 影子寄存器 -> 钢琴 + 音量条
 *   subsong_cur/n, file_cur/n
 *
 * **没有共享内存时（PC 模拟器或老固件）整页退化**：时间显示 --:--、
 * 钢琴画成全部未按下、曲名显示固定串。绝不因为缺数据而崩。
 ****************************************************************************/

/* ---- 72 键钢琴（6 个八度） ----
 *
 * 宽度账（128 px 屏）：
 *   一个白键 3 px 是**能画空心矩形的最小宽度**（左列 + 1 px 内芯 + 右列）。
 *   一个八度 = 7 白键 × 3 px = 21 px。
 *   128 / 21 = 6.09 -> 取 6 个八度 = 42 白键 = 126 px，两侧各余 1 px。
 *   8 个八度要 128/56 = 2.28 px 每键，连两条边都摆不下，只能变成 1 px 线
 *   （就是之前"像竖起来的 E"的那个版本）。
 *
 * 音域窗口：C1..B6（MIDI 24..95，72 键）。
 *   实测 697 首 sidvgm、789 万次频率写入：这个窗口覆盖 94.65%，
 *   最优点 MIDI 25..96 是 94.68%（只多 0.03%），用整八度更整齐。
 *   低端只丢 A0..B0（32..65 Hz，多是 LFO），高端丢 C7 以上 3.9%。
 *
 * 视觉（方案 A：空心矩形 + 按下实心）：
 *   未按白键   lm_frame   3x10（左右两列 + 上下边，内芯 1 px 空）
 *   按下白键   下半截 lm_box 实心（最底一行不动）
 *   未按黑键   lm_box + alpha 0.5（Bayer 抖动 = 麻点矩形），2x6
 *   按下黑键   下半截 lm_box 实心（2x3，上半截保持挖空）
 *   绘制顺序：白键底 -> 按下的白键 -> 黑键（最后画，否则被白键填充咬掉）
 *
 * 键位判定用**寄存器阈值表**，不在这里算 log2：
 *   f = reg * clock / 16777216, MIDI = 69 + 12*log2(f/440), 键 = MIDI - 21
 * 换算成"该键的最低寄存器值"（半音下方的中点），运行时只做比较。
 * 表按 PAL 985248 Hz 生成；本板 PHI2 是 1.000 MHz，整体偏低 39 音分，
 * 但键位按**曲子里写的寄存器值**算，所以同一首曲子在两种板子上落点一致。
 */
#define PK_OCTAVES    6
#define PK_WHITE_N    (PK_OCTAVES * 7)          /* 42 */
#define PK_WHITE_W    3
#define PK_TOTAL_W    (PK_WHITE_N * PK_WHITE_W) /* 126 */
#define PK_X0         ((LM_W - PK_TOTAL_W) / 2) /* 1 */
#define PK_H          10
#define PK_BLACK_W    2
#define PK_BLACK_H    6

/* s_key_lo 从 A0 起算；C1 是下标 3。窗口 = [PK_FIRST..PK_FIRST+PK_KEYS). */
#define PK_FIRST      3
#define PK_KEYS       (PK_OCTAVES * 12)         /* 72 */

/* 表里最后几项原始值是 65365 / 69252，**超过 16 位**——因为 C8 的音高
 * 换算成寄存器值已经溢出。频率寄存器本身只有 16 位，所以上面两个键在
 * 硬件上根本发不出来，夹到 65535 即可（arm-none-eabi-gcc 会为 69252
 * 报 -Woverflow，那是真问题，不是噪声）。 */
static const uint16_t s_key_lo[88] =
{
     455,  482,  511,  541,  573,  607,  643,  682,
     722,  765,  811,  859,  910,  964, 1021, 1082,
    1146, 1215, 1287, 1363, 1444, 1530, 1621, 1718,
    1820, 1928, 2043, 2164, 2293, 2429, 2574, 2727,
    2889, 3061, 3243, 3435, 3640, 3856, 4085, 4328,
    4586, 4858, 5147, 5453, 5778, 6121, 6485, 6871,
    7279, 7712, 8171, 8656, 9171, 9717, 10294, 10906,
   11555, 12242, 12970, 13741, 14558, 15424, 16341, 17313,
   18342, 19433, 20589, 21813, 23110, 24484, 25940, 27483,
   29117, 30848, 32683, 34626, 36685, 38866, 41177, 43626,
   46220, 48968, 51880, 54965, 58234, 61696, 65365, 65535,
};

/* 一个键是不是黑键：MIDI 音级 1、3、6、8、10 是黑键。
 * 窗口从 C1（MIDI 24）起算，24 % 12 == 0，所以窗口内第 k 个键的
 * 音级就是 k % 12，不用再偏移。 */
static bool pk_is_black(int k)
{
  static const uint8_t black[12] = { 0, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 0 };

  return black[k % 12] != 0;
}

/* 第 k 个键左边那条白键的序号（黑键落在两个白键之间）。
 * 也用来算白键的像素起点：白键 i 占 [PK_X0 + i*3, +3)。 */
static int pk_white_index(int k)
{
  int n = 0;
  int i;

  for (i = 0; i < k; i++)
    {
      if (!pk_is_black(i))
        {
          n++;
        }
    }

  return n;
}

/* 寄存器值 -> 窗口内键号（0..PK_KEYS-1），超出窗口返回 -1。
 *
 * 窗口是 s_key_lo[PK_FIRST .. PK_FIRST+PK_KEYS)。低端 A0..B0 和
 * 高端 C7 以上都不画 —— 不夹到边键，否则两个不相干的音符会画到
 * 同一个键上，看不出问题。 */
static int pk_key_from_reg(uint16_t reg)
{
  int k;

  if (reg < s_key_lo[PK_FIRST])
    {
      return -1;
    }

  for (k = PK_FIRST + PK_KEYS - 1; k >= PK_FIRST; k--)
    {
      if (reg >= s_key_lo[k])
        {
          return k - PK_FIRST;
        }
    }

  return -1;
}

/* 画一行钢琴（可切换样式，2026-12-07）。
 *
 * 三种样式都保留，运行期用 g_pk_style 切换（模拟器里给单选框，
 * 板上默认 0）。**几何完全一样**，只有明暗编码不同：
 *
 *   0 空心+按下填充（默认）
 *     白键 3x10 空心矩形，按下全填充；黑键 2x6 挖空，按下填充。
 *   1 反色
 *     白键 3x10 实心，按下挖空成边框；黑键 2x6 挖空，按下填充。
 *   2 实心键+缝
 *     白键 2x10 实心 + 1 px 缝，按下把缝也填满（3 px 整块）；
 *     黑键 2x6 挖空，按下填充。
 *
 * 比例三种都一样：黑 2 px / 白 3 px = 67%、黑 6 px / 白 10 px = 60%
 * （NanoDrive 75% / 60%，128 px 上这是最接近的整数比。）
 */
int g_pk_style = 2;   /* 默认 2 = 实心+缝（用户 2026-12-08 指定） */

void oled_ui_set_piano_style(int style)
{
  if (style >= 0 && style <= 2)
    {
      g_pk_style = style;
    }
}

int oled_ui_get_piano_style(void)
{
  return g_pk_style;
}

/* 一组要同时点亮的声部（跨芯片合并）。
 *
 * 多芯片曲子（PSID v3/v4）里第 2、3 块芯片**只在钢琴上表示音高**，
 * 不再单独占通道行 —— 128 px 上三行通道参数已经占满。所以这里收的是
 * "这一行该亮哪些键"的集合：同一行上 chip0/chip1/chip2 的第 N 个声部
 * 都进来，谁在响就点亮谁。
 */
typedef struct
{
  uint16_t f[MSHM_SID_CHIPS];   /* 各芯片本声部的频率寄存器；0 = 无 */
  int      n;                   /* 有效个数（<= MSHM_SID_CHIPS） */
} pk_voices_t;

/* 这一行要不要点亮第 k 个键。 */
static int pk_voices_hit(const pk_voices_t *v, int k)
{
  int i;

  for (i = 0; i < v->n; i++)
    {
      if (v->f[i] == 0)
        {
          continue;                       /* 本芯片这个声部没发声 */
        }

      if (pk_key_from_reg(v->f[i]) == k)
        {
          return 1;
        }
    }

  return 0;
}

static void pk_draw_voice(lm_gfx_t *g, int y, const pk_voices_t *v)
{
  int k;

  /* 1) 白键 */
  for (k = 0; k < PK_KEYS; k++)
    {
      int x;

      if (pk_is_black(k))
        {
          continue;
        }

      x = PK_X0 + pk_white_index(k) * PK_WHITE_W;

      if (g_pk_style == 0)
        {
          lm_frame(g, (float)x, (float)y, (float)PK_WHITE_W, (float)PK_H);

          /* 按下 = 下半内芯反色（边框不动） */
          if (pk_voices_hit(v, k))
            {
              lm_gfx_mode(g, LM_XOR);
              lm_box(g, (float)x + 1, (float)(y + PK_H / 2),
                     1.f, (float)(PK_H - PK_H / 2 - 1));
              lm_gfx_mode(g, LM_SET);
            }
        }
      else if (g_pk_style == 1)
        {
          lm_box(g, (float)x, (float)y, (float)PK_WHITE_W, (float)PK_H);

          /* 按下 = 下半内芯反色（边框不动） */
          if (pk_voices_hit(v, k))
            {
              lm_gfx_mode(g, LM_XOR);
              lm_box(g, (float)x + 1, (float)(y + PK_H / 2),
                     1.f, (float)(PK_H - PK_H / 2 - 1));
              lm_gfx_mode(g, LM_SET);
            }
        }
      else
        {
          /* 2 px 实心 + 1 px 缝 */
          lm_box(g, (float)x, (float)y,
                 (float)(PK_WHITE_W - 1), (float)PK_H);

          /* 点亮 = 下半部分反色，且不碰最底一行（键盘下沿保持连续）。
           * 用户 2026-12-08：点亮的琴键给一半做反色，是下半部分，不反边框。 */
          if (pk_voices_hit(v, k))
            {
              lm_gfx_mode(g, LM_XOR);
              lm_box(g, (float)x, (float)(y + PK_H / 2),
                     (float)(PK_WHITE_W - 1), (float)(PK_H - PK_H / 2 - 1));
              lm_gfx_mode(g, LM_SET);
            }
        }
    }

  /* 2) 黑键：2 px x 6 px，骑在两条白键的交界上。
   *    三种样式都是"未按 = 挖空（暗），按下 = 填充（亮）"。
   *    点亮只填**下半截**（2x3），和白键"只反下半部分"的规矩一致 ——
   *    填整块的话黑键一亮面积是白键的两倍，看着像整个键都被反色了。 */
  for (k = 0; k < PK_KEYS; k++)
    {
      int x;

      if (!pk_is_black(k))
        {
          continue;
        }

      /* `pk_white_index(k)` 数的是"k 之前有几个白键"，对黑键来说比它
       * 左侧白键的序号大 1，所以左邻白键序号 = pk_white_index(k) - 1。
       * 黑键占 [左邻*3 + 2, +2)，正好压住交界的两列。 */
      x = PK_X0 + (pk_white_index(k) - 1) * PK_WHITE_W + (PK_WHITE_W - 1);

      if (x + PK_BLACK_W > PK_X0 + PK_TOTAL_W)
        {
          x = PK_X0 + PK_TOTAL_W - PK_BLACK_W;
        }

      lm_gfx_mode(g, LM_CLEAR);
      lm_box(g, (float)x, (float)y, (float)PK_BLACK_W, (float)PK_BLACK_H);
      lm_gfx_mode(g, LM_SET);

      if (pk_voices_hit(v, k))
        {
          /* **只点亮下半截。** 以前这里填的是整块 2x6，黑键一亮面积就是
           * 白键的两倍，看着像"整个键都被反色了"（用户 2026-12-11 报的）。
           * 现在照白键的规矩来：从 `y + PK_BLACK_H/2 = y+3` 起，只填
           * 剩下 3 行。上半截保持未按时的挖空（暗），亮暗分界在半腰，
           * 和白键按下的分界线是同一条视觉规则。
           *
           * 白键那边还要额外少填最底一行（键盘下沿要连贯），黑键浮在
           * 白键上面、不参与外轮廓，所以这里填满下半截即可。 */
          lm_box(g, (float)x, (float)(y + PK_BLACK_H / 2),
                 (float)PK_BLACK_W,
                 (float)(PK_BLACK_H - PK_BLACK_H / 2));
        }
    }
}

/* 从一个声部的寄存器算出键号；频率为 0 返回 -1。
 *
 * **噪声也走这条路**：SID 的噪声不是独立音源，它同样是把 \$D400/\$D401
 * 的相位累加器高位抽出来做伪随机，频率寄存器决定噪声的"音高"。
 * 所以噪声声部按同一个公式映射到琴键上是硬件本身的语义，不需要
 * 分支 —— 用户要的"噪音频率映射到钢琴键盘"就是这个。
 */
static int pk_voice_key(const volatile uint8_t *r, int freq_hi)
{
  uint16_t f = (uint16_t)((r[freq_hi] << 8) | r[freq_hi - 1]);

  if (f == 0)
    {
      return -1;
    }

  return pk_key_from_reg(f);
}

/* 取第 chip 块芯片第 voice 个声部（0..2）的频率寄存器。
 * 一块芯片 3 个声部 × 7 字节：0/1 频率，2/3 脉宽，4 控制，5/6 ADSR。 */
static uint16_t pk_chip_freq(const volatile uint8_t (*reg)[MSHM_SID_REGS],
                             int chip, int voice)
{
  return (uint16_t)((reg[chip][voice * 7 + 1] << 8)
                    | reg[chip][voice * 7 + 0]);
}

/****************************************************************************/

typedef struct
{
  lm_page_t    base;
  uint32_t     info_seen;      /* 上次看到的 info_seq，变了就重建跑马灯 */
  int          lock_file;      /* 按住 SW 再旋转 = 切文件 */
  float        phase;

  /* ---- 子曲列表 ----
   *
   * 宿主（PC 或板上位机）从 HVSC 的 STIL.txt 取子曲名、Songlengths.md5
   * 取子曲时长，灌进共享内存的 sub_* 字段。列表本身只是显示 + 光标，
   * **转轮不会立刻换曲**（用户原话："不是说一扭就切换"），只有按 SW
   * 才把选中项报给宿主去播放。
   */
  int          sub_sel;        /* 光标项（0 基） */
  int          sub_n_seen;     /* 上次看到的条数 */
  int          sub_play_seen;  /* 上次看到的 subsong_cur，变了要跟过去 */
  lm_spring_t  sub_cur;        /* 光标框的 y（行号单位），带弹性动画 */

  /* 名字跑马灯：**只滚名字**，编号和时长原地不动。
   * 每行一个，文本放在 sub_mq_txt 里（lm_marquee_set 只存指针）。 */
  lm_marquee_t sub_mq[ST_SUB_ROWS];
  int          sub_mq_idx[ST_SUB_ROWS];
  char         sub_mq_txt[ST_SUB_ROWS][MSHM_SUB_NAME + 1];

  /* ---- 文件列表模式 ----
   *
   * 长按 SW 0.5..1.5 s 松手 = 在"子曲列表"和"文件列表"之间切换。
   * 两个列表共用同一块屏幕区域和同一套滚动/光标/跑马灯逻辑，
   * 只换数据源，所以下面这些状态是平行的第二份。 */
  int          list_mode;      /* 0 = 子曲，1 = 文件 */
  int          file_sel;       /* 文件列表光标（0 基） */
  lm_spring_t  file_cur;       /* 文件列表光标的 y（行号单位） */
  int          file_n_seen;    /* 上次看到的 file_list_n */
  int          file_play_seen; /* 上次看到的 file_cur，变了要跟过去 */
  int          fq_idx[ST_SUB_ROWS];
  char         fq_txt[ST_SUB_ROWS][MSHM_SUB_NAME + 1];
} status_t;

static status_t s_status;
static lm_marquee_t s_st_marquee;

/* 曲名跑马灯的文字：优先用共享内存的 title，没有就用固定串。
 *
 * 用 static 缓冲是因为 lm_marquee_set() 只存指针（lm_widgets.h 的
 * lm_marquee_t.text 是 const char *），传栈上的 buffer 会立刻变野指针。 */
static char s_st_title[MSHM_TITLE_MAX + 8];
static uint32_t s_st_title_seq = 0xFFFFFFFFu;   /* 上次真正设置过的 info_seq */

static void st_refresh_title(status_t *s)
{
  const char *t;

#ifdef HAVE_MIRROR_SHM
  uint32_t seq = 0;

  if (s_mirror_shm != NULL)
    {
      seq = s_mirror_shm->info_seq;
    }

  /* **只在 info_seq 变了才重设。** lm_marquee_set() 只存指针并把 t 归零，
   * 每帧调一次就等于永远不滚动（t 每帧被清零）。 */
  if (seq != s_st_title_seq)
    {
      s_st_title_seq = seq;
      s->info_seen   = seq;

      if (s_mirror_shm != NULL && s_mirror_shm->title[0] != '\0')
        {
          snprintf(s_st_title, sizeof(s_st_title), "%s  -  ",
                   (const char *)s_mirror_shm->title);
          t = s_st_title;
        }
      else
        {
          t = "SPFM SID 6581 - RP2350A - ";
        }

      lm_marquee_set(&s_st_marquee, t);
    }
#else
  (void)s;
  (void)t;
#endif
}

static void st_enter(lm_page_t *p)
{
  status_t *s = (status_t *)p;

  s->info_seen = 0xFFFFFFFFu;
  s->lock_file = 0;
  s->phase     = 0;
  s->sub_sel      = 0;
  s->sub_n_seen   = -1;
  s->sub_play_seen = -1;

  lm_spring_init(&s->sub_cur, LM_MOTION_SNAPPY, 0.f, 6.f);

  {
    int i;

    for (i = 0; i < ST_SUB_ROWS; i++)
      {
        s->sub_mq_idx[i]   = -1;
        s->sub_mq_txt[i][0] = '\0';
        lm_marquee_init(&s->sub_mq[i], LM_FONT_TINY, "", 1.f);
        /* 4x6 字体比 UI 字体窄，默认 22 px/s + 1.2 s 停顿显得太慢。 */
        s->sub_mq[i].speed = 26.f;
        s->sub_mq[i].hold  = 1.0f;
        s->sub_mq[i].gap   = 14.f;
      }
  }

  s->list_mode    = 0;
  s->file_sel     = 0;
  s->file_n_seen  = -1;
  s->file_play_seen = -1;
  lm_spring_init(&s->file_cur, LM_MOTION_SNAPPY, 0.f, 6.f);
  {
    int i;

    for (i = 0; i < ST_SUB_ROWS; i++)
      {
        s->fq_idx[i]   = -1;
        s->fq_txt[i][0] = '\0';
      }
  }

  /* 强制下一次 refresh 重设文字 */
  s_st_title_seq = 0xFFFFFFFFu;

  lm_marquee_init(&s_st_marquee, LM_FONT_UI,
                  "SPFM SID 6581 - RP2350A - ", LM_W - 2);
}

static void st_update(lm_page_t *p, float dt)
{
  status_t *s = (status_t *)p;

  s->phase += dt;

  st_refresh_title(s);
  lm_marquee_update(&s_st_marquee, dt);

  /* 列表状态跟着共享内存走：
   *   - 条数变了（换曲了）：把光标夹回范围，直接跳到正在播的那一项；
   *   - 正在播的子曲变了（宿主切过去了）：光标跟过去，不要停在旧位置。 */
#ifdef HAVE_MIRROR_SHM
  if (s_mirror_shm != NULL)
    {
      int n    = (int)s_mirror_shm->sub_n;
      int play = (int)s_mirror_shm->subsong_cur - 1;

      if (n != s->sub_n_seen)
        {
          s->sub_n_seen = n;
          s->sub_sel    = (play >= 0 && play < n) ? play : 0;
          lm_spring_snap(&s->sub_cur, (float)s->sub_sel);
        }

      if (play != s->sub_play_seen)
        {
          s->sub_play_seen = play;
          if (play >= 0 && play < n)
            {
              s->sub_sel = play;
              lm_spring_set(&s->sub_cur, (float)s->sub_sel);
            }
        }

      if (s->sub_sel >= n) s->sub_sel = n > 0 ? n - 1 : 0;
      if (s->sub_sel < 0)  s->sub_sel = 0;

      /* 文件列表：正在播的那一首变了就跟过去（换文件时由宿主写
       * file_cur），同时把光标夹回范围。 */
      {
        int fn = (int)s_mirror_shm->file_list_n;
        int fc = (int)s_mirror_shm->file_cur - 1;

        if (fn != s->file_n_seen)
          {
            s->file_n_seen = fn;
            s->file_sel = (fc >= 0 && fc < fn) ? fc : 0;
            lm_spring_snap(&s->file_cur, (float)s->file_sel);
          }

        /* **判断"换曲"不能只看 file_list_n。** 同一个目录里换一首，
         * 条数一个都没变（110 首还是 110 首），可是"正在播的是第几首"
         * 从 4 变成了 5。只认条数的话，从 ImGui 文件浏览器切曲之后，
         * OLED 文件列表的光标和左侧三角就一直停在老文件上 —— 用户
         * 2026-12-11 报的就是这个。子曲列表上面那段早就有 sub_play_seen
         * 做同一件事，文件列表漏了这份。 */
        if (fc != s->file_play_seen)
          {
            s->file_play_seen = fc;
            if (fc >= 0 && fc < fn)
              {
                s->file_sel = fc;
                lm_spring_set(&s->file_cur, (float)s->file_sel);
              }
          }

        if (s->file_sel >= fn) s->file_sel = fn > 0 ? fn - 1 : 0;
        if (s->file_sel < 0)   s->file_sel = 0;
      }
    }
#endif

  lm_spring_update(&s->sub_cur, dt);
  lm_spring_update(&s->file_cur, dt);

  {
    int i;

    for (i = 0; i < ST_SUB_ROWS; i++)
      lm_marquee_update(&s->sub_mq[i], dt);
  }
}

/* 通道行：波形简图 + 音量条 + 滤波条
 *
 * 原来那行 `CH1 sin F8A0 R- V0F` 全是裸数字，用户原话是"根本不可读，
 * 都不知道那数字什么意思"。改成一排图形，全部用像素画：
 *
 *   [1] <波形>  V[====------]  F[===--------]
 *    |     |     |                 |
 *    |     |     |                 +-- 滤波器截止频率 $D415/$D416（11 位）
 *    |     |     +-------------------- 音量 $D406/$D40D/$D414 高半字节
 *    |     +-------------------------- 波形：三角/锯齿/方波/噪声
 *    +-------------------------------- 通道号
 *
 * 方波的占空比不另写数字，直接画在图上：高电平占一个周期的比例就是
 * PW 寄存器的值（12 位 / 4095）。多个波形位同时使能时按 AND 叠加，
 * 画出来就是 6581 实际输出的组合波形，比只显示"主波形"准确。
 */

#define PK_LINE_H     6       /* 一行占 6 px（4x6 字体高度） */
#define PK_BAR_Y      1       /* 条往下压 1 px，底边和 4x6 字底对齐 */

/* 横向格位。每个元素之间留 1..2 px 空隙，不糊在一起：
 *
 *   1..4    通道号
 *   6..21   波形简图 16 px
 *   24..31  "V:"
 *   33..50  音量条 18 px（已砍半）
 *   53..78  ADSR 包络折线 **26 px**     <- 和音量同类，紧挨在它右边
 *   81..92  "LP:" / "BP:" / "HP:"
 *   94..111 滤波游标 18 px
 *   114..125 "R:3"（环形调制，只 ch2/ch3）
 *
 * ADSR 从 16 px 加宽到 26 px：A/D/R 三段的**宽度就是斜率**，16 px 分给
 * 四段后只剩 8 px 可调，16 档速率只能画出 5 种宽度，多数档看起来一样。
 * 加宽后到 18 px 可调范围，能分出更多档。右边 116..127 本来就空着。
 */
#define PK_WAVE_X     6
#define PK_WAVE_W     16
#define PK_BAR_H      5       /* 条的外框高度（5 行，贴到行底） */
#define PK_VOL_LBL_X  24
#define PK_VOL_X      33
#define PK_VOL_W      18
#define PK_ADSR_X     53      /* ADSR 紧挨音量条右边（同类信息） */
#define PK_ADSR_W     26
#define PK_FILT_LBL_X 81
#define PK_FILT_X     94
#define PK_FILT_W     18
#define PK_RING_X     114

/* 波形简图：逐列取幅度，相邻两列高度不同就补竖线，跳变沿是实心的。
 *
 * 噪声不画简图 —— 白噪声没有可画的周期，画出来只是一排随机点，看不出
 * 是"噪声"还是"坏了"。按用户要求直接给一个大写 N。 */

/* 第 col 列（0..w-1）的幅度：0 = 最低，1 = 最高，-1 = 没有波形使能。
 *
 * duty 是方波占空比的百分数（0..100）。多个波形位同时置位时取最小值 ——
 * 6581 的组合波形在数字域上就是各波形按位与，这里照这个画。 */
static float pk_wave_col(uint8_t ctrl, int duty, int col, int w)
{
  float p = ((float)col + 0.5f) / (float)w;
  float v = 1.0f;
  int   any = 0;

  if (ctrl & 0x10)                      /* triangle */
    {
      float t = (p < 0.5f) ? (p * 2.0f) : ((1.0f - p) * 2.0f);

      v = (any && v < t) ? v : t;
      any = 1;
    }

  if (ctrl & 0x20)                      /* sawtooth */
    {
      float s = p;

      v = (any && v < s) ? v : s;
      any = 1;
    }

  if (ctrl & 0x40)                      /* pulse：宽度就是占空比 */
    {
      float q = ((float)col < (float)w * (float)duty / 100.0f) ? 1.0f : 0.0f;

      v = (any && v < q) ? v : q;
      any = 1;
    }

  return any ? v : -1.0f;
}

/* 大写 N：5x6 的像素，占满行高。噪声用这个，不画简图。 */
static void pk_big_n(lm_gfx_t *g, int x, int y)
{
  lm_vline(g, (float)x, (float)y, (float)PK_LINE_H);
  lm_vline(g, (float)(x + 4), (float)y, (float)PK_LINE_H);

  lm_pixel(g, (float)(x + 1), (float)(y + 1));
  lm_pixel(g, (float)(x + 2), (float)(y + 2));
  lm_pixel(g, (float)(x + 3), (float)(y + 3));
  lm_pixel(g, (float)(x + 3), (float)(y + 4));
}

static void pk_wave_icon(lm_gfx_t *g, int x, int y, uint8_t ctrl, int duty)
{
  int prev = -1;
  int c;

  if (ctrl & 0x80)                      /* 噪声：一个 N，不画波形 */
    {
      pk_big_n(g, x + 1, y);
      return;
    }

  for (c = 0; c < PK_WAVE_W; c++)
    {
      float v = pk_wave_col(ctrl, duty, c, PK_WAVE_W);
      int   r;

      if (v < 0.0f)
        {
          prev = -1;
          continue;
        }

      r = (int)((1.0f - v) * (float)(PK_LINE_H - 1) + 0.5f);

      if (prev >= 0 && r != prev)
        {
          int a = (prev < r) ? prev : r;
          int b = (prev < r) ? r : prev;

          lm_vline(g, (float)(x + c), (float)(y + a), (float)(b - a + 1));
        }

      lm_pixel(g, (float)(x + c), (float)(y + r));
      prev = r;
    }
}

/* 空心外框 + 实心填充（音量：电平大小） */
static void pk_bar(lm_gfx_t *g, int x, int y, int w, int frac)
{
  int fill;

  lm_frame(g, (float)x, (float)(y + PK_BAR_Y),
           (float)(w - 1), (float)(PK_BAR_H - 1));

  if (frac < 0)   return;         /* 负值 = 只画框（滤波未路由） */
  if (frac > 100) frac = 100;

  fill = ((w - 2) * frac + 50) / 100;
  if (fill > 0)
    lm_box(g, (float)(x + 1), (float)(y + PK_BAR_Y + 1),
           (float)fill, (float)(PK_BAR_H - 2));
}

/* 空心轨道 + 一块 3 px 的游标（滤波截止频率：位置，不是电平）
 *
 * 截止频率是"在频谱上的位置"，用填充条会把"轻微调整"画成整条在闪。
 * 游标左右移动才是对的语义：只有那一小块在动。
 */
static void pk_slider(lm_gfx_t *g, int x, int y, int w, int pos100)
{
  int cx;

  lm_frame(g, (float)x, (float)(y + PK_BAR_Y),
           (float)(w - 1), (float)(PK_BAR_H - 1));

  if (pos100 < 0)   return;       /* 未路由：只留空轨道 */
  if (pos100 > 100) pos100 = 100;

  /* 游标 3 px，左右各留 1 px 让它不会盖住边框 */
  cx = x + 1 + ((w - 4) * pos100 + 50) / 100;
  lm_box(g, (float)cx, (float)(y + PK_BAR_Y + 1), 3.f, (float)(PK_BAR_H - 2));
}

/* ADSR 包络折线：A 上升 / D 降到 sustain 电平 / S 平台 / R 落到 0。
 *
 * 四个段宽度固定（A/D/S/R 各 4 px），高度由寄存器决定：
 *   $D405 (AD): 高 4 位 = attack，低 4 位 = decay
 *   $D406 (SR): 高 4 位 = sustain 电平，低 4 位 = release
 * attack/decay/release 是速率（0..15，越大越快），在 16 px 里画成
 * 斜线段数就够了；sustain 是电平，直接用高度表示。
 */
/* ADSR 包络折线。
 *
 *   参数 ad = $D405：高半字节 attack，低半字节 decay
 *   参数 sr = $D406：高半字节 sustain（电平），低半字节 release
 *
 * 原来这里**只读了 sustain**，attack/decay/release 三个 4 位值一个都没
 * 用，三段折线全是固定斜率 —— 于是所有曲子的 A 上升斜坡长得一模一样。
 * 这是错的：这 4 位直接决定包络快慢。
 *
 * 数据来自 reSIDfp 自己的表（libresidfp-main/src/EnvelopeGenerator.cpp:45
 * 的 adsrtable），它是"包络计数每走一步要等几个时钟周期"，**值越小越
 * 快**：最快 0x000e = 14 周期 ≈ 32 ms，最慢 0x64a8 = 25768 ≈ 6.5 s，
 * 跨 200 倍。所以宽度必须跟着走。
 *
 * 横轴怎么分：sustain 是**电平**不是时间，固定 2 px；剩下 14 px 按
 * log2(周期) 分给 A/D/R，每段最少 2 px（再窄就看不出还有斜坡）。
 * 用 log 是因为线性分的话，除了最慢那两档其余全挤在第一格。 */
static const uint16_t pk_adsr_period[16] =
{
  0x007f, 0x3000, 0x1e00, 0x0660, 0x0182, 0x5573, 0x000e, 0x3805,
  0x2424, 0x2220, 0x090c, 0x0ecd, 0x010e, 0x23f7, 0x5237, 0x64a8
};

/* 上面那张表按"周期"排序后的名次：rank[enc] = 0(最快) .. 15(最慢)。
 *
 * 必须查表而不是直接拿 enc 当速度用 —— SID 的 ADSR 编码不是单调的，
 * enc=5 的周期 0x5573 是倒数第二慢，enc=6 的 0x000e 却是全表最快。
 * 这张表是上面 16 个周期排好序算出来的，改周期表就要同步重算。 */
static const uint8_t pk_adsr_rank[16] =
{
  1, 11, 7, 4, 3, 14, 0, 12, 10, 8, 5, 6, 2, 9, 13, 15
};

/* 播放器页顶部那一行：型号 / 格式 / 中断源 / digi 类型。
 *
 *   0 号参数 model  ：0 = MOS6581，1 = MOS8580，其它 = "MOS ?"
 *   1 号参数 format ：0 = PSID，1 = RSID，其它 = 不显示
 *   2 号参数 speed  ：0 = VBI，1 = CIA，其它 = 不显示
 *   3 号参数 digi   ：-1 = 未知；0..5 = WebSid 的 DigiDetector 分类
 *
 * digi 这一段是用户 2026-12-12 要的："FM digi 在那个中断类型后面要有
 * 标注 digi 类型，用 FM digi 还是普通的 D418 digi。一共有几个数字类型
 * 都可以做清楚。"
 *
 * WebSid 分得很细（digi.cpp 的 _typeDesc），这里一个不落地照搬：
 *   0 NONE / 1 D418 / 2 M418 / 3 FM / 4 PWM / 5 PWMT
 *
 * 为什么值得显示：**libsidplayfp/reSIDfp 不做 FM 和 PWM 两类重建**，
 * 这两类曲子用它会退化成噪声（用户报的 Vicious_SID_2-15638Hz 就是 FM）。
 * 屏幕上写着 "FM digi" 就是"这首必须用 WebSid"的现场证据。
 *
 * 抽成函数是为了让自检钩子能用**同一份**拼装逻辑，不出现两份实现。 */
static void pk_tune_line(int chips, int model, int format, int speed, int digi,
                         char *out, size_t cap)
{
  const char *mdl = (model == 1) ? "MOS8580"
                  : (model == 0) ? "MOS6581"
                                 : "MOS ?";
  const char *fmt = (format == 1) ? "RSID"
                  : (format == 0) ? "PSID"
                                  : "";
  const char *spd = (speed == 1) ? "CIA"
                  : (speed == 0) ? "VBI"
                                 : "";
  int n = 0;

  /* 多芯片写成 "2xMOS6581" / "3xMOS8580"（用户要求）。
   * 单芯片不加前缀 —— "1xMOS6581" 多两个字占地方还不好看。 */
  if (chips > 1)
    {
      n += snprintf(out + n, cap - (size_t)n, "%dx%s", chips, mdl);
    }
  else
    {
      n += snprintf(out + n, cap - (size_t)n, "%s", mdl);
    }

  if (fmt[0] != '\0' && n < (int)cap)
    n += snprintf(out + n, cap - (size_t)n, " %s", fmt);
  if (spd[0] != '\0' && n < (int)cap)
    n += snprintf(out + n, cap - (size_t)n, " %s", spd);

  /* digi 类型。NONE 和“未知”都不写 —— 那两种情况下这一行
   * 已经满了，多一个 "no digi" 只是占地方。 */
  {
    static const char *dgi[6] = { "", "D418", "M418", "FM", "PWM", "PWMT" };

    if (digi >= 0 && digi <= 5 && dgi[digi][0] != '\0' && n < (int)cap)
      n += snprintf(out + n, cap - (size_t)n, " %s digi", dgi[digi]);
  }
}

/* 算出四段的像素宽度：w[0]=attack w[1]=decay w[2]=sustain(电平,固定) w[3]=release。
 * 抽出来是为了让 pk_adsr 和自检钩子用**同一份**算式，不出现两份实现。 */
static void pk_adsr_widths(int a, int d, int r, int *w)
{
  int wt[3], wtot, spare, i, used;
  const int sus_w = 4;              /* 电平段固定宽度，不参与时间分配 */

  /* 三段的时间权重。
   *
   * 不能直接用 enc 值，也不能用 log2，两个都试过：
   *   - 直接用 enc 值：enc=5 的周期是 0x5573（第 14 慢），enc=6 是
   *     0x000e（最快）。序号和周期毫无关系，画出来是乱序的。
   *   - 用 log2：相邻档的 log2 常常相同（0x2424 和 0x2220 都在
   *     2^13~2^14），16 档压成 6 种宽度、其中一种占 6 档 ——
   *     肉眼看就是"斜率从来不变"，正是用户报的现象。
   *
   * 正确做法是**按真实周期排序后的名次**做权重（pk_adsr_rank 表）：
   * 名次 0 = 最快，15 = 最慢，16 档必然各不相同且严格单调。 */
  wt[0] = pk_adsr_rank[a & 0x0f];
  wt[1] = pk_adsr_rank[d & 0x0f];
  wt[2] = pk_adsr_rank[r & 0x0f];
  (void)i;

  wtot  = wt[0] + wt[1] + wt[2];
  spare = PK_ADSR_W - sus_w - 3 * 2;        /* 每段先给 2 px，余下的按权重 */
  /* 26 - 4 - 6 = 16 px，按名次权重分给 A/D/R。 */
  if (spare < 0) spare = 0;

  for (i = 0; i < 3; i++)
    wt[i] = 2 + (wtot > 0 ? wt[i] * spare / wtot : 0);

  /* 整数除法的余数可能让总宽短 1..2 px，补到最后一段（release），
   * 这样右端永远顶到格位边缘，折线不会缩在左边。 */
  used = wt[0] + wt[1] + wt[2] + sus_w;
  if (used < PK_ADSR_W)
    wt[2] += PK_ADSR_W - used;

  w[0] = wt[0];
  w[1] = wt[1];
  w[2] = sus_w;
  w[3] = wt[2];
}

static void pk_adsr(lm_gfx_t *g, int x, int y, uint8_t ad, uint8_t sr)
{
  int  sus = (sr >> 4) & 0x0f;
  int  top = y + PK_BAR_Y;                 /* 最高电平那一行 */
  int  bot = y + PK_BAR_Y + PK_BAR_H - 1;  /* 静音那一行 */
  int  sus_y = bot - (sus * (PK_BAR_H - 1) + 7) / 15;
  int  w[4];
  int  xa, xd, xs, xr;

  pk_adsr_widths((ad >> 4) & 0x0f, ad & 0x0f, sr & 0x0f, w);

  xa = x;
  xd = xa + w[0];
  xs = xd + w[1];
  xr = xs + w[2];

  lm_line(g, (float)xa, (float)bot,
          (float)(xa + w[0] - 1), (float)top);                  /* attack */

  lm_line(g, (float)xd, (float)top,
          (float)(xd + w[1] - 1), (float)sus_y);                /* decay */

  lm_hline(g, (float)xs, (float)sus_y, (float)w[2]);            /* sustain */

  lm_line(g, (float)xr, (float)sus_y,
          (float)(xr + w[3] - 1), (float)bot);                  /* release */
}

/* 自检钩子：tools/adsrprobe.c 用它读真实的像素宽度。
 * 板端不定义 OLED_UI_TEST_HOOKS，这段不编进去。 */
#ifdef OLED_UI_TEST_HOOKS
/* 自检钩子：顶部那行"型号 格式 中断源"的拼装。 */
void oled_ui_test_tune_line(int chips, int model, int format, int speed,
                            int digi, char *out, int cap)
{
  pk_tune_line(chips, model, format, speed, digi, out, (size_t)cap);
}

void oled_ui_test_adsr(int ad, int sr, int wx[4], int *sus_y_out,
                       int *top_out, int *bot_out)
{
  pk_adsr_widths((ad >> 4) & 0x0f, ad & 0x0f, sr & 0x0f, wx);

  {
    int y = 0;
    int sus = (sr >> 4) & 0x0f;

    *top_out = y + PK_BAR_Y;
    *bot_out = y + PK_BAR_Y + PK_BAR_H - 1;
    *sus_y_out = *bot_out - (sus * (PK_BAR_H - 1) + 7) / 15;
  }
}
#endif

static void pk_channel_line(lm_gfx_t *g, int y, int ch,
                            const volatile uint8_t *r)
{
  char     num[2];
  uint16_t pw;
  int      base, vol, duty, cut, routed;
  uint8_t  ctrl;

  base = (ch - 1) * 7;                            /* 0x00 / 0x07 / 0x0E */
  ctrl = r[base + 4];                             /* 波形选择 + gate */
  vol  = r[base + 6] >> 4;                        /* sustain 高半字节 0..15 */

  pw     = (uint16_t)(((r[base + 3] & 0x0f) << 8) | r[base + 2]);
  duty   = (int)(((uint32_t)pw * 100u + 2047u) / 4095u);

  /* 滤波截止频率是 11 位，**两个寄存器拼起来**：
   *
   *   $D415 bit0..2 = FC 低 3 位    $D416 bit0..7 = FC 高位 8 位
   *   FC = ($D416 << 3) | ($D415 & 7)
   *
   * 这是 reSIDfp Filter8580::updateCenterFrequency() 里 getFC() 的 11 位
   * DAC 选择位，一位一级电阻。另外三个寄存器不影响这条轨道的位置：
   *   $D417 bit0..2 = 三路是否进滤波器（决定画不画游标）
   *   $D417 bit4..7 = resonance（谐振量，不是截止频率）
   *   $D418 bit4..6 = 低通 / 带通 / 高通
   */
  cut    = (int)(((((uint16_t)r[0x16] << 3) | (r[0x15] & 0x07)) & 0x7ff)
                 * 100 / 2047);
  routed = (r[0x17] >> (ch - 1)) & 1;

  lm_font(g, LM_FONT_TINY);

  num[0] = (char)('0' + (ch % 10));
  num[1] = '\0';
  lm_text(g, 1, y, num);                          /* 通道号 */

  pk_wave_icon(g, PK_WAVE_X, y, ctrl, duty);      /* 波形 + 占空比 */

  lm_text(g, PK_VOL_LBL_X, y, "V:");
  pk_bar(g, PK_VOL_X, y, PK_VOL_W, vol * 100 / 15);

  /* ADSR：$D405/$D406（ch2 用 $D40C/$D40D，ch3 用 $D413/$D414）。
   * 和音量条是同类信息（都在描述"这一路多响、怎么变响"），所以紧挨着放。 */
  pk_adsr(g, PK_ADSR_X, y, r[base + 5], r[base + 6]);

  /* 滤波模式两字母：$D418 bit4/5/6 = 低通 / 带通 / 高通（可同时置位）。 */
  {
    uint8_t mode = r[0x18];
    const char *lbl = "F:";

    if      (mode & 0x10) lbl = "LP:";
    else if (mode & 0x20) lbl = "BP:";
    else if (mode & 0x40) lbl = "HP:";

    lm_text(g, PK_FILT_LBL_X, y, lbl);
  }
  pk_slider(g, PK_FILT_X, y, PK_FILT_W, routed ? cut : -1);

  /* 环形调制：$D4x4 bit2 = 本路三角波的最高位被上一路的最高位 XOR。
   *
   * "R:" 常驻 —— 不亮的时候也要有个位置标记，不然用户不知道这一格是
   * 干嘛的。**只在打开时才补上通道号**，所以：
   *     关： R:
   *     开： R:3   （ch1 取 ch3，ch2 取 ch1，ch3 取 ch2）
   *
   * 上一路的取法照 reSIDfp 的接线（libresidfp-main/src/SID.cpp:161）：
   *     voice[0].setOtherVoices(voice[2], ...)   -> ch1 的 prev 是 ch3
   *     voice[1].setOtherVoices(voice[0], ...)   -> ch2 的 prev 是 ch1
   *     voice[2].setOtherVoices(voice[1], ...)   -> ch3 的 prev 是 ch2
   * 所以是环形而不是链形 —— 原来写死 ch > 1，漏掉了 ch1 也能开环形
   * 调制（它被 ch3 调制）。 */
  {
    char ring[4];
    int  src = (ch == 1) ? 3 : (ch - 1);

    ring[0] = 'R';
    ring[1] = ':';
    ring[2] = '\0';
    ring[3] = '\0';

    if (ctrl & 0x04)
      {
        ring[2] = (char)('0' + (src % 10));
      }

    lm_text(g, PK_RING_X, y, ring);
  }
}

static void st_render(lm_page_t *p, lm_gfx_t *g)
{
  status_t *s = (status_t *)p;
  int   v1 = -1, v2 = -1, v3 = -1;
  int   g1 = 0, g2 = 0, g3 = 0;
  int   vol = 0;
  int   have = 0;
  int   elapsed = 0, len = 300;
  int   cur = 0, tot = 0, fcur = 0, ftot = 0;

  status_bar(p->ui, g, 0);
  lm_dotted_hline(g, 0, 8, LM_W, 2);

  lm_marquee_draw(&s_st_marquee, g, 2, 9);

#ifdef HAVE_MIRROR_SHM
  if (s_mirror_shm != NULL)
    {
      /* 主芯片（chip 0）驱动全部通道行和音量/滤波信息。 */
      const volatile uint8_t *r = s_mirror_shm->sid_reg[0];
      int chips = (int)s_mirror_shm->sid_chip_n;
      pk_voices_t pv1, pv2, pv3;
      int  c;

      if (chips < 1) chips = 1;
      if (chips > MSHM_SID_CHIPS) chips = MSHM_SID_CHIPS;

      v1 = pk_voice_key(r, 0x01);
      v2 = pk_voice_key(r, 0x08);
      v3 = pk_voice_key(r, 0x0F);
      g1 = (r[0x04] & 0x01) != 0;
      g2 = (r[0x0B] & 0x01) != 0;
      g3 = (r[0x12] & 0x01) != 0;
      vol = r[0x18] & 0x0f;
      have = 1;

      /* 钢琴：**所有芯片的同一路声部叠在同一行**。第 2、3、4 块芯片
       * 只在这里出现（用户要求"只显示音高指示，不显示其他信息"）。 */
      memset(&pv1, 0, sizeof pv1);
      memset(&pv2, 0, sizeof pv2);
      memset(&pv3, 0, sizeof pv3);

      for (c = 0; c < chips; c++)
        {
          pv1.f[pv1.n++] = pk_chip_freq(s_mirror_shm->sid_reg, c, 0);
          pv2.f[pv2.n++] = pk_chip_freq(s_mirror_shm->sid_reg, c, 1);
          pv3.f[pv3.n++] = pk_chip_freq(s_mirror_shm->sid_reg, c, 2);
        }

      elapsed = (int)s_mirror_shm->elapsed_s;
      len     = (int)s_mirror_shm->len_s;
      if (len <= 0) len = 300;

      cur  = (int)s_mirror_shm->subsong_cur;
      tot  = (int)s_mirror_shm->subsong_n;
      fcur = (int)s_mirror_shm->file_cur;
      ftot = (int)s_mirror_shm->file_n;

      /* 三行通道参数 + 三行钢琴，交替排列 */
      pk_channel_line(g, 19, 1, r);
      pk_draw_voice(g, 25, &pv1);
      pk_channel_line(g, 36, 2, r);
      pk_draw_voice(g, 42, &pv2);
      pk_channel_line(g, 53, 3, r);
      pk_draw_voice(g, 59, &pv3);
    }
  else
#endif
    {
      /* 没有共享内存：仍画出骨架，只是全未按 */
      pk_voices_t empty;

      memset(&empty, 0, sizeof empty);
      pk_draw_voice(g, 25, &empty);
      pk_draw_voice(g, 42, &empty);
      pk_draw_voice(g, 59, &empty);
    }

  /* ---- $D418 总音量：高 5 px，左侧写 D418 标签 ---- */
  {
    int lab_w = 20;          /* "D418" + 空隙 */
    int bar_w = PK_TOTAL_W - lab_w;

    lm_font(g, LM_FONT_TINY);
    lm_text(g, PK_X0, 70, "D418");

    lm_frame(g, (float)(PK_X0 + lab_w), 70, (float)bar_w, 5);

    if (have && vol > 0)
      {
        lm_box(g, (float)(PK_X0 + lab_w + 1), 71,
               (float)(bar_w - 2) * (float)vol / 15.f, 3);
      }
  }

  /* ---- 进度条：高 5 px，左侧 M:SS / 5:00 ---- */
  {
    char  tb[24];
    int   text_w = 46;
    int   bar_x  = PK_X0 + text_w;
    int   bar_w  = PK_TOTAL_W - text_w - 2;
    float t      = (float)elapsed / (float)len;

    if (t < 0.f) t = 0.f;
    if (t > 1.f) t = 1.f;

    snprintf(tb, sizeof(tb), "%d:%02d / %d:%02d",
             elapsed / 60, elapsed % 60, len / 60, len % 60);

    lm_font(g, LM_FONT_TINY);
    lm_text(g, PK_X0, 76, tb);

    lm_frame(g, (float)bar_x, 76, (float)bar_w, 5);

    if (t > 0.f)
      {
        lm_box(g, (float)(bar_x + 1), 77, (float)(bar_w - 2) * t, 3);
      }
  }

  /* ---- 底部两行 ----
   *
   * y=84 这一行原来是目录名（"sid/games"），用户说"没啥用"。换成本曲
   * 真正有信息量的三件事：
   *
   *     MOS6581 PSID VBI
   *     ^型号   ^格式 ^中断源
   *
   * 型号来自 .sid 文件头（HVSC 61157 首里 25542 首是 8580，写"6581"
   * 的地方必须是真读出来的，不是兜底值）；格式 PSID/RSID；中断源
   * VBI（垂直回扫，每帧一次）/ CIA（CIA1 定时器，可以更快）。
   */
  lm_font(g, LM_FONT_TINY);
  {
    char line[32];
    int  ch = 1, m = -1, f = -1, sp = -1, dg = -1;

#ifdef HAVE_MIRROR_SHM
    if (s_mirror_shm != NULL)
      {
        ch = (int)s_mirror_shm->sid_chip_n;
        if (ch < 1) ch = 1;
        if (ch > MSHM_SID_CHIPS) ch = MSHM_SID_CHIPS;

        /* 型号取主芯片的（多芯片时各块型号通常一致；不一致的极少数
         * 曲子在钢琴上分得出来，这行只报主芯片）。 */
        m  = (int)s_mirror_shm->sid_chip_model[0];
        f  = (int)s_mirror_shm->tune_format;
        sp = (int)s_mirror_shm->tune_speed;
        dg = (int)s_mirror_shm->tune_digi;
      }
#endif
    pk_tune_line(ch, m, f, sp, dg, line, sizeof(line));
    lm_text(g, PK_X0, 84, line);
  }

  {
    char b[32];

    if (tot > 0)
      {
        snprintf(b, sizeof(b), "subsong %d/%d", cur, tot);
      }
    else
      {
        snprintf(b, sizeof(b), "subsong -/-");
      }

    lm_text(g, PK_X0, 92, b);

    if (ftot > 0)
      {
        /* 按住 SW 时后面加个 [F]，表示"现在转轮是切文件"。
         * 原来这提示单独占 y=103 一行，正好和下面的子曲列表撞上。 */
        snprintf(b, sizeof(b), "file %d/%d%s", fcur, ftot,
                 s->lock_file ? " [F]" : "");
        lm_text_right(g, LM_W - 2, 92, b);
      }
  }

  /* ---- 列表：子曲 / 文件（长按 SW 切换）----
   *
   * 用户要求：
   *   - 子曲有名字才画，**正在播放的那一项**用三角形指向它
   *   - **光标**（转轮选中的待播项）用方框圈住，转过一格整列"滑"过去
   *   - **只滚动名称**，编号和时长原地不动
   *   - 长按 SW 0.5..1.5 s 松手 -> 这个位置换成**文件列表**
   *
   * 两个列表共用同一块区域和同一套滚动/光标/跑马灯，只换数据源。
   */
#ifdef HAVE_MIRROR_SHM
  if (s_mirror_shm != NULL)
    {
      /* 行距 7 px，4 行 = 28 px。起点定在 **99 而不是 100**：
       * 4x6 字体画在 y 上时点亮 y+1..y+6，于是 99 起每行前面都有 1 条
       * 空白行（99 / 106 / 113 / 120），最后一行（文字 121..126）下面
       * 还多出 127 这一条空白行。四条空白行刚好够画光标框的上下横线，
       * 一个字形像素都不盖。起点用 100 的话最后一行下面没有空白行，
       * 底边只能切字。 */
      const int list_y = 99;
      const int row_h  = 7;
      const int rows   = ST_SUB_ROWS;

      int   file_mode = (s->list_mode != 0);
      int   n         = file_mode ? (int)s_mirror_shm->file_list_n
                                  : (int)s_mirror_shm->sub_n;
      int   sel       = file_mode ? s->file_sel : s->sub_sel;
      int   playing   = file_mode ? ((int)s_mirror_shm->file_cur - 1)
                                  : (cur - 1);
      float fsel      = file_mode ? s->file_cur.value : s->sub_cur.value;
      int   top;
      int   i;

      if (n > 0)
        {
          /* 窗口顶部跟着**弹簧值**走，不跟 sel —— 这样转过一格是整个
           * 列表"滑"过去、光标框也跟着连续移动，不是瞬跳。 */
          top = (int)(fsel - (float)(rows / 2) + 0.5f);
          if (top + rows > n) top = n - rows;
          if (top < 0) top = 0;

          lm_font(g, LM_FONT_TINY);

          for (i = 0; i < rows && top + i < n; i++)
            {
              /* 三块各自独立：
               *   - 编号：固定左对齐，永远不滚
               *   - 名字：宽度不够就自动跑马灯滚动
               *   - 时长：固定右对齐，永远不滚（文件列表没有时长）
               * 用户原话"只滚动名称，不滚动编号和曲目时长"。 */
              int  idx = top + i;
              int  y   = list_y + i * row_h;
              char num[8];
              char dur[12];
              int  dur_w = 0;
              int  name_x = 7;
              int  name_w;
              int  cursor = (idx == sel);
              int  currow = (idx == playing);
              const char *nm = file_mode
                                 ? (const char *)s_mirror_shm->file_name[idx]
                                 : (const char *)s_mirror_shm->sub_name[idx];
              /* 跑马灯状态两个模式各一份？**共用一份**：切模式时下一帧
               * 名字就全变了，sub_mq 会被 lm_marquee_set() 重设，不会
               * 出现"文件列表沿用子曲滚动位置"的错觉。 */
              lm_marquee_t *m = &s->sub_mq[i];
              int  *mq_idx   = file_mode ? &s->fq_idx[i] : &s->sub_mq_idx[i];
              char *mq_txt   = file_mode ? s->fq_txt[i] : s->sub_mq_txt[i];

              /* 正在播：左侧实心三角（4x5） */
              if (currow)
                {
                  lm_box(g, 1, (float)(y + 1), 1.f, 3.f);
                  lm_box(g, 2, (float)(y + 2), 1.f, 1.f);
                }

              snprintf(num, sizeof(num), "%d ", idx + 1);
              lm_text(g, 7, y, num);
              name_x += lm_text_w(g, num);

              dur[0] = '\0';
              if (!file_mode && s_mirror_shm->sub_len_s[idx] > 0)
                {
                  snprintf(dur, sizeof(dur), "%d:%02d",
                           s_mirror_shm->sub_len_s[idx] / 60,
                           s_mirror_shm->sub_len_s[idx] % 60);
                  dur_w = lm_text_w(g, dur) + 3;   /* 3 px 隔开名字和时长 */
                }

              /* 名字区右边界 = 时长左边界（没有时长就贴右边）。 */
              name_w = (LM_W - 2 - dur_w) - name_x;
              if (name_w < 8) name_w = 8;

              if (nm[0] != '\0')
                {
                  /* 文字变了才重设（lm_marquee_set 会把 t 归零，每帧调
                   * 一次就永远不滚）。**必须比内容，不能只比行号** ——
                   * 换文件时行号一样、名字全变了。 */
                  if (*mq_idx != idx || strcmp(mq_txt, nm) != 0)
                    {
                      *mq_idx = idx;
                      snprintf(mq_txt, MSHM_SUB_NAME + 1, "%s", nm);
                      lm_marquee_set(m, mq_txt);
                    }

                  m->width = (float)name_w;
                  lm_marquee_draw(m, g, (float)name_x, (float)y);
                  lm_font(g, LM_FONT_TINY);   /* marquee 会改字体，复位 */
                }

              if (dur[0] != '\0')
                {
                  lm_text_right(g, LM_W - 2, y, dur);
                }

              /* 光标框：整行 1 px 描边，和"正在播"的三角分开表达。
               *
               * **两条横线一律落在空白行上，绝不压选中项自己的像素。**
               *
               * 数字是量出来的（tools/glyphrows.c 逐像素打点），不是猜的：
               * 4x6 字体 pos-top 画在 y 上时字形占 y+1..y+6，y 与 y+7 是
               * 空行；lm_frame 的两条横线在 y 和 y+h-1。所以框必须
               * y..y+7，即 h=8。 */
              if (cursor)
                {
                  float fy = (float)list_y + (fsel - (float)top) * (float)row_h;
                  float fh = 8.f;

                  /* 最后一行贴着屏底：bottom 线会出屏（y=127 时到 128），
                   * 收一像素保持方块合口。 */
                  if (fy + fh - 1.f > (float)(LM_H - 1))
                    fh = (float)(LM_H - 1) - fy;

                  /* **竖线必须避开文字**：时长是 lm_text_right(LM_W-2)，
                   * 最后一个点亮的列是 125。框从 x=3 起、宽 LM_W-4，
                   * 右竖线落在 x=126 —— 正好在 125 右边一格。 */
                  lm_frame(g, 3, fy, (float)(LM_W - 4), fh);
                }

              (void)playing;
            }
        }
    }
#endif
}

/* 子曲列表的按键。
 *
 * 旋钮**不在**这里处理 —— 编码器在 pump_encoder() 里被截住（播放器页上
 * 转轮只移动光标，不切换，用户明确要求"不是说一扭就切换"）。这里只管
 * SW：短按 = 播放光标那一项（报给宿主），长按由 LUMEN 统一处理（回主页）。
 *
 * 但如果长按期间转了轮子，pump_encoder() 已经把 long_fired 置上，
 * BACK LONG 就不会发出来 —— 那时旋转是切文件，不是退出。 */
static bool st_key(lm_page_t *p, lm_event_t e)
{
  status_t *s = (status_t *)p;

  /* 短按 SW（< 500 ms）= 播放/打开光标那一项。
   *
   * 子曲模式 -> MSHM_NAV_PLAY，让宿主切到这一首子曲。
   * 文件模式 -> MSHM_NAV_FILE **带绝对值**，宿主直接跳到那一首。
   *             （跳文件和"上一首/下一首"是两个 op，不能混用：
   *              按住转轮发的是 ±1，这里发的是下标。） */
  if (e.key == LM_KEY_OK && e.kind == LM_PRESS)
    {
#ifdef HAVE_MIRROR_SHM
      if (s_mirror_shm != NULL)
        {
          if (s->list_mode != 0)
            {
              if (s->file_n_seen > 0)
                {
                  (void)mshm_nav_push(s_mirror_shm, MSHM_NAV_FILE_AT,
                                      (int16_t)s->file_sel);
                  return true;
                }
            }
          else if (s->sub_n_seen > 0)
            {
              (void)mshm_nav_push(s_mirror_shm, MSHM_NAV_PLAY,
                                  (int16_t)s->sub_sel);
              return true;
            }
        }
#endif
      return false;
    }

  /* 长按 SW 500..1500 ms 松手 = BACK PRESS。在播放器页上它的含义是
   * **切换列表**，而不是退出页面 —— 用户明确要求"0.5s 到 1s 内是
   * 切换 sub 列表为文件列表"。
   *
   * 1.5 s 以上是 BACK LONG，由 LUMEN 的全局手势直接回主页，不会走到
   * 这里（dispatch 的第 2 步先吃掉了）。 */
  if (e.key == LM_KEY_BACK && e.kind == LM_PRESS)
    {
      s->list_mode = !s->list_mode;
      /* The rows share marquee objects. Rebind text even if the returning
       * list still has exactly the same indices and labels as before. */
      for (unsigned i = 0; i < sizeof(s->sub_mq) / sizeof(s->sub_mq[0]); ++i)
        s->sub_mq_idx[i] = s->fq_idx[i] = -1;
      return true;
    }

  return false;
}

static const lm_page_ops_t status_ops =
{
  st_enter, NULL, NULL, st_key, st_update, st_render, NULL, NULL
};

/****************************************************************************
 * 设置：滑条 / 对话框 / toast / 开关 / 选项
 ****************************************************************************/

static void on_bright(lm_ui_t *ui, int32_t v, void *ctx)
{
  (void)ctx;
  lm_setting_set(ui, LM_S_BRIGHTNESS, v);
}

static void fmt_bright(lm_ui_t *ui, char *out, int n)
{
  snprintf(out, (size_t)n, "%d%%", (int)lm_setting(ui, LM_S_BRIGHTNESS));
}

static void open_bright(lm_menu_t *m, int i)
{
  lm_sheet_desc_t d;

  (void)i;

  d.title     = "Brightness";
  d.value     = lm_setting(m->base.ui, LM_S_BRIGHTNESS);
  d.lo        = 10;
  d.hi        = 100;
  d.step      = 10;
  d.on_change = on_bright;
  d.ctx       = NULL;

  lm_sheet(m->base.ui, &d);
}

static void reset_done(lm_ui_t *ui, int choice, void *ctx)
{
  int k;

  (void)ctx;

  if (choice != 1) return;

  for (k = 0; k < S_COUNT; k++) lm_setting_set(ui, k, g_defaults[k]);
  lm_toast(ui, "Settings reset", LM_ICON_CHECK);
}

static void open_reset(lm_menu_t *m, int i)
{
  lm_dialog_desc_t d;
  float r[4];

  (void)i;

  lm_menu_focus(m, r);

  d.title       = "Reset";
  d.message     = "Restore defaults?";
  d.buttons[0]  = "Cancel";
  d.buttons[1]  = "Reset";
  d.default_btn = 0;
  d.busy_btn    = 1;
  d.busy_s      = 0.9f;
  d.busy_text   = "Resetting";
  d.origin_x    = r[0] + r[2] / 2;
  d.origin_y    = r[1] + r[3] / 2;
  d.cb          = reset_done;
  d.ctx         = NULL;

  lm_dialog(m->base.ui, &d);
}

static void toast_hello(lm_menu_t *m, int i)
{
  (void)i;
  lm_toast(m->base.ui, "Hello from LUMEN", LM_ICON_INFO);
}

static const lm_option_t sleep_opts[] =
{
  { 0, "Never" }, { 15, "15s" }, { 30, "30s" }, { 60, "60s" },
};

static const lm_option_t motion_opts[] =
{
  { 100, "Normal" }, { 50, "Slow" }, { 150, "Fast" },
};

static const lm_option_t rot_opts[] =
{
  { 0, "0" }, { 90, "90" }, { 180, "180" }, { 270, "270" },
};

static const lm_menu_item_t display_items[] =
{
  LM_ITEM_TOGGLE ("Invert",     LM_S_INVERT),
  LM_ITEM_OPTION ("Auto sleep", LM_S_AUTOSLEEP, sleep_opts),
  LM_ITEM_OPTION ("Motion",     LM_S_MOTION, motion_opts),
  LM_ITEM_SHEET  ("Brightness", open_bright, fmt_bright),
  LM_ITEM_OPTION ("Rotation",   S_ROTATION, rot_opts),
};

LM_MENU_DEFINE(display_menu, "Display", display_items);

static const lm_option_t output_opts[] =
{
  { 0, "PC EMU" }, { 1, "Hardware" },
};

static const lm_menu_item_t settings_items[] =
{
  LM_ITEM_SUBMENU("Display",        &display_menu.base),
  LM_ITEM_OPTION ("Output",         S_OUTPUT, output_opts),
  LM_ITEM_ACTION ("Toast",          toast_hello),
  LM_ITEM_ACTION ("Reset defaults", open_reset),
};

LM_MENU_DEFINE(settings_menu, "Settings", settings_items);

/****************************************************************************
 * 关于
 ****************************************************************************/

static void about_render(lm_page_t *p, lm_gfx_t *g)
{
  static const char *lines[] =
  {
    "RP2350A / NuttX",
    "SH1107 128x128 I2C",
    "Encoder 18 19 22",
    "UI: LUMEN AGPL-3.0",
    NULL
  };

  int i;

  status_bar(p->ui, g, 0);
  lm_dotted_hline(g, 0, 8, LM_W, 2);

  lm_icon_about(g, LM_W / 2.f, 40, 18, p->age * 1.5f);

  lm_font(g, LM_FONT_UI);
  lm_text_center(g, LM_W / 2.f, 58, "SPFM SID 6581");

  lm_font(g, LM_FONT_TINY);
  for (i = 0; lines[i] != NULL; i++)
    {
      lm_text(g, 6, (float)(72 + i * 11), lines[i]);
    }
}

static const lm_page_ops_t about_ops =
{
  NULL, NULL, NULL, NULL, NULL, about_render, NULL, NULL
};

static lm_page_t about_page = { &about_ops, "About", NULL, 0 };

/****************************************************************************
 * 主菜单：图标轮播
 ****************************************************************************/

#define N_ITEMS   5
#define CAR_CY    50.f
#define CAR_SP    42.f
#define CAR_BIG   20.f
#define CAR_SMALL 14.f
#define DOT_GAP   7.f

typedef struct
{
  const char *label;
  lm_icon_fn  icon;
  lm_page_t  *page;
} car_item_t;

static car_item_t s_items[N_ITEMS];

typedef struct
{
  lm_page_t   base;
  int         sel;
  bool        intro;
  bool        primed;
  lm_spring_t pos, label, lead, trail, pulse, squash;
  lm_spring_t act[N_ITEMS];
  float       phase[N_ITEMS];
} home_t;

static home_t s_home;

static void home_enter(lm_page_t *p)
{
  home_t *h = (home_t *)p;
  int i;

  if (h->primed)
    {
      h->intro = false;
      return;
    }

  h->primed = true;
  h->sel = 0;

  lm_spring_init(&h->pos,    LM_MOTION_CAROUSEL, 0, CAR_SP);
  lm_spring_init(&h->label,  LM_MOTION_FOLLOW,   0, 58);
  lm_spring_init(&h->lead,   LM_MOTION_SNAPPY,   0, DOT_GAP);
  lm_spring_init(&h->trail,  LM_MOTION_FOLLOW,   0, DOT_GAP);
  lm_spring_init(&h->pulse,  LM_MOTION_BOUNCY,   0, 3);
  lm_spring_init(&h->squash, LM_MOTION_PRESS,    0, CAR_BIG);

  for (i = 0; i < N_ITEMS; i++)
    {
      lm_spring_init(&h->act[i], LM_MOTION_GENTLE, i == 0 ? 1.f : 0.f, 30);
      h->phase[i] = 0;
    }
}

static void home_resume(lm_page_t *p)
{
  ((home_t *)p)->intro = false;
}

static bool home_key(lm_page_t *p, lm_event_t e)
{
  home_t *h = (home_t *)p;

  if ((e.key == LM_KEY_PREV || e.key == LM_KEY_NEXT) && lm_ev_step(e))
    {
      int d = e.key == LM_KEY_PREV ? -1 : 1;
      int n = h->sel + d;
      int i;

      if (n >= 0 && n < N_ITEMS)
        {
          h->sel = n;
          lm_spring_set(&h->pos, (float)n);
          lm_spring_set(&h->lead, (float)n);
          lm_spring_poke(&h->pulse, 1.f);
          for (i = 0; i < N_ITEMS; i++)
            lm_spring_set(&h->act[i], i == n ? 1.f : 0.f);
        }
      else
        {
          /* 到头：橡皮筋，越过端点再被系统拉回来 */
          lm_spring_kick(&h->pos, (float)d * 4.5f);
          lm_spring_kick(&h->lead, (float)d * 3.f);
          lm_spring_poke(&h->pulse, -1.2f);
          lm_haptic(p->ui);
        }

      return true;
    }

  if (e.key == LM_KEY_OK && e.kind == LM_PRESS)
    {
      lm_spring_poke(&h->squash, 0.18f);
      if (s_items[h->sel].page != NULL)
        {
          lm_push(p->ui, s_items[h->sel].page, LM_TR_ZOOM);
        }
      return true;
    }

  return false;
}

static void home_focus(lm_page_t *p, float r[4])
{
  const float s = CAR_BIG + 8;

  (void)p;

  r[0] = LM_W / 2.f - s / 2;
  r[1] = CAR_CY - s / 2;
  r[2] = s;
  r[3] = s;
}

static void home_update(lm_page_t *p, float dt)
{
  home_t *h = (home_t *)p;
  lm_spring_t *ss[] = { &h->pos, &h->label, &h->lead, &h->trail,
                        &h->pulse, &h->squash };
  unsigned i;

  lm_spring_set(&h->label, h->pos.value);
  lm_spring_set(&h->trail, h->lead.value);

  for (i = 0; i < sizeof(ss) / sizeof(ss[0]); i++) lm_spring_update(ss[i], dt);

  for (i = 0; i < N_ITEMS; i++)
    {
      lm_spring_update(&h->act[i], dt);
      h->phase[i] += dt * h->act[i].value;
    }
}

static float home_intro(home_t *h, float delay, float dur, lm_curve_t c)
{
  return h->intro ? lm_curve(c, (h->base.age - delay) / dur) : 1.f;
}

static void icon_xy(home_t *h, int i, float d, float *x, float *y, float *vis)
{
  float ad = lm_absf(d);
  float t;
  float side;
  float u;

  *x = LM_W / 2.f + d * CAR_SP;
  *y = CAR_CY + lm_minf(3.f, 2.f * ad * ad);
  *vis = 1.f;

  if (!h->intro) return;

  t = lm_clamp01((h->base.age - 0.1f - 0.075f * lm_absf((float)(i - h->sel))) / 0.6f);
  if (t >= 1) return;

  side = d < 0 ? -1.f : d > 0 ? 1.f : 0.f;
  u = lm_curve(LM_CURVE_STANDARD, t);

  lm_qbez(LM_W / 2.f + side * 20, LM_H + 16, *x + side * 26, *y - 20,
          *x, *y, u, x, y);
  *vis = lm_clamp01(t * 2.5f);
}

static void corners(lm_gfx_t *g, float cx, float cy, float r, float len)
{
  float x0 = cx - r;
  float y0 = cy - r;
  float x1 = cx + r - 1;
  float y1 = cy + r - 1;

  lm_hline(g, x0, y0, len);          lm_vline(g, x0, y0, len);
  lm_hline(g, x1 - len + 1, y0, len); lm_vline(g, x1, y0, len);
  lm_hline(g, x0, y1, len);          lm_vline(g, x0, y1 - len + 1, len);
  lm_hline(g, x1 - len + 1, y1, len); lm_vline(g, x1, y1 - len + 1, len);
}

static void home_render(lm_page_t *p, lm_gfx_t *g)
{
  home_t *h = (home_t *)p;
  float sb = home_intro(h, 0.05f, 0.4f, LM_CURVE_DECEL);
  float pos;
  float vel_px;
  int i;

  lm_gfx_off_push(g, 0, -9.f * (1 - sb));
  status_bar(p->ui, g, 0);
  lm_gfx_off_pop(g);

  lm_dotted_hline(g, 0, 8, LM_W, 2);

  pos = h->pos.value;
  vel_px = h->pos.vel * CAR_SP / 60.f;

  for (i = 0; i < N_ITEMS; i++)
    {
      float d = (float)i - pos;
      float ad = lm_absf(d);
      float size;
      float x;
      float y;
      float vis;

      if (ad > 2.2f) continue;

      size = lm_lerpf(CAR_BIG, CAR_SMALL, lm_clamp01(ad));
      if (i == h->sel) size *= 1 - h->squash.value;

      icon_xy(h, i, d, &x, &y, &vis);

      /* 侧边两颗不再按距离做 alpha 抖动 —— 单色屏上那是 4x4 Bayer 网纹，
       * 看着就是"半透明发脏"。改成和状态页一样实心小图标，远近只靠
       * 尺寸（20 -> 14）区分。 */

      if (lm_absf(vel_px) > 1.6f && !h->intro)
        {
          /* 快速运动留模糊拖影，而不是闪成一片 */
          lm_gfx_alpha(g, vis * 0.35f);
          s_items[i].icon(g, x + vel_px * 0.55f, y, size, h->phase[i]);
          lm_gfx_alpha(g, vis * 0.15f);
          s_items[i].icon(g, x + vel_px * 1.1f, y, size, h->phase[i]);
        }

      lm_gfx_alpha(g, vis);
      s_items[i].icon(g, x, y, size, h->phase[i]);
    }

  lm_gfx_alpha(g, 1);

  {
    float e = home_intro(h, 0.4f, 0.5f, LM_CURVE_OVERSHOOT);

    if (e > 0)
      {
        float spread = 15.5f + h->pulse.value * 2.5f +
                       lm_minf(3.f, lm_absf(h->pos.vel) * 1.2f);

        corners(g, LM_W / 2.f, CAR_CY,
                spread * e * (1 - h->squash.value * 0.6f), 5);
      }
  }

  {
    float lp = h->label.value;
    float le = home_intro(h, 0.3f, 0.45f, LM_CURVE_DECEL);

    lm_font(g, LM_FONT_UI);
    lm_gfx_clip_push(g, 8, 76, LM_W - 16, 10);

    for (i = 0; i < N_ITEMS; i++)
      {
        float d = (float)i - lp;
        float lvl = lm_clamp01(1 - lm_absf(d) * 1.25f) * le;

        if (lm_absf(d) > 1.2f || lvl <= 0) continue;

        lm_gfx_alpha(g, lvl);
        lm_text_center(g, LM_W / 2.f + d * 58, 77 + (1 - le) * 6,
                       s_items[i].label);
      }

    lm_gfx_alpha(g, 1);
    lm_gfx_clip_pop(g);
  }

  {
    float de = home_intro(h, 0.45f, 0.4f, LM_CURVE_DECEL);

    if (de > 0)
      {
        float x0 = LM_W / 2.f - (N_ITEMS - 1) * DOT_GAP / 2;
        float lx = x0 + h->lead.value * DOT_GAP;
        float tx = x0 + h->trail.value * DOT_GAP;
        float lo = lm_minf(lx, tx);

        lm_hline(g, lo, 94, lm_maxf(lx, tx) - lo + 1);

        for (i = 0; i < N_ITEMS; i++)
          {
            lm_pixel(g, x0 + i * DOT_GAP, 94);
          }
      }
  }

  lm_font(g, LM_FONT_TINY);
  lm_text_center(g, LM_W / 2.f, 106, "turn: <>   press: OK");
  lm_text_center(g, LM_W / 2.f, 116, "hold 0.4s: back");
}

static const lm_page_ops_t home_ops =
{
  home_enter, home_resume, NULL, home_key, home_update, home_render,
  home_focus, NULL
};

/****************************************************************************
 * 开机页
 ****************************************************************************/

typedef struct
{
  lm_page_t base;
  bool handed;
} boot_t;

static boot_t s_boot;

static void boot_hand_off(lm_page_t *p)
{
  boot_t *b = (boot_t *)p;

  if (b->handed) return;
  b->handed = true;
  lm_replace(p->ui, &s_home.base, LM_TR_FADE);
}

static void boot_enter(lm_page_t *p)
{
  ((boot_t *)p)->handed = false;
}

static bool boot_key(lm_page_t *p, lm_event_t e)
{
  if (e.kind == LM_PRESS) boot_hand_off(p);
  return true;
}

static void boot_update(lm_page_t *p, float dt)
{
  (void)dt;

  if (p->age >= 1.6f) boot_hand_off(p);
}

static void boot_render(lm_page_t *p, lm_gfx_t *g)
{
  float t = p->age;
  float e = lm_curve(LM_CURVE_OVERSHOOT, lm_clamp01((t - 0.1f) / 0.5f));

  if (e <= 0)
    {
      lm_box(g, 0, 0, LM_W, LM_H);
      lm_buf_fade(g->target, lm_remap(t, 0.f, 0.1f, 1.f, 0.f));
      return;
    }

  lm_font(g, LM_FONT_LOGO);
  lm_text_center(g, LM_W / 2.f, 34 - 6 * (1 - e), "RPFM");

  lm_font(g, LM_FONT_UI);
  if (t > 0.45f)
    {
      lm_text_center(g, LM_W / 2.f, 66, "Raspberry Pi Pico 2 FM");
    }

  if (t > 0.60f)
    {
      lm_text_center(g, LM_W / 2.f, 79, "RSID Hardware Player");
    }

  if (t > 0.75f)
    {
      float d = lm_curve(LM_CURVE_DECEL, lm_clamp01((t - 0.75f) / 0.5f));
      lm_hline(g, LM_W / 2.f - 40 * d, 94, 80 * d);
    }
}

static const lm_page_ops_t boot_ops =
{
  boot_enter, NULL, NULL, boot_key, boot_update, boot_render, NULL, NULL
};

/****************************************************************************
 * port
 ****************************************************************************/

static uint32_t port_millis(void *ctx)
{
#ifdef SPFM_MPY
  return mpy_ms;
#else
  struct timespec ts;

  (void)ctx;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
#endif
}

/**************************************************************************** * 自动化走查（--walk）
 *
 * 为什么要有这个东西：界面写出来只验证"能显示"是不够的。每一条菜单路径、
 * 每一个叠层（toast / dialog / sheet）、每一次进出动画，都必须有人真的走
 * 一遍，并且能"看见"走的结果。人不在的时候，就让 MCU 自己走：
 *
 *   - 按脚本逐条投按键（NEXT / PREV / OK / BACK / 长按 BACK）
 *   - 每一步打一行状态：深度、当前页标题、叠层数、转场是否在动、帧率、I2C 错误
 *   - 关键屏把整个 128x128 帧缓冲 dump 成 ASCII 写进 littlefs
 *   - 结束打 WALK-OK 或 WALK-FAIL
 *
 * 日志与截图都能用 HID（rpfm_fs get）取回来，不需要人盯着屏幕，
 * 也不需要串口传文件。
 ****************************************************************************/

#define WALK_SHOT  "/mnt/xipfs/WSHOT"     /* 后面接两位序号 */

enum
{
  WK_HOME, WK_NEXT, WK_PREV, WK_OK, WK_BACK, WK_BACKLONG,
  WK_DUMP, WK_SNAP, WK_CHECK, WK_END
};

typedef struct
{
  uint16_t    wait;      /* 距上一步的毫秒数 */
  uint8_t     act;
  const char *note;
  uint8_t     exp_depth;   /* WK_CHECK：期望的栈深度，0 = 不检查 */
  const char *exp_title;   /* WK_CHECK：期望的栈顶页标题，NULL = 不检查 */
  uint8_t     exp_overlay; /* WK_CHECK：期望的叠层数，0xff = 不检查 */
} wstep_t;

/* 走查脚本。**每进一个页面都要有一条 WK_CHECK**：光打印状态不算验证，
 * 必须断言"深度、页面标题、叠层数"和预期一致，走错一步立刻 WALK-FAIL。
 *
 * 菜单语义（很容易记错，这里写清楚）：
 *   主菜单图标  0 Console / 1 Status / 2 Settings / 3 Display / 4 About
 *   Settings    0 Display(子菜单) / 1 Toast / 2 Reset defaults
 *   Display     0 Invert(开关) / 1 Auto sleep(选项) / 2 Motion(选项)
 *               3 Brightness(滑条叠层) / 4 Rotation(选项 0/90/180/270)
 *   进菜单时 sel 落在 0，所以"直接 OK"就是选第一项，**不要再先 NEXT**。
 *   这正是上一版走查走错的地方：多按了一次 NEXT，跑到 Toast 上去了。
 */
static const wstep_t g_walk[] =
{
  /* 轮播的 sel 是**有状态**的：退回来时停在原处，不会重置成 0。
   * 所以每一步 NEXT 的个数都要按当前 sel 算，注释里写了目标 sel。 */
  {  200, WK_HOME,  "wait for boot page to hand off" },
  {  600, WK_CHECK, "home, sel=0",                1, "SPFM", 0 },
  {  600, WK_DUMP,  "home screenshot" },

  /* sel 0 = Console */
  {  300, WK_OK,    "OK on Console" },
  { 1400, WK_CHECK, "console page",               2, "Console", 0 },
  {  400, WK_PREV,  "scroll up 1 (history)" },
  {  400, WK_PREV,  "scroll up 2" },
  {  600, WK_DUMP,  "console scrolled screenshot" },
  {  400, WK_NEXT,  "scroll down 1" },
  {  400, WK_NEXT,  "scroll down 2 (back to live)" },
  {  600, WK_CHECK, "console back to live",       2, "Console", 0 },
  {  600, WK_DUMP,  "console screenshot" },
  {  300, WK_BACK,  "BACK -> home" },
  {  900, WK_CHECK, "home, sel=0",                1, "SPFM", 0 },

  /* sel 0 -> 1 = Status */
  {  300, WK_NEXT,  "turn to sel=1 Status" },
  {  300, WK_OK,    "OK on Status" },
  { 1400, WK_CHECK, "status page",                2, "Status", 0 },
  {  600, WK_DUMP,  "status screenshot" },
  {  300, WK_BACK,  "BACK -> home" },
  {  900, WK_CHECK, "home, sel=1",                1, "SPFM", 0 },

  /* sel 1 -> 2 = Settings */
  {  300, WK_NEXT,  "turn to sel=2 Settings" },
  {  300, WK_OK,    "OK on Settings" },
  {  900, WK_CHECK, "settings menu",              2, "Settings", 0 },
  {  600, WK_DUMP,  "settings screenshot" },

  /* Settings 进菜单 sel=0 = Display 子菜单 */
  {  300, WK_OK,    "OK on Display submenu" },
  {  900, WK_CHECK, "display submenu",            3, "Display", 0 },
  {  600, WK_DUMP,  "display submenu screenshot" },

  /* Display: 0 Invert / 1 Auto sleep / 2 Motion / 3 Brightness */
  {  300, WK_OK,    "toggle Invert on" },
  {  900, WK_DUMP,  "invert applied" },
  {  300, WK_OK,    "toggle Invert off" },
  {  900, WK_DUMP,  "invert restored" },

  {  300, WK_NEXT,  "sel Auto sleep" },
  {  300, WK_OK,    "cycle Auto sleep" },
  {  700, WK_DUMP,  "auto sleep changed" },

  {  300, WK_NEXT,  "sel Motion" },
  {  300, WK_OK,    "cycle Motion" },
  {  700, WK_DUMP,  "motion changed" },
  {  300, WK_OK,    "cycle Motion again" },
  {  700, WK_DUMP,  "motion restored" },

  {  300, WK_NEXT,  "sel Brightness" },
  {  300, WK_OK,    "open brightness sheet" },
  /* 滑条是**叠层**，不压栈：depth 仍是 3，ov 变 1 */
  {  900, WK_CHECK, "brightness sheet up",        3, "Display", 1 },
  {  600, WK_DUMP,  "sheet screenshot" },
  {  260, WK_PREV,  "sheet -10" },
  {  260, WK_PREV,  "sheet -10" },
  {  700, WK_DUMP,  "sheet lowered" },
  {  300, WK_OK,    "close sheet" },
  {  900, WK_CHECK, "sheet closed",               3, "Display", 0 },

  /* Display: 4 Rotation —— 依次转 90 / 180 / 270 / 回 0。
   *
   * 每一步都做两件事：
   *   WK_SNAP  不强制刷新，核对面板里此刻真的是完整的新朝向（判据）
   *   WK_DUMP  整屏重发，留一张和 0 度可逐像素比的完整帧（证据）
   * 只做 WK_DUMP 是验不出"换角度漏整屏重发"的，因为它自己就会补全。 */
  {  300, WK_NEXT,  "sel Rotation" },
  {  300, WK_OK,    "rotation -> 90" },
  {  500, WK_SNAP,  "rot90 panel as-is" },
  {  300, WK_DUMP,  "rot90 screenshot" },
  {  300, WK_OK,    "rotation -> 180" },
  {  500, WK_SNAP,  "rot180 panel as-is" },
  {  300, WK_DUMP,  "rot180 screenshot" },
  {  300, WK_OK,    "rotation -> 270" },
  {  500, WK_SNAP,  "rot270 panel as-is" },
  {  300, WK_DUMP,  "rot270 screenshot" },
  {  300, WK_OK,    "rotation -> 0" },
  {  500, WK_SNAP,  "rot0 panel as-is" },
  {  300, WK_DUMP,  "rot0 screenshot again" },

  {  300, WK_BACK,  "BACK -> Settings" },
  {  900, WK_CHECK, "settings again",             2, "Settings", 0 },

  /* Settings: 1 Toast */
  {  300, WK_NEXT,  "sel Toast" },
  {  300, WK_OK,    "fire toast" },
  {  600, WK_CHECK, "toast visible",              2, "Settings", 1 },
  {  600, WK_DUMP,  "toast screenshot" },
  { 2000, WK_CHECK, "toast auto-dismissed",       2, "Settings", 0 },

  /* Settings: 2 Reset defaults */
  {  300, WK_NEXT,  "sel Reset defaults" },
  {  300, WK_OK,    "open reset dialog" },
  {  900, WK_CHECK, "reset dialog up",            2, "Settings", 1 },
  {  600, WK_DUMP,  "dialog screenshot" },
  {  300, WK_NEXT,  "sel Reset button" },
  {  300, WK_OK,    "confirm reset" },
  /* 时序：dialog busy 0.9 s -> 关闭动画 -> 弹出 "Settings reset" toast
   * 1.8 s -> 自行消失。全加起来约 3 s，所以这里必须等满 4 s 才能
   * 断言"叠层已清空"。等待时间短了只会测到 toast 还在，不是 bug。 */
  { 4000, WK_CHECK, "reset done, toast gone",     2, "Settings", 0 },
  {  600, WK_DUMP,  "after reset" },

  {  300, WK_BACK,  "BACK -> home" },
  {  900, WK_CHECK, "home, sel=2",                1, "SPFM", 0 },

  /* sel 2 -> 3 = Display (直接进) */
  {  300, WK_NEXT,  "turn to sel=3 Display" },
  {  300, WK_OK,    "OK on Display" },
  /* 900 ms 在这里是卡边的：OK 之后同时有"主页入场动画"+"页面 zoom 转场"
   * 两段叠着跑，帧率掉到 30 出头时 zoom 会超过 900 ms 还没落定，
   * 断言就读到 tr=1 而误判 FAIL。给到 1400，和 Console / Status 一致。 */
  { 1400, WK_CHECK, "display via carousel",       2, "Display", 0 },
  {  600, WK_DUMP,  "display via carousel shot" },
  {  300, WK_BACK,  "BACK -> home" },
  {  900, WK_CHECK, "home, sel=3",                1, "SPFM", 0 },

  /* sel 3 -> 4 = About */
  {  300, WK_NEXT,  "turn to sel=4 About" },
  {  300, WK_OK,    "OK on About" },
  {  900, WK_CHECK, "about page",                 2, "About", 0 },
  {  600, WK_DUMP,  "about screenshot" },
  {  300, WK_OK,    "OK on About (inert)" },
  {  700, WK_CHECK, "about still there",          2, "About", 0 },
  {  300, WK_BACK,  "BACK -> home" },
  {  900, WK_CHECK, "home, sel=4",                1, "SPFM", 0 },

  {  400, WK_BACKLONG, "long BACK on home -> sleep" },
  { 1600, WK_DUMP,  "panel asleep" },
  {  300, WK_OK,    "OK wakes panel" },
  { 1400, WK_CHECK, "awake again",                1, "SPFM", 0 },
  {  600, WK_DUMP,  "awake screenshot" },

  {    0, WK_END,   "walkthrough complete" },
};

static volatile sig_atomic_t s_quit;   /* 定义在 main 旁边，这里先用 */

static int      s_walk;
static int      s_walk_i;
static uint32_t s_walk_t;
static int      s_walk_shots;
static int      s_walk_bad;

/* 日志只走 console，不落 flash。
 *
 * 曾经写成 /mnt/xipfs/WALKLOG 并用 fopen 从头开到尾。xipfs 对"长度未知"
 * 的文件是**贪婪预留**：第一次写就把当下最大的连续空闲区整块占住，直到
 * close 才裁剪归还。这个日志文件跨越整个走查，等于把卷一直占在手里，
 * 后面 open 出来的 WTRACE 就在 xipfs_write 里拿到 -ENOSPC（errno 28），
 * 而 df 还显示三千多块空闲 —— 看起来完全自相矛盾。
 *
 * 日志本来就会被上位机从串口完整收走（run_walk.py 转存成 WALKLOG），
 * 所以这里只 printf，不再落盘。 */
static void walk_log(const char *fmt, ...)
{
  char line[200];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);

  printf("W %s\n", line);
  fflush(stdout);
}

static void walk_shoot(int force);

static void walk_dump(void)
{
  walk_shoot(1);
}

/* 不做任何强制刷新的快照：只读旁路缓冲，看面板里**此刻真的是什么**。
 *
 * walk_dump 每次都强制整屏发（为了得到完整的一帧），这正好把平时的脏页
 * 路径盖住 —— 换旋转角度的那个 bug 就是这样在走查里活了很久：整屏强制
 * 一刷，混着两种朝向的画面立刻被覆盖成正的。所以切完角度要额外做一次
 * WK_SNAP，既不发全屏也不改状态，只核对面板内容。 */
static void walk_snap(void)
{
  walk_shoot(0);
}

/* 走查的关键屏截图。force=1 时先整屏重发再取旁路，得到完整一帧；
 * force=0 时只取当前旁路，用来验证"不强制刷新会怎样"。 */
static void walk_shoot(int force)
{
  /* 截的是**总线旁路**，不是帧缓冲。
   *
   * 帧缓冲只能证明"UI 想画这些"；旁路记录的是 ioctl 成功之后、真正交给
   * I2C 控制器的那批数据字节，分页/分块/列地址递增都在里面。面板是只写
   * 设备（SH1107 在 I2C 下没有读命令），所以这是没有摄像头时最接近
   * "截图"的东西。
   *
   * 同时和帧缓冲逐字节比对，把差异记进日志：只要驱动发错页/错列，
   * mismatch 就不为 0。
   */
  static uint8_t wire[LM_FB_BYTES];
  const uint8_t *fb = lm_gfx_screen(&s_ui.gfx);
  char path[48];
  char line[LM_W + 2];
  uint16_t valid = 0;
  int x;
  int y;
  int fd;
  int stale = 0;
  uint32_t digest = 0;

  /* 直接把当前帧缓冲整屏推一次总线，然后立刻取旁路快照。
   *
   * 为什么不是设 force_full 再调 lm_ui_tick：那会在主循环的 tick 序列里
   * 再插一次 tick，动画相位、按键计时都会被推进两次。这里只是"把这一刻
   * 的画面完整发出去"，不该改变 UI 的状态。
   *
   * 为什么必须整屏发：平时是脏页刷新，没变的页根本不上总线，旁路里还是
   * 上一次的内容，直接截会得到半新半旧的图。 */
  /* 录制这一屏的原始 I2C 事务，给上位机从机模拟器回放用 */
  if (force)
    {
      sh1107_trace_begin();
      sh1107_flush_pages(fb, 0xffff, ui_rot());   /* 16 页全发 */
      sh1107_trace_end();
    }

  sh1107_wire_snapshot(wire, &valid);

  snprintf(path, sizeof(path), WALK_SHOT "%02d", s_walk_shots);

  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0)
    {
      walk_log("shot %d: open %s failed %d", s_walk_shots, path, errno);
      return;
    }

  /* 输出**逻辑方向**的图（和以前一样，可以直接和旧截图 diff）。
   *
   * 旁路缓冲里存的是面板实际收到的字节，旋转之后它是转过的画面，
   * 所以取点时要把逻辑坐标反推成面板坐标（sh1107_page_bytes 的逆变换）：
   *
   *   0    panel(col,row) = (x, y)
   *   90   panel           = (127 - y, x)
   *   180  panel           = (127 - x, 127 - y)
   *   270  panel           = (y, 127 - x) */
  {
    int rot = ui_rot();

    for (y = 0; y < LM_H; y++)
      {
        for (x = 0; x < LM_W; x++)
          {
            int col;
            int row;

            switch (rot)
              {
                case 90:  col = LM_W - 1 - y; row = x;            break;
                case 180: col = LM_W - 1 - x; row = LM_H - 1 - y; break;
                case 270: col = y;            row = LM_W - 1 - x; break;
                default:  col = x;            row = y;            break;
              }

            line[x] = (wire[(row >> 3) * LM_W + col] & (1u << (row & 7)))
                      ? '#' : '.';
          }

        line[LM_W] = '\n';
        write(fd, line, LM_W + 1);
      }
  }

  close(fd);

  for (x = 0; x < LM_FB_BYTES; x++)
    {
      digest = (digest ^ wire[x]) * 16777619u;
    }

  /* 按页统计"总线上还是旧内容"的页数。脏页刷新时没重画的页在面板里
   * 仍是上一帧，所以和 fb 不同是正常的；stale=0 才说明整屏已经追上 UI。
   *
   * 90/270 下 fb 的页和面板的页不是一回事，要先把 fb 按同样的角度算成
   * 面板页再比，否则整屏都会"stale"。 */
  {
    uint8_t want[LM_W];

    for (y = 0; y < LM_PAGES; y++)
      {
        sh1107_page_bytes(fb, ui_rot(), y, want);

        if (memcmp(wire + (size_t)y * LM_W, want, LM_W) != 0)
          {
            stale++;
          }
      }
  }

  {
    uint32_t fbd = 2166136261u;
    int k;

    for (k = 0; k < LM_FB_BYTES; k++)
      {
        fbd = (fbd ^ fb[k]) * 16777619u;
      }

    walk_log("shot %02d -> %s valid=%04x wire=%08lx fb=%08lx stale=%d "
             "susp=%d err=%d",
             s_walk_shots, path, valid, (unsigned long)digest,
             (unsigned long)fbd, stale, (int)sh1107_suspended(),
             sh1107_errors());

    /* 不强制刷新的快照必须 stale=0。
     *
     * 这条是整个旋转功能唯一真正的判据：它证明"面板里现在这一帧是完整的
     * 新朝向"，而不是混着旧角度的一半。强制刷新的 walk_dump 永远 stale=0，
     * 所以它验不出换角度漏整屏重发这个 bug。 */
    if (!force && stale != 0)
      {
        s_walk_bad++;
        walk_log("FAIL: snap stale=%d, panel not fully at rot %d",
                 stale, ui_rot());
      }
  }

  /* 每张截图附一份原始事务流 /WTRACE00 .. 。
   * 上位机 simulator.py 直接吃这个文件，按协议自己解析命令和数据，
   * 不依赖 MCU 算好的位图 —— 这样"模拟器"才是真的从机模拟。
   * 不强制刷新的快照没有新事务，跳过。 */
  if (force)
  {
    uint16_t n = 0;
    const uint8_t *trace = sh1107_trace_data(&n);
    char tpath[48];
    int tfd;

    snprintf(tpath, sizeof(tpath), "/mnt/xipfs/WTRACE%02d.BIN", s_walk_shots);

    tfd = open(tpath, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (tfd >= 0)
      {
        ssize_t w = write(tfd, trace, n);

        close(tfd);

        /* 目录表是有限的（xipfs 的 dirent 槽位固定），open 成功而 write
         * 失败是可能的；不检查就会得到一个 0 字节的 trace，上位机那边
         * 看起来像"模拟器解析不了"，实际是板子写不进去。 */
        if (w != (ssize_t)n)
          {
            walk_log("trace %02d: short write %d/%u errno=%d (dir full?)",
                     s_walk_shots, (int)w, (unsigned)n, errno);
          }
        else
          {
            walk_log("trace %02d -> %s %u bytes", s_walk_shots, tpath,
                     (unsigned)n);
          }
      }
    else
      {
        walk_log("trace %02d: open failed %d (dir full?)", s_walk_shots,
                 errno);
      }
  }
  s_walk_shots++;
}

/* 一帧 16 页的完整 FNV 哈希。只看两页会漏掉下半屏的叠层（滑块、按钮），
 * 之前 walk 就因此把"亮度条降了"误判成"没变化"。 */
static uint32_t walk_digest(void)
{
  const uint8_t *fb = lm_gfx_screen(&s_ui.gfx);
  uint32_t h = 2166136261u;
  int i;

  for (i = 0; i < LM_FB_BYTES; i++)
    {
      h = (h ^ fb[i]) * 16777619u;
    }

  return h;
}

/* 每一步都报告：深度 / 页面 / 叠层 / 转场 / 帧率 / I2C 错误。
 * 这些都是"界面还活着"的直接证据，比看串口有没有输出可靠。 */
static void walk_state(const char *tag)
{
  lm_page_t *top = lm_top(&s_ui);

  walk_log("[%6lu] %-34s depth=%u page=%-9s ov=%u tr=%d fps=%5.1f err=%d px=%08lx",
           (unsigned long)port_millis(NULL),
           tag,
           s_ui.depth,
           (top != NULL && top->title != NULL) ? top->title : "?",
           s_ui.nov,
           (int)s_ui.tr.active,
           (double)s_ui.fps,
           sh1107_errors(),
           (unsigned long)walk_digest());
}

static void walk_tick(void)
{
  uint32_t now;

  if (!s_walk || s_walk_i < 0)
    {
      return;
    }

  /* 转场飞行中投按键会被 LUMEN 塞进 deferred 队列延后重放，
   * 整个脚本就和小键盘对不上了 —— 之前 walk 中途"退了两层"就是这么来的。
   * 所以按键必须等画面落定。 */
  if (s_ui.tr.active && g_walk[s_walk_i].act != WK_DUMP &&
      g_walk[s_walk_i].act != WK_SNAP &&
      g_walk[s_walk_i].act != WK_CHECK &&
      g_walk[s_walk_i].act != WK_END)
    {
      return;
    }

  /* 开机页 1.6 s 之后自己 lm_replace 到 home。走查第一步必须等它换完，
   * 否则第一个 NEXT 会打到 boot 页上（boot_key 直接 hand_off，被吞掉），
   * 之后整个脚本就和预期错开一格 —— 上一版就是这样从第一步错到末尾。 */
  if (g_walk[s_walk_i].act == WK_HOME)
    {
      lm_page_t *top = lm_top(&s_ui);

      if (top == NULL || top->title == NULL ||
          strcmp(top->title, "SPFM") != 0 || s_ui.tr.active)
        {
          return;
        }

      s_walk_i++;
      s_walk_t = port_millis(NULL);
      return;
    }

  now = port_millis(NULL);

  if (s_walk_t != 0 && (uint32_t)(now - s_walk_t) < g_walk[s_walk_i].wait)
    {
      return;
    }

  s_walk_t = now;

  /* 先记录进入这一步时的状态（也就是上一步的结果），再执行动作。
   * lm_ui_post 只是入队，真正生效要等这一帧的 lm_ui_tick ——
   * 动作后立刻读状态只会读到旧值，之前那版日志因此整整错位一步。 */
  walk_state(g_walk[s_walk_i].note);

  switch (g_walk[s_walk_i].act)
    {
      case WK_NEXT:     lm_ui_post(&s_ui, LM_KEY_NEXT, LM_PRESS); break;
      case WK_PREV:     lm_ui_post(&s_ui, LM_KEY_PREV, LM_PRESS); break;
      case WK_OK:       lm_ui_post(&s_ui, LM_KEY_OK,   LM_PRESS); break;
      case WK_BACK:     lm_ui_post(&s_ui, LM_KEY_BACK, LM_PRESS); break;
      case WK_BACKLONG: lm_ui_post(&s_ui, LM_KEY_BACK, LM_LONG);  break;
      case WK_DUMP:     walk_dump(); break;
      case WK_SNAP:     walk_snap(); break;

      case WK_CHECK:
        {
          /* 断言：深度 / 页面标题 / 叠层数 / 转场已落定。
           * 只打日志不断言等于没验证 —— 上一版"菜单少两项""走错页"
           * 就是这样被日志掩盖过去的。 */
          const wstep_t *w = &g_walk[s_walk_i];
          lm_page_t *top = lm_top(&s_ui);
          const char *title = (top != NULL && top->title != NULL)
                              ? top->title : "?";
          int bad = 0;

          if (w->exp_depth != 0 && s_ui.depth != w->exp_depth)
            {
              walk_log("ASSERT depth: got %u want %u", s_ui.depth,
                       w->exp_depth);
              bad = 1;
            }

          if (w->exp_title != NULL && strcmp(title, w->exp_title) != 0)
            {
              walk_log("ASSERT page: got '%s' want '%s'", title, w->exp_title);
              bad = 1;
            }

          if (w->exp_overlay != 0xff && s_ui.nov != w->exp_overlay)
            {
              walk_log("ASSERT overlays: got %u want %u", s_ui.nov,
                       w->exp_overlay);
              bad = 1;
            }

          if (s_ui.tr.active)
            {
              walk_log("ASSERT settled: transition still active");
              bad = 1;
            }

          if (bad)
            {
              s_walk_bad++;
              walk_log("FAIL at step %d (%s)", s_walk_i, w->note);
            }

          break;
        }

      case WK_END:
        {
          walk_state("END");

          /* 判据：全程不能卡、转场必须落定、I2C 不能累计报错、
           * 深度必须回到 1（走完所有子页都退干净了）。 */
          walk_dump();

          if (s_ui.tr.active || s_ui.depth != 1)
            {
              s_walk_bad++;
              walk_log("FAIL reason: tr=%d depth=%u (expect tr=0 depth=1)",
                       (int)s_ui.tr.active, s_ui.depth);
            }

          if (sh1107_errors() != 0)
            {
              s_walk_bad++;
              walk_log("FAIL reason: %d i2c errors", sh1107_errors());
            }

          walk_log("%s shots=%d bad=%d", s_walk_bad ? "WALK-FAIL" : "WALK-OK",
                   s_walk_shots, s_walk_bad);
          printf("oled_ui: %s\n", s_walk_bad ? "WALK-FAIL" : "WALK-OK");

          /* 走查跑完就退出进程，把 console 还给 NSH。
           * 之前这里只把 s_walk_i 设成 -1，主循环照样转 —— 一个前台
           * 跑完的 --walk 会永远占着串口，后面所有命令都没人接。 */
          s_quit = 1;
          s_walk_i = -1;
          return;
        }

      default: break;
    }

  s_walk_i++;
}

/* 编码器转格直接投事件，不走 read_keys 的掩码。
 *
 * 掩码那条路要求"按住超过 12 ms 才算一次"，一圈 40 格就至少 480 ms，
 * 快转时手上的格数被这个去抖窗口吃掉一大半 —— 这就是"灵敏度不高"。
 *
 * 四状态表本身已经把抖动滤掉了（只认合法的一步 + 累计两格才算一格），
 * 所以这里没有理由再套一层 12 ms 去抖。直接 lm_ui_post 一格一个事件，
 * 队列 16 深，一帧内连转三四格也不会丢。
 *
 * **这里绝对不能 printf。** 曾经为了调试每格打一行 "enc: step N"，
 * 结果转得快时几十行/秒往 /dev/ttyACM0 灌；对面没人读的时候发送缓冲
 * 写满，printf 直接阻塞，主循环整条卡在 write() 里 —— 界面就冻住。
 * 外部一读串口缓冲腾空，它又活过来两下，然后再次写满。症状是
 * "操作一次 NSH 就好两下，转两圈又死"，和编码器本身毫无关系。
 * 诊断这种行为请用 encprobe（它自己写 /ENCLOG），不要往控制台打。 */
/* pump_encoder() 要读 SW 电平判断"按住再转"，它的定义在下面。 */
static uint8_t port_keys(void *ctx);

static void pump_encoder(void)
{
  int step;
  int rev;
  bool on_player;

  /* 180 度时整个界面是倒过来的，顺时针转会觉得条目在往反方向走，
   * 所以把方向翻一下。90 / 270 时逻辑"右"落在物理的"下"，用户视线
   * 是侧着的，两个方向都说得通，保持逻辑映射不动。 */
  rev = ui_rot() == 180;

  /* 播放器页接管旋钮：转一格 = 切子曲；按住 SW 再转 = 切文件。
   *
   * **板上没有 SD 卡，曲库在上位机**，所以这里只产生"意图"，
   * 经 shm->nav 环回给 rpfm_sid（它每 20 帧读一次报文头，顺手就取走了）。
   * 板上不自己换曲 —— 它没有曲库。 */
  on_player = (lm_top(&s_ui) == &s_status.base);

  while ((step = enc_step_pop()) != 0)
    {
      if (rev)
        {
          step = -step;
        }

      if (on_player)
        {
          bool hold = (port_keys(NULL) & LM_KEYBIT(LM_KEY_ENTER)) != 0;

          /* 播放器页上旋钮有两种语义，**都靠"这一格发生时 SW 是不是按住"
           * 来区分**（用户明确要求分清）：
           *
           *   不按住 -> 只移动子曲列表的光标，**不切曲**
           *             （"不是说一扭就切换，只有按 SW 才会播放它"）
           *   按住   -> 切文件（回给上位机），并**压掉长按**
           *             （"长按状态下如果动了滚轮，就是切换文件而不是
           *              退出这个界面"）
           *
           * 压长按的做法：把 LUMEN 的 long_fired 这一位置上。它是
           * "这个键已经解析过"的标记 —— 置上之后，按住到 1200 ms 不会
           * 再发 BACK LONG（那个全局手势会回主页），松手也不会发 OK。
           * 所以"按住转轮切文件"整段操作不会额外触发任何导航。
           */
          s_status.lock_file = hold ? 1 : 0;

          if (hold)
            {
              s_ui.keys.long_fired |= (uint8_t)LM_KEYBIT(LM_KEY_ENTER);

#ifdef HAVE_MIRROR_SHM
              if (s_mirror_shm != NULL)
                {
                  (void)mshm_nav_push(s_mirror_shm, MSHM_NAV_FILE,
                                      (int16_t)(step > 0 ? 1 : -1));
                }
#endif
            }
          else if (s_status.list_mode != 0)
            {
              /* 文件列表：转轮移文件光标（同样**不立刻切曲**）。 */
              if (s_status.file_n_seen > 0)
                {
                  int sel = s_status.file_sel + (step > 0 ? 1 : -1);

                  if (sel < 0) sel = 0;
                  if (sel >= s_status.file_n_seen)
                    sel = s_status.file_n_seen - 1;

                  s_status.file_sel = sel;
                  lm_spring_set(&s_status.file_cur, (float)sel);
                }
            }
          else if (s_status.sub_n_seen > 0)
            {
              int sel = s_status.sub_sel + (step > 0 ? 1 : -1);

              if (sel < 0) sel = 0;
              if (sel >= s_status.sub_n_seen) sel = s_status.sub_n_seen - 1;

              s_status.sub_sel = sel;
              lm_spring_set(&s_status.sub_cur, (float)sel);
            }

          continue;
        }

      lm_ui_post(&s_ui, step > 0 ? LM_KEY_NEXT : LM_KEY_PREV, LM_PRESS);
    }

  /* 按住转轮的第一格可能早于按键消抖完成。在松手被扫描前仍要
   * 屏蔽确认，enter3 会在下一次稳定按下时自动清掉标记。 */
  if (on_player && s_status.lock_file)
    {
      s_ui.keys.long_fired |= (uint8_t)LM_KEYBIT(LM_KEY_ENTER);
      if ((port_keys(NULL) & LM_KEYBIT(LM_KEY_ENTER)) == 0)
        s_status.lock_file = 0;
    }
}

/* read_keys 只负责 SW：3 键布局按按住时长分辨 OK / BACK / 回主页。
 *
 * **遥控的 SW 也走这里，而且是电平不是事件。**
 * 主机往共享内存写 sw_level（HID CMD_UI_SW 0x39），这里和物理按键
 * 做 OR。这样：
 *   - 页面底部那条按住进度条会真的动（lm_keys_hold 读的是电平）；
 *   - OK / BACK / 回主页三档由 LUMEN 自己按时间判定，主机不猜阈值；
 *   - 抖一下（按下几毫秒就松）也走和真按键完全一样的 12 ms 去抖。
 * 以前遥控只推离散事件，板上没有"正在按住"这个状态，进度条恒为 0 ——
 * 那就是"长按看不见动画条"的根因。 */

static uint8_t port_keys(void *ctx)
{
  uint8_t mask = 0;

  (void)ctx;

  if (enc_sw_pressed())
    {
      mask |= (uint8_t)LM_KEYBIT(LM_KEY_ENTER);
    }

#ifdef HAVE_MIRROR_SHM
  if (s_mirror_shm != NULL && s_mirror_shm->sw_level)
    {
      mask |= (uint8_t)LM_KEYBIT(LM_KEY_ENTER);
    }
#endif

  return mask;
}

/****************************************************************************
 * demo 模式：自己模拟旋钮
 *
 * `--demo` 之后完全不碰 GPIO，由软件按一个"脚本"往事件队列里投方向键，
 * 把所有页面走一遍再退回来，无限循环。用途有两个：
 *
 *   1. 长时间稳定性——真旋钮只能在人工在场时转，demo 可以跑几小时；
 *   2. 判断"冻结"到底来自编码器路径还是 UI/总线路径——demo 里没有
 *      GPIO 读、没有 enc_burst_us 忙等，如果 demo 也冻，那就与编码器无关。
 *
 * 写法是**读状态、算差值**，不是硬编码步表。
 *
 * 上一版就是一串 `{NEXT,1} {OK} {BACK}` 的固定步表，隐含假设"每轮都从
 * sel=0 开始"。可轮播的 sel 是**有状态**的：走完 About 之后 sel 停在 4，
 * 下一轮再 NEXT 就越界，`home_key()` 走进橡皮筋分支、sel 永远不变 ——
 * 表现就是"停在最后一个条目上一直往右弹，怎么看都进不去"。
 *
 * 现在的循环：
 *
 *   1. depth > 1 → 发 BACK，直到回主页（不管之前跑到哪一层，都能收回来）
 *   2. depth == 1 且 sel != target → 按 sign(target-sel) 转一格
 *      （轮播不循环，所以从 4 回 0 是 4 次 PREV，靠 sign 自然算出来）
 *   3. sel == target → 发 OK 进页面，然后跑该目标的"内部脚本"
 *   4. 内部脚本跑完 → target = (target+1) % N_ITEMS，回到 1
 *
 * 这样任何一步出了偏差，下一拍都会把状态拉回目标，不会像固定步表那样
 * 一路错到底。
 *
 * 条目账目（必须和源码一致，改了菜单就得改这里）：
 *   轮播  N_ITEMS = 5   Console / Status / Settings / Display / About
 *   Settings        3   Display(子菜单) / Toast / Reset defaults
 *   Display         5   Invert / Auto sleep / Motion / Brightness(叠层) / Rotation
 *
 * **故意不碰 Reset defaults**：它会写 flash，demo 跑几小时等于反复磨损
 * 同一个扇区。要覆盖对话框请用 --walk（它只跑一遍）。
 */
#define DEMO_STEP_MS  420      /* 相邻两个动作之间 */
#define DEMO_INSIDE_MS 900     /* 页面内部动作之间（要等动画落定） */

typedef enum
{
  DM_NEXT = 0,
  DM_PREV,
  DM_OK,
  DM_BACK
} demo_act_t;

typedef struct
{
  uint8_t act;
  uint8_t n;                   /* 连续发几次 */
  uint16_t wait_ms;            /* 这一步之后额外等多久 */
} demo_step_t;

#define DEMO_END { 0xFF, 0, 0 }

/* 每个轮播条目进去之后做什么。都得以 BACK 收尾（把这一层退掉）。 */
static const demo_step_t g_in_console[] =
{
  { DM_PREV, 2, DEMO_INSIDE_MS },   /* 上翻两行历史 */
  { DM_NEXT, 2, DEMO_INSIDE_MS },   /* 翻回最新 */
  { DM_BACK, 1, 0 },
  DEMO_END
};

static const demo_step_t g_in_status[] =
{
  /* Status 页没有按键处理，进去看一眼就退 */
  { DM_BACK, 1, 0 },
  DEMO_END
};

static const demo_step_t g_in_settings[] =
{
  { DM_OK,   1, DEMO_INSIDE_MS },   /* 进 Display 子菜单（sel=0） */
  { DM_NEXT, 2, DEMO_INSIDE_MS },   /* Auto sleep / Motion */
  { DM_PREV, 2, DEMO_INSIDE_MS },   /* 退回 Display 子菜单首项 */
  { DM_BACK, 1, DEMO_INSIDE_MS },   /* 回 Settings */
  { DM_NEXT, 1, DEMO_INSIDE_MS },   /* Toast */
  { DM_OK,   1, 2600 },             /* 弹 toast，等它 1.8 s 自行消失 */
  { DM_PREV, 1, DEMO_INSIDE_MS },   /* 回 Display 项 */
  { DM_BACK, 1, 0 },                /* 回轮播 */
  DEMO_END
};

static const demo_step_t g_in_display[] =
{
  { DM_NEXT, 3, DEMO_INSIDE_MS },   /* 走到 Brightness */
  { DM_OK,   1, DEMO_INSIDE_MS },   /* 打开滑条叠层 */
  { DM_PREV, 3, DEMO_INSIDE_MS },   /* 拉低 */
  { DM_NEXT, 3, DEMO_INSIDE_MS },   /* 拉回 */
  { DM_OK,   1, DEMO_INSIDE_MS },   /* 关叠层 */
  { DM_BACK, 1, 0 },                /* 回轮播 */
  DEMO_END
};

static const demo_step_t g_in_about[] =
{
  { DM_OK,   1, DEMO_INSIDE_MS },   /* About 上的 OK 是空的，验证不炸 */
  { DM_BACK, 1, 0 },
  DEMO_END
};

static const demo_step_t *const g_inside[N_ITEMS] =
{
  g_in_console, g_in_status, g_in_settings, g_in_display, g_in_about
};

static int      s_demo;
static int      s_demo_target;   /* 这一轮要进的轮播条目 */
static int      s_demo_step;     /* 内部脚本走到第几条 */
static int      s_demo_sub;      /* 当前这一步还剩几次 */
static int      s_demo_inside;   /* 1 = 已经在页面里，跑内部脚本 */
static uint32_t s_demo_t;        /* 下次允许动作的时刻 */

static void demo_post(uint8_t act)
{
  switch (act)
    {
      case DM_NEXT: lm_ui_post(&s_ui, LM_KEY_NEXT, LM_PRESS); break;
      case DM_PREV: lm_ui_post(&s_ui, LM_KEY_PREV, LM_PRESS); break;
      case DM_OK:   lm_ui_post(&s_ui, LM_KEY_OK,   LM_PRESS); break;
      case DM_BACK: lm_ui_post(&s_ui, LM_KEY_BACK, LM_PRESS); break;
      default: break;
    }
}

static void demo_tick(uint32_t now)
{
  const demo_step_t *ins;

  if (!s_demo)
    {
      return;
    }

  /* 转场在飞就等 —— 飞行中投的键会进 deferred 队列，节奏会乱。 */
  if (s_ui.tr.active)
    {
      s_demo_t = now + DEMO_STEP_MS;
      return;
    }

  if ((int32_t)(now - s_demo_t) < 0)
    {
      return;
    }

  /* ---- 1. 不在页面里、却还留在子页：退回去 ----
   *
   * 这个分支必须带 `!s_demo_inside`。漏了它就会把"正在页面里跑内部脚本"
   * 当成"跑偏了"：内部脚本第一步还没发出去就被一条 BACK 收回去，
   * 页面永远进不去——上一版就是这么把自己卡在轮播最右端的。 */
  if (!s_demo_inside && s_ui.depth > 1)
    {
      demo_post(DM_BACK);
      s_demo_t = now + DEMO_STEP_MS;
      return;
    }

  /* ---- 2. 在主页、但还没走到目标条目 ---- */
  if (!s_demo_inside)
    {
      if (s_home.sel != s_demo_target)
        {
          demo_post(s_demo_target > s_home.sel ? DM_NEXT : DM_PREV);
          s_demo_t = now + DEMO_STEP_MS;
          return;
        }

      /* 到位了，进去 */
      demo_post(DM_OK);
      s_demo_inside = 1;
      s_demo_step = 0;
      s_demo_sub = 0;
      s_demo_t = now + DEMO_INSIDE_MS;
      return;
    }

  /* ---- 3. 在页面里：跑内部脚本 ---- */

  /* 本该在页面里，但栈已经回到主页了（脚本里的 BACK 生效、或者页面自己
   * 弹掉）。这时不能继续发脚本动作，否则 BACK 会在主页上空转。 */
  if (s_ui.depth <= 1)
    {
      s_demo_inside = 0;
      s_demo_step = 0;
      s_demo_sub = 0;
      s_demo_target = (s_demo_target + 1) % N_ITEMS;
      s_demo_t = now + DEMO_STEP_MS;
      return;
    }

  ins = g_inside[s_demo_target];
  if (ins == NULL || ins[s_demo_step].act == 0xFF)
    {
      /* 脚本跑完，切下一个目标 */
      s_demo_inside = 0;
      s_demo_step = 0;
      s_demo_sub = 0;
      s_demo_target = (s_demo_target + 1) % N_ITEMS;
      s_demo_t = now + DEMO_STEP_MS;
      return;
    }

  if (s_demo_sub == 0)
    {
      s_demo_sub = ins[s_demo_step].n > 0 ? ins[s_demo_step].n : 1;
    }

  demo_post(ins[s_demo_step].act);
  s_demo_sub--;

  if (s_demo_sub > 0)
    {
      s_demo_t = now + DEMO_STEP_MS;      /* 连发之间快一点 */
    }
  else
    {
      s_demo_t = now + DEMO_STEP_MS + ins[s_demo_step].wait_ms;
      s_demo_step++;
    }
}

/* ---- 投屏共享内存（可选）----
 *
 * 打开 /dev/mirrorshm 成功就每帧拷一份过去；失败就静默关掉。
 * 之所以放在 port_flush 而不是 sh1107_page.c：
 *   - 这里能拿到 ui_rot()，投屏要知道当前角度；
 *   - sh1107_page.c 是面板驱动，不该知道有"投屏"这回事。
 *
 * 不打开 /dev/mirrorshm 时（老固件），这里每帧都 open 一次会浪费，
 * 所以第一次失败就置 s_mirror_off，之后不再试。
 */
#ifdef HAVE_MIRROR_SHM

static int s_mirror_fd = -1;
static int s_mirror_off;
/* s_mirror_shm 在上面 port_keys() 前已定义（那里要用它读遥控 SW 电平） */

/* 每次进入 main 必须把这三样也复位：fd 是进程级资源，
 * 但 s_mirror_off 一旦被置 1，重启后的新一轮运行就再也不投屏了
 * （PC 仿真器切换模式就是重启 main）。 */
static void mirror_reset(void)
{
  if (s_mirror_fd >= 0)
    {
      close(s_mirror_fd);
    }

  s_mirror_fd   = -1;
  s_mirror_off  = 0;
  s_mirror_shm  = NULL;
}

static void mirror_publish(const uint8_t *fb, int rot)
{
#ifdef SPFM_MPY
  s_mirror_shm = &mpy_mirror;
#else
  if (s_mirror_off)
    {
      return;
    }

  if (s_mirror_fd < 0)
    {
      s_mirror_fd = open("/dev/mirrorshm", O_RDONLY);
      if (s_mirror_fd < 0)
        {
          s_mirror_off = 1;
          return;
        }

      if (ioctl(s_mirror_fd, MIRRORIOC_GETBUF,
                MSHM_IOCTL_ARG(&s_mirror_shm)) < 0 ||
          s_mirror_shm == NULL)
        {
          close(s_mirror_fd);
          s_mirror_fd = -1;
          s_mirror_off = 1;
          return;
        }
    }

#endif
  memcpy(s_mirror_shm->frame, fb, MSHM_FRAME_BYTES);
  s_mirror_shm->rot        = (uint8_t)rot;
  s_mirror_shm->display_on = 1;
  s_mirror_shm->frames_in++;
  s_mirror_shm->frame_seq++;
}

/* ---- 遥控按键：主机 → 板上 ----
 *
 * 主机用 HID SET_REPORT 发 CMD_UI_KEY，那个回调在 **EP0 中断**里，
 * 读不了 GPIO、也不能睡眠，所以它只把事件字节推进共享内存的按键环。
 * 这里（主循环，任务上下文）每轮抽干环，投给 lm_ui_post —— 和本地
 * 编码器/case SW 走的是**同一个入口**，所以遥控不是第二套 UI 逻辑。
 *
 * 为什么必须在这一轮 tick 之前投递：lm_ui_post 只是入队，真正生效在
 * 这一帧的 lm_ui_tick，和 pump_encoder() 的时序要求一样。
 */
static void remote_keys_pump(void)
{
  int ev;

  if (s_mirror_shm == NULL)
    {
      return;
    }

  while ((ev = mshm_key_pop(s_mirror_shm)) >= 0)
    {
      lm_key_t  key  = (lm_key_t)(ev & 0x0f);
      lm_kind_t kind = (lm_kind_t)((ev >> 4) & 0x0f);

      if (key >= LM_KEY_COUNT)
        {
          continue;
        }

      if (kind > LM_LONG)
        {
          kind = LM_PRESS;
        }

      lm_ui_post(&s_ui, key, kind);
    }
}

/* ---- 主机请求界面导航（"开始播放就走到播放器页"）----
 *
 * 用户要求：**不是瞬移，而是按操作逻辑走一步** —— 先退页，再一格一格
 * 转轮播，最后按 OK 进入。全套动画保留。
 *
 * 所以这里只做一件事：看 ui_req 有没有被置上，然后**每帧最多推进一步**，
 * 而且必须等当前转场结束。事件仍然走 lm_ui_post()，和真旋钮/真按键
 * 完全同一条路。
 *
 * 为什么每帧只一步：lm_ui_post 只是入队，真正生效在下一帧 lm_ui_tick；
 * 连投多次会被转场期丢弃或叠在一起。一步一帧，看起来就是人在操作。
 */
#define HOME_SEL_PLAYER  1        /* s_items[] 里 Status（播放器页）的下标 */

static void ui_req_pump(void)
{
  uint32_t req;

  if (s_mirror_shm == NULL)
    {
      return;
    }

  req = s_mirror_shm->ui_req;
  if (req == 0)
    {
      return;
    }

  /* **先判"已经到了没有"，再判要不要退页。**
   *
   * 顺序反了会死循环：按 OK 之后 depth 变 2，第一条 `depth > 1` 又成立，
   * 于是立刻 lm_home() 把刚进去的播放器页弹掉 —— 屏幕上就是不停地
   * 进去又出来（实测：20 s 后画面全空，因为一直卡在转场里）。 */
  if (lm_top(&s_ui) == &s_status.base)
    {
      s_mirror_shm->ui_req = 0;
      return;
    }

  /* 转场进行中就等它走完 */
  if (s_ui.tr.active)
    {
      return;
    }

  /* ① 不在主页：先退页（走现有退场动画） */
  if (s_ui.depth > 1)
    {
      lm_home(&s_ui);
      return;
    }

  /* ② 在主页但没选到播放器：转一格 */
  if (s_home.sel != HOME_SEL_PLAYER)
    {
      lm_ui_post(&s_ui,
                 s_home.sel < HOME_SEL_PLAYER ? LM_KEY_NEXT : LM_KEY_PREV,
                 LM_PRESS);
      return;
    }

  /* ③ 已经选到播放器但还没进去：按 OK */
  lm_ui_post(&s_ui, LM_KEY_OK, LM_PRESS);
}

#else

static void mirror_reset(void) { }

static void mirror_publish(const uint8_t *fb, int rot)
{
  (void)fb;
  (void)rot;
}

static void remote_keys_pump(void) { }

static void ui_req_pump(void) { }

#endif /* HAVE_MIRROR_SHM */

static void port_flush(void *ctx, const uint8_t *fb, uint16_t pages)
{
  (void)ctx;

  mirror_publish(fb, ui_rot());
  sh1107_flush_pages(fb, pages, ui_rot());
}

static void port_contrast(void *ctx, uint8_t level)
{
  (void)ctx;
  sh1107_contrast(level);
}

static void port_power(void *ctx, bool on)
{
  (void)ctx;

  /* 必须真的发 0xAE/0xAF：LUMEN 长按回主页会调 lm_sleep() 关面板，
   * 不发命令的话屏停在最后一帧，看起来就和"卡死"一样。 */
  sh1107_display(on ? 1 : 0);
}

/****************************************************************************
 * 帧缓冲转 ASCII，便于离屏核对。
 * 写文件不写串口 —— 串口就是 /dev/conmon 的来源。
 ****************************************************************************/

static int s_dump;

static void dump_fb(void)
{
  const uint8_t *fb = lm_gfx_screen(&s_ui.gfx);
  char line[LM_W + 1];
  int x;
  int y;
  int fd;

  fd = open("/mnt/xipfs/UILOG", O_WRONLY | O_CREAT, 0666);
  if (fd < 0) return;

  for (y = 0; y < LM_H; y++)
    {
      for (x = 0; x < LM_W; x++)
        {
          line[x] = (fb[(y >> 3) * LM_W + x] & (1u << (y & 7))) ? '#' : '.';
        }

      line[LM_W] = '\n';
      write(fd, line, LM_W + 1);
    }

  close(fd);
}

/****************************************************************************
 * main
 ****************************************************************************/

static void on_signal(int signo)
{
  (void)signo;
  s_quit = 1;
}

int main(int argc, char **argv)
{
  lm_port_t port;
  int i;

  /* 这些是**每次进入 main 都要复位**的运行期状态，不是进程级常量。
   *
   * 板上一个进程只进来一次，所以曾经只写了 s_quit = 0。但 PC 仿真器把
   * main 放在一个可以重启的线程里跑（切换 demo / 手动就是这个动作），
   * 而 static 变量不会因为线程退出而复位 ——
   * 第一次带 --demo 启动把 s_demo 置成 1，之后不带 --demo 重启，
   * s_demo 仍然是 1，界面继续自走，"切到手动"看起来完全没反应。
   * 这就是用户报的"切了手动还是在自动演示"。
   *
   * 规矩：凡是被 argc/argv 或"这一次运行"决定的 static，全在这里清掉，
   * 不要依赖零初始化。 */
  s_quit        = 0;
  s_demo        = 0;
  s_demo_target = 0;
  s_demo_step   = 0;
  s_demo_sub    = 0;
  s_demo_inside = 0;
  s_demo_t      = 0;
  s_dump        = 0;
  s_walk        = 0;
  s_walk_i      = -1;
  s_walk_t      = 0;
  s_walk_shots  = 0;
  s_walk_bad    = 0;
  g_start_rot   = 0;

  mirror_reset();

  s_status.base.ops   = &status_ops;
  s_status.base.title = "Status";

  s_home.base.ops     = &home_ops;
  s_home.base.title   = "SPFM";

  s_boot.base.ops     = &boot_ops;
  s_boot.base.title   = "Boot";

  s_items[0].label = "Console";
  s_items[0].icon  = lm_icon_monitor;
  s_items[0].page  = &term_page;

  s_items[1].label = "Status";
  s_items[1].icon  = lm_icon_music;
  s_items[1].page  = &s_status.base;

  s_items[2].label = "Settings";
  s_items[2].icon  = lm_icon_settings;
  s_items[2].page  = &settings_menu.base;

  s_items[3].label = "Display";
  s_items[3].icon  = lm_icon_clock;
  s_items[3].page  = &display_menu.base;

  s_items[4].label = "About";
  s_items[4].icon  = lm_icon_about;
  s_items[4].page  = &about_page;

  for (i = 1; i < argc; i++)
    {
      if (strcmp(argv[i], "--dump") == 0)
        {
          s_dump = 1;
        }
      else if (strcmp(argv[i], "--walk") == 0)
        {
          s_walk = 1;
        }
      else if (strcmp(argv[i], "--demo") == 0)
        {
          s_demo = 1;
        }
      else if (strncmp(argv[i], "--rot=", 6) == 0)
        {
          /* --rot=90 直接起在某个角度，省得每次进菜单点。 */
          g_start_rot = atoi(argv[i] + 6);
        }
    }

#ifndef SPFM_MPY
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);

  /* SIGHUP 忽略（与 mirror.c 同理）。
   *
   * NuttX 的 CDCACM 在 DTR 掉线时给控制终端前台进程组发 SIGHUP。谁只要
   * 用串口工具连一下再关掉，这个界面就跟着退出 —— 于是 Host 侧看到的是
   * "屏幕不动了、投屏一帧都没有"，而板上其实已经没进程了。
   * 界面应当一直活着，退出只走 SIGINT/SIGTERM。 */
  signal(SIGHUP, SIG_IGN);

  if (sh1107_open() < 0)
    {
      return 1;
    }

  /* 起屏之后主循环里一行 printf 都不能有：/dev/ttyACM0 的发送缓冲写满且
   * 没人读时会阻塞 write()，主循环整条挂死，界面冻结。
   * （曾经在这里加过 setvbuf(stdout,...,_IOLBF,0)，但 setvbuf 不在模块
   *  可用的符号表里，ELF 加载直接失败 command not found。不要用。） */

  sh1107_clear();

  if (s_demo)
    {
      /* demo 模式完全不碰 GPIO：这样"冻不冻"只和 UI/总线有关，
       * 一键排除编码器路径。 */
      printf("oled_ui: DEMO mode (no encoder, self-driving)\n");
    }
  else if (enc_open() < 0)
    {
      printf("oled_ui: encoder unavailable (CLK=18 DT=19 SW=22)\n");
    }
  else
    {
      printf("oled_ui: encoder ready (sampled during I2C)\n");
    }

#endif
  memset(&port, 0, sizeof(port));
  port.millis       = port_millis;
  port.read_keys    = port_keys;
  port.rtc_get      = port_rtc_get;
  port.flush        = port_flush;
  port.set_contrast = port_contrast;
  port.set_power    = port_power;
  port.key_layout   = LM_LAYOUT_3KEY;

  lm_ui_init(&s_ui, &port, g_defaults, S_COUNT);
  lm_subscribe(&s_ui.settings, app_setting_changed, NULL);

  /* --rot=NN 要在 lm_ui_start 之前写进设置：start 会立刻唤醒并整屏刷新，
   * 晚一步就会先按 0 度画一帧再翻过来，看得出跳一下。 */
  if (g_start_rot == 90 || g_start_rot == 180 || g_start_rot == 270)
    {
      lm_setting_set(&s_ui, S_ROTATION, g_start_rot);
    }

  lm_ui_start(&s_ui, &s_boot.base);
#ifdef SPFM_MPY
  s_mirror_shm = &mpy_mirror;
  return 0;
#else
  /* 开机就把 /dev/conmon 打开，主循环每轮抽干进 2 KB 环形缓冲。
   * 这样 Console 页任何时候进去都有历史可看 —— 不是进页面时才去抢一次。
   * （s_monfd 的打开失败只影响 Console 页，不影响其它一切。） */
  s_monfd = open(MON_PATH, O_RDONLY | O_NONBLOCK);

  printf("oled_ui: %dx%d LUMEN, %d carousel pages\n", LM_W, LM_H, N_ITEMS);

  if (s_walk)
    {
      walk_log("walk: %u steps", (unsigned)(sizeof(g_walk) / sizeof(g_walk[0])));
    }

  {
    int tick = 0;

    while (!s_quit)
      {
        /* 编码器采样点有两处：刷屏时挂在 I2C 段之间（sh1107_page 里），
         * 画面静止时靠下面这段忙采样。系统 tick 是 10 ms，usleep 拿不到
         * 亚毫秒粒度，只能这么干；长度压在 500 µs，既能采到慢转的每个
         * 中间态，又不至于把 CPU 全吃掉（那会饿死 USB 那几个工作线程）。
         *
         * demo 模式下编码器根本没打开，这一段纯属浪费时间，跳过 ——
         * 顺便让"demo 也冻"这件事可以直接归因到 UI/总线而不是这里。 */
        if (!s_demo)
          {
            enc_burst_us(500);
            pump_encoder();
          }

        if (s_demo)
          {
            demo_tick(port_millis(NULL));
          }

        /* 主机遥控按键（HID SET_REPORT → 共享内存按键环）。
         * 放在 lm_ui_tick 之前：lm_ui_post 只入队，这一帧 tick 才生效，
         * 停在 tick 之后就晚一整帧。 */
        remote_keys_pump();

        /* 主机要求"走到播放器页"（开播时由上位机置 ui_req）。
         * 必须放在 lm_ui_tick 之前，和遥控按键同一个位置。 */
        ui_req_pump();

        /* 抽干 conmon（非阻塞）。Console 页的历史就靠这一行一直积累。 */
        hist_pump();

        if (s_walk)
          {
            walk_tick();
          }

        lm_ui_tick(&s_ui);

        /* **面板关掉时要让出 CPU，否则喂狗线程会被饿死。**
         *
         * 关屏之后 lm_ui_step 在 power == LM_PWR_OFF 处直接 return，这一轮
         * 既不刷 I2C、也不阻塞；循环里只剩 enc_burst_us(500) 那段忙等，
         * 于是 oled_ui（优先级 100）一直可运行，优先级 90 的 usbguard
         * 永远排不上队 —— 10 秒硬件看门狗到点复位，听上去就是
         * "长按关屏，5 秒后 USB 响两声、整机重启"。
         *
         * 这里补一觉就解决了：让 oled_ui 主动阻塞，usbguard 立刻能跑。
         * 10 ms 已经过了一个系统 tick（CONFIG_USEC_PER_TICK=10000），
         * 是最细的可靠粒度；编码器采样仍然每轮一次，间隔从 0.5 ms
         * 变成 ~10.5 ms，对机械旋钮和长按判定都绰绰有余。
         *
         * 注意：不改 usbguard 的优先级。提到 90 以上会插队 USB 下行
         * 路径，把 SID 声音搞坏（实测过）。饿死的根因在应用侧，就在这里。 */

        if (s_ui.power == LM_PWR_OFF)
          {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };

            nanosleep(&ts, NULL);
          }

        if (s_dump && ++tick >= 50)
          {
            tick = 0;
            dump_fb();
          }
      }
  }

  if (!s_demo)
    {
      enc_close();
    }

  sh1107_close();
  printf("oled_ui: exit\n");
  return 0;
#endif
}
