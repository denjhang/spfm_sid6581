// panel_replay.cpp - WTRACE*.BIN 回放

#include "panel_replay.h"
#include "panel_model.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace PanelReplay {

static pm_t        s_pm;
static bool        s_loaded = false;
static int         s_rot = 0;
static std::string s_name;
static char        s_status[256];

bool Load(const char *path, std::string *err)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err) *err = "cannot open file";
        return false;
    }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (sz <= 0) {
        fclose(f);
        if (err) *err = "empty file";
        return false;
    }

    std::vector<uint8_t> buf((size_t)sz);
    size_t got = fread(buf.data(), 1, buf.size(), f);
    fclose(f);

    if (got != buf.size()) {
        if (err) *err = "short read";
        return false;
    }

    pm_reset(&s_pm);
    int segs = pm_feed(&s_pm, buf.data(), (int)buf.size());

    const char *slash = strrchr(path, '\\');
    if (!slash) slash = strrchr(path, '/');
    s_name = slash ? slash + 1 : path;

    snprintf(s_status, sizeof(s_status),
             "%s  -  %d segs  %u data / %u cmd bytes  rot %d",
             s_name.c_str(), segs, s_pm.dataBytes, s_pm.cmdBytes, s_rot);

    s_loaded = true;
    return true;
}

void Unload()
{
    s_loaded = false;
    s_name.clear();
    s_status[0] = 0;
    pm_reset(&s_pm);
}

bool IsLoaded() { return s_loaded; }

void SetRotation(int rot)
{
    if (rot != 90 && rot != 180 && rot != 270) rot = 0;
    s_rot = rot;
    if (s_loaded) {
        snprintf(s_status + strlen(s_status) - 8, 16, "rot %d", rot);
    }
}

int Rotation() { return s_rot; }

int Pixel(int x, int y)
{
    // x/y 是逻辑坐标；换成面板坐标再去问模型。
    // 与 host_sh1107.c 的 sh1107_page_bytes 互为反变换：
    //   rot 90 : 面板列 = 127-y, 面板行 = x
    //   rot 180: 面板列 = 127-x, 面板行 = 127-y
    //   rot 270: 面板列 = y,     面板行 = 127-x
    int c, r;
    switch (s_rot) {
        case 90:  c = 127 - y; r = x;         break;
        case 180: c = 127 - x; r = 127 - y;   break;
        case 270: c = y;       r = 127 - x;   break;
        default:  c = x;       r = y;         break;
    }
    return pm_pixel(&s_pm, c, r);
}

const char *StatusLine() { return s_status; }

const char *FileName() { return s_name.c_str(); }

/* ===== 状态表（对应 h5 renderStat）===== */

void GetStat(PanelStat *out)
{
    if (!out) return;

    out->on         = s_pm.on;
    out->contrast   = s_pm.contrast;
    out->addrMode   = s_pm.addrMode;
    out->page       = s_pm.page;
    out->col        = s_pm.col;
    out->startLine  = s_pm.startLine;
    out->segRemap   = s_pm.segRemap;
    out->comRemap   = s_pm.comRemap;
    out->inverse    = s_pm.inverse;
    out->entireOn   = s_pm.entireOn;
    out->mux        = s_pm.mux;
    out->offset     = s_pm.offset;
    out->chargePump = s_pm.chargePump;
    out->segs       = s_pm.segs;
    out->dataBytes  = s_pm.dataBytes;
    out->cmdBytes   = s_pm.cmdBytes;

    int lit = 0;
    for (int y = 0; y < 128; y++)
        for (int x = 0; x < 128; x++)
            if (pm_pixel(&s_pm, x, y)) lit++;
    out->litPixels = lit;
}

/* ===== 命令流（对应 h5 renderCmds）===== */

int TraceCount() { return s_pm.traceLen; }

void TraceAt(int i, int *isCmd, int *page, int *col, int *n,
             const unsigned char **bytes)
{
    if (i < 0 || i >= s_pm.traceLen) return;

    if (isCmd) *isCmd = (s_pm.trace[i].t == 'c');
    if (page)  *page  = s_pm.trace[i].page;
    if (col)   *col   = s_pm.trace[i].col;
    if (n)     *n     = s_pm.trace[i].n;
    if (bytes) *bytes = s_pm.trace[i].bytes;
}

/* ===== 对拍（对应 h5 diffCurrent）===== */

static uint8_t          s_ref[128 * 128];
static std::string      s_refName;
static bool             s_hasRef = false;

int LoadReference(const char *path, std::string *err)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err) *err = "cannot open reference";
        return 0;
    }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (sz <= 0) { fclose(f); if (err) *err = "empty reference"; return 0; }

    std::vector<char> buf((size_t)sz + 1);
    size_t got = fread(buf.data(), 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;

    if (!pm_parse_ascii(buf.data(), (int)got, s_ref)) {
        if (err) *err = "reference is not 128x128 ASCII";
        return 0;
    }

    const char *slash = strrchr(path, '\\');
    if (!slash) slash = strrchr(path, '/');
    s_refName = slash ? slash + 1 : path;
    s_hasRef = true;
    return 1;
}

void ClearReference() { s_hasRef = false; s_refName.clear(); }

bool HasReference() { return s_hasRef; }

const char *ReferenceName() { return s_refName.c_str(); }

int Diff(int *total, int *outside, int marks[][2], int cap)
{
    if (!s_hasRef) return 0;

    int tot = 0;
    int out = 0;

    for (int row = 0; row < 128; row++) {
        for (int col = 0; col < 128; col++) {
            int lx, ly;
            pm_to_logical(col, row, s_rot, &lx, &ly);

            int a = pm_gram_bit(&s_pm, col, row);
            int b = s_ref[ly * 128 + lx];

            if (a != b) {
                tot++;
                /* 右侧选项数值那一格随时间变化，不算转置错误 */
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

    if (total)   *total   = tot;
    if (outside) *outside = out;
    return 1;
}

} // namespace PanelReplay
