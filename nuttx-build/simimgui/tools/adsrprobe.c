/* adsrprobe.c - 检查 ADSR 折线真的随声明的速率变
 *
 * 用户报的现象："所有曲目 A 上升斜坡的斜率从来不变"。原因是旧实现只读了
 * sustain，attack/decay/release 三个 4 位值全丢了。这个程序把 16 档
 * attack 全过一遍，读回真实的像素宽度。
 *
 * 不开窗口、不出声。
 */
#include <stdio.h>
#include <string.h>

extern void oled_ui_test_adsr(int ad, int sr, int wx[4], int *sus_y_out,
                              int *top_out, int *bot_out);

int main(void)
{
    int a, fail = 0, prev = -1;
    int seen[64];

    memset(seen, 0, sizeof seen);

    printf("attack  ad   w[attack] w[decay] w[sustain] w[release]\n");
    for (a = 0; a < 16; a++) {
        int wx[4], sy, top, bot;
        int ad = (a << 4) | 0x0;      /* decay = 0 */
        int sr = 0xF0;                /* sustain = 15, release = 0 */

        oled_ui_test_adsr(ad, sr, wx, &sy, &top, &bot);
        printf("  %2d   0x%02X     %2d        %2d         %2d        %2d\n",
               a, ad, wx[0], wx[1], wx[2], wx[3]);

        if (wx[0] != prev) prev = wx[0];
        if (wx[0] < 2 || wx[0] > 22) {
            printf("    FAIL: attack 宽度 %d 越界\n", wx[0]);
            fail = 1;
        }
        if (wx[0] + wx[1] + wx[2] + wx[3] != 26) {
            printf("    FAIL: 总宽 %d != 26\n",
                   wx[0] + wx[1] + wx[2] + wx[3]);
            fail = 1;
        }
    }

    /* 关键判据：16 档 attack 里不能只有一种宽度 */
    {
        int widths[16], n = 0, distinct = 0, i, j;

        for (a = 0; a < 16; a++) {
            int wx[4], sy, top, bot;
            oled_ui_test_adsr((a << 4) | 0x0, 0xF0, wx, &sy, &top, &bot);
            widths[n++] = wx[0];
        }
        for (i = 0; i < n; i++) {
            int dup = 0;
            for (j = 0; j < i; j++)
                if (widths[j] == widths[i]) { dup = 1; break; }
            if (!dup) distinct++;
        }

        printf("\nattack 宽度取值 %d 种：", distinct);
        for (i = 0; i < n; i++) printf("%d ", widths[i]);
        printf("\n%s\n", distinct >= 4 ? "PASS 斜率随 AD 变化" : "FAIL 几乎不变");
        if (distinct < 4) fail = 1;
    }

    /* sustain 电平仍然要跟着高半字节走 */
    {
        int wx[4], i, last = -1, ok = 1;

        int first = 0;

        for (i = 0; i < 16; i++) {
            int sy, top, bot;
            oled_ui_test_adsr(0x00, (i << 4) | 0x0, wx, &sy, &top, &bot);
            /* 电平越高 y 越靠上：允许平台（4 位电平只有 5 行可落），
             * 但不许回升。 */
            if (i > 0 && sy > last) ok = 0;
            if (i == 0) first = sy;
            last = sy;
        }
        if (first <= last) ok = 0;             /* 最高和最低必须分开 */
        printf("%s sustain 电平随高半字节变化\n", ok ? "PASS" : "FAIL");
        if (!ok) fail = 1;
    }

    return fail;
}
