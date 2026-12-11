/* host_chips.c - 只读解析 PSID/RSID 头，数出芯片数与基址
 *
 * 规则出处（一条都不是我发明的）：
 *   v1..v4  libsidplayfp-3.2.0/src/sidtune/PSID.cpp:tryLoad()
 *   v5      PSID.cpp:generateSidAddresses() 的 steps[7][2]
 *   v4E     deepsid_denjhang/web/sidv4e.txt（Wothke）
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_chips.h"

#define V4E_VERSION 0x4E

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((unsigned)p[0] << 8) | p[1]);
}

/* PSID.cpp:validateAddress */
static int valid_byte(unsigned b)
{
    if (b & 1)                  return 0;
    if (b <= 0x41)              return 0;
    if (b >= 0x80 && b <= 0xdf) return 0;
    return 1;
}

static const unsigned STEPS[7][2] = {
    { 0x0020, 0x0020 }, { 0x0040, 0x0040 }, { 0x0080, 0x0080 },
    { 0x0100, 0x0100 }, { 0x0020, 0x0060 }, { 0x0020, 0x00E0 },
    { 0x0100, 0x0300 }
};

/* PSID.cpp:generateSidAddresses，返回实际生成个数（0 = 越界/参数非法） */
static int gen_v5(unsigned count, unsigned cfg, unsigned sb, uint16_t *out)
{
    int      has  = valid_byte(sb);
    unsigned addr = 0xD400;
    unsigned i;

    if (count < 2 || count > HOST_CHIPS_MAX) return 0;
    if (cfg > 6) return 0;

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
        out[i] = (uint16_t)addr;
    }
    return (int)count;
}

/* 文件头里的型号位：0=未知 1=6581 2=8580 3=两者皆可 → 0/1/-1 */
static int8_t model_of(unsigned bits)
{
    if (bits == 1) return 0;
    if (bits == 2) return 1;
    return -1;                  /* 0 = 继承；3 = ANY，界面都显示 "MOS ?" */
}

int host_chips_parse(const uint8_t *data, size_t len, host_chips_t *out)
{
    unsigned version, flags, i;

    if (out == NULL) return -1;
    memset(out, 0, sizeof *out);
    out->model[0] = -1;

    if (data == NULL || len < 0x7E) return -1;
    if (memcmp(data, "PSID", 4) != 0 && memcmp(data, "RSID", 4) != 0) return -1;

    version = be16(data + 4);
    flags   = (version >= 2) ? be16(data + 0x76) : 0;

    out->version = (int)version;
    out->is_rsid = (memcmp(data, "RSID", 4) == 0);
    out->count   = 1;
    out->base[0] = 0xD400;
    out->model[0] = model_of((flags >> 4) & 3);

    if (version == V4E_VERSION) {
        /* WebSid "format+"：0x7A 起一串 word，0 终止。
         * **起点是 0x7A，不是 124(0x7C)。** 从 124 读会每首少一块。 */
        unsigned dataoff = be16(data + 6);
        unsigned nwords;

        out->is_v4e = 1;
        if (dataoff < 0x7C || dataoff > len) return 0;

        nwords = (dataoff - 0x7A) >> 1;
        for (i = 0; i < nwords; i++) {
            unsigned w = be16(data + 0x7A + 2 * i);
            unsigned base;

            if (w == 0) break;
            if (out->count >= HOST_CHIPS_MAX) break;
            if (!valid_byte(w >> 8)) continue;

            base = 0xD000u | ((w >> 8) << 4);
            out->base[out->count]  = (uint16_t)base;
            out->model[out->count] = model_of((w >> 4) & 3);
            out->count++;
        }
        return 0;
    }

    if (version == 5) {
        unsigned cfg = data[0x7A] >> 4;
        unsigned cnt = data[0x7A] & 0x0f;
        unsigned sb  = data[0x7B];
        int      n;

        out->is_v5 = 1;
        n = gen_v5(cnt, cfg, sb, out->base);
        if (n > 0) {
            out->count = n;
            /* v5 全曲只认一个型号（PSID.cpp:634 assign(sids, model)） */
            for (i = 1; i < (unsigned)n; i++)
                out->model[i] = out->model[0];
        }
        return 0;
    }

    if (version >= 3) {
        if (valid_byte(data[122]) && out->count < HOST_CHIPS_MAX) {
            out->base[out->count]  = (uint16_t)(0xD000u | (data[122] << 4));
            out->model[out->count] = model_of((flags >> 6) & 3);
            out->count++;
        }
        if (version >= 4 && data[123] != data[122]
            && valid_byte(data[123]) && out->count < HOST_CHIPS_MAX) {
            out->base[out->count]  = (uint16_t)(0xD000u | (data[123] << 4));
            out->model[out->count] = model_of((flags >> 8) & 3);
            out->count++;
        }
    }

    return 0;
}

int host_chips_parse_file(const char *path, host_chips_t *out)
{
    FILE *f;
    uint8_t buf[256];
    size_t  n;

    if (path == NULL || out == NULL) return -1;

    f = fopen(path, "rb");
    if (!f) return -1;
    n = fread(buf, 1, sizeof buf, f);
    fclose(f);

    return host_chips_parse(buf, n, out);
}
