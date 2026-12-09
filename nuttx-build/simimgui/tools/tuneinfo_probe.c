/* tuneinfo_probe.c - 验证播放器页顶部那一行 + 长按两段
 *
 *   1. "Nx型号 格式 中断源" 拼串（单芯片不带 Nx 前缀）
 *   2. 3 键长按的两段阈值是 500 / 1500 ms
 *   3. 长按进度条的中段刻度落在 500/1500 = 0.333
 *
 * 不开窗口、不出声。
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "lm_input.h"
#include "lm_config.h"

extern void oled_ui_test_tune_line(int chips, int model, int format, int speed,
                                   char *out, int cap);

static char buf[64];

static const char *tl(int ch, int m, int f, int sp)
{
    oled_ui_test_tune_line(ch, m, f, sp, buf, (int)sizeof buf);
    return buf;
}

static int check(const char *want, int ch, int m, int f, int sp)
{
    const char *got = tl(ch, m, f, sp);

    if (strcmp(got, want) == 0) {
        printf("  OK   %-22s\n", got);
        return 0;
    }

    printf("  FAIL want '%s' got '%s'\n", want, got);
    return 1;
}

int main(void)
{
    int fail = 0;

    printf("[1] 型号/格式/中断源（1..3 芯片）\n");

    fail |= check("MOS6581 PSID VBI",     1, 0, 0, 0);
    fail |= check("MOS8580 PSID VBI",     1, 1, 0, 0);
    fail |= check("MOS6581 RSID CIA",     1, 0, 1, 1);
    fail |= check("MOS8580 RSID CIA",     1, 1, 1, 1);
    fail |= check("MOS ?",                1, -1, -1, -1);
    fail |= check("2xMOS6581 PSID VBI",   2, 0, 0, 0);
    fail |= check("3xMOS8580 RSID CIA",   3, 1, 1, 1);
    fail |= check("2xMOS8580 PSID VBI",   2, 1, 0, 0);

    /* 最长的那个必须塞得进 126 px（4x6 字体每字符 4 px） */
    {
        int n = (int)strlen(tl(3, 1, 1, 1));

        printf("  最长 %d 字符 = %d px（可用 126 px）\n", n, n * 4);
        if (n * 4 > 126) {
            printf("  FAIL 超宽\n");
            fail = 1;
        }
    }

    printf("\n[2] 长按阈值\n");
    printf("  LM_KEY3_BACK_MS = %d\n", LM_KEY3_BACK_MS);
    printf("  LM_KEY3_HOME_MS = %d\n", LM_KEY3_HOME_MS);
    if (LM_KEY3_BACK_MS != 500)  { printf("  FAIL BACK 应为 500\n"); fail = 1; }
    if (LM_KEY3_HOME_MS != 1500) { printf("  FAIL HOME 应为 1500\n"); fail = 1; }

    printf("\n[3] 长按进度条的中段刻度\n");
    {
        lm_keys_t k;
        float     mark;

        memset(&k, 0, sizeof k);
        k.layout = LM_LAYOUT_3KEY;
        mark = lm_keys_hold_mark(&k, LM_KEY_OK);
        printf("  hold_mark = %.4f（应在 0.333 附近）\n", (double)mark);
        if (mark < 0.32f || mark > 0.35f) {
            printf("  FAIL 刻度位置\n");
            fail = 1;
        }
    }

    printf("\n%s\n", fail ? "RESULT: FAIL" : "RESULT: PASS");
    return fail;
}
