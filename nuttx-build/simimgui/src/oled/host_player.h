/* host_player.h - 模拟器的播放控制（开曲 / 换曲 / 进度）
 *
 * 声音和寄存器都来自原版 libsidplayfp（host_sidengine.cpp），这里只做
 * 控制。板上是 rpfm_rxreport 做同一件事，两条路互不相干。
 */
#ifndef HOST_PLAYER_H
#define HOST_PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

/* 打开并开始播放（独立线程）。subsong 0 基。返回 0 成功。 */
int  host_player_open(const char *path, int subsong);
void host_player_stop(void);
void host_player_output(int hardware);
int host_player_packet(unsigned char *dst, int capacity, int *command);

int  host_player_is_playing(void);
int  host_player_subsong(void);

/* 子曲 +1 / -1 */
void host_player_next_subsong(int delta);

/* 直接播某一个子曲（0 基）。板端子曲列表
 * 按 SW 时走这条。 */
void host_player_play_subsong(int subsong);

/* 按当前路径 + 当前子曲重开一遍（不换曲）。换 SID 模型 / 音频后端后
 * 立刻生效用 —— 这两项都是初始化参数。 */
void host_player_reload(void);

/* 文件列表里按 SW：直接跳到当前目录第 idx 首（0 基，目录扫描顺序）。 */
void host_player_play_file_at(int idx);

/* 音频后端：0 = WinMM(waveOut)，1 = DirectSound。默认 WinMM。
 * 从设置里改，正在播放时切换会重开输出。 */
void host_player_set_backend(int backend);
int  host_player_get_backend(void);

/* SID 芯片模型：-1 = 跟随 .sid 文件头（**默认**），0 = 强制 MOS6581，
 * 1 = 强制 MOS8580。
 *
 * 默认跟随文件头，是因为 HVSC 61157 首里有 25542 首声明 8580，
 * 一刀切 6581 会把这些曲子的音色弄错。
 *
 * 模型是 libsidplayfp 初始化时定死的，所以改了只对**下一首**生效 ——
 * 想立刻听差别就 host_player_reload()。 */
void host_player_set_model(int model);
int  host_player_get_model(void);

/* 正在播的这首：文件头声明的模型 / 实际选中的模型。
 * 0 = MOS6581，1 = MOS8580，-1 = 未知/没在播。 */
int  host_player_header_model(void);
int  host_player_used_model(void);

/* ---- 音频核心（单选）----
 *
 *   HOST_CORE_AUTO(0)    按文件头选：v4E -> WebSid，其它 -> libsidplayfp
 *   HOST_CORE_LSFP(1)    强制 libsidplayfp（reSIDfp，音质基准）
 *   HOST_CORE_WEBSID(2)  强制 WebSid（原生认 v4E）
 *
 * 和 backend/model 一样是初始化参数，改了要 host_player_reload() 才生效。
 * host_player_active_core() 报的是**本次**真用的那个（自动模式的解析结果）。 */
void host_player_set_core(int core);
int  host_player_get_core(void);
int  host_player_active_core(void);

/* 用户选的那个核心在这个文件上会落到谁；-1 = 解析不出来。 */
int  host_player_resolve_core(const char *path);

/* 这个核心能不能开这个文件（界面把不能选的灰掉）。 */
int  host_player_core_can_open(int core, const char *path);

/* 正在播（或上一次播）的文件路径。 */
const char *host_player_current_path(void);

/* 主窗口句柄（DirectSound 的 SetCooperativeLevel 要用）。
 * main.cpp 建完窗口就调一次。 */
void host_player_set_hwnd(void *hwnd);

/* 把板端 nav 环里的旋钮意图取出来执行（主循环每帧调一次） */
void host_player_pump_nav(void);

#ifdef __cplusplus
}
#endif

#endif /* HOST_PLAYER_H */
