/*
 * flashprobe.c - 板载 QSPI flash 型号与容量探针（独立固件，不播放）
 *
 * 为什么单独做一个固件：flash_do_cmd() 和 flash_range_erase() 在执行的
 * 那几毫秒里 XIP 是关的，任何在 flash 里的中断/代码都不能跑。放在
 * main.c 里要处理 Core 1 的 lockout，放在这里就干脆在 tud_init() 之前
 * 一次性做完，做完全部结果存在 RAM 里，之后 USB 只是把结果读出去。
 *
 * 探测分四种，互相独立，任何一项失败都不影响其它项：
 *
 *   1. JEDEC ID (0x9F)   —— 厂商 + 型号 + 容量指数
 *   2. SFDP (0x5A)       —— 4 字节签名 "SFDP" + 密度，权威容量来源
 *   3. Unique ID (0x4B)  —— 8 字节，确认能双向通信
 *   4. 高地址擦-写-读回  —— 唯一能证明"这么大的地址真的能用"的测试
 *
 * 第 4 项是全片唯一有破坏性的操作，但只碰固件之外的空白区：
 * 固件只占前 32 KB，测试地址最低也在 3 MB。而且高地址在容量不足的
 * 芯片上会回绕，所以擦 0xF00000 在 4 MB 芯片上实际擦的是 0x300000
 * —— 也就是 3 MB，仍然是空白区。
 *
 * 回绕检测的原理：在 0xF00000 写一个魔数，然后去 0x300000（4 MB 芯片的
 * 回绕目标）、0x700000（8 MB）、0xB00000（12 MB）各读一遍。哪个地址也读
 * 到同一个魔数，说明 0xF00000 就是它 —— 芯片没有那么大。
 *
 * USB 描述符和 VID/PID 与主固件完全一致，所以上位机 rpfm_link 认得出它。
 */

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/flash.h"
#include "tusb.h"
#include "protocol.h"

#define PIN_LED 25

/* ---- 测试地址 -------------------------------------------------------- *
 * 只在固件之外的空区。检验每个值的回绕落点都不是 0（那会砸到固件）：
 *   0xF00000 & 0x3FFFFF = 0x300000  (4 MB 芯片)
 *   0xF00000 & 0x7FFFFF = 0x700000  (8 MB 芯片)
 *   0xF00000 & 0xFFFFFF = 0xF00000  (16 MB 芯片)
 * 全部非 0，安全。 */
#define TEST_OFF   0xF00000u
#define ALIAS_4M   0x300000u
#define ALIAS_8M   0x700000u
#define ALIAS_12M  0xB00000u

#define PAT_LEN    256
static const uint8_t PAT_MAGIC[8] = { 0xA5, 0x5A, 0xC3, 0x3C, 0x0F, 0xF0, 0x69, 0x96 };

/* ---- 结果 ------------------------------------------------------------ *
 * 布局同时写在 tools/flashprobe.c 里，改一处必须改两处。字节 0-7 是标准
 * 上行头（seq/status/buf_level/tick），数据从字节 8 开始。 */
typedef struct {
    uint8_t  magic0, magic1, ver, flags;
    uint8_t  jedec[3];        /* manufacturer, memory type, capacity */
    uint8_t  jedec_size_code; /* 1 << capacity，容量 > 31 时为 0 */
    uint8_t  devinfo_enum;    /* flash_devinfo_size_t */
    uint32_t devinfo_bytes;   /* 换算出来的字节数 */
    uint32_t sfdp_density;    /* SFDP 密度，单位 bit */
    uint8_t  uid[8];
    uint8_t  prog_ok;         /* 0xF00000 写进去读回来一致 */
    uint8_t  alias_4m;        /* 0x300000 读到魔数 => 实为 4 MB */
    uint8_t  alias_8m;
    uint8_t  alias_12m;
    uint8_t  erased_ok;       /* 擦除后确实读到 0xFF */
} probe_res_t;

#define FLAG_JEDEC  0x01
#define FLAG_SFDP   0x02
#define FLAG_UID    0x04
#define FLAG_RWTEST 0x08

static probe_res_t s_res;

/* ---- 四种探测 -------------------------------------------------------- */

static void probe_jedec(void)
{
    uint8_t tx[4] = { 0x9F, 0x00, 0x00, 0x00 };
    uint8_t rx[4] = { 0 };

    uint32_t ints = save_and_disable_interrupts();
    flash_do_cmd(tx, rx, sizeof tx);
    restore_interrupts(ints);

    s_res.jedec[0] = rx[1];
    s_res.jedec[1] = rx[2];
    s_res.jedec[2] = rx[3];
    s_res.jedec_size_code = (rx[3] < 32) ? (uint8_t)(1u << rx[3]) : 0;

    /* 全 0 或全 FF 说明根本没通路 */
    if (rx[1] != 0x00 && rx[1] != 0xFF)
        s_res.flags |= FLAG_JEDEC;
}

