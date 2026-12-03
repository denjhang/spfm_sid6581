/* keys_ref.c - 用真 lm_input.c 跑一段脚本化的按键序列，把事件打出来。
 *
 * 为什么要有这个：index.html 里那份 Keys 是手抄的移植。手抄的东西必须
 * 有对拍，否则 M3 用镜像去验板上行为时，验的其实是"我抄得对不对"。
 * 这里直接链接 vendor/core/lm_input.c，同一个输入序列，事件序列必须一样。
 *
 * 用法：
 *   gcc -O1 -I vendor/core keys_ref.c vendor/core/lm_input.c -o keys_ref
 *   ./keys_ref > ref.txt
 *   node keys_js.js > js.txt && diff ref.txt js.txt
 *
 * 序列格式（标准输入，每行 "<t_ms> <mask>"）：时间是绝对毫秒，mask 是
 * UP/DOWN/ENTER 的位掩码（UP=1 DOWN=2 ENTER=4）。每喂一拍就打一次事件。
 * lm_keys_scan 只在 now 前进时才有意义，所以这里按 8ms 步进采样，
 * 和浏览器里 requestAnimationFrame 的节流是一致的节拍。
 */
#include <stdio.h>
#include <stdlib.h>

#include "lm_input.h"

static const char *kind_name(int k)
{
    switch (k) {
    case LM_PRESS:  return "PRESS";
    case LM_LONG:   return "LONG";
    case LM_REPEAT: return "REPEAT";
    default:        return "?";
    }
}

static const char *key_name(int k)
{
    switch (k) {
    case LM_KEY_PREV: return "PREV";
    case LM_KEY_NEXT: return "NEXT";
    case LM_KEY_OK:   return "OK";
    case LM_KEY_BACK: return "BACK";
    default:          return "?";
    }
}

int main(void)
{
    lm_keys_t keys;
    lm_evq_t q;
    unsigned char z = 0;

    /* 全部清零：lm_keys_t 里 layout 为 0 就是 4KEY，我们要 3KEY */
    unsigned char *p = (unsigned char *)&keys;
    for (size_t i = 0; i < sizeof(keys); i++) p[i] = 0;
    p = (unsigned char *)&q;
    for (size_t i = 0; i < sizeof(q); i++) p[i] = 0;
    (void)z;

    keys.layout = LM_LAYOUT_3KEY;

    unsigned long t;
    unsigned mask;
    while (scanf("%lu %u", &t, &mask) == 2) {
        lm_keys_scan(&keys, (uint8_t)mask, (uint32_t)t, &q);
        lm_event_t e;
        while (lm_evq_pop(&q, &e))
            printf("%lu %s %s\n", t, key_name(e.key), kind_name(e.kind));
    }
    return 0;
}
