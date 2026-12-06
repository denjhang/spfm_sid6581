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
 * ## 两个核怎么分工
 *
 *   计数在 Core 1：ws_sid_activity() 挂在 sid_hw_set_activity_cb() 上，
 *   每写一个寄存器顺手判一下地址。只有移位和比较，不给 137 µs 的 digi
 *   路径加负担。
 *
 *   点灯在 Core 0：一帧 WS2812 约 120 µs，放 Core 1 会直接毁掉鼓点间隔。
 *   所以是一个 20 ms 的 NuttX 线程。
 *
 * 两边的交接用独立的 volatile 字节（不是结构体）：半更新的画面最多让某一
 * 帧暗一档，绝不会卡住一个错的电平。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>

#include <nuttx/kthread.h>
#include <nuttx/clock.h>
#include <nuttx/signal.h>

#include "rp23xx_pio.h"
#include "rp23xx_led.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PIN_WS2812        16    /* 实测：22 是空的，16 才是灯链 */
#define NUM_WS_LEDS        4

#define WS_TICK_MS        20    /* 刷新周期 = 帧间隙 */
#define LED_MAX         0x10    /* 每通道硬上限，四颗同亮 */

/* 一个 20 ms tick 里 $D415-$D418 写入多少次算"满亮"。总线是 PHI2 时钟
 * 驱动的，一个 tick 能装几百次写；24 次 = 1200 次/秒进滤波/音量块，是
 * 硬推的 digi 段落，最密的曲子（全通道 4500 次/秒）会把它钉满。 */

#define LED_FULL_HITS     24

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

/* 每颗灯当前推上线的内容，0x00GGRRBB。只有变化时才重发。 */

static uint32_t g_pixels[NUM_WS_LEDS];

/* Core 1 写、Core 0 读。 */

static volatile uint8_t  g_sus[3];    /* sustain 半字节, 0..15 */
static volatile uint8_t  g_gate[3];   /* 0 或 1，来自控制寄存器 */
static volatile uint16_t g_digi;      /* 本 tick 的 $D415-$D418 写入数 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* 0x00GGRRBB。绿在 23:16，因为 PIO 左移 MSB-first，那一个字节先上线。 */

static uint32_t urgb_u32(uint8_t r, uint8_t g, uint8_t b)
{
  return ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;
}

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

/* 推四颗灯。**不等**——帧间隙来自 20 ms 的 tick，比 280 µs 长两个数量级。
 *
 * 字是 `value << 8` 推进去的：PIO 左移 MSB-first、autopull 阈值 24，
 * 所以最先上线的是 bit 23:16，正是绿字节。 */
static void ws2812_update(void)
{
  int i;

  if (!g_ready)
    {
      return;
    }

  for (i = 0; i < NUM_WS_LEDS; i++)
    {
      rp23xx_pio_sm_put(LED_PIO, g_ws_sm, g_pixels[i] << 8u);
    }
}

/* Core 0 上的 20 ms 心跳：算电平、有变化才发。 */

static void led_tick(void)
{
  int changed = 0;
  int i;

  for (i = 0; i < 3; i++)
    {
      uint32_t lvl = 0;
      uint32_t want;

      if (g_gate[i])
        {
          lvl = (uint32_t)g_sus[i] * LED_MAX / 15u;
        }

      if (lvl > LED_MAX)
        {
          lvl = LED_MAX;
        }

      want = lvl ? ws_frame(g_col[i], lvl) : 0;
      if (g_pixels[i] != want)
        {
          g_pixels[i] = want;
          changed = 1;
        }
    }

  {
    uint32_t lvl = (uint32_t)g_digi * LED_MAX / LED_FULL_HITS;
    uint32_t want;

    if (lvl > LED_MAX)
      {
        lvl = LED_MAX;
      }

    g_digi = 0;

    want = lvl ? ws_frame(g_col[3], lvl) : 0;
    if (g_pixels[3] != want)
      {
        g_pixels[3] = want;
        changed = 1;
      }
  }

  if (changed)
    {
      ws2812_update();
    }
}

static int led_thread(int argc, char **argv)
{
  struct timespec ts =
  {
    .tv_sec  = 0,
    .tv_nsec = WS_TICK_MS * 1000 * 1000,
  };

  (void)argc;
  (void)argv;

  for (;;)
    {
      led_tick();
      nanosleep(&ts, NULL);   /* 被信号打断也无所谓，下一轮就补上 */
    }

  return 0;
}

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
  rp23xx_pio_sm_config c;
  uint32_t offset;
  int sm;
  int pid;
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

  g_digi = 0;
  g_ready = true;

  ws2812_update();          /* 先把链清空，别留着上次的残影 */

  pid = kthread_create("led_meter", SCHED_PRIORITY_DEFAULT, 1536,
                       led_thread, NULL);
  return pid < 0 ? pid : OK;
}
