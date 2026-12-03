/* panel_model.c - SH1107 面板模型实现
 *
 * 逐行翻译 simh5/index.html 的 Panel 类。每条规则的注释都注明它对应
 * JS 里哪一段，改的时候对着看。
 */
#include "panel_model.h"

#include <string.h>

void pm_reset(pm_t *pm)
{
    memset(pm, 0, sizeof(*pm));
    pm->on         = 1;
    pm->contrast   = 0x7f;
    pm->addrMode   = 2;      /* 页模式 */
    pm->mux        = 0x7f;
    pm->chargePump = 0x14;
}

/* 吃一个参数字节（这条命令的最后一个参数）—— 对应 JS applyArg() */
static void pm_apply_arg(pm_t *pm, int cmd, int v)
{
    switch (cmd) {
        case 0x20: pm->addrMode   = v & 3; break;
        case 0x81: pm->contrast   = v;     break;
        case 0x8d: pm->chargePump = v;     break;
        case 0xa8: pm->mux        = v;     break;
        case 0xd3: pm->offset     = v & 0x3f; break;
        default: break;   /* 0xd5/0xd9/0xda/0xdb 只影响面板观感 */
    }
}

/* 一条命令段：控制字节 0x00 后可能跟多条命令 —— 对应 JS commands() */
static void pm_commands(pm_t *pm, const uint8_t *bytes, int n)
{
    int i = 0;
    pm->cmdBytes += (uint32_t)n;

    /* 记一条 cmd 摘要（给命令流面板） */
    if (pm->traceLen < PM_TRACE_MAX) {
        int k = pm->traceLen++;
        pm->trace[k].t = 'c';
        pm->trace[k].n = n;
        pm->trace[k].page = pm->page;
        pm->trace[k].col  = pm->col;
        int m = n < PM_TRACE_CMDBYTES ? n : PM_TRACE_CMDBYTES;
        for (int j = 0; j < m; j++) pm->trace[k].bytes[j] = bytes[j];
    }

    while (i < n) {
        int c = bytes[i++];

        /* 上一条命令还在等参数：这个字节就是它的参数 */
        if (pm->argLeft > 0) {
            pm->argLeft--;
            pm_apply_arg(pm, pm->pendingCmd, c);
            continue;
        }

        if (c <= 0x0f) {                        /* 低列地址 */
            pm->col = (pm->col & 0xf0) | c;
        } else if (c >= 0x10 && c <= 0x1f) {    /* 高列地址 */
            pm->col = (pm->col & 0x0f) | ((c & 0x0f) << 4);
        } else if (c >= 0xb0 && c <= 0xbf) {    /* 页地址 */
            pm->page = c & 0x0f;
        } else if (c >= 0x40 && c <= 0x7f) {    /* 显示起始行 */
            pm->startLine = c & 0x3f;
        } else {
            switch (c) {
                case 0xa0: pm->segRemap   = 0; break;
                case 0xa1: pm->segRemap   = 1; break;
                case 0xa4: pm->entireOn   = 0; break;
                case 0xa5: pm->entireOn   = 1; break;
                case 0xa6: pm->inverse    = 0; break;
                case 0xa7: pm->inverse    = 1; break;
                case 0xae: pm->on         = 0; break;
                case 0xaf: pm->on         = 1; break;
                case 0xc0: pm->comRemap   = 0; break;
                case 0xc8: pm->comRemap   = 1; break;
                case 0x21:                      /* SSD1306 列范围：两个参数 */
                    pm->pendingCmd = c; pm->argLeft = 2; break;
                case 0x20: case 0x22: case 0x81: case 0x8d: case 0xa8:
                case 0xd3: case 0xd5: case 0xd9: case 0xda: case 0xdb:
                    pm->pendingCmd = c; pm->argLeft = 1; break;
                default: break;
            }
        }
    }
}

/* GRAM 数据 —— 对应 JS data() */
static void pm_data(pm_t *pm, const uint8_t *bytes, int n)
{
    pm->dataBytes += (uint32_t)n;

    int col0 = pm->col;
    int page0 = pm->page;

    for (int i = 0; i < n; i++) {
        if (pm->page < PM_PAGES && pm->col < PM_W) {
            pm->gram[pm->page * PM_W + pm->col] = bytes[i];
        }
        if (++pm->col >= PM_W) {
            pm->col = 0;
            if (pm->addrMode != 2) {
                pm->page = (pm->page + 1) % PM_PAGES;
            }
        }
    }

    /* 记一条 data 摘要 */
    if (pm->traceLen < PM_TRACE_MAX) {
        int k = pm->traceLen++;
        pm->trace[k].t    = 'd';
        pm->trace[k].page = page0;
        pm->trace[k].col  = col0;
        pm->trace[k].n    = n;
    }
}

