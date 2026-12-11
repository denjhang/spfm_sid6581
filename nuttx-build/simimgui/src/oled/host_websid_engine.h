/* host_websid_engine.h - 音频核心 B：WebSid
 *
 * 一个 .sid 播放引擎的最小接口，形状和 ls_engine_* 一一对应，方便
 * host_engine.c 无脑分派。实现说明见 host_websid_engine.cpp。
 *
 * 这一层只被 host_engine.c 调用；界面和播放器不直接用它。
 */
#ifndef HOST_WEBSID_ENGINE_H
#define HOST_WEBSID_ENGINE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int    ws_engine_open(const char *path, int subsong, int rate, int model,
                      char *err, size_t errlen);
void   ws_engine_close(void);
size_t ws_engine_fill(short *buf, size_t frames);
/* 立体声版：写 2*frames 个 short（L,R 交织），返回帧数。
 * v4E 扩展格式的 _target_chan 声像在这里才留得住。 */
size_t ws_engine_fill_stereo(short *buf, size_t frames);
double ws_engine_elapsed(void);
int    ws_engine_ended(void);
int    ws_engine_pal(void);
double ws_engine_frame_ms(void);
int    ws_engine_model(void);
int    ws_engine_header_model(void);
int    ws_engine_sid_chips(void);
int    ws_engine_chip_model(int chip);
int    ws_engine_chip_header_model(int chip);
const char *ws_engine_md5(void);

/* 这个核心能开这个文件吗（只读文件头，不解引用引擎全局）。
 * WebSid 不认官方 v5（0x7A 的位含义和它期望的 v3/v4 地址字段冲突）。 */
int ws_engine_can_open(const char *path);

/* "自动"用：这一首是不是该优先交给 WebSid。
 *
 * 判据是 digi 的**实现方式**，不是文件头 —— libsidplayfp/reSIDfp 不做
 * FM / PWM 两类 digi 重建（会退化成噪声），WebSid 做。
 * 内部临时开一个实例喂最多 60 帧（实测 ≤257 ms），判完即销毁。
 * 返回 1 = 该用 WebSid（FM/PWM/PWMT digi），0 = 交给 libsidplayfp。 */
int ws_engine_prefers_websid(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* HOST_WEBSID_ENGINE_H */
