/* rp23xx_sid_hw.c - SID 6581 的硬件层（NuttX 版）：PIO 总线、/CS、PHI2、IC#。
 *
 * 移植自 `rp2350/src/sid_hw.c`。**PIO 程序的指令字是原样照抄的**（那四个
 * 位模式是 pioasm 编出来的结果，不是手写的时序），只把 SDK 调用换成了
 * NuttX 的 rp23xx_pio.h：
 *
 *   SDK                          NuttX
 *   ---------------------------  ----------------------------------------
 *   pio_add_program              rp23xx_pio_add_program
 *   pio_claim_unused_sm          rp23xx_pio_claim_unused_sm
 *   sm_config_set_*              rp23xx_sm_config_set_*
 *   pio_sm_put_blocking          rp23xx_pio_sm_put_blocking
 *   gpio_init / gpio_put         rp23xx_gpio_init / rp23xx_gpio_put
 *
 * ## 为什么没有用生成的 .pio.h
 *
 * 生成的头文件 include "hardware/pio.h"（SDK 的），而 NuttX 里没有那个
 * 头。把三个程序的指令字和 init 序列抄进来，副作用是**时序常量集中在一个
 * 文件里**，改硬件只改这里 —— 和原件的组织方式一致。
 *
 * ## PHI2 的时钟
 *
 * PHI2 由 PIO 自己产生：divider = 150e6 / (2 * 985248) = 76.123，落在
 * 985272 Hz，比 PAL 真值高 0.04 音分。用 1 MHz 晶振会是 +25.7 音分。
 *
 * ## /CS 的写法
 *
 * CS0# 恒低（`s_hold` 由 TRIG_n 的 /CS 项自己带，见 docs/片选是常量）。
 * 这里保留 cs_out 程序和多片选择，是因为下一版要多片 SID。
 */
#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/clock.h>
#include <arch/board/board.h>

#include "rp23xx_pio.h"
#include "rp23xx_gpio.h"
#include "rp23xx_core1.h"
#include "rp23xx_led.h"
#include "rp23xx_sid_hw.h"
#include "rp23xx_sid_source.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* 这块板子的实际接线。放在这里而不是 board.h，是因为它是**这个播放器**
 * 的接线而不是开发板的通用定义：换一块转接板只改这张表。
 *
 *   总线 GPIO0-10（D0-D7 / WR# / RD# / A0）  方向 GPIO11（74LVC245）
 *   /CS  GPIO12-13                          PHI2 GPIO14
 *   IC#  GPIO21
 */

#define SID_BUS_BASE   0
#define SID_CS_BASE    12
#define SID_DIR_PIN    11
#define SID_PHI2_PIN   14
#define SID_IC_PIN     21

/* PIO 程序（pioasm 输出，勿改） */

#define BUS_WRAP_TARGET  0
#define BUS_WRAP         3

static const uint16_t g_bus_program[] =
{
  0x80a0,   /* 0: pull   block          */
  0x2020,   /* 1: wait   0 pin, 0       */
  0x600b,   /* 2: out    pins, 11       */
  0x20a0,   /* 3: wait   1 pin, 0       */
};

#define CS_WRAP_TARGET   0
#define CS_WRAP          1

static const uint16_t g_cs_program[] =
{
  0x80a0,   /* 0: pull   block */
  0x6002,   /* 1: out    pins, 2 */
};

#define PHI_WRAP_TARGET  0
#define PHI_WRAP         1

static const uint16_t g_phi_program[] =
{
  0xe001,   /* 0: set    pins, 1 */
  0xe000,   /* 1: set    pins, 0 */
};

static const rp23xx_pio_program_t g_bus_prog =
{
  .instructions = g_bus_program, .length = 4, .origin = -1,
};

static const rp23xx_pio_program_t g_cs_prog =
{
  .instructions = g_cs_program, .length = 2, .origin = -1,
};

static const rp23xx_pio_program_t g_phi_prog =
{
  .instructions = g_phi_program, .length = 2, .origin = -1,
};

/* 11 位字：[10:A0][9:RD#][8:WR#][7:0:D0-D7]，空闲 0x03FF */

#define BUS_IDLE       0x03ffu
#define CS_IDLE        0x03u

#define SID_HOLD_DEFAULT  12
#define SID_HOLD_MAX      32

/****************************************************************************
 * Private Data
 ****************************************************************************/

static sid_pins_t g_pins;

