/* rp23xx_core1.h - Core 1 归裸机所有，NuttX 只调度 Core 0。
 *
 * ## 为什么 Core 1 不进 NuttX
 *
 * `sched.c`（裸机那套）要的是 1 us 级的确定性：SID 的 digi 鼓点间隔只有
 * 137~181 us，而 NuttX 的 tick 是 10 ms，差 70 倍。一旦 Core 1 交给调度器，
 * 任务迁移、全局自旋锁、tick 抢占都会把那个间隔撕开。所以这里的选择和
 * `rp2350/` 那棵树一致：**Core 1 是一个自己的世界，NuttX 不碰它。**
 *
 * ## 但这个"不碰"要靠两件事兜住
 *
 * 1. **擦 flash 时必须让它停。** Core 1 从 flash 取指，Core 0 一擦块，
 *    Core 1 下一条指令就是 HardFault。NuttX 自己的隔离（
 *    `rp23xx_flash_mtd.c` 的 `enter_smp_isolation`）只在 CONFIG_SMP 下编，
 *    我们用不上，所以由这个文件提供 `board_flash_park_core1()` /
 *    `board_flash_unpark_core1()`，flash 驱动里以**弱符号**调用。
 *
 * 2. **它得能被看到活着。** 串口被 conmon 吃掉、LED 没有量测手段，所以
 *    提供一个 `/dev/core1` 设备，`cat` 一下就返回 ASCII 状态行。
 *    这是 Core 1 唯一的上行见证，出问题时第一个要看的就是它。
 *
 * ## 栈和向量表都不许用默认值
 *
 * - 栈：SDK 的 `multicore_launch_core1()` 默认把栈放在 `.stack1`
 *   （SCRATCH_X，0x20080000）。那一块现在装着 `.time_critical`
 *   （flash 擦写期间唯一能跑的代码），盖上去就是"擦 flash 时自己死"。
 *   所以栈显式指到主 RAM 的 bss 里。
 * - 向量表：NuttX 的向量表是 Core 0 的那一份，里面全是 NuttX 的分发表。
 *   Core 1 一旦触发任何中断就会跑进 NuttX 的单核假设里。所以 Core 1 用
 *   自己的一张表，除了它真要的那个 SIO FIFO 中断，其余全部指向死循环。
 */
#ifndef __BOARDS_ARM_RP23XX_COMMON_SRC_RP23XX_CORE1_H
#define __BOARDS_ARM_RP23XX_COMMON_SRC_RP23XX_CORE1_H

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>

/* Core 1 的三种状态，`/dev/core1` 直接打印这个数的文字形式。 */

#define CORE1_STATE_OFF     0   /* 没起来 */
#define CORE1_STATE_RUNNING 1   /* 在跑（第 0 步只做计数） */
#define CORE1_STATE_PARKED  2   /* 被 Core 0 停在 RAM 里（擦 flash 中） */

/* 启动 Core 1，等它报到。返回 0 成功。
 *
 * 成功之后 `g_core1_state` 一定已经是 RUNNING —— 这里会等到那个值，
 * 所以"起来了"这件事在返回时是可观测的，不是猜的。 */

int rp23xx_core1_start(void);

/* 注册 /dev/core1。失败只影响那一个诊断设备，不影响 Core 1 本身。 */

int rp23xx_core1_register(void);

/* Core 1 活着的心跳（次数，不是时间）与它进过几次 park。只在诊断里用。 */

extern volatile uint32_t g_core1_ticks;
extern volatile uint32_t g_core1_parks;
extern volatile uint32_t g_core1_state;

/* Core 1 出事的现场：ipsr / pc / lr。全 0 表示没出过事。
 *
 *   ipsr  异常号：3=HardFault 4=MemManage 5=BusFault 6=UsageFault
 *         16+N=外部中断 N（20 = IRQ4 = timer1 alarm）
 *   pc    出错的那条指令地址
 *   lr    从哪调过来的
 *
 * 有 pc 就能直接 objdump 那一行，不用猜"是不是又跑进别人的分发表了"。 */

extern volatile uint32_t g_core1_fault_ipsr;
extern volatile uint32_t g_core1_fault_pc;
extern volatile uint32_t g_core1_fault_lr;

/* park 检查。**两个函数都要能从调度器的自旋/睡眠路径里调**，所以它们
 * 不是 static，也不在头文件之外可见。core1_park_poll() 整段在 RAM 里。 */

bool core1_park_requested(void);
void core1_park_poll(void);

/* 这两个由 flash 驱动以弱符号调用，未启动 Core 1 时就什么都不做。
 *
 * 语义必须是"可重入 + 可嵌套"：调用方会成对出现，中间不管发生什么都
 * 不能把 Core 1 永久留在停住的状态（`park` 里带超时，见 .c）。 */

void board_flash_park_core1(void);
void board_flash_unpark_core1(void);

#endif /* __BOARDS_ARM_RP23XX_COMMON_SRC_RP23XX_CORE1_H */
