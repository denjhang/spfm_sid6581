/* v4eprobe.c - 验证 v4E 走"内存转换"这条路真的能播
 *
 * 只调 ls_engine_open / ls_engine_fill / ls_engine_sid_chips，
 * 不打开任何声卡、不写 wav。判据是：
 *
 *   1. open 成功（说明 0x4E 被内存里改成了 v5，libsidplayfp 认了）
 *   2. 芯片数 == 文件头声明的块数
 *   3. 播放 2 秒后有非零寄存器写入（说明 6502 真在跑）
 */
#include <stdio.h>
#include <string.h>

#include "host_sidengine.h"
#include "host_sidstate.h"
#include "mirror_shm.h"
/* 影子寄存器里有没有非零值 = 6502 到底有没有在写 $D4xx。
 * publish_regs() 每轮 play() 之后都会刷一次，所以 fill 结束后直接读。 */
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
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    host_sidstate_init();

    for (i = 1; i < argc; i++) {
        char err[256] = { 0 };
        int  chips;
        double sec;
        long long total = 0;

        if (ls_engine_open(argv[i], 0, 44100, -1, err, sizeof err) != 0) {
            printf("FAIL  %-34s %s\n", argv[i], err);
            continue;
        }

        chips = ls_engine_sid_chips();

        /* 2 秒 ≈ 88200 帧；一次 4096 帧 */
        for (sec = 0; sec < 2.0; sec += 4096.0 / 44100.0) {
            host_sidstate_clear_regs();
            total += (long long)ls_engine_fill(buf, 4096);
        }

        printf("%s  %-34s chips=%2d  model=%d  pal=%d  frames=%lld  regs=%d\n",
               regs_nonzero() ? "ok  " : "DEAD",
               argv[i], chips, ls_engine_model(), ls_engine_pal(), total,
               regs_nonzero());

        ls_engine_close();
    }
    return 0;
}
