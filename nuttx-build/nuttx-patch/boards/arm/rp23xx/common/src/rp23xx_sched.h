/* rp23xx_sched.h - Core 1 的总定时器（NuttX 版）。
 *
 * 这是 `rp2350/src/sched.h` 的移植。语义一条没改，只换了两处依赖：
 *
 *   SDK                          NuttX
 *   ---------------------------  ----------------------------------------
 *   timer1_hw / hardware/timer.h hardware/rp23xx_timer.h 的寄存器
 *   irq_set_exclusive_handler    Core 1 自己的向量表（rp23xx_core1.c）
 *   multicore_lockout_victim_init 不需要了 —— flash 擦写由我们自己的
 *                                 park 机制处理，不是 SDK 的 lockout
 *
 * 为什么要这一层（原文照抄）：SID 的回放循环原来独占 Core 1，把"1 µs 级
 * 定时"这件最有价值的资产私有化了。这里拆成"调度器 + 源"，新增芯片只需要
 * 再写一个源。bus 是共享资源，所以天然由调度器串行化。
 *
 * 等待策略（唯一和精度有关的部分）
 *   剩余 > 500 µs  挂 timer1 alarm，wfe 到 due-30µs
 *   剩余 <= 500 µs 纯自旋（digi 鼓点 137~181 µs 全程不进中断）
 *   没有待办        wfe，等 sched_wake()
 */
#ifndef RPFM_NUTTX_SCHED_H
#define RPFM_NUTTX_SCHED_H

#include <stdint.h>
#include <stdbool.h>

#define SCHED_MAX_SRC 8

typedef struct
{
  uint64_t due_us;
  uint8_t  kind;
  uint8_t  a;
  uint8_t  b;
  uint32_t arg;
} sched_ev_t;

struct sched_src;

typedef struct sched_src
{
  const char *name;
  bool (*peek)(struct sched_src *s, uint64_t *due_us, sched_ev_t *ev);
  void (*fire)(struct sched_src *s, const sched_ev_t *ev);
  bool (*service)(struct sched_src *s);
  void *ctx;
} sched_src_t;

/* 只在 Core 1 上调用：装 timer1 的 alarm 中断（NVIC 是按核的）。 */
void sched_init(void);

bool sched_register(sched_src_t *s);

/* Core 1 主循环，永不返回。注册成 Core 1 的 main 之后由 core1_entry 调用。 */
void sched_run(void) __attribute__((noreturn));

uint64_t sched_now(void);

/* Core 0 侧：把 Core 1 从 wfe 里叫醒。事件寄存器是粘性的，不会丢唤醒。 */
void sched_wake(void);

#endif /* RPFM_NUTTX_SCHED_H */
