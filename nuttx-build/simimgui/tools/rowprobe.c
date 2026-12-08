/* rowprobe.c - 子曲列表的排版/滚动验证，**不开窗口、不出声**
 *
 * 复现 oled_ui.c 里那一段列表绘制所用的全部数字（list_y=99、row_h=7、
 * 光标框 h=8、名字区宽度算法），然后用像素直接核对三件事：
 *
 *   1. 光标框的两条横线是否落在空白行上（要求：不压当前选中项任何像素）
 *   2. 名字过长时是否真的在横向滚动
 *   3. 编号列与时长列是否**完全不动**（要求：只滚名字）
 */
#include <stdio.h>
#include <string.h>

#include "lm_gfx.h"
#include "lm_fonts.h"
#include "lm_widgets.h"

#define LM_W_LOCAL 128
#define LM_H_LOCAL 128

static lm_gfx_t g;

/* 与 oled_ui.c 完全一致的常量 */
#define LIST_Y   99
#define ROW_H    7
#define ROWS     4
#define NAME_X0  7     /* 编号起点 */

static const char *names[ROWS] = {
    "Prelude [from Four Preludes]",
    "Sinfonia III (BWV 789)",
    "Inventio X (BWV 781)",
    "Variation #2 [from Goldberg Variations (BWV 988)]",
};
static const int lens[ROWS] = { 75, 63, 44, 121 };

/* 把一行的字画出来，返回名字区宽度（和 oled_ui.c 同一套算法） */
static int draw_row(int i, int sel, lm_marquee_t *mq, int force_t_zero)
{
    int  y      = LIST_Y + i * ROW_H;
    char num[8], dur[12];
    int  dur_w = 0, name_x = NAME_X0, name_w;

    lm_font(&g, LM_FONT_TINY);

    snprintf(num, sizeof num, "%d ", i + 1);
    lm_text(&g, (float)NAME_X0, (float)y, num);
    name_x += lm_text_w(&g, num);

    dur[0] = '\0';
    if (lens[i] > 0) {
        snprintf(dur, sizeof dur, "%d:%02d", lens[i] / 60, lens[i] % 60);
        dur_w = lm_text_w(&g, dur) + 3;
    }

    name_w = (LM_W_LOCAL - 2 - dur_w) - name_x;
    if (name_w < 8) name_w = 8;

    if (force_t_zero) mq->t = 0.f;
    mq->width = (float)name_w;
    lm_marquee_draw(mq, &g, (float)name_x, (float)y);
    lm_font(&g, LM_FONT_TINY);

    if (dur[0]) lm_text_right(&g, LM_W_LOCAL - 2, (float)y, dur);

    if (sel == i) {
        float fy = (float)LIST_Y + (float)i * (float)ROW_H;
        float fh = 8.f;

        if (fy + fh - 1.f > (float)(LM_H_LOCAL - 1))
            fh = (float)LM_H_LOCAL - fy;
        lm_frame(&g, 3, fy, (float)(LM_W_LOCAL - 4), fh);
    }
    return name_w;
}

static void rows_lit(int y0, int y1, int *out)
{
    int y, x;
    for (y = y0; y <= y1; y++) {
        int n = 0;
        for (x = 0; x < LM_W_LOCAL; x++)
            if (lm_buf_get(g.target, x, y)) n++;
        out[y - y0] = n;
    }
}

/* 取某行某列的像素串 */
static void row_str(int y, char *out)
{
    int x;
    for (x = 0; x < LM_W_LOCAL; x++)
        out[x] = lm_buf_get(g.target, x, y) ? '#' : '.';
    out[LM_W_LOCAL] = '\0';
}

