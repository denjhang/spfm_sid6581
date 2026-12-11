/* corecompare.c - 同一首分别用两个核心渲染，比"像不像噪声"
 *
 * 静默，不写文件、不开声卡。指标：
 *   rms    电平
 *   zcr    过零率（/s）
 *   hf     |x[n]-x[n-1]| 能量 / 总能量 —— 噪声的高频占比大
 *   crest  峰值/rms —— 噪声接近 1.x，乐音明显更高
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "host_engine.h"

#define BLK 4096

static short buf[BLK * 2];

static void measure(const char *tag, const char *path, int core)
{
    char err[256] = { 0 };
    double e = 0, ed = 0;
    long long n = 0, zc = 0;
    int peak = 0, f, act = -1;
    short prev = 0;

    host_engine_set_core(core);
    if (host_engine_open(path, 0, 44100, -1, err, sizeof err) != 0) {
        printf("  %-13s OPEN FAIL %s\n", tag, err);
        return;
    }
    act = host_engine_active_core();    /* close 之后再读就是 -1 了 */

    for (f = 0; f < 250; f++) {         /* 5 s */
        size_t got = host_engine_fill(buf, BLK), k;

        if (got == 0) break;
        for (k = 0; k < got; k++) {
            int x = buf[k];
            int d = x - prev;

            e += (double)x * x;
            ed += (double)d * d;
            if ((x >= 0) != (prev >= 0)) zc++;
            if (abs(x) > peak) peak = abs(x);
            prev = (short)x;
        }
        n += (long long)got;
    }
    host_engine_close();

    if (n == 0) { printf("  %-13s no output\n", tag); return; }

    printf("  %-13s core=%-4s rms=%7.0f peak=%5d zcr=%6.0f/s hf=%.3f crest=%.2f\n",
           tag,
           act == 2 ? "web" : act == 1 ? "lsfp" : "none",
           sqrt(e / n), peak, (double)zc * 44100.0 / (double)n,
           ed > 0 ? ed / (e * 4.0) : 0.0,
           sqrt(e / n) > 0 ? peak / sqrt(e / n) : 0.0);
}

int main(int argc, char **argv)
{
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    for (i = 1; i < argc; i++) {
        printf("%s\n", argv[i]);
        measure("libsidplayfp", argv[i], HOST_CORE_LSFP);
        measure("WebSid", argv[i], HOST_CORE_WEBSID);
    }
    return 0;
}
