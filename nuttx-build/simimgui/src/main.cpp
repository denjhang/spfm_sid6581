// main.cpp - OLED 仿真器入口
//
// 骨架逐字来自参考工程 src/main.cpp：
//   - DPI 感知（第 46-65 行）
//   - WNDCLASSEXW + CreateWindowW + CreateDeviceD3D（第 86-104 行）
//   - ImGui 上下文 / IniFilename / ConfigFlags / Tab 颜色 / 中文字体（第 106-170 行）
//   - DockSpaceHost + MenuBar + DockBuilder + DockSpace（第 241-303 行）
//   - 主循环的 Present / Resize / UpdatePlatformWindows / Sleep(16)（第 194-346 行）
//
// 删掉的：12 个芯片窗口的 Init/Update/Render/Shutdown、SPFMManager、
// MidiPlayer 的播放更新、全局媒体键、active_tab.ini。
//
// 唯一新增：DockSpace 里只 dock 一个窗口 "OLED Simulator"，
// 窗口内部布局照参考工程 chip_window_ym2163.cpp:78-118 的三层结构。

#include <windows.h>
#include <string>
#include <d3d11.h>
#include <mmsystem.h>

#include "core/gui_renderer.h"
#include "core/log_panel.h"
#include "core/log_file.h"
#include "core/crash_handler.h"
#include "core/autopilot.h"
#include "core/app_mode.h"
#include "core/screenshot.h"
#include "core/png_write.h"
#include "file_browser.h"
#include "panels/browser_panels.h"
#include "panels/oled_panel.h"
#include "panels/screen_input.h"
#include "oled/host_player.h"

/* Piano style switch lives in the board-side oled_ui.c (same file both places). */
extern "C" int  oled_ui_get_piano_style(void);
extern "C" void oled_ui_set_piano_style(int style);
#include "panels/panel_replay.h"
#include "panels/debug_panels.h"
#include "panels/input_panel.h"
#include "panels/replay_panel.h"
#include "panels/mirror_panel.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"
#include "oled/host_enc.h"
#include "oled/host_panel.h"
#include "oled/host_sidstate.h"
#include "mirror_shm.h"
#include "oled/host_demo.h"
#include "oled/host_oled_ui.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/imgui_impl_dx11.h"
#include "imgui/imgui_impl_win32.h"

// ===== OLED 面板窗口 =====

#include "mirror/mpy_link.h"
static bool s_dockLayoutInit = false;

// Keep each tool independently collapsible and distribute freed space by weight.
static void RenderTools() {
    struct Tool { const char *title; void (*draw)(); int weight; bool open; };
    static Tool tools[] = {
        {"文件浏览器", RenderFileBrowserPanel, 5, true},
        {"历史文件夹", RenderFolderHistoryPanel, 2, true},
        {"日志", RenderLogPanel, 3, true},
        {"面板状态", DebugPanels::Render, 3, false},
    };
    const float gap = ImGui::GetStyle().ItemSpacing.y;
    float freeHeight = ImGui::GetContentRegionAvail().y + gap;
    int weight = 0;
    for (const auto &tool : tools) {
        freeHeight -= ImGui::GetFrameHeight() + gap;
        if (tool.open) {
            freeHeight -= gap;
            weight += tool.weight;
        }
    }
    for (auto &tool : tools) {
        ImGui::SetNextItemOpen(tool.open, ImGuiCond_Always);
        tool.open = ImGui::CollapsingHeader(tool.title);
        if (!tool.open) continue;
        float h = weight ? freeHeight * tool.weight / weight : freeHeight;
        const float minimum = 4 * ImGui::GetFrameHeight();
        if (h < minimum) h = minimum;
        ImGui::BeginChild(tool.title, ImVec2(0, (float)(int)h), false);
        tool.draw();
        ImGui::EndChild();
    }
}

