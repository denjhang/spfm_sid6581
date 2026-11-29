/*
 * sid_source.c - 把原来独占 Core 1 的 SID 回放循环改成一个可注册的源。
 *
 * 语义一条不改，只是换了住处：
 *
 *   - 队列还是 8192 深、单生产者单消费者、无锁。
 *   - 时间线还是"增量 dt + 首个非零 dt 定锚点"，因为 t=0 在录音里意味着
 *     init 完毕，而不是第一条指令开始执行（见 peek() 里的注释）。
 *   - 饿死超过 20 ms 就重锚点，否则 digi 爆发会一次性倾泻（见 idle 分支）。
 *   - start / stop / reset 三个请求全部在 Core 1 上应用，顺序是
 *     reset -> stop -> start，和主机发送顺序一致。
 *
 * 和原来唯一的区别：不再自己转圈等，等多久交给 sched 去决定（近处自旋、
 * 远处挂 timer1）。所以这个文件里没有一行 tight_loop_contents 也没有一行
 * busy_wait。
 */
#include "sid_source.h"
#include "sched.h"

#include <string.h>

/* addr 0xFF 是"只等待"事件：主机的 dt 字段只有 16 位，更长的空档被拆成
 * 一串这样的哨兵。它们只推进时间线，不碰总线。 */
#define SID_EV_WAIT_ONLY    0xFF

/* 队列空着、墙钟跑过 deadline 这么多之后重新锚点。
 * 一帧 PAL 是 19.95 ms，digi 爆发下的间隔约 137 us，所以 20 ms 的空档是
 * 静音，绝不是一个音符。见 peek() 的饿死分支。 */
#define SID_STARVE_GRACE_US 20000

#define SID_Q_SIZE          8192    /* 必须是 2 的幂 */

typedef struct {
    uint16_t dt_us;
    uint8_t  addr;
    uint8_t  data;
} sid_ev_t;

static sid_ev_t  s_q[SID_Q_SIZE];
static volatile uint32_t s_head;    /* Core 0 写 */
static volatile uint32_t s_tail;    /* Core 1 写 */

/* 时间线。deadline 只在 Core 1 上读写。 */
static uint64_t s_deadline;
static bool     s_anchored;         /* false = 下一个非零 dt 事件定锚点 */

/* 队列曾经空过。空档太久要重锚点，但队列空着时调度器会把 Core 1 挂到
 * __wfe() 上，peek() 不再被调用 —— 所以只记下"空过"这个事实，等队列重新
 * 有货的那一次 peek 再判断（见 sid_peek 的 s_was_idle 分支）。 */
static bool     s_was_idle;

static volatile bool     s_running;
static volatile bool     s_reset_req;
static volatile bool     s_stop_req;
static volatile uint32_t s_stop_mark;
static volatile bool     s_start_req;

static sid_hw_ops_t s_hw;

/* ---- 队列：单生产者单消费者 ------------------------------------------ */

static bool q_push(uint16_t dt, uint8_t addr, uint8_t data)
{
    uint32_t next = (s_head + 1) & (SID_Q_SIZE - 1);
    if (next == s_tail) return false;
    s_q[s_head].dt_us = dt;
    s_q[s_head].addr  = addr;
    s_q[s_head].data  = data;
    s_head = next;
    return true;
}

static inline bool q_empty(void) { return s_head == s_tail; }

static inline const sid_ev_t *q_peek(void) { return &s_q[s_tail]; }

static inline void q_drop(void) { s_tail = (s_tail + 1) & (SID_Q_SIZE - 1); }

/* ---- sched 接口 ------------------------------------------------------ */

