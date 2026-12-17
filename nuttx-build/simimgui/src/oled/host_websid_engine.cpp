/* host_websid_engine.cpp - 音频核心 B：WebSid（Wothke 的高层 C++ 实现）
 *
 * ## 和核心 A 的分工
 *
 *   A（libsidplayfp）  完整 C64（精确 6502/VIC/CIA）+ reSIDfp 逐周期 SID。
 *                      音质基准，**只认 PSID/RSID 版本 1..5**。
 *   B（WebSid）        Wothke 自己写的高层 SID + 自己写的 6502/VIC/CIA。
 *                      音色和 A 不完全一致，但**原生认 0x4E**（v4E），
 *                      也就是 `_Exotic SID Tunes Collection` 那批文件的
 *                      原始格式，不需要任何改写。
 *
 * 为什么需要两个：v4E 是 Wothke 的私有格式（sidv4e.txt），HVSC 官方没有，
 * libsidplayfp 也不打算有。而 WebSid 是它的原生实现。有些曲子在 WebSid
 * 上本来就是作者的原始意图。
 *
 * ## 这里没有发明任何东西
 *
 * 全部走上游 sidplayer.cpp 自己导出的三个入口：
 *
 *     loadSidFile(is_mus, buf, len, rate, filename, basic, char, kernal)
 *     playTune(selected_track, trace_sid)
 *     Core::runOneFrame(is_simple, speed, synth_buffer, trace_bufs, samples)
 *
 * 外加 vicFramesPerSecond() 算子一帧多少样本 —— 和上游
 * computeAudioSamples() 里 `_chunk_size` 的算法一致。
 *
 * ## 寄存器
 *
 * WebSid 把每次写都镜像进 `_io_area`（memory.c:156 的 memWriteIO），
 * 所以读 `_io_area[base - 0xd000 + reg]` 就是"最后写进去的值"，
 * 和核心 A 的 getSidStatus() 语义完全一样。这是上游自己的内存布局，
 * 不是我们去 hook write()。
 *
 * ## 注意
 *
 * WebSid 是 **CC BY-NC-SA**（src/sid.h 头部）。仅个人使用。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

extern "C" {
#include "base.h"
#include "core.h"
#include "memory.h"
#include "vic.h"
}
#include "sid.h"
#include "loaders.h"

/* 上游 exporter（sidplayer.cpp）。不链接 sidplayer.cpp 的 UI 部分，
 * 只声明这几个符号 —— 它们都带 `extern "C"`。 */
extern "C" {
uint32_t loadSidFile(uint32_t is_mus, void *in_buffer, uint32_t in_buf_size,
                     uint32_t sample_rate, char *filename, void *basic_ROM,
                     void *char_ROM, void *kernal_ROM);
uint32_t playTune(uint32_t selected_track, uint32_t trace_sid);

/* digi 分类（sidplayer.cpp:379-391）：DigiDetector 实时检测出来的类型。
 * 这是 WebSid 相对 reSIDfp 的**核心优势** —— 它真的把 FM/PWM 类 digi
 * 重建出来了，reSIDfp 不做这件事。 */
uint8_t     getDigiType(void);
const char *getDigiTypeDesc(void);
uint16_t    getDigiRate(void);

/* memory.c：$D000-$DFFF 的镜像区（OPT_USE_INLINE_ACCESS 下就是这块） */
extern uint8_t *_io_area;
}

/* -DRPI4 打开的上游钩子（sid.cpp:435）。这里不用它 —— 寄存器是从
 * `_io_area` 读的（上游自己的镜像），不需要第二条路径。但符号必须有，
 * 否则链接器找不到。留空。 */
void recordPokeSID(uint32_t, uint8_t, uint8_t) {}

#include "host_websid_engine.h"
#include "host_chips.h"
#include "host_sidstate.h"
#include "mirror_shm.h"

#include "sidmd5.h"     /* libsidplayfp 的 header-only md5，和 createMD5New 同算法 */

