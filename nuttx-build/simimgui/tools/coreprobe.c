/* coreprobe.c - 验证两个音频核心各自能开哪些格式，全程静默
 *
 * 不打开声卡、不写 wav。三件事：
 *   1. AUTO 在 v4E 上是否真的落到 WebSid
 *   2. 强制 libsidplayfp / 强制 WebSid 各自能不能开
 *   3. 打开后有没有真的在写寄存器（不是"open 成功但静音"）
 */
#include <stdio.h>
#include <string.h>

#include "host_engine.h"
#include "host_player.h"
#include "host_sidstate.h"
#include "mirror_shm.h"

static int regs_nonzero(void)
{
    const struct mshm_s *shm = host_sidstate_get();
    int c, r;

    for (c = 0; c < MSHM_SID_CHIPS; c++)
        for (r = 0; r < 32; r++)
            if (shm->sid_reg[c][r]) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    static short buf[4096];
    static const int cores[3] = { HOST_CORE_AUTO, HOST_CORE_LSFP, HOST_CORE_WEBSID };
    static const char *names[3] = { "auto", "lsfp", "web " };
    int i, k;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    host_sidstate_init();

    for (i = 1; i < argc; i++) {
        printf("%s\n", argv[i]);
        for (k = 0; k < 3; k++) {
            char err[256] = { 0 };
            int  act;
            long long total = 0;
            int  alive = 0;

            host_engine_set_core(cores[k]);

            if (host_engine_open(argv[i], 0, 44100, -1, err, sizeof err) != 0) {
                printf("  %s: open FAIL  %s\n", names[k], err);
                continue;
            }

            act = host_engine_active_core();
            {
                int j;

                for (j = 0; j < 80; j++) {
                    host_sidstate_clear_regs();
                    total += (long long)host_engine_fill(buf, 4096);
                    if (regs_nonzero()) alive = 1;
                }
            }

            printf("  %s: active=%-5s chips=%2d model=%d pal=%d frames=%lld regs=%d\n",
                   names[k],
                   act == HOST_CORE_LSFP ? "lsfp" : act == HOST_CORE_WEBSID ? "web" : "none",
                   host_engine_sid_chips(), host_engine_model(), host_engine_pal(),
                   total, alive);

            host_engine_close();
        }
    }
    return 0;
}
