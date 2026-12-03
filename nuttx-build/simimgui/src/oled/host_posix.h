/* host_posix.h - 让板上的 oled_ui.c 能在 Windows 上原样编译
 *
 * oled_ui.c 用的是 POSIX 的东西：open/read/write/close、clock_gettime、
 * signal。MinGW 的 msvcrt 已经有 open/read/write/close（io.h 里就有），
 * 缺的只是几个宏和常量。所以这里只补宏，**不重新声明任何函数** ——
 * 重新声明会和 io.h 里的原型打架（read 返回 int 不是 ssize_t）。
 *
 * 用 -include host_posix.h 强制包含，**不改 oled_ui.c 一个字**。
 */
#ifndef HOST_POSIX_H
#define HOST_POSIX_H

#ifdef _WIN32

#include <io.h>
#include <fcntl.h>
#include <time.h>
#include <signal.h>

/* Windows 没有非阻塞文件设备；我们的 /dev/conmon 本来就打不开，
 * open 返回 -1，oled_ui 走 "no /dev/conmon" 那条分支，行为正常。 */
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

#endif /* _WIN32 */

#endif /* HOST_POSIX_H */