static bool sid_peek(sched_src_t *src, uint64_t *due_us, sched_ev_t *ev)
{
    (void)src;

    if (!s_running) return false;   /* 门关着：预填的事件原地等着 */

    if (q_empty()) {
        /* 饿死：没有活干。调度器随后会把 Core 1 挂到 __wfe() 上，peek() 也
         * 就不再被调用了，所以这里只留一个标记，真正的重锚点判断放到"队列
         * 重新有货"的那一次 peek（下面）。
         *
         * 为什么必须重锚点：曲子可以静几秒再爆一段 $D418 digi（Great Giana
         * Sisters 第一秒写 79 个寄存器，之后三秒几乎不动，再然后每秒 7247
         * 次）。静音期间 deadline 不前进，墙钟就把它甩在后面；等爆发到了，
         * 每个事件的截止时刻都已在过去，板子会以总线速度连发（15 条写只用
         * 285 us），而不是鼓点要求的 137 us 间隔 —— 那就是"digi 变糊"。 */
        s_was_idle = true;
        return false;
    }

    const sid_ev_t *e = q_peek();

    /* 队列刚重新有货。空档超过 20 ms（远超一帧 PAL）就把时间线重锚到当下：
     * 下一个事件从"现在"起算它自己的增量，于是录音想表达的**间隔**保住了，
     * 只是原点挪了。那么长的空档本来就是静音，听不出原点变化。
     *
     * 这一支只执行一次（s_was_idle 随即清掉），所以 peek 仍然是幂等的。 */
    if (s_was_idle) {
        s_was_idle = false;
        if (s_anchored && sched_now() > s_deadline + SID_STARVE_GRACE_US)
            s_deadline = sched_now();
    }

    /* peek 必须幂等：调度器每一轮都会问每个源，而等待可能被打断并重问。
     * 所以这里**不推进** deadline —— 推进放在 fire() 里，每次事件只推一次。
     * 唯一允许的副作用是"定锚点"，而它只在 !s_anchored 时发生一次。 */
    if (!s_anchored) {
        if (e->dt_us == 0) {
            /* init 爆发：立即执行，不定锚点。 */
            *due_us = 0;
        } else {
            /* 第一个非零增量把原点定在"当下"，也就是 init 执行完的时刻。
             * 这样 t=0 的含义和录音一致；若锚在 init 第一条上，等 init 跑完
             * 时 deadline 已经落后整个爆发的时长，板子就会抢着补回来 ——
             * 那正是"开头一两秒偏快"。 */
            s_deadline = sched_now();
            s_anchored = true;
            *due_us = s_deadline + e->dt_us;
        }
    } else {
        *due_us = s_deadline + e->dt_us;
    }

    ev->kind = e->addr;
    ev->a    = e->data;
    ev->b    = 0;
    ev->arg  = 0;
    return true;
}

static void sid_fire(sched_src_t *src, const sched_ev_t *ev)
{
    (void)src;

    /* 出队。只有挂起状态没变的时候才会到这里（见 sched_wait 的返回值），
     * 所以队首仍然是 peek() 看到的那个事件。 */
    q_drop();

    /* 提交时间线。peek() 只算不写，所以推进只能在这里做一次；写成
     * "deadline = due" 而不是 "deadline += dt"，是因为 due 已经包含了增量，
     * 再加一次就会把整首曲子越放越快。
     *
     * 但如果这一条**迟到太多**（> 20 ms，和空队列重锚点同一个阈值），把
     * 时间线重新锚到当下。迟到不是播放逻辑的问题，而是 Core 1 被抢走了：
     * littlefs 每次擦写都会用 flash_safe_execute() 把本核挂起几十毫秒，
     * 边播边写文件时就是这样。不重锚点的话，回来以后 deadline 已经落后，
     * 接下来一串事件会被"补发"，听感是突然快一段 —— 和 digi 变糊同一个病。 */
    if (s_anchored && sched_now() > ev->due_us + SID_STARVE_GRACE_US)
        s_deadline = sched_now();
    else
        s_deadline = ev->due_us;

    if (ev->kind == SID_EV_WAIT_ONLY) return;

    /* 写之前再看一次控制请求：一个待处理的请求只意味着"关门"，而出门时
     * 再补一拍恰好是静音想避免的事。检查放在这里而不是只在等待里，是因为
     * dt==0 的事件不经过等待，直接就被执行了 —— init 爆发可能有几百条。 */
    if (s_reset_req || s_stop_req || s_start_req) return;
    if (s_hw.write) s_hw.write(ev->kind, ev->a);
}

