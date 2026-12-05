/* rp23xx_sid_hw.h - SID 6581 硬件层（NuttX 版），接口同 rp2350/src/sid_hw.h。
 *
 * 这里只认"SID 怎么被写"，不认"谁在写、什么时候写"。上层是
 * rp23xx_sid_source.c（回放）或任何以后想直接点一个寄存器的 APP。
 */
#ifndef RPFM_NUTTX_SID_HW_H
#define RPFM_NUTTX_SID_HW_H

#include <stdint.h>
#include <stdbool.h>

/* PHI2 目标频率。PAL 6581 要吃 985248 Hz（C64 的 17.734475 MHz / 18），
 * NTSC 是 1022727 Hz。用 1 MHz 晶振会让每首 PAL 曲子高 25.7 音分。 */

#define PHI2_HZ_PAL   985248.0f
#define PHI2_HZ_NTSC  1022727.0f

/* 板级接线。全部由调用方在 sid_hw_init() 时给出。 */

typedef struct
{
  uint8_t bus_base;   /* D0-D7 / WR# / RD# / A0 连续 11 根 */
  uint8_t cs_base;    /* CS0#, CS1# 连续 2 根 */
  uint8_t dir_pin;    /* 74LVC245 方向：1 = RP2350 -> 总线 */
  uint8_t phi2_pin;   /* SID pin 8 */
  uint8_t ic_pin;     /* IC# 复位，低有效 */
} sid_pins_t;

void sid_hw_init(const sid_pins_t *pins);

/* 一次完整的 SID 寄存器写。只在 Core 1 的总线独占期调用。 */
void sid_hw_write(uint8_t addr, uint8_t data);

void sid_hw_clear_all(void);
void sid_hw_ic_reset(void);

/* /CS 低电平窗口宽度，单位 PHI2 周期（1..32）。 */
void     sid_hw_set_hold(uint32_t cycles);
uint32_t sid_hw_hold_max(void);

/* false = PAL 985248 Hz，true = NTSC 1022727 Hz。 */
void sid_hw_set_ntsc(bool ntsc);

/* 每次写成功后回调一次，给 LED 表用。传 NULL 注销。 */
void sid_hw_set_activity_cb(void (*cb)(uint8_t addr, uint8_t data));

/* 多片用 */
void sid_hw_cs_select(uint8_t slot);

#endif /* RPFM_NUTTX_SID_HW_H */
