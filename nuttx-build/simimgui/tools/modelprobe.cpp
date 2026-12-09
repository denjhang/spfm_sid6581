/* modelprobe.cpp - 打印"文件头声明的模型"和"实际选中的模型"
 *
 * 只调公开 API，不跑 play()、不生成样本、不写 wav。
 */
#include <stdio.h>
#include <string.h>

#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/builders/residfp.h>

static const char *name(SidTuneInfo::model_t m)
{
    switch (m) {
    case SidTuneInfo::SIDMODEL_6581:    return "6581";
    case SidTuneInfo::SIDMODEL_8580:    return "8580";
    case SidTuneInfo::SIDMODEL_ANY:     return "ANY";
    default:                            return "UNKNOWN";
    }
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "";
    int model = (argc > 2) ? atoi(argv[2]) : -1;

    if (!path[0]) { fprintf(stderr, "usage: %s song.sid [-1|0|1]\n", argv[0]); return 2; }

    SidTune tune(path);
    if (!tune.getStatus()) { printf("load: %s\n", tune.statusString()); return 1; }
    tune.selectSong(1);

    printf("file header model : %s\n", name(tune.getInfo()->sidModel(0)));

    ReSIDfpBuilder builder("residfp");

    sidplayfp player;
    SidConfig cfg;
    cfg.frequency       = 44100;
    cfg.samplingMethod  = SidConfig::INTERPOLATE;
    cfg.sidEmulation    = &builder;
    if (model < 0) {
        cfg.defaultSidModel = SidConfig::MOS6581;
        cfg.forceSidModel   = false;
    } else {
        cfg.defaultSidModel = model ? SidConfig::MOS8580 : SidConfig::MOS6581;
        cfg.forceSidModel   = true;
    }
    cfg.powerOnDelay    = SidConfig::MAX_POWER_ON_DELAY;

    if (!player.config(cfg)) { printf("config: %s\n", player.error()); return 1; }
    if (!player.load(&tune)) { printf("load: %s\n", player.error()); return 1; }

    printf("selected model    : %s   (mode=%d)\n",
           name(player.info().sidModel(0)), model);
    return 0;
}