namespace {

const uint32_t WS_RATE = 44100;

struct WsEngine
{
    bool analyzing = false;
    /* 交织立体声（L,R,L,R…）。以前这里只留 mono，等于把 WebSid 给
     * v4E 扩展格式算出的声像（_target_chan）在出门前就抹掉了 —— 用户
     * 2026-12-11 报的 4SID 以上没有 LR 分离，宿主这一层就是元凶。
     * 单声道接口 ws_engine_fill() 仍然从这份缓冲下混，行为不变。 */
    std::vector<short> pending;
    size_t   pend_pos;             /* 单位 short（交织样本） */
    unsigned rate;
    unsigned chunk;                /* 一帧多少样本 */
    int      pal;
    double   frame_ms;
    long long frames;              /* 已产出的 mono 帧数 */
    int      ended;
    int      model;                /* -1 / 0 / 1 */
    int      nchip;
    uint16_t base[HOST_CHIPS_MAX];
    int8_t   chip_model[HOST_CHIPS_MAX];
    int      format;               /* 0 PSID，1 RSID */
    int      speed_bit;            /* 当前子曲是 VBI 还是 CIA */
    uint8_t  simple;               /* 1 = 非扩展（WebSid 的 fast path） */
    char     md5[33];

    WsEngine()
        : pend_pos(0), rate(WS_RATE), chunk(0), pal(1), frame_ms(19.96),
          frames(0), ended(0), model(-1), nchip(1), format(0), speed_bit(0),
          simple(1)
    {
        memset(base, 0, sizeof base);
        memset(chip_model, 0xff, sizeof chip_model);
        memset(md5, 0, sizeof md5);
    }
};

WsEngine *g;

/* 每帧结束后把 _io_area 里的 $D4xx 抄到共享内存，界面才画得出来。
 *
 * 按 **host_chips 解析出来的基址**读，不是按 WebSid 自己的 _mem2sid：
 * 后者是私有的，而且我们本来就知道基址（文件头说了）。 */
void publish_regs(WsEngine *e)
{
    unsigned c, r;
    unsigned n;

    if (e->analyzing || _io_area == NULL) return;

    /* 只扫 WebSid 真正装上的块数。强制喂官方 v5 时它只装 1 块，
     * 按文件头的 4 去读 D440/D460 只会读到 0（不是错，但是假数据）。 */
    n = (unsigned)SID::getNumberUsedChips();
    if (n > (unsigned)e->nchip) n = (unsigned)e->nchip;
    if (n > MSHM_SID_CHIPS) n = MSHM_SID_CHIPS;

    for (c = 0; c < n; c++) {
        unsigned off = (unsigned)(e->base[c] - 0xD000);

        for (r = 0; r < 32; r++)
            host_sidstate_write_chip((int)c, (uint8_t)r, _io_area[off + r]);
    }

    /* digi 分类也要跟着刷新：WebSid 的 DigiDetector 是**边播边判**的
     * （一首曲子里类型都可能变，见上游 digi.cpp 关于 Storebror.sid 的
     * 注释），所以每帧一起发布，不只在 open 时取一次。 */
    host_sidstate_set_digi((int)getDigiType(), (unsigned)getDigiRate());
}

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
    return got == (size_t)sz;
}

/* 把 WebSid 的芯片配置表清干净（**上游 bug 的规避**，不改上游一行）
 *
 * SIDConfigurator::configure() 的 `is_ext_file == 0` 分支只写 _addr[0..3]，
 * 从不清理 _addr[4..9]。所以：
 *
 *   先播 Nutcracker_10SID（10 块，_addr[1..9] 全被写满）
 *   再播任意普通单芯片曲子（非扩展分支只把 [1..3] 置 0）
 *   ⇒ _addr[4..9] 还是旧的 D480/D4A0/…
 *   ⇒ resetAll() 把 _used_sids 数成 7，并对 _addr[1..3]==0 的槽位
 *     调 sid.reset(addr = 0)
 *   ⇒ reset() 里 memWriteIO(0 + 0x18) → _io_area[0x18 - 0xd000] 负偏移
 *   ⇒ SIGSEGV
 *
 * 复现条件是"≥4 芯片的扩展文件之后紧跟一个非扩展文件"—— 正是用户
 * 切曲子的日常动作，所以必须处理。
 *
 * 做法是借**扩展分支**的清表循环：给它一个全 0 的地址表，第一个 word
 * 就是 0 立刻 break，然后它会把 _addr[1..9] 全部置 0。
 * 用的是上游自己的公开 API（getHWConfigurator()->configure），不是补丁。 */