int main(void)
{
    lm_marquee_t mq[ROWS];
    char a[LM_W_LOCAL + 1], b[LM_W_LOCAL + 1];
    int  i, y, fail = 0;

    lm_gfx_init(&g);

    for (i = 0; i < ROWS; i++) {
        lm_marquee_init(&mq[i], LM_FONT_TINY, names[i], 1.f);
        mq[i].speed = 26.f;
        mq[i].hold  = 1.0f;
        mq[i].gap   = 14.f;
    }

    /* ---------------- 1. 光标框 vs 选中项字形 ---------------- */
    for (i = 0; i < ROWS; i++) {
        unsigned char text_only[LM_H_LOCAL][LM_W_LOCAL];
        unsigned char box_only[LM_H_LOCAL][LM_W_LOCAL];
        int line_y0 = LIST_Y + i * ROW_H;
        int x, y2, hit = 0;

        /* 只画第 i 行（含它的编号、名字、时长），记录像素 */
        lm_gfx_clear(&g);
        draw_row(i, -1, &mq[i], 1);
        for (y2 = 0; y2 < LM_H_LOCAL; y2++)
            for (x = 0; x < LM_W_LOCAL; x++)
                text_only[y2][x] = (unsigned char)lm_buf_get(g.target, x, y2);

        /* 只画框（画在同一位置），记录像素 */
        lm_gfx_clear(&g);
        {
            float fy = (float)line_y0;
            float fh = 8.f;
            if (fy + fh - 1.f > (float)(LM_H_LOCAL - 1)) fh = (float)(LM_H_LOCAL - 1) - fy;
            lm_frame(&g, 3, fy, (float)(LM_W_LOCAL - 4), fh);
        }
        for (y2 = 0; y2 < LM_H_LOCAL; y2++)
            for (x = 0; x < LM_W_LOCAL; x++)
                box_only[y2][x] = (unsigned char)lm_buf_get(g.target, x, y2);

        /* 并集里，两者同时为 1 的点 = 框压住了字 */
        for (y2 = 0; y2 < LM_H_LOCAL; y2++)
            for (x = 0; x < LM_W_LOCAL; x++)
                if (text_only[y2][x] && box_only[y2][x]) {
                    if (!hit) printf("       first clash at x=%d y=%d\n", x, y2);
                    hit++;
                }

        printf("[1] row %d  frame y=%d..%d  clash=%d  %s\n",
               i, line_y0, line_y0 + 7, hit, hit ? "FAIL 压字" : "OK 不压字");
        if (hit) fail = 1;
    }

    /* ---------------- 2. 名字是否滚动 ---------------- */
    {
        lm_gfx_clear(&g);
        for (i = 0; i < ROWS; i++) mq[i].t = 0.f;
        for (i = 0; i < ROWS; i++) mq[i].t = 0.f;
        /* 目标行：第 0 行，名字 27 字符 > 名字区宽度 */
        {
            int y = LIST_Y;
            char *pa = (char *)a;
            int w;

            lm_gfx_clear(&g);
            mq[0].t = 0.f;
            w = draw_row(0, -1, &mq[0], 1);
            row_str(y + 2, pa);

            lm_gfx_clear(&g);
            mq[0].t = 2.0f;   /* hold 1.0 s 已过，正在滚 */
            draw_row(0, -1, &mq[0], 0);
            row_str(y + 2, (char *)b);

            printf("[2] name width=%d px, text dump at t=0 vs t=2s: %s\n",
                   w, strcmp(pa, b) ? "OK 在滚动" : "FAIL 没动");
            if (!strcmp(pa, b)) fail = 1;
        }
    }

    /* ---------------- 3. 编号列 / 时长列不许动 ---------------- */
    {
        int y = LIST_Y + ROW_H;   /* 第 1 行：名字短，不会滚 */
        char nA[16], nB[16], dA[24], dB[24];
        int  x;

        lm_gfx_clear(&g);
        mq[1].t = 0.f;
        draw_row(1, -1, &mq[1], 1);
        for (x = 0; x < 14; x++) nA[x] = lm_buf_get(g.target, x, y + 2) ? '#' : '.';
        nA[14] = '\0';
        for (x = 0; x < 20; x++) dA[x] = lm_buf_get(g.target, LM_W_LOCAL - 2 - 19 + x, y + 2) ? '#' : '.';
        dA[20] = '\0';

        lm_gfx_clear(&g);
        mq[1].t = 3.0f;
        draw_row(1, -1, &mq[1], 0);
        for (x = 0; x < 14; x++) nB[x] = lm_buf_get(g.target, x, y + 2) ? '#' : '.';
        nB[14] = '\0';
        for (x = 0; x < 20; x++) dB[x] = lm_buf_get(g.target, LM_W_LOCAL - 2 - 19 + x, y + 2) ? '#' : '.';
        dB[20] = '\0';

        printf("[3] number col identical: %s   duration col identical: %s\n",
               strcmp(nA, nB) ? "FAIL" : "OK",
               strcmp(dA, dB) ? "FAIL" : "OK");
        if (strcmp(nA, nB) || strcmp(dA, dB)) fail = 1;
    }

    /* ---------------- 4. 长名字必须滚动，短名字不许滚 ---------------- */
    {
        int s;

        for (s = 0; s < ROWS; s++) {
            lm_gfx_clear(&g);
            mq[s].t = 0.f;
            draw_row(s, -1, &mq[s], 1);
            row_str(LIST_Y + s * ROW_H + 2, (char *)a);

            lm_gfx_clear(&g);
            mq[s].t = 4.0f;
            draw_row(s, -1, &mq[s], 0);
            row_str(LIST_Y + s * ROW_H + 2, (char *)b);

            printf("[4] row %d (%-40s) %s\n", s, names[s],
                   strcmp(a, b) ? "scrolls" : "static");
        }
    }

    printf("\n%s\n", fail ? "RESULT: FAIL" : "RESULT: PASS");
    return fail;
}
