/* rp23xx_led.h - WS2812 状态灯（对齐 rp2350 v1.9）。
 *
 * 四个灯：绿/蓝/黄 = 三个声部的 sustain×gate，红 = $D415-$D418 的写入密度。
 * 细节和"为什么"在 rp23xx_led.c 的文件头。
 */
#ifndef RPFM_NUTTX_LED_H
#define RPFM_NUTTX_LED_H

#include <stdint.h>

/* 装 PIO、点亮一次（全灭），并起一个 20 ms 的线程算电平。
 * 在 Core 0 上调用，必须在 sid 硬件起来之后（它只用到 PIO2 和 GPIO16）。 */

int rp23xx_led_start(void);

/* Core 1 调用：每写一个 SID 寄存器进来一次。不能阻塞。 */

void ws_sid_activity(uint8_t addr, uint8_t data);

#endif /* RPFM_NUTTX_LED_H */
