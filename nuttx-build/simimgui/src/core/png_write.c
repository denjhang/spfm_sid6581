/* png_write.c - 手写 PNG（不用 libpng / zlib）
 *
 * PNG 的最小结构：
 *   89 50 4E 47 0D 0A 1A 0A      签名
 *   IHDR  宽 高 位深 颜色类型 压缩 过滤 隔行
 *   IDAT  zlib 流（这里全用存储块，不压缩）
 *   IEND
 *
 * 每个块 = [长度 4B 大端][类型 4B][数据][CRC32 4B]。
 * zlib 流 = [78 01][deflate 存储块…][Adler32 4B 大端]，
 * 存储块 = [BFINAL/BTYPE=00 一个字节][LEN 2B LE][NLEN 2B LE][原始数据]，
 * 每块最多 65535 字节。
 */
#include "png_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ===== CRC32（PNG 用的标准多项式，初值全 1，末尾取反）===== */

static uint32_t s_crc_table[256];
static int      s_crc_ready;

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        s_crc_table[n] = c;
    }
    s_crc_ready = 1;
}

static uint32_t crc32_buf(const uint8_t *buf, size_t len)
{
    if (!s_crc_ready) crc_init();

    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c = s_crc_table[(c ^ buf[i]) & 0xFF] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

/* ===== Adler32（zlib 流尾）===== */

static uint32_t adler32_buf(const uint8_t *buf, size_t len)
{
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; i++) {
        a = (a + buf[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

/* ===== 写大端 ===== */

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >>  8);
    p[3] = (uint8_t)(v);
}

static int write_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);

    if (fwrite(hdr, 1, 8, f) != 8) return -1;
    if (len && fwrite(data, 1, len, f) != len) return -1;

    /* CRC 覆盖"类型 + 数据" */
    uint8_t *all = (uint8_t *)malloc(len + 4);
    if (!all) return -1;
    memcpy(all, type, 4);
    if (len) memcpy(all + 4, data, len);
    uint32_t crc = crc32_buf(all, len + 4);
    free(all);

    uint8_t tail[4];
    put_be32(tail, crc);
    if (fwrite(tail, 1, 4, f) != 4) return -1;
    return 0;
}

int png_write_rgba(const char *path, const uint8_t *rgba, int width, int height)
{
    if (!path || !rgba || width <= 0 || height <= 0) return -1;

    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    if (fwrite(sig, 1, 8, f) != 8) { fclose(f); return -1; }

    /* ---- IHDR ---- */
    uint8_t ihdr[13];
    put_be32(ihdr,     (uint32_t)width);
    put_be32(ihdr + 4, (uint32_t)height);
    ihdr[8]  = 8;    /* 位深 */
    ihdr[9]  = 6;    /* 颜色类型：RGBA */
    ihdr[10] = 0;    /* 压缩：deflate */
    ihdr[11] = 0;    /* 过滤：自适应 */
    ihdr[12] = 0;    /* 隔行：无 */
    if (write_chunk(f, "IHDR", ihdr, 13) != 0) { fclose(f); return -1; }

    /* ---- 原始扫描线：每行前面加一个过滤类型字节 0 ---- */
    size_t rowbytes  = (size_t)width * 4;
    size_t rawlen    = (rowbytes + 1) * (size_t)height;
    uint8_t *raw     = (uint8_t *)malloc(rawlen);
    if (!raw) { fclose(f); return -1; }

    for (int y = 0; y < height; y++) {
        uint8_t *dst = raw + (size_t)y * (rowbytes + 1);
        dst[0] = 0;   /* filter: None */
        memcpy(dst + 1, rgba + (size_t)y * rowbytes, rowbytes);
    }

    /* ---- zlib 流：2 字节头 + 存储块 + Adler32 ---- */
    size_t maxblocks = (rawlen + 65534) / 65535;
    size_t zlen      = 2 + rawlen + maxblocks * 5 + 4;
    uint8_t *z       = (uint8_t *)malloc(zlen);
    if (!z) { free(raw); fclose(f); return -1; }

    size_t zp = 0;
    z[zp++] = 0x78;    /* CMF: deflate, 32K window */
    z[zp++] = 0x01;    /* FLG: 无字典，最快 */

    size_t off = 0;
    while (off < rawlen) {
        size_t n = rawlen - off;
        if (n > 65535) n = 65535;

        int final = (off + n >= rawlen) ? 1 : 0;
        z[zp++] = (uint8_t)(final ? 0x01 : 0x00);   /* BFINAL + BTYPE=00 */
        z[zp++] = (uint8_t)(n & 0xFF);
        z[zp++] = (uint8_t)((n >> 8) & 0xFF);
        z[zp++] = (uint8_t)(~n & 0xFF);
        z[zp++] = (uint8_t)((~n >> 8) & 0xFF);
        memcpy(z + zp, raw + off, n);
        zp += n;
        off += n;
    }

    put_be32(z + zp, adler32_buf(raw, rawlen));
    zp += 4;

    int rc = write_chunk(f, "IDAT", z, (uint32_t)zp);
    if (rc == 0) rc = write_chunk(f, "IEND", NULL, 0);

    free(z);
    free(raw);
    fclose(f);
    return rc;
}
