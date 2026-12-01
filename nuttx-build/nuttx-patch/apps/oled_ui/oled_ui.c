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
};

static lm_ui_t s_ui;

/****************************************************************************
 * 状态栏
 ****************************************************************************/

static void status_bar(lm_ui_t *ui, lm_gfx_t *g, float y)
{
  lm_datetime_t now;
  char t[8];

  lm_now(ui, &now);
  snprintf(t, sizeof(t), "%02u:%02u", now.hour, now.min);

  lm_font(g, LM_FONT_TINY);
  lm_text(g, 2, y + 1, t);

  lm_draw_battery(g, LM_W - 15, y + 1, 0.72f);
  lm_draw_wifi(g, LM_W - 27, y + 3, 1);
}

/****************************************************************************
 * 终端页
 ****************************************************************************/

#define MON_PATH   "/dev/conmon"
#define T_CELL_W   6
#define T_CELL_H   8
#define T_COLS     (LM_W / T_CELL_W)
#define T_ROWS     ((LM_H - 10) / T_CELL_H)

static char s_scr[T_ROWS][T_COLS + 1];
static int  s_cx;
static int  s_cy;
static int  s_monfd = -1;

static int  s_esc;
static int  s_param;
static int  s_hasparam;

static void t_scroll(void)
{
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

  memset(s_scr, ' ', sizeof(s_scr));
  for (r = 0; r < T_ROWS; r++) s_scr[r][T_COLS] = '\0';

  s_cx = s_cy = 0;
  s_esc = s_param = s_hasparam = 0;

  s_monfd = open(MON_PATH, O_RDONLY | O_NONBLOCK);
  if (s_monfd >= 0)
    {
      char junk[128];
      while (read(s_monfd, junk, sizeof(junk)) > 0) { }
    }
}

static void term_leave(lm_page_t *p)
{
  (void)p;

  if (s_monfd >= 0)
    {
      close(s_monfd);
      s_monfd = -1;
    }
}

static void term_update(lm_page_t *p, float dt)
{
  char buf[64];
  ssize_t n;

  (void)p;
  (void)dt;

  if (s_monfd < 0) return;

  while ((n = read(s_monfd, buf, sizeof(buf))) > 0)
    {
      int i;
      for (i = 0; i < n; i++) t_feed(buf[i]);
    }
}

static void term_render(lm_page_t *p, lm_gfx_t *g)
{
  int r;
  int c;
  char one[2] = { 0, 0 };

  status_bar(p->ui, g, 0);
  lm_dotted_hline(g, 0, 8, LM_W, 2);

  lm_font(g, LM_FONT_TINY);

  for (r = 0; r < T_ROWS; r++)
    {
      for (c = 0; c < T_COLS; c++)
        {
          if (s_scr[r][c] == ' ' || s_scr[r][c] == '\0') continue;
          one[0] = s_scr[r][c];
          lm_text(g, (float)(c * T_CELL_W), (float)(10 + r * T_CELL_H), one);
        }
    }

  if (s_monfd < 0)
    {
      lm_text_center(g, LM_W / 2.f, LM_H / 2.f, "no /dev/conmon");
    }

  lm_hline(g, (float)(s_cx * T_CELL_W),
           (float)(10 + s_cy * T_CELL_H + T_CELL_H - 1), (float)T_CELL_W);
}

static const lm_page_ops_t term_ops =
{
  term_enter, NULL, term_leave, NULL, term_update, term_render, NULL, NULL
};

static lm_page_t term_page = { &term_ops, "Console", NULL, 0 };

/****************************************************************************
 * 状态页：跑马灯 + 旋转图标 + 滚动数字 + 弹簧进度条
 ****************************************************************************/

typedef struct
{
  lm_page_t    base;
  lm_marquee_t marquee;
  lm_roll_t    roll;
  lm_spring_t  bar;
  float        t;
  float        phase;
  int          last;
} status_t;

static status_t s_status;

