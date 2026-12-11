/* digiprobe.cpp - 静默：用 WebSid 打开一首，报它检测到的 digi 类型与速率
 *
 * 不开声卡、不开窗口。用来判断"这首到底属于哪一类 digi"，从而决定 AUTO
 * 该不该把它交给 WebSid（libsidplayfp/reSIDfp 不做 FM/PWM digi 重建，
 * 这类曲子在它那里会退化成噪声）。
 */
#include <stdio.h>
#include <string.h>

#include "host_websid_engine.h"

extern "C" {
#include "sid.h"
}
extern "C" uint8_t getDigiType(void);
extern "C" const char *getDigiTypeDesc(void);
extern "C" uint16_t getDigiRate(void);

int main(int argc, char **argv)
{
    static short buf[4096 * 2];
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    for (i = 1; i < argc; i++) {
        char err[256] = { 0 };
        int sec, t;
        double eL = 0, eR = 0;

        if (ws_engine_open(argv[i], 0, 44100, -1, err, sizeof err) != 0) {
            printf("%-46s OPEN FAIL %s\n", argv[i], err);
            continue;
        }

        printf("%s\n", argv[i]);
        for (sec = 0; sec < 6; sec++) {
            for (int r = 0; r < 50; r++) {
                size_t n = ws_engine_fill_stereo(buf, 4096), k;

                if (n == 0) break;
                for (k = 0; k < n; k++) {
                    eL += (double)buf[k * 2] * buf[k * 2];
                    eR += (double)buf[k * 2 + 1] * buf[k * 2 + 1];
                }
            }
            t = (int)getDigiType();
            printf("  t=%ds  digi=%d (%s) rate=%u Hz  E=%.3e\n",
                   sec + 1, t, getDigiTypeDesc(), (unsigned)getDigiRate(),
                   (eL + eR) / 2.0);
        }
        ws_engine_close();
    }
    return 0;
}
