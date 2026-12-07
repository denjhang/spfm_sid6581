/* host_posix.c - open/read/close/ioctl 的包装实现
 *
 * 只有 oled_ui.c 会被 -DHOST_POSIX_WRAP_IO 编，宏替换成 host_*_wrap。
 * 这个文件自己不定义那个宏，所以下面调用的是 msvcrt 的真函数。
 */
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "host_conmon.h"
#include "host_sidstate.h"

/* 和板上的 mirror_shm.h 同值（type 0x4D, nr 1） */
#define HOST_MIRRORIOC_GETBUF 0x4D01

extern int host_conmon_read(char *buf, int cap);

#define HOST_MIRRORSHM_FD 1002

int host_open_wrap(const char *path, int flags, ...)
{
    /* /dev/conmon：板上是 NuttX 的控制台环形缓冲，PC 上由 host_conmon 顶替 */
    if (path && strcmp(path, "/dev/conmon") == 0) {
        return HOST_CONMON_FD;
    }

    /* /dev/mirrorshm：板上是内核注册的共享内存，PC 上由 host_sidstate 顶替。
     * oled_ui.c 拿到这个 fd 之后马上 ioctl(MIRRORIOC_GETBUF) 取指针，
     * 见下面的 host_ioctl()。 */
    if (path && strcmp(path, "/dev/mirrorshm") == 0) {
        return HOST_MIRRORSHM_FD;
    }

    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }

    /* /mnt/xipfs/... 在 Windows 上不存在，映射到当前目录的相对路径，
     * 这样 --walk / --dump 的写文件路径在 PC 上也落得下来。 */
    if (path && strncmp(path, "/mnt/xipfs/", 11) == 0) {
        return _open(path + 11, flags, mode);
    }

    return _open(path, flags, mode);
}

/* ioctl 的最小替身：只认 MIRRORIOC_GETBUF。
 *
 * 板上这个 ioctl 返回的是内核里那块 static 结构体的地址；这里返回
 * host_sidstate 里那块。**两者布局完全一致**，因为它们 include 的是
 * 同一份 mirror_shm.h。 */
int host_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;

    if (fd != HOST_MIRRORSHM_FD) {
        return -1;
    }

    if (req == HOST_MIRRORIOC_GETBUF) {
        /* 调用点写的是 `ioctl(fd, MIRRORIOC_GETBUF, (unsigned long)&ptr)` ——
         * 传的是一个**整型地址**，不是指针。这里必须按 unsigned long 取，
         * 按 void* 取会拿到被截断/错位的值，解引用就是 SIGSEGV。 */
        uint64_t out;

        va_start(ap, req);
        out = va_arg(ap, uint64_t);
        va_end(ap);

        return host_sidstate_getbuf((void *)(uintptr_t)out);
    }

    return -1;
}

int host_read_wrap(int fd, void *buf, unsigned int n)
{
    if (fd == HOST_CONMON_FD) {
        return host_conmon_read((char *)buf, (int)n);
    }
    return _read(fd, buf, n);
}

int host_close_wrap(int fd)
{
    if (fd == HOST_CONMON_FD) {
        return 0;   /* 环是全局的，不能真关 */
    }
    if (fd == HOST_MIRRORSHM_FD) {
        return 0;   /* 同上：那块结构体是静态的 */
    }
    return _close(fd);
}
