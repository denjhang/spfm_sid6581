/*
 * RPFM Firmware — HID Protocol
 * RP2350A → PIO → SPFM bus → YM2413/YM2151/AY8910
 *
 * USB HID 64B 帧通信，天然流控，解决 CDC 数据溢出死机问题。
 */

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "tusb.h"
#include "spfm_bus.pio.h"
#include "pio_cs.pio.h"
#include "ws2812.pio.h"
#include "phi2.pio.h"
#include "hardware/timer.h"
#include "protocol.h"
#include "command_buffer.h"
#include "rpfm_fs.h"
#include "rpfm_fs_cmd.h"
#include "app_loader.h"
#include "sched.h"
#include "sid_source.h"
#include "sid_hw.h"
#include "bus_sink.h"

// ========== Pin Definitions ==========
//
// Only the pins this file still owns directly. Everything the SID bus needs
// (data bus, /CS, PHI2, direction, IC#) is declared once in the sid_pins_t
// table in main() and handed to sid_hw_init(), so changing the wiring is a
// one-line edit instead of a search across four macros.
#define PIN_CS_BASE   12    /* CS0# = GPIO12, CS1# = GPIO13 (spare) */
#define PIN_LED       25
#define PIN_WS2812    16    /* measured: 22 has no LED on this board */
#define NUM_WS_LEDS   4

// ========== PIO State ==========
// The bus and /CS state machines now live in sid_hw.c; only the WS2812 one is
// left here.
//
// There used to be `static uint s_ay_sm = 0;` documented as an "AY8910 dedicated
// state machine (slower clock)". It was never claimed from the PIO, so the value
// stayed 0 - which happens to be exactly s_bus_sm. Every AY write therefore went
// out on the *same* SM and the *same* TX FIFO as the SID, from a different core,
// with no interlock: two 17-word sequences could interleave and put an SID
// address phase on the bus with an AY data phase. It was latent only because no
// host ever sent CMD_WRITE_AY. The slot is gone; AY shares the bus SM on
// purpose, and every chip write is now ordered by bus_sink.
static PIO s_ws_pio = pio1;
static uint s_ws_sm = 0;
static bool s_ws_ready = false;
static uint32_t s_ws_leds[NUM_WS_LEDS] = {0};
static bool s_led_state = false;
static absolute_time_t s_led_next = {0};

// ========== Command Buffer ==========
static cmd_buf_t s_cmd;

// ========== Protocol State ==========
static volatile uint8_t s_last_seq = 0;
static volatile uint8_t s_status = 0;
volatile uint8_t s_ay_delay_100ns = 10;  // AY8910 /WR pulse delay (100ns units), default 1µs

// VGM player (needs s_status, cs_select, write_reg_ay — declared below via forward decls in vgm_player.h)
#include "vgm_player.h"

/* There used to be a 16-deep "deferred write queue" here: the HID callback
 * pushed [slot,addr,data] and the Core 0 main loop popped it and wrote straight
 * into the PIO TX FIFO. That is the §14.7 bus race - the SID writes 17 words per
 * register from Core 1, and a YM/AY write from Core 0 could land in the middle of
 * that sequence, producing an address phase from one chip and a data phase from
 * another. It is replaced by bus_sink, which has exactly one writer (Core 1).
 * The commands and the wire format are unchanged; only the queue is. */

// ========== PIO Init ==========
//
// The SID bus (/CS, PHI2, direction, data bus) is initialised by sid_hw_init().
// Nothing left to do here for it.

static inline void cs_select(uint8_t slot) { sid_hw_cs_select(slot); }

