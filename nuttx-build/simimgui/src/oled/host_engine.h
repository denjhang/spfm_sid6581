/* host_engine.h - 音频核心分派层：libsidplayfp 还是 WebSid，单选
 *
 * ## 形状
 *
 *     host_engine_*   这里，纯分派（没有状态、没有 SID 逻辑）
 *        ├── ls_engine_*   host_sidengine.cpp   原版 libsidplayfp + reSIDfp
 *        └── ws_engine_*   host_websid_engine.cpp  WebSid（Wothke）
 *
 * host_player.c / host_audio.c 只认这一层，所以换核心对它们透明。
 *
 * ## 为什么要有两个核心（不是重复造轮子）
 *
 * `.sid` 格式已经碎片化了，两个引擎各认一半：
 *
 *   PSID/RSID v1..v4   两个都认
 *   PSID/RSID v5       只有 libsidplayfp 认（官方多芯片，0x7A=config|count）
 *   PSID/RSID v4E      只有 WebSid 原生认（0x4E，Wothke 的私有格式）
 *
 * 所以"兼容文件为主"的正确做法是**两个都装上、让人选**，而不是把文件
 * 改写成其中一边能吃的形状。
 *
 * ## CORE_AUTO 的判据
 *
 * auto 模式下按文件头选：
 *   v4E（0x4E） → WebSid        （原生，不用改写）
 *   其它         → libsidplayfp （音质基准；v4E 之外它全认）
 */
#ifndef HOST_ENGINE_H
#define HOST_ENGINE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 音频核心（单选） */
enum
{
    HOST_CORE_AUTO = 0,   /* 按文件头选（默认） */
    HOST_CORE_LSFP = 1,   /* 强制 libsidplayfp（reSIDfp） */
    HOST_CORE_WEBSID = 2  /* 强制 WebSid */
};

#define HOST_CORE_N 3

/* 设置/读取用户选择。设置不影响正在播的曲子，要 host_engine_reload_hint()
 * 或者由 host_player 重开一次。 */
void host_engine_set_core(int core);
int  host_engine_get_core(void);

/* 实际**本次**用到的核心（HOST_CORE_LSFP / HOST_CORE_WEBSID），
 * 没在播时返回 -1。auto 解析结果看这里。 */
int host_engine_active_core(void);

/* 这个核心（已解析）能不能开这个文件。界面在"自动"里显示预测用。 */
int host_engine_core_can_open(int core, const char *path);
int host_engine_resolve_core(int core, const char *path);

/* ---- 与核心无关的播放接口（host_audio.c / host_player.c 用） ---- */

int    host_engine_open(const char *path, int subsong, int rate, int model,
                        char *err, size_t errlen);
void   host_engine_close(void);

/* 单声道取样本（老的接口，保持兼容）。多芯片时内部下混成 (L+R)/2。 */
size_t host_engine_fill(short *buf, size_t frames);

/* 立体声取样本：写 2*frames 个 short（L,R 交织），返回**帧数**。
 * 两个核心都按文件头的声像/固定矩阵算好了左右，这里原样送出 ——
 * 声卡是立体声时用这个，才能真的听到 3SID/4SID 的 LR 分布。 */
size_t host_engine_fill_stereo(short *buf, size_t frames);
double host_engine_elapsed(void);
int    host_engine_ended(void);
int    host_engine_pal(void);
double host_engine_frame_ms(void);
int    host_engine_model(void);
int    host_engine_header_model(void);
int    host_engine_sid_chips(void);
int    host_engine_chip_model(int chip);
int    host_engine_chip_header_model(int chip);
const char *host_engine_md5(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_ENGINE_H */