static bool sid_service(sched_src_t *src)
{
    (void)src;

    /* reset 优先，并且吞掉同时挂着的 stop/start：stop_mark 是在 reset 清队
     * 之前记下的，之后再用它会把 tail 往回拨，复活已丢弃的事件。 */
    if (s_reset_req) {
        s_reset_req = false;
        s_stop_req  = false;
        s_start_req = false;
        s_tail = s_head;
        s_anchored = false;
        s_running = false;
        if (s_hw.chip_reset) s_hw.chip_reset();
        return true;
    }

    /* stop：关门、丢积压、忘掉时间线，但不碰芯片 —— 曲目边界需要这个，
     * CMD_RESET 要打 100 ms 的 IC# 脉冲，两首之间用不起。 */
    if (s_stop_req) {
        s_stop_req = false;
        s_tail = s_stop_mark;
        s_anchored = false;
        s_running = false;
        return true;
    }

    /* start 永远在 stop 之后处理：主机发的是 STOP -> clear -> START，按这个
     * 顺序应用，clear 落在已经空了的队列上，打开的门才会一直开着。 */
    if (s_start_req) {
        s_start_req = false;
        s_deadline = 0;
        s_anchored = false;
        s_running = true;
        return true;
    }

    return false;
}

static sched_src_t s_sid_src = {
    .name    = "sid",
    .peek    = sid_peek,
    .fire    = sid_fire,
    .service = sid_service,
    .ctx     = 0,
};

/* ---- 对外 ------------------------------------------------------------ */

void sid_source_init(const sid_hw_ops_t *ops)
{
    if (ops) s_hw = *ops;
    memset((void *)s_q, 0, sizeof s_q);
    s_head = s_tail = 0;
    s_deadline = 0;
    s_anchored = false;
    s_running = false;

    /* Boot clear: the 374 may hold whatever the previous run left in its
     * latches, so the first thing the source does is pulse IC# and zero the
     * registers. Queued here rather than executed directly because the source
     * may only touch the bus from fire()/service() on Core 1. */
    s_reset_req = true;

    sched_register(&s_sid_src);
}

bool sid_source_push(uint16_t dt_us, uint8_t addr, uint8_t data)
{
    bool ok = q_push(dt_us, addr, data);

    /* 无条件叫醒。看起来每帧都 __sev() 是浪费（一帧最多 15 条事件，6230
     * 帧/s 就是 9 万多次），但"只在空->非空时叫"是错的：
     *
     *   Core 0 读 head/tail 判断"队里有货" -> 读到的是 Core 1 刚消费完之前
     *   的状态 -> 判定为非空 -> 不叫。与此同时 Core 1 刚好推进 tail、看到
     *   空队列、挂表睡觉。两边都以为对方会负责，Core 1 就睡到下一条事件。
     *
     * 这是经典的丢唤醒，而且只在毫秒级窗口里出现，听感上就是"偶尔卡一下"。
     * SEV 是一条指令、事件寄存器是粘性的，代价远小于一次调试，所以无条件发。 */
    (void)ok;
    sched_wake();
    return ok;
}

void sid_source_start(void)
{
    s_start_req = true;
    sched_wake();
}

void sid_source_stop(void)
{
    s_stop_mark = s_head;
    s_stop_req = true;
    sched_wake();
}

void sid_source_reset(void)
{
    s_reset_req = true;
    sched_wake();
}

uint32_t sid_source_used(void)
{
    return (s_head - s_tail) & (SID_Q_SIZE - 1);
}

uint32_t sid_source_capacity(void)
{
    return SID_Q_SIZE - 1;
}