static void probe_sfdp(void)
{
    /* 0x5A + 24 位地址 + 1 个 dummy，然后数据。读 SFDP 头 4 字节，
     * 正常是 ASCII "SFDP"；字节 4-7 是 SFDP 版本和参数头指针。 */
    uint8_t tx[8] = { 0x5A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    uint8_t rx[8] = { 0 };

    uint32_t ints = save_and_disable_interrupts();
    flash_do_cmd(tx, rx, sizeof tx);
    restore_interrupts(ints);

    if (rx[4] == 'S' && rx[5] == 'F' && rx[6] == 'D' && rx[7] == 'P')
        s_res.flags |= FLAG_SFDP;

    /* 参数头在 SFDP 偏移 0x08 处：本应是 1,0,1,0xFF 之类的小值，
     * 里面 0x0C..0x0F 是 JEDEC 基本参数表的长度和指针。
     * 这里只读表头拿密度，够用来和 JEDEC 对照。 */
    uint8_t tx2[12] = { 0x5A, 0x00, 0x00, 0x08, 0x00, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t rx2[12] = { 0 };
    ints = save_and_disable_interrupts();
    flash_do_cmd(tx2, rx2, sizeof tx2);
    restore_interrupts(ints);

    /* 若基本参数表存在，密度在参数表的第 4 个 dword，字节 4-7。 */
    if (rx2[4] == 0x01) {
        uint32_t tbl = rx2[6];
        uint8_t tx3[12] = { 0x5A, 0, 0, (uint8_t)tbl, 0, 0, 0, 0, 0, 0, 0, 0 };
        uint8_t rx3[12] = { 0 };
        ints = save_and_disable_interrupts();
        flash_do_cmd(tx3, rx3, sizeof tx3);
        restore_interrupts(ints);

        uint32_t density_bits = (uint32_t)rx3[4] | ((uint32_t)rx3[5] << 8) |
                                ((uint32_t)rx3[6] << 16) | ((uint32_t)rx3[7] << 24);
        if (density_bits != 0xFFFFFFFFu && density_bits != 0u)
            s_res.sfdp_density = density_bits;
    }
}

static void probe_uid(void)
{
    uint8_t id[8] = { 0 };
    uint32_t ints = save_and_disable_interrupts();
    flash_get_unique_id(id);
    restore_interrupts(ints);

    memcpy(s_res.uid, id, 8);
    for (int i = 0; i < 8; i++) {
        if (id[i] != 0x00 && id[i] != 0xFF) {
            s_res.flags |= FLAG_UID;
            break;
        }
    }
}

/* 真的有这么多地址吗 */
static void probe_rw(void)
{
    /* 安全门：JEDEC 明确报出 >= 2 MB 才做写测试。
     *
     * 算一遍所有可能的回绕落点（0xF00000 & (容量-1)）：
     *   1 MB  -> 0x000000  ← 砸在固件上，绝对不能跑
     *   2 MB  -> 0x100000  ← 1 MB 处，安全
     *   4 MB  -> 0x300000  ← 安全
     *   8 MB  -> 0x700000  ← 安全
     *  16 MB  -> 0xF00000  ← 安全
     * 所以下限是 2 MB，即 JEDEC capacity code >= 0x15。 */
    if (!(s_res.flags & FLAG_JEDEC) || s_res.jedec[2] < 0x15) {
        return;
    }

    uint8_t pat[PAT_LEN];
    memcpy(pat, PAT_MAGIC, 8);
    for (int i = 8; i < PAT_LEN; i++) pat[i] = (uint8_t)(i * 7 + 1);

    uint32_t ints = save_and_disable_interrupts();

    /* 先擦干净，包括所有可能被回绕命中的别名地址 */
    flash_range_erase(TEST_OFF, FLASH_SECTOR_SIZE);
    flash_range_erase(ALIAS_4M, FLASH_SECTOR_SIZE);
    flash_range_erase(ALIAS_8M, FLASH_SECTOR_SIZE);
    flash_range_erase(ALIAS_12M, FLASH_SECTOR_SIZE);

    /* 擦完先确认读到 0xFF（排除"擦除没生效"这种假象） */
    const uint8_t *p = (const uint8_t *)(XIP_BASE + TEST_OFF);
    s_res.erased_ok = (p[0] == 0xFF && p[PAT_LEN - 1] == 0xFF) ? 1 : 0;

    flash_range_program(TEST_OFF, pat, PAT_LEN);

    restore_interrupts(ints);

    /* 读回。注意每次读完都要让 XIP 缓存失效，flash_range_program 内部
     * 已经 flush 过，这里再读就是真数据。 */
    const uint8_t *base = (const uint8_t *)(XIP_BASE + TEST_OFF);
    s_res.prog_ok = (memcmp(base, pat, PAT_LEN) == 0) ? 1 : 0;

    if (s_res.prog_ok) {
        s_res.alias_4m  = (memcmp((const uint8_t *)(XIP_BASE + ALIAS_4M),  pat, 8) == 0);
        s_res.alias_8m  = (memcmp((const uint8_t *)(XIP_BASE + ALIAS_8M),  pat, 8) == 0);
        s_res.alias_12m = (memcmp((const uint8_t *)(XIP_BASE + ALIAS_12M), pat, 8) == 0);
        s_res.flags |= FLAG_RWTEST;
    }

    /* 收尾：把测试痕迹擦掉，免得以后看着像坏块 */
    ints = save_and_disable_interrupts();
    flash_range_erase(TEST_OFF, FLASH_SECTOR_SIZE);
    restore_interrupts(ints);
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

    if (cmd == CMD_BOOTSEL)
        reset_usb_boot(0, 0);
    /* CMD_QUERY 什么都不用做，结果在 get_report 里 */
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type;

    if (reqlen < RPFM_FRAME_SIZE) return 0;

    memset(buffer, 0, RPFM_FRAME_SIZE);

    buffer[0] = 0;                    /* seq */
    buffer[1] = s_res.flags;          /* status: 用探针的 flag 位 */
    buffer[2] = 0;                    /* buf_level */
    buffer[3] = 0;
    buffer[4] = 0;                    /* tick */
    buffer[5] = 0;
    buffer[6] = 0;
    buffer[7] = 0;

    /* 数据从字节 8 开始，56 字节够放 probe_res_t 的字段 */
    uint8_t *d = buffer + 8;
    d[0]  = 'F';
    d[1]  = 'L';
    d[2]  = 1;
    d[3]  = s_res.flags;
    d[4]  = s_res.jedec[0];
    d[5]  = s_res.jedec[1];
    d[6]  = s_res.jedec[2];
    d[7]  = s_res.jedec_size_code;
    d[8]  = s_res.devinfo_enum;
    d[9]  = (uint8_t)(s_res.devinfo_bytes & 0xFF);
    d[10] = (uint8_t)((s_res.devinfo_bytes >> 8) & 0xFF);
    d[11] = (uint8_t)((s_res.devinfo_bytes >> 16) & 0xFF);
    d[12] = (uint8_t)((s_res.devinfo_bytes >> 24) & 0xFF);
    d[13] = (uint8_t)(s_res.sfdp_density & 0xFF);
    d[14] = (uint8_t)((s_res.sfdp_density >> 8) & 0xFF);
    d[15] = (uint8_t)((s_res.sfdp_density >> 16) & 0xFF);
    d[16] = (uint8_t)((s_res.sfdp_density >> 24) & 0xFF);
    memcpy(d + 17, s_res.uid, 8);
    d[25] = s_res.prog_ok;
    d[26] = s_res.alias_4m;
    d[27] = s_res.alias_8m;
    d[28] = s_res.alias_12m;
    d[29] = s_res.erased_ok;

    return RPFM_FRAME_SIZE;
}

/* ---- main ------------------------------------------------------------ */

int main(void)
{
    /* 先探测，再启 USB。探测期间没有任何中断、没有第二个核、没有副本
     * 在 flash 里跑，是 XIP 停摆最安全的时刻。 */
    memset(&s_res, 0, sizeof s_res);
    s_res.magic0 = 'F';
    s_res.magic1 = 'L';
    s_res.ver = 1;

    probe_jedec();
    probe_sfdp();
    probe_uid();

    /* 注意：这个数不是芯片真实容量的证据。flash_devinfo_get_cs_size() 在
     * 定义了 PICO_FLASH_SIZE_BYTES 时会直接返回编译期的值（本目标设成
     * 16 MB，为了让写测试能通过 flash_range_erase 的 hard_assert），所以
     * 它只说明"编译时以为有多大"。真实容量看 JEDEC、SFDP 和回绕测试。 */
    flash_devinfo_size_t sz = flash_devinfo_get_cs_size(0);
    s_res.devinfo_enum = (uint8_t)sz;
    s_res.devinfo_bytes = flash_devinfo_size_to_bytes(sz);

    probe_rw();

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
