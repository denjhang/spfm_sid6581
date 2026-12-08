/* sim_clock.h - 高精度时钟与等待（照抄 RPFM 的做法） */
#ifndef SIM_CLOCK_H
#define SIM_CLOCK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一次性初始化：timeBeginPeriod(1) + 建高精度 waitable timer。
 * 可重复调用。退出时可以调 sim_clock_shutdown（不调也行）。 */
void sim_clock_init(void);
void sim_clock_shutdown(void);

/* 单调微秒时钟（QPC，整数运算，无漂移）。 */
int64_t sim_now_us(void);

/* 等到绝对时刻 deadline_us。两级等待：粗睡到剩 1 ms，再高精度收尾。
 * 到点或超时立即返回，不会提前返回。 */
void sim_wait_until_us(int64_t deadline_us);

#ifdef __cplusplus
}
#endif

#endif /* SIM_CLOCK_H */
