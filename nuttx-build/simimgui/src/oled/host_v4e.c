/* host_v4e.c - PSID/RSID v4E（0x4E）在内存里改写成官方 v5
 *
 * 规则出处见 host_v4e.h。这里只做搬运和查表，不发明任何格式。
 *
 * 对应上游的两段代码：
 *
 *   deepsid_denjhang/web/sidv4e.txt    v4E 的头（+06 dataOffset、+7A 起的
 *                                      nSidFlags 字、bit6 输出声道）
 *   PSID.cpp:generateSidAddresses()    v5 的基址生成 steps[7][2] 与合法性
 *   PSID.cpp:computePanning()          v5 的声像布局
 *   PSID.cpp:tryLoad() case 5          0x7A=(config<<4)|count、0x7B=startByte
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_v4e.h"

#define V4E_VERSION     0x4E
#define V5_VERSION      5
#define HDR_V5          124         /* 官方 v2..v5 固定头长 */
#define OFF_NF          0x7A        /* v4E 的 nSidFlags 起始；v5 的 config/count */
#define MAX_CHIPS       15          /* v5 的 count 只有 4 位 */

/* v5 声像：0 中、1 左、2 右（对应 SidTuneInfo::pan_t 的顺序） */
enum { PAN_C = 0, PAN_L = 1, PAN_R = 2 };

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((unsigned)p[0] << 8) | p[1]);
}

/* PSID.cpp:validateAddress —— 只接受偶数，且 $D000-$D410 与 $D800-$DDF0 无效 */
static int valid_byte(unsigned b)
{
    if (b & 1)                          return 0;
    if (b <= 0x41)                      return 0;
    if (b >= 0x80 && b <= 0xdf)         return 0;
    return 1;
}

static const unsigned STEPS[7][2] = {
    { 0x0020, 0x0020 },
    { 0x0040, 0x0040 },
    { 0x0080, 0x0080 },
    { 0x0100, 0x0100 },
    { 0x0020, 0x0060 },
    { 0x0020, 0x00e0 },
    { 0x0100, 0x0300 }
};

/* PSID.cpp:generateSidAddresses，原样。返回 0 = 越界（上游这里 throw）。 */
static int gen_addr(unsigned count, unsigned cfg, unsigned sb, unsigned *out)
{
    int      has = valid_byte(sb);
    unsigned addr = 0xD400;
    unsigned i;

    out[0] = 0xD400;

    for (i = 1; i < count; i++) {
        if (i == 1 && has) {
            addr = 0xD000u | (sb << 4);
        } else {
            unsigned si = (i - (has ? 2u : 1u)) & 1u;

            addr += STEPS[cfg][si];
            if (addr >= 0xD800 && addr < 0xDE00)
                addr += 0xDE00 - 0xD800;
        }
        if (addr > 0xDFE0) return 0;
        out[i] = addr;
    }
    return 1;
}

/* PSID.cpp:computePanning，原样。
 *
 * layout = flags bits 6-7（0..3，3 = 全部居中），mode = flags bits 8-9。 */
