/* host_dropfiles.c - WM_DROPFILES 处理
 *
 * 逻辑和文件浏览器点选完全一致（复用 OnDroppedPath），避免出现
 * "拖进来和点进去行为不一样"。
 */
#include "core/log_panel.h"
#include "file_browser.h"
#include "panels/panel_replay.h"

#include <windows.h>
#include <shellapi.h>
#include <string.h>
#include <string>

/* 声明（不单独出 .h，只有 main.cpp 用两个函数） */
void host_dropfiles_accept(HWND hwnd);
int  host_dropfiles_handle(WPARAM wParam);

/* 把 .bin / .txt 后缀和"是不是目录"分流 —— 与 browser_panels.cpp 里
 * OnFileSelected 的判断保持一致。 */
static int ends_with_no_case(const char *path, const char *ext)
{
    size_t n = strlen(path);
    size_t m = strlen(ext);
    if (n <= m) return 0;
    if (path[n - m - 1] != '.') return 0;
    for (size_t i = 0; i < m; i++) {
        char a = path[n - m + i];
        char b = ext[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

void host_dropfiles_accept(HWND hwnd)
{
    if (hwnd) DragAcceptFiles(hwnd, TRUE);
}

int host_dropfiles_handle(WPARAM wParam)
{
    HDROP drop = (HDROP)wParam;
    UINT count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
    std::string err;

    for (UINT i = 0; i < count; i++) {
        wchar_t wpath[MAX_PATH];
        if (DragQueryFileW(drop, i, wpath, MAX_PATH) == 0) continue;

        char path[MAX_PATH * 4];
        int n = WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path, (int)sizeof(path), NULL, NULL);
        if (n <= 0) continue;

        /* 目录：让文件浏览器跳过去 */
        DWORD attr = GetFileAttributesW(wpath);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            FileBrowser::NavigateToPath(path);
            LogPanel::Add("drop: dir %s", path);
            continue;
        }

        if (ends_with_no_case(path, "bin")) {
            if (PanelReplay::Load(path, &err)) LogPanel::Add("drop: replay %s", path);
            else                               LogPanel::Add("drop failed: %s", err.c_str());
        } else if (ends_with_no_case(path, "txt")) {
            if (PanelReplay::LoadReference(path, &err)) LogPanel::Add("drop: reference %s", path);
            else                                        LogPanel::Add("reference failed: %s", err.c_str());
        } else {
            LogPanel::Add("drop: ignored %s", path);
        }
    }

    DragFinish(drop);
    return 1;
}
