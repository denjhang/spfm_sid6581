/* host_panel.c - 面板共享缓冲（oled 线程写，ImGui 线程读）
 *
 * 两个线程同时碰 s_fb，必须加锁。用 CRITICAL_SECTION 而不是 seqlock：
 * 每次拷贝只有 2048 字节，锁开销可以忽略，而 seqlock 写侧要写两遍。
 */
#include "host_panel.h"
#include "sh1107_page.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define PANEL_COLS  128
#define PANEL_PAGES 16
#define PANEL_BYTES (PANEL_COLS * PANEL_PAGES)

static uint8_t          s_fb[PANEL_BYTES];
static int              s_rot;
static int              s_display_on = 1;
static int              s_contrast = 0x50;
static int              s_valid;
static uint32_t         s_hash;

static CRITICAL_SECTION s_lock;
static volatile LONG    s_lockInit;
static volatile LONG    s_frames;   /* publish 次数，判"线程还活着吗" */
static uint32_t         s_lastTick; /* 最近一次 publish 的时刻（ms） */
static uint32_t         s_maxGap;   /* 观测到的最大 publish 间隔 */

static void ensure_lock(void)
{
    if (InterlockedCompareExchange(&s_lockInit, 1, 0) == 0) {
        InitializeCriticalSection(&s_lock);
    }
}

/* 对拍用：设了 OLED_DUMP_FRAME=<前缀> 就把每次 flush 的画面按板上
 * WSHOT 的同一种 ASCII 格式写成 <前缀>NN.txt（'#' = 点亮）。 */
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

    /* 上限保护：避免极端情况下把磁盘写满。数值足够做长时序取证。 */
    if (seq > 3000) return;

    char path[512];
    snprintf(path, sizeof(path), "%s%02d.txt", prefix, seq++);

    FILE *f = fopen(path, "wb");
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
    ensure_lock();

    int n = bytes < PANEL_BYTES ? bytes : PANEL_BYTES;

    EnterCriticalSection(&s_lock);

    memcpy(s_fb, fb, (size_t)n);
    s_rot        = rot;
    s_display_on = display_on;
    s_contrast   = contrast;
    s_valid      = 1;
    s_frames++;

    /* FNV-1a */
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) {
        h ^= s_fb[i];
        h *= 16777619u;
    }
    s_hash = h;

    LeaveCriticalSection(&s_lock);

    maybe_dump();
}

void host_panel_clear(void)
{
    ensure_lock();
    EnterCriticalSection(&s_lock);
    memset(s_fb, 0, sizeof(s_fb));
    s_valid = 1;
    s_hash  = 0;
    LeaveCriticalSection(&s_lock);
}

int host_panel_get(uint8_t *out_fb, int bytes, int *rot, int *display_on, int *contrast)
{
    ensure_lock();

    EnterCriticalSection(&s_lock);

    int valid = s_valid;
    if (valid) {
        int n = bytes < PANEL_BYTES ? bytes : PANEL_BYTES;
        memcpy(out_fb, s_fb, (size_t)n);
        if (rot)        *rot        = s_rot;
        if (display_on) *display_on = s_display_on;
        if (contrast)   *contrast   = s_contrast;
    }

    LeaveCriticalSection(&s_lock);
    return valid;
}

void host_panel_page(int page, uint8_t *out_cols128)
{
    ensure_lock();

    uint8_t snapshot[PANEL_BYTES];
    int rot;

    EnterCriticalSection(&s_lock);
    memcpy(snapshot, s_fb, sizeof(snapshot));
    rot = s_rot;
    LeaveCriticalSection(&s_lock);

    sh1107_page_bytes(snapshot, rot, page, out_cols128);
}

uint32_t host_panel_hash(void)
{
    ensure_lock();
    EnterCriticalSection(&s_lock);
    uint32_t h = s_hash;
    LeaveCriticalSection(&s_lock);
    return h;
}

int host_panel_blank(void)
{
    ensure_lock();
    EnterCriticalSection(&s_lock);

    int blank = 1;
    for (int i = 0; i < PANEL_BYTES; i++) {
        if (s_fb[i]) { blank = 0; break; }
    }

    LeaveCriticalSection(&s_lock);
    return blank;
}

int host_panel_frames(void)
{
    return (int)InterlockedCompareExchange(&s_frames, 0, 0);
}

/* 强杀 oled_ui 线程之后必须调这个。
 *
 * TerminateThread 是唯一会把锁永久留死的操作：线程可能正好停在
 * EnterCriticalSection 和 LeaveCriticalSection 之间。留死之后任何一次
 * host_panel_publish / host_panel_page 都会永远阻塞 —— 表现就是
 * "切一下模式，屏就黑了，再也不动"。所以强杀之后重建这把锁。 */
void host_panel_recover(void)
{
    /* 先确保初始化过（若从未初始化，DeleteCriticalSection 是未定义行为） */
    ensure_lock();

    DeleteCriticalSection(&s_lock);
    InitializeCriticalSection(&s_lock);
}