// ========== WS2812: write-density meter ==========
//
// Four LEDs, one per SID voice, each with a FIXED colour, brightness driven by
// how many register writes that voice received in the last tick:
//
//     LED0 voice 1 green   LED1 voice 2 blue   LED2 voice 3 yellow   LED3 $D418 red
//
// This is RPFM's own assignment (src/rpfm/main.c:42):
//
//     0x006600  0x000066  0x666600  0x660000
//
// How to read those literals: the PIO shifts left / MSB-first with a 24-bit
// autopull threshold (ws2812.pio, `sm_config_set_out_shift(&c, false, true, 24)`),
// and every word is pushed as `value << 8`, so the FIRST byte on the wire is
// bits 23:16 of the value. A WS2812 wants green first, therefore the literal is
// 0x00GGRRBB - high byte green, middle red, low blue - and RPFM's four values
// are green, blue, yellow, red in exactly that order. urgb_u32() below is
// pico-examples' helper and makes the packing explicit.
//
// How RPFM drives them (the thing to copy): ws_led_on(slot) writes
// cs_colors[slot] verbatim and arms a 50 ms timer; ws_led_off_all() clears the
// strip when it expires. So the original has NO brightness control at all - one
// fixed literal per LED, on or off. What is added here is only the middle
// ground: instead of on/off, the same fixed colour is shown at a level that
// follows the write count. Nothing is ever mixed, so no LED can drift toward
// white.
//
// Brightness ceiling: led_test.c in this tree uses 0x18 and says so ("流水灯压到
// 0x18 左右不刺眼"), but that was with one or two LEDs lit at a time. Here all
// four can be lit at once, so the ceiling is LED_MAX below and it is applied
// unconditionally to every channel of every LED on every frame - there is no
// path that can exceed it, and no addition that can stack past it.
//
// Two rules kept from RPFM and from led_test.c:
//
//   1. ws2812_update() pushes four words and returns. It does NOT wait. The
//      frame gap the strip needs (>=280 us) comes from led_update() being called
//      every WS_TICK_MS = 20 ms, sixty times longer than that. Blocking inside
//      the function stalls the main loop, which feeds tud_task() and the SID
//      event queue.
//   2. led_update() must also be called from the deadline wait loop in main(),
//      because during playback that loop is where the CPU actually sits.

#define WS_TICK_MS      20      /* meter refresh = frame gap */
#define LED_MAX         0x10    /* hard per-channel ceiling, all four lit at once */
/* Writes per 20 ms tick that mean "full brightness" on the red LED. The bus is
 * PHI2-clocked, so a tick can carry hundreds of writes where it used to carry a
 * handful; 24 = 1200 writes/s into the filter/volume block is a hard-driven digi
 * passage, and the densest tune (4500/s across all four) pins it at full. */
#define LED_FULL_HITS   24

/* SID register bits the LED layer needs. The firmware does not link
 * src/sid6581.c (that is the SPFM host driver), so the handful of constants it
 * shares are repeated here rather than pulling in the whole header. */
#define SID_REG_FILT_LO 0x15    /* 0x15..0x18 are the filter/volume block */

/* 0x00GGRRBB, pico-examples' urgb_u32(): green in bits 23:16 because that byte
 * goes out first. */
static uint32_t urgb_u32(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;
}

/* Fixed hue per LED, RPFM's order: green, blue, yellow, red. */
static uint32_t s_ws_col[4];
static uint8_t  s_ws_level[4];       /* level currently shown, 0..LED_MAX */
static absolute_time_t s_ws_tick = {0};