static void st_enter(lm_page_t *p)
{
  status_t *s = (status_t *)p;

  s->t = 0;
  s->phase = 0;
  s->last = -1;

  lm_marquee_init(&s->marquee, LM_FONT_UI,
                  "SPFM SID 6581 - RP2350A - NuttX - LUMEN UI - ", LM_W - 2);
  lm_roll_init(&s->roll, LM_FONT_MID, "0", 0.4f, 0.05f);
  lm_spring_init(&s->bar, LM_MOTION_SMOOTH, 0, 1);
}

static void st_update(lm_page_t *p, float dt)
{
  status_t *s = (status_t *)p;
  int v = (int)(s->t * 17.f) % 101;

  s->t += dt;
  s->phase += dt;

  lm_marquee_update(&s->marquee, dt);

  if (v != s->last)
    {
      char b[8];
      s->last = v;
      snprintf(b, sizeof(b), "%d", v);
      lm_roll_set(&s->roll, b, 1);
      lm_spring_set(&s->bar, (float)v / 100.f);
    }

  lm_roll_update(&s->roll, dt);
  lm_spring_update(&s->bar, dt);
}

static void st_render(lm_page_t *p, lm_gfx_t *g)
{
  status_t *s = (status_t *)p;
  float rw;
  float y;

  status_bar(p->ui, g, 0);
  lm_dotted_hline(g, 0, 8, LM_W, 2);

  lm_marquee_draw(&s->marquee, g, 2, 11);

  lm_icon_music(g, 22, 44, 14, s->phase * 2.f);
  lm_icon_monitor(g, 64, 44, 14, s->phase * 2.f);
  lm_icon_settings(g, 106, 44, 14, s->phase * 2.f);

  lm_font(g, LM_FONT_UI);
  lm_text(g, 4, 64, "LOAD");

  rw = (float)lm_roll_width(&s->roll, g);
  lm_roll_draw(&s->roll, g, LM_W - 4 - rw, 62);
  lm_text(g, LM_W - 3 - rw, 64, "%");

  lm_frame(g, 4, 82, LM_W - 8, 9);
  lm_box(g, 5, 83, (LM_W - 10) * lm_clamp01(s->bar.value), 7);

  lm_font(g, LM_FONT_TINY);
  y = 98;
  lm_text(g, 4, y, "balancing/follow chain");
  lm_draw_spinner(g, 12, y + 16, 5, s->phase, 1.5f);
  lm_text(g, 24, y + 13, "spinner");
  lm_draw_toggle(g, LM_W - 22, y + 11, 1.f, 0.f);
  lm_text_right(g, LM_W - 26, y + 13, "switch");
}