static uint32_t g_bus_pio;
static uint32_t g_bus_sm;
static uint32_t g_cs_pio;
static uint32_t g_cs_sm;
static uint32_t g_phi_pio;
static uint32_t g_phi_sm;
static uint32_t g_phi_off;
static bool     g_phi_ready;

static void (*g_activity_cb)(uint8_t addr, uint8_t data);

/* Core 0 写、Core 1 读，所以 volatile。 */

static volatile uint32_t g_hold = SID_HOLD_DEFAULT;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static inline uint32_t pack_bus(uint8_t data, uint8_t addr, bool wr_n,
                                bool rd_n)
{
  return ((uint32_t)(wr_n ? 1u : 0u) << 8)
       | ((uint32_t)(rd_n ? 1u : 0u) << 9)
       | ((uint32_t)(addr & 0x01u) << 10)
       | (uint32_t)data;
}

static void bus_pio_init(void)
{
  rp23xx_pio_sm_config c;
  uint32_t offset;
  int i;

  offset = rp23xx_pio_add_program(g_bus_pio, &g_bus_prog);
  g_bus_sm = (uint32_t)rp23xx_pio_claim_unused_sm(g_bus_pio, true);

  c = rp23xx_pio_get_default_sm_config();
  rp23xx_sm_config_set_out_pins(&c, g_pins.bus_base, 11);
  rp23xx_sm_config_set_in_pins(&c, g_pins.phi2_pin);

  /* autopull 关掉：程序自己做显式 `pull block`。开着的时候 SM 会在
   * `out pins` 之后立刻吞掉下一个 FIFO 字，于是每隔一个字丢一个 —— 这是
   * 裸机那棵树踩过的坑，指令字是同一份，所以这里必须同样关掉。 */

  rp23xx_sm_config_set_out_shift(&c, true, false, 32);
  rp23xx_sm_config_set_wrap(&c, offset, offset + BUS_WRAP);

  for (i = 0; i < 11; i++)
    {
      rp23xx_pio_gpio_init(g_bus_pio, g_pins.bus_base + i);
    }

  rp23xx_pio_gpio_init(g_bus_pio, g_pins.phi2_pin);
  rp23xx_pio_sm_set_consecutive_pindirs(g_bus_pio, g_bus_sm,
                                        g_pins.bus_base, 11, true);

  rp23xx_pio_sm_set_pins_with_mask(g_bus_pio, g_bus_sm,
                                   ((1u << 8) | (1u << 9) | 0xffu)
                                     << g_pins.bus_base,
                                   ((1u << 11) - 1u) << g_pins.bus_base);

  rp23xx_pio_sm_init(g_bus_pio, g_bus_sm, offset, &c);
  rp23xx_pio_sm_set_enabled(g_bus_pio, g_bus_sm, true);
}

static inline void pio_cs_put(uint32_t pio, uint32_t sm, uint32_t val)
{
  rp23xx_pio_sm_put_blocking(pio, sm, val);
  while (!rp23xx_pio_sm_is_tx_fifo_empty(pio, sm))
    {
    }
}

static void cs_pio_init(void)
{
  rp23xx_pio_sm_config c;
  uint32_t offset;
  int i;

  offset = rp23xx_pio_add_program(g_cs_pio, &g_cs_prog);
  g_cs_sm = (uint32_t)rp23xx_pio_claim_unused_sm(g_cs_pio, true);

  c = rp23xx_pio_get_default_sm_config();
  rp23xx_sm_config_set_out_pins(&c, g_pins.cs_base, 2);
  rp23xx_sm_config_set_out_shift(&c, true, false, 32);
  rp23xx_sm_config_set_wrap(&c, offset, offset + CS_WRAP);

  for (i = 0; i < 2; i++)
    {
      rp23xx_pio_gpio_init(g_cs_pio, g_pins.cs_base + i);
    }

  rp23xx_pio_sm_set_consecutive_pindirs(g_cs_pio, g_cs_sm,
                                        g_pins.cs_base, 2, true);
  rp23xx_pio_sm_set_pins_with_mask(g_cs_pio, g_cs_sm,
                                   (uint32_t)CS_IDLE << g_pins.cs_base,
                                   (uint32_t)CS_IDLE << g_pins.cs_base);

  rp23xx_pio_sm_init(g_cs_pio, g_cs_sm, offset, &c);
  rp23xx_pio_sm_set_enabled(g_cs_pio, g_cs_sm, true);

  pio_cs_put(g_cs_pio, g_cs_sm, CS_IDLE);
}

