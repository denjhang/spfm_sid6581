/* host_sidengine.h - 音频核心 A：原版 libsidplayfp（reSIDfp）
 *
 * 这是两个核心中的默认那个。走的是上游公开 API，一个字没改：
 *
 *   sidplayfp::config()  ->  SidConfig{frequency, INTERPOLATE, ReSIDfpBuilder}
 *   sidplayfp::load()    ->  SidTune
 *   sidplayfp::initMixer(true)
 *   sidplayfp::play(5000) / mix()      -> 声音
 *   sidplayfp::getSidStatus(0, regs)   -> 屏幕上钢琴 / 音量条要的寄存器
 *
 * 没有录制、没有事件队列、没有第二个 reSIDfp、没有时间戳换算。
 * 硬件那条路（src/sid_lsfp.cpp 的寄存器流）和这里完全无关。
 *
 * ## 为什么函数叫 ls_engine_*
 *
 * 现在有两个音频核心由 `host_engine.h` 那层分派，这里导出的是
 * **ls_engine_***（ls = libsidplayfp），免得和 ws_engine_* 撞名。
 *
 * ## PSID v4E（0x4E）
 *
 * 上游只认 1..5，碰到 0x4E 直接 `Unsupported PSID version`。这里在
 * `ls_engine_open()` 里把 v4E 缓冲区在**内存中**改写成 v5 再交给 SidTune，
 * 盘上一个字节都不动（规则见 host_v4e.c）。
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
int ls_engine_open(const char *path, int subsong, int rate, int model,
                   char *err, size_t errlen);

void ls_engine_close(void);
void ls_engine_output(int hardware);
int ls_engine_hardware(void);
int ls_engine_packet(unsigned char *dst, int capacity, int *command);

/* 需要多少帧就生成多少帧（设备线程调用）。返回实际写入的帧数，
 * 曲子结束或出错时可能小于请求值。
 *
 * 单声道版：多芯片时取 (L+R)/2；单芯片原样（等于 lsfpref）。
 * 声卡是立体声时用 ls_engine_fill_stereo()。 */
size_t ls_engine_fill(short *buf, size_t frames);

/* 立体声版：写 2*frames 个 short（L,R 交织），返回帧数。
 * libsidplayfp 按 2SID/3SID 固定矩阵或 v5 panning 算出的左右原样送出。 */
size_t ls_engine_fill_stereo(short *buf, size_t frames);

/* 已经播放的秒数。 */
double ls_engine_elapsed(void);

/* 一首曲子跑到头了。 */
int ls_engine_ended(void);

/* 当前曲子的 PAL/NTSC 和一帧时长。 */
int    ls_engine_pal(void);
double ls_engine_frame_ms(void);

/* 实际选中的 SID 模型（libsidplayfp 的 info()，不是入参）：
 * 0 = MOS6581，1 = MOS8580，-1 = 未知。 */
int ls_engine_model(void);

/* 本曲用了几块 SID（installedSIDs()，含主芯片）。 */
int ls_engine_sid_chips(void);

/* 第 chip 块芯片实际选中的 / 文件头声明的模型。 */
int ls_engine_chip_model(int chip);
int ls_engine_chip_header_model(int chip);

/* .sid 文件头自己声明的模型：0 / 1 / -1（没写）。 */
int ls_engine_header_model(void);

/* 曲子的 MD5（32 个十六进制字符 + NUL）。 */
const char *ls_engine_md5(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_SIDENGINE_H */
