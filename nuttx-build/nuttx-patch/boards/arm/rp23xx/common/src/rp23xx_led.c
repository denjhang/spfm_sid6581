/* rp23xx_led.c - WS2812 状态灯，对齐 rp2350 v1.9。
 *
 * ## 四个灯的含义（照抄 v1.9，一个数都没改）
 *
 *   LED0 绿  voice 1  sustain $D406 高半字节，由 $D404 bit0 门控
 *   LED1 蓝  voice 2  sustain $D40D 高半字节，由 $D40B bit0 门控
 *   LED2 黄  voice 3  sustain $D414 高半字节，由 $D412 bit0 门控
 *   LED3 红  $D415-$D418 的**写入密度**（不是电平）
 *
 * 前三个是"电平"，红的是"速率"——这两件事必须分开，理由在 v1.9 里踩过：
 *
 *   - 声部没有音量寄存器。听到的是包络乘波形再由 gate 开关，包络在芯片
 *     内部读不到。所以只能拿曲子自己写的两个数：sustain（稳定后的响度）
 *     和 gate（响不响）。sustain 15 配 gate 0 是静音，这时候点亮就是撒谎，
 *     所以乘上 gate。
 *   - $D418 的低半字节是总音量，每首曲第一帧就钉到 0x0F，按电平显示会
 *     全曲目长亮——试过，什么都没表达。那一段有价值的是**写入速率**，
 *     也就是 digi 鼓点。
 *
 * ## 为什么不用 NuttX 的 /dev/leds0
 *
 * `drivers/leds/ws2812.c` 的接口和 v1.9 有三处不一致：
 *
 *   1. 它把用户数据当 `WWRRGGBB`，内部换序成 `GGRRBBWW`；v1.9 是直接推
 *      `0x00GGRRBB`。复用就得反着换算，多一层约定。
 *   2. PIO 程序是在 `open()` 里申请的，`setup()` 不申请——必须有东西一直
 *      开着 fd，灯才会工作。
 *   3. 它每帧走一次 DMA 并用 usleep 补 50 µs 帧间隙；v1.9 是推 4 个字就
 *      返回，间隙由 20 ms 的 tick 天然满足。
 *
 * 所以这里自己一段 PIO（PIO2，整块空着），**程序指令字逐字照抄**
 * `rp2350/build/ws2812.pio.h`——那是 pioasm 的输出，不是手写的时序。
 * 同时构建配置里关掉 CONFIG_WS2812，免得 `/dev/leds0` 将来把我们引脚抢走。
 *
 * ## v1.16 的偏差出在采样时刻，v1.17 改掉
 *
 * 第一版（v1.16）把 20 ms 采样放在 Core 0 的一个 `nanosleep(20ms)` 线程里。
 * 点灯的**规则**没错，错的是**什么时候读**：
 *
 *   - NuttX 的 `CONFIG_USEC_PER_TICK=10000`，10 ms 一个 tick，线程只能在
 *     tick 边界被唤醒。`nanosleep(20ms)` 实际是"等到第 2 个或第 3 个 tick"，
 *     每次相位还不一样，于是真实采样周期在 20~30 ms 之间飘。
 *   - 红灯的密度是"这一窗写入数 ÷ 24"，24 对应的是**恰好** 20 ms
 *     （=1200 次/秒）。窗口被拉长到 25~30 ms 却仍按 20 ms 折算，鼓点的亮度
 *     就系统性偏低而且每次不一样；采样相位抖动又让同一段鼓点每次亮的时间
 *     长度不同。听感正常、灯"跟得假"，就是他报的那个现象。
 *   - v1.9 是裸机，`led_update()` 在主循环里被反复调用，`time_reached()`
 *     的判定精度是亚微秒——规则一样，但读的时刻准。
 *
 * 所以现在 20 ms 的节拍交给 **Core 1 的 sched**（timer1，1 µs 级），并且
 * 密度**按实测流逝时间归一化**（`span_us`），不再假设窗口正好 20 ms。
 * 这同时满足"改硬件状态只能由 Core 1 做"：PIO2 的 FIFO 也从 Core 1 推。
 *
 * ## 两核分工（v1.17 起）
 *
 *   计数和点灯全在 Core 1，但都不是"占时间"的活：
 *     - ws_sid_activity() 每写一个 SID 寄存器进来一次，只有移位+比较；
 *     - led_fire() 每 20 ms 一次，算完电平**只把 4 个 32 位字塞进 TX FIFO
 *       就返回**。真正在线上移 96 个 bit 的是 PIO 硬件（约 120 µs），
 *       CPU 一点不占。
 *
 *   会阻塞的那一下专门防住了：推之前看 TX FIFO 水位，> 4 说明上一帧还没
 *   发完，这一拍直接跳过（`g_pixels` 不更新，下一拍重试）。Core 1 上**绝
 *   不许**出现 `sm_put_blocking` 的自旋。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <arch/board/board.h>

#include "rp23xx_pio.h"
#include "rp23xx_sched.h"
#include "rp23xx_led.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PIN_WS2812        16    /* 实测：22 是空的，16 才是灯链 */
#define NUM_WS_LEDS        4

