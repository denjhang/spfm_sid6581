#include "py/dynruntime.h"
#include <string.h>

int panel_step(uint32_t, int, int, uint8_t *, const uint8_t *, size_t, const uint8_t *);
void panel_power(unsigned mv, int vbus);

// Use the runtime formatter so the module needs no separate libc heap.
struct sink { char *p; size_t room, count; };
static void append(void *data, const char *s, size_t n) {
    struct sink *out = data;
    out->count += n;
    if (n > out->room) n = out->room;
    if (n) memcpy(out->p, s, n);
    out->p += n;
    out->room -= n;
}
int snprintf(char *s, size_t n, const char *fmt, ...) {
    struct sink out = { s, n ? n - 1 : 0, 0 };
    mp_print_t printer = { &out, append };
    va_list args;
    va_start(args, fmt);
    mp_vprintf(&printer, fmt, args);
    va_end(args);
    if (n) *out.p = 0;
    return out.count;
}

// I2C0 DATA_CMD halfwords. STOP terminates a command or data transaction.
// Bridging a gap costs less than re-addressing up to seven unchanged bytes.
static mp_obj_t pack(mp_obj_fun_bc_t *self, size_t n, size_t kw, mp_obj_t *args) {
    mp_arg_check_num(n, kw, 4, 4, false);
    mp_buffer_info_t b, old, tx;
    mp_get_buffer_raise(args[0], &b, MP_BUFFER_READ);
    mp_get_buffer_raise(args[1], &old, MP_BUFFER_WRITE);
    mp_get_buffer_raise(args[2], &tx, MP_BUFFER_WRITE);
    if (b.len < 4109 || old.len < 2048 || tx.len < 4256 || ((uintptr_t)tx.buf & 1))
        mp_raise_ValueError("bad OLED buffers");
    uint8_t *src = b.buf, *prev = old.buf;
    if (src[2060]) src += 2061;
    uint16_t *out = tx.buf;
    bool full = mp_obj_is_true(args[3]);
    for (int page = 0; page < 16; ++page, src += 128, prev += 128) {
        int x = 0;
        while (x < 128) {
            while (!full && x < 128 && prev[x] == src[x]) ++x;
            if (x == 128) break;
            int end = x + 1;
            for (int i = end; i < 128 && i - end <= 7; ++i)
                if (full || prev[i] != src[i]) end = i + 1;
            *out++ = 0;
            *out++ = 0xb0 | page;
            *out++ = 0x10 | (x >> 4);
            *out++ = 0x200 | (x & 15);
            *out++ = 0x40;
            for (; x < end; ++x) *out++ = prev[x] = src[x];
            out[-1] |= 0x200;
        }
    }
    return MP_OBJ_NEW_SMALL_INT(out - (uint16_t *)tx.buf);
}

static mp_obj_t step(mp_obj_fun_bc_t *self, size_t n, size_t kw, mp_obj_t *args) {
    mp_arg_check_num(n, kw, 5, 6, false);
    mp_buffer_info_t b, data, live;
    const uint8_t *regs = NULL;
    if (n == 6 && args[5] != mp_const_none) {
        mp_get_buffer_raise(args[5], &live, MP_BUFFER_READ);
        if (live.len != 32) mp_raise_ValueError("bad SID shadow");
        regs = live.buf;
    }
    mp_get_buffer_raise(args[3], &b, MP_BUFFER_WRITE);
    mp_get_buffer_raise(args[4], &data, MP_BUFFER_READ);
    int delta = mp_obj_get_int(args[1]);
    if (b.len < 4109 || delta < -64 || delta > 64) mp_raise_ValueError("bad frame or delta");
    if (b.len >= 4112) {
        const uint8_t *p = b.buf;
        panel_power(p[4109] | (p[4110] << 8), p[4111]);
    }
    return mp_obj_new_bool(panel_step(mp_obj_get_int(args[0]), delta,
                                      mp_obj_is_true(args[2]), b.buf, data.buf, data.len, regs));
}

mp_obj_t mpy_init(mp_obj_fun_bc_t *self, size_t n, size_t kw, mp_obj_t *args) {
    MP_DYNRUNTIME_INIT_ENTRY
    mp_store_global(MP_QSTR__root, MP_OBJ_FROM_PTR(self));
    mp_store_global(MP_QSTR_step, MP_DYNRUNTIME_MAKE_FUNCTION(step));
    mp_store_global(MP_QSTR_pack, MP_DYNRUNTIME_MAKE_FUNCTION(pack));
    MP_DYNRUNTIME_INIT_EXIT
}
