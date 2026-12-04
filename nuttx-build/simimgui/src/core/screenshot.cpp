// screenshot.cpp - 后台缓冲回读 → PNG（只在主循环里执行）
//
// 回读必须在 `ImGui_ImplDX11_RenderDrawData()` 之后、`Present()` **之前**：
// 那时 RTV 里就是这一帧的完整内容。Present 之后 DXGI 会翻转，老的后台缓冲
// 内容不再有保证（真机上是两个 buffer 轮换）。
//
// 这里只做两件事：拷一块 staging texture、写 PNG。没有锁、不回调 UI。

#include "core/screenshot.h"

namespace Screenshot {

namespace {
ShotFn   s_hook = nullptr;
char     s_pending[260] = {0};
bool     s_hasPending = false;
unsigned s_count = 0;
unsigned s_dropped = 0;
} // namespace

void SetHook(ShotFn fn) { s_hook = fn; }
bool Ready()            { return s_hook != nullptr; }
unsigned Count()        { return s_count; }
unsigned Dropped()      { return s_dropped; }

bool Request(const char *path)
{
    if (!path || !path[0]) return false;
    if (s_hasPending) return false;          /* 先到先得，不排队 */

    int i = 0;
    for (; path[i] && i < (int)sizeof(s_pending) - 1; i++) s_pending[i] = path[i];
    s_pending[i] = 0;

    s_hasPending = true;
    return true;
}

bool Service()
{
    if (!s_hasPending) return false;

    s_hasPending = false;

    if (!s_hook || !s_hook(s_pending)) {
        s_dropped++;
        return false;
    }

    s_count++;
    return true;
}

} // namespace Screenshot
