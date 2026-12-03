/* stubs.c - 板上外设的空实现，让 oled_ui.c 原样编进 WASM
 *
 * 这里顶替两个平台层：
 *
 *   sh1107_page.c  I2C 面板驱动。WASM 里没有 I2C，flush 收到脏页掩码后
 *                  不发送，只把"这一帧要显示的整幅帧缓冲"记下来给 JS 取。
 *                  注意：**帧缓冲本身来自 LUMEN 的 gfx**，flush 只是被告知
 *                  哪几页脏了；JS 要的是整幅画面，所以这里额外存一份
 *                  last_fb。
 *
 *   enc.c          旋转编码器。WASM 里按键由 JS 直接给电平掩码（见
 *                  host_port.c 的 port_read_keys），所以 enc_* 全部返回
 *                  "没有输入"。旋钮转格在板上是 enc_step_pop 投事件，
 *                  WASM 里改由 JS 每个 tick 投若干格（bridge 层）。
 *
 * 这个文件的存在本身就是判据：**oled_ui.c 一行不改就能编**，说明屏幕
 * 逻辑（85% 的代码）确实和平台无关。
 */
#include <stdint.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include "sh1107_page.h"
#include "enc.h"

/* ---- 面板 ---- */

static uint8_t s_fb[128 * 16];
static int s_rot;
static int s_display_on = 1;
static uint8_t s_contrast = 0x50;
static uint16_t s_dirty;          /* 最近一次 flush 的脏页掩码 */
static uint32_t s_flush_count;

int sh1107_open(void)   { s_display_on = 1; return 0; }
void sh1107_close(void) {}

void sh1107_contrast(uint8_t v) { s_contrast = v; }
void sh1107_display(int on)     { s_display_on = on ? 1 : 0; }
void sh1107_clear(void)         { memset(s_fb, 0, sizeof(s_fb)); }

void sh1107_flush_pages(const uint8_t *fb, uint16_t pages, int rot)
{
  /* fb 是 LUMEN 的逻辑帧（128x16 页格式，旋转前）。
   * 存一份逻辑帧 + 当时的旋转角度，由 JS 侧决定怎么画 —— 与板上
   * sh1107_page_bytes() 做同样的旋转，这样两边像素可以逐点比。 */
  memcpy(s_fb, fb, sizeof(s_fb));
  s_rot = rot;
  s_dirty |= pages;
  s_flush_count++;
}

/* 与 sh1107_page.c 里同名函数**逐字节同构**：把逻辑帧算成"面板第 page 页
 * 应该是什么样"，不发送。--walk 的走查比对用它，WASM 里也用它验证旋转。
 *
 * 抄写要点：四个角度的 lx/ly 映射必须和板上那份一模一样。本文上一版是我
 * 自己推的转置公式，90/270 两个方向反了 —— 单看代码"能跑"，但和板上差
 * 一个镜像。所以这里的写法是照 sh1107_page.c:302-335 一句句搬过来的。 */
void sh1107_page_bytes(const uint8_t *fb, int rot, int page, uint8_t *out)
{
  int col;
  int b;

  memset(out, 0, 128);

  for (col = 0; col < 128; col++)
    {
      uint8_t v = 0;
      int y = page * 8;

      for (b = 0; b < 8; b++)
        {
          int lx;
          int ly;

          switch (rot)
            {
              case 90:  lx = y + b;       ly = 127 - col; break;
              case 180: lx = 127 - col;   ly = 127 - (y + b); break;
              case 270: lx = 127 - (y + b); ly = col;     break;
              default:  lx = col;         ly = y + b;     break;
            }

          if (fb[(ly >> 3) * 128 + lx] & (1u << (ly & 7)))
            {
              v |= (uint8_t)(1u << b);
            }
        }

      out[col] = v;
    }
}

int sh1107_errors(void)      { return 0; }
int sh1107_suspended(void)   { return 0; }
int sh1107_recover(void)     { return 0; }
int sh1107_fail_streak(void) { return 0; }

void sh1107_wire_snapshot(uint8_t *out, uint16_t *valid)
{
  /* 没有总线，但"面板上是什么"就等于当前帧（0 度时）。给走查用。 */
  memcpy(out, s_fb, sizeof(s_fb));
  *valid = 0xffff;
}

void sh1107_trace_begin(void) {}
void sh1107_trace_end(void)   {}
const uint8_t *sh1107_trace_data(uint16_t *len) { *len = 0; return 0; }

/* ---- 编码器 ----
 *
 * 板上这两条路径是分开的：
 *   - SW 走 read_keys 掩码（port_keys -> enc_sw_pressed），进 lm_input FSM
 *   - 旋钮转格走事件直投（pump_encoder -> enc_step_pop -> lm_ui_post）
 * 这里保持一模一样的两个入口，只是数据来源换成 JS 写进来的变量。
 * **不要**把它们合并成一条 —— 那会绕开 lm_input 的三档按住判定。 */
extern int g_sim_enter_down;
extern int sim_take_step(void);

int  enc_open(void)        { return 0; }   /* 假装旋钮可用，主循环才走 pump_encoder */
void enc_close(void)       {}
int  enc_poll(void)        { return 0; }
void enc_pump_hw(void)     {}
int  enc_step_pop(void)    { return sim_take_step(); }
int  enc_sw_pressed(void)  { return g_sim_enter_down; }

/* 主循环每个迭代都会调它（板上是"画面静止时忙采样 500µs"）。
 * 这里换成 emscripten_sleep(1)：配合 -sASYNCIFY 让这圈 while 变成
 * 由浏览器事件循环驱动的协程，每轮 yield 回 JS 一帧。 */
void enc_burst_us(int us)
{
  (void)us;
#ifdef __EMSCRIPTEN__
  emscripten_sleep(1);
#endif
}

/* ---- 给 bridge 用的读取口 ---- */

const uint8_t *sim_fb_ptr(void)     { return s_fb; }
int            sim_rot(void)        { return s_rot; }
uint16_t       sim_dirty(void)      { return s_dirty; }
uint32_t       sim_flush_count(void){ return s_flush_count; }
int            sim_display_on(void) { return s_display_on; }
uint8_t        sim_contrast(void)   { return s_contrast; }

/* 面板实际显示的一个像素（含旋转），x/y 是**逻辑**坐标 0..127。
 * JS 侧不自己算旋转，直接问这里 —— 免得两边各写一份转置又对不上。
 *
 * 注意：每调一次要重算一整页（1024 次位操作），**逐像素调会很慢**。
 * 批量取请用 sim_dump_frame（它按页缓存）。 */
int sim_pixel(int x, int y)
{
  uint8_t page[128];

  if (x < 0 || x >= 128 || y < 0 || y >= 128)
    {
      return 0;
    }

  sh1107_page_bytes(s_fb, s_rot, y / 8, page);
  return page[x] >> (y % 8) & 1;
}

/* 整幅抖动，按页缓存 —— 16 页 × 128 列，比逐像素快 16 倍速以上。 */
void sim_dump(uint8_t *out)
{
  int p;
  int col;

  for (p = 0; p < 16; p++)
    {
      uint8_t page[128];

      sh1107_page_bytes(s_fb, s_rot, p, page);
      for (col = 0; col < 128; col++)
        {
          int b;
          for (b = 0; b < 8; b++)
            {
              /* 逻辑坐标就是面板坐标（旋转已在 page_bytes 里做过），
               * 所以按 (p*8+b) 行、col 列直接铺出去。 */
              out[(p * 8 + b) * 128 + col] = (uint8_t)(page[col] >> b & 1);
            }
        }
    }
}