/* 采样周期。v1.9 也是 20 ms，这个数一个没改。 */

#define LED_TICK_US    20000

#define LED_MAX         0x10    /* 每通道硬上限，四颗同亮 */

/* 一个 20 ms 窗口里 $D415-$D418 写入多少次算"满亮"。总线是 PHI2 时钟
 * 驱动的，一个窗口能装几百次写；24 次 = 1200 次/秒进滤波/音量块，是
 * 硬推的 digi 段落，最密的曲子（全通道 4500 次/秒）会把它钉满。 */

#define LED_FULL_HITS     24

/* TX FIFO 里最多留几格才允许再推一帧。joined TX 是 8 深，一帧 4 个。
 * 留 4 格余量意味着"上一帧已经几乎发完"。 */

#define LED_FIFO_ROOM      4

/* 声部寄存器：voice n 拥有 $D400+n*7 .. $D406+n*7，
 * 其中 +4 是控制寄存器（bit0 = gate），+6 是 sustain（高半字节）。 */

#define SID_VOICE_END     0x14
#define SID_FILT_LO       0x15    /* $15..$18 是滤波/音量块 */

#define LED_PIO           2       /* PIO2 在 SID 总线之外，整块空着 */

/* ws2812 程序（pioasm 输出，勿改）。T1/T2/T3 = 3/3/4。 */

static const uint16_t g_ws_program[] =
{
  0x6321,   /* 0: out    x, 1            side 0 [3] */
  0x1223,   /* 1: jmp    !x, 3           side 1 [2] */
  0x1200,   /* 2: jmp    0               side 1 [2] */
  0xa242,   /* 3: nop                    side 0 [2] */
};

