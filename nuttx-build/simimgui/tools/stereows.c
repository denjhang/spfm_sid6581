/* stereows.c - WebSid 核心的立体声输出是不是也被宿主抹掉了
 *
 * 静默：不开声卡、不开窗口。对每首 v4E 文件跑 ws_engine_fill_stereo()
 * 和 ws_engine_fill()，比左右能量和下混一致性。
 */
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "host_websid_engine.h"

#define BLK 4096

static short st[BLK * 2];
static short mo[BLK];

int main(int argc, char **argv)
{
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    for (i = 1; i < argc; i++) {
        char err[256] = { 0 };
        double eL = 0, eR = 0, eLR = 0;
        long long frames = 0, mism = 0, nmono = 0;
        int sec, r, ch;
        const char *nm;

        if (ws_engine_open(argv[i], 0, 44100, -1, err, sizeof err) != 0) {
            printf("%-42s OPEN FAIL %s\n", argv[i], err);
            continue;
        }
        ch = ws_engine_sid_chips();

        for (sec = 0; sec < 1; sec++) {
            for (r = 0; r < 50; r++) {
                size_t n = ws_engine_fill_stereo(st, BLK), k;

                if (n == 0) break;
                for (k = 0; k < n; k++) {
                    double l = st[k * 2], rr = st[k * 2 + 1];

                    eL += l * l;
                    eR += rr * rr;
                    eLR += l * rr;
                }
                frames += (long long)n;
            }
        }
        ws_engine_close();

        if (ws_engine_open(argv[i], 0, 44100, -1, err, sizeof err) == 0) {
            for (sec = 0; sec < 1; sec++) {
                for (r = 0; r < 50; r++) {
                    size_t n = ws_engine_fill(mo, BLK), k;

                    if (n == 0) break;
                    nmono += (long long)n;
                    (void)k;
                }
            }
            ws_engine_close();
        }

        nm = strrchr(argv[i], 92);
        {
            const char *b = strrchr(argv[i], 92);

            if (b && (!nm || b > nm)) nm = b;
        }
        nm = nm ? nm + 1 : argv[i];

        printf("%-38s chips=%d frames=%6lld  E_L=%.3e E_R=%.3e R/L=%.4f corr=%.4f mono=%lld  %s\n",
               nm, ch, frames, eL, eR, eL > 0 ? sqrt(eR / eL) : 0.0,
               (eL > 0 && eR > 0) ? eLR / sqrt(eL * eR) : 0.0, nmono,
               (eL + eR < 1.0) ? "SILENT" :
               ((fabs(eL - eR) / (eL > eR ? eL : eR)) < 0.01 ? "L==R" : "SEPARATED"));
        (void)mism;
    }
    return 0;
}
