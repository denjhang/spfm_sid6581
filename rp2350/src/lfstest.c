/*
 * lfstest.c - littlefs 上板自检（独立固件，不播放）
 *
 * 验证四件事，全部结果通过 HID 上行读出来（Windows 看不见这块 flash）：
 *
 *   1. mount 成功，或者首次自动 format 之后 mount 成功
 *   2. 写一个 3000 字节文件，读回来字节一致
 *   3. 列出根目录，条目数对得上
 *   4. **重启后数据还在**（这一项靠第 2 步写入时带的时间戳/次数）
 *
 * 第 4 项的做法：读 /SELFTEST.DAT 的最后 4 字节，那是一个运行计数。
 * 每次启动 +1 写回去。如果重启后读到的计数比上次大，就证明真的
 * 落到了 flash 上，不是缓存骗人。
 *
 * 这个固件故意不做任何 flash 操作在 tud_init() 之后，也没有第二个核，
 * 所以不需要 multicore_lockout。真正的 player 里那一行不能少。
 */
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/gpio.h"
#include "tusb.h"
#include "rpfm_fs.h"
#include "flash_layout.h"
#include "protocol.h"

#define PIN_LED 25

#define TEST_FILE   "/SELFTEST.DAT"
#define TEST_BYTES  3000

/* 结果 */
typedef struct {
    int32_t  mount_rc;      /* 0 = 挂上了（或格式化后挂上） */
    uint8_t  formatted;     /* 是否走了格式化路径 */
    int32_t  write_rc;
    int32_t  read_rc;       /* 读回的字节数 */
    uint8_t  data_ok;       /* 读回内容与写入一致 */
    int32_t  dir_rc;        /* 根目录条目数 */
    uint32_t boot_count;    /* 本次启动时读到的计数 */
    uint32_t total_blocks;
    uint32_t used_blocks;
    uint8_t  phase;         /* 0=未跑, 1=跑完 */
    int32_t  last_err;
} res_t;

static res_t s_res;

/* 内容：第 i 字节 = (i*7 + boot*13) & 0xFF，重启后 boot 变了所以内容也变，
 * 但我们只校验"写完立刻读回一致"，跨重启只校验计数。 */
static void fill(uint8_t *p, size_t n, uint32_t boot)
{
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 7u + boot * 13u);
}

