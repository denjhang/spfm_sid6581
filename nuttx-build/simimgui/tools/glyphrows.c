/* glyphrows.c - 只量像素，不开窗口、不出声
 *
 * 目的：确定 4x6 字体在 pos-top 下、画在 y 上时字形到底点亮哪几行，
 * 以及 lm_frame(x, y, w, h) 的两条横线落在哪几行。有了这两个事实，
 * "框会不会盖住选中的字" 就是算数，不需要看截图。
 */
#include <stdio.h>
#include <string.h>

#include "lm_gfx.h"
#include "lm_fonts.h"

static lm_gfx_t g;

static void clear(void) { lm_gfx_clear(&g); }

static void dump_rows(const char *tag, int y0, int y1)
{
    int y, x, any;

    printf("%s\n", tag);
    for (y = y0; y <= y1; y++)
    {
        any = 0;
        for (x = 0; x < LM_W; x++)
            if (lm_buf_get(g.target, x, y)) { any = 1; break; }
        printf("  y=%3d %s", y, any ? "LIT " : "....");
        if (any)
        {
            int first = -1, last = -1;
            for (x = 0; x < LM_W; x++)
                if (lm_buf_get(g.target, x, y))
                {
                    if (first < 0) first = x;
                    last = x;
                }
            printf("x=%d..%d", first, last);
        }
        printf("\n");
    }
}

int main(void)
{
    int i;

    lm_gfx_init(&g);

    /* 1. 纯文字：画在 y=100，看占哪几行 */
    clear();
    lm_font(&g, LM_FONT_TINY);
    lm_text(&g, 7, 100, "Agjy");
    dump_rows("[1] text at y=100 (font 4x6, pos-top)", 96, 110);

    /* 2. 纯框：y=100、h=7（横线应落在 100 与 106） */
    clear();
    lm_frame(&g, 4, 100, 121, 7);
    dump_rows("[2] lm_frame(x=4,y=100,w=121,h=7)", 96, 110);

    /* 3. 叠加：文字 + 框，看有没有压字 */
    clear();
    lm_font(&g, LM_FONT_TINY);
    lm_text(&g, 7, 100, "Agjy");
    lm_frame(&g, 4, 100, 121, 7);
    dump_rows("[3] text + frame(h=7)", 96, 110);

    /* 4. 叠加：文字 + 框 h=8（横线 100 / 107） */
    clear();
    lm_font(&g, LM_FONT_TINY);
    lm_text(&g, 7, 100, "Agjy");
    lm_frame(&g, 4, 100, 121, 8);
    dump_rows("[4] text + frame(h=8)", 96, 110);

    /* 5. 4x6 的数字和符号，行范围可能不同 */
    clear();
    lm_font(&g, LM_FONT_TINY);
    lm_text(&g, 7, 100, "0123:48");
    dump_rows("[5] digits at y=100", 96, 110);

    /* 6. lm_font_h 的实际值 */
    printf("[6] lm_font_h = %d\n", lm_font_h(&g));

    /* 7. 每行高度：连续两行，行距 7 */
    clear();
    lm_font(&g, LM_FONT_TINY);
    lm_text(&g, 7, 100, "Ag");
    lm_text(&g, 7, 107, "Ag");
    dump_rows("[7] two rows, pitch 7 (y=100 and y=107)", 96, 112);

    (void)i;
    return 0;
}
