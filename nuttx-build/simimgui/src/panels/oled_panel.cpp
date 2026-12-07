// oled_panel.cpp - 128x128 SH1107 面板的 ImGui 绘制
//
// 画法照 simh5/index.html 的 render()：**一格一个方块**，整数倍放大，
// 没有任何插值/线性过滤 —— 真正的点对点，一个源像素 = N×N 个屏幕像素。
//
// 两个数据源：
//   live   —— host_panel.c（板上 oled_ui.c 真的在跑，sh1107 替身记录下来的帧）
//   replay —— panel_replay（.bin 文件回放，模型自己解析事务流）
// 在 LeftPane 里切换。

#include "oled_panel.h"
#include "core/app_mode.h"
#include "core/gui_renderer.h"
#include "oled/host_panel.h"
#include "panel_model.h"
#include "panel_replay.h"
#include "debug_panels.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"
#include "core/png_write.h"
#include "core/log_panel.h"

#include "imgui/imgui.h"

#include <cstdio>

/* 钢琴绘制样式（定义在板端同一份 oled_ui.c 里，这里只是改它的变量）。
 * 三种几何完全一样，只有明暗编码不同 —— 给用户自己挑，不要替他定。 */
extern "C" int  oled_ui_get_piano_style(void);
extern "C" void oled_ui_set_piano_style(int style);

/* 音频后端（实现在 host_player.c）。切换会重开输出，所以要重启播放
 * 才生效 —— 这里只写一个标记位，提示用户。 */
extern "C" void host_player_set_backend(int backend);
extern "C" int  host_player_get_backend(void);

namespace {

const ImU32 kOn   = IM_COL32(0xD0, 0xEE, 0xFF, 0xFF);
const ImU32 kOff  = IM_COL32(0x08, 0x0E, 0x14, 0xFF);
const ImU32 kGrid = IM_COL32(0x1E, 0x2A, 0x36, 0xFF);

int fitScale(float availW, float availH)
{
    float side = availW < availH ? availW : availH;
    side -= 8.0f;
    if (side < 32.0f) side = 32.0f;

    int s = (int)(side / 128.0f);
    if (s < 1) s = 1;
    if (s > 8) s = 8;
    return s;
}

/* 屏幕矩形（定义在文件后面，匿名命名空间之外 —— 它是 OledPanel 的公开
 * 成员要用到的）。这里先声明，模板函数里要写它。 */
static ImVec2 s_lastMin;
static ImVec2 s_lastMax;

// 画一块 128x128 点阵。get_pixel(x,y) 返回 0/1。
// 如果传了 marks，就在对应格子上叠红点（h5 的 renderDiffMarks）。
template <typename Fn>
void DrawPanel(int scale, Fn get_pixel,
               const int marks[][2] = nullptr, int markCount = 0)
{
    const int px = 128 * scale;

    ImVec2 avail = ImGui::GetContentRegionAvail();
    float offX = (avail.x - px) * 0.5f;
    if (offX < 0) offX = 0;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offX);

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    /* 记下这块屏的实际屏幕矩形：ScreenInput 用它判"鼠标在不在屏上"。
     * 屏幕是自己发 draw list 画的，没有对应的 ImGui item，只能自己记。 */
    s_lastMin = origin;
    s_lastMax = ImVec2(origin.x + px, origin.y + px);

    dl->AddRectFilled(origin, ImVec2(origin.x + px, origin.y + px), kOff);

    // 逐行把连续点亮的像素合并成一条矩形（视觉和逐格画一致，顶点少一个量级）
    for (int y = 0; y < 128; y++) {
        int x = 0;
        while (x < 128) {
            while (x < 128 && !get_pixel(x, y)) x++;
            if (x >= 128) break;
            int start = x;
            while (x < 128 && get_pixel(x, y)) x++;

            dl->AddRectFilled(
                ImVec2(origin.x + start * scale, origin.y + y * scale),
                ImVec2(origin.x + x     * scale, origin.y + (y + 1) * scale),
                kOn);
        }
    }

    if (scale >= 4) {
        for (int i = 0; i <= 128; i++) {
            float p = (float)i * scale;
            dl->AddLine(ImVec2(origin.x + p, origin.y),
                        ImVec2(origin.x + p, origin.y + px), kGrid);
            dl->AddLine(ImVec2(origin.x, origin.y + p),
                        ImVec2(origin.x + px, origin.y + p), kGrid);
        }
    }

    dl->AddRect(origin, ImVec2(origin.x + px, origin.y + px), IM_COL32(0x3A, 0x4A, 0x5A, 0xFF));

