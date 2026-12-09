/* holdprobe.c - 验证 3 键 ENTER 的两段长按真的分档
 *
 * 直接喂 lm_keys_scan() 一串原始电平，看它吐出什么事件：
 *
 *   < 500 ms 松手   -> OK PRESS      （播放曲目）
 *   500..1500 松手  -> BACK PRESS    （子曲列表 <-> 文件列表）
 *   >= 1500 按住    -> BACK LONG     （回主界面，按住时就发）
 *
 * 不开窗口、不出声。
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "lm_input.h"

static lm_evq_t   q;
static lm_keys_t  k;
static uint32_t   now;
static lm_event_t g_ev[16];
static int        g_n;

static void reset(void)
{
    memset(&q, 0, sizeof q);
    memset(&k, 0, sizeof k);
    k.layout = LM_LAYOUT_3KEY;
    now = 1000;
}

static int saw(lm_key_t key, lm_kind_t kind)
{
    int i;

    for (i = 0; i < g_n; i++)
        if (g_ev[i].key == key && g_ev[i].kind == kind) return 1;

    return 0;
}

static int saw_any_long(void)
{
    int i;

    for (i = 0; i < g_n; i++)
        if (g_ev[i].kind == LM_LONG) return 1;

    return 0;
}

/* 按下 hold_ms 毫秒（每 10 ms 喂一次），然后可选松手。
 * 事件收进 g_ev[]，队列会被读完 —— 判定只看 g_ev[]。 */
static void run(const char *tag, int hold_ms, int release)
{
    static const char *kn[] = { "PREV", "NEXT", "OK", "BACK" };
    static const char *kd[] = { "PRESS", "LONG", "REPEAT" };
    uint32_t   t0 = now;
    lm_event_t e;
    int        i;

    now += 20;
    lm_keys_scan(&k, LM_KEYBIT(LM_KEY_ENTER), now, &q);

    while (now < t0 + (uint32_t)hold_ms) {
        now += 10;
        lm_keys_scan(&k, LM_KEYBIT(LM_KEY_ENTER), now, &q);
    }

    if (release) {
        /* 去抖要 12 ms，喂一次不够 —— 喂到 stable 真的落下。 */
        for (i = 0; i < 5; i++) {
            now += 10;
            lm_keys_scan(&k, 0, now, &q);
        }
    }

    g_n = 0;
    printf("%-22s (%4d ms, %s):", tag, hold_ms, release ? "松手" : "仍按住");

    while (lm_evq_pop(&q, &e)) {
        printf(" %s %s", kn[e.key % 4], kd[e.kind % 3]);
        if (g_n < 16) g_ev[g_n++] = e;
    }

    if (!g_n) printf(" (无事件)");
    printf("\n");
}

int main(void)
{
    int fail = 0;

    /* ---- 200 ms：应只有 OK PRESS ---- */
    reset();
    run("短按 200 ms", 200, 1);
    if (!saw(LM_KEY_OK, LM_PRESS) || saw(LM_KEY_BACK, LM_PRESS) || saw_any_long()) {
        printf("  FAIL 短按应只出 OK PRESS\n");
        fail = 1;
    }

    /* ---- 600 ms：应只有 BACK PRESS（切列表那一档） ---- */
    reset();
    run("中按 600 ms", 600, 1);
    if (!saw(LM_KEY_BACK, LM_PRESS) || saw_any_long() || saw(LM_KEY_OK, LM_PRESS)) {
        printf("  FAIL 600 ms 应只出 BACK PRESS\n");
        fail = 1;
    }

    /* ---- 1600 ms 仍按住：已出 BACK LONG（回主界面） ---- */
    reset();
    run("长按 1600 ms", 1600, 0);
    if (!saw(LM_KEY_BACK, LM_LONG)) {
        printf("  FAIL 1600 ms 应出 BACK LONG\n");
        fail = 1;
    }

    /* ---- 1400 ms 松手：还没到 1500，仍按第二段（BACK PRESS） ---- */
    reset();
    run("中按 1400 ms", 1400, 1);
    if (saw_any_long() || !saw(LM_KEY_BACK, LM_PRESS)) {
        printf("  FAIL 1400 ms 应按第二段（BACK PRESS）处理\n");
        fail = 1;
    }

    /* ---- 520 ms：第一段的上边界（留出 12 ms 去抖），算第二段 ----
     *
     * 不能测"恰好 500"：down_at 记的是**去抖确认那一刻**，比真实按下
     * 晚 12 ms，所以物理按住 500 ms 只记成 ~488 ms，仍属第一段。
     * 这是去抖的固有偏移，不是 bug。 */
    reset();
    run("边界 520 ms", 520, 1);
    if (!saw(LM_KEY_BACK, LM_PRESS)) {
        printf("  FAIL 520 ms 应进入第二段\n");
        fail = 1;
    }

    printf("\n%s\n", fail ? "RESULT: FAIL" : "RESULT: PASS");
    return fail;
}