static const lm_page_ops_t status_ops =
{
  st_enter, NULL, NULL, NULL, st_update, st_render, NULL, NULL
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

static const lm_menu_item_t display_items[] =
{
  LM_ITEM_TOGGLE ("Invert",     LM_S_INVERT),
  LM_ITEM_OPTION ("Auto sleep", LM_S_AUTOSLEEP, sleep_opts),
  LM_ITEM_OPTION ("Motion",     LM_S_MOTION, motion_opts),
  LM_ITEM_SHEET  ("Brightness", open_bright, fmt_bright),
};

LM_MENU_DEFINE(display_menu, "Display", display_items);

static const lm_menu_item_t settings_items[] =
{
  LM_ITEM_SUBMENU("Display",        &display_menu.base),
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
#define CAR_SMALL 12.f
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
      float level;

      if (ad > 2.2f) continue;

      size = lm_lerpf(CAR_BIG, CAR_SMALL, lm_clamp01(ad));
      if (i == h->sel) size *= 1 - h->squash.value;

      icon_xy(h, i, d, &x, &y, &vis);
      level = lm_clamp01(1 - 0.55f * lm_clamp01(ad)) * vis;

      if (lm_absf(vel_px) > 1.6f && !h->intro)
        {
          /* 快速运动留抖动拖影，而不是闪成一片 */
          lm_gfx_alpha(g, level * 0.35f);
          s_items[i].icon(g, x + vel_px * 0.55f, y, size, h->phase[i]);
          lm_gfx_alpha(g, level * 0.15f);
          s_items[i].icon(g, x + vel_px * 1.1f, y, size, h->phase[i]);
        }

      lm_gfx_alpha(g, level);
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

  lm_font(g, LM_FONT_MID);
  lm_text_center(g, LM_W / 2.f, 40 - 6 * (1 - e), "SPFM");

  lm_font(g, LM_FONT_TINY);
  if (t > 0.45f)
    {
      lm_text_center(g, LM_W / 2.f, 66, "SID 6581 CONTROLLER");
    }

  if (t > 0.75f)
    {
      float d = lm_curve(LM_CURVE_DECEL, lm_clamp01((t - 0.75f) / 0.5f));
      lm_hline(g, LM_W / 2.f - 40 * d, 78, 80 * d);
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
  struct timespec ts;

  (void)ctx;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int s_enc_dbg;

/* 编码器转格直接投事件，不走 read_keys 的掩码。
 *
 * 掩码那条路要求"按住超过 12 ms 才算一次"，一圈 40 格就至少 480 ms，
 * 快转时手上的格数被这个去抖窗口吃掉一大半 —— 这就是"灵敏度不高"。
 *
 * 四状态表本身已经把抖动滤掉了（只认合法的一步 + 累计两格才算一格），
 * 所以这里没有理由再套一层 12 ms 去抖。直接 lm_ui_post 一格一个事件，
 * 队列 16 深，一帧内连转三四格也不会丢。
 */
static void pump_encoder(void)
{
  int step;

  while ((step = enc_step_pop()) != 0)
    {
      if (s_enc_dbg)
        {
          printf("enc: step %d\n", step);
        }

      lm_ui_post(&s_ui, step > 0 ? LM_KEY_NEXT : LM_KEY_PREV, LM_PRESS);
    }
}

/* read_keys 只负责 SW：3 键布局按按住时长分辨 OK / BACK / 回主页。 */

static uint8_t port_keys(void *ctx)
{
  (void)ctx;

  if (enc_sw_pressed())
    {
      return (uint8_t)LM_KEYBIT(LM_KEY_ENTER);
    }

  return 0;
}

static void port_flush(void *ctx, const uint8_t *fb, uint8_t pages)
{
  (void)ctx;
  sh1107_flush_pages(fb, pages);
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

static volatile sig_atomic_t s_quit;

static void on_signal(int signo)
{
  (void)signo;
  s_quit = 1;
}

int main(int argc, char **argv)
{
  lm_port_t port;
  int i;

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
      else if (strcmp(argv[i], "--enc") == 0)
        {
          s_enc_dbg = 1;
        }
    }

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  signal(SIGHUP, on_signal);

  if (sh1107_open() < 0)
    {
      return 1;
    }

  sh1107_clear();

  if (enc_open() < 0)
    {
      printf("oled_ui: encoder unavailable (CLK=18 DT=19 SW=22)\n");
    }
  else
    {
      printf("oled_ui: encoder ready (sampled during I2C)\n");
    }

  memset(&port, 0, sizeof(port));
  port.millis       = port_millis;
  port.read_keys    = port_keys;
  port.flush        = port_flush;
  port.set_contrast = port_contrast;
  port.set_power    = port_power;
  port.key_layout   = LM_LAYOUT_3KEY;

  lm_ui_init(&s_ui, &port, g_defaults, S_COUNT);
  lm_ui_start(&s_ui, &s_boot.base);

  printf("oled_ui: %dx%d LUMEN, %d carousel pages\n", LM_W, LM_H, N_ITEMS);

  {
    int tick = 0;

    while (!s_quit)
      {
        /* 编码器采样点有两处：刷屏时挂在 I2C 段之间（sh1107_page 里），
         * 画面静止时靠下面这段忙采样。系统 tick 是 10 ms，usleep 拿不到
         * 亚毫秒粒度，只能这么干；长度压在 500 µs，既能采到慢转的每个
         * 中间态，又不至于把 CPU 全吃掉（那会饿死 USB 那几个工作线程）。 */
        enc_burst_us(500);
        pump_encoder();

        lm_ui_tick(&s_ui);

        if (s_dump && ++tick >= 50)
          {
            tick = 0;
            dump_fb();
          }
      }
  }

  enc_close();
  sh1107_close();
  printf("oled_ui: exit\n");
  return 0;
}
