/* host_sidengine.cpp - 模拟器的播放引擎：原版 libsidplayfp，只用公开 API
 *
 * ## 播放就是原版，一个字没改
 *
 *     config(cfg) -> load(tune) -> initMixer(true)
 *     loop { int n = play(CYCLES); mix(buffer, n); }
 *
 * 和 libsidplayfp 自带的 test/demo.cpp、本项目的 tools/lsfpref.cpp 完全一样。
 * 时序上没有 Sleep、没有 deadline、没有队列水位：声卡要多少样本就生成多少，
 * 速度由声卡时钟决定。
 *
 * ## 寄存器：也用原版的公开接口
 *
 * 屏幕要画钢琴 / $D418 音量条，需要 $D400..$D41F 的当前值。
 * libsidplayfp 对这个需求本来就有专门的公开 API：
 *
 *     bool sidplayfp::getSidStatus(unsigned sidNum, uint8_t regs[32])
 *
 * 文档原话是 "an array that will be filled with the last values written to
 * the chip"。每轮 play() 之后取一次（~5 ms 一轮，200 Hz 采样），比屏幕
 * 刷新快一个数量级，钢琴和音量条不会漏。
 *
 * 之所以不用"继承 sidemu 记 write()"那条路：reSIDfpEmu 在 3.1.2 里是
 * `final`，要继承就得自己再养一个 reSIDfp 实例 —— 那才是缝合。公开 API
 * 就是原版给的答案。
 */
#include <stdio.h>
#include <string.h>

#include <memory>
#include <vector>

#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/builders/residfp.h>

#include "host_sidengine.h"
#include "host_sidstate.h"
#include "mirror_shm.h"       /* MSHM_SID_CHIPS */

namespace {

struct Engine
{
    std::unique_ptr<sidplayfp>      player;
    std::unique_ptr<SidTune>        tune;
    std::unique_ptr<ReSIDfpBuilder> builder;

    /* play() 一次产出的样本可能比调用方要的多，剩下的留在这里；
     * 丢掉一个样本等于把整首曲子往前挪。和 demo/lsfpref 一样。 */
    std::vector<short> pending;
    size_t             pend_pos;
    std::vector<short> work;

    unsigned  cycles;      /* 每轮跑的 6502 周期数，和 demo 的 5000 一致 */
    int       rate;
    int       ended;
    int       pal;
    double    frame_ms;
    long long frames;      /* 已交给声卡的样本数 = 播放位置 */

    Engine()
        : pend_pos(0), cycles(5000), rate(44100), ended(0), pal(1),
          frame_ms(19.96), frames(0) {}
};

Engine *g;

/* 原版公开接口：$D400..$D41F 的最后写入值。屏幕只看 0x00..0x18。
 *
 * **每块芯片都要取。** 多芯片曲子（PSID v3/v4 的 2SID/3SID）里
 * installedSIDs() 会是 2 或 3，只取 0 号的话钢琴上看不到第 2、3 块的
 * 音高。getSidStatus(i, ...) 对超出的 i 返回 false，就是天然的边界。 */
void publish_regs(Engine *e)
{
    uint8_t regs[32];
    unsigned n = e->player->installedSIDs();
    unsigned i;
    int      r;

    if (n == 0) return;
    if (n > MSHM_SID_CHIPS) n = MSHM_SID_CHIPS;

    for (i = 0; i < n; i++) {
        memset(regs, 0, sizeof regs);
        if (!e->player->getSidStatus(i, regs)) continue;

        for (r = 0; r < 32; r++)
            host_sidstate_write_chip((int)i, (uint8_t)r, regs[r]);
    }
}

} /* namespace */

extern "C" int host_engine_open(const char *path, int subsong, int rate,
                                int model, char *err, size_t errlen)
{
    host_engine_close();

    if (err && errlen) err[0] = 0;

    Engine *e = new (std::nothrow) Engine();
    if (!e) {
        if (err && errlen) snprintf(err, errlen, "out of memory");
        return -1;
    }

    e->rate = rate > 0 ? rate : 44100;
    e->player.reset(new (std::nothrow) sidplayfp());
    e->builder.reset(new (std::nothrow) ReSIDfpBuilder("residfp"));
    e->tune.reset(new (std::nothrow) SidTune(path));
    if (!e->player || !e->builder || !e->tune) {
        if (err && errlen) snprintf(err, errlen, "out of memory");
        delete e;
        return -1;
    }

    if (!e->tune->getStatus()) {
        if (err && errlen) snprintf(err, errlen, "%s", e->tune->statusString());
        delete e;
        return -1;
    }

    /* 0 = 文件自己的默认子曲。这一步不能省，跳过会让开头几个样本不同。 */
    e->tune->selectSong(subsong < 0 ? 0u : (unsigned)subsong + 1u);

    SidConfig cfg;
    cfg.frequency       = (uint_least32_t)e->rate;
    cfg.samplingMethod  = SidConfig::INTERPOLATE;
    cfg.sidEmulation    = e->builder.get();
    /* model: -1 = 跟随文件头；0 = 强制 MOS6581；1 = 强制 MOS8580。
     *
     * 跟随时**把文件头声明的模型真的读出来传下去**，不要写死 6581 再
     * 指望 forceSidModel=false 让库自己覆盖 —— 那种写法看着像"传了
     * 6581"，文件头是 UNKNOWN/ANY 时还会静默退回 6581。
     *
     * HVSC 61157 首里 25542 首声明 8580、725 首两者皆可、10316 首没写，
     * 所以这条默认路径决定了六成以上曲子的音色。 */
    {
        int hdr = -1;                       /* 文件头声明 */

        switch (e->tune->getInfo()->sidModel(0)) {
        case SidTuneInfo::SIDMODEL_6581: hdr = 0; break;
        case SidTuneInfo::SIDMODEL_8580: hdr = 1; break;
        default:                         hdr = -1; break;
        }

        if (model >= 0) {
            cfg.defaultSidModel = model ? SidConfig::MOS8580 : SidConfig::MOS6581;
            cfg.forceSidModel   = true;     /* 用户强制，忽略文件头 */
        } else {
            /* 跟随：文件头写什么就是什么；没写才用 6581 兜底
             * （6581 是 C64 原装机型，也是库里剩下的多数）。 */
            cfg.defaultSidModel = (hdr == 1) ? SidConfig::MOS8580
                                             : SidConfig::MOS6581;
            cfg.forceSidModel   = false;
        }
    }
    /* 超过 MAX 的 power-on delay 来自时间种子，会让同一首曲子每次相位不同。
     * 钉死，保证可复现（lsfpref 也这么做）。 */
    cfg.powerOnDelay    = SidConfig::MAX_POWER_ON_DELAY;

    if (!e->player->config(cfg)) {
        if (err && errlen) snprintf(err, errlen, "%s", e->player->error());
        delete e;
        return -1;
    }
    if (!e->player->load(e->tune.get())) {
        if (err && errlen) snprintf(err, errlen, "%s", e->player->error());
        delete e;
        return -1;
    }

    e->player->initMixer(true);     /* 立体声，和 demo / lsfpref 一样 */

    int buf = e->player->getBufSize(e->cycles);
    if (buf <= 0) buf = e->rate / 100 * 2;
    e->work.assign((size_t)buf, 0);

    {
        const SidTuneInfo *ti = e->tune->getInfo();
        SidTuneInfo::clock_t cs = ti->clockSpeed();
        e->pal = (cs == SidTuneInfo::CLOCK_NTSC) ? 0 : 1;
        e->frame_ms = e->pal ? 1000.0 / 50.125 : 1000.0 / 60.0;
    }

    g = e;
    publish_regs(e);        /* init 阶段写进去的音量/门控，开机第一屏就该看到 */

    return 0;
}

