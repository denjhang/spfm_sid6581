/* rp23xx_sched.c - Core 1 的总定时器（NuttX 版）。
 *
 * 移植自 `rp2350/src/sched.c`。结构说明见 rp23xx_sched.h 与那份原件；
 * 这里只记**和原件不同的地方**，以及为什么。
 *
 * ## 一、alarm 中断的入口在这张表里
 *
 * Core 1 用自己的向量表（rp23xx_core1.c）。timer1 的 alarm 0 是 IRQ 4，
 * 所以表里 `[16 + 4]` 指向 `core1_timer1_isr`。**其它入口仍然全是
 * core1_fault**：Core 1 不跑 NuttX，任何别的中断都是接线错误，应该立刻显形。
 *
 * ## 二、ISR 在 flash 里也没关系，但必须关中断进 park
 *
 * 擦 flash 期间 XIP 是关的，而 ISR 在 flash 里。看起来矛盾，但成立：
 * Core 1 进 park 时**先 `cpsid i`**（在 rp23xx_core1.c 的 core1_park_spin
 * 里），擦写期间不会有任何中断被投递；等 Core 0 放人、XIP 回来之后才
 * `cpsie i`，挂起的 alarm 那一刻才真正进 ISR。所以这里不需要把 ISR 放进
 * RAM，**只需要保证进 park 一定先关中断**。
 *
 * 这个前提是靠下面这条写进等待循环的：**有人在等 park 的时候，spin 里也要
 * 看 g_park_req**。否则 Core 1 在一个 20 ms 的间隔里睡过去，Core 0 的 park
 * 请求要等到超时才被看见 —— 那一刻 Core 0 已经开始擦了。
 *
 * ## 三、park 请求必须顺带 SEV
 *
 * Core 1 可能正睡在 `wfe` 里。`board_flash_park_core1()` 置位之后调
 * `__sev()`，事件寄存器是两核共享的粘性位，所以 Core 1 会立刻从 wfe 出来
 * 检查标志。少了这一句，park 只能等 alarm 到期（最长 20 ms），而 Core 0 的
 * 超时是 50 ms —— 勉强赶得上，但不该靠运气。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <debug.h>

#include "hardware/rp23xx_timer.h"
#include "hardware/rp23xx_memorymap.h"
#include "hardware/rp23xx_intctrl.h"

#include "rp23xx_sched.h"
#include "rp23xx_core1.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* 剩余时间超过这个值就挂中断去睡，否则自旋。数字的来历（原文照抄）：
 * digi 鼓点是每 137~181 µs 一条写、连续几秒，阈值必须盖住整段鼓点，
 * 否则每条事件都要付一次 2~4 µs 的中断进出 —— 那正是最要紧的抖动量。 */

#define SCHED_SPIN_US      500u

/* 挂 alarm 时提前这么多叫醒自己，留出中断进出的时间。 */
#define SCHED_WAKE_MARGIN  30u

/* 睡眠上限。**不只是为了 32 位 alarm 溢出**：Core 1 睡着的这段时间看不见
 * g_park_req，而 Core 0 的 park 超时是 50 ms。所以就算有 SEV 兜底，也要给
 * 自己留一个"至少每 20 ms 醒一次"的下限，否则 SEV 万一丢了（Core 0 正好在
 * 我们检查标志之后、进 wfe 之前发），Core 0 就会带着跑着的 Core 1 去擦 flash。 */

#define SCHED_MAX_SLEEP_US 20000u

/* 自旋里每 N 轮查一次控制请求 / park 请求。64 轮约 10 µs。 */
#define SCHED_POLL_MASK    63u

/****************************************************************************
 * Private Data
 ****************************************************************************/

static sched_src_t *g_src[SCHED_MAX_SRC];
static int          g_nsrc;
static bool         g_ready;

/* 心跳：调度器每完成一轮（fire 或睡醒）加一次。它的用途只有一个 ——
 * 证明 Core 1 还在动，粒度和时序无关。空闲时约 50/s（20 ms 睡眠上限），
 * 播放密集时更高。 */

volatile uint32_t g_core1_ticks;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* ---- timer1 寄存器（直接读写，不打 SDK） ----------------------------- */

static inline uint32_t sched_timer1_us32(void)
{
  return getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);
}