static const rp23xx_pio_program_t g_ws_prog =
{
  .instructions = g_ws_program, .length = 4, .origin = -1,
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint32_t g_ws_sm;
static bool     g_ready;

/* 每颗灯当前推上线的内容，0x00GGRRBB。只有变化时才重发。
 * 只在 Core 1 上读写（init 那一次除外）。 */

static uint32_t g_pixels[NUM_WS_LEDS];

/* Core 1 写、Core 1 读；Core 0 只在 start 时清零。 */

static volatile uint8_t  g_sus[3];    /* sustain 半字节, 0..15 */
static volatile uint8_t  g_gate[3];   /* 0 或 1，来自控制寄存器 */
static volatile uint16_t g_digi;      /* 本窗口的 $D415-$D418 写入数 */

/* 20 ms 节拍的状态，只在 Core 1 上动。 */

static uint64_t g_next_us;    /* 下一拍的时刻；0 = 还没算 */
static uint64_t g_last_us;    /* 上一拍的实际时刻，用来归一化密度 */
static bool     g_sampled;    /* 是否已经采过一次（首拍没有 span） */

/* 诊断：`/dev/core1` 会打这三个数。
 *
 *   fires   采样了几拍
 *   maxspan 最长的一次实际间隔（µs）—— 这是"灯跟得准不准"的直接证据，
 *           稳态应该贴着 20000；被 park 去擦 flash 时会跳一两次
 *   skips   因为上一帧还没发完而放弃的帧数（正常应为 0）
 *
 * 有了 maxspan，就不用再靠眼睛判断"是不是没跟上节拍"了。
 */

volatile uint32_t g_led_fires;
volatile uint32_t g_led_max_span_us;
volatile uint32_t g_led_skips;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* 电平变成颜色。每个通道都钳到 LED_MAX —— 上限在这里兜底，调用者算错也
 * 越不过去。 */

static uint32_t ws_frame(uint32_t col, uint32_t level)
{
  uint32_t g;
  uint32_t r;
  uint32_t b;

  if (level > LED_MAX)
    {
      level = LED_MAX;
    }

  g = ((col >> 16) & 0xff) * level / LED_MAX;
  r = ((col >>  8) & 0xff) * level / LED_MAX;
  b = ( col        & 0xff) * level / LED_MAX;

  if (g > LED_MAX) g = LED_MAX;
  if (r > LED_MAX) r = LED_MAX;
  if (b > LED_MAX) b = LED_MAX;

  return (g << 16) | (r << 8) | b;
}

/* 四颗固定色，RPFM 的顺序：绿、蓝、黄、红。
 *
 * 写法和 v1.9 的 urgb_u32(LED_MAX,0,0) 逐个对应：
 *   绿 = (g=0x10<<16)                = 0x100000
 *   蓝 = (b=0x10)                     = 0x000010
 *   黄 = (g=0x10<<16)|(r=0x10<<8)     = 0x101000
 *   红 = (r=0x10<<8)                  = 0x001000
 */

static const uint32_t g_col[NUM_WS_LEDS] =
{
  0x100000u,          /* 绿 */
  0x000010u,          /* 蓝 */
  0x101000u,          /* 黄 */
  0x001000u,          /* 红 */
};

/* 推四颗灯。**不等**——帧间隙来自 20 ms 的节拍，比 280 µs 长两个数量级。
 *
 * 字是 `value << 8` 推进去的：PIO 左移 MSB-first、autopull 阈值 24，
 * 所以最先上线的是 bit 23:16，正是绿字节。
 *
 * 返回 false 表示这一拍没推（FIFO 里还有上一帧）。调用者据此决定要不要
 * 更新 g_pixels —— 更新了却没推，那一帧就永远丢了。 */

static bool ws2812_update(const uint32_t *pix)
{
  int i;

  if (!g_ready)
    {
      return false;
    }

  if (rp23xx_pio_sm_get_tx_fifo_level(LED_PIO, g_ws_sm) > LED_FIFO_ROOM)
    {
      return false;
    }

  for (i = 0; i < NUM_WS_LEDS; i++)
    {
      rp23xx_pio_sm_put(LED_PIO, g_ws_sm, pix[i] << 8u);
    }

  return true;
}

/* 一次 20 ms 采样：算四个电平，有变化就发一帧。
 *
 * span_us 是**实测**的流逝时间，不是假定的 20000。正常情况就是 20 ms
 * （Core 1 有 timer1），但 Core 1 被 park 去擦 flash 时这一拍会晚，晚多少
 * 就按多少折算，灯不会因为一次擦写凭空闪一下。 */

static void led_sample(uint32_t span_us)
{
  uint32_t want[NUM_WS_LEDS];
  uint32_t d;
  int changed = 0;
  int i;

  if (span_us < 1000)
    {
      span_us = 1000;          /* 下限，防除零和离谱放大 */
    }

  for (i = 0; i < 3; i++)
    {
      uint32_t lvl = 0;

      if (g_gate[i])
        {
          lvl = (uint32_t)g_sus[i] * LED_MAX / 15u;
        }

      if (lvl > LED_MAX)
        {
          lvl = LED_MAX;
        }

      want[i] = lvl ? ws_frame(g_col[i], lvl) : 0;
      if (g_pixels[i] != want[i])
        {
          changed = 1;
        }
    }

  /* 红：本窗口写入数，按实测窗口长度归一化。满亮基准是"每 20 ms 24 次"，
   * 也就是 1200 次/秒。
   *
   * **不用 64 位除法。** 这段跑在 Core 1 上，一个 __aeabi_uldivmod 要几百
   * 个周期，落在 digi 边界上会把那一次写推迟几微秒。改成先用 32 位算出
   * "满亮需要多少次"，再比一下，除法和乘法的量级都压到 32 位。 */

  d = g_digi;
  g_digi = 0;

  {
    uint32_t full = (uint32_t)LED_FULL_HITS * span_us / LED_TICK_US;
    uint32_t lvl;

    if (full == 0)
      {
        full = 1;
      }

    lvl = (d >= full) ? LED_MAX : (d * LED_MAX / full);

    want[3] = lvl ? ws_frame(g_col[3], lvl) : 0;
    if (g_pixels[3] != want[3])
      {
        changed = 1;
      }
  }

  if (!changed)
    {
      return;
    }

  if (ws2812_update(want))
    {
      memcpy(g_pixels, want, sizeof(g_pixels));
    }
  else
    {
      g_led_skips++;          /* 上一帧还没发完；下一拍重算再试 */
    }

  /* 推失败（上一帧还没发完）就什么都不记：下一拍重算，电平自会再比一次。 */
}

/* ---- sched 源：20 ms 的节拍 ------------------------------------------
 *
 * peek 只报"下一拍是什么时候"，不改状态（sched 每轮都会问，可能问很多次）。
 * fire 推进自己的时刻表并采样。
 */

static bool led_peek(sched_src_t *src, uint64_t *due_us, sched_ev_t *ev)
{
  (void)src;

  if (!g_ready)
    {
      return false;
    }

  if (g_next_us == 0)
    {
      g_next_us = sched_now() + LED_TICK_US;
    }

  *due_us    = g_next_us;
  ev->kind   = 0;
  ev->a      = 0;
  ev->b      = 0;
  ev->arg    = 0;
  return true;
}

static void led_fire(sched_src_t *src, const sched_ev_t *ev)
{
  uint64_t now = sched_now();
  uint32_t span;

  (void)src;
  (void)ev;

  if (!g_sampled)
    {
      /* 首拍：还没有上一拍，按名义周期算，避免把"上电以来"当成一个窗口。 */

      g_sampled = true;
      span      = LED_TICK_US;
    }
  else
    {
      span = (uint32_t)(now - g_last_us);
    }

  g_last_us = now;
  led_sample(span);

  g_led_fires++;
  if (g_sampled && span > g_led_max_span_us)
    {
      g_led_max_span_us = span;
    }

  /* 下一拍按名义周期推进。**但如果这一拍已经晚了**（Core 1 刚被 park 去擦
   * flash），就从现在重排、绝不补发 —— 补发会连推几帧，那才是"灯乱闪"。
   *
   * 判据是"新的 due 是否已经过去"，不是"晚了多少"：哪怕只迟到 1 µs，
   * 补发的下一拍间隔也不到 20 ms，宁可从此刻重新起算。 */

  g_next_us += LED_TICK_US;
  if (g_next_us <= now)
    {
      g_next_us = now + LED_TICK_US;
    }
}

static sched_src_t g_led_src =
{
  .name    = "led",
  .peek    = led_peek,
  .fire    = led_fire,
  .service = NULL,
  .ctx     = NULL,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* Core 1 调用：每写一个 SID 寄存器进来一次。
 *
 * 注意这里**不能阻塞、不能睡眠**——它在 digi 路径上，间距只有 137 µs。 */

void ws_sid_activity(uint8_t addr, uint8_t data)
{
  if (addr <= SID_VOICE_END)
    {
      int v = addr / 7;
      uint8_t off;

      if (v > 2)
        {
          v = 2;
        }

      off = (uint8_t)(addr - v * 7);
      if (off == 4)
        {
          g_gate[v] = (uint8_t)(data & 0x01);
        }
      else if (off == 6)
        {
          g_sus[v] = (uint8_t)((data >> 4) & 0x0f);
        }

      return;
    }

  if (addr >= SID_FILT_LO && addr <= 0x18)
    {
      uint16_t h = g_digi;

      if (h < 0xffff)
        {
          g_digi = (uint16_t)(h + 1);
        }
    }
}

int rp23xx_led_start(void)
{
  static const uint32_t blank[NUM_WS_LEDS];
  rp23xx_pio_sm_config c;
  uint32_t offset;
  int sm;
  int i;

  if (g_ready)
    {
      return OK;
    }

  /* **SM 用固定的 0，不 claim。** PIO2 这一整块没有任何别的东西用，claim
   * 只是多一道可能失败的关口；而且 `rp23xx_pio_claim_unused_sm()` 失败时
   * 返回的是 -1，赋给 uint32_t 就变成 0xFFFFFFFF，之后所有寄存器地址都算出
   * 界外 —— 那种写法会静默写坏内存。 */

  sm = 0;

  offset = rp23xx_pio_add_program(LED_PIO, &g_ws_prog);
  g_ws_sm = (uint32_t)sm;

  c = rp23xx_pio_get_default_sm_config();
  rp23xx_sm_config_set_wrap(&c, offset + 0, offset + 3);
  rp23xx_sm_config_set_sideset(&c, 1, false, false);
  rp23xx_sm_config_set_sideset_pins(&c, PIN_WS2812);
  rp23xx_sm_config_set_out_shift(&c, false, true, 24);
  rp23xx_sm_config_set_fifo_join(&c, RP23XX_PIO_FIFO_JOIN_TX);

  /* 每 bit 10 个周期（T1+T2+T3），目标 800 kHz：
   *   150 MHz / (800 kHz * 10) = 18.75 */

  rp23xx_sm_config_set_clkdiv(&c, (float)BOARD_SYS_FREQ / (800000.0f * 10.0f));

  rp23xx_pio_gpio_init(LED_PIO, PIN_WS2812);
  rp23xx_pio_sm_set_consecutive_pindirs(LED_PIO, g_ws_sm, PIN_WS2812, 1, true);

  rp23xx_pio_sm_init(LED_PIO, g_ws_sm, offset, &c);
  rp23xx_pio_sm_set_enabled(LED_PIO, g_ws_sm, true);

  for (i = 0; i < NUM_WS_LEDS; i++)
    {
      g_pixels[i] = 0;
    }

  for (i = 0; i < 3; i++)
    {
      g_sus[i] = 0;
      g_gate[i] = 0;
    }

  g_digi    = 0;
  g_next_us = 0;
  g_last_us = 0;
  g_sampled = false;
  g_ready   = true;

  ws2812_update(blank);     /* 先把链清空，别留着上次的残影 */

  /* 20 ms 的节拍交给 Core 1 的 sched。这里只是登记，真正跑起来的时刻由
   * timer1 决定——NuttX 的 10 ms tick 管不到它，这正是修偏差的关键。 */

  return sched_register(&g_led_src) ? OK : -1;
}