/* LED0-2 are volume meters, LED3 is a write-density meter.
 *
 *   LED0 green   voice 1   sustain $D406 high nibble, gated by $D404 bit 0
 *   LED1 blue    voice 2   sustain $D40D high nibble, gated by $D40B bit 0
 *   LED2 yellow  voice 3   sustain $D414 high nibble, gated by $D412 bit 0
 *   LED3 red     $D415-$D418 write density
 *
 * The voices show a level and the red one shows a rate, because the two things
 * are actually different:
 *
 *   A voice has no volume register. What you hear is the envelope multiplied
 *   into the waveform and gated on and off by the control register, and the
 *   envelope lives inside the chip where the firmware cannot read it. So the
 *   meter uses the two numbers the tune writes: sustain (how loud it settles)
 *   and gate (whether it sounds at all). sustain 15 with gate 0 is silent, so
 *   showing it bright would be a lie - hence the gate factor. Counting writes
 *   instead lit all four LEDs on a tune that rewrites every register with 00
 *   every frame (C-2048: 25 writes per frame, first 150 ms silent), because
 *   clearing a register is still a write.
 *
 *   $D418 is NOT a voice volume. Its low nibble is the master volume and every
 *   tune pins it at 0x0F within the first frame, so metering it by level lights
 *   the red LED on every tune forever - tried, and it says nothing. What is
 *   interesting there is the write rate: that is the digi path, and a burst of
 *   $D418 writes is a drum. So the red LED stays the write-density meter it
 *   always was.
 *
 * Written on Core 1 by ws_sid_activity(), read on Core 0 by led_update().
 * Separate bytes so a half-updated picture costs one dim tick, never a wrong
 * level that sticks. */
static volatile uint8_t  s_ws_sus[3];    /* sustain nibble, 0..15 */
static volatile uint8_t  s_ws_gate[3];   /* 0 or 1, from the control register */
static volatile uint16_t s_ws_digi;      /* $D415-$D418 writes this tick */

/* The only place a level becomes a colour. Clamps each channel to LED_MAX, so
 * the ceiling holds no matter what the caller computed. */
static uint32_t ws_frame(uint32_t col, uint32_t level)
{
    if (level > LED_MAX) level = LED_MAX;
    uint32_t g = ((col >> 16) & 0xFF) * level / LED_MAX;
    uint32_t r = ((col >>  8) & 0xFF) * level / LED_MAX;
    uint32_t b = ( col        & 0xFF) * level / LED_MAX;
    if (g > LED_MAX) g = LED_MAX;
    if (r > LED_MAX) r = LED_MAX;
    if (b > LED_MAX) b = LED_MAX;
    return (g << 16) | (r << 8) | b;
}

/* Called by sid_hw_write() on Core 1 for every write that reached the chip.
 *
 * Voice registers set a level; the $D415-$D418 block counts writes. Nothing here
 * does more than a nibble shift and a compare, so the hot path stays cheap. */
static void ws_sid_activity(uint8_t addr, uint8_t data)
{
    /* Voice n owns $D400+n*7 .. $D406+n*7. $D404+n*7 is the control register
     * (bit 0 = gate) and $D406+n*7 the sustain level (high nibble). */
    if (addr <= 0x14) {
        int v = addr / 7;
        if (v > 2) v = 2;
        uint8_t off = (uint8_t)(addr - v * 7);
        if (off == 4) {
            s_ws_gate[v] = (uint8_t)(data & 0x01);
        } else if (off == 6) {
            s_ws_sus[v] = (uint8_t)((data >> 4) & 0x0F);
        }
        return;
    }

    if (addr >= SID_REG_FILT_LO && addr <= 0x18) {
        uint16_t h = s_ws_digi;
        if (h < 0xFFFF) s_ws_digi = (uint16_t)(h + 1);
    }
}

/* Four words, then return - byte for byte RPFM's ws2812_update(). See rule 1
 * above for why nothing waits here. */
static void ws2812_update(void) {
    for (int i = 0; i < NUM_WS_LEDS; i++)
        pio_sm_put_blocking(s_ws_pio, s_ws_sm, s_ws_leds[i] << 8u);
}

static inline void ws_led_off_all(void);

