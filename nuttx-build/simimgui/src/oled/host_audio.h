/* host_audio.h - 模拟器声音输出：只把 host_sidengine 生成的 PCM 送给声卡
 *
 * 这里没有 SID 逻辑，也没有节拍。速度由声卡时钟决定：驱动线程每发现一块
 * 缓冲播完，就向 host_sidengine 要一块新的。见 host_audio.c 开头。
 */
#ifndef HOST_AUDIO_H
#define HOST_AUDIO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_AUDIO_BACKEND_WINMM   0   /* waveOut */
#define HOST_AUDIO_BACKEND_DSOUND  1   /* DirectSound */

/* 打开输出。hwnd 只有 DirectSound 用（SetCooperativeLevel）。
 * 引擎必须已经由 host_engine_open() 打开。返回 0 = 成功。 */
int host_audio_open(int backend, void *hwnd);

void host_audio_close(void);

int host_audio_is_open(void);
int host_audio_backend(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_AUDIO_H */