int pm_feed(pm_t *pm, const uint8_t *raw, int n)
{
    int i = 0;
    int segs = 0;

    while (i < n) {
        int ln = raw[i++];
        if (i + ln > n) break;

        const uint8_t *seg = raw + i;
        i += ln;
        segs++;
        pm->segs++;

        if (ln == 0) continue;

        if (seg[0] & 0x40) {
            pm_data(pm, seg + 1, ln - 1);
        } else {
            pm_commands(pm, seg + 1, ln - 1);
        }
    }

    return segs;
}

/* 原始 GRAM 位 —— 对拍用（不做起始行/COM/段重映射） */
int pm_gram_bit(const pm_t *pm, int col, int row)
{
    if (col < 0 || col >= PM_W || row < 0 || row >= PM_H) return 0;
    return (pm->gram[(row >> 3) * PM_W + col] >> (row & 7)) & 1;
}

/* GRAM → 面板实际显示，计入起始行/COM/段重映射 —— 对应 JS pixel() */
int pm_pixel(const pm_t *pm, int x, int y)
{
    if (pm->entireOn) return 1;

    int yg = (y + pm->startLine) % 128;
    if (pm->comRemap) yg = 127 - yg;

    int c = pm->segRemap ? (127 - x) : x;
    if (c < 0 || c >= PM_W || yg < 0 || yg >= PM_H) return 0;

    int bit = (pm->gram[(yg >> 3) * PM_W + c] >> (yg & 7)) & 1;
    return pm->inverse ? (bit == 0) : bit;
}

/* 面板坐标 → 逻辑坐标（与 host_sh1107.c 的 sh1107_page_bytes 互逆） */
void pm_to_logical(int col, int row, int rot, int *lx, int *ly)
{
    switch (rot) {
        case 90:  *lx = row;           *ly = 127 - col;       break;
        case 180: *lx = 127 - col;     *ly = 127 - row;       break;
        case 270: *lx = 127 - row;     *ly = col;             break;
        default:  *lx = col;           *ly = row;             break;
    }
}

void pm_to_logical_frame(const pm_t *pm, int rot, uint8_t *out_fb)
{
    memset(out_fb, 0, PM_BYTES);

    for (int row = 0; row < PM_H; row++) {
        for (int col = 0; col < PM_W; col++) {
            if (!pm_gram_bit(pm, col, row)) continue;

            int lx, ly;
            pm_to_logical(col, row, rot, &lx, &ly);
            out_fb[(ly >> 3) * PM_W + lx] |= (uint8_t)(1u << (ly & 7));
        }
    }
}

/* ===== 对拍（对应 JS parseAscii + diffCurrent）===== */

int pm_parse_ascii(const char *text, int len, uint8_t *bm)
{
    int idx = 0;
    int row = 0;
    int col = 0;

    memset(bm, 0, PM_W * PM_H);

    while (idx < len && row < PM_H) {
        char c = text[idx++];

        if (c == '\n') {
            if (col != PM_W) return 0;   /* 行长不是 128 —— 不是我们要的格式 */
            row++;
            col = 0;
        } else if (c == '\r') {
            /* 跳过 */
        } else {
            if (col >= PM_W) return 0;   /* 行太长 */
            bm[row * PM_W + col] = (c == '#') ? 1 : 0;
            col++;
        }
    }

    return (row == PM_H) ? 1 : 0;
}

int pm_diff_against(const pm_t *pm, int rot, const uint8_t *ref_bm,
                    int *outside, int marks[][2], int cap)
{
    int diff = 0;
    int out = 0;

    for (int row = 0; row < PM_H; row++) {
        for (int col = 0; col < PM_W; col++) {
            int lx, ly;
            pm_to_logical(col, row, rot, &lx, &ly);

            int a = pm_gram_bit(pm, col, row);
            int b = ref_bm[ly * PM_W + lx];

            if (a != b) {
                diff++;
                /* 右侧选项数值那一格随时间变化，截图时刻不同，不算转置错误 */
                if (!(ly >= 78 && lx >= 92)) {
                    if (marks && out < cap) {
                        marks[out][0] = col;
                        marks[out][1] = row;
                    }
                    out++;
                }
            }
        }
    }

    if (outside) *outside = out;
    return diff;
}