static void ws2812_init(void) {
    uint offset = pio_add_program(s_ws_pio, &ws2812_program);
    s_ws_sm = pio_claim_unused_sm(s_ws_pio, true);
    ws2812_program_init(s_ws_pio, s_ws_sm, offset, PIN_WS2812, 800000, false);

    s_ws_col[0] = urgb_u32(0, LED_MAX, 0);              /* green  */
    s_ws_col[1] = urgb_u32(0, 0, LED_MAX);              /* blue   */
    s_ws_col[2] = urgb_u32(LED_MAX, LED_MAX, 0);        /* yellow */
    s_ws_col[3] = urgb_u32(LED_MAX, 0, 0);              /* red    */

    for (int i = 0; i < NUM_WS_LEDS; i++) {
        s_ws_leds[i] = 0;
        s_ws_level[i] = 0;
    }
    for (int i = 0; i < 3; i++) {
        s_ws_sus[i] = 0;
        s_ws_gate[i] = 0;
    }
    s_ws_digi = 0;
    ws2812_update();
    s_ws_tick = make_timeout_time_ms(WS_TICK_MS);
}

static void led_update(void)
{
    /* Heartbeat on the plain LED, unchanged. */
    if (time_reached(s_led_next)) {
        s_led_state = !s_led_state;
        gpio_put(PIN_LED, s_led_state);
        s_led_next = make_timeout_time_ms(500);
    }

    if (!time_reached(s_ws_tick)) return;
    s_ws_tick = make_timeout_time_ms(WS_TICK_MS);

    /* Three voice LEDs show a level, the red one shows a rate - see the comment
     * on s_ws_sus for why the two differ.
     *
     * Voices: sustain (gated). This is state, not a rate, so it is read fresh
     * every tick and needs no counters - a level that stops changing simply
     * stops producing WS2812 frames, because `want` stops changing.
     *
     * Red: writes into $D415-$D418 during the tick just ended. That block is
     * where digi drums live, so a burst is the thing worth showing. Metering
     * $D418's level instead was tried and is useless: every tune pins its low
     * nibble at 0x0F in the first frame, so the red LED would sit lit forever. */
    int changed = 0;

    for (int i = 0; i < 3; i++) {
        uint32_t lvl = 0;
        if (s_ws_gate[i])
            lvl = (uint32_t)s_ws_sus[i] * LED_MAX / 15u;
        if (lvl > LED_MAX) lvl = LED_MAX;
        s_ws_level[i] = (uint8_t)lvl;

        uint32_t want = lvl ? ws_frame(s_ws_col[i], lvl) : 0;
        if (s_ws_leds[i] != want) { s_ws_leds[i] = want; changed = 1; }
    }

    {
        uint32_t lvl = (uint32_t)s_ws_digi * LED_MAX / LED_FULL_HITS;
        if (lvl > LED_MAX) lvl = LED_MAX;
        s_ws_digi = 0;
        s_ws_level[3] = (uint8_t)lvl;

        uint32_t want = lvl ? ws_frame(s_ws_col[3], lvl) : 0;
        if (s_ws_leds[3] != want) { s_ws_leds[3] = want; changed = 1; }
    }
    if (changed && s_ws_ready) ws2812_update();
}

static inline void ws_led_off_all(void) {
    for (int i = 0; i < NUM_WS_LEDS; i++) s_ws_leds[i] = 0;
    ws2812_update();
}


// ========== Chip Writes ==========
//
// These two are the *low level*: they assume the caller already owns the bus,
// which after this refactor means "is running on Core 1 inside a sched source".
// They are registered with bus_sink as chips, so the only path to them from
// Core 0 is bus_sink_push(). Nothing else may call them.
//
// Both take the bus SM explicitly rather than a per-chip one. There is exactly
// one bus and one PIO program; a chip differs only in /CS, the pulse shape and
// the timing, not in which state machine drives the pins.

static inline void write_reg_ym(uint8_t slot, uint8_t addr, uint8_t data) {
    cs_select(slot);
    ym2413_pio_write_reg(sid_hw_bus_pio(), sid_hw_bus_sm(), addr, data);
}

static inline void write_reg_ay(uint8_t slot, uint8_t addr, uint8_t data) {
    cs_select(slot);
    ay8910_pio_write_reg(sid_hw_bus_pio(), sid_hw_bus_sm(), addr, data);
}

