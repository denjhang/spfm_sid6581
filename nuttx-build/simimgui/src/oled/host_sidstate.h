/* host_sidstate.h - 模拟器的板端共享内存替身（见 host_sidstate.c）
 *
 * 这个头只给**模拟器自己**的 C/C++ 文件用；板上的 oled_ui.c 不认识它，
 * 它走的是 open("/dev/mirrorshm") + ioctl 那条真接口。
 */
#ifndef HOST_SIDSTATE_H
#define HOST_SIDSTATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct mshm_s;

void host_sidstate_init(void);
struct mshm_s *host_sidstate_get(void);

/* ioctl(MIRRORIOC_GETBUF) 的实现：*out = &shm */
int host_sidstate_getbuf(void *out);

/* libsidplayfp 每写一条 $D400..$D41F 就调一次 */
void host_sidstate_write(uint8_t reg, uint8_t val);

/* 同上，但指定第几块芯片（0 = 主芯片）。多芯片曲子用这条。 */
void host_sidstate_write_chip(int chip, uint8_t reg, uint8_t val);

void host_sidstate_clear_regs(void);

/* 本曲用了几块 SID（1..MSHM_SID_CHIPS）以及每块型号
 * （0=MOS6581 1=MOS8580 -1=文件头没写）。 */
void host_sidstate_set_chips(int n, const int *models);

/* 切曲 / 切子曲时调一次 */
void host_sidstate_set_song(const char *title, const char *dirname,
                            int subsong_cur, int subsong_n,
                            int file_cur, int file_n);

/* 曲目本身的属性，显示在播放器页顶部那一行：
 *   format 0=PSID 1=RSID -1=未知
 *   speed  0=VBI 1=CIA -1=未知
 * （型号按芯片分开存，见 host_sidstate_set_chips。） */
void host_sidstate_set_tune_info(int format, int speed);

/* digi 类型（WebSid 的 DigiDetector 分类，板端那一行 "FM digi" 用）：
 *   -1 = 未知（没播 / 当前核心不是 WebSid）
 *    0 NONE / 1 D418 / 2 M418 / 3 FM / 4 PWM / 5 PWMT
 * rate 是 digi 采样率 Hz，0 = 未知。 */
void host_sidstate_set_digi(int type, unsigned rate);

/* 文件列表（同目录下所有 .sid 的名字，去掉扩展名）。 */
void host_sidstate_set_file_list(const char *const *names, int n);

/* 子曲名列表（HVSC STIL + Songlengths 查出来的）。n = 0 表示没有资料。 */
void host_sidstate_set_subsongs(const char *const *names,
                                const uint16_t *len_s, int n);

/* 时间：模拟器里 tz_off_min 由播放面板给，秒数取 PC 当前时间 */
void host_sidstate_set_time(int32_t tz_off_min);

/* 进度条：已放 elapsed_s 秒 / 目标 len_s 秒。 */
void host_sidstate_set_progress(int elapsed_s, int len_s);

/* 请求界面走到播放器页（等价于主板写 shm->ui_req）。
 * oled_ui 会按操作逻辑走：退页 -> 转轮播 -> 按 OK，全套动画。 */
void host_sidstate_request_player(void);

/* 板上回传的旋钮意图（模拟器里用来验证"旋钮能控制上位机"） */
int host_sidstate_nav_pop(uint8_t *op, int16_t *arg);

#ifdef __cplusplus
}
#endif

#endif /* HOST_SIDSTATE_H */