static void run_selftest(void)
{
    memset(&s_res, 0, sizeof s_res);

    s_res.mount_rc = rpfm_fs_init();
    if (s_res.mount_rc != 0) {
        s_res.last_err = s_res.mount_rc;
        s_res.phase = 1;
        return;
    }

    lfs_t *fs = rpfm_fs();
    if (!fs) { s_res.last_err = -999; s_res.phase = 1; return; }

    /* 读上一次的计数。计数在文件最后 4 字节，所以必须先 seek 到
     * TEST_BYTES - 4。第一次跑时文件不存在，计数从 0 开始。
     *
     * 这里一开始写错过：只读了开头 4 字节，读到的是 fill() 生成的数据，
     * 于是 boot_count 打出来是个随机数（572199950）。 */
    uint32_t prev_boot = 0;
    {
        lfs_file_t f;
        if (lfs_file_open(fs, &f, TEST_FILE, LFS_O_RDONLY) == 0) {
            if (lfs_file_size(fs, &f) >= (lfs_soff_t)TEST_BYTES) {
                if (lfs_file_seek(fs, &f, TEST_BYTES - 4, LFS_SEEK_SET) >= 0) {
                    lfs_ssize_t n = lfs_file_read(fs, &f, &prev_boot, sizeof prev_boot);
                    if (n != (lfs_ssize_t)sizeof prev_boot) prev_boot = 0;
                }
            }
            lfs_file_close(fs, &f);
        }
    }
    s_res.boot_count = prev_boot + 1;

    /* 写：一个 3000 字节的缓冲，最后 4 字节是计数。 */
    static uint8_t wbuf[TEST_BYTES];
    fill(wbuf, TEST_BYTES, s_res.boot_count);
    memcpy(wbuf + TEST_BYTES - 4, &s_res.boot_count, 4);

    lfs_file_t f;
    s_res.write_rc = lfs_file_open(fs, &f, TEST_FILE,
                                   LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (s_res.write_rc == 0) {
        lfs_ssize_t w = lfs_file_write(fs, &f, wbuf, TEST_BYTES);
        if (w != (lfs_ssize_t)TEST_BYTES) s_res.write_rc = (int32_t)w ? (int32_t)w : -1;
        int rc = lfs_file_close(fs, &f);
        if (s_res.write_rc == 0) s_res.write_rc = rc;
    }

    /* 读回来比对。 */
    static uint8_t rbuf[TEST_BYTES];
    if (lfs_file_open(fs, &f, TEST_FILE, LFS_O_RDONLY) == 0) {
        lfs_ssize_t r = lfs_file_read(fs, &f, rbuf, TEST_BYTES);
        s_res.read_rc = (int32_t)r;
        lfs_file_close(fs, &f);
    } else {
        s_res.read_rc = -1;
    }

    s_res.data_ok = (s_res.read_rc == TEST_BYTES &&
                     memcmp(wbuf, rbuf, TEST_BYTES) == 0) ? 1 : 0;

    /* 列根目录。 */
    lfs_dir_t d;
    int32_t n = 0;
    if (lfs_dir_open(fs, &d, "/") == 0) {
        struct lfs_info info;
        while (lfs_dir_read(fs, &d, &info) > 0) {
            /* lfs_dir_read 会把 "." 和 ".." 也报出来，跳过 */
            if (strcmp(info.name, ".") && strcmp(info.name, "..")) n++;
        }
        lfs_dir_close(fs, &d);
        s_res.dir_rc = n;
    } else {
        s_res.dir_rc = -1;
    }

    rpfm_fs_stat(&s_res.total_blocks, &s_res.used_blocks);
    s_res.phase = 1;
}

/* ---- USB ------------------------------------------------------------- */

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance; (void)report_id; (void)report_type;

    if (bufsize < 4) return;
    uint8_t cmd = buffer[0];
    uint8_t len = buffer[2];
    if (len > 60 || bufsize < (uint16_t)(3 + len + 1)) return;
    if (rpfm_crc8(buffer, 63) != buffer[63]) return;

    if (cmd == CMD_BOOTSEL) reset_usb_boot(0, 0);
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type;
    if (reqlen < RPFM_FRAME_SIZE) return 0;

    memset(buffer, 0, RPFM_FRAME_SIZE);

    buffer[0] = 0;
    buffer[1] = s_res.phase ? 0x01 : 0x00;
    buffer[2] = 0; buffer[3] = 0;
    buffer[4] = 0; buffer[5] = 0; buffer[6] = 0; buffer[7] = 0;

    uint8_t *d = buffer + 8;
    d[0] = 'L'; d[1] = 'F'; d[2] = 'S'; d[3] = 1;

    /* 所有数值按 LE32 排，上位机顺序读 */
    int32_t vals[6] = {
        s_res.mount_rc, s_res.write_rc, s_res.read_rc,
        s_res.dir_rc, (int32_t)s_res.boot_count, s_res.last_err
    };
    for (int i = 0; i < 6; i++) {
        d[4 + i*4 + 0] = (uint8_t)(vals[i] & 0xFF);
        d[4 + i*4 + 1] = (uint8_t)((vals[i] >> 8) & 0xFF);
        d[4 + i*4 + 2] = (uint8_t)((vals[i] >> 16) & 0xFF);
        d[4 + i*4 + 3] = (uint8_t)((vals[i] >> 24) & 0xFF);
    }
    d[28] = s_res.data_ok;
    d[29] = s_res.formatted;

    uint32_t st[2] = { s_res.total_blocks, s_res.used_blocks };
    for (int i = 0; i < 2; i++) {
        d[30 + i*4 + 0] = (uint8_t)(st[i] & 0xFF);
        d[30 + i*4 + 1] = (uint8_t)((st[i] >> 8) & 0xFF);
        d[30 + i*4 + 2] = (uint8_t)((st[i] >> 16) & 0xFF);
        d[30 + i*4 + 3] = (uint8_t)((st[i] >> 24) & 0xFF);
    }

    return RPFM_FRAME_SIZE;
}

int main(void)
{
    /* 自检在 tud_init() 之前跑完：没有任何中断在 flash 里、
     * 没有第二个核，是 XIP 停摆最安全的时刻。 */
    run_selftest();

    gpio_init(PIN_LED);
    gpio_set_dir(PIN_LED, GPIO_OUT);
    tud_init(BOARD_TUD_RHPORT);

    bool on = false;
    absolute_time_t next = make_timeout_time_ms(250);
    while (true) {
        tud_task();
        if (time_reached(next)) {
            on = !on;
            gpio_put(PIN_LED, on);
            next = make_timeout_time_ms(250);
        }
    }
    return 0;
}
