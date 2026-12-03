/* png_write.h - 最小的 PNG 写出（无第三方库）
 *
 * h5 版有「导出 PNG」。Win32 这边不引 libpng（多一个依赖不值），
 * 直接手写 PNG：IHDR + IDAT + IEND，deflate 用**存储块**（不压缩），
 * 只有 CRC32 和 Adler32 两个小函数。
 *
 * 128x128 RGBA 一个文件约 66 KB。够用，也不必纠结压缩率。
 */
#ifndef PNG_WRITE_H
#define PNG_WRITE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* rgba: width*height*4 字节，行优先。成功返回 0。 */
int png_write_rgba(const char *path, const uint8_t *rgba, int width, int height);

#ifdef __cplusplus
}
#endif

#endif /* PNG_WRITE_H */
