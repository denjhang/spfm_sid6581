/*
 * bus_sink.h - 所有"往共享并行总线写一个寄存器"的芯片，统一走 Core 1 排队。
 *
 * 为什么要有这一层
 * ----------------
 * SID 以前独占 Core 1，YM/AY 两个历史通路却是 **Core 0 直接往 PIO FIFO 塞
 * 字**（main.c 的 write_reg_ym/write_reg_ay -> pio_bus_put）。这在单芯片时
 * 看不出问题，因为主机从来不发 CMD_WRITE_AY；但它是真竞态：
 *
 *   - PIO 的 TX FIFO 是同一个 SM 的，SID 在 Core 1 里连推 17 个字（一次
 *     写），YM 在 Core 0 里插进 7 个字，两边的字会**交错**进 FIFO。总线上
 *     于是出现"地址相位属于 SID、数据相位属于 YM"这种谁也不认的写入。
 *   - 更糟的是 s_ay_sm 从来没被申领过，它的值是 0，正好就是 s_bus_sm。
 *     所谓"AY 专用状态机"其实和 SID 是同一个，两个上下文共用一条 FIFO。
 *
 * 所以总线只有一个写入口：Core 1。任何芯片（SID、YM、AY、以后热加载的）
 * 都只是"一个排队的写请求"。SID 有自己的时间线（dt 增量），走 sid_source；
 * 其余芯片是立即写，走这里。sched 保证同一时刻只有一个源在 fire()，所以
 * FIFO 里永远不会交错，也不需要锁。
 *
 * 芯片怎么用
 * ----------
 * 一个芯片 = 一个 bus_chip_t（名字 + 一个 write 回调）。回调在 Core 1 的
 * 总线独占期里被调用，里面可以做 /CS 选择、时序延迟这些芯片自己的事。
 * bus_sink_register() 返回一个 id，之后 bus_sink_push(id, ...) 就能用。
 *
 * 这个文件不认识任何具体芯片，也不认识 PIO —— 和 sid_source.c 一样，
 * 硬件细节由调用方注入。所以加第三种芯片不改这里一行。
 *
 * 为什么它是 sched 的一个"源"
 * --------------------------
 * 不用另开队列线程、不用在 Core 0 里阻塞等 FIFO。队首一到就 due=now，
 * 调度器立刻执行；和 SID 的绝对时刻排序，谁更早谁先上总线。队列空的时候
 * peek() 返回 false，Core 1 照常 __wfe() 睡觉。
 */
#ifndef RPFM_BUS_SINK_H
#define RPFM_BUS_SINK_H

#include <stdint.h>
#include <stdbool.h>

/* 最多同时注册多少种芯片。SID 不在这个表里（它有独立的源），所以这个数字
 * 是"除 SID 之外"的芯片种类数。 */
#define BUS_SINK_MAX_CHIPS 8

/* 一个可写的芯片。write() 在 Core 1 的总线独占期调用，可以做 /CS 与延迟。 */
typedef struct bus_chip {
    const char *name;
    void (*write)(uint8_t slot, uint8_t addr, uint8_t data);
} bus_chip_t;

/* bus_sink_register() 的失败返回值。 */
#define BUS_CHIP_NONE 0xFF

/* 在 Core 1 上、sched_run() 之前调用：把 sink 注册成调度器的一个源。 */
void bus_sink_init(void);

/* 注册一种芯片，返回它的 id（0..BUS_SINK_MAX_CHIPS-1），满了返回
 * BUS_CHIP_NONE。在 bus_sink_init() 前后都能调，必须在第一次 push 之前。 */
uint8_t bus_sink_register(const bus_chip_t *chip);

/* Core 0 侧：排一个立即写。返回 false 表示队列满（丢掉，不阻塞 USB）。
 *
 * 在 Core 1 内部（fire/service 里）调用会直接写，不再入队 —— 这样
 * vgm_player.h 那种"自己在 Core 1 上逐条写"的老代码不会自己排到自己后面。 */
bool bus_sink_push(uint8_t chip, uint8_t slot, uint8_t addr, uint8_t data);

/* 上行状态用：队列占用。Core 0 读，只看 head/tail 快照。 */
uint32_t bus_sink_used(void);

#endif /* RPFM_BUS_SINK_H */
