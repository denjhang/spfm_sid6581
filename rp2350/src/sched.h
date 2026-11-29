/*
 * sched.h - Core 1 的总定时器：按绝对时刻排队，等到点再执行。
 *
 * 为什么要有这一层
 * ----------------
 * 原来 SID 的回放循环独占 Core 1：自己的 8192 深队列、自己的 deadline/
 * 锚点/饿死逻辑、自己的自旋等待。对单一芯片够用，但它把"1 us 级定时"这件
 * 最有价值的资产私有化了 —— 下一个芯片（AY、YM、PIO 热加载进来的别的协议）
 * 想用同一套精度就得再抄一遍，而且两个芯片同时要时序就会互相抢 Core 1。
 *
 * 这里拆成两层：
 *
 *   sched.c       只管一件事：谁是下一个到期的，以及怎么精确等到那一刻。
 *                 它不知道 SID，也不知道总线。
 *   sid_source.c  一个"源"：自己的队列、自己的时间线语义（增量 dt）、自己
 *                 的控制状态机（start/stop/reset），到期后真正去写总线。
 *
 * 新增一个芯片 = 再写一个源 + sched_register()。总线是共享资源，所以天然
 * 由调度器串行化：同一时刻只有一个源在 fire()，没有抢占，也不需要锁。
 *
 * 为什么是"每个源一个队列 + 取最早"而不是"一个全局堆"
 * ---------------------------------------------------
 * 堆要在 Core 0 推入、Core 1 弹出的路径上加锁；现在每个源都是单生产者单
 * 消费者（Core 0 只写 head，Core 1 只写 tail），无锁。源的数量是个位数，
 * 每轮比一次各源队首的代价远小于一次自旋锁，而且不可能死锁。
 *
 * 时间线语义归源自己
 * ------------------
 * peek() 返回**绝对**到期时刻（boot 后微秒），但怎么算出来由源决定。SID 源
 * 存的是相对上一事件的 dt，它用自己的锚点换算；"t=0 表示 init 完毕"这类
 * 语义留在懂它的模块里，调度器只认绝对值。
 *
 * 等待策略（这层唯一和"精度"有关的部分）
 * --------------------------------------
 *   ｜剩余时间｜ > 500 us     挂 timer1 alarm，__wfe() 睡到 due-30us 再进来
 *   ｜剩余时间｜ <= 500 us    纯自旋
 *   没有待办                  __wfe()，等 sched_wake() 或 alarm
 *
 * 阈值是 500 us 而不是几十微秒，理由在 sched.c 的 SCHED_SPIN_US：一场 digi
 * 鼓点是每 137~181 us 一条写、连续几秒，阈值必须盖住整段鼓点，否则每条事件
 * 都要付一次 2~4 us 的中断进出，那正是最要紧的抖动量。普通 PSID 一帧 20 ms
 * 的间隔照样睡掉 98% 以上，空转的浪费就没了。
 */
#ifndef RPFM_SCHED_H
#define RPFM_SCHED_H

#include <stdint.h>
#include <stdbool.h>

#define SCHED_MAX_SRC 8

/* 一个待执行事件。字段含义由源自己解释，调度器只碰 due_us。 */
typedef struct {
    uint64_t due_us;   /* 调度器填：绝对到期时刻（boot 后微秒） */
    uint8_t  kind;     /* 源自定义（SID 用寄存器地址，0xFF = 只等待） */
    uint8_t  a;
    uint8_t  b;
    uint32_t arg;      /* 源自定义 */
} sched_ev_t;

struct sched_src;

typedef struct sched_src {
    const char *name;

    /*
     * 有没有待办？有则填 *due_us 和 *ev 并返回 true。
     *
     * **不消费事件**：同一轮里可能被调用多次（先选最早、再确认），返回的
     * 必须是稳定的结果。允许在第一次调用时把"锚点"这类一次性状态定下来，
     * 但之后每次必须算出同一个 due。
     *
     * 队列空时也在这里做空闲维护（SID 的饿死重锚点就靠这个），因为它只在
     * "这个源闲着"的时候才有意义。
     *
     * 只在 Core 1 调用。
     */
    bool (*peek)(struct sched_src *s, uint64_t *due_us, sched_ev_t *ev);

    /* 执行 *ev。ev->due_us 是刚才 peek() 给出的时刻。到期后调用，此时只有
     * 这一个源在跑，总线是独占的。 */
    void (*fire)(struct sched_src *s, const sched_ev_t *ev);

    /*
     * 可选：应用挂在源上的控制状态迁移（start/stop/reset 这类）。
     *
     * 返回 true 表示状态变了，调度器必须放弃当前选择重新排。等待循环里也会
     * 调用它，所以停止/切换不会被一个 20 ms 的间隔拖住 —— 用户按 q 时期望
     * 芯片立刻闭嘴。因此它必须幂等：没有任何请求时立刻返回 false。
     */
    bool (*service)(struct sched_src *s);

    void *ctx;
} sched_src_t;

/* 在 Core 1 上调用：申领 timer1 的一个 alarm 做"远处唤醒"，装中断处理。
 * 必须是 Core 1 —— NVIC 和 exclusive handler 是按核的。 */
void sched_init(void);

/* 注册一个源。必须在 sched_run() 之前完成。 */
bool sched_register(sched_src_t *s);

/* Core 1 主循环，永不返回。 */
void sched_run(void) __attribute__((noreturn));

/* 当前时刻，boot 后微秒。源用它算绝对到期时刻；集中在这里是为了将来换
 * 时基（比如改用 64 位周期计数器）只需要改一处。 */
uint64_t sched_now(void);

/* Core 0 侧：把 Core 1 从 __wfe() 里叫醒。
 *
 * 任何"推了事件 / 改了控制标志"之后都要调一次，否则 Core 1 可能在 WFE 里
 * 睡到下一个事件才看见。实现是 __sev()，它给两个核的事件寄存器置位，而事件
 * 寄存器是粘性的 —— 所以即使 SEV 恰好落在"检查完队列、还没进 WFE"之间，
 * 后面的 WFE 也会立刻返回，不会丢唤醒。
 *
 * 每帧 HID 调一次，代价约 2 个周期，可以忽略。 */
void sched_wake(void);

#endif