static void sched_disarm(void)
{
  putreg32(1u, RP23XX_TIMER_BASE(1) + RP23XX_TIMER_ARMED_OFFSET);
  putreg32(1u, RP23XX_TIMER_BASE(1) + RP23XX_TIMER_INTR_OFFSET);
}

static void sched_arm_in(uint64_t delta_us)
{
  uint32_t armed = RP23XX_TIMER_BASE(1) + RP23XX_TIMER_ARMED_OFFSET;

  if (delta_us < SCHED_WAKE_MARGIN)
    {
      delta_us = SCHED_WAKE_MARGIN;
    }

  if (delta_us > SCHED_MAX_SLEEP_US)
    {
      delta_us = SCHED_MAX_SLEEP_US;
    }

  /* 先清 ARMED（写 1 生效），否则下面的写会被硬件忽略 —— 这个坑原件里
   * 记过：alarm 已 armed 时写比较寄存器无效，"更早的新事件"会被旧的装表
   * 时刻压住，Core 1 睡过头。 */

  putreg32(1u, armed);
  putreg32(1u, RP23XX_TIMER_BASE(1) + RP23XX_TIMER_INTR_OFFSET);
  putreg32(sched_timer1_us32() + (uint32_t)delta_us,
           RP23XX_TIMER_BASE(1) + RP23XX_TIMER_ALARM0_OFFSET);
}

/* ---- alarm 中断 ------------------------------------------------------ */

void core1_timer1_isr(void)
{
  putreg32(1u, RP23XX_TIMER_BASE(1) + RP23XX_TIMER_INTR_OFFSET);  /* ack */
  __asm__ volatile ("sev");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sched_init(void)
{
  if (g_ready)
    {
      return;
    }

  /* 只开 alarm 0 的使能位。Core 1 的向量表里 [16+4] 已经指向 ISR，
   * 而 NVIC 是按核的：这里写 ISER 只影响 Core 1，Core 0 那边 IRQ 4 仍然
   * 关着（NuttX 没有注册 timer1，CONFIG_RP23XX_TIMER1=n）。 */

  sched_disarm();
  putreg32(1u, RP23XX_TIMER_BASE(1) + RP23XX_TIMER_INTE_OFFSET);

  /* NVIC ISER0 的 bit4。用 arm 的 NVIC 地址而不是架构头文件里的宏，
   * 因为那个宏在 rp23xx 的 include 链里没有暴露出来。0xE000E100 是
   * ARMv8-M 的标准地址（SIO 之外的 PPB 窗口）。 */
  putreg32(1u << RP23XX_TIMER1_IRQ_0, 0xe000e100u);

  __asm__ volatile ("dmb" ::: "memory");
  g_ready = true;
}

bool sched_register(sched_src_t *s)
{
  if (s == NULL || s->peek == NULL || s->fire == NULL)
    {
      return false;
    }

  if (g_nsrc >= SCHED_MAX_SRC)
    {
      return false;
    }

  g_src[g_nsrc++] = s;
  return true;
}

void sched_wake(void)
{
  __asm__ volatile ("sev");
}

uint64_t sched_now(void)
{
  /* 读 timer1 的高低字，并且**重读直到高字稳定**：正好在低字进位的那一
   * 刻读，会出现 now 比真实时刻少 65536 µs 的情况，那样 deadline 判定会
   * 错一整帧。标准写法（SDK 的 timer_time_us_64 也是这个）。 */

  uint32_t hi;
  uint32_t lo;

  do
    {
      hi = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWH_OFFSET);
      lo = getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWL_OFFSET);
    }
  while (hi != getreg32(RP23XX_TIMER_BASE(1) + RP23XX_TIMER_TIMERAWH_OFFSET));

  return ((uint64_t)hi << 32) | lo;
}

/* ---- 内部 ------------------------------------------------------------ */

static bool sched_service_all(void)
{
  bool changed = false;
  int i;

  for (i = 0; i < g_nsrc; i++)
    {
      if (g_src[i]->service != NULL && g_src[i]->service(g_src[i]))
        {
          changed = true;
        }
    }

  return changed;
}