static void compute_pan(unsigned layout, unsigned mode, unsigned n, uint8_t *pan)
{
    unsigned i;
    unsigned centerFirst;

    for (i = 0; i < n; i++) pan[i] = PAN_C;
    if (n < 2 || layout == 3) return;

    centerFirst = n - (n / 3) * 2;

    switch (mode) {
    case 0:                             /* Direct  */
    case 1:                             /* Reverse */
        for (i = 0; i < n; i++) {
            switch (layout) {
            case 0:
                pan[i] = (i % 2 == 0) ? PAN_L : PAN_R;
                break;
            case 1:
                pan[i] = (i % 3 == 0) ? PAN_L
                      : (i % 3 == 1) ? PAN_C : PAN_R;
                break;
            default:
                pan[i] = (i < centerFirst) ? PAN_C
                      : (((i - centerFirst) % 2 == 0) ? PAN_L : PAN_R);
                break;
            }
        }
        if (mode == 1) {
            for (i = 0; i < n; i++) {
                if (pan[i] == PAN_L)      pan[i] = PAN_R;
                else if (pan[i] == PAN_R) pan[i] = PAN_L;
            }
            if (layout == 2) {          /* 居中块挪到末尾 */
                uint8_t moved[MAX_CHIPS];
                unsigned k = 0;

                for (i = 0; i < n; i++)
                    if (pan[i] != PAN_C) moved[k++] = pan[i];
                while (k < n) moved[k++] = PAN_C;
                for (i = 0; i < n; i++) pan[i] = moved[i];
            }
        }
        break;

    case 2:                             /* Group */
        if (layout == 0) {
            unsigned gs = (n == 2) ? 1 : 2;

            for (i = 0; i < n; i++)
                pan[i] = (((i / gs) % 2) == 0) ? PAN_L : PAN_R;
        } else if (layout == 1) {
            unsigned first = (n <= 9) ? n : 6;
            unsigned pos = 0, g;

            for (g = 0; g < 2; g++) {
                unsigned size  = (g == 0) ? first : (n - first);
                unsigned sides = (size + 1) / 3;
                unsigned k;

                for (k = 0; k < size; k++, pos++)
                    pan[pos] = (k < sides) ? PAN_L
                             : (k < size - sides) ? PAN_C : PAN_R;
            }
        } else {
            unsigned sides   = n / 3;
            unsigned centers = n - sides * 2;
            unsigned pos     = centers;

            if (sides == 1) {
                pan[pos++] = PAN_L;
                pan[pos++] = PAN_R;
            } else if (sides > 1) {
                unsigned remaining = sides;
                int      left      = 1;

                if (sides % 2 != 0) {   /* 奇数：先各三块 */
                    for (i = 0; i < 3; i++) pan[pos++] = PAN_L;
                    for (i = 0; i < 3; i++) pan[pos++] = PAN_R;
                    remaining -= 3;
                }
                while (remaining > 0 && pos + 1 < MAX_CHIPS) {
                    uint8_t side = left ? PAN_L : PAN_R;

                    pan[pos++] = side;
                    pan[pos++] = side;
                    if (!left) remaining -= 2;
                    left = !left;
                }
            }
        }
        break;

    default:                            /* mode 3: Spread */
        if (layout == 0) {
            unsigned left = (n + 1) / 2;

            for (i = 0; i < n; i++)
                pan[i] = (i < left) ? PAN_L : PAN_R;
        } else {
            unsigned sides   = n / 3;
            unsigned centers = n - sides * 2;

            for (i = 0; i < n; i++) {
                if (layout == 1)        /* 左 中 右 */
                    pan[i] = (i < sides) ? PAN_L
                           : (i < sides + centers) ? PAN_C : PAN_R;
                else                    /* 中 左 右 */
                    pan[i] = (i < centers) ? PAN_C
                           : (i < centers + sides) ? PAN_L : PAN_R;
            }
        }
        break;
    }
}

int host_v4e_is(const uint8_t *data, size_t len)
{
    if (data == NULL || len < HDR_V5) return 0;
    if (memcmp(data, "PSID", 4) != 0 && memcmp(data, "RSID", 4) != 0) return 0;
    return be16(data + 4) == V4E_VERSION;
}

