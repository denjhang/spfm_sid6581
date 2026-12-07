/* host_audio.h - 模拟器的声音输出（只抄 libvgm 的两个后端）
 *
 * 抄的是 libvgm 的 AudDrv_WinMM.c / AudDrv_DSound.cpp 里真正干活的部分，
 * 不带它的 AudioStream.c 框架和 OS 包装层。见 host_audio.c 开头。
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
 * 返回 0 = 成功，-1 = 打不开（静音，屏幕照常跑）。 */
int host_audio_open(double clock_hz, int model8580, int backend, void *hwnd);

void host_audio_close(void);

/* 换曲：清渲染器和事件队列，新流的时间轴接在现在之后 50 ms。 */
void host_audio_reset(void);

/* 投递一次寄存器写。t_ms 是这条写在当前流里的时间。
 * 音频线程按样本计数消费，**播放线程永不阻塞**。 */
void host_audio_write(double t_ms, uint8_t reg, uint8_t val);

int host_audio_is_open(void);
int host_audio_backend(void);
unsigned host_audio_dropped(void);

#ifdef __cplusplus
}
#endif

#endif
