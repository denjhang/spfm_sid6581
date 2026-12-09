/* host_sidengine.h - 模拟器的声音和琴键，全部来自原版 libsidplayfp
 *
 * 只用公开 API：
 *
 *   sidplayfp::config()  ->  SidConfig{frequency, INTERPOLATE, ReSIDfpBuilder}
 *   sidplayfp::load()    ->  SidTune
 *   sidplayfp::initMixer(true)
 *   sidplayfp::play(5000) / mix()      -> 声音
 *   sidplayfp::getSidStatus(0, regs)   -> 屏幕上钢琴 / 音量条要的寄存器
 *
 * 没有录制、没有事件队列、没有第二个 reSIDfp、没有时间戳换算。
 * 硬件那条路（src/sid_lsfp.cpp 的寄存器流）和这里完全无关。
 */
#ifndef HOST_SIDENGINE_H
#define HOST_SIDENGINE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 打开一首 .sid。subsong 0 基；rate 采样率。
 * model: -1 = 跟随 .sid 文件头（推荐），0 = 强制 MOS6581，1 = 强制 MOS8580。
 * 返回 0 成功，-1 失败（err 里是 libsidplayfp 自己的错误串）。 */
int host_engine_open(const char *path, int subsong, int rate, int model,
                     char *err, size_t errlen);

void host_engine_close(void);

/* 需要多少帧就生成多少帧（设备线程调用）。返回实际写入的帧数，
 * 曲子结束或出错时可能小于请求值。 */
size_t host_engine_fill(short *buf, size_t frames);

/* 已经播放的秒数，直接取 engine.time()，不是自己数样本。 */
double host_engine_elapsed(void);

/* 一首曲子跑到头了（getSidStatus 拿不到 / play 报错）。 */
int host_engine_ended(void);

/* 当前曲子的 PAL/NTSC 和一帧时长，界面上显示用。 */
int    host_engine_pal(void);
double host_engine_frame_ms(void);

/* 实际选中的 SID 模型（libsidplayfp 的 info()，不是入参）：
 * 0 = MOS6581，1 = MOS8580，-1 = 未知。 */
int host_engine_model(void);

/* 本曲用了几块 SID（installedSIDs()，含主芯片）。
 * PSID v3 最多 2 块、v4 最多 3 块；我们的共享内存按 4 块设计。 */
int host_engine_sid_chips(void);

/* 第 chip 块芯片实际选中的 / 文件头声明的模型。
 * 0 = MOS6581，1 = MOS8580，-1 = 未知。 */
int host_engine_chip_model(int chip);
int host_engine_chip_header_model(int chip);

/* .sid 文件头自己声明的模型：0 / 1 / -1（没写）。 */
int host_engine_header_model(void);

/* 曲子的 MD5（libsidplayfp 自己算，32 个十六进制字符 + NUL）。
 * 用来查 HVSC 的 Songlengths.md5 / STIL.txt。没有曲子时返回空串。 */
const char *host_engine_md5(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_SIDENGINE_H */
