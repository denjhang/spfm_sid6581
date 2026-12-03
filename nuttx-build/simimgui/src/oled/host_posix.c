/* host_posix.c - open/read/close 的包装实现
 *
 * 只有 oled_ui.c 会被 -DHOST_POSIX_WRAP_IO 编，宏替换成 host_*_wrap。
 * 这个文件自己不定义那个宏，所以下面调用的是 msvcrt 的真函数。
 */
#include <stdarg.h>
#include <string.h>

#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "host_conmon.h"

extern int host_conmon_read(char *buf, int cap);

int host_open_wrap(const char *path, int flags, ...)
{
    /* /dev/conmon：板上是 NuttX 的控制台环形缓冲，PC 上由 host_conmon 顶替 */
    if (path && strcmp(path, "/dev/conmon") == 0) {
        return HOST_CONMON_FD;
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
    return _close(fd);
}
