/* rp23xx_sid_source.c - SID 回放作为一个可注册的源（NuttX 版）。
 *
 * 移植自 `rp2350/src/sid_source.c`，**语义一条没改**：
 *
 *   - 队列 8192 深、单生产者单消费者、无锁（Core 0 只写 head，Core 1 只写 tail）
 *   - 时间线是"增量 dt + 首个非零 dt 定锚点"（t=0 表示 init 完毕）
 *   - 队列见底超过 20 ms 就重锚，否则 digi 爆发会一次性倾泻
 *   - start / stop / reset 全部在 Core 1 上应用，顺序 reset -> stop -> start
 *
 * 和原件唯一的区别是硬件注入点：那边传 sid_hw_ops_t（write / chip_reset），
 * 这边也是 —— 只是 write 的实现换成 rp23xx_sid_hw.c 的 PIO 版本。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rp23xx_sched.h"
#include "rp23xx_sid_source.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SID_EV_WAIT_ONLY    0xFF
#define SID_STARVE_GRACE_US 20000
#define SID_Q_SIZE          8192    /* 必须是 2 的幂 */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct sid_ev_s
{
  uint16_t dt_us;
  uint8_t  addr;
  uint8_t  data;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct sid_ev_s  g_q[SID_Q_SIZE];
static volatile uint32_t g_head;    /* Core 0 写 */
static volatile uint32_t g_tail;    /* Core 1 写 */

static uint64_t g_deadline;
static bool     g_anchored;
static bool     g_was_idle;

static volatile bool     g_running;
static volatile bool     g_reset_req;
static volatile bool     g_stop_req;
static volatile uint32_t g_stop_mark;
static volatile bool     g_start_req;

static const sid_hw_ops_t *g_hw;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool q_push(uint16_t dt, uint8_t addr, uint8_t data)
{
  uint32_t next = (g_head + 1) & (SID_Q_SIZE - 1);

  if (next == g_tail)
    {
      return false;
    }

  g_q[g_head].dt_us = dt;
  g_q[g_head].addr  = addr;
  g_q[g_head].data  = data;
  g_head = next;
  return true;
}

static inline bool q_empty(void)
{
  return g_head == g_tail;
}

static inline const struct sid_ev_s *q_peek(void)
{
  return &g_q[g_tail];
}

static inline void q_drop(void)
{
  g_tail = (g_tail + 1) & (SID_Q_SIZE - 1);
}

/* ---- sched 接口 ------------------------------------------------------ */

static bool sid_peek(sched_src_t *src, uint64_t *due_us, sched_ev_t *ev)
{
  const struct sid_ev_s *e;

  (void)src;

  if (!g_running)
    {
      return false;                 /* 门关着：预填的事件原地等着 */
    }

  if (q_empty())
    {
      /* 饿死。调度器随后会把 Core 1 挂到 wfe 上，peek 也不再被调用，所以
       * 这里只记"空过"，真正的重锚判断放到队列重新有货的那一次。 */

      g_was_idle = true;
      return false;
    }

  e = q_peek();

  if (g_was_idle)
    {
      g_was_idle = false;
      if (g_anchored && sched_now() > g_deadline + SID_STARVE_GRACE_US)
        {
          g_deadline = sched_now();
        }
    }

  /* peek 必须幂等：调度器每轮都问，等待可能被打断并重问。所以这里**不推进**
   * deadline，推进放在 fire() 里。唯一允许的副作用是定锚点，只发生一次。 */

  if (!g_anchored)
    {
      if (e->dt_us == 0)
        {
          *due_us = 0;              /* init 爆发：立即执行，不定锚点 */
        }
      else
        {
          /* 第一个非零增量把原点定在"当下"，也就是 init 执行完的时刻。
           * 若锚在 init 第一条上，init 跑完时 deadline 已经落后整个爆发
           * 的时长，板子就会抢着补回来 —— 那正是"开头一两秒偏快"。 */

          g_deadline = sched_now();
          g_anchored = true;
          *due_us = g_deadline + e->dt_us;
        }
    }
  else
    {
      *due_us = g_deadline + e->dt_us;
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

  q_drop();

  /* 提交时间线。写 `deadline = due` 而不是 `+= dt`：due 已经含增量，
   * 再加一次会让整首曲子越放越快。
   *
   * 但迟到太多（> 20 ms）就重锚当下。迟到不是播放逻辑的问题，而是
   * Core 1 被擦了 flash（park 几十毫秒）。不重锚的话回来以后 deadline
   * 已落后，接下来一串事件被"补发"，听感是突然快一段。 */

  if (g_anchored && sched_now() > ev->due_us + SID_STARVE_GRACE_US)
    {
      g_deadline = sched_now();
    }
  else
    {
      g_deadline = ev->due_us;
    }

  if (ev->kind == SID_EV_WAIT_ONLY)
    {
      return;
    }

  /* 写之前再看一次控制请求：一个待处理的请求只意味着"关门"，出门时再补
   * 一拍恰好是静音想避免的事。检查放在这里是因为 dt==0 的事件不经过等待。 */

  if (g_reset_req || g_stop_req || g_start_req)
    {
      return;
    }

  if (g_hw != NULL && g_hw->write != NULL)
    {
      g_hw->write(ev->kind, ev->a);
    }
}

static bool sid_service(sched_src_t *src)
{
  (void)src;

  /* reset 优先，并且吞掉同时挂着的 stop/start：stop_mark 是在 reset 清队
   * 之前记下的，之后再用它会把 tail 往回拨，复活已丢弃的事件。 */

  if (g_reset_req)
    {
      g_reset_req = false;
      g_stop_req  = false;
      g_start_req = false;
      g_tail = g_head;
      g_anchored = false;
      g_running = false;
      if (g_hw != NULL && g_hw->chip_reset != NULL)
        {
          g_hw->chip_reset();
        }

      return true;
    }

  /* stop：关门、丢积压、忘掉时间线，但不碰芯片 —— 曲目边界需要这个。 */

  if (g_stop_req)
    {
      g_stop_req = false;
      g_tail = g_stop_mark;
      g_anchored = false;
      g_running = false;
      return true;
    }

  if (g_start_req)
    {
      g_start_req = false;
      g_deadline = 0;
      g_anchored = false;
      g_running = true;
      return true;
    }

  return false;
}

static sched_src_t g_sid_src =
{
  .name    = "sid",
  .peek    = sid_peek,
  .fire    = sid_fire,
  .service = sid_service,
  .ctx     = NULL,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sid_source_init(const sid_hw_ops_t *ops)
{
  if (ops != NULL)
    {
      g_hw = ops;
    }

  memset((void *)g_q, 0, sizeof(g_q));
  g_head = 0;
  g_tail = 0;
  g_deadline = 0;
  g_anchored = false;
  g_running = false;

  /* Boot clear：374 里可能留着上一次运行的锁存值，所以第一件事是 pulse
   * IC# 并把寄存器清零。排进 service 而不是直接执行 —— 源只许在
   * fire()/service() 里碰总线，而那两个只在 Core 1 上跑。 */

  g_reset_req = true;

  sched_register(&g_sid_src);
}

bool sid_source_push(uint16_t dt_us, uint8_t addr, uint8_t data)
{
  bool ok = q_push(dt_us, addr, data);

  /* 无条件叫醒。只在"空->非空"时叫是错的（丢唤醒）：Core 0 读 head/tail
   * 判"有货"时可能读到的正是 Core 1 刚消费完之前的状态，于是判定非空、
   * 不叫；与此同时 Core 1 推进 tail、看到空队列、挂表睡觉。两边都以为对方
   * 会负责。SEV 是一条指令、事件寄存器是粘性的，所以无条件发。 */

  (void)ok;
  sched_wake();
  return ok;
}

void sid_source_start(void)
{
  g_start_req = true;
  sched_wake();
}

void sid_source_stop(void)
{
  g_stop_mark = g_head;
  g_stop_req = true;
  sched_wake();
}

void sid_source_reset(void)
{
  g_reset_req = true;
  sched_wake();
}

uint32_t sid_source_used(void)
{
  return (g_head - g_tail) & (SID_Q_SIZE - 1);
}

uint32_t sid_source_capacity(void)
{
  return SID_Q_SIZE - 1;
}
