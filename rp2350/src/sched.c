/*
 * sched.c - Core 1 的总定时器。
 *
 * 结构见 sched.h。这里只有三件真事：
 *
 *   1. 选出最早到期的源（比各源队首的绝对时刻）
 *   2. 精确等到那一刻（远处挂 timer1 alarm + __wfe，近处自旋）
 *   3. 让源 fire()
 *
 * 为什么不用 SDK 的 alarm_pool
 * ----------------------------
 * add_alarm_at() 用的是默认池，绑在 Core 0 上（PICO_TIME_DEFAULT_ALARM_POOL_
 * HARDWARE_ALARM_NUM = 3，timer0）。在 Core 1 里调用它会往 Core 0 的池子里塞
 * 东西，而回调用 Core 0 的中断跑 —— 我们要的是"把 Core 1 叫醒"，不是"在
 * Core 0 上做事"。所以直接用 timer1 的寄存器和自己的 exclusive handler：
 * 中断里只做一次 ack + __sev()，两三个周期的事。
 *
 * 中断延迟不是问题，因为只有长间隔才挂中断
 * ----------------------------------------
 * alarm 中断进出 2~4 us，比一个 PHI2 周期（1.015 us）粗得多。所以 <=
 * SCHED_SPIN_US 的间隔一律纯自旋，digi 鼓点（137~181 us）那条最要紧的路径
 * 上没有任何中断参与，抖动量级不变。只有更长的空等才睡。
 *
 * 一个容易踩的坑：alarm 已经 armed 的时候，写 alarm 寄存器是被忽略的。
 * 所以重新装表前必须先写 ARMED 清掉，否则"新来的事件更早"这种情况会被旧的
 * 装表时刻压住，Core 1 睡过头。
 */
#include "sched.h"

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "hardware/timer.h"
#include "hardware/irq.h"
#include "hardware/structs/timer.h"

/* 剩余时间超过这个值就挂中断去睡，否则自旋。
 *
 * 这个数字不是"多少微秒以下自旋划算"，而是**由 digi 鼓点的间隔定的**：
 * 一场 digi 是每 137~181 us 一条 $D418 写，密的时候连着几秒。如果阈值只
 * 有 50 us，那么每一条鼓点事件都会走"挂表 -> WFE -> 中断唤醒"，中断进出
 * 2~4 us 直接加在 137 us 的间隔上 —— 那正是当初花了很久才修好的抖动。
 *
 * 所以阈值必须大于 digi 间隔：500 us 让整段鼓点全程自旋，中间一次中断都
 * 没有；而普通 PSID 一帧 20 ms 的间隔照样睡掉 99%，与原来的全速空转相比
 * 就是省下的那部分。 */
#define SCHED_SPIN_US      500u

/* 挂 alarm 时提前这么多叫醒自己，留出中断进出的时间，剩下的由自旋收尾。
 * 和 SDK 的 PICO_TIME_SLEEP_OVERHEAD_ADJUST_US (6 us) 同一个道理。 */
#define SCHED_WAKE_MARGIN  30u

static sched_src_t *s_src[SCHED_MAX_SRC];
static int          s_nsrc;

static uint s_alarm_num;
static bool s_ready;

/* ---- alarm 中断：只负责把 Core 1 叫醒 --------------------------------- */

static void sched_alarm_isr(void)
{
    timer1_hw->intr = 1u << s_alarm_num;   /* ack */
    __sev();
}

/* timer1 的计数和 timer0 各自独立，虽然都吃同一个 1 MHz tick，但不去赌
 * 它们相位一致：一律按"timer1 现在 + 还差多久"来装。 */
static inline uint32_t sched_timer1_us32(void)
{
    return timer1_hw->timerawl;
}

static void sched_arm_in(uint64_t delta_us)
{
    if (delta_us < SCHED_WAKE_MARGIN) delta_us = SCHED_WAKE_MARGIN;

    /* alarm 是 32 位比较寄存器，delta 超过 2^32 us（71 分钟）会被截断。
     * 真出现那么远的间隔就按 1 秒装一次表，让外层循环重新算 —— 反正它每次
     * 醒来都会重选，代价只是每小时多醒三次。 */
    if (delta_us > 1000000u) delta_us = 1000000u;

    /* 先清 ARMED（写 1 生效），否则下面的写会被硬件忽略。 */
    timer1_hw->armed = 1u << s_alarm_num;
    timer1_hw->intr  = 1u << s_alarm_num;
    timer1_hw->alarm[s_alarm_num] = sched_timer1_us32() + (uint32_t)delta_us;
}

static void sched_disarm(void)
{
    timer1_hw->armed = 1u << s_alarm_num;
    timer1_hw->intr  = 1u << s_alarm_num;
}

/* ---- 对外 ------------------------------------------------------------ */

void sched_init(void)
{
    if (s_ready) return;

    /* littlefs 的每次擦写都会用 flash_safe_execute() 暂停本核，没这一句
     * 它直接返回 PICO_ERROR_NOT_PERMITTED，写盘静默失败。 */
    multicore_lockout_victim_init();

    s_alarm_num = (uint)timer_hardware_alarm_claim_unused(timer1_hw, true);

    uint irq = timer_hardware_alarm_get_irq_num(timer1_hw, s_alarm_num);
    irq_set_exclusive_handler(irq, sched_alarm_isr);
    irq_set_enabled(irq, true);
    hw_set_bits(&timer1_hw->inte, 1u << s_alarm_num);

    sched_disarm();
    s_ready = true;
}

