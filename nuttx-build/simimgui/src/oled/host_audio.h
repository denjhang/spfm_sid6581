/* host_audio.h - 模拟器的声音输出（PC 独有，板端没有这一层） */
#ifndef HOST_AUDIO_H
#define HOST_AUDIO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 打开 waveOut + reSIDfp 渲染器。clock_hz 来自曲子的 PAL/NTSC 判定。
 * 返回 0 = 成功，-1 = 没有可用设备（此时静默播放，屏幕照常动）。 */
int host_audio_open(double clock_hz, int model8580);

void host_audio_close(void);

/* 换子曲时清空：同步清渲染器与队列。 */
void host_audio_reset(void);

/* 一帧内收到的寄存器写，按时间顺序喂进来（和写 host_sidstate 同一批）。 */
void host_audio_write(uint8_t reg, uint8_t val);

/* 渲染 `frames` 个 44.1 kHz 样本（= 这一帧的时长）并压进播放队列。 */
void host_audio_render(size_t frames);

int host_audio_is_open(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_AUDIO_H */
