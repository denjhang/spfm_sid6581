/*
 * sid_hw.c - SID 6581 的硬件层：PIO 总线、/CS、PHI2、IC#、一次寄存器写。
 *
 * 这是整棵树里唯一知道"11 根总线怎么摆、74LVC245 方向、12 个 PHI2 周期的
 * /CS 窗口"的地方。上层（sid_source.c 的回放、将来的 APP）只调
 * sid_hw_write()，不需要知道这些。
 *
 * 为什么把这一段从 main.c 里拿出来：改板子（加屏幕/触摸/换芯片）只该动一个
 * 文件。散在 800 行里的时候，每次改引脚都要在四个不相邻的地方改，而且
 * 引脚号是写死的宏，编译器不会提醒你漏了一个。
 */
#include "sid_hw.h"

#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"

/* spfm_bus.pio.h 里的 AY 时序辅助函数用 __nop()（来自 hardware/sync.h 的
 * __force_inline 版本）。必须排在那几个生成的 .pio.h 之前，否则会先按隐式
 * 声明解析，后面再遇到 static 定义就报冲突。 */
#include "hardware/sync.h"

#include "spfm_bus.pio.h"
#include "pio_cs.pio.h"
#include "phi2.pio.h"

/* ---- 状态 ------------------------------------------------------------ */

static sid_pins_t s_pins;

static PIO  s_bus_pio = pio0;
static uint s_bus_sm;
static PIO  s_cs_pio  = pio1;
static uint s_cs_sm;
static PIO  s_phi_pio = pio0;
static uint s_phi_sm;
static uint s_phi_off;
static bool s_phi_ready;

/* 一次寄存器写成功后回调，给 LED 表用。总线层不直接依赖 LED 模块。 */
static void (*s_activity_cb)(uint8_t addr, uint8_t data);

/* /CS 低电平窗口宽度，单位 PHI2 周期。Core 0 写、Core 1 读，所以要 volatile。 */
#define SID_HOLD_CYCLES_DEFAULT 12
#define SID_HOLD_CYCLES_MAX     32
static volatile uint32_t s_hold = SID_HOLD_CYCLES_DEFAULT;

/* ---- PIO ------------------------------------------------------------- */

static void bus_pio_init(void)
{
    uint offset = pio_add_program(s_bus_pio, &spfm_bus_write_program);
    s_bus_sm = pio_claim_unused_sm(s_bus_pio, true);
    spfm_bus_write_program_init(s_bus_pio, s_bus_sm, offset,
                                s_pins.bus_base, s_pins.phi2_pin);

    /* AY8910 的状态机故意不启动：它跑同一个程序、用同一批 11 根脚，第二个
     * SM 起来就会和这个抢总线。SID 的写全部走 s_bus_sm。 */
}

#define CS_IDLE 0x03

static inline uint32_t cs_pack(uint8_t slot)
{
    return CS_IDLE & ~(1u << slot);
}

static inline void pio_cs_put(PIO pio, uint sm, uint32_t val)
{
    pio_sm_put_blocking(pio, sm, val);
    while (!pio_sm_is_tx_fifo_empty(pio, sm)) {}
}

static void cs_pio_init(void)
{
    uint offset = pio_add_program(s_cs_pio, &cs_out_program);
    s_cs_sm = pio_claim_unused_sm(s_cs_pio, true);
    cs_out_program_init(s_cs_pio, s_cs_sm, offset, s_pins.cs_base);
    pio_cs_put(s_cs_pio, s_cs_sm, CS_IDLE);
}

/* PHI2: PIO on the pin, 985248 Hz (PAL) / 1022727 Hz (NTSC).
 *
 * The clock comes from the emulator's own master clock, not from a 1 MHz can.
 * A 1 MHz crystal would put every PAL tune 25.7 cents sharp; a PIO divider of
 * 150e6/(2*985248) = 76.123 lands on 985272 Hz, which is +0.04 cents. */
static void phi2_pio_init(void)
{
    s_phi_off = pio_add_program(s_phi_pio, &phi2_gen_program);
    s_phi_sm  = pio_claim_unused_sm(s_phi_pio, true);
    phi2_program_init(s_phi_pio, s_phi_sm, s_phi_off, s_pins.phi2_pin, PHI2_HZ_PAL);
    s_phi_ready = true;
}