int host_v4e_to_v5(const uint8_t *in, size_t inlen,
                   uint8_t **out, size_t *outlen,
                   char *err, size_t errlen)
{
    /* v4E 的一枚芯片：地址 + 型号 + 输出声道 */
    unsigned base[MAX_CHIPS];
    unsigned model[MAX_CHIPS];
    unsigned chan[MAX_CHIPS];
    unsigned sorted[MAX_CHIPS];
    unsigned gen[MAX_CHIPS];
    unsigned nchip = 0;
    unsigned data, flags;
    unsigned cfg, sb = 0;
    unsigned i, j, nwords;

    uint8_t  pan_out[MAX_CHIPS];
    int      pan_found = 0;
    unsigned pan_layout = 0, pan_mode = 0;

    uint8_t *buf;
    size_t   plen;

    if (out)    *out = NULL;
    if (outlen) *outlen = 0;
    if (err && errlen) err[0] = 0;

    if (!host_v4e_is(in, inlen)) {
        if (err && errlen) snprintf(err, errlen, "不是 v4E 文件头");
        return -1;
    }

    data  = be16(in + 6);
    flags = be16(in + 0x76);

    /* dataOffset 必须落在文件内，且 nSidFlags 区是偶数个字节 */
    if (data < HDR_V5 || data > inlen || ((data - OFF_NF) & 1) != 0) {
        if (err && errlen) snprintf(err, errlen,
                                    "v4E dataOffset=%u 不合法", data);
        return -1;
    }

    /* 主芯片：$D400，型号 bits4-5，声道 bit6 */
    base[0]  = 0xD400;
    model[0] = (flags >> 4) & 3;
    chan[0]  = (flags >> 6) & 1;
    nchip    = 1;

    /* 后续芯片：每个 word = 地址中两 nibble<<8 | 型号<<4 | 声道<<6，0 终止 */
    nwords = (data - OFF_NF) >> 1;
    for (i = 0; i < nwords; i++) {
        unsigned w = be16(in + OFF_NF + 2 * i);

        if (w == 0) break;              /* 终止符 */
        if (nchip >= MAX_CHIPS) {
            if (err && errlen) snprintf(err, errlen,
                                        "芯片数超过 v5 上限 %d", MAX_CHIPS);
            return -1;
        }
        if (!valid_byte(w >> 8)) continue;   /* 和上游一样静默丢弃 */

        base[nchip]  = 0xD000u | ((w >> 8) << 4);
        model[nchip] = (w >> 4) & 3;
        chan[nchip]  = (w >> 6) & 1;
        nchip++;
    }

    /* ---- 找能生成同一组地址的 (config, startByte) ----
     *
     * v5 的 generateSidAddresses 只会生成升序、无重复的一串地址，
     * 所以先排序再比对。v4E 允许乱序写（Siggraph / Teen Spirit 就是
     * D400 D440 D420 D460），乱序不需要改写代码：芯片是按绝对地址
     * 访问的，顺序只影响声像。 */
    memcpy(sorted, base, nchip * sizeof(unsigned));
    for (i = 1; i < nchip; i++) {
        unsigned v = sorted[i];

        for (j = i; j > 0 && sorted[j - 1] > v; j--)
            sorted[j] = sorted[j - 1];
        sorted[j] = v;
    }

    cfg = 0;
    for (i = 0; i < 7; i++) {
        unsigned k;

        /* 先试 startByte = 0（第 2 块走标准 steps）。HVSC 自己重排的
         * v5 文件就是这么写的（`_SID Happens/Quad_Core_4SID.sid` 是
         * 0x7A=0x04 / 0x7B=0x00），输出尽量和上游一致。
         * 0x42 也能生成同一组地址（D420 起 +0x20 两次），但没必要。 */
        if (gen_addr(nchip, i, 0, gen)
            && memcmp(gen, sorted, nchip * sizeof(unsigned)) == 0) {
            cfg = i;
            sb  = 0;
            goto found;
        }

        for (k = 0; k < 2; k++) {
            unsigned lo = k ? 0xE0 : 0x42;
            unsigned hi = k ? 0xFE : 0x7E;
            unsigned b;

            for (b = lo; b <= hi; b += 2) {
                if (!gen_addr(nchip, i, b, gen)) continue;
                if (memcmp(gen, sorted, nchip * sizeof(unsigned)) != 0)
                    continue;
                cfg = i;
                sb  = b;
                goto found;
            }
        }
    }
    if (err && errlen) {
        snprintf(err, errlen, "这组芯片地址无法用 v5 的 7 种寻址表表达");
    }
    return -1;

found:
    /* ---- 声像：按升序重排声道，再找能对上的 (layout, mode) ----
     *
     * v5 只有 12 种固定布局，对不上就不写（bits 6-9 = 0 = Direct/Standard）。
     * 这对我们当前的声音没有影响：模拟器是单声道混音，声像被忽略。
     * 留着是为了文件本身信息尽量完整。 */
    for (i = 0; i < nchip; i++) {
        /* 找到 sorted[i] 在 v4E 原始顺序里的声道 */
        for (j = 0; j < nchip; j++) {
            if (base[j] == sorted[i]) {
                pan_out[i] = chan[j] ? PAN_R : PAN_L;
                break;
            }
        }
    }

    for (i = 0; i < 3 && !pan_found; i++) {
        for (j = 0; j < 4; j++) {
            uint8_t want[MAX_CHIPS];

            compute_pan(i, j, nchip, want);
            if (memcmp(want, pan_out, nchip) == 0) {
                pan_layout = i;
                pan_mode   = j;
                pan_found  = 1;
                break;
            }
        }
    }

    /* ---- 拼 v5 ----
     *
     * 头布局（PSID.cpp:tryLoad case 5）：
     *   +06 dataOffset = 124
     *   +76 flags      = 原 v4E 的 bits0-5（时钟/型号）
     *                    + bits6-7 声像布局 + bits8-9 声像模式
     *                    bit10/11（内嵌时长表 / FM OPL）必须为 0
     *   +7A            = (config<<4) | count
     *   +7B            = startByte
     */
    plen = HDR_V5 + (inlen - data);
    buf  = (uint8_t *)malloc(plen);
    if (buf == NULL) {
        if (err && errlen) snprintf(err, errlen, "内存不足");
        return -1;
    }

    memcpy(buf, in, HDR_V5);            /* 名字/作者/日期/load/init/play/songs… 原样 */

    buf[4] = 0;
    buf[5] = V5_VERSION;
    buf[6] = (uint8_t)(HDR_V5 >> 8);
    buf[7] = (uint8_t)(HDR_V5 & 0xff);

    {
        unsigned f = flags & 0x003F;    /* 时钟 bits2-3、型号 bits4-5 */

        if (pan_found)
            f |= (pan_layout << 6) | (pan_mode << 8);

        buf[0x76] = (uint8_t)(f >> 8);
        buf[0x77] = (uint8_t)(f & 0xff);
    }

    buf[OFF_NF]     = (uint8_t)((cfg << 4) | (nchip & 0x0f));
    buf[OFF_NF + 1] = (uint8_t)(sb & 0xff);

    memcpy(buf + HDR_V5, in + data, inlen - data);

    if (out)    *out = buf;
    if (outlen) *outlen = plen;
    (void)model;                        /* 见下 */

    /* v5 强制全曲一个型号（`m_sidModels.assign(sids, model)`）。
     * v4E 允许每块单独写，扩展芯片写 0 表示继承主芯片 —— 实测这 10 个
     * 文件全是 0，所以没有损失。真有混型号的，只能取主芯片型号。 */
    if (err && errlen) err[0] = 0;

    return 0;
}
