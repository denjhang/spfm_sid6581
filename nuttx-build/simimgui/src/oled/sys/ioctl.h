/* ioctl.h - MinGW 没有 <sys/ioctl.h>，这里补一个最小实现
 *
 * 板上的 oled_ui.c 会 `#include <sys/ioctl.h>` 并调 ioctl(fd, MIRRORIOC_GETBUF, &ptr)。
 * PC 模拟器里 /dev/mirrorshm 由 host_posix.c 的 open 包装顶替，ioctl 也由
 * 这里转成"把 host_sidstate 的结构体指针写出去"。
 *
 * **只给模拟器用**，加在 include path 最前面，不污染任何真实现。
 */
#ifndef HOST_SYS_IOCTL_H
#define HOST_SYS_IOCTL_H

#ifdef __cplusplus
extern "C" {
#endif

/* 和 NuttX 的两参数 _IOC(type, nr) 同值（type 0x4D, nr 1） */
#define MIRRORIOC_GETBUF   0x4D01

int host_ioctl(int fd, unsigned long req, ...);

#ifdef __cplusplus
}
#endif

/* oled_ui.c 里只写 `ioctl(...)`，没有带 sys/ 前缀，所以直接定义这个名字 */
#define ioctl host_ioctl

#endif /* HOST_SYS_IOCTL_H */