void reset_chip_config()
{
    static uint8_t zeros[20] = { 0 };

    SID::getHWConfigurator()->configure(1 /* is_ext_file */, 0x4E, 0, zeros);
}

} /* namespace */

static int open_engine(const char *path, int subsong, int rate, int model,
                       char *err, size_t errlen, bool analyzing)
{
    ws_engine_close();
    if (err && errlen) err[0] = 0;

    if (rate <= 0) rate = (int)WS_RATE;

    WsEngine *e = new (std::nothrow) WsEngine();
    if (!e) { if (err && errlen) snprintf(err, errlen, "out of memory"); return -1; }
    e->analyzing = analyzing;
    e->rate  = (unsigned)rate;
    e->model = model;

    std::vector<uint8_t> raw;
    if (!slurp(path, raw)) {
        if (err && errlen) snprintf(err, errlen, "cannot read %s", path);
        delete e;
        return -1;
    }

    /* 文件头信息（芯片基址 / 型号 / 格式）—— 只读解析，问引擎也行，
     * 但基址它们两个都不给，统一从这里拿。 */
    {
        host_chips_t hc;

        if (host_chips_parse(raw.data(), raw.size(), &hc) == 0) {
            /* 官方 v5 直接拒绝：上游 configure() 会把 0x7A 的
             * `(config<<4)|count` 当成"第二块地址字节"，结果只装 1 块。
             * 那不是"能播"，是**播错**（4 块里只响 1 块），比不开更糟。
             * 所以这里和 ws_engine_can_open() 的判据保持一致。 */
            if (hc.is_v5) {
                if (err && errlen)
                    snprintf(err, errlen,
                             "WebSid 不支持官方 PSID v5（请用 libsidplayfp）");
                delete e;
                return -1;
            }

            e->nchip  = hc.count;
            e->format = hc.is_rsid;
            for (int i = 0; i < hc.count; i++) {
                e->base[i]       = hc.base[i];
                e->chip_model[i] = hc.model[i];
            }
        }
    }

    /* MD5：和 Songlengths.md5 用同一算法（HVSC#68 起是"全文件"）。
     * 用 libsidplayfp 的 header-only 实现，不自己写。 */
    {
        libsidplayfp::sidmd5 m;

        m.append(raw.data(), (int)raw.size());
        std::string d = m.getDigest();
        snprintf(e->md5, sizeof e->md5, "%s", d.c_str());
    }

    /* WebSid 自己的 loader：原生认 0x4E，不需要任何转换。
     * basic/char/kernal ROM 传 NULL —— 上游会用 RTS 桩代替（memory.c:438），
     * 绝大多数 PSID 不需要真 ROM；RSID 里少数要 BASIC 的会降级。 */
    reset_chip_config();          /* 先清掉上一首留下的 _addr[4..9]，见函数注释 */
    if (loadSidFile(0, raw.data(), (uint32_t)raw.size(), e->rate,
                    (char *)path, NULL, NULL, NULL) != 0) {
        if (err && errlen) snprintf(err, errlen, "WebSid rejected this file");
        delete e;
        return -1;
    }

    /* 强制型号：WebSid 有专门的开关，不用重新 load。 */
    if (model >= 0) SID::setSID6581(model == 0 ? 1 : 0);

    /* 子曲：-1 = 文件自己的默认（1 基），和核心 A 的约定一致 */
    int track;
    {
        char **info = FileLoader::getInfoStrings();
        int start = 0;

        if (info && info[3]) start = *(uint8_t *)info[3] - 1;
        track = subsong < 0 ? start : subsong;
        if (track < 0) track = 0;
    }

    if (playTune((uint32_t)track, 0) != 0) {
        if (err && errlen) snprintf(err, errlen, "WebSid cannot select subsong %d", track);
        delete e;
        return -1;
    }

    e->pal      = FileLoader::getNTSCMode() ? 0 : 1;
    e->frame_ms = e->pal ? 1000.0 / 50.125 : 1000.0 / 60.0;

    {
        double fps = vicFramesPerSecond();
        double n   = fps > 0 ? (double)e->rate / fps : 800.0;

        e->chunk = (unsigned)(n + 0.5);
        if (e->chunk < 1) e->chunk = 1;
    }

    e->simple    = (uint8_t)!FileLoader::isExtendedSidFile();
    e->speed_bit = FileLoader::getCurrentSongSpeed();

    g = e;
    publish_regs(e);
    return 0;
}