/* Switch the clock without re-adding the program.
 *
 * pio_add_program() appends to the PIO's instruction memory and has no
 * counterpart that frees it while an SM is running, so calling it on every
 * CMD_PHI2 would exhaust the 32-instruction space after a dozen track changes
 * and then hand back a garbage offset. Re-initialising the same offset only
 * reloads the divider and the pin mapping. */
static void phi2_set_hz(float hz)
{
    if (!s_phi_ready) return;
    pio_sm_set_enabled(s_phi_pio, s_phi_sm, false);
    phi2_program_init(s_phi_pio, s_phi_sm, s_phi_off, s_pins.phi2_pin, hz);
}

/* ---- 对外 ------------------------------------------------------------ */

void sid_hw_init(const sid_pins_t *pins)
{
    s_pins = *pins;

    /* 74LVC245 方向：高 = RP2350 驱动 5 V 侧。整个会话保持高；只有读才需要翻。 */
    gpio_init(s_pins.dir_pin);
    gpio_set_dir(s_pins.dir_pin, GPIO_OUT);
    gpio_put(s_pins.dir_pin, 1);

    gpio_init(s_pins.ic_pin);
    gpio_set_dir(s_pins.ic_pin, GPIO_OUT);
    gpio_put(s_pins.ic_pin, 1);

    bus_pio_init();
    cs_pio_init();
    phi2_pio_init();

    /* CS0# 常低。SID 的 TRIG_n = !A0 | /WR | /CS，所以 CS 这一项不做事；
     * 板子就是这么接的，保持原样。 */
    sid_hw_cs_select(0);
}

PIO  sid_hw_bus_pio(void) { return s_bus_pio; }
uint sid_hw_bus_sm(void)  { return s_bus_sm; }

void sid_hw_cs_select(uint8_t slot)
{
    pio_cs_put(s_cs_pio, s_cs_sm, cs_pack(slot));
}

void sid_hw_set_hold(uint32_t cycles)
{
    if (cycles < 1) cycles = 1;
    if (cycles > SID_HOLD_CYCLES_MAX) cycles = SID_HOLD_CYCLES_MAX;
    s_hold = cycles;
}

uint32_t sid_hw_hold_max(void) { return SID_HOLD_CYCLES_MAX; }

void sid_hw_set_ntsc(bool ntsc)
{
    phi2_set_hz(ntsc ? PHI2_HZ_NTSC : PHI2_HZ_PAL);
}

void sid_hw_set_activity_cb(void (*cb)(uint8_t addr, uint8_t data))
{
    s_activity_cb = cb;
}

void sid_hw_write(uint8_t addr, uint8_t data)
{
    uint8_t a = (uint8_t)(addr & 0x1F);

    sid_hw_cs_select(0);
    sid_pio_write_reg(s_bus_pio, s_bus_sm, a, data, s_hold);

    /* Counts only: this runs thousands of times a second and a WS2812 frame
     * costs ~120 us of PIO time. led_update() composes the picture. */
    if (s_activity_cb) s_activity_cb(a, data);
}

/* Reset leaves volume (0x18) at 0. Every C64 tune's init writes $D418, so the
 * host stream supplies the volume; leaving it at 0 here is what keeps a bare
 * board silent. */
void sid_hw_clear_all(void)
{
    for (uint8_t r = 0x00; r <= 0x18; r++)
        sid_hw_write(r, 0x00);
}

/* Only Core 1 calls this: it is a 100 ms pulse and Core 1 is the core that owns
 * the bus. Core 0 must keep running tud_task() meanwhile, which is exactly why
 * this became a Core 1 job - the old version sat on Core 0 and stopped the USB
 * stack for 100 ms on every track change.
 *
 * 这 100 ms 里调度器是停住的（含另一个源），所以只用于换曲时，曲目边界用
 * 的是 source 的 stop（不碰芯片）。 */
void sid_hw_ic_reset(void)
{
    gpio_put(s_pins.ic_pin, 0);
    sleep_ms(50);
    gpio_put(s_pins.ic_pin, 1);
    sleep_ms(50);
}