/* The chip table. Registering here is what makes a chip reachable from the HID
 * callback: bus_sink_push(id, ...) queues the write for Core 1. Adding a third
 * chip is one more entry plus one more write_reg_* function - no changes to
 * bus_sink, sched, or the HID dispatch. */
static const bus_chip_t s_chip_ym = { .name = "ym2413", .write = write_reg_ym };
static const bus_chip_t s_chip_ay = { .name = "ay8910", .write = write_reg_ay };

static uint8_t s_id_ym = BUS_CHIP_NONE;
static uint8_t s_id_ay = BUS_CHIP_NONE;

/* The /CS window and the whole SID register write live in sid_hw.c, together with
 * the PIO init and the IC# pin. The two functions above are the legacy YM/AY
 * path, which shares the same PIO program. */


/* There used to be a boot-time arpeggio/chord self-test here. It is gone: the
 * board now boots silent and waits for the host, because a board that starts
 * playing the moment it is powered is unusable next to anything else. The SID
 * still gets cleared so it cannot hold whatever the previous run left in the
 * 374's latches. */

// ========== SID playback: a source on the Core 1 scheduler ==========
//
// The playback loop used to live here and own Core 1 outright: its own queue,
// its own deadline/anchor/starve logic, its own spin. That worked for one chip
// but privatised the only valuable thing it had - 1 us class timing - so the
// next chip (AY, YM, or whatever PIO program gets hot-loaded later) would have
// had to copy all of it, and two chips wanting timing would have fought over
// the core.
//
// It is now split in two (src/sched.h explains the model):
//
//   sched.c        picks the earliest due source and waits for it precisely.
//                  Knows nothing about SID or the bus.
//   sid_source.c   the SID source: queue, timeline semantics, start/stop/reset.
//
// What stays here is the only part that is actually SID-hardware-specific: how
// to write a register and how to pulse IC#. Those are injected into the source
// at init, so sid_source.c contains no PIO and no HID.

/* IC# pulse and register clear are injected into the source as one op, so the
 * source never has to know that resetting the chip is two separate hardware
 * actions. */
static void sid_source_write(uint8_t addr, uint8_t data) {
    sid_hw_write(addr, data);
}

static void sid_source_chip_reset(void) {
    sid_hw_ic_reset();
    sid_hw_clear_all();
}

// ========== GPIO Init ==========

/* Everything the bus needs (direction, IC#, data bus, /CS, PHI2) is set up by
 * sid_hw_init(). Only the plain status LED is left here. */
static void gpio_init_all(void) {
    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
    gpio_put(PIN_LED, 0);
}

