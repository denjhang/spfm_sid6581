/* host_player.h - 模拟器的播放器（libsidplayfp 驱动）
 *
 * 它把一首 .sid 每帧的寄存器写灌进 host_sidstate，于是 oled_ui 的
 * Status 页能画出真的钢琴键和音量条。板上是 rpfm_rxreport 做同一件事。
 */
#ifndef HOST_PLAYER_H
#define HOST_PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

/* 打开并开始播放（独立线程）。subsong 0 基。返回 0 成功。 */
int  host_player_open(const char *path, int subsong);
void host_player_stop(void);

int  host_player_is_playing(void);
int  host_player_subsong(void);

/* 子曲 +1 / -1 */
void host_player_next_subsong(int delta);

/* 音频后端：0 = WinMM(waveOut)，1 = DirectSound。默认 WinMM。
 * 从设置里改，正在播放时切换会重开输出。 */
void host_player_set_backend(int backend);
int  host_player_get_backend(void);

/* 主窗口句柄（DirectSound 的 SetCooperativeLevel 要用）。
 * main.cpp 建完窗口就调一次。 */
void host_player_set_hwnd(void *hwnd);

/* 音频因队列满丢掉的写次数（正常 0）。 */
unsigned host_player_audio_dropped(void);

/* 把板端 nav 环里的旋钮意图取出来执行（主循环每帧调一次） */
void host_player_pump_nav(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_PLAYER_H */
