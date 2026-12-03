// panel_replay.cpp - .bin 载入列表 + 回放
//
// 结构照 simh5/index.html 的 state.files / selectFile / step / play：
//   - 每个载入的 .bin 各自保留一份解析后的 pm_t
//   - 选中的那一份由 s_sel 指出，Pixel()/GetStat()/TraceAt() 都读它
//   - 播放 = 定时器 + Step(+1)，和 h5 的 setInterval 等价

#include "panel_replay.h"
#include "panel_model.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

namespace PanelReplay {

namespace {

struct Entry {
    std::string name;
    std::string path;
    unsigned    size = 0;
    pm_t        pm;
};

std::vector<Entry> s_list;
int                s_sel = -1;
int                s_rot = 0;

bool               s_playing = false;
int                s_fps = 2;            // h5 的 fps 输入框默认 2
double             s_acc = 0.0;

uint8_t            s_ref[128 * 128];     // 参考帧位图
std::string        s_refName;
bool               s_hasRef = false;

char               s_status[512];

void rebuild_status()
{
    if (s_sel < 0 || s_sel >= (int)s_list.size()) {
        s_status[0] = 0;
        return;
    }
    const Entry &e = s_list[s_sel];
    snprintf(s_status, sizeof(s_status),
             "%s  ·  %u segs  ·  %.1f KB  ·  rot %d",
             e.name.c_str(), e.pm.segs, e.size / 1024.0, s_rot);
}

const Entry *cur()
{
    if (s_sel < 0 || s_sel >= (int)s_list.size()) return nullptr;
    return &s_list[s_sel];
}

} // namespace

// ===== 载入列表 =====

bool Add(const char *path, std::string *err)
{
    if (!path) { if (err) *err = "null path"; return false; }

    const char *slash = strrchr(path, '\\');
    if (!slash) slash = strrchr(path, '/');
    std::string name = slash ? slash + 1 : path;

    // 已经在列表里：直接切过去（h5 也是按名字找 index）
    for (int i = 0; i < (int)s_list.size(); i++) {
        if (s_list[i].path == path) {
            Select(i);
            return true;
        }
    }

    FILE *f = fopen(path, "rb");
    if (!f) { if (err) *err = "cannot open file"; return false; }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); if (err) *err = "empty file"; return false; }

    std::vector<uint8_t> buf((size_t)sz);
    size_t got = fread(buf.data(), 1, buf.size(), f);
    fclose(f);
    if (got != buf.size()) { if (err) *err = "short read"; return false; }

    Entry e;
    e.name = name;
    e.path = path;
    e.size = (unsigned)sz;
    pm_reset(&e.pm);
    pm_feed(&e.pm, buf.data(), (int)buf.size());

    s_list.push_back(e);
    Select((int)s_list.size() - 1);
    return true;
}

// h5 的 demoBuf()：25 条初始化 + 16 页竖纹，每 8 字节一段发。
void AddDemo()
{
    std::vector<uint8_t> out;

    auto seg = [&](const uint8_t *b, int n) {
        out.push_back((uint8_t)n);
        out.insert(out.end(), b, b + n);
    };

    static const uint8_t init[] = {
        0xae, 0xd5, 0x50, 0xa8, 0x7f, 0xd3, 0x00, 0x40,
        0x8d, 0x14, 0x20, 0x02, 0xa0, 0xc0, 0xda, 0x12,
        0x81, 0x50, 0xd9, 0x22, 0xdb, 0x37, 0xa4, 0xa6, 0xaf
    };
    for (size_t i = 0; i < sizeof(init); i++) {
        uint8_t s[2] = { 0x00, init[i] };
        seg(s, 2);
    }

    for (int page = 0; page < 16; page++) {
        uint8_t row[128];
        memset(row, 0, sizeof(row));
        for (int x = 0; x < 128; x++) {
            if ((x + page * 8) % 16 < 8) row[x] |= 0x10;
        }
        row[0]   |= 0x80;
        row[127] |= 0x80;
        if (page == 0)  memset(row, 0x01, 128);
        if (page == 15) memset(row, 0x80, 128);

        for (int off = 0; off < 128; off += 8) {
            uint8_t cmd[4] = { 0x00, (uint8_t)(0xb0 | page),
                               (uint8_t)(0x10 | (off >> 4)), (uint8_t)(off & 0x0f) };
            seg(cmd, 4);

            uint8_t data[9];
            data[0] = 0x40;
            memcpy(data + 1, row + off, 8);
            seg(data, 9);
        }
    }

    Entry e;
    e.name = "DEMO.BIN";
    e.path = "";
    e.size = (unsigned)out.size();
    pm_reset(&e.pm);
    pm_feed(&e.pm, out.data(), (int)out.size());

    s_list.push_back(e);
    Select((int)s_list.size() - 1);

    /* h5 的 demo 是"再点一次就多一份"，这里同样不查重 */
}

