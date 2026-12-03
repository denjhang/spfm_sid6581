/* mirror_hid_proto.h - HID 上行投屏协议（PC 与板端**共用同一个文件**）
 *
 * ## 为什么走 HID 而不是 CDC
 *
 * 实测（docs/NuttX_USBHID_RPFM_实测.md）：
 *   HID 每帧回执  2989 帧/s × 64 B = 191 KB/s
 *   CDC（实测）   ~150 KB/s，而且主机侧逐块 write 是瓶颈
 * 更关键的是 HID **已经枚举好了**（VID 2E8A / PID 1090，MI_02），
 * 不用开第二路 CDC、不用改内核配置、不用重烧。
 *
 * ## 上行报告的字节分布
 *
 * RPFM 的 getreport 每帧 64 字节，前 20 个字节已经被占满：
 *
 *   0      ack_seq
 *   1      status
 *   2..3   buf_level
 *   4..7   tick
 *   8..11  文件传输回执 magic（空闲时必须清零）
 *   12..15 writes 计数
 *   16..19 dropped 计数
 *   20..63 **空着** ← 投屏用这 44 字节
 *
 * ## chunk 格式（20..63）
 *
 *   20     'M'          魔数低字节
 *   21     'R'          魔数高字节
 *   22     frame_seq    帧号（低 8 位，回绕）
 *   23     chunk_idx    本 chunk 序号 0..N-1
 *   24     chunk_total  本帧共几个 chunk（54）
 *   25     chunk_len    本 chunk 有多少数据字节（1..38，最后一包可能少）
 *   26..63 data         最多 38 字节
 *
 * 一帧 2048 字节 ⇒ 54 个 chunk（53×38 + 34）。
 * 主机侧按 frame_seq 归组，收满 chunk_total 个才认这一帧；半帧丢弃。
 *
 * ## 为什么不是「按需拉整帧」
 *
 * GET_REPORT 一次只能回 64 字节，这是 HID 协议定的，绕不过去。
 * 但 2989 次/s 足够：54 次凑一帧 ⇒ 55 屏/s。
 */
#ifndef MIRROR_HID_PROTO_H
#define MIRROR_HID_PROTO_H

/* ===== 报告布局 ===== */

#define MHID_REPORT_LEN     64      /* 不含 report id */
#define MHID_PAYLOAD_OFS    20      /* 前 20 字节被 RPFM 占满 */
#define MHID_HDR_OFS        20
#define MHID_DATA_OFS       26
#define MHID_DATA_MAX       38      /* 26..63 */

#define MHID_MAGIC0         'M'
#define MHID_MAGIC1         'R'

/* 一帧 2048 字节需要几个 chunk */
#define MHID_FRAME_BYTES    2048
#define MHID_CHUNK_TOTAL    ((MHID_FRAME_BYTES + MHID_DATA_MAX - 1) / MHID_DATA_MAX)

/* ===== 板端填入（在 rpfm_getreport 里调）=====
 *
 * src  是 2048 字节的整帧，len 是有效长度（不足补 0）。
 * 每次调用吐一个 chunk 到 payload 的开头（即 buf + MHID_PAYLOAD_OFS）。
 * 没有帧可发时返回 0，并且**不改动** payload（主机看到没有 'M','R' 就知道没开）。
 *
 * 返回本 chunk 写入的字节数（= 6 + chunk_len）。
 */
static inline int mhid_fill_chunk(unsigned char *payload,   /* buf + 20 */
                                  const unsigned char *src, int len,
                                  unsigned *chunk_idx)
{
    if (!src || len <= 0) return 0;

    int total = (len + MHID_DATA_MAX - 1) / MHID_DATA_MAX;
    int idx   = (int)*chunk_idx;

    if (idx >= total) { *chunk_idx = 0; return 0; }

    int off = idx * MHID_DATA_MAX;
    int n   = len - off;
    if (n > MHID_DATA_MAX) n = MHID_DATA_MAX;

    payload[0] = MHID_MAGIC0;
    payload[1] = MHID_MAGIC1;
    payload[2] = 0;                     /* frame_seq，由调用方覆盖 */
    payload[3] = (unsigned char)idx;
    payload[4] = (unsigned char)total;
    payload[5] = (unsigned char)n;

    for (int i = 0; i < n; i++) payload[6 + i] = src[off + i];
    /* 尾部不用清零：主机只看 chunk_len 个字节 */

    *chunk_idx = (unsigned)(idx + 1);
    return 6 + n;
}

#endif /* MIRROR_HID_PROTO_H */
