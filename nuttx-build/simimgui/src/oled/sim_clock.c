/* sim_clock.c - 高精度时钟与等待（照抄 RPFM 的 src/spfm_transport.c）
 *
 * RPFM 命令行播放器的速度稳定性来自这三件事，这里原样搬过来：
 *
 *   1. 时钟用 QueryPerformanceCounter，整数微秒，无浮点漂移
 *      （spfm_transport.c:616 spfm_now_us）
 *   2. 等待分两级：left > 1500 µs 先粗睡到剩 1 ms，再用高精度
 *      waitable timer 收尾
 *      （spfm_transport.c:633 spfm_wait_until_us）
 *   3. 高精度 timer 用 CreateWaitableTimerExW(HIGH_RESOLUTION) 建一次复用；
 *      拿不到就退回普通 CreateWaitableTimerW
 *      （spfm_transport.c:425 hires_timer_create / 490 sleep_hprec_us）
 *
 * 只依赖 Windows 原生 API，**不引用 libvgm、不引用 RPFM 的任何东西**，
 * 因为 RPFM 那份还捆着串口传输层。
 */
#include <stdio.h>
#include <stdlib.h>

#include <windows.h>

#include "sim_clock.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

typedef HANDLE (WINAPI *create_waitable_timer_ex_w_t)(
    LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

static HANDLE s_hires;
static int    s_inited;
static int    s_period_set;

static HANDLE hires_create(void)
{
    HANDLE h = NULL;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");

    if (k32) {
        create_waitable_timer_ex_w_t fn = (create_waitable_timer_ex_w_t)
            (void *)GetProcAddress(k32, "CreateWaitableTimerExW");
        if (fn)
            h = fn(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                   TIMER_ALL_ACCESS);
    }
    if (!h) h = CreateWaitableTimerW(NULL, FALSE, NULL);
    return h;
}

void sim_clock_init(void)
{
    if (s_inited) return;

    /* Windows 默认 15.6 ms 粒度，Sleep 无论要多久都会被抡到那个边界上。
     * RPFM 在 spfm_open() 里也是第一件事就干这个。 */
    timeBeginPeriod(1);
    s_period_set = 1;

    s_hires = hires_create();
    s_inited = 1;
}

void sim_clock_shutdown(void)
{
    if (s_hires) { CloseHandle(s_hires); s_hires = NULL; }
    if (s_period_set) { timeEndPeriod(1); s_period_set = 0; }
    s_inited = 0;
}

int64_t sim_now_us(void)
{
    LARGE_INTEGER freq, now;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);

    /* 整数运算：一首几分钟的曲子一点点浮点漂移都会累积成听得出的走音。
     * 和 RPFM 的 spfm_now_us 完全一致。 */
    return (int64_t)(now.QuadPart / freq.QuadPart) * 1000000
         + (int64_t)((now.QuadPart % freq.QuadPart) * 1000000 / freq.QuadPart);
}

/* 粗睡：只保证"至少睡这么久"，不保证精度 */
static void coarse_sleep_us(uint32_t us)
{
    if (us >= 1000) {
        Sleep(us / 1000);
    } else if (us > 0) {
        Sleep(1);
    }
}

/* 细睡：高精度 waitable timer（100 ns 单位），拿不到 timer 就 Sleep */
static void fine_sleep_us(uint32_t us)
{
    LARGE_INTEGER due;

    if (!s_hires) {
        coarse_sleep_us(us);
        return;
    }

    due.QuadPart = -((LONGLONG)us * 10);   /* 负数 = 相对时间，100 ns 单位 */
    if (!SetWaitableTimer(s_hires, &due, 0, NULL, NULL, FALSE)) {
        coarse_sleep_us(us);
        return;
    }
    /* 超时给足，避免 timer 迟到时永远卡住 */
    WaitForSingleObject(s_hires, us / 1000 + 20);
}

void sim_wait_until_us(int64_t deadline_us)
{
    if (!s_inited) sim_clock_init();

    /* 和 RPFM 的 spfm_wait_until_us 一样的两级等待：
     * 先粗睡到"还剩 1 ms"，再高精度收尾。
     * 绝不 Sleep 一个精确的毫秒数 —— 那样会被 15.6 ms 粒度抡掉。 */
    for (;;) {
        int64_t left = deadline_us - sim_now_us();

        if (left <= 0) return;

        if (left > 1500) {
            coarse_sleep_us((uint32_t)((left - 1000) / 1000));
        } else {
            fine_sleep_us((uint32_t)left);
        }
    }
}
