/* host_engine.c - 两个音频核心的分派层
 *
 * 这里没有 SID 逻辑，只有一张 switch。选哪个核心由 host_engine.h 的
 * 三个取值决定，AUTO 按文件头判断。
 */
#include <stdio.h>
#include <string.h>

#include "host_engine.h"
#include "host_chips.h"
#include "host_sidengine.h"
#include "host_websid_engine.h"

static int s_core     = HOST_CORE_AUTO;   /* 用户选择 */
static int s_active   = -1;               /* 本次实际用的 */

/* digi 判定的单条路径缓存。
 *
 * AUTO 下判一首歌要不要走 WebSid，必须真的跑一小段 WebSid 的
 * DigiDetector（实测 ≤257 ms）。切曲时跑一次可以接受，但同一首会被问
 * 好几次（界面显示、重新 open、切回来），所以记住上一次的结论。
 * 只留一条：播放是顺序的，命中率已经足够。 */
static char s_digi_path[512];
static int  s_digi_hit;

static int digi_prefers_websid(const char *path)
{
    if (s_digi_path[0] != '\0' && strcmp(s_digi_path, path) == 0)
        return s_digi_hit;

    s_digi_hit = ws_engine_prefers_websid(path);
    snprintf(s_digi_path, sizeof s_digi_path, "%s", path);

    return s_digi_hit;
}

void host_engine_set_core(int core)
{
    if (core < 0 || core >= HOST_CORE_N) core = HOST_CORE_AUTO;
    s_core = core;
}

int host_engine_get_core(void)   { return s_core; }
int host_engine_active_core(void) { return s_active; }

int host_engine_core_can_open(int core, const char *path)
{
    host_chips_t hc;

    if (path == NULL) return 0;

    switch (core) {
    case HOST_CORE_LSFP:
        /* libsidplayfp 3.2.0 认 1..5；v4E 由 ls_engine 在内存里改写，
         * 所以它**什么都能开** —— 前提是文件头我们解析得出来。 */
        return host_chips_parse_file(path, &hc) == 0;

    case HOST_CORE_WEBSID:
        return ws_engine_can_open(path);

    default:
        return host_chips_parse_file(path, &hc) == 0;
    }
}

int host_engine_resolve_core(int core, const char *path)
{
    host_chips_t hc;
    int parsed;

    if (core == HOST_CORE_LSFP)   return HOST_CORE_LSFP;
    if (core == HOST_CORE_WEBSID) return HOST_CORE_WEBSID;

    parsed = (path != NULL) && (host_chips_parse_file(path, &hc) == 0);

    /* AUTO 三档：
     *
     *   1. v4E（0x4E）           -> WebSid，原生认，不用改写
     *   2. FM / PWM 类 digi      -> WebSid（reSIDfp 不做这两类的重建，
     *                               在它那里会退化成噪声）
     *   3. 其余                   -> libsidplayfp（音质基准）
     *
     * 第 2 条是用户 2026-12-12 报的：
     *   sid/wave/Vicious_SID_2-15638Hz.sid 在 WebSid 下明显更好，
     *   但以前 AUTO 只看文件头，它是普通 RSID v2，被判给了 libsidplayfp。
     *
     * 判定要真跑一小段 WebSid（实测 ≤257 ms），所以结果按路径缓存 ——
     * 同一首选第二次（比如切回来、或者界面反复问）不再跑。 */
    if (parsed && hc.is_v4e) return HOST_CORE_WEBSID;

    if (path != NULL && !(parsed && hc.is_v5))
        return digi_prefers_websid(path) ? HOST_CORE_WEBSID : HOST_CORE_LSFP;

    return HOST_CORE_LSFP;
}

int host_engine_open(const char *path, int subsong, int rate, int model,
                     char *err, size_t errlen)
{
    int core = ls_engine_hardware() ? HOST_CORE_LSFP : host_engine_resolve_core(s_core, path);
    int r;

    if (err && errlen) err[0] = 0;

    if (core == HOST_CORE_WEBSID) {
        r = ws_engine_open(path, subsong, rate, model, err, errlen);
        if (r == 0) { s_active = HOST_CORE_WEBSID; return 0; }

        /* WebSid 打不开（例如官方 v5）→ 退回 A。
         *
         * **即便用户显式选了 WebSid 也退**：不给声音比给错声音好，
         * 而且界面那行 "libsidplayfp 可 / WebSid 不可" 已经提前告诉
         * 用户为什么。退回后 err 里留着 WebSid 的原因，日志能看到。 */
        {
            char ws_err[256] = { 0 };

            snprintf(ws_err, sizeof ws_err, "%s", err ? err : "");
            r = ls_engine_open(path, subsong, rate, model, err, errlen);
            if (r == 0) {
                s_active = HOST_CORE_LSFP;
                /* 把退回原因留在 err 里但不算失败 —— 调用方只在 r != 0 时用它 */
                (void)ws_err;
                return 0;
            }
            return -1;
        }
    }

    r = ls_engine_open(path, subsong, rate, model, err, errlen);
    if (r == 0) s_active = HOST_CORE_LSFP;
    else        s_active = -1;

    return r;
}

void host_engine_close(void)
{
    ws_engine_close();
    ls_engine_close();
    s_active = -1;
}

size_t host_engine_fill(short *buf, size_t frames)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_fill(buf, frames);
    case HOST_CORE_LSFP:   return ls_engine_fill(buf, frames);
    default:               return 0;
    }
}

size_t host_engine_fill_stereo(short *buf, size_t frames)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_fill_stereo(buf, frames);
    case HOST_CORE_LSFP:   return ls_engine_fill_stereo(buf, frames);
    default:               return 0;
    }
}

double host_engine_elapsed(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_elapsed();
    case HOST_CORE_LSFP:   return ls_engine_elapsed();
    default:               return 0.0;
    }
}

int host_engine_ended(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_ended();
    case HOST_CORE_LSFP:   return ls_engine_ended();
    default:               return 1;
    }
}

int host_engine_pal(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_pal();
    case HOST_CORE_LSFP:   return ls_engine_pal();
    default:               return 1;
    }
}

double host_engine_frame_ms(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_frame_ms();
    case HOST_CORE_LSFP:   return ls_engine_frame_ms();
    default:               return 19.96;
    }
}

int host_engine_model(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_model();
    case HOST_CORE_LSFP:   return ls_engine_model();
    default:               return -1;
    }
}

int host_engine_header_model(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_header_model();
    case HOST_CORE_LSFP:   return ls_engine_header_model();
    default:               return -1;
    }
}

int host_engine_sid_chips(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_sid_chips();
    case HOST_CORE_LSFP:   return ls_engine_sid_chips();
    default:               return 0;
    }
}

int host_engine_chip_model(int chip)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_chip_model(chip);
    case HOST_CORE_LSFP:   return ls_engine_chip_model(chip);
    default:               return -1;
    }
}

int host_engine_chip_header_model(int chip)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_chip_header_model(chip);
    case HOST_CORE_LSFP:   return ls_engine_chip_header_model(chip);
    default:               return -1;
    }
}

const char *host_engine_md5(void)
{
    switch (s_active) {
    case HOST_CORE_WEBSID: return ws_engine_md5();
    case HOST_CORE_LSFP:   return ls_engine_md5();
    default:               return "";
    }
}