bool sched_register(sched_src_t *s)
{
    if (!s || !s->peek || !s->fire) return false;
    if (s_nsrc >= SCHED_MAX_SRC) return false;
    s_src[s_nsrc++] = s;
    return true;
}

void sched_wake(void)
{
    __sev();
}

uint64_t sched_now(void)
{
    /* 读 timer1，不读默认的 timer0：装表用的是 timer1->timerawl，比较和装表
     * 用同一个时基，才不会因为两个定时器相位差而早到或晚到。两个定时器
     * 都吃同一个 1 MHz tick、复位后都从 0 开始，所以数值本就相同；但既然
     * 有装表这一侧必须用 timer1，比较侧就跟着它，省得将来有人改了分频。 */
    return timer_time_us_64(timer1_hw);
}

/* ---- 内部 ------------------------------------------------------------ */

/* 把每个源的挂起状态迁移都跑一遍。任一源变了就返回 true，调用方必须重新
 * 选最早的那个 —— 状态一变，队首的语义可能就变了（stop 关门、reset 清队）。 */
static bool sched_service_all(void)
{
    bool changed = false;
    for (int i = 0; i < s_nsrc; i++) {
        if (s_src[i]->service && s_src[i]->service(s_src[i]))
            changed = true;
    }
    return changed;
}

static sched_src_t *sched_earliest(uint64_t *due_out, sched_ev_t *ev_out)
{
    sched_src_t *best = 0;
    uint64_t best_due = 0;

    for (int i = 0; i < s_nsrc; i++) {
        uint64_t due;
        sched_ev_t ev;
        if (!s_src[i]->peek(s_src[i], &due, &ev)) continue;
        if (!best || due < best_due) {
            best = s_src[i];
            best_due = due;
            *ev_out = ev;
        }
    }
    if (best) {
        ev_out->due_us = best_due;
        *due_out = best_due;
    }
    return best;
}

/* 等到 *due_ptr。等待期间每一轮都问一次各源有没有控制请求（按 q 停曲不该被
 * 一个 20 ms 的间隔拖住）；从 __wfe() 醒来后重新选一次最早的源，因为睡着的
 * 这段时间可能有更早的事件进来。
 *
 * 返回 false = 到点了，可以 fire；返回 true = 被打断，调用方重新选。 */
static bool sched_wait(uint64_t *due_ptr, sched_src_t **src_ptr, sched_ev_t *ev_ptr)
{
    for (;;) {
        /* service 必须排在到期判断**前面**：否则一个刚好到期的旧事件会在
         * reset/stop 之前被 fire，等于在关门之后再补写一个寄存器。 */
        if (sched_service_all()) return true;

        uint64_t now = sched_now();
        uint64_t due = *due_ptr;

        if (now >= due) return false;

        uint64_t left = due - now;
        if (left > SCHED_SPIN_US) {
            /* 远处：挂表睡。醒来后重选 —— 可能睡着的这段时间里有更早的事件
             * 进来，或者原来的源被 stop 关门了。 */
            sched_arm_in(left - SCHED_WAKE_MARGIN);
            __wfe();

            sched_src_t *s2 = sched_earliest(due_ptr, ev_ptr);
            *src_ptr = s2;
            if (!s2) return true;
            continue;
        }

        /* 近处：纯自旋。这一段决定了 digi 鼓点的抖动，不能有中断参与 ——
         * 所以先把可能还挂着的 alarm 撤掉：它当初是为"更远"的目标装的，
         * 现在会在自旋途中响一次，白送 2~4 us 的抖动。
         *
         * 比较用 32 位 timerawl 的有符号差值，不读 64 位：64 位读要先读高字
         * 再校验没进位，是十来条指令；这段循环要跑到 1 us 级的判定粒度，读
         * 时钟的开销直接算进抖动里。有符号差值写法在"等待 < 2^31 us"时正确，
         * 而这里最多等 50 us。
         *
         * service 每 64 轮查一次而不是每轮：它要经过一层函数指针到源里。
         * 64 轮约 10 us，停止响应还是"立刻"。 */
        sched_disarm();
        {
            uint32_t due32 = (uint32_t)due;
            uint32_t i = 0;
            while ((int32_t)(timer1_hw->timerawl - due32) < 0) {
                if ((++i & 63u) == 0 && sched_service_all()) return true;
                tight_loop_contents();
            }
            if (sched_service_all()) return true;
        }
        return false;
    }
}

void sched_run(void)
{
    sched_init();

    for (;;) {
        /* 先 apply 控制迁移（start/stop/reset），它们的优先级高于任何事件：
         * 用户按了停止就不该再放一个音符出来。 */
        if (sched_service_all()) continue;

        uint64_t due;
        sched_ev_t ev;
        sched_src_t *src = sched_earliest(&due, &ev);

        if (!src) {
            /* 全体空闲。断掉 alarm，睡到有人推事件（sched_wake）为止。
             * 事件寄存器是粘性的，所以唤醒不会丢。 */
            sched_disarm();
            __wfe();
            continue;
        }

        if (sched_wait(&due, &src, &ev)) continue;
        if (!src) continue;

        /* 到点了，而且 sched_wait 保证 ev 就是最早的那个：自旋分支不重选
         * （自旋里重选会给最要紧的那条路径加 ~0.2 us 的抖动），WFE 分支醒来
         * 后重选过。此时只有这一个源在跑，总线由它独占。 */
        src->fire(src, &ev);
    }
}