// ========== HID Callbacks ==========

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id; (void)report_type;

    if (bufsize < 4) return;

    uint8_t cmd = buffer[0];
    uint8_t seq = buffer[1];
    uint8_t len = buffer[2];

    if (len > 60 || bufsize < (uint16_t)(3 + len + 1)) return;

    // CRC check
    if (rpfm_crc8(buffer, 63) != buffer[63]) {
        s_status |= STATUS_ERROR;
        return;
    }

    s_last_seq = seq;
    s_status &= ~STATUS_ERROR;

    const uint8_t *payload = buffer + 3;

    switch (cmd) {
    case CMD_WRITE_REG: {
        /* [slot, addr, data] x N -> YM2413. Was deferred_push + a Core 0 write
         * into the PIO FIFO; now one queue, one writer (Core 1). */
        for (uint8_t i = 0; i + 2 < len; i += 3)
            bus_sink_push(s_id_ym, payload[i], payload[i+1], payload[i+2]);
        break;
    }
    case CMD_WRITE_AY: {
        for (uint8_t i = 0; i + 2 < len; i += 3)
            bus_sink_push(s_id_ay, payload[i], payload[i+1], payload[i+2]);
        break;
    }
    case CMD_WRITE_TICK: {
        for (uint8_t i = 0; i < len; i++) {
            cmd_buf_write(&s_cmd, payload[i]);
        }
        break;
    }
    case CMD_VGM_DATA: {
        cmd_buf_write_buf(&s_cmd, payload, len);
        break;
    }
    case CMD_RESET: {
        if (len >= 1) {
            /* The host is changing tunes. Hand the reset to the SID source on
             * Core 1: it owns the queue tail and the bus. Core 1 clears the
             * backlog, pulses IC# and re-clears the registers. */
            sid_source_reset();
        }
        break;
    }
    case CMD_VGM_START: {
        // payload: [loop_offset_lo, loop_offset_hi] (relative to cmd_buf start)
        uint32_t loop_off = 0;
        if (len >= 2) loop_off = payload[0] | ((uint32_t)payload[1] << 8);
        vgm_player_start(loop_off);
        break;
    }
    case CMD_VGM_STOP: {
        vgm_player_stop();
        cmd_buf_init(&s_cmd);
        break;
    }
    case CMD_BOOTSEL: {
        reset_usb_boot(0, 0);
        break;
    }
    case CMD_SET_DELAY: {
        if (len >= 1 && payload[0] <= 200)
            s_ay_delay_100ns = payload[0];
        break;
    }
    case CMD_SET_MUTE: {
        if (len >= 2) {
            uint8_t mask = payload[0];
            int8_t solo = (int8_t)payload[1];
            vgm_player_set_mute(mask, solo);
        }
        break;
    }
    case CMD_SET_ACTIVE_CHIPS: {
        // bitmask: bit0 = SCC (0xD2)
        if (len >= 4) {
            uint32_t mask = payload[0] | ((uint32_t)payload[1] << 8) |
                            ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
            vgm_player_set_active_chips(mask);
        }
        break;
    }
    case CMD_SET_EMU_VOLUME: {
        // [chip_id(1B), volume(1B)] — chip_id: 0xD2=SCC, 0x52=DAC
        if (len >= 2) {
            vgm_player_set_emu_volume(payload[0], payload[1]);
        }
        break;
    }
    case CMD_WRITE_SCC: {
        if (len == 0) {
            vgm_player_reset_scc();
        }
        for (uint8_t i = 0; i + 2 < len; i += 3) {
            vgm_player_write_scc(payload[i], payload[i+1], payload[i+2]);
        }
        break;
    }
    case CMD_SID_WRITE: {
        // [addr,data] x N, written immediately, in order
        for (uint8_t i = 0; i + 1 < len; i += 2)
            sid_source_push(0, payload[i], payload[i + 1]);
        break;
    }
    case CMD_SID_EVENTS: {
        // [dt_lo,dt_hi,addr,data] x N
        for (uint8_t i = 0; i + 3 < len; i += 4) {
            uint16_t dt = (uint16_t)(payload[i] | ((uint16_t)payload[i + 1] << 8));
            sid_source_push(dt, payload[i + 2], payload[i + 3]);
        }
        break;
    }
    case CMD_SID_START: {
        /* Release the gate. RPFM's CMD_VGM_START equivalent: the host has filled
         * part of the queue, so playback can begin with a full buffer behind it
         * instead of racing the first few hundred events.
         *
         * It also starts a NEW timeline, because the host only sends this after
         * pre-filling the beginning of a tune (t=0). Without that, track 2 of a
         * playlist inherits track 1's absolute deadline: by the time the new
         * prefill is popped, wall time is already seconds past it, so not one
         * of the ~1500 prefilled events waits - the opening 1.2 s of music gets
         * dumped at bus speed in ~30 ms. That is the "first second or two is
         * played too fast" report, and it only ever appeared in a playlist (a
         * single file is preceded by CMD_RESET, which anchors for it).
         *
         * Anchoring works exactly as on a fresh tune: dt==0 events are init and
         * run immediately, the first non-zero delta sets the origin to "now".
         *
         * Raised as a request rather than applied here so it cannot overtake a
         * pending STOP (see sid_source.c's service()). */
        sid_source_start();
        break;
    }
    case CMD_SID_STOP: {
        /* Track boundary: close the gate, drop whatever is still queued and
         * forget the timeline. Core 1 owns the queue tail, so it does the
         * work; the mark tells it how far to cut. */
        sid_source_stop();
        break;
    }
    case CMD_SID_STEP: {
        /* The data-phase hold, in PHI2 periods. This is the /CS low window, so
         * it is the knob that decides whether a write lands - see the comment
         * at SID_HOLD_CYCLES_DEFAULT in sid_hw.c. Clamping lives there too, so
         * there is one definition of the legal range. */
        if (len >= 1)
            sid_hw_set_hold(payload[0]);
        break;
    }
    case CMD_PHI2: {
        if (len >= 1)
            sid_hw_set_ntsc(payload[0] != 0);
        break;
    }
    case CMD_NOP:
    default:
        break;
    }

    /* File system commands (0x40-0x4F) go to their own module. Doing this
     * after the switch rather than as cases keeps the two concerns apart:
     * nothing in the FS path touches the SID bus. */
    if (cmd >= CMD_FS_LIST && cmd <= CMD_FS_ABORT) {
        rpfm_fs_handle(cmd, payload, len);
    } else if (cmd == CMD_APP_RUN && len >= 1) {
        /* Load and run an ELF from littlefs. This blocks: tud_task() is not
         * called until the APP returns, so the USB link stalls for its
         * duration. Fine for short tasks; the next version will add a
         * kernel service table so an APP can yield. */
        char path[96];
        uint8_t n = len;
        if (n >= sizeof path) n = sizeof path - 1;
        memcpy(path, payload, n);
        path[n] = 0;

        app_run_result_t r = app_run(path);
        uint8_t extra[12];
        memcpy(extra + 0, &r.segs, 4);
        memcpy(extra + 4, &r.bytes, 4);
        memcpy(extra + 8, &r.ret, 4);
        rpfm_fs_put_slot((uint32_t)r.rc, r.entry, extra, sizeof extra);
    }
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type;

    if (reqlen < RPFM_FRAME_SIZE) return 0;

    memset(buffer, 0, RPFM_FRAME_SIZE);
    buffer[0] = s_last_seq;
    uint32_t used = sid_source_used();
    if (used > (sid_source_capacity() * 3 / 4))
        s_status |= STATUS_BUF_HIGH;
    else
        s_status &= ~STATUS_BUF_HIGH;
    buffer[1] = s_status;
    buffer[2] = (uint8_t)(used & 0xFF);
    buffer[3] = (uint8_t)((used >> 8) & 0xFF);
    // Tick: current playback sample position (32-bit LE)
    uint32_t tick = s_vgm_tick;
    buffer[4] = (uint8_t)(tick & 0xFF);
    buffer[5] = (uint8_t)((tick >> 8) & 0xFF);
    buffer[6] = (uint8_t)((tick >> 16) & 0xFF);
    buffer[7] = (uint8_t)((tick >> 24) & 0xFF);

    /* FS replies live from byte 8 on. Only one pending reply exists at a
     * time and it is consumed here, so a stale reply can never be read
     * twice. */
    rpfm_fs_fill_reply(buffer + 8);

    return RPFM_FRAME_SIZE;
}

