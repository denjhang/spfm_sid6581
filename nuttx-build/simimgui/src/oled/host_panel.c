/* host_panel.c - 面板共享缓冲（C 侧写，ImGui 侧读）
 *
 * 只有一把锁都没有的必要：两边都在同一条 Win32 消息循环里（oled_ui 的
 * 主循环跑在一个专门的 step 函数里，ImGui 也在主线程）。所以这里是纯
 * 数据拷贝，不需要同步。
 */
#include "host_panel.h"
#include "sh1107_page.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_COLS  128
#define PANEL_PAGES 16
#define PANEL_BYTES (PANEL_COLS * PANEL_PAGES)

static uint8_t  s_fb[PANEL_BYTES];
static int      s_rot;
static int      s_display_on = 1;
static int      s_contrast = 0x50;
static int      s_valid;
static uint32_t s_hash;

/* 对拍用：设了 OLED_DUMP_FRAME=<前缀> 就把每次 flush 的画面按板上
 * WSHOT 的同一种 ASCII 格式写成 <前缀>NN.txt（'#' = 点亮）。
 * 和板上 walk_tick 里那段逐行写 129 字节的写法完全一致。 */
static void maybe_dump(void)
{
    static const char *prefix;
    static int seq;
    static int checked;

    if (!checked) {
        checked = 1;
        prefix = getenv("OLED_DUMP_FRAME");
    }
    if (!prefix || !prefix[0]) return;

    char path[512];
    snprintf(path, sizeof(path), "%s%02d.txt", prefix, seq++);

    FILE *f = fopen(path, "w");
    if (!f) return;

    for (int y = 0; y < 128; y++) {
        char line[129];
        for (int x = 0; x < 128; x++) {
            line[x] = (s_fb[(y >> 3) * PANEL_COLS + x] & (1u << (y & 7))) ? '#' : '.';
        }
        line[128] = '\n';
        fwrite(line, 1, 129, f);
    }
    fclose(f);
}

void host_panel_publish(const uint8_t *fb, int bytes, int rot, int display_on, int contrast)
{
    int n = bytes < PANEL_BYTES ? bytes : PANEL_BYTES;

    memcpy(s_fb, fb, (size_t)n);
    s_rot        = rot;
    s_display_on = display_on;
    s_contrast   = contrast;
    s_valid      = 1;

    /* FNV-1a：帧缓冲一变，ImGui 就知道要重建纹理 */
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) {
        h ^= s_fb[i];
        h *= 16777619u;
    }
    s_hash = h;

    maybe_dump();
}

void host_panel_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
    s_valid = 1;
    s_hash  = 0;
}

int host_panel_get(uint8_t *out_fb, int bytes, int *rot, int *display_on, int *contrast)
{
    if (!s_valid) return 0;
    int n = bytes < PANEL_BYTES ? bytes : PANEL_BYTES;
    memcpy(out_fb, s_fb, (size_t)n);
    if (rot)        *rot        = s_rot;
    if (display_on) *display_on = s_display_on;
    if (contrast)   *contrast   = s_contrast;
    return 1;
}

void host_panel_page(int page, uint8_t *out_cols128)
{
    sh1107_page_bytes(s_fb, s_rot, page, out_cols128);
}

uint32_t host_panel_hash(void) { return s_hash; }
