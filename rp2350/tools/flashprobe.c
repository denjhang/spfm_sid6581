/* flashprobe.c (host) - 读固件 src/flashprobe.c 采集的 QSPI flash 信息。
 *
 * 数据布局必须和固件里 tud_hid_get_report_cb() 的填充顺序逐字节一致：
 *   帧字节 0-7  标准上行头（seq/status/buf_level/tick）
 *   帧字节 8    'F' 'L' 版本 flags
 *   帧字节 12   JEDEC: manufacturer, memory type, capacity code
 *   帧字节 15   1<<capacity（>31 时为 0）
 *   帧字节 16   FLASH_DEVINFO 枚举
 *   帧字节 17   FLASH_DEVINFO 字节数（LE32）
 *   帧字节 21   SFDP 密度（bit，LE32）
 *   帧字节 25   Unique ID 8 字节
 *   帧字节 33   写测试: prog_ok, alias_4m, alias_8m, alias_12m, erased_ok
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "rpfm_link.h"

static const char *vendor_name(uint8_t m)
{
    switch (m) {
    case 0xEF: return "Winbond";
    case 0xC2: return "Macronix";
    case 0xC8: return "GigaDevice";
    case 0x20: return "Micron/ST";
    case 0x1F: return "Adesto/Atmel";
    case 0x9D: return "ISSI";
    case 0x0B: return "XTX";
    case 0x5E: return "Zbit";
    case 0x85: return "Puya";
    case 0x68: return "Boya";
    case 0xA1: return "Fudan";
    case 0xBF: return "SST";
    case 0x01: return "Spansion/Cypress";
    default:   return "unknown";
    }
}

int main(void)
{
    if (rpfm_link_open() != 0) {
        fprintf(stderr, "board not found (VID 2E8A PID 1090).\n");
        fprintf(stderr, "Flash the probe firmware first:\n");
        fprintf(stderr, "  bash rp2350/scripts/flash.sh build/flashprobe.uf2\n");
        return 1;
    }

    /* 发一帧 CMD_QUERY 把固件的上行数据拉下来。整帧 64 字节原样拿回来，
     * 不做解析——探针数据的布局只有固件和这个文件知道。
     * rpfm_link_query_raw 已经去掉了 report id，所以 raw[0] 是帧字节 0。 */
    uint8_t raw[64];
    if (!rpfm_link_query_raw(raw, sizeof raw + 1)) {
        fprintf(stderr, "GetInputReport failed\n");
        rpfm_link_close();
        return 1;
    }

    const uint8_t *d = raw + 8;
    if (d[0] != 'F' || d[1] != 'L') {
        fprintf(stderr, "not a flashprobe firmware (magic %02X %02X)\n", d[0], d[1]);
        fprintf(stderr, "flash build/flashprobe.uf2 first\n");
        rpfm_link_close();
        return 1;
    }

    uint8_t flags    = d[3];
    uint8_t mf       = d[4], mt = d[5], cap = d[6];
    uint8_t cap_code = d[7];
    uint8_t dv_enum  = d[8];
    uint32_t dv_bytes = (uint32_t)d[9] | ((uint32_t)d[10] << 8) |
                        ((uint32_t)d[11] << 16) | ((uint32_t)d[12] << 24);
    uint32_t sfdp_bits = (uint32_t)d[13] | ((uint32_t)d[14] << 8) |
                         ((uint32_t)d[15] << 16) | ((uint32_t)d[16] << 24);
    uint8_t prog_ok   = d[25];
    uint8_t a4 = d[26], a8 = d[27], a12 = d[28], eras = d[29];

    printf("=== QSPI flash probe ===\n\n");

    printf("flags 0x%02X  (JEDEC=%d SFDP=%d UID=%d RWTEST=%d)\n\n",
           flags, !!(flags & 1), !!(flags & 2), !!(flags & 4), !!(flags & 8));

    if (flags & 1) {
        printf("JEDEC ID   : %02X %02X %02X\n", mf, mt, cap);
        printf("  vendor   : %s\n", vendor_name(mf));
        printf("  capacity : code 0x%02X", cap);
        if (cap < 32) printf(" = %u bit = %u KB\n", 1u << cap, (1u << cap) / 1024u);
        else          printf(" (invalid)\n");
        printf("  size_code: 0x%02X", cap_code);
        if (cap_code) printf(" = %u bytes", cap_code * 1024u * 1024u);
        printf("\n\n");
    } else {
        printf("JEDEC ID   : NO RESPONSE\n\n");
    }

    if (flags & 2) {
        printf("SFDP       : present");
        if (sfdp_bits && sfdp_bits != 0xFFFFFFFFu)
            printf(", density = %u bytes (%.1f MB)", sfdp_bits / 8u, sfdp_bits / 8.0 / 1024 / 1024);
        printf("\n\n");
    } else {
        printf("SFDP       : NO RESPONSE\n\n");
    }

    if (flags & 4) {
        printf("Unique ID  : ");
        for (int i = 0; i < 8; i++) printf("%02X", d[17 + i]);
        printf("\n\n");
    } else {
        printf("Unique ID  : NO RESPONSE\n\n");
    }

    printf("DEVINFO    : enum %u -> %u bytes (%.1f MB)\n",
           dv_enum, dv_bytes, dv_bytes / 1024.0 / 1024.0);
    printf("  NOTE     : this is PICO_FLASH_SIZE_BYTES from the build, not the chip.\n\n");

    if (flags & 8) {
        printf("Write test @ 0xF00000:\n");
        printf("  erased reads 0xFF : %s\n", eras ? "yes" : "NO");
        printf("  program+readback  : %s\n", prog_ok ? "match" : "MISMATCH");
        if (prog_ok) {
            printf("  alias @ 0x300000  : %s\n", a4  ? "SAME -> chip is 4 MB"  : "different");
            printf("  alias @ 0x700000  : %s\n", a8  ? "SAME -> chip is 8 MB"  : "different");
            printf("  alias @ 0xB00000  : %s\n", a12 ? "SAME -> chip is 12 MB" : "different");

            if (a4)       printf("\n>>> REAL SIZE: 4 MB\n");
            else if (a8)  printf("\n>>> REAL SIZE: 8 MB\n");
            else if (a12) printf("\n>>> REAL SIZE: 12 MB\n");
            else          printf("\n>>> REAL SIZE: >= 16 MB\n");
        }
        printf("\n");
    } else {
        printf("Write test : SKIPPED (JEDEC says < 8 MB, or no JEDEC)\n\n");
    }

    rpfm_link_close();
    return 0;
}
