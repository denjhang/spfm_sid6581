/* host_oled_ui.c - 在独立线程里跑 oled_ui.c 的主循环
 *
 * 板上 oled_ui.c 的 main 是一个 while(!s_quit) 死循环。PC 端要它和 ImGui
 * 共存，只有两条路：
 *   a) 拆成 tick 函数 —— 要改 oled_ui.c，不算"同一份代码"；
 *   b) 原样跑在独立线程 —— 改 0 行，只加这个文件。
 * 选 b。
 *
 * ## 怎么让它停下来
 *
 * oled_ui.c 里的 s_quit 只有 on_signal() 会置 1，而 on_signal 是通过
 * signal(SIGINT/SIGTERM/SIGHUP, ...) 挂上去的。MinGW 的 raise(SIGINT)
 * 会调用那个 handler，所以**优雅退出不用强杀**：
 *
 *   raise(SIGINT)  →  on_signal()  →  s_quit = 1  →  循环退出
 *     → enc_close() / sh1107_close() / printf("exit")
 *
 * 强杀（TerminateThread）在 oled_ui 正持着 host_panel 的临界区时会把锁
 * 永久留死，所以只在优雅退出超时后兜底。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#include <windows.h>
#include <process.h>

#include "host_oled_ui.h"
#include "host_panel.h"

/* oled_ui.c 的 main 被 -Dmain=oled_ui_main 改了名 */
int oled_ui_main(int argc, char **argv);

static HANDLE           s_thread = NULL;
static volatile LONG    s_running;
static volatile LONG    s_forced;   /* 被迫强杀过几次 */
static char           **s_argv = NULL;
static int              s_argc = 0;

static void free_argv(void)
{
    if (!s_argv) return;
    for (int i = 0; i < s_argc; i++) free(s_argv[i]);
    free(s_argv);
    s_argv = NULL;
    s_argc = 0;
}

static unsigned __stdcall oled_thread(void *arg)
{
    char **argv = (char **)arg;
    int argc = 0;

    while (argv && argv[argc]) argc++;

    oled_ui_main(argc, argv);

    InterlockedExchange(&s_running, 0);
    return 0;
}

int host_oled_ui_start(const char *const *argv, int argc)
{
    if (InterlockedCompareExchange(&s_running, 1, 0) != 0) return 0;  /* 已在跑 */

    free_argv();
    s_argv = (char **)calloc((size_t)(argc + 1), sizeof(char *));
    if (!s_argv) { InterlockedExchange(&s_running, 0); return -1; }
    s_argc = argc;
    for (int i = 0; i < argc; i++) {
        s_argv[i] = _strdup(argv[i]);
    }
    s_argv[argc] = NULL;

    s_thread = (HANDLE)_beginthreadex(NULL, 0, oled_thread, s_argv, 0, NULL);
    if (!s_thread) {
        free_argv();
        InterlockedExchange(&s_running, 0);
        return -1;
    }
    return 0;
}

void host_oled_ui_stop(void)
{
    if (!s_thread) return;

    /* 1) 优雅退出：raise(SIGINT) 走 oled_ui.c 自己的 on_signal */
    raise(SIGINT);

    DWORD wr = WaitForSingleObject(s_thread, 3000);

    /* 2) 兜底：真的卡住了才强杀。
     *
     * 强杀会把 host_panel 的临界区永久留死（线程正停在 Enter/Leave 之间），
     * 之后的每一次 publish 都会永远阻塞 —— 用户看到的就是"切一下模式，
     * 屏黑了再也不动"。所以强杀之后**必须**重建那把锁。 */
    if (wr != WAIT_OBJECT_0) {
        TerminateThread(s_thread, 0);
        WaitForSingleObject(s_thread, 500);
        host_panel_recover();
        InterlockedIncrement(&s_forced);
    }

    CloseHandle(s_thread);
    s_thread = NULL;
    InterlockedExchange(&s_running, 0);
    free_argv();
}

int host_oled_ui_forced(void)
{
    return (int)InterlockedCompareExchange(&s_forced, 0, 0);
}

int host_oled_ui_running(void)
{
    return (int)InterlockedCompareExchange(&s_running, 0, 0);
}
