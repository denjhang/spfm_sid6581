/* host_sidengine.cpp - PC EMU 用 libsidplayfp 的音频 API。
 * Hardware 改用 CaptureBuilder 记录单 SID 写入，由板端 DMA 的空位驱动生成。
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
#include <stdlib.h>
#include <string.h>

#include <memory>
#include <atomic>
#include "sid_capture.hpp"
#include <vector>

#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidInfo.h>
#include <sidplayfp/builders/residfp.h>

#include "host_sidengine.h"
#include "host_sidstate.h"
#include "host_v4e.h"         /* PSID v4E（0x4E）-> v5，只在内存里 */
#include "mirror_shm.h"       /* MSHM_SID_CHIPS */

namespace {

/* 读整个文件。v4E 要在内存里改写，不能走 SidTune(path) 直接开。 */
bool slurp(const char *path, std::vector<uint8_t> &out)
{
    FILE *f = fopen(path, "rb");

    if (!f) return false;

    out.clear();
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }

    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return false; }
    rewind(f);

    out.resize((size_t)sz);
    size_t got = fread(out.data(), 1, (size_t)sz, f);
    fclose(f);

    if (got != (size_t)sz) return false;
    return true;
}

struct Engine
{
    capture_t cap{};
    size_t index = 0;
    long long generated = 0, cursor = 0;
    bool first = true;
    std::unique_ptr<sidbuilder>     builder;
    std::unique_ptr<SidTune>        tune;
    std::unique_ptr<sidplayfp>      player;
    ~Engine() { player.reset(); builder.reset(); free(cap.ev); free(cap.cyc); }

    /* play() 一次产出的样本可能比调用方要的多，剩下的留在这里；
     * 丢掉一个样本等于把整首曲子往前挪。和 demo/lsfpref 一样。
     *
     * **按交织立体声存**（L,R,L,R…）。以前这里存的是已经下混好的单声道，
     * 于是不管 core 算出多漂亮的声像，出了 ls_engine_fill() 就只剩一条
     * 声道 —— 用户 2026-12-11 报的"3SID/4SID 听不出左右"有一半是这个
     * 造成的。单声道接口 ls_engine_fill() 仍然从这个缓冲里下混，行为不变。 */
    std::vector<short> pending;
    size_t             pend_pos;   /* 单位是 short（交织样本），不是帧 */
    std::vector<short> work;       /* play() 一次产出的交织立体声 */

    unsigned  cycles;      /* 每轮跑的 6502 周期数，和 demo 的 5000 一致 */
    int       rate;
    std::atomic<int> ended;
    int       pal;
    int       downmix;     /* 多芯片时把 L/R 平均成单声道，见 open 里的说明 */
    double    frame_ms;
    std::atomic<long long> frames;

    Engine()
        : pend_pos(0), cycles(5000), rate(44100), ended(0), pal(1), downmix(0),
          frame_ms(19.96), frames(0) {}
};

Engine *g;
bool hardware;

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

extern "C" void ls_engine_output(int hw) { hardware = hw != 0; }
extern "C" int ls_engine_hardware(void) { return hardware; }

