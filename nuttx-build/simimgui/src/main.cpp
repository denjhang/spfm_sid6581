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

#include "core/gui_renderer.h"
#include "core/log_panel.h"
#include "core/crash_handler.h"
#include "core/autopilot.h"
#include "file_browser.h"
#include "panels/browser_panels.h"
#include "panels/oled_panel.h"
#include "panels/panel_replay.h"
#include "panels/debug_panels.h"
#include "panels/input_panel.h"
#include "panels/replay_panel.h"
#include "panels/mirror_panel.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"
#include "oled/host_enc.h"
#include "oled/host_demo.h"
#include "oled/host_oled_ui.h"

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/imgui_impl_dx11.h"
#include "imgui/imgui_impl_win32.h"

// ===== OLED 面板窗口 =====

static bool s_dockLayoutInit = false;

// 窗口内部布局照 chip_window_ym2163.cpp:78-118 的三层结构：
//   LeftPane(300,0,border) | RightPane
//     RightPane 上半：Group[ StageArea ] SameLine StatusArea
//     RightPane 下半：BottomLeft(文件浏览器) | BottomRight(日志 + 历史)
//
// LeftPane 是**三块常驻**，不是三选一：
//   ① Live Mirror  板子的实时画面（HID / 串口）
//   ② Input / Demo 板上 oled_ui 的输入（旋钮、SW、自走演示开关）
//   ③ Replay       本地 .bin 事务流回放 + 对拍
// 之前写成互斥的，结果没连 HID 的时候 MirrorPanel 整个不渲染，
// Connect 按钮根本点不到 —— 用户反馈"看不到按钮"，就是这个原因。
static void RenderOledWindow() {
    ImGui::SetNextWindowSize(ImVec2(900, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowDockID(ImGui::GetID("MainDockSpace"), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("OLED Simulator")) { ImGui::End(); return; }

    ImGui::BeginChild("LeftPane", ImVec2(320, 0), true);

    if (ImGui::CollapsingHeader("(1) Live Mirror  投屏", ImGuiTreeNodeFlags_DefaultOpen)) {
        MirrorPanel::Render();
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("(2) Input / Demo  板上输入", ImGuiTreeNodeFlags_DefaultOpen)) {
        InputPanel::Render();
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("(3) Replay  .bin 回放")) {
        if (PanelReplay::IsLoaded()) {
            ReplayPanel::Render();
        } else {
            ImGui::TextDisabled("没有载入 .bin。");
            ImGui::TextWrapped("右下文件浏览器里点一个 .bin，"
                               "或者把它拖到这个窗口上。");
            ImGui::Spacing();
            if (ImGui::Button("Load DEMO.BIN", ImVec2(-1, 0))) {
                PanelReplay::AddDemo();
                LogPanel::Add("replay: built-in DEMO.BIN");
            }
        }
    }

    ImGui::EndChild();

    ImGui::SameLine();

    // ---- Right pane ----
    ImGui::BeginChild("RightPane", ImVec2(0, 0), false);

    float topSectionHeight = 150 + 200;   // 同参考工程 pianoHeight + levelMeterHeight
    float statusAreaWidth  = 560;

    // 上半：舞台（将来是 128x128 屏幕）+ 状态区
    ImGui::BeginGroup();
    ImGui::BeginChild("StageArea", ImVec2(ImGui::GetContentRegionAvail().x - statusAreaWidth, topSectionHeight), true);
    OledPanel::Render();
    ImGui::EndChild();
    ImGui::EndGroup();

    ImGui::SameLine();

    ImGui::BeginChild("StatusArea", ImVec2(statusAreaWidth - 10, topSectionHeight), true);
    DebugPanels::Render();
    ImGui::EndChild();
    // 下半：文件浏览器 | 日志 + 历史文件夹
    ImGui::BeginChild("BottomLeft", ImVec2(ImGui::GetContentRegionAvail().x * 0.5f, 0), true);
    RenderFileBrowserPanel();
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("BottomRight", ImVec2(0, 0), true);
    RenderLogPanel();
    RenderFolderHistoryPanel();
    ImGui::EndChild();

    ImGui::EndChild();   // RightPane
    ImGui::End();
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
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

    FileBrowser::Initialize();
    LogPanel::Add("OLED Simulator started");

    /* --autopilot：无人值守自检。命令行从 lpCmdLine 里认，
     * 因为它不是 ImGui 的输入，也不该被酱油参数干扰。 */
    if (lpCmdLine && strstr(lpCmdLine, "--autopilot")) {
        Autopilot::Begin();
        LogPanel::Add("autopilot: 自检模式启动");
    }

    /* --hid：启动就连投屏，省掉手动点 Connect。
     * 调试时每次都点一遍没意义；这个开关只是为了少两个动作，
     * 连不上（没板子）就静默跳过，不弹窗、不影响本机模拟。 */
    if (lpCmdLine && strstr(lpCmdLine, "--hid")) {
        std::string err;
        if (MirrorHid::Open(&err)) {
            LogPanel::Add("mirror hid: connected (--hid)");
        } else {
            LogPanel::Add("mirror hid failed (--hid): %s", err.c_str());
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
    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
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
            MirrorHid::Poll();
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

        if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
            ImGui::UpdatePlatformWindows();
        }

        HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);

        Sleep(16);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    MirrorHid::Close();
    MirrorClient::Close();
    host_oled_ui_stop();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    return Autopilot::Enabled() ? Autopilot::ExitCode() : 0;
}
