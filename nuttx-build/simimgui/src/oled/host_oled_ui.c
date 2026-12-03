/* host_oled_ui.c - 在独立线程里跑 oled_ui.c 的主循环
 *
 * 板上 oled_ui.c 的 main 是一个 while(!s_quit) 死循环。PC 端要它和 ImGui
 * 共存，只有两条路：
 *   a) 拆成 tick 函数 —— 要改 oled_ui.c，不算"同一份代码"；
 *   b) 原样跑在独立线程 —— 改 0 行，只加这个文件。
 * 选 b。
 *
 * oled_ui.c 里的 static 变量（s_quit / s_ui / 页面对象）都是文件作用域，
 * 线程里跑完全没问题：只有一个线程碰它们。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <process.h>

#include "host_oled_ui.h"

/* oled_ui.c 的 main 被 -Dmain=oled_ui_main 改了名 */
int oled_ui_main(int argc, char **argv);

static HANDLE s_thread = NULL;
static volatile LONG s_running;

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

    /* oled_ui_main 的签名是 char**，这里做一份可写的副本 */
    char **copy = (char **)calloc((size_t)(argc + 1), sizeof(char *));
    if (!copy) { InterlockedExchange(&s_running, 0); return -1; }

    for (int i = 0; i < argc; i++) {
        copy[i] = _strdup(argv[i]);
    }
    copy[argc] = NULL;

    s_thread = (HANDLE)_beginthreadex(NULL, 0, oled_thread, copy, 0, NULL);
    if (!s_thread) {
        for (int i = 0; i < argc; i++) free(copy[i]);
        free(copy);
        InterlockedExchange(&s_running, 0);
        return -1;
    }
    return 0;
}

void host_oled_ui_stop(void)
{
    if (!s_thread) return;

    /* oled_ui.c 里没有对外暴露 s_quit，所以这里直接结束线程。
     * 它的退出路径只有 printf + sh1107_close() + enc_close()，都是空实现，
     * 强杀不会留下资源。 */
    WaitForSingleObject(s_thread, 500);
    if (InterlockedCompareExchange(&s_running, 0, 1) != 0) {
        TerminateThread(s_thread, 0);
        InterlockedExchange(&s_running, 0);
    }
    CloseHandle(s_thread);
    s_thread = NULL;
}

int host_oled_ui_running(void)
{
    return (int)InterlockedCompareExchange(&s_running, 0, 0);
}