/* PHI2 分频：150 MHz / (2 * hz)。76.123 就是 (76, 31)。 */

static void phi2_apply(float hz)
{
  rp23xx_pio_sm_config c = rp23xx_pio_get_default_sm_config();

  rp23xx_sm_config_set_set_pins(&c, g_pins.phi2_pin, 1);
  rp23xx_sm_config_set_clkdiv(&c, (float)BOARD_SYS_FREQ / (2.0f * hz));
  rp23xx_sm_config_set_wrap(&c, g_phi_off, g_phi_off + PHI_WRAP);
  rp23xx_pio_sm_init(g_phi_pio, g_phi_sm, g_phi_off, &c);
  rp23xx_pio_sm_set_enabled(g_phi_pio, g_phi_sm, true);
}

static void phi2_pio_init(void)
{
  g_phi_off = rp23xx_pio_add_program(g_phi_pio, &g_phi_prog);
  g_phi_sm = (uint32_t)rp23xx_pio_claim_unused_sm(g_phi_pio, true);

  rp23xx_pio_gpio_init(g_phi_pio, g_pins.phi2_pin);
  rp23xx_pio_sm_set_consecutive_pindirs(g_phi_pio, g_phi_sm,
                                        g_pins.phi2_pin, 1, true);

  phi2_apply(PHI2_HZ_PAL);
  g_phi_ready = true;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sid_hw_init(const sid_pins_t *pins)
{
  /* 板子上的实际接线：总线 GPIO0-10、方向 11、/CS 12-13、PHI2 14、IC# 21。
   *
   * **注意 GPIO0-3 在 NuttX 的 .config 里被登记成了 SPI0 的四个脚**
   * （CONFIG_RP23XX_SPI0_*_GPIO）。这块板子上 SPI0 没有外设，登记只是
   * 设备节点；但一旦有人 open /dev/spi0，SPI 驱动会把这四个脚抢成 SPI
   * 功能，总线就断了。所以这里在配置 SPI 之前就把它们设成 PIO。 */

  g_pins = *pins;

  g_bus_pio = 0;      /* PIO0：总线和 PHI2 共用一块，SM 分开 */
  g_cs_pio  = 1;      /* PIO1：/CS 独占，避免以后多片时和总线抢 */

  /* 74LVC245 方向：高 = RP2350 驱动 5 V 侧。整个会话保持高。 */

  rp23xx_gpio_init(g_pins.dir_pin);
  rp23xx_gpio_setdir(g_pins.dir_pin, 1);
  rp23xx_gpio_put(g_pins.dir_pin, 1);

  rp23xx_gpio_init(g_pins.ic_pin);
  rp23xx_gpio_setdir(g_pins.ic_pin, 1);
  rp23xx_gpio_put(g_pins.ic_pin, 1);

  bus_pio_init();
  cs_pio_init();
  phi2_pio_init();

  sid_hw_cs_select(0);
}

void sid_hw_cs_select(uint8_t slot)
{
  pio_cs_put(g_cs_pio, g_cs_sm,
             (uint32_t)CS_IDLE & ~(1u << slot));
}

void sid_hw_set_hold(uint32_t cycles)
{
  if (cycles < 1)
    {
      cycles = 1;
    }

  if (cycles > SID_HOLD_MAX)
    {
      cycles = SID_HOLD_MAX;
    }

  g_hold = cycles;
}

uint32_t sid_hw_hold_max(void)
{
  return SID_HOLD_MAX;
}

void sid_hw_set_ntsc(bool ntsc)
{
  if (!g_phi_ready)
    {
      return;
    }

  /* 不改程序，只重装分频和引脚映射：pio_add_program 只增不减，每次
   * CMD_PHI2 都调一次会在十几次换曲之后把 32 个指令槽吃光。 */

  rp23xx_pio_sm_set_enabled(g_phi_pio, g_phi_sm, false);
  phi2_apply(ntsc ? PHI2_HZ_NTSC : PHI2_HZ_PAL);
}

void sid_hw_set_activity_cb(void (*cb)(uint8_t addr, uint8_t data))
{
  g_activity_cb = cb;
}

void sid_hw_write(uint8_t addr, uint8_t data)
{
  uint8_t a = (uint8_t)(addr & 0x1fu);
  uint32_t hold = g_hold;
  uint32_t i;

  sid_hw_cs_select(0);

  /* 一次寄存器写：地址相位（A0=0，374 在 LE 上锁存），然后数据相位
   * （A0=1，/CS 和 R/W 都低）。数据相位压 `hold` 次 —— PIO 只在 PHI2
   * 边沿改总线，所以 N 个相同的字就是 N 个周期的写窗口。 */

  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm, pack_bus(a, 0, true, true));
  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm, pack_bus(a, 0, false, true));
  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm, pack_bus(a, 0, true, true));
  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm,
                             pack_bus(data, 1, true, true));

  for (i = 0; i < hold; i++)
    {
      rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm,
                                 pack_bus(data, 1, false, true));
    }

  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm,
                             pack_bus(data, 1, true, true));
  rp23xx_pio_sm_put_blocking(g_bus_pio, g_bus_sm, BUS_IDLE);

  /* 只计数：这条路径每秒几千次，一帧 WS2812 是 ~120 µs 的 PIO 时间。 */

  if (g_activity_cb != NULL)
    {
      g_activity_cb(a, data);
    }
}

