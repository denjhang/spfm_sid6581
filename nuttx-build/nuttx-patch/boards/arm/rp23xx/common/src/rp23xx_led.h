/* rp23xx_led.h - WS2812 状态灯（对齐 rp2350 v1.9）。
 *
 * 四个灯：绿/蓝/黄 = 三个声部的 sustain×gate，红 = $D415-$D418 的写入密度。
 * 细节和"为什么"在 rp23xx_led.c 的文件头。
 */
#ifndef RPFM_NUTTX_LED_H
#define RPFM_NUTTX_LED_H

#include <stdint.h>

/* 装 PIO（PIO2 / GPIO16），点亮一次（全灭），并把 20 ms 的采样节拍登记
 * 到 Core 1 的 sched 里。
 *
 * 在 Core 0 上调用，**必须在 rp23xx_core1_start() 之前** —— 它只是往
 * sched 的静态源表里追加一项，Core 1 一跑起来就读这张表。 */

int rp23xx_led_start(void);

/* Core 1 调用：每写一个 SID 寄存器进来一次。不能阻塞。 */

void ws_sid_activity(uint8_t addr, uint8_t data);

/* 诊断，`/dev/core1` 会打出来。
 *
 *   g_led_fires         采样了几拍（稳态约 50/s）
 *   g_led_max_span_us   最长的一次实际采样间隔 —— 这是"灯跟得准不准"的
 *                       直接证据：贴着 20000 就是对上了，被 park 去擦
 *                       flash 时会跳。v1.16 用 nanosleep 时这里会看到
 *                       20000/30000 交替，那就是偏差的来源。
 *   g_led_skips         上一帧还没发完而放弃的帧数，正常应为 0 */

extern volatile uint32_t g_led_fires;
extern volatile uint32_t g_led_max_span_us;
extern volatile uint32_t g_led_skips;

#endif /* RPFM_NUTTX_LED_H */
