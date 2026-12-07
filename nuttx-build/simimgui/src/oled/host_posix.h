/* host_posix.h - 让板上的 oled_ui.c 能在 Windows 上原样编译
 *
 * oled_ui.c 用的是 POSIX 的东西：open/read/write/close、clock_gettime、
 * signal。MinGW 的 msvcrt 已经有 open/read/write/close（io.h 里就有），
 * 缺的只是几个宏和常量。所以这里只补宏，**不重新声明任何函数** ——
 * 重新声明会和 io.h 里的原型打架（read 返回 int 不是 ssize_t）。
 *
 * 用 -include host_posix.h 强制包含，**不改 oled_ui.c 一个字**。
 *
 * ## /dev/conmon 怎么处理
 *
 * oled_ui.c 里有 `open(MON_PATH, O_RDONLY | O_NONBLOCK)` 和 `read(s_monfd, ...)`。
 * PC 上这个路径不存在，open 返回 -1，Console 页显示 "no /dev/conmon"。
 *
 * 为了让它真的能显示内容，这里把 open/read/close 换成同名包装：
 *   - 路径是 "/dev/conmon" → 返回魔法 fd 1001，read 从 host_conmon 取
 *   - 其它路径（/mnt/xipfs/UILOG、WTRACE 等）→ 原样转给 msvcrt
 * 包装函数定义在 host_posix.c。宏只在本头文件被 -include 时生效。
 */
#ifndef HOST_POSIX_H
#define HOST_POSIX_H

#ifdef _WIN32

#include <io.h>
#include <fcntl.h>
#include <time.h>
#include <signal.h>

/* Windows 没有非阻塞文件设备 */
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif

/* MinGW 的 signal.h 没有 SIGHUP（Windows 没有这个信号） */
#ifndef SIGHUP
#define SIGHUP 1
#endif

/* ===== /dev/conmon 包装 =====
 *
 * 只在**定义了 HOST_POSIX_WRAP_IO** 的编译单元里生效（也就是 oled_ui.c
 * 那一个文件）。host_posix.c 自己不定义它，所以包装函数里能调用真正的
 * open/read/close，不会递归。
 */
#ifdef HOST_POSIX_WRAP_IO

#ifdef __cplusplus
extern "C" {
#endif
int host_open_wrap(const char *path, int flags, ...);
int host_read_wrap(int fd, void *buf, unsigned int n);
int host_close_wrap(int fd);
int host_ioctl(int fd, unsigned long req, ...);
#ifdef __cplusplus
}
#endif

#define open  host_open_wrap
#define read  host_read_wrap
#define close host_close_wrap
#define ioctl host_ioctl

#endif /* HOST_POSIX_WRAP_IO */

#endif /* _WIN32 */

#endif /* HOST_POSIX_H */
