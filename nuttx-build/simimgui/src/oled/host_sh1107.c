/* host_sh1107.c - SH1107 面板的 PC 端替身
 *
 * 顶替板上 sh1107_page.c 的全部对外接口，**函数签名和语义逐条对齐**
 * （见 nuttx-patch/apps/oled_ui/sh1107_page.h）。
 *
 * 与板上唯一的不同：没有 I2C，flush 不发送，只把"这一帧要显示的整幅帧
 * 缓冲 + 当时的旋转角"记下来。ImGui 侧来取。
 *
 * sh1107_page_bytes() 是**照板上那份逐行搬的**（sh1107_page.c:302-335），
 * 四个角度的 lx/ly 映射一个符号都不许改 —— 单看代码能跑，但和板上差一个
 * 镜像这种事，只有逐行对抄才避得开。
 */
#include <stdint.h>
#include <string.h>

#include "sh1107_page.h"
#include "host_panel.h"

#define PANEL_COLS 128
#define PANEL_PAGES 16

static uint8_t  s_fb[PANEL_COLS * PANEL_PAGES];
static int      s_rot;
static int      s_display_on = 1;
static uint8_t  s_contrast = 0x50;

int sh1107_open(void)   { s_display_on = 1; return 0; }
void sh1107_close(void) {}

void sh1107_contrast(uint8_t v) { s_contrast = v; }
void sh1107_display(int on)     { s_display_on = on ? 1 : 0; }
void sh1107_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
    host_panel_clear();
}

void sh1107_flush_pages(const uint8_t *fb, uint16_t pages, int rot)
{
    (void)pages;   /* 整幅重画：面板只有 128x128，代价可忽略，换来的是不会漏页 */

    memcpy(s_fb, fb, sizeof(s_fb));
    s_rot = rot;

    host_panel_publish(s_fb, sizeof(s_fb), s_rot, s_display_on, s_contrast);
}

void sh1107_page_bytes(const uint8_t *fb, int rot, int page, uint8_t *out)
{
    int col;
    int b;

    memset(out, 0, PANEL_COLS);

    for (col = 0; col < PANEL_COLS; col++)
    {
        uint8_t v = 0;
        int y = page * 8;

        for (b = 0; b < 8; b++)
        {
            int lx;
            int ly;

            switch (rot)
            {
                case 90:  lx = y + b;                  ly = PANEL_COLS - 1 - col; break;
                case 180: lx = PANEL_COLS - 1 - col;   ly = PANEL_COLS - 1 - (y + b); break;
                case 270: lx = PANEL_COLS - 1 - (y + b); ly = col;                 break;
                default:  lx = col;                    ly = y + b;                 break;
            }

            if (fb[(ly >> 3) * PANEL_COLS + lx] & (1u << (ly & 7)))
            {
                v |= (uint8_t)(1u << b);
            }
        }

        out[col] = v;
    }
}

int  sh1107_errors(void)      { return 0; }
int  sh1107_suspended(void)   { return 0; }
int  sh1107_recover(void)     { return 0; }
int  sh1107_fail_streak(void) { return 0; }

void sh1107_wire_snapshot(uint8_t *out, uint16_t *valid)
{
    memcpy(out, s_fb, sizeof(s_fb));
    *valid = 0xffff;
}

void sh1107_trace_begin(void) {}
void sh1107_trace_end(void)   {}
const uint8_t *sh1107_trace_data(uint16_t *len) { *len = 0; return 0; }
