/* host_conmon.c - /dev/conmon 的 PC 侧替身
 *
 * 板上 conmon 是 NuttX 的 4096 字节控制台环形缓冲：只读、读过就没了。
 * 这里做成一样的语义 —— 读走就消费掉，不重复。
 */
#include "host_conmon.h"

#include <string.h>
#include <windows.h>

#define CAP 4096

static char             s_ring[CAP];
static int              s_head;      /* 读位置 */
static int              s_tail;      /* 写位置 */
static CRITICAL_SECTION s_lock;
static volatile LONG    s_init;

static void ensure_lock(void)
{
    if (InterlockedCompareExchange(&s_init, 1, 0) == 0) {
        InitializeCriticalSection(&s_lock);
    }
}

void host_conmon_write(const char *data, int len)
{
    if (!data || len <= 0) return;

    ensure_lock();
    EnterCriticalSection(&s_lock);

    for (int i = 0; i < len; i++) {
        int next = (s_tail + 1) % CAP;
        if (next == s_head) {
            /* 满了：丢掉最老的一个字节（板上也是这个行为） */
            s_head = (s_head + 1) % CAP;
        }
        s_ring[s_tail] = data[i];
        s_tail = next;
    }

    LeaveCriticalSection(&s_lock);
}

/* 给 host_posix.h 的 read() 包装用 */
extern int host_conmon_read(char *buf, int cap);
int host_conmon_read(char *buf, int cap)
{
    ensure_lock();
    EnterCriticalSection(&s_lock);

    int n = 0;
    while (n < cap && s_head != s_tail) {
        buf[n++] = s_ring[s_head];
        s_head = (s_head + 1) % CAP;
    }

    LeaveCriticalSection(&s_lock);
    return n;
}
