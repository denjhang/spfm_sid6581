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
#include <d3d11.h>

#include "core/gui_renderer.h"
#include "core/log_panel.h"
#include "file_browser.h"
#include "panels/browser_panels.h"
#include "panels/oled_panel.h"
#include "panels/panel_replay.h"
#include "panels/debug_panels.h"
#include "panels/input_panel.h"
#include "oled/host_enc.h"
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
// 我们暂时把 LeftPane 留成占位（将来放面板控制），
// StageArea 位置将来放 128x128 屏幕。
static void RenderOledWindow() {
    ImGui::SetNextWindowSize(ImVec2(900, 620), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowDockID(ImGui::GetID("MainDockSpace"), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("OLED Simulator")) { ImGui::End(); return; }

    // ---- Left pane：回放时给旋转控制，live 时给旋钮/SW ----
    ImGui::BeginChild("LeftPane", ImVec2(300, 0), true);

    if (PanelReplay::IsLoaded()) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "REPLAY mode");
        ImGui::TextWrapped("%s", PanelReplay::FileName());
        ImGui::Spacing();

        int rot = PanelReplay::Rotation();
        ImGui::Text("Recorded rotation");
        if (ImGui::RadioButton("0", rot == 0))    { PanelReplay::SetRotation(0); }
        ImGui::SameLine();
        if (ImGui::RadioButton("90", rot == 90))  { PanelReplay::SetRotation(90); }
        ImGui::SameLine();
        if (ImGui::RadioButton("180", rot == 180)) { PanelReplay::SetRotation(180); }
        ImGui::SameLine();
        if (ImGui::RadioButton("270", rot == 270)) { PanelReplay::SetRotation(270); }

        ImGui::Spacing();
        if (ImGui::Button("Back to LIVE", ImVec2(-1, 0))) {
            PanelReplay::Unload();
            LogPanel::Add("replay unloaded, back to live");
        }
    } else {
        InputPanel::Render();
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
    (void)hInstance; (void)hPrevInstance; (void)lpCmdLine; (void)nCmdShow;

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
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard
                    | ImGuiConfigFlags_DockingEnable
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

    // 起板上那份 oled_ui.c（独立线程，一行不改）
    // 默认 --demo：第一次跑起来屏上就有东西在动，方便确认链路是通的。
    // LeftPane 里的勾去掉就重启成真实输入模式（旋钮 + SW）。
    {
        static const char *argv[] = { "oled_ui", "--demo", NULL };
        if (host_oled_ui_start(argv, 2) != 0) {
            LogPanel::Add("failed to start oled_ui");
        } else {
            LogPanel::Add("oled_ui started (demo)");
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
    host_oled_ui_stop();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