static void RenderOledWindow() {
    ImGui::SetNextWindowSize(ImVec2(900, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowDockID(ImGui::GetID("MainDockSpace"), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("OLED Simulator")) { ImGui::End(); return; }

    const ImVec2 room = ImGui::GetContentRegionAvail();
    const float usable = room.x - 2 * ImGui::GetStyle().ItemSpacing.x;
    // Spend extra space on the sidebars only after the square display fits.
    float rails = usable - room.y;
    if (rails < 680) rails = 680;
    if (rails > 980) rails = 980;
    if (rails > usable * 0.61f) rails = usable * 0.61f;
    const float left = (float)(int)(rails * 0.45f);
    const float center = (float)(int)(usable - rails);
    ImGui::BeginChild("LeftPane", ImVec2(left, 0), true);
    if (ImGui::CollapsingHeader("连接模式", ImGuiTreeNodeFlags_DefaultOpen))
        AppMode::RenderBar();
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("音频 / 显示", ImGuiTreeNodeFlags_DefaultOpen)) {
        OledPanel::RenderOptions();
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("按键  旋钮 / SW", ImGuiTreeNodeFlags_DefaultOpen)) {
        InputPanel::Render();
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("回放  .bin 事务流",
                                PanelReplay::IsLoaded()
                                    ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        if (PanelReplay::IsLoaded()) {
            ReplayPanel::Render();
        } else {
            ImGui::TextDisabled("没有载入 .bin。");
            ImGui::TextWrapped("右侧文件浏览器里点一个 .bin，"
                               "或者把它拖到这个窗口上。");
            ImGui::Spacing();
            if (ImGui::Button("载入内置 DEMO.BIN", ImVec2(-1, 0))) {
                PanelReplay::AddDemo();
                LogPanel::Add("replay: built-in DEMO.BIN");
            }
        }
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("投屏状态",
                                AppMode::IsMirror()
                                    ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        MirrorPanel::Render();
    }

    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("StageArea", ImVec2(center, 0), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    OledPanel::Render();
    {
        ImVec2 mn, mx;
        if (OledPanel::ScreenRect(&mn, &mx)) {
            ScreenInput::Update(mn, mx);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("RightPane", ImVec2(0, 0), true);
    RenderTools();
    ImGui::EndChild();
    ImGui::End();
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    host_sidstate_init();
    (void)hInstance; (void)hPrevInstance; (void)nCmdShow;
    (void)lpCmdLine;

    // Set DPI awareness（照抄参考工程第 46-65 行）
    HMODULE user32 = LoadLibraryA("user32.dll");
    if (user32) {
        typedef BOOL (WINAPI *SetProcessDpiAwarenessContext_t)(void*);
        SetProcessDpiAwarenessContext_t func =
            (SetProcessDpiAwarenessContext_t)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (func) {
            func((void*)-4);
        } else {
            HMODULE shcore = LoadLibraryA("shcore.dll");
            if (shcore) {
                typedef HRESULT (WINAPI *SetProcessDpiAwareness_t)(int);
                SetProcessDpiAwareness_t func2 =
                    (SetProcessDpiAwareness_t)GetProcAddress(shcore, "SetProcessDpiAwareness");
                if (func2) func2(2);
                FreeLibrary(shcore);
            }
        }
        FreeLibrary(user32);
    }

    // Create window（照抄参考工程第 86-104 行）
    /* 崩溃取证要在任何会崩的代码之前装好 —— 第一件事。 */
    CrashHandler::Install();

    HICON hIcon = LoadIconW(GetModuleHandle(nullptr), MAKEINTRESOURCEW(100));
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, WndProc, 0L, 0L,
        GetModuleHandle(nullptr), hIcon, nullptr, nullptr, nullptr,
        L"OledSimulator", nullptr };
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName,
        L"OLED Simulator - SH1107 128x128",
        WS_OVERLAPPEDWINDOW, 100, 100, 1400, 900,
        nullptr, nullptr, wc.hInstance, nullptr);

    FileBrowser::g_mainWindow = hwnd;

    /* 拖放：把 .bin / .txt / 目录拖进窗口（h5 版是网页拖拽，Win32 对等物） */
    extern void host_dropfiles_accept(HWND hwnd);
    host_dropfiles_accept(hwnd);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ShowWindow(hwnd, SW_MAXIMIZE);
    UpdateWindow(hwnd);

    // Setup ImGui（照抄参考工程第 106-170 行）
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    {
        wchar_t wbuf[MAX_PATH];
        GetModuleFileNameW(NULL, wbuf, MAX_PATH);
        wchar_t* lastSlash = wcsrchr(wbuf, L'\\');
        if (lastSlash) { wcscpy(lastSlash + 1, L"imgui.ini"); }
        char inipath[MAX_PATH];
        snprintf(inipath, sizeof(inipath), "%S", wbuf);
        io.IniFilename = strdup(inipath);
    }
    /* **不开 NavEnableKeyboard。**
     *
     * 开了之后方向键被 ImGui 的键盘导航吃掉：焦点会在各个控件之间跳
     * （用户看到的就是"光标键一动，焦点跑到 Export PNG 上去"），
     * 而 Enter 变成"激活当前聚焦的控件"，也不再是我们的按键。
     *
     * 这块屏的键盘由 InputPanel 用 GetAsyncKeyState 直接读，
     * 根本不需要 ImGui 的导航层。关掉它，方向键/回车/Space 就全是我们的。 */
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable
                    | ImGuiConfigFlags_ViewportsEnable;
    io.ConfigViewportsNoDecoration = false;
    io.FontGlobalScale = 1.0f;
    io.FontAllowUserScaling = false;

    ImGuiStyle& style = ImGui::GetStyle();
    style.AntiAliasedLines = false;
    style.AntiAliasedLinesUseTex = false;
    style.AntiAliasedFill = false;
    if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
        style.WindowRounding = 0.0f;
        style.Colors[ImGuiCol_WindowBg].w = 1.0f;
    }

    style.Colors[ImGuiCol_Tab]        = ImVec4(0.25f, 0.25f, 0.25f, 1.0f);
    style.Colors[ImGuiCol_TabHovered] = ImVec4(0.3f, 0.6f, 1.0f, 1.0f);
    style.Colors[ImGuiCol_TabActive]  = ImVec4(0.2f, 0.5f, 0.9f, 1.0f);

    ImFontConfig fontConfig;
    fontConfig.OversampleH = 1;
    fontConfig.OversampleV = 1;
    fontConfig.PixelSnapH = true;

    ImFont* font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 20.0f, &fontConfig,
        io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    if (!font)
        font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\simsun.ttc", 20.0f, &fontConfig,
            io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    if (!font) {
        fontConfig.SizePixels = 20.0f;
        font = io.Fonts->AddFontDefault(&fontConfig);
    }
    if (font) {
        ImFontConfig mergeConfig;
        mergeConfig.MergeMode = true;
        mergeConfig.OversampleH = 1;
        mergeConfig.OversampleV = 1;
        mergeConfig.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\malgun.ttf", 20.0f, &mergeConfig,
            io.Fonts->GetGlyphRangesKorean());
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msgothic.ttc", 20.0f, &mergeConfig,
            io.Fonts->GetGlyphRangesJapanese());
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    /* 截图钩子：从后台缓冲回读一帧写 PNG。
     *
     * 为什么必须从进程里拍：这台机器上 CopyFromScreen / PrintWindow 抓
     * DX11 窗口都只有一片白（合成器拿不到 swapchain）。而"顶部两个模式
     * 按钮长什么样"这类事，只能看真画面。
     *
     * 分工：请求随时登记（Screenshot::Request），真正回读在下面主循环里、
     * RenderDrawData 之后 Present 之前 —— 只有那一刻后台缓冲是这一帧。 */
    Screenshot::SetHook([](const char *path) -> bool {
        if (!g_pSwapChain || !g_pd3dDevice || !g_pd3dDeviceContext) return false;

        ID3D11Texture2D *back = nullptr;
        if (FAILED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&back))) || !back) {
            return false;
        }

        D3D11_TEXTURE2D_DESC d;
        back->GetDesc(&d);

        D3D11_TEXTURE2D_DESC sd = d;
        sd.Usage          = D3D11_USAGE_STAGING;
        sd.BindFlags      = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sd.MiscFlags      = 0;

        ID3D11Texture2D *stage = nullptr;
        if (FAILED(g_pd3dDevice->CreateTexture2D(&sd, nullptr, &stage)) || !stage) {
            back->Release();
            return false;
        }

        g_pd3dDeviceContext->CopyResource(stage, back);

        D3D11_MAPPED_SUBRESOURCE m;
        bool ok = false;
        if (SUCCEEDED(g_pd3dDeviceContext->Map(stage, 0, D3D11_MAP_READ, 0, &m))) {
            /* **缩到 1/4 再存。** 1920x950 的原始帧用"存储块"写法是
             * 7.3 MB 一张，9 步自检就 65 MB —— 单纯为了留证据没必要。
             * 1/4 之后约 450 KB，看按钮和布局完全够。
             * 真要 1:1 就用面板上的 Export PNG（那是 128x128 屏幕本身）。 */
            const int DN = 1;
            const int W = (int)(d.Width / DN), H = (int)(d.Height / DN);

            uint8_t *rgba = (uint8_t *)malloc((size_t)W * H * 4);
            /* 注意不要再写 `bool ok = false;` —— 那会遮蔽上面第 370 行的 ok，
             * 截图明明写成功了，函数却 return false（--shot 自检就永远报失败）。 */
            if (rgba) {
                for (int y = 0; y < H; y++) {
                    const uint8_t *src = (const uint8_t *)m.pData + (size_t)(y * DN) * m.RowPitch;
                    uint8_t *dst = rgba + (size_t)y * W * 4;
                    for (int x = 0; x < W; x++) {
                        const uint8_t *s = src + (size_t)(x * DN) * 4;
                        /* 后台缓冲是 R8G8B8A8（实测：按 BGR 换过一次，
                         * 存出来的图红蓝对调 —— 蓝色按钮变成橙色）。
                         * 所以按原序拷，只补 alpha。 */
                        dst[x * 4 + 0] = s[0];
                        dst[x * 4 + 1] = s[1];
                        dst[x * 4 + 2] = s[2];
                        dst[x * 4 + 3] = 255;
                    }
                }
                ok = (png_write_rgba(path, rgba, W, H) == 0);
                free(rgba);
            }
            g_pd3dDeviceContext->Unmap(stage, 0);
        }

        stage->Release();
        back->Release();
        return ok;
    });

    FileBrowser::Initialize();

    /* **文件日志必须在第一条 LogPanel 之前开。**
     * 用户报的现象（按键卡、长按看不到动画条、USB 断联）都发生在一次
     * 具体操作里；内存日志一关进程就没了。oled_sim.log 是唯一的事后
     * 依据，放在 exe 旁边。 */
    LogFile::Init();
    LogPanel::Add("OLED Simulator started (log: %s)", LogFile::Path());

    /* --autopilot：无人值守自检。命令行从 lpCmdLine 里认，
     * 因为它不是 ImGui 的输入，也不该被酱油参数干扰。 */
    if (lpCmdLine && strstr(lpCmdLine, "--autopilot")) {
        Autopilot::Begin();
        LogPanel::Add("autopilot: 自检模式启动");
    }

    /* --shot=6,12,18：在这些秒数各拍一张（gui_live_N.png），进程不退出。
     *
     * 为什么需要：这台机器上 CopyFromScreen / PrintWindow 抓 DX11 窗口都是
     * 白纸，想让用户看到"GUI 现在长什么样"只能靠自己回读。
     * 多个时刻是为了配合"演示"——人在前面按键，照片在后面留证。 */
    int shotAtMs[8];
    int shotN = 0;
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--shot=");
        if (p) {
            p += 7;
            while (*p && shotN < 8) {
                int v = atoi(p);
                if (v > 0) shotAtMs[shotN++] = v * 1000;
                while (*p && *p != ',') p++;
                if (*p == ',') p++;
            }
        }
    }

    /* --status：开局直接进 Status（播放器）页。
     * 自检要验钢琴/音量条时用，省得还要先转一格再按一下。 */
    int gotoStatus = (lpCmdLine && strstr(lpCmdLine, "--status")) ? 1 : 0;

    /* --piano=<0|1|2>: piano style. 0 hollow/fill-on-press 1 inverted 2 solid+seam.
     * Same switch as the radio buttons in the panel; kept for self-check. */
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--piano=");
        if (p) {
            oled_ui_set_piano_style(atoi(p + 8));
            LogPanel::Add("piano style = %d", oled_ui_get_piano_style());
        }
    }

    /* --ascii=<path>,<秒数>：到点把面板 128x128 打成 ASCII 落盘。
     * 我（agent）看不了 PNG，只能靠 ASCII 判"钢琴画在第几行、
     * 哪些键是实心的" —— 和 oled_ui.c 的 --dump 是同一个思路。 */
    char asciiPath[256] = { 0 };
    int  asciiAt = 0;
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--ascii=");
        if (p) {
            char buf[320];
            int n = 0;
            p += 8;
            while (*p && *p != ' ' && n < (int)sizeof(buf) - 1) buf[n++] = *p++;
            buf[n] = '\0';
            char *comma = strchr(buf, ',');
            if (comma) {
                *comma = '\0';
                asciiAt = atoi(comma + 1);
            }
            snprintf(asciiPath, sizeof(asciiPath), "%s", buf);
            if (asciiAt <= 0) asciiAt = 8;
        }
    }

    /* --steps=<秒>,<格数>：到点转几下旋钮。
     * 用来验"播放器页上的旋钮 = 切子曲"这条链：旋钮 -> shm->nav ->
     * host_player_pump_nav -> sid_lsfp 重开子曲。模拟器里没有板上那个
     * rpfm_sid，所以这一步必须自己接。 */
    int  stepsAt = 0;
    int  stepsN  = 0;
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--steps=");
        if (p) {
            char buf[64];
            int n = 0;
            p += 8;
            while (*p && *p != ' ' && n < (int)sizeof(buf) - 1) buf[n++] = *p++;
            buf[n] = '\0';
            char *comma = strchr(buf, ',');
            if (comma) { *comma = '\0'; stepsN = atoi(comma + 1); }
            stepsAt = atoi(buf);
            if (stepsAt <= 0) stepsAt = 12;
            if (stepsN  <= 0) stepsN  = 1;
        }
    }

    /* --holdsteps=<秒>,<格数>：按住 SW 的同时转旋钮 = 切文件。
     * 和 --steps 分开是因为 op 不同（NAV_FILE vs NAV_SUBSONG），
     * 必须能单独验。 */
    int  holdAt = 0;
    int  holdN  = 0;
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--holdsteps=");
        if (p) {
            char buf[64];
            int n = 0;
            p += 12;
            while (*p && *p != ' ' && n < (int)sizeof(buf) - 1) buf[n++] = *p++;
            buf[n] = '\0';
            char *comma = strchr(buf, ',');
            if (comma) { *comma = '\0'; holdN = atoi(comma + 1); }
            holdAt = atoi(buf);
            if (holdAt <= 0) holdAt = 12;
            if (holdN  <= 0) holdN  = 1;
        }
    }

    /* --reqplayer=<秒>：到点写一次 shm->ui_req = UI_REQ_PLAYER。
     * 自检"开始播放 -> 按操作逻辑走到播放器页"这条链，不依赖鼠标。 */
    int reqPlayerAt = 0;
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--reqplayer=");
        if (p) reqPlayerAt = atoi(p + 12);
    }

    /* --hid：启动就进投屏模式（等价于点顶部那个按钮）。
     * 这是给自检/调试用的，正常使用直接点按钮。
     * 连不上就留在模拟模式并写一行日志，不弹窗、不影响本机模拟。 */
    if (lpCmdLine && strstr(lpCmdLine, "--mpy=COM")) {
        int port = atoi(strstr(lpCmdLine, "--mpy=COM") + 9);
        if (port > 0 && port < 10000) MpyLink::Select(port);
    }
    if (MpyLink::Selected() || (lpCmdLine && strstr(lpCmdLine, "--hid"))) {
        if (!AppMode::SwitchTo(AppMode::MODE_MIRROR)) {
            LogPanel::Add("--hid: 连不上板子，留在模拟模式");
        }
    }

    // Negotiate MPY output before opening the audio engine.
    /* --play=<path>：启动就打开一首 .sid 播放（libsidplayfp 驱动）。
     * 自检/给用户看都靠它 —— 不带这个参数时 Status 页画的是"没数据"的
     * 退化形态（钢琴全未按、曲名是固定串）。 */
    if (lpCmdLine) {
        const char *p = strstr(lpCmdLine, "--play=");
        if (p) {
            char path[512];
            int n = 0;
            p += 7;
            if (*p == '"') p++;
            while (*p && *p != '"' && *p != ' ' && n < (int)sizeof(path) - 1)
                path[n++] = *p++;
            path[n] = '\0';
            if (n > 0) {
                if (host_player_open(path, 0) == 0) {
                    LogPanel::Add("play: %s", path);
                } else {
                    LogPanel::Add("play failed: %s", path);
                }
            }
        }
    }

    // 起板上那份 oled_ui.c（独立线程，一行不改）
    //
    // **不带 --demo。** 自走演示改由 PC 侧的 host_demo.c 驱动（见那里的
    // 说明）：板上 --demo 是进程内的循环，必须靠重启进程开关，而 PC 端
    // 重启线程会留下"旧线程复活"的烂摊子 —— 那就是"切了手动还在自走"
    // 的根因。现在两种模式共用同一条编码器通路，切换只是开关节奏脚本。
    {
        static const char *argv[] = { "oled_ui", NULL };
        if (host_oled_ui_start(argv, 1) != 0) {
            LogPanel::Add("failed to start oled_ui");
        } else {
            LogPanel::Add("oled_ui started");
        }
    }

    // Main loop（照抄参考工程第 194-346 行，去掉 12 个窗口调用）
    /* **Sleep 的精度决定帧节拍。** Windows 默认定时器分辨率是 15.6 ms，
     * Sleep(17) 实际睡 17~31 ms，帧节拍一帧就多出十几毫秒，
     * 累计下来整首曲子明显偏慢（用户 2026-12-08 听出来的）。
     * 提到 1 ms 后 Sleep(17) 才是真的 17 ms。 */
    timeBeginPeriod(1);

    bool done = false;
    DWORD tStart = GetTickCount();
    while (!done) {
        if (!MpyLink::Active()) host_sidstate_sync_time();
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        /* **窗口被遮挡时提前 continue 会连带跳过自检和截图。**
         *
         * 这是本机环境问题：没有交互桌面（远程/锁屏）时 Present(TEST)
         * 一直返回 OCCLUDED，主循环就永远走不到 Tick() —— 自检报告只写了
         * 三行头就没了，看起来像程序卡死。D3D 在不可见时照样能渲染到
         * RTV，所以自检/截图请求必须不受这个判断影响。 */
        bool headlessRun = Autopilot::Enabled() || shotN > 0;
        if (!headlessRun && g_SwapChainOccluded &&
            g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            Sleep(10); continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            ID3D11Texture2D* pBackBuffer;
            g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));
            g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
            pBackBuffer->Release();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // 键盘灌进编码器替身（旋钮格数 / SW 电平）
        InputPanel::PumpKeyboard();

        // 自走演示：PC 侧的节奏脚本，往同一条编码器通路投按键。
        // 遥控连着的时候不跑：那时屏幕上是板子的画面，本地脚本只是在改
        // 一个没人看的本地状态，还会把按键边沿搅乱。
        if (!InputPanel::Remote()) host_demo_tick();

        // 无人值守自检：每帧推进一次，跑完就退出进程
        if (Autopilot::Enabled() && Autopilot::Tick()) {
            done = true;
        }

        // 实时镜像：HID 优先（更快且不用开第二路 CDC），串口兜底
        if (MirrorHid::IsOpen()) {
            if (MirrorHid::Poll() < 0) {
                AppMode::SwitchTo(AppMode::MODE_SIM);
                LogPanel::Add("MicroPython 串口断开，已切回本机模拟");
            }
        } else if (MirrorClient::IsOpen()) {
            MirrorClient::Poll();
        }

        // 回放播放定时器（h5 的 play() + fps）
        {
            static double lastT = 0.0;
            double now = (double)GetTickCount64() / 1000.0;
            double dt = (lastT > 0.0) ? (now - lastT) : 0.0;
            if (dt > 0.25) dt = 0.25;   // 窗口被拖住时别一次跳太多
            lastT = now;
            ReplayPanel::Tick(dt);
        }

        // ===== DockSpace host window（照抄第 241-303 行）=====
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::SetNextWindowViewport(viewport->ID);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::Begin("##DockSpaceHost", nullptr,
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
            ImGuiWindowFlags_NoNavFocus);
        ImGui::PopStyleVar(3);

        if (ImGui::BeginMenuBar()) {
            ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "OLED Simulator");
            ImGui::EndMenuBar();
        }

        ImGuiID dockSpaceID = ImGui::GetID("MainDockSpace");

        if (!s_dockLayoutInit) {
            s_dockLayoutInit = true;
            ImGui::DockBuilderRemoveNode(dockSpaceID);
            ImGui::DockBuilderAddNode(dockSpaceID, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderDockWindow("OLED Simulator", dockSpaceID);
            ImGui::DockBuilderFinish(dockSpaceID);
        }

        ImGui::DockSpace(dockSpaceID, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);

        ImGui::End();

        // ===== 我们的唯一窗口 =====
        RenderOledWindow();

        // ===== Render（照抄第 329-345 行）=====
        ImGui::Render();
        const float clear_color[4] = { 0.45f, 0.55f, 0.60f, 1.00f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        /* 截图请求在这里执行：RTV 里是这一帧的完整内容，还没 Present。 */
        if (Screenshot::Service()) {
            LogPanel::Add("screenshot: %u", Screenshot::Count());
        }

        /* --status：开机动画走完 -> 转一格选中 Status -> 短按 SW 进入。
         *
         * 主菜单是"轮播 + OK 进入"，光转不按只是把光标挪到 Status 上，
         * 页面不会换 —— 所以这里必须补一次短按（电平 1 -> 0，release 判 OK）。 */
        if (gotoStatus == 1 && (int)(GetTickCount() - tStart) > 3500) {
            if (MpyLink::Active()) {
                MpyLink::RequestPlayer();
                gotoStatus = 0;
            } else {
                host_enc_post_steps(1);
                gotoStatus = 2;
            }
        } else if (gotoStatus == 2 && (int)(GetTickCount() - tStart) > 4200) {
            host_enc_set_sw(1);
            gotoStatus = 3;
        } else if (gotoStatus == 3 && (int)(GetTickCount() - tStart) > 4400) {
            host_enc_set_sw(0);
            gotoStatus = 0;
        }

        /* --reqplayer：请求界面走到播放器页（走动画，不瞬移） */
        if (reqPlayerAt > 0 && (int)(GetTickCount() - tStart) >= reqPlayerAt * 1000) {
            reqPlayerAt = 0;
            host_sidstate_request_player();
            MpyLink::RequestPlayer();
            LogPanel::Add("ui_req: request player page");
        }

        /* --steps：到点转几下旋钮 */
        if (stepsAt > 0 && (int)(GetTickCount() - tStart) >= stepsAt * 1000) {
            stepsAt = 0;
            for (int i = 0; i < stepsN; i++) {
                if (MpyLink::Active()) MirrorHid::SendKey(1);
                else { host_enc_post_steps(1); Sleep(120); }
            }
            LogPanel::Add("steps: posted %d", stepsN);
        }

        /* --holdsteps：按住 SW 再转（切文件） */
        if (holdAt > 0 && (int)(GetTickCount() - tStart) >= holdAt * 1000) {
            holdAt = 0;
            /* **必须压在 400 ms 以内**：LUMEN 的 3 键布局在松开时按按住
             * 时长判档，>= LM_KEY3_BACK_MS(400) 就变成 BACK（会退页），
             * >= 1200 直接回主页。所以"按住 SW 再转"只能用短按窗口。 */
            if (MpyLink::Active()) MirrorHid::SendSw(1);
            else host_enc_set_sw(1);
            for (int i = 0; i < holdN; i++) {
                if (MpyLink::Active()) MirrorHid::SendKey(1);
                else { host_enc_post_steps(1); Sleep(60); }
            }
            if (MpyLink::Active()) MirrorHid::SendSw(0);
            else host_enc_set_sw(0);
            LogPanel::Add("holdsteps: posted %d while SW held", holdN);
        }

        /* --ascii：到点把面板打成 ASCII 落盘 */
        if (asciiPath[0] && asciiAt > 0 &&
            (int)(GetTickCount() - tStart) >= asciiAt * 1000) {
            uint8_t pages[16][128];
            FILE *f;
            int y, x;

            asciiAt = 0;
            for (int pg = 0; pg < 16; pg++) host_panel_page(pg, pages[pg]);

            f = fopen(asciiPath, "w");
            if (f) {
                for (y = 0; y < 128; y++) {
                    int lit = 0;
                    for (x = 0; x < 128; x++)
                        lit += (pages[y >> 3][x] >> (y & 7)) & 1;
                    fprintf(f, "%3d %3d ", y, lit);
                    for (x = 0; x < 128; x++)
                        fputc(((pages[y >> 3][x] >> (y & 7)) & 1) ? '#' : '.', f);
                    fputc(10, f);
                }
                fclose(f);
                LogPanel::Add("ascii dumped: %s", asciiPath);
            }
        }

        /* 每 2 s 把共享内存里的 SID 影子打一行日志 —— 判"钢琴没动"
         * 是数据没来，还是读的点不对。 */
        {
            static DWORD lastShmLog = 0;
            if (GetTickCount() - lastShmLog > 2000) {
                struct mshm_s *shm = host_sidstate_get();
                char b[200];
                int n = 0;
                lastShmLog = GetTickCount();
                n += snprintf(b + n, sizeof(b) - n, "shm regs:");
                for (int i = 0; i < MSHM_SID_REGS && n < (int)sizeof(b) - 8; i++)
                    n += snprintf(b + n, sizeof(b) - n, " %02x",
                                  (unsigned)shm->sid_reg[0][i]);
                LogPanel::Add("%s", b);
                LogPanel::Add("shm nav: in=%u drops=%u head=%u tail=%u",
                              (unsigned)shm->nav_in, (unsigned)shm->nav_drops,
                              (unsigned)shm->nav_head, (unsigned)shm->nav_tail);
                LogPanel::Add("shm info: seq=%u t=%u tz=%d title='%s' dir='%s' sub=%u/%u",
                              (unsigned)shm->info_seq, (unsigned)shm->unix_time,
                              (int)shm->tz_off_min, (const char *)shm->title,
                              (const char *)shm->dirname,
                              (unsigned)shm->subsong_cur, (unsigned)shm->subsong_n);
            }
        }

        /* 板端回传的旋钮意图：模拟器里等价于"旋钮控制了上位机"。
         * 板上是 rpfm_sid 读中断 IN 报文头，这里是同一个环。 */
        host_player_pump_nav();

        /* --shot=...：到点各拍一张，进程继续跑（给用户看真窗口用）。
         *
         * **两路都要拍**：
         *   gui_live_N.png  整个窗口（能看出 LeftPane / 面板 / 日志）
         *   oled_N.png      128x128 点阵 1:1（能逐像素判版面）
         * 只看窗口图判断不了"钢琴键画在哪一行"，只看点阵又不知道是哪一路数据源。 */
        for (int i = 0; i < shotN; i++) {
            if (shotAtMs[i] > 0 && (int)(GetTickCount() - tStart) >= shotAtMs[i]) {
                char nm[32];
                snprintf(nm, sizeof(nm), "gui_live_%d.png", i);
                Screenshot::Request(nm);
                shotAtMs[i] = -1;

                char on[32];
                snprintf(on, sizeof(on), "oled_%d.png", i);
                OledPanel::ExportNow(on);
            }
        }

        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            ImGui::UpdatePlatformWindows();
        }

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);

        if (!MpyLink::Active() && !host_player_is_playing()) Sleep(16);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    MirrorHid::Close();
    MirrorClient::Close();
    host_oled_ui_stop();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    timeEndPeriod(1);
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return Autopilot::Enabled() ? Autopilot::ExitCode() : 0;
}
