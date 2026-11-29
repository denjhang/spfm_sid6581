/*
 * bus_sink.c - 共享总线的统一写入口。结构见 bus_sink.h。
 *
 * 只有三件事：
 *   1. 一张芯片表（名字 + write 回调）
 *   2. 一条 1024 深的 SPSC 队列（Core 0 推，Core 1 取）
 *   3. 一个挂到 sched 上的源：队首一到就 due=now，立刻上总线
 *
 * 为什么 Core 1 上调用就直写
 * --------------------------
 * 老的 vgm_player.h 是在 Core 1 里自己逐条写寄存器的（它自己就是 Core 1 的
 * 主循环）。如果它的 write 也走 push，就会"排在自己后面"：队首是它刚推的
 * 那条，而它此刻正卡在 fire() 里等这条执行完 —— 死锁。所以 Core 1 上下文
 * 直接调底层回调。调度器同一时刻只让一个源 fire()，直写不会和别的源交错。
 */
#include "bus_sink.h"
#include "sched.h"

#include "pico/stdlib.h"
#include "hardware/sync.h"

#define BUS_Q_SIZE 1024     /* 必须是 2 的幂 */

typedef struct {
    uint8_t chip;
    uint8_t slot;
    uint8_t addr;
    uint8_t data;
} bus_req_t;

static const bus_chip_t *s_chips[BUS_SINK_MAX_CHIPS];
static uint8_t s_nchips;

static bus_req_t s_q[BUS_Q_SIZE];
static volatile uint32_t s_head;    /* Core 0 写 */
static volatile uint32_t s_tail;    /* Core 1 写 */

/* ---- 队列 ------------------------------------------------------------ */

static inline bool q_empty(void) { return s_head == s_tail; }

static bool q_push(uint8_t chip, uint8_t slot, uint8_t addr, uint8_t data)
{
    uint32_t next = (s_head + 1) & (BUS_Q_SIZE - 1);
    if (next == s_tail) return false;
    s_q[s_head].chip = chip;
    s_q[s_head].slot = slot;
    s_q[s_head].addr = addr;
    s_q[s_head].data = data;
    s_head = next;
    return true;
}

static inline const bus_req_t *q_front(void) { return &s_q[s_tail]; }

static inline void q_drop(void) { s_tail = (s_tail + 1) & (BUS_Q_SIZE - 1); }

/* ---- 执行 ------------------------------------------------------------ */

static void run_req(const bus_req_t *r)
{
    if (r->chip >= s_nchips) return;
    const bus_chip_t *c = s_chips[r->chip];
    if (c && c->write) c->write(r->slot, r->addr, r->data);
}

/* ---- sched 源 -------------------------------------------------------- */

static bool sink_peek(sched_src_t *src, uint64_t *due_us, sched_ev_t *ev)
{
    (void)src;
    if (q_empty()) return false;

    const bus_req_t *r = q_front();

    /* 立即写：due 就是"现在"。调度器拿它和 SID 的绝对时刻比，谁早谁先上
     * 总线。所以一个 AY 写不会被一个 20 ms 外的 SID 事件压住，反过来 SID 的
     * digi 也不会被抢占 —— 只是先后顺序，没有优先级。 */
    *due_us  = sched_now();
    ev->kind = r->chip;
    ev->a    = r->slot;
    ev->b    = r->addr;
    ev->arg  = r->data;
    return true;
}

static void sink_fire(sched_src_t *src, const sched_ev_t *ev)
{
    (void)src;
    bus_req_t r = { .chip = ev->kind, .slot = ev->a,
                    .addr = ev->b,    .data = (uint8_t)ev->arg };
    q_drop();
    run_req(&r);
}

static sched_src_t s_sink_src = {
    .name    = "bus",
    .peek    = sink_peek,
    .fire    = sink_fire,
    .service = 0,
    .ctx     = 0,
};

/* ---- 对外 ------------------------------------------------------------ */

void bus_sink_init(void)
{
    s_head = s_tail = 0;
    sched_register(&s_sink_src);
}

uint8_t bus_sink_register(const bus_chip_t *chip)
{
    if (!chip || !chip->write) return BUS_CHIP_NONE;

    /* 同一种芯片重复注册是调用方的错，但别让它悄悄占掉一个槽：按名字去重，
     * 已存在就返回旧的 id。 */
    for (uint8_t i = 0; i < s_nchips; i++) {
        if (s_chips[i] == chip) return i;
    }
    if (s_nchips >= BUS_SINK_MAX_CHIPS) return BUS_CHIP_NONE;

    s_chips[s_nchips] = chip;
    return s_nchips++;
}

bool bus_sink_push(uint8_t chip, uint8_t slot, uint8_t addr, uint8_t data)
{
    /* Core 1 自己推的写不能进队：它此刻就在"总线独占期"里，排队等于排在
     * 自己后面（见文件头）。 */
    if (get_core_num() != 0) {
        bus_req_t r = { .chip = chip, .slot = slot, .addr = addr, .data = data };
        run_req(&r);
        return true;
    }

    bool ok = q_push(chip, slot, addr, data);
    sched_wake();
    return ok;
}

uint32_t bus_sink_used(void)
{
    return (s_head - s_tail) & (BUS_Q_SIZE - 1);
}
