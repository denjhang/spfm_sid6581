// The simulator and the board compile the same pages, input logic and pixel transform.
#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <fcntl.h>
#include "mirror_shm.h"

static uint32_t mpy_ms;
static uint32_t last_ms;
static struct mshm_s mpy_mirror;
static int movement, pressed, started;
static uint8_t *frame;
static int dirty;

#define SPFM_MPY
#define main lumen_start
#define open(...) (-1)
#define close(...) ((void)0)
#define read(...) (0)
#include "oled_ui.c"
#undef main

int enc_sw_pressed(void) { return pressed; }
void panel_power(unsigned mv, int vbus) {
    s_vsys_mv = mv;
    s_usb_power = vbus != 0;
}
int enc_step_pop(void) {
    int d = (movement > 0) - (movement < 0);
    movement -= d;
    return d;
}

void host_panel_publish(const uint8_t *fb, int bytes, int rot, int on, int contrast) {
    // Same logical frame as NuttX mirror_publish. Rotate only the I2C image.
    memcpy(frame, fb, 2048);
    if (rot) for (int i = 0; i < 16; i++)
        sh1107_page_bytes(fb, rot, i, frame + 2061 + i * 128);
    dirty = 1;
}

// Transfer the simulator's existing metadata, lists and SID shadow (no pointers).
#define OFF(field) offsetof(struct mshm_s, field)
enum {
    META = OFF(sub_seq) - OFF(info_seq),
    LISTS = OFF(sid_reg) - OFF(sub_seq),
    REGS = OFF(nav_head) - OFF(sid_reg),
};

static void receive(const uint8_t *data, size_t len) {
    if (len == 8) {
        memcpy((void *)&mpy_mirror.unix_time, data, 4);
        memcpy((void *)&mpy_mirror.tz_off_min, data + 4, 4);
        return;
    }
    if (len >= MSHM_SID_REGS && len <= sizeof(mpy_mirror.sid_reg) &&
        len % MSHM_SID_REGS == 0) {
        memcpy((void *)mpy_mirror.sid_reg, data, len);
        mpy_mirror.sid_reg_seq++;
        return;
    }
    if (len != META + REGS && len != META + REGS + LISTS) return;
    struct mshm_s *m = &mpy_mirror;
    uint8_t *base = (uint8_t *)m;
    memcpy(base + OFF(info_seq), data, META);
    memcpy(base + OFF(sid_reg), data + META, REGS);
    m->title[MSHM_TITLE_MAX-1] = m->dirname[MSHM_DIR_MAX-1] = 0;
    if (m->sid_chip_n > MSHM_SID_CHIPS) m->sid_chip_n = MSHM_SID_CHIPS;
    if (len == META + REGS + LISTS) {
        memcpy(base + OFF(sub_seq), data + META + REGS, LISTS);
        if (m->sub_n > MSHM_SUB_SLOTS) m->sub_n = MSHM_SUB_SLOTS;
        if (m->file_list_n > MSHM_FILE_SLOTS) m->file_list_n = MSHM_FILE_SLOTS;
        for (int i=0; i<m->sub_n; ++i) m->sub_name[i][MSHM_SUB_NAME-1] = 0;
        for (int i=0; i<m->file_list_n; ++i) m->file_name[i][MSHM_SUB_NAME-1] = 0;
    }
}

// Frame and control bytes belong to Python. Never retain Python pointers between calls.
int panel_step(uint32_t ms, int steps, int sw, uint8_t *buf, const uint8_t *data, size_t len,
               const uint8_t *regs) {
    mpy_ms += (ms - last_ms) & 0x3fffffff;
    last_ms = ms;
    movement = steps;
    pressed = sw;
    frame = buf;
    dirty = 0;
    if (!started) {
        lumen_start(0, NULL);
        if (buf[2060] <= 3) lm_setting_set(&s_ui, S_ROTATION, buf[2060] * 90);
        lm_setting_set(&s_ui, S_OUTPUT, buf[2059] == 1);
        started = 1;
    }
    oled_ui_set_piano_style(buf[2048]);
    if (buf[2056] != 0) s_usb_link = buf[2056] == 1;
    if (len) receive(data, len);
    if (regs) memcpy((void *)mpy_mirror.sid_reg[0], regs, MSHM_SID_REGS);
    if (buf[2049]) {
        mpy_mirror.ui_req = 1;
        buf[2049] = 0;
    }
    if (buf[2050] && buf[2050] <= LM_KEY_COUNT) {
        lm_ui_post(&s_ui, buf[2050] - 1, LM_PRESS);
        buf[2050] = 0;
    }
    pump_encoder();
    ui_req_pump();
    lm_ui_tick(&s_ui);
    buf[2051] = s_home.sel;
    buf[2052] = s_ui.depth;
    buf[2053] = lm_top(&s_ui) == &s_status.base;
    buf[2054] = s_ui.power != LM_PWR_OFF;
    buf[2055] = s_ui.contrast_sent;
    if (buf[2056] == 1) {
        uint8_t op = 0;
        int16_t arg = 0;
        mshm_nav_pop(&mpy_mirror, &op, &arg);
        buf[2056] = op;
        buf[2057] = arg;
        buf[2058] = arg >> 8;
    } else if (buf[2056] == 2) {
        mpy_mirror.nav_tail = mpy_mirror.nav_head;
    }
    buf[2059] = lm_setting(&s_ui, S_OUTPUT) == 1;
    buf[2060] = ui_rot() / 90;
    frame = NULL;
    return dirty;
}
