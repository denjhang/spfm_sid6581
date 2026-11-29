/*
 * sid_hw.h - SID 6581 的硬件层：一个寄存器写、IC# 复位、清全部寄存器。
 *
 * 这里只认"SID 怎么被写"，不认"谁在写、什么时候写"。上层是
 * sid_source.c（回放）或任何以后想直接点一个寄存器的 APP —— 它们都是通过
 * sid_hw_ops 注入或直接调用这几个函数，而不是自己去摸 PIO。
 *
 * 为什么单独一个文件
 * ------------------
 * 这几个函数是整棵树里唯一知道"PIO 状态机 + 74LVC245 方向 + IC# 引脚 +
 * 12 个 PHI2 周期的 /CS 窗口"这套硬件细节的地方。把它们的知识写在 main.c
 * 里，换板子、换电平转换、甚至把 SID 换成第二颗芯片，改动就散落在 800 行
 * 里。收成一个模块之后，改硬件只改这一个文件。
 */
#ifndef RPFM_SID_HW_H
#define RPFM_SID_HW_H

#include <stdint.h>
#include <stdbool.h>
#include "hardware/pio.h"

/* 板级接线。全部由调用方在 sid_hw_init() 时给出，模块自己不写死引脚号 ——
 * 下一版加了屏幕/触摸/编码器之后引脚会变，那时候只改 main.c 的一张表。 */
typedef struct {
    uint8_t bus_base;   /* D0-D7 / WR# / RD# / A0 连续 11 根 */
    uint8_t cs_base;    /* CS0#, CS1# 连续 2 根 */
    uint8_t dir_pin;    /* 74LVC245 方向：1 = RP2350 -> 总线 */
    uint8_t phi2_pin;   /* SID pin 8 */
    uint8_t ic_pin;     /* IC# 复位，低有效 */
} sid_pins_t;

/* 初始化 PIO 总线、/CS、PHI2 与 GPIO。在 Core 0 上、USB 起来之前调用。 */
void sid_hw_init(const sid_pins_t *pins);

/* 一次完整的 SID 寄存器写（地址相位 + 数据相位，/CS 保持 s_hold 个 PHI2
 * 周期）。只在 Core 1 的总线独占期调用。 */
void sid_hw_write(uint8_t addr, uint8_t data);

/* 清 $00-$18。IC# 复位之后芯片内部寄存器是未知的，必须先清零。 */
void sid_hw_clear_all(void);

/* IC# 100 ms 脉冲。慢，只在换曲（CMD_RESET）时用，曲目边界用不到。 */
void sid_hw_ic_reset(void);

/* /CS 低电平窗口宽度，单位是 PHI2 周期（1..32）。这是决定"写入是否被芯片
 * 吃进去"的那个旋钮，digi 鼓点全靠它。 */
void     sid_hw_set_hold(uint32_t cycles);
uint32_t sid_hw_hold_max(void);

/* PHI2 切换：false = PAL 985248 Hz，true = NTSC 1022727 Hz。 */
void sid_hw_set_ntsc(bool ntsc);

/* 每次寄存器写成功后回调一次，给 LED 表用。传 NULL 注销。
 * 放在这里而不是让 sid_hw 直接调 LED 模块，是因为 LED 是展示层 —— 它不该
 * 被总线层依赖。 */
void sid_hw_set_activity_cb(void (*cb)(uint8_t addr, uint8_t data));

/* 给遗留的 YM/AY 通路用：总线 PIO 与 SM，以及 /CS 选择。 */
PIO  sid_hw_bus_pio(void);
uint sid_hw_bus_sm(void);
void sid_hw_cs_select(uint8_t slot);

#endif /* RPFM_SID_HW_H */
