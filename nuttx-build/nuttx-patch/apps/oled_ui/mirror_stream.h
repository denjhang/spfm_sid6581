/* mirror_stream.h - 板端实时镜像（见 mirror_stream.c 的注释） */
#ifndef MIRROR_STREAM_H
#define MIRROR_STREAM_H

#include <stdint.h>

/* 每帧调一次。fb 是 128x16 页格式的逻辑帧，rot 是当前旋转角。 */
void mirror_stream_push(const uint8_t *fb, int rot);

/* 是否真的打开了输出（串口或文件）。诊断用。 */
int  mirror_stream_active(void);

/* 实际用的路径（"", "/dev/ttyGS0", "/mnt/xipfs/MIRROR.BIN"）。 */
const char *mirror_stream_path(void);

/* 退出时调（可选） */
void mirror_stream_close(void);

#endif /* MIRROR_STREAM_H */
