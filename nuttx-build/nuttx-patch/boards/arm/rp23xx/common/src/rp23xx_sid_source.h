/* rp23xx_sid_source.h - SID 回放源（NuttX 版），接口同 rp2350/src/sid_source.h。 */
#ifndef RPFM_NUTTX_SID_SOURCE_H
#define RPFM_NUTTX_SID_SOURCE_H

#include <stdint.h>
#include <stdbool.h>

/* 硬件操作的注入点。两个函数都只在 Core 1 的 fire()/service() 里被调用，
 * 也就是总线独占的时候。 */
typedef struct
{
  void (*write)(uint8_t addr, uint8_t data);
  void (*chip_reset)(void);
} sid_hw_ops_t;

void sid_source_init(const sid_hw_ops_t *ops);

/* ---- Core 0 侧：推事件与控制请求 -------------------------------------
 * 每个函数末尾都会 sched_wake()，把可能睡在 wfe 里的 Core 1 叫醒。 */

bool sid_source_push(uint16_t dt_us, uint8_t addr, uint8_t data);
void sid_source_start(void);
void sid_source_stop(void);
void sid_source_reset(void);

uint32_t sid_source_used(void);
uint32_t sid_source_capacity(void);

#endif /* RPFM_NUTTX_SID_SOURCE_H */