static sched_src_t *sched_earliest(uint64_t *due_out, sched_ev_t *ev_out)
{
  sched_src_t *best = NULL;
  uint64_t best_due = 0;
  int i;

  for (i = 0; i < g_nsrc; i++)
    {
      uint64_t due;
      sched_ev_t ev;

      if (!g_src[i]->peek(g_src[i], &due, &ev))
        {
          continue;
        }

      if (best == NULL || due < best_due)
        {
          best = g_src[i];
          best_due = due;
          *ev_out = ev;
        }
    }

  if (best != NULL)
    {
      ev_out->due_us = best_due;
      *due_out = best_due;
    }

  return best;
}

static bool sched_wait(uint64_t *due_ptr, sched_src_t **src_ptr,
                       sched_ev_t *ev_ptr)
{
  for (;;)
    {
      /* service 排在到期判断**前面**：否则一个刚好到期的旧事件会在
       * stop/reset 之前被 fire，等于在关门之后再补写一个寄存器。 */

      if (sched_service_all())
        {
          return true;
        }

      /* **park 必须在每一条返回 wfe 的路径上重新检查。**
       *
       * 这一条是上板之后补的，代价是一整块板子：Core 0 置 park_req 并 sev，
       * Core 1 从 wfe 醒来 —— 醒来之后走的是"重选最早源"那条路，如果那里
       * 不看标志，它就继续从 flash 取指执行，而此刻 Core 0 已经
       * flash_exit_xip() 了。结果是 HardFault，然后整板复位。
       *
       * 所以顺序必须是：**先看 park，再看时间**。 */

      if (core1_park_requested())
        {
          core1_park_poll();
        }

      uint64_t now = sched_now();
      uint64_t due = *due_ptr;

      if (now >= due)
        {
          return false;
        }

      uint64_t left = due - now;

      if (left > SCHED_SPIN_US)
        {
          sched_arm_in(left - SCHED_WAKE_MARGIN);
          __asm__ volatile ("wfe");

          /* 醒来后重选：睡着的这段时间里可能有更早的事件进来，或者原来
           * 的源被 stop 关门了。 */

          sched_src_t *s2 = sched_earliest(due_ptr, ev_ptr);
          *src_ptr = s2;
          if (s2 == NULL)
            {
              return true;
            }

          continue;
        }

      /* 近处：纯自旋。这一段决定 digi 鼓点的抖动，不能有中断参与，所以
       * 先把可能还挂着的 alarm 撤掉（它当初是为"更远"的目标装的，现在会
       * 在自旋途中响一次，白送 2~4 µs 抖动）。
       *
       * 同样的循环里必须看 park 请求：不看的后果见文件头第二节。 */

      sched_disarm();
      {
        uint32_t due32 = (uint32_t)due;
        uint32_t i = 0;

        while ((int32_t)(sched_timer1_us32() - due32) < 0)
          {
            if ((++i & SCHED_POLL_MASK) == 0)
              {
                if (core1_park_requested())
                  {
                    core1_park_poll();      /* 在 RAM 里，进去就不出来了 */
                  }

                if (sched_service_all())
                  {
                    return true;
                  }
              }
          }

        if (sched_service_all())
          {
            return true;
          }
      }

      return false;
    }
}

void sched_run(void)
{
  sched_init();

  for (;;)
    {
      g_core1_ticks++;

      if (sched_service_all())
        {
          continue;
        }

      uint64_t due;
      sched_ev_t ev;
      sched_src_t *src = sched_earliest(&due, &ev);

      if (src == NULL)
        {
          /* 全体空闲：断掉 alarm，睡到有人推事件（sched_wake / park 的
           * SEV）。上限 20 ms 是为了不把 park 请求睡过去。 */

          sched_arm_in(SCHED_MAX_SLEEP_US);
          __asm__ volatile ("wfe");
          sched_disarm();

          if (core1_park_requested())
            {
              core1_park_poll();
            }

          continue;
        }

      if (sched_wait(&due, &src, &ev))
        {
          continue;
        }

      if (src == NULL)
        {
          continue;
        }

      /* 到点了，而且 sched_wait 保证 ev 就是最早的那个：自旋分支不重选
       * （自旋里重选会给最要紧的那条路径加 ~0.2 µs 抖动），WFE 分支醒来
       * 后重选过。此时只有这一个源在跑，总线由它独占。 */

      src->fire(src, &ev);
    }
}