extern "C" int ws_engine_open(const char *path, int subsong, int rate, int model,
                              char *err, size_t errlen)
{
    return open_engine(path, subsong, rate, model, err, errlen, false);
}

extern "C" void ws_engine_close(void)
{
    delete g;
    g = NULL;
}

/* 跑一帧，把 WebSid 产出的**交织立体声**放进 pending。 */
static void ws_gen_block(WsEngine *e)
{
    if (e->ended) return;

    std::vector<short> stereo((size_t)e->chunk * 2, 0);

    Core::runOneFrame(e->simple, (uint8_t)e->speed_bit,
                      stereo.data(), NULL, (uint16_t)e->chunk);

    /* 上游 runOneFrame 对单芯片会 copyMonoSignal 把左声道复制到右；
     * 多芯片（只有 v4E 扩展格式）按 _target_chan 分左右。这里原样保留，
     * 下混留给单声道的 ws_engine_fill()。 */
    e->pending.assign(stereo.begin(), stereo.end());
    e->pend_pos = 0;

    e->frames += e->chunk;
    publish_regs(e);
}

extern "C" size_t ws_engine_fill(short *buf, size_t frames)
{
    if (!g || !buf || frames == 0) return 0;

    size_t done = 0;

    while (done < frames) {
        if (g->pend_pos >= g->pending.size()) ws_gen_block(g);
        if (g->pend_pos >= g->pending.size()) break;

        size_t avail = (g->pending.size() - g->pend_pos) / 2;
        size_t n     = frames - done;
        if (n > avail) n = avail;

        const short *src = g->pending.data() + g->pend_pos;
        size_t i;

        for (i = 0; i < n; i++)
            buf[done + i] = (short)(((int)src[i * 2] + (int)src[i * 2 + 1] + 1) / 2);

        g->pend_pos += n * 2;
        done += n;
    }

    return done;
}