void sid_hw_clear_all(void)
{
  uint8_t r;

  for (r = 0x00; r <= 0x18; r++)
    {
      sid_hw_write(r, 0x00);
    }
}

/* 只有 Core 1 调这个（总线归它）。100 ms 脉冲，只在换曲时用。
 *
 * **等待期间必须继续响应 park。** 这两个 50 ms 是 Core 1 上最长的"不进
 * 调度器"的窗口；Core 0 若在这 100 ms 里擦 flash，而 Core 1 还在 flash 里
 * 自旋，就会 HardFault 然后整板复位。所以这里不用 up_mdelay，改成一个
 * 每 1 ms 看一眼 park 的循环 —— 进 park 期间 IC# 保持低，对 SID 就是"继续
 * 复位"，正好不吵。 */

static void ic_delay_polling(uint32_t ms)
{
  uint32_t i;

  for (i = 0; i < ms; i++)
    {
      if (core1_park_requested())
        {
          core1_park_poll();
        }

      up_mdelay(1);
    }
}

void sid_hw_ic_reset(void)
{
  rp23xx_gpio_put(g_pins.ic_pin, 0);
  ic_delay_polling(50);
  rp23xx_gpio_put(g_pins.ic_pin, 1);
  ic_delay_polling(50);
}

/****************************************************************************
 * Public Functions (board bringup)
 ****************************************************************************/

/* 把硬件层和源一起装好。
 *
 * 放在这个文件里而不是让 bringup 自己去拼指针，是因为两处的类型必须
 * 精确匹配（`sid_hw_ops_t` 和 `sid_pins_t`）—— 在 bringup 里重复声明一份
 * 结构体，编译器只会警告"类型不兼容"而不是帮你查出来。
 *
 * 调用时机：**必须在 spidev_setup 之后**。NuttX 的 .config 把 GPIO0-3
 * 登记成了 SPI0 的四个脚，SPI 驱动初始化时会把它们切成 SPI 功能；这里
 * 再切回 PIO 功能。顺序反过来，第一次 open("/dev/spi0") 就会把总线断掉。 */

static void sid_write_trampoline(uint8_t addr, uint8_t data)
{
  sid_hw_write(addr, data);
}

static void sid_chip_reset_trampoline(void)
{
  sid_hw_ic_reset();
  sid_hw_clear_all();
}

void rp23xx_sid_bringup(void)
{
  static const sid_pins_t pins =
  {
    .bus_base = SID_BUS_BASE,
    .cs_base  = SID_CS_BASE,
    .dir_pin  = SID_DIR_PIN,
    .phi2_pin = SID_PHI2_PIN,
    .ic_pin   = SID_IC_PIN,
  };

  static const sid_hw_ops_t ops =
  {
    .write      = sid_write_trampoline,
    .chip_reset = sid_chip_reset_trampoline,
  };

  sid_hw_init(&pins);
  sid_source_init(&ops);

  /* 状态灯。挂在总线的 activity 回调上，所以必须在 sid_hw_write 之后、
   * 第一条寄存器写之前装好 —— 装了才有计数。灯的 PIO 走 PIO2，和 SID
   * 的 PIO0/PIO1 不冲突；点灯的线程在 Core 0，不进 137 µs 的 digi 路径。 */

  if (rp23xx_led_start() == OK)
    {
      sid_hw_set_activity_cb(ws_sid_activity);
    }
}