int Count() { return (int)s_list.size(); }

const char *NameAt(int i)
{
    if (i < 0 || i >= (int)s_list.size()) return "";
    return s_list[i].name.c_str();
}

unsigned SizeAt(int i)
{
    if (i < 0 || i >= (int)s_list.size()) return 0;
    return s_list[i].size;
}

int  Selected() { return s_sel; }

void Select(int i)
{
    if (i < 0 || i >= (int)s_list.size()) return;
    s_sel = i;
    rebuild_status();
}

void Step(int d)
{
    int n = (int)s_list.size();
    if (n == 0) return;
    int i = ((s_sel + d) % n + n) % n;
    Select(i);
}

void Unload()
{
    s_list.clear();
    s_sel = -1;
    s_playing = false;
    s_acc = 0.0;
    s_status[0] = 0;
}

// ===== 播放 =====

void SetPlaying(bool playing) { s_playing = playing; s_acc = 0.0; }
bool IsPlaying() { return s_playing; }

void SetFps(int fps)
{
    if (fps < 1) fps = 1;
    if (fps > 60) fps = 60;
    s_fps = fps;
}

int Fps() { return s_fps; }

void Tick(double dt)
{
    if (!s_playing || s_list.empty()) return;

    s_acc += dt;
    double period = 1.0 / (double)s_fps;

    /* 一帧里最多追 4 步，防止窗口被拖住之后一次跳几十帧 */
    int guard = 0;
    while (s_acc >= period && guard < 4) {
        s_acc -= period;
        Step(1);
        guard++;
    }
    if (s_acc >= period) s_acc = 0.0;
}

// ===== 当前那一份 =====

bool IsLoaded() { return cur() != nullptr; }

int Pixel(int x, int y)
{
    const Entry *e = cur();
    if (!e) return 0;

    /* x/y 是逻辑坐标；换成面板坐标再去问模型。
     * 与 host_sh1107.c 的 sh1107_page_bytes 互为反变换。 */
    int c, r;
    switch (s_rot) {
        case 90:  c = 127 - y; r = x;         break;
        case 180: c = 127 - x; r = 127 - y;   break;
        case 270: c = y;       r = 127 - x;   break;
        default:  c = x;       r = y;         break;
    }
    return pm_pixel(&e->pm, c, r);
}

void SetRotation(int rot)
{
    if (rot != 90 && rot != 180 && rot != 270) rot = 0;
    s_rot = rot;
    rebuild_status();
}

int Rotation() { return s_rot; }

const char *StatusLine() { return s_status; }

// ===== 状态表 =====

void GetStat(PanelStat *out)
{
    if (!out) return;
    const Entry *e = cur();
    if (!e) { memset(out, 0, sizeof(*out)); return; }

    const pm_t &pm = e->pm;
    out->on         = pm.on;
    out->contrast   = pm.contrast;
    out->addrMode   = pm.addrMode;
    out->page       = pm.page;
    out->col        = pm.col;
    out->startLine  = pm.startLine;
    out->segRemap   = pm.segRemap;
    out->comRemap   = pm.comRemap;
    out->inverse    = pm.inverse;
    out->entireOn   = pm.entireOn;
    out->mux        = pm.mux;
    out->offset     = pm.offset;
    out->chargePump = pm.chargePump;
    out->segs       = pm.segs;
    out->dataBytes  = pm.dataBytes;
    out->cmdBytes   = pm.cmdBytes;

    int lit = 0;
    for (int y = 0; y < 128; y++)
        for (int x = 0; x < 128; x++)
            if (pm_pixel(&pm, x, y)) lit++;
    out->litPixels = lit;
}

// ===== 命令流 =====

int TraceCount()
{
    const Entry *e = cur();
    return e ? e->pm.traceLen : 0;
}

void TraceAt(int i, int *isCmd, int *page, int *col, int *n,
             const unsigned char **bytes)
{
    const Entry *e = cur();
    if (!e || i < 0 || i >= e->pm.traceLen) return;

    if (isCmd) *isCmd = (e->pm.trace[i].t == 'c');
    if (page)  *page  = e->pm.trace[i].page;
    if (col)   *col   = e->pm.trace[i].col;
    if (n)     *n     = e->pm.trace[i].n;
    if (bytes) *bytes = e->pm.trace[i].bytes;
}

// ===== 对拍 =====

int LoadReference(const char *path, std::string *err)
{
    FILE *f = fopen(path, "rb");
    if (!f) { if (err) *err = "cannot open reference"; return 0; }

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
    const Entry *e = cur();
    if (!e || !s_hasRef) return 0;

    int tot = 0;
    int out = 0;

    for (int row = 0; row < 128; row++) {
        for (int col = 0; col < 128; col++) {
            int lx, ly;
            pm_to_logical(col, row, s_rot, &lx, &ly);

            int a = pm_gram_bit(&e->pm, col, row);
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