// ========== Core 1: the scheduler ==========
//
// Core 1 no longer belongs to SID. It runs sched_run(), which waits for whichever
// registered source is due next and calls its fire(). SID is currently the only
// source; the point of the split is that it will not be the only one - AY, YM
// and any PIO protocol hot-loaded later all register here and share the same
// 1 us class timing instead of each owning a core.
//
// The old loop spun on the queue with tight_loop_contents(), which on RP2350 is
// an empty inline function - a genuine full-speed busy-wait, burning ~30k cycles
// through a 20 ms silent gap. Now: gaps > 50 us arm a timer1 alarm and __wfe();
// gaps <= 50 us spin (an interrupt costs 2-4 us, more than three PHI2 periods,
// so digi spacing at 137-181 us would pick up jitter if it slept). See sched.h.
//
// Core 0 stays a pure USB endpoint and only ever pushes events / raises request
// flags, both followed by sched_wake().

static void core1_sid_main(void) {
    static const sid_hw_ops_t ops = {
        .write      = sid_source_write,
        .chip_reset = sid_source_chip_reset,
    };

    /* Register the SID source, then hand the core to the scheduler. sched_run()
     * calls sched_init() itself, which does multicore_lockout_victim_init() -
     * without it every littlefs write from Core 0 fails with
     * PICO_ERROR_NOT_PERMITTED because flash_safe_execute() refuses to pause a
     * core that never opted in.
     *
     * bus_sink is registered from main(), on Core 0, before this core starts -
     * so the queue is already empty and the chip ids already set by the time any
     * HID command can arrive. */
    sid_source_init(&ops);
    sched_run();
}

