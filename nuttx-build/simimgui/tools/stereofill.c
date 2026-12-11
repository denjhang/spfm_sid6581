/* stereofill.c - 静默验证宿主层真的把左右送到声卡了
 *
 * 不开声卡、不开窗口。对每首跑两遍：
 *   第一遍 ls_engine_fill_stereo() 4 秒 —— 统计左右能量（声像是否生效），
 *          同时累加"我自己把 L/R 下混"的校验和；
 *   第二遍 全新打开，ls_engine_fill() 4 秒 —— 累加单声道接口的校验和。
 *
 * 两次校验和相等 ⇒ 单声道接口 == (L+R)/2，老的调用方行为没变。
 * （不能在同一遍里交替调两个接口：它们共用同一条样本流。）
 *
 * 判据：
 *   多芯片（2SID/3SID/v5/v4E）-> R/L 明显偏离 1
 *   单芯片                   -> L==R（本来就相同，听感不变）
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "host_sidengine.h"

#define BLK 4096

static short st[BLK * 2];
static short mo[BLK];

/* 一组简单校验和，避免引入额外依赖 */
static unsigned long long sum_a, sum_b, cnt_a, cnt_b;

static int g_chips;

static void acc_stereo(const short *buf, size_t frames)
{
    size_t k;

    for (k = 0; k < frames; k++) {
        /* 单芯片时 ls_engine_fill() 取左声道（左右本来就相同），多芯片才是
         * (L+R)/2 —— 负数整除会截断向零，所以单芯片不能拿 (L+R)/2 比。 */
        int v = (g_chips > 1) ? ((int)buf[k * 2] + (int)buf[k * 2 + 1] + 1) / 2
                              : (int)buf[k * 2];

        sum_a += (unsigned long long)(v + 32768);
        cnt_a++;
    }
}

int main(int argc, char **argv)
{
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    for (i = 1; i < argc; i++) {
        char err[256] = { 0 };
        double eL = 0, eR = 0, eLR = 0;
        long long frames = 0;
        int sec, r, ch;
        const char *nm;

        if (ls_engine_open(argv[i], 0, 44100, -1, err, sizeof err) != 0) {
            printf("%-46s OPEN FAIL %s\n", argv[i], err);
            continue;
        }
        ch = ls_engine_sid_chips();
        g_chips = ch;

        sum_a = 0; cnt_a = 0;
        for (sec = 0; sec < 4; sec++) {
            for (r = 0; r < 50; r++) {
                size_t n = ls_engine_fill_stereo(st, BLK), k;

                if (n == 0) break;
                for (k = 0; k < n; k++) {
                    double l = st[k * 2], rr = st[k * 2 + 1];

                    eL += l * l;
                    eR += rr * rr;
                    eLR += l * rr;
                }
                acc_stereo(st, n);
                frames += (long long)n;
            }
        }
        ls_engine_close();

        sum_b = 0; cnt_b = 0;
        if (ls_engine_open(argv[i], 0, 44100, -1, err, sizeof err) == 0) {
            for (sec = 0; sec < 4; sec++) {
                for (r = 0; r < 50; r++) {
                    size_t n = ls_engine_fill(mo, BLK), k;

                    if (n == 0) break;
                    for (k = 0; k < n; k++) {
                        sum_b += (unsigned long long)((int)mo[k] + 32768);
                        cnt_b++;
                    }
                }
            }
            ls_engine_close();
        }

        nm = strrchr(argv[i], '/');
        {
            const char *b = strrchr(argv[i], '\\');

            if (b && (!nm || b > nm)) nm = b;
        }
        nm = nm ? nm + 1 : argv[i];

        printf("%-38s chips=%d frames=%6lld E_L=%.3e E_R=%.3e R/L=%.4f corr=%.4f  mono:%s  %s\n",
               nm, ch, frames, eL, eR, eL > 0 ? sqrt(eR / eL) : 0.0,
               (eL > 0 && eR > 0) ? eLR / sqrt(eL * eR) : 0.0,
               (cnt_a == cnt_b && sum_a == sum_b) ? "==(L+R)/2 OK" :
               (cnt_a != cnt_b) ? "LEN DIFF" : "MISMATCH",
               (eL + eR < 1.0) ? "SILENT" :
               ((fabs(eL - eR) / (eL > eR ? eL : eR)) < 0.01 ? "L==R" : "SEPARATED"));
    }
    return 0;
}