extern "C" void host_engine_close(void)
{
    delete g;
    g = NULL;
}

extern "C" size_t host_engine_fill(short *buf, size_t frames)
{
    if (!g || !buf || frames == 0) return 0;

    size_t done = 0;

    while (done < frames && g->pend_pos < g->pending.size())
        buf[done++] = g->pending[g->pend_pos++];

    if (g->pend_pos >= g->pending.size()) {
        g->pending.clear();
        g->pend_pos = 0;
    }

    while (done < frames && !g->ended) {
        int res = g->player->play(g->cycles);
        if (res < 0) {
            g->ended = 1;
            break;
        }
        if (res == 0) continue;

        unsigned mixed = g->player->mix(g->work.data(), (unsigned)res);
        unsigned got   = mixed / 2;         /* 交织立体声 -> 单声道 */
        if (got == 0) continue;

        size_t i = 0;
        for (; i < got && done < frames; i++)
            buf[done++] = g->work[i * 2];

        if (i < got) {
            g->pending.resize(got - i);
            for (size_t k = i; k < got; k++)
                g->pending[k - i] = g->work[k * 2];
            g->pend_pos = 0;
        }

        g->frames += (long long)got;
        publish_regs(g);
    }

    return done;
}

extern "C" double host_engine_elapsed(void)
{
    if (!g || g->rate <= 0) return 0.0;
    /* 已送去声卡的样本数 / 采样率 = 播放位置本身。 */
    return (double)g->frames / (double)g->rate;
}

/* 实际选中的 SID 模型：0 = 6581，1 = 8580，-1 = 说不清。
 * 取 libsidplayfp 自己的 info()，不是我们传进去的参数 —— 这样"文件头
 * 声明的模型到底有没有被采纳"是可以直接读出来的，不用靠听。 */
/* 本曲用了几块 SID（libsidplayfp 的 installedSIDs()）。 */
extern "C" int host_engine_sid_chips(void)
{
    if (!g || !g->player) return 0;

    return (int)g->player->installedSIDs();
}

/* 第 chip 块芯片**实际选中**的模型：0 = 6581，1 = 8580，-1 = 未知。 */
extern "C" int host_engine_chip_model(int chip)
{
    if (!g || !g->player || chip < 0) return -1;

    switch (g->player->info().sidModel((unsigned)chip)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

/* 第 chip 块芯片在**文件头**里声明的模型（-1 = 没写/两者皆可）。 */
extern "C" int host_engine_chip_header_model(int chip)
{
    if (!g || !g->tune || chip < 0) return -1;

    switch (g->tune->getInfo()->sidModel((unsigned)chip)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" int host_engine_model(void)
{
    if (!g || !g->player) return -1;

    switch (g->player->info().sidModel(0)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" int host_engine_header_model(void)
{
    if (!g || !g->tune) return -1;

    switch (g->tune->getInfo()->sidModel(0)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" const char *host_engine_md5(void)
{
    static char md5[SidTune::MD5_LENGTH + 1];

    if (!g || !g->tune) return "";
    /* Songlengths.md5 用的是 **新** 方法（全文件内容，
     * HVSC#68 起）。旧方法 createMD5() 得到的哈希
     * 在数据库里查不到（实测 Robots.sid：
     * old=29f33fce... new=cfa8a19d... 只有 new 能命中）。 */
    if (!g->tune->createMD5New(md5)) return "";
    return md5;
}

extern "C" int host_engine_ended(void)  { return g ? g->ended : 1; }
extern "C" int host_engine_pal(void)    { return g ? g->pal : 1; }
extern "C" double host_engine_frame_ms(void) { return g ? g->frame_ms : 19.96; }