/* 立体声版：写 2*frames 个 short（L,R 交织），返回帧数。 */
extern "C" size_t ws_engine_fill_stereo(short *buf, size_t frames)
{
    if (!g || !buf || frames == 0) return 0;

    size_t done = 0;

    while (done < frames) {
        if (g->pend_pos >= g->pending.size()) ws_gen_block(g);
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

extern "C" double ws_engine_elapsed(void)
{
    if (!g || g->rate == 0) return 0.0;
    return (double)g->frames / (double)g->rate;
}

extern "C" int ws_engine_ended(void) { return g ? g->ended : 1; }
extern "C" int ws_engine_pal(void)   { return g ? g->pal : 1; }
extern "C" double ws_engine_frame_ms(void) { return g ? g->frame_ms : 19.96; }

/* WebSid 的"实际选中型号"：setSID6581 之后的 _sid_is_6581[0] */
extern "C" int ws_engine_model(void)
{
    if (!g) return -1;
    return SID::isSID6581() ? 0 : 1;
}

extern "C" int ws_engine_header_model(void)
{
    if (!g || g->nchip < 1) return -1;
    return g->chip_model[0];
}

extern "C" int ws_engine_sid_chips(void)
{
    if (!g) return 0;

    /* **以 WebSid 自己装的块数为准**，不是文件头解析出来的数：
     * 强制对官方 v5 文件用这个核心时，上游只会装 1 块（0x7A 的位含义
     * 和它期望的 v3/v4 地址字段冲突），报文件头的 4 就是撒谎。 */
    {
        int n = (int)SID::getNumberUsedChips();

        return n > 0 ? n : 1;
    }
}

extern "C" int ws_engine_chip_model(int chip)
{
    if (!g || chip < 0 || chip >= g->nchip) return -1;
    /* WebSid 全曲一个型号（setSID6581 全改），第 0 块就是全曲 */
    return SID::isSID6581() ? 0 : 1;
}

extern "C" int ws_engine_chip_header_model(int chip)
{
    if (!g || chip < 0 || chip >= g->nchip) return -1;
    return g->chip_model[chip];
}

extern "C" const char *ws_engine_md5(void)
{
    return g ? g->md5 : "";
}

/* 这个核心能不能开这个文件 —— 界面要在"自动"里给出回答，
 * 而不是等 open 失败。只读文件头，不解引用引擎全局。 */
extern "C" int ws_engine_can_open(const char *path)
{
    host_chips_t hc;

    if (host_chips_parse_file(path, &hc) != 0) return 0;

    /* WebSid 认 v1..v4（124 字节定长头）和 0x4E（可变长）。
     * **不认官方 v5**：loaders.cpp 只在 is_ext_file / version>2 的
     * 老路径里取 addr_list，v5 的 0x7A 是 (config<<4)|count，
     * 会被当成"第二块地址 = count 字节"，结果只装 1 块。 */
    if (hc.is_v5) return 0;
    return 1;
}

/* 「自动」选核心：这一首该不该优先交给 WebSid
 *
 * 用户 2026-12-12 报的就是这个：
 *   `sid/wave/Vicious_SID_2-15638Hz.sid` 在 WebSid 下明显更好听，
 *   但 AUTO 把它判给了 libsidplayfp，效果反而差。
 *
 * 原因是 AUTO 以前只看文件头（v4E -> WebSid，其它 -> libsidplayfp），
 * 而这首是普通的 RSID v2 —— 头里没任何特殊标记。真差别在 **digi 的
 * 实现方式**：
 *
 *   编写这类曲子的手法            libsidplayfp(reSIDfp)   WebSid
 *   D418 音量调制 (DigiD418)      能（靠"进位穿透"）      能
 *   Mahoney 6~7 位 (M418)         能                       能
 *   FM 频率调制 (DigiFM)          **不能**（退化成噪声）    能
 *   PWM 脉冲宽度 (DigiPWM/PWMT)   **不能**（退化成噪声）    能
 *
 * 所以判据不应该是"文件头长什么样"，而是"这首会不会用到 reSIDfp 不做
 * 的那两类 digi"。
 *
 * ## 怎么判：跑一小段，问 WebSid 自己
 *
 * DigiDetector 是**边播边判**的（最快 2 帧就出结果，实测这批曲子在 0.3 s
 * 内都定下来了）。这里的做法是：临时开一个 WebSid 实例，喂到它报出
 * 类型为止，然后把实例整个扔掉。
 *
 * 代价（实测 /tmp/classifytime）：open 1~3 ms，判 5 帧 29 ms、最长
 * 60 帧 257 ms。低于 300 ms 的静默窗口，换曲时不会让人感觉卡。
 *
 * 判出 FM / PWM / PWMT 就返回 1（该交给 WebSid）；其余返回 0。
 * WebSid 打不开的文件（官方 v5）也返回 0 —— 那时 AUTO 本来就该用 A。
 */
extern "C" int ws_engine_detect_digi(const char *path, int *rate)
{
    static short   buf[4096 * 2];
    char           err[256] = { 0 };
    int            type = 0, f;

    if (rate) *rate = 0;
    if (path == NULL) return -1;
    if (!ws_engine_can_open(path)) return -1;

    if (open_engine(path, 0, (int)WS_RATE, -1, err, sizeof err, true) != 0)
        return -1;

    for (f = 0; f < 60; f++) {
        if (ws_engine_fill_stereo(buf, 4096) == 0) break;

        type = (int)getDigiType();
        if (type != 0) break;
    }

    if (rate) *rate = (int)getDigiRate();

    ws_engine_close();
    return type;
}

extern "C" int ws_engine_prefers_websid(const char *path)
{
    int type = ws_engine_detect_digi(path, NULL);

    /* FM(3) / PWM(4) / PWMT(5) —— reSIDfp 不做这三类的重建。
     * NONE / D418 / M418 它在自己的模拟里就能还原，交给 A 音色更好。 */
    return (type == 3 || type == 4 || type == 5) ? 1 : 0;
}
