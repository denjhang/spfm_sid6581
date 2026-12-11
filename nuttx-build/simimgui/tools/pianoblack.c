/* pianoblack.c - 黑键"点亮"到底亮几行，纯像素探针（不开窗口、不出声）
 *
 * 复现 oled_ui.c `pk_draw_voice()` 里黑键那几步所用的全部数字
 * （PK_X0 / PK_WHITE_W / PK_BLACK_W / PK_BLACK_H 和挖空 -> 点亮的下标），
 * 用真的 lm_gfx 画到一个 128x16 的位图上，然后把黑键那两列逐行打出来。
 *
 * 判据：
 *   - 未按键：整列全暗（挖空）
 *   - 按下键：只有**下半截**亮，上半截必须还是暗的
 *
 * 这不是"跑一遍 UI"，而是把绘制规则本身钉死：改坏了这里会 FAIL。
 */
#include <stdio.h>
#include <string.h>

#include "lm_gfx.h"

#define LM_W_LOCAL   128
#define LM_H_LOCAL    16

/* 与 oled_ui.c 一致 */
#define PK_OCTAVES    6
#define PK_WHITE_N    (PK_OCTAVES * 7)
#define PK_WHITE_W    3
#define PK_TOTAL_W    (PK_WHITE_N * PK_WHITE_W)
#define PK_X0         ((LM_W_LOCAL - PK_TOTAL_W) / 2)
#define PK_H          10
#define PK_BLACK_W    2
#define PK_BLACK_H    6

static lm_gfx_t g;

static int is_black(int k)
{
    static const unsigned char b[12] = { 0, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 0 };

    return b[k % 12] != 0;
}

static int white_index(int k)
{
    int n = 0, i;

    for (i = 0; i < k; i++) if (!is_black(i)) n++;

    return n;
}

/* 第 1 个黑键（k=1，C#1）的 x */
static int black_x(int k)
{
    int x = PK_X0 + (white_index(k) - 1) * PK_WHITE_W + (PK_WHITE_W - 1);

    if (x + PK_BLACK_W > PK_X0 + PK_TOTAL_W) x = PK_X0 + PK_TOTAL_W - PK_BLACK_W;
    return x;
}

/* 按 oled_ui.c 的写法画一个黑键；lit=1 表示这个键在响 */
static void draw_black(int x, int y, int lit)
{
    int yy;

    lm_gfx_mode(&g, LM_CLEAR);
    lm_box(&g, (float)x, (float)y, (float)PK_BLACK_W, (float)PK_BLACK_H);
    lm_gfx_mode(&g, LM_SET);

    if (lit)
        lm_box(&g, (float)x, (float)(y + PK_BLACK_H / 2),
               (float)PK_BLACK_W,
               (float)(PK_BLACK_H - PK_BLACK_H / 2));

    (void)yy;
}

static void dump_cols(const char *tag, int x, int y)
{
    int r, c;
    int lits = 0;

    printf("%s  (x=%d width=%d y=%d height=%d)\n", tag, x, PK_BLACK_W, y, PK_BLACK_H);
    for (r = 0; r < PK_BLACK_H; r++) {
        printf("   row %d (y=%2d): ", r, y + r);
        for (c = 0; c < PK_BLACK_W; c++) {
            int on = lm_buf_get(g.target, x + c, y + r) ? 1 : 0;

            printf("%s", on ? "#" : ".");
            lits += on;
        }
        printf("\n");
    }
    printf("   lit pixels = %d of %d\n", lits, PK_BLACK_W * PK_BLACK_H);
}

static int check_lower_half_only(const char *tag, int x, int y)
{
    /* 上半截必须全暗；下半截必须全亮 */
    int r, c, ok = 1;

    for (r = 0; r < PK_BLACK_H / 2; r++)
        for (c = 0; c < PK_BLACK_W; c++)
            if (lm_buf_get(g.target, x + c, y + r)) ok = 0;

    for (r = PK_BLACK_H / 2; r < PK_BLACK_H; r++)
        for (c = 0; c < PK_BLACK_W; c++)
            if (!lm_buf_get(g.target, x + c, y + r)) ok = 0;

    printf("   -> %s: %s\n", tag, ok ? "PASS (只亮下半截)" : "FAIL");
    return ok;
}

int main(void)
{
    int x, y;
    int ok = 1;

    memset(&g, 0, sizeof g);
    lm_gfx_init(&g);

    x = black_x(1);
    y = 2;

    printf("=== 未按下的黑键（应当整块挖空）\n");
    lm_gfx_clear(&g);
    draw_black(x, y, 0);
    dump_cols("unlit", x, y);
    {
        int r, c, any = 0;

        for (r = 0; r < PK_BLACK_H; r++)
            for (c = 0; c < PK_BLACK_W; c++)
                if (lm_buf_get(g.target, x + c, y + r)) any = 1;

        printf("   -> %s\n", any ? "FAIL (有亮像素)" : "PASS (全暗)");
        if (any) ok = 0;
    }

    printf("\n=== 按下的黑键（应当只有下半截亮）\n");
    lm_gfx_clear(&g);
    draw_black(x, y, 1);
    dump_cols("lit", x, y);
    if (!check_lower_half_only("lit", x, y)) ok = 0;

    printf("\nRESULT: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
