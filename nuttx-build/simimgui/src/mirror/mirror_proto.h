/* mirror_proto.h - 实时镜像协议（PC 端和板端共用的定义）
 *
 * ## 为什么需要新协议
 *
 * 板上 sh1107_page.c 已经有 sh1107_trace_*（录原始 I2C 事务，4 KB），
 * 但那个是**离线**用的：录满就停，靠走查结束后一次性抠出来。实时镜像
 * 要的是每帧都往外送，而且不能把 NSH 的控制台搞乱。
 *
 * ## 帧格式
 *
 * 一个包就是**一整帧**，2048 字节的 SH1107 页格式（和 LUMEN 的 gfx 一致，
 * 也就是旋转前的逻辑帧）。PC 端拿到之后按 rot 做一次 sh1107_page_bytes
 * 的反变换就能显示 —— 和 replay 用的是同一套代码。
 *
 *     偏移  长度  内容
 *     0     4     魔数 "MSH1"
 *     4     2     seq（LE，回绕计数，用来丢重复/乱序）
 *     6     1     rot（0/90/180/270）
 *     7     1     flags：bit0 = 显示开，bit1 = 这是关键帧（后面都是增量）
 *     8     2     len（LE，本包 fb 字节数，正常 = 2048）
 *     10    len   fb
 *     10+len 2    CRC16-CCITT（LE，覆盖 seq..fb）
 *
 * 一个包 2060 字节。115200 8N1 = 11520 B/s ⇒ 约 5.6 帧/s；
 * 921600 ⇒ 约 45 帧/s。够镜像用了。
 *
 * ## 为什么整帧而不是增量
 *
 * 脏页掩码只有 16 位，增量看起来能省 90% 带宽，但只要丢一个包，屏幕就
 * 永久花掉（没有重传）。整帧 2048 字节在 921600 下只要 22 ms，
 * 而且天然自愈：任何一个包坏了，下一帧就恢复正常。
 *
 * ## 板端怎么接
 *
 * 见 nuttx-build/nuttx-patch/apps/oled_ui/mirror_stream.c：
 * 在 sh1107_flush_pages 末尾调一下 mirror_stream_push()，
 * 由它把帧写到配置好的设备（默认 /dev/ttyGS0，即 USB CDC 的第二个口，
 * 不和 NSH 抢 /dev/console）。
 */
#ifndef MIRROR_PROTO_H
#define MIRROR_PROTO_H

/* ===== 常量 ===== */

#define MIRROR_MAGIC0   'M'
#define MIRROR_MAGIC1   'S'
#define MIRROR_MAGIC2   'H'
#define MIRROR_MAGIC3   '1'

#define MIRROR_HDR_LEN      10
#define MIRROR_FB_BYTES     2048        /* 128 x 16 页 */
#define MIRROR_CRC_LEN      2
#define MIRROR_PKT_LEN      (MIRROR_HDR_LEN + MIRROR_FB_BYTES + MIRROR_CRC_LEN)

#define MIRROR_FLAG_DISPLAY_ON  0x01
#define MIRROR_FLAG_KEYFRAME    0x02

/* ===== CRC16-CCITT（多项式 0x1021，初值 0xFFFF，不取反）=====
 *
 * 和板上那份完全一致，逐字节可复现。 */
static inline unsigned short mirror_crc16(const unsigned char *p, int n)
{
    unsigned short crc = 0xFFFFu;
    for (int i = 0; i < n; i++) {
        crc ^= (unsigned short)((unsigned short)p[i] << 8);
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000u) ? (unsigned short)((crc << 1) ^ 0x1021u)
                                  : (unsigned short)(crc << 1);
        }
    }
    return crc;
}

/* 组一个完整的帧包。返回写入 out 的字节数（= MIRROR_PKT_LEN）。
 * out 至少 MIRROR_PKT_LEN 字节。板端用它。 */
static inline int mirror_build_packet(unsigned char *out,
                                      const unsigned char *fb, int len,
                                      unsigned short seq, int rot, int flags)
{
    if (len > MIRROR_FB_BYTES) len = MIRROR_FB_BYTES;

    out[0] = MIRROR_MAGIC0;
    out[1] = MIRROR_MAGIC1;
    out[2] = MIRROR_MAGIC2;
    out[3] = MIRROR_MAGIC3;
    out[4] = (unsigned char)(seq & 0xFF);
    out[5] = (unsigned char)((seq >> 8) & 0xFF);
    out[6] = (unsigned char)rot;
    out[7] = (unsigned char)flags;
    out[8] = (unsigned char)(len & 0xFF);
    out[9] = (unsigned char)((len >> 8) & 0xFF);

    /* 不足 MIRROR_FB_BYTES 时补 0，让包长恒等于 MIRROR_PKT_LEN，
     * PC 端每帧的成败率只取决于 CRC 通不通。 */
    for (int i = 0; i < len; i++) out[MIRROR_HDR_LEN + i] = fb[i];
    for (int i = len; i < MIRROR_FB_BYTES; i++) out[MIRROR_HDR_LEN + i] = 0;

    unsigned short crc = mirror_crc16(out + 4, MIRROR_PKT_LEN - 4 - MIRROR_CRC_LEN);
    out[MIRROR_PKT_LEN - 2] = (unsigned char)(crc & 0xFF);
    out[MIRROR_PKT_LEN - 1] = (unsigned char)((crc >> 8) & 0xFF);

    return MIRROR_PKT_LEN;
}

/* 校验一个完整的包。返回 1 = 好包。PC 端用它。 */
static inline int mirror_check_packet(const unsigned char *pkt)
{
    if (pkt[0] != MIRROR_MAGIC0 || pkt[1] != MIRROR_MAGIC1 ||
        pkt[2] != MIRROR_MAGIC2 || pkt[3] != MIRROR_MAGIC3) return 0;

    unsigned short want = (unsigned short)(pkt[MIRROR_PKT_LEN - 2] |
                                          ((unsigned short)pkt[MIRROR_PKT_LEN - 1] << 8));
    unsigned short got  = mirror_crc16(pkt + 4, MIRROR_PKT_LEN - 4 - MIRROR_CRC_LEN);
    return want == got;
}

#endif /* MIRROR_PROTO_H */