extern "C" int ls_engine_open(const char *path, int subsong, int rate,
                                int model, char *err, size_t errlen)
{
    ls_engine_close();

    if (err && errlen) err[0] = 0;

    Engine *e = new (std::nothrow) Engine();
    if (!e) {
        if (err && errlen) snprintf(err, errlen, "out of memory");
        return -1;
    }

    e->rate = rate > 0 ? rate : 44100;
    e->player.reset(new (std::nothrow) sidplayfp());
    if (hardware) e->builder.reset(new (std::nothrow) CaptureBuilder(&e->cap));
    else e->builder.reset(new (std::nothrow) ReSIDfpBuilder("residfp"));
    if (!e->player || !e->builder) {
        if (err && errlen) snprintf(err, errlen, "out of memory");
        delete e;
        return -1;
    }

    /* PSID/RSID v4E（0x4E）是 WebSid 的扩展格式，libsidplayfp 只认 1..5。
     * 在内存里改写成 v5 再交给它 —— 盘上文件一个字节都不动。
     * 普通文件仍然走原来的 SidTune(path)，路径/错误串完全不变。 */
    {
        std::vector<uint8_t> raw;

        if (slurp(path, raw) && host_v4e_is(raw.data(), raw.size())) {
            uint8_t *v5 = NULL;
            size_t   v5len = 0;

            if (host_v4e_to_v5(raw.data(), raw.size(), &v5, &v5len,
                               err, errlen) != 0) {
                delete e;
                return -1;
            }

            e->tune.reset(new (std::nothrow) SidTune(v5, (uint_least32_t)v5len));
            free(v5);          /* SidTune 自己留了一份拷贝 */
        } else {
            e->tune.reset(new (std::nothrow) SidTune(path));
        }
    }

    if (!e->tune) {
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
    if (hardware && e->tune->getInfo()->sidChips() != 1) {
        if (err && errlen) snprintf(err, errlen, "Hardware requires 1 SID");
        delete e;
        return -1;
    }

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

    if (!hardware) e->player->initMixer(true);

    /* 混回单声道时怎么取。
     *
     * 单芯片：SimpleMixer 走 stereo_OneChip，左右是**同一个**函数，
     *   取左 = 取右，所以保持原样（和 lsfpref 逐字节一致）。
     *
     * 多芯片：libsidplayfp 会按声像把芯片分到左右。实测
     *   `_SID Happens/Quad_Core_4SID.sid`（原生 v5，panning 左右交替）
     *   右声道能量是左的 **66 倍** —— 只取左等于只听到最轻的那一块芯片。
     *   2SID/3SID 的固定矩阵也一样（左 = C1 + 0.5*C2，右 = 0.5*C1 + C2）。
     *   所以多芯片时取 (L+R)/2。
     */
    e->downmix = (e->player->installedSIDs() > 1) ? 1 : 0;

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

    /* 核心 A 不做 digi 分类 —— 它对 FM/PWM 那两类根本没有实现，
     * 报个"未知"比报错的类型诚实。屏幕那一行也就不写 digi 段。 */
    host_sidstate_set_digi(-1, 0);

    return 0;
}

extern "C" void ls_engine_close(void)
{
    delete g;
    g = NULL;
}

// One word per write. Delay counts falling PHI2 edges before the address.
// reg+1 == 0 is a delay without a write. Preserve order even when adjacent
// writes are closer than the slot's 18-cycle minimum, then catch up on gaps.
extern "C" int ls_engine_packet(unsigned char *dst, int capacity, int *command)
{
    Engine *e = g;
    if (!hardware || !e || e->ended || capacity < 4) return 0;
    *command = e->first ? (e->pal ? 1 : 2) : 3;
    e->first = false;
    const int hz = e->pal ? 985248 : 1022730;
    const long long end = e->cursor + hz / 5;
    int n = 0;
    while (n + 4 <= capacity && e->cursor < end) {
        auto &c = e->cap;
        while (e->index == c.n && e->generated < end) {
            c.n = e->index = 0;
            if (e->player->play(5000) < 0 || c.oom) {
                e->ended = 1;
                return 0;
            }
            e->generated += 5000;
        }
        long long target = e->index < c.n ? (long long)c.cyc[e->index] : end;
        bool write = e->index < c.n && target <= end && target - e->cursor < 65536;
        if (target > end) target = end;
        int delay = (int)std::min(65535LL, std::max(0LL, target - e->cursor));
        dst[n++] = (unsigned char)delay;
        dst[n++] = (unsigned char)(delay >> 8);
        dst[n++] = write ? c.ev[e->index].reg + 1 : 0;
        dst[n++] = write ? c.ev[e->index].val : 0;
        if (write) {
            auto &ev = c.ev[e->index++];
            host_sidstate_write_chip(0, ev.reg, ev.val);
        }
        e->cursor += delay + (write ? 18 : 1);
    }
    e->frames = e->cursor * e->rate / hz;
    return n;
}

/* 跑一轮 play()+mix()，把产出的**交织立体声**放进 pending[0..] 并重置
 * 读位置。曲子跑完（或 play 报错）就不动 pending，让调用方看到空块。 */
static void gen_block(Engine *e)
{
    while (!e->ended) {
        int res = e->player->play(e->cycles);
        if (res < 0) {
            e->ended = 1;
            return;
        }
        if (res == 0) continue;

        unsigned mixed = e->player->mix(e->work.data(), (unsigned)res);
        unsigned got   = mixed / 2;         /* 交织立体声 -> 帧 */
        if (got == 0) continue;

        e->pending.assign(e->work.begin(), e->work.begin() + mixed);
        e->pend_pos = 0;

        e->frames += (long long)got;
        publish_regs(e);
        return;
    }
}

extern "C" size_t ls_engine_fill(short *buf, size_t frames)
{
    if (!g || !buf || frames == 0) return 0;

    size_t done = 0;

    while (done < frames) {
        if (g->pend_pos >= g->pending.size()) gen_block(g);
        if (g->pend_pos >= g->pending.size()) break;      /* 结束 */

        size_t avail = (g->pending.size() - g->pend_pos) / 2;
        size_t n     = frames - done;
        if (n > avail) n = avail;

        const short *src = g->pending.data() + g->pend_pos;

        if (g->downmix) {
            size_t i;

            for (i = 0; i < n; i++)
                buf[done + i] = (short)(((int)src[i * 2] + (int)src[i * 2 + 1] + 1) / 2);
        } else {
            size_t i;

            for (i = 0; i < n; i++)
                buf[done + i] = src[i * 2];
        }

        g->pend_pos += n * 2;
        done += n;
    }

    return done;
}

/* 立体声版本：返回**帧数**，写入 2*frames 个 short（L,R 交织）。
 *
 * core 本来就按 2SID/3SID 固定矩阵或 v5 panning 把芯片分到左右，这里
 * 一个字节都不改地交给声卡。用户 2026-12-11 说"听不到 LR 分离"，
 * 根因是宿主层（这里是 AUD_CH=1 的下混），不是仿真核心。 */
extern "C" size_t ls_engine_fill_stereo(short *buf, size_t frames)
{
    if (!g || !buf || frames == 0) return 0;

    size_t done = 0;

    while (done < frames) {
        if (g->pend_pos >= g->pending.size()) gen_block(g);
        if (g->pend_pos >= g->pending.size()) break;

        size_t avail = (g->pending.size() - g->pend_pos) / 2;
        size_t n     = frames - done;
        if (n > avail) n = avail;

        memcpy(buf + done * 2, g->pending.data() + g->pend_pos,
               n * 2 * sizeof(short));

        g->pend_pos += n * 2;
        done += n;
    }

    return done;
}

extern "C" double ls_engine_elapsed(void)
{
    if (!g || g->rate <= 0) return 0.0;
    /* 已送去声卡的样本数 / 采样率 = 播放位置本身。 */
    return (double)g->frames / (double)g->rate;
}

/* 实际选中的 SID 模型：0 = 6581，1 = 8580，-1 = 说不清。
 * 取 libsidplayfp 自己的 info()，不是我们传进去的参数 —— 这样"文件头
 * 声明的模型到底有没有被采纳"是可以直接读出来的，不用靠听。 */
/* 本曲用了几块 SID（libsidplayfp 的 installedSIDs()）。 */
extern "C" int ls_engine_sid_chips(void)
{
    if (!g || !g->player) return 0;

    return (int)g->player->installedSIDs();
}

/* 第 chip 块芯片**实际选中**的模型：0 = 6581，1 = 8580，-1 = 未知。 */
extern "C" int ls_engine_chip_model(int chip)
{
    if (!g || !g->player || chip < 0) return -1;

    switch (g->player->info().sidModel((unsigned)chip)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

/* 第 chip 块芯片在**文件头**里声明的模型（-1 = 没写/两者皆可）。 */
extern "C" int ls_engine_chip_header_model(int chip)
{
    if (!g || !g->tune || chip < 0) return -1;

    switch (g->tune->getInfo()->sidModel((unsigned)chip)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" int ls_engine_model(void)
{
    if (!g || !g->player) return -1;

    switch (g->player->info().sidModel(0)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" int ls_engine_header_model(void)
{
    if (!g || !g->tune) return -1;

    switch (g->tune->getInfo()->sidModel(0)) {
    case SidTuneInfo::SIDMODEL_6581: return 0;
    case SidTuneInfo::SIDMODEL_8580: return 1;
    default:                         return -1;
    }
}

extern "C" const char *ls_engine_md5(void)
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

extern "C" int ls_engine_ended(void)  { return g ? g->ended.load() : 1; }
extern "C" int ls_engine_pal(void)    { return g ? g->pal : 1; }
extern "C" double ls_engine_frame_ms(void) { return g ? g->frame_ms : 19.96; }
