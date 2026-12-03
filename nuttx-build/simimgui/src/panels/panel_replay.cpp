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

} // namespace PanelReplay
