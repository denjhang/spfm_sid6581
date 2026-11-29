/* lfstest.c (host) - 读 lfstest 固件的自检结果。
 *
 * 数据布局和固件 src/lfstest.c 的 tud_hid_get_report_cb() 逐字节对应：
 *   帧字节 0-7   标准上行头
 *   帧字节 8     'L' 'F' 'S' 版本
 *   帧字节 12    mount_rc, write_rc, read_rc, dir_rc, boot_count, last_err
 *                （六个 int32 LE）
 *   帧字节 36    data_ok, formatted, total_blocks, used_blocks
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "rpfm_link.h"

static int32_t rd32(const uint8_t *p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

int main(void)
{
    if (rpfm_link_open() != 0) {
        fprintf(stderr, "board not found (VID 2E8A PID 1090).\n");
        fprintf(stderr, "Flash the test firmware first:\n");
        fprintf(stderr, "  bash rp2350/scripts/flash.sh build/lfstest.uf2\n");
        return 1;
    }

    uint8_t raw[64];
    if (!rpfm_link_query_raw(raw, sizeof raw + 1)) {
        fprintf(stderr, "GetInputReport failed\n");
        rpfm_link_close();
        return 1;
    }

    const uint8_t *d = raw + 8;
    if (d[0] != 'L' || d[1] != 'F' || d[2] != 'S') {
        fprintf(stderr, "not the littlefs test firmware (magic %02X %02X %02X)\n",
                d[0], d[1], d[2]);
        fprintf(stderr, "flash build/lfstest.uf2 first\n");
        rpfm_link_close();
        return 1;
    }

    int32_t mount_rc = rd32(d + 4);
    int32_t write_rc = rd32(d + 8);
    int32_t read_rc  = rd32(d + 12);
    int32_t dir_rc   = rd32(d + 16);
    int32_t boot     = rd32(d + 20);
    int32_t last_err = rd32(d + 24);
    uint8_t data_ok  = d[28];
    uint8_t fmt      = d[29];
    uint32_t total   = (uint32_t)rd32(d + 30);
    uint32_t used    = (uint32_t)rd32(d + 34);

    printf("=== littlefs self test ===\n\n");
    printf("mount_rc   : %d %s\n", mount_rc,
           mount_rc == 0 ? "(mounted)" : "(FAILED)");
    if (mount_rc != 0) printf("last_err   : %d\n", last_err);
    printf("write_rc   : %d %s\n", write_rc, write_rc == 0 ? "(ok)" : "(FAILED)");
    printf("read_rc    : %d %s\n", read_rc,
           read_rc == 3000 ? "(3000 bytes)" : "(WRONG LENGTH)");
    printf("data_ok    : %s\n", data_ok ? "content matches" : "CONTENT MISMATCH");
    printf("dir_rc     : %d entries in /\n", dir_rc);
    printf("boot_count : %d   <- 每重启一次 +1，变了就说明真落到 flash\n", boot);
    printf("formatted  : %s\n", fmt ? "yes (first run)" : "no (already had a volume)");
    printf("blocks     : %u total, %u used, %u free (4 KB each)\n",
           total, used, total > used ? total - used : 0);
    printf("capacity   : %.1f MB\n", total * 4096.0 / 1024.0 / 1024.0);

    printf("\n");
    int pass = (mount_rc == 0 && write_rc == 0 && read_rc == 3000 &&
                data_ok && dir_rc >= 1);
    printf("%s\n", pass ? ">>> PASS" : ">>> FAIL");
    printf("重启板子再跑一次，boot_count 应该比这次大 1。\n");

    rpfm_link_close();
    return pass ? 0 : 1;
}