    // 差异点（h5 renderDiffMarks：红点，叠在格子上）
    if (marks && markCount > 0) {
        for (int i = 0; i < markCount; i++) {
            int mx = marks[i][0];
            int my = marks[i][1];
            if (mx < 0 || mx >= 128 || my < 0 || my >= 128) continue;
            dl->AddRectFilled(
                ImVec2(origin.x + mx * scale, origin.y + my * scale),
                ImVec2(origin.x + (mx + 1) * scale, origin.y + (my + 1) * scale),
                IM_COL32(0xFF, 0x3C, 0x3C, 0xD9));
        }
    }

    ImGui::Dummy(ImVec2((float)px, (float)px));
}

// 导出当前画面为 128x128 PNG（1:1 像素，不放大）。
// 文件名放 exe 旁边：panel_<序号>.png。h5 版有同样的功能。
//
// 两个数据源都支持：live 用 host_panel_page（已含旋转），
// replay 用 PanelReplay::Pixel（已含反旋转），所以导出的都是"人看到的画面"。
static void ExportPngTo(const char *name)
{
    static int seq = 0;

    static uint8_t rgba[128 * 128 * 4];
    static uint8_t pages[16][128];
    static unsigned char hidFb[2048];

    /* 导出的必须是**屏幕上正显示的那一路**，判据和 Render() 一致：
     * 投屏模式 → 板子的帧；模拟模式 → 本机帧缓冲；回放 → .bin。
     * 以前这里直接用 MirrorHid::IsOpen()，模拟模式下也能导出一张
     * 板子的画面 —— 文件名叫 panel_XX.png，谁看都会以为是本机的。 */
    int isHid    = (AppMode::IsMirror() && MirrorHid::Snapshot(hidFb)) ? 1 : 0;
    int isMirror = (AppMode::IsMirror() && MirrorClient::IsOpen() &&
                    MirrorClient::HaveFrame()) ? 1 : 0;
    int isReplay = (!AppMode::IsMirror() && PanelReplay::IsLoaded()) ? 1 : 0;

    if (!isHid && !isMirror && !isReplay) {
        for (int p = 0; p < 16; p++) host_panel_page(p, pages[p]);
    }

    for (int y = 0; y < 128; y++) {
        for (int x = 0; x < 128; x++) {
            int on = isHid    ? ((hidFb[(y >> 3) * 128 + x] >> (y & 7)) & 1)
                   : isMirror ? MirrorClient::Pixel(x, y)
                   : isReplay ? PanelReplay::Pixel(x, y)
                              : ((pages[y >> 3][x] >> (y & 7)) & 1);
            uint8_t *px = rgba + (size_t)(y * 128 + x) * 4;
            if (on) { px[0] = 0xD0; px[1] = 0xEE; px[2] = 0xFF; px[3] = 255; }
            else    { px[0] = 0x08; px[1] = 0x0E; px[2] = 0x14; px[3] = 255; }
        }
    }

    char path[512];

    if (name != NULL) {
        snprintf(path, sizeof(path), "%s", name);
    } else {
        snprintf(path, sizeof(path), "panel_%02d.png", seq++);
    }

    if (png_write_rgba(path, rgba, 128, 128) == 0) {
        LogPanel::Add("exported: %s", path);
    } else {
        LogPanel::Add("export failed: %s", path);
    }
}

static void ExportPng(void) { ExportPngTo(NULL); }

// 屏幕上方那条"现在是哪一路在喂这块屏"的横幅。// 三个数据源画出来的都是 128x128 点阵，肉眼分不出是板子还是本机 —— 所以必须写清楚。
static void SourceBanner(const char *tag, ImVec4 color, const char *detail)
{
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::Text("[%s]", tag);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", detail);
    ImGui::Separator();
}

/* "这一轮等第一帧"的起点。
 *
 * 每次**重新进投屏**都要归零，否则第二次进来会立刻被判成"等了很久没数据"，
 * 那段排查提示就又冒出来了 —— 用户抱怨的就是这个。收到第一帧、或者切走
 * 模式，都把状态清掉。 */
bool g_waitingFirstFrame = false;
DWORD g_waitT0 = 0;
void WaitReset()
{
    g_waitingFirstFrame = false;
    g_waitT0 = 0;
}

void WaitBegin()
{
    if (!g_waitingFirstFrame) {
        g_waitingFirstFrame = true;
        g_waitT0 = GetTickCount();
    }
}

} // namespace

