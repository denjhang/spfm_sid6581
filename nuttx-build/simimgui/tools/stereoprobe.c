/* stereoprobe.c - 多芯片曲目的立体声/声像到底有没有生效
 *
 * 不开声卡、不开窗口。对每首曲子：
 *   1. 打印文件头声明的 panning（libsidplayfp 的 SidTuneInfo）
 *   2. 渲染 N 秒**立体声**原始样本，分别统计左右能量
 *   3. 报 L/R 能量比和相关系数 —— 左右完全一样就说明声像没生效
 *
 * 用 ls_engine_open_* 的 raw 接口（如果我们没有，就直接借用 ls_engine_fill
 * 之前先临时把 downmix 关掉 —— 这里不依赖那个开关，直接调用 sidplayfp）。
 */
#include <stdio.h>
#include <string.h>
#include <math.h>

#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/builders/residfp.h>

int main(int argc, char **argv)
{
    int i;

    if (argc < 2) { fprintf(stderr, "usage: %s file.sid ...\n", argv[0]); return 2; }

    for (i = 1; i < argc; i++) {
        SidTune tune(argv[i]);
        if (!tune.getStatus()) {
            printf("%-50s LOAD FAIL: %s\n", argv[i], tune.statusString());
            continue;
        }
        tune.selectSong(1);

        const SidTuneInfo *ti = tune.getInfo();
        unsigned n = tune.getInfo()->songs() > 0 ? 1 : 1;

        printf("=== %s\n", argv[i]);
        printf("    name='%s'  songs=%u  sids=%u\n",
               ti->infoString(0), (unsigned)ti->songs(),
               (unsigned)tune.getInfo()->sidChips());
        printf("    panning: has=%d layout=%d mode=%d\n",
               (int)ti->hasPanning(), (int)ti->panLayout(), (int)ti->panMode());
        for (unsigned k = 0; k < ti->sidChips(); k++)
            printf("      sid[%u] pan=%d\n", k, (int)ti->sidPanning(k));

        ReSIDfpBuilder builder("residfp");

        SidConfig cfg;
        cfg.frequency       = 44100;
        cfg.samplingMethod  = SidConfig::INTERPOLATE;
        cfg.sidEmulation    = &builder;
        cfg.defaultSidModel = SidConfig::MOS6581;
        cfg.forceSidModel   = false;
        cfg.powerOnDelay    = SidConfig::MAX_POWER_ON_DELAY;

        sidplayfp player;
        if (!player.config(cfg)) { printf("    config: %s\n", player.error()); continue; }
        if (!player.load(&tune)) { printf("    load: %s\n", player.error()); continue; }
        player.initMixer(true);            /* 立体声 */

        int cycles = (int)(cfg.frequency / 50);
        int buf = player.getBufSize(cycles);
        short *work = (short *)malloc(sizeof(short) * (size_t)buf * 2);

        double eL = 0, eR = 0, eLR = 0;
        long   nS = 0;
        int    frames = 44100 * 4;         /* 4 s */

        while (nS < frames) {
            int res = player.play(cycles);
            if (res <= 0) continue;
            unsigned mixed = player.mix(work, (unsigned)res);
            unsigned got = mixed / 2;

            for (unsigned k = 0; k < got; k++) {
                double l = work[k * 2], r = work[k * 2 + 1];
                eL += l * l; eR += r * r; eLR += l * r;
            }
            nS += got;
        }

        printf("    installedSIDs=%u\n", (unsigned)player.installedSIDs());

        /* 逐芯片 solo：只留第 m 块，其余 mute，看它落在哪一边。
         * 这是唯一能读出声像矩阵的办法 —— 整首的 L/R 比会被曲子本身
         * 的编曲掩盖（3SID 的 C2 更响，L+R 照样相等）。 */
        for (unsigned m = 0; m < player.installedSIDs(); m++) {
            SidTune tune2(argv[i]);
            tune2.selectSong(1);

            ReSIDfpBuilder b2("residfp");
            SidConfig c2 = cfg;
            c2.sidEmulation = &b2;

            sidplayfp p2;
            if (!p2.config(c2) || !p2.load(&tune2)) continue;

            for (unsigned k = 0; k < player.installedSIDs(); k++)
                if (k != m) { p2.mute(k, 0, true); p2.mute(k, 1, true); p2.mute(k, 2, true); }

            p2.initMixer(true);

            int bsz2 = p2.getBufSize(cycles);
            short *w2 = (short *)malloc(sizeof(short) * (size_t)bsz2 * 2);
            double sL = 0, sR = 0;
            long   nn = 0;

            while (nn < 44100) {
                int rr = p2.play(cycles);
                if (rr <= 0) continue;
                unsigned mx = p2.mix(w2, (unsigned)rr), g2 = mx / 2;

                for (unsigned q = 0; q < g2; q++) {
                    sL += (double)w2[q * 2] * w2[q * 2];
                    sR += (double)w2[q * 2 + 1] * w2[q * 2 + 1];
                }
                nn += g2;
            }

            printf("      solo chip[%u]  L=%.3e R=%.3e  %s\n", m, sL, sR,
                   (sL < 1e-6 && sR < 1e-6) ? "SILENT" :
                   (sL < 1e-6) ? "RIGHT only" :
                   (sR < 1e-6) ? "LEFT only" :
                   (fabs(sL - sR) < 1e-3) ? "CENTER (L==R)" : "weighted");
            free(w2);
        }

        printf("    E_L=%.0f  E_R=%.0f  ratio(R/L)=%.3f  corr=%.4f\n",
               eL, eR, eL > 0 ? eR / eL : 0.0,
               (eL > 0 && eR > 0) ? eLR / sqrt(eL * eR) : 0.0);
        printf("    -> %s\n",
               (fabs(eL - eR) < 1e-6) ? "左右完全相同（声像没生效 / 单芯片）"
                                     : "左右不同（声像生效）");
        free(work);
    }
    return 0;
}