// ========== Main ==========

int main() {
    stdio_init_all();

    /* The whole SID bus in one call, from one table. Changing wiring means
     * editing this table, not hunting for macros. */
    static const sid_pins_t pins = {
        .bus_base = 0,
        .cs_base  = PIN_CS_BASE,
        .dir_pin  = 11,
        .phi2_pin = 14,
        .ic_pin   = 21,
    };
    sid_hw_init(&pins);
    sid_hw_set_activity_cb(ws_sid_activity);

    gpio_init_all();
    ws2812_init();
    cmd_buf_init(&s_cmd);

    /* The VGM/SCC path is kept as an interface but is not driven by anything:
     * core1_vgm_main() has no caller since Core 1 became the scheduler. Its init
     * still runs because it sets up the DAC PWM pin and the mixer/SCC state that
     * the CMD_SET_MUTE / CMD_WRITE_SCC handlers touch. It is handed the shared
     * bus SM, not a private one - there is only one bus. */
    vgm_player_init(&s_cmd, sid_hw_bus_pio(), sid_hw_bus_sm());

    /* Tell bus_sink about the two shot chips. Their write() callbacks run on
     * Core 1 only, so the ids must exist before any host command can push; that
     * is why this happens before multicore_launch_core1() below. Adding a third
     * chip is: one write_reg_* function + one entry here. */
    s_id_ym = bus_sink_register(&s_chip_ym);
    s_id_ay = bus_sink_register(&s_chip_ay);

    /* Register the sink source itself. This only appends to sched's static
     * source array, which Core 1 reads after it starts, so doing it here on
     * Core 0 is safe and keeps "who can touch the bus" in one place: the sink
     * is already registered before the scheduler runs. */
    bus_sink_init();

    /* Mount littlefs before USB comes up: mounting may format, which takes
     * seconds and stops XIP. Doing it here means no second core and no
     * interrupts are involved yet. */
    rpfm_fs_init();

    /* Register the blob formats. Currently that is just ELF; the PIO blob
     * will be registered here too and blob_load() will dispatch by magic -
     * no change to any caller. */
    app_loader_init();

    // Init TinyUSB device stack
    tud_init(BOARD_TUD_RHPORT);

    s_ws_ready = true;
    cs_select(0);

    /* Core 1 registers sources and then hands the core to sched_run(). The
     * initial IC# pulse + register clear is a SID request, so it goes through
     * the same path a host CMD_RESET would. Core 0 then only ever handles USB
     * and the LEDs. */
    multicore_launch_core1(core1_sid_main);

    s_led_next = make_timeout_time_ms(500);

    /* 每次主循环都跑 tud_task()，否则 USB/HID 会死，BOOTSEL 就发不进来。
     * 板子自己不出声：所有寄存器写都来自主机事件，由 Core 1 执行。 */
    while (true) {
        tud_task();
        led_update();

        /* Nothing else. Every chip write - SID, YM, AY, and any chip added
         * later - is queued for Core 1 by the HID callback and executed there.
         * Core 0 does not touch the PIO bus at all, which is what removes the
         * old interleaving race (see bus_sink.h). */
    }

    return 0;
}