/* 最后一次画出来的屏幕矩形 —— s_lastMin / s_lastMax 定义在文件前面
 * （DrawPanel 那个模板要用）。 */
bool OledPanel::ScreenRect(ImVec2 *mn, ImVec2 *mx)
{
    if (s_lastMax.x <= s_lastMin.x) return false;
    if (mn) *mn = s_lastMin;
    if (mx) *mx = s_lastMax;
    return true;
}

/* 自检用：把面板当前那一帧导成 PNG。和 GUI 上的 Export PNG 按钮
 * 走同一个 ExportPngTo()，只是名字由调用方给。
 * **必须在匿名命名空间之外**，否则它不是 OledPanel 的成员。 */
bool OledPanel::ExportNow(const char *path)
{
    ExportPngTo(path);
    return true;
}

void OledPanel::Render()
{
    /* 数据源由**模式**决定，不看连接状态。
     *
     * 以前是"MirrorHid::IsOpen() 就显示 HID"，于是出现了没人能解释的中间态：
     * 用户以为自己在模拟模式，屏幕上却是板子的画面；或者反过来"怎么点
     * Connect 都没反应"。现在模式由顶部那排按钮唯一决定，这里只按模式分派。 */
    if (AppMode::IsMirror()) {
        /* 整帧只拷一次。逐像素调 MirrorHid::Pixel() 是每帧 16384 次抢锁，
         * 足够把 UI 拖到个位数帧率 —— 视觉上和"卡死"没区别。 */
        static unsigned char fb2048[2048];
        if (MirrorHid::Snapshot(fb2048)) {
            WaitReset();                   /* 收到画面 = 这一轮"等待"结束 */
            SourceBanner("投屏模式 / 板子实时", ImVec4(0.4f, 1.0f, 0.5f, 1.0f),
                         "来自 2E8A:1090 的 GET_REPORT 上行");
            const int scale = fitScale(ImGui::GetContentRegionAvail().x,
                                       ImGui::GetContentRegionAvail().y);
            DrawPanel(scale, [&](int x, int y) {
                return (fb2048[(y >> 3) * 128 + x] >> (y & 7)) & 1;
            });
            ImGui::Spacing();
            ImGui::TextDisabled("MIRROR/HID  %s", MirrorHid::StatusLine());
            ImGui::SameLine();
            if (ImGui::SmallButton("Export PNG")) ExportPng();
            return;
        }

        /* 连上了但还没收齐一帧。
         *
         * **这里原来一进来就摆三行字**（"等第一帧" + 一排统计 + "板上需要
         * 跑着这两个进程"），用户的原话是"每次都出现那 3 行文字，看得我
         * 就想吐"。真正的问题当然在下面（Close 不收线程，切回来就是死的），
         * 但那三行也是设计错误：**正常情况一帧只要 0.5 秒**，为了这 0.5 秒
         * 摆一整段诊断说明，等于每次进投屏都先挨一顿骂。
         *
         * 现在按时长分三档：连上就先说"在连"，真的收到 chunk 就报进度，
         * 只有 4 秒都没有一个 chunk 才把排查提示拿出来。
         */
        WaitBegin();                       /* 本轮等待的起点（只算一次） */
        unsigned chunks = MirrorHid::Chunks();
        DWORD waited = GetTickCount() - g_waitT0;

        SourceBanner("投屏模式 / 接收中", ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                     "HID 已连上");

        if (MirrorHid::Recovering()) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                               "设备停了一下，正在自动恢复…");
            return;
        }
        if (MirrorHid::Wedged()) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f),
                               "设备已停止应答 —— 板子需要重新上电");
            return;
        }

        if (chunks == 0 && waited < 4000) {
            ImGui::TextDisabled("正在连接板子…");
            return;
        }

        if (chunks > 0 && waited < 6000) {
            ImGui::TextDisabled("正在拼接第 1 帧…");
            return;
        }

        /* 到这里说明真的 4 秒一个 chunk 都没来：这才值得把排查提示拿出来 */
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f),
                           "板子没有在发投屏数据");
        ImGui::Spacing();
        ImGui::TextDisabled("板上这两个进程必须都在跑：");
        ImGui::BulletText("runelf /mnt/xipfs/oled_ui --rot=90 &");
        ImGui::BulletText("runelf /mnt/xipfs/mirror &");
        if (MirrorHid::Fails() > 0) {
            ImGui::Spacing();
            ImGui::TextDisabled("GET_REPORT 失败 %u 次（%u 次超时）",
                                MirrorHid::Fails(), MirrorHid::Timeouts());
        }
        return;
    }

    /* 串口那条（兜底传输）也只在投屏模式下显示：模拟模式里屏幕必须
     * 老老实实是本机那份 oled_ui 的画，否则"我在模拟模式"这句话就不成立。 */
    if (AppMode::IsMirror() && MirrorClient::IsOpen() && MirrorClient::HaveFrame()) {
        SourceBanner("板子实时 / 串口", ImVec4(0.4f, 1.0f, 0.5f, 1.0f),
                     "来自 CDC 的 MSH1 整帧包");
        const int scale = fitScale(ImGui::GetContentRegionAvail().x,
                                   ImGui::GetContentRegionAvail().y);
        DrawPanel(scale, [](int x, int y) { return MirrorClient::Pixel(x, y); });
        ImGui::Spacing();
        ImGui::TextDisabled("MIRROR  %s", MirrorClient::StatusLine());
        ImGui::SameLine();
        if (ImGui::SmallButton("Export PNG")) ExportPng();
        return;
    }

    // 回放模式
    if (PanelReplay::IsLoaded()) {
        SourceBanner("本地回放 / .bin", ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                     ".bin 事务流由本机模型重放，不碰板子");
        const int scale = fitScale(ImGui::GetContentRegionAvail().x,
                                   ImGui::GetContentRegionAvail().y);

        // 有对拍结果就把差异点叠上去（h5 的 DIFF ✗ 红点）
        static int marks[256][2];
        int markCount = 0;
        if (DebugPanels::HasDiff()) {
            markCount = DebugPanels::DiffMarks(marks, 256);
        }

        DrawPanel(scale, [](int x, int y) { return PanelReplay::Pixel(x, y); },
                  marks, markCount);
        ImGui::Spacing();
        ImGui::TextDisabled("REPLAY  %s", PanelReplay::StatusLine());
        ImGui::SameLine();
        if (ImGui::SmallButton("Export PNG")) ExportPng();
        return;
    }

    int rot = 0, displayOn = 1, contrast = 0x50;
    uint8_t fb[128 * 16];
    int ok = host_panel_get(fb, sizeof(fb), &rot, &displayOn, &contrast);

    if (!ok) {
        ImGui::TextDisabled("waiting for first flush...");
        return;
    }

    SourceBanner("本机模拟 / oled_ui.c", ImVec4(0.55f, 0.8f, 1.0f, 1.0f),
                 "板上那份 C 在本进程里跑，字节没出过这台电脑");

    /* 钢琴样式单选：三种几何一样、明暗编码不同。切换热生效
     * （oled_ui 线程下一帧就按新样式画），不用重启。 */
    {
        int cur = oled_ui_get_piano_style();

        ImGui::TextUnformatted("piano:");
        ImGui::SameLine();
        if (ImGui::RadioButton("空心/按下填充", cur == 0))
            oled_ui_set_piano_style(0);
        ImGui::SameLine();
        if (ImGui::RadioButton("反色", cur == 1))
            oled_ui_set_piano_style(1);
        ImGui::SameLine();
        if (ImGui::RadioButton("实心+缝", cur == 2))
            oled_ui_set_piano_style(2);
    }

    /* 音频后端单选：用户 2026-12-08 明确要这两个可选。
     * 切换要重开设备，所以提示"下一曲生效"。 */
    {
        int b = host_player_get_backend();

        ImGui::TextUnformatted("audio:");
        ImGui::SameLine();
        if (ImGui::RadioButton("waveOut", b == 0))
            host_player_set_backend(0);
        ImGui::SameLine();
        if (ImGui::RadioButton("DirectSound", b == 1))
            host_player_set_backend(1);
        ImGui::SameLine();
        ImGui::TextDisabled("(下一曲生效)");
    }

    const int scale = fitScale(ImGui::GetContentRegionAvail().x,
                               ImGui::GetContentRegionAvail().y);

    // live 模式：按页取数据（旋转已在 host_panel_page 里做过）
    uint8_t pages[16][128];
    for (int p = 0; p < 16; p++) host_panel_page(p, pages[p]);

    if (displayOn) {
        DrawPanel(scale, [&](int x, int y) {
            return (pages[y >> 3][x] >> (y & 7)) & 1;
        });
    } else {
        DrawPanel(scale, [](int, int) { return 0; });
    }

    ImGui::Spacing();
    ImGui::TextDisabled("LIVE  128x128  scale %dx  rot %d  power %s  contrast 0x%02X",
                        scale, rot, displayOn ? "on" : "off", contrast);
    ImGui::SameLine();
    if (ImGui::SmallButton("Export PNG")) ExportPng();
}
