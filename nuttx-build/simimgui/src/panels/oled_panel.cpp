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
#include "oled/host_player.h"
#include "oled/host_engine.h"
#include "panel_model.h"
#include "panel_replay.h"
#include "debug_panels.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"
#include "mirror/mpy_link.h"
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

float fitScale(float availW, float availH)
{
    const float side = availW < availH ? availW : availH;
    return (side > 1 ? (int)side : 1) / 128.0f;
}

/* 屏幕矩形（定义在文件后面，匿名命名空间之外 —— 它是 OledPanel 的公开
 * 成员要用到的）。这里先声明，模板函数里要写它。 */
static ImVec2 s_lastMin;
static ImVec2 s_lastMax;

// 画一块 128x128 点阵。get_pixel(x,y) 返回 0/1。
// 如果传了 marks，就在对应格子上叠红点（h5 的 renderDiffMarks）。
template <typename Fn>
void DrawPanel(float scale, Fn get_pixel,
               const int marks[][2] = nullptr, int markCount = 0)
{
    const float px = 128 * scale;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (int)((avail.x - px) * 0.5f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (int)((avail.y - px) * 0.5f));
    ImVec2 origin = ImGui::GetCursorScreenPos();
    // Snap every shared edge once so adjacent dots have no gaps at fractional zoom.
    auto edge = [scale](int i) { return (float)(int)(i * scale + 0.5f); };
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
                ImVec2(origin.x + edge(start), origin.y + edge(y)),
                ImVec2(origin.x + edge(x), origin.y + edge((y + 1))),
                kOn);
        }
    }

    if (scale >= 4) {
        for (int i = 0; i <= 128; i++) {
            float p = edge(i);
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
                ImVec2(origin.x + edge(mx), origin.y + edge(my)),
                ImVec2(origin.x + edge((mx + 1)), origin.y + edge((my + 1))),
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

/* 选项面板 —— 左栏那一坨。
 *
 * **画在左栏**，不能塞在屏幕上方 —— 用户 2026-12-08：
 * "这个单选框应该全部统一放到左侧的侧边栏里面，不要去影响模拟器画面"。
 *
 * ## 2026-12-11 整理
 *
 * 用户："左侧边栏要整理一下，有的选项比较乱，而且没什么用。"
 *
 * 改的是**过时的控件和描述不清的文字**，控件形态保持不变（单选就是单选）：
 *
 *   1. **去掉"画面来源"整块**。顶部模式条已经写着"当前：模拟/投屏"，
 *      这里再报一遍是纯重复。只留回放状态下的一行提示（那是真的会变）。
 *   2. **音频后端收进"高级"**。waveOut / DirectSound 两个都能用，正常
 *      没人需要切，留在外面只会让人犹豫。
 *   3. **Export PNG 收进"高级"**。它是个取证工具，不是日常操作。
 *   4. 每组单选前面补一行标题（"核心""芯片""钢琴"），原来只有一组
 *      有 "钢琴样式" 的标题，另外两组光秃秃一列按钮，看不出在选什么。
 *
 * 保留下来的都是"会真影响你听到什么 / 看到什么"的：核心、芯片型号、
 * 钢琴样式。 */
void OledPanel::RenderOptions()
{
    /* ---- 回放提示（只有载入了 .bin 才出现）----
     * 这时屏幕上的画面不是 oled_ui 而是回放流，不说一句会让人以为
     * 程序坏了。其余情况一个字都不写 —— 投屏模式由下面那块
     * "投屏状态"负责说明，模拟模式顶部模式条已经写了，都不必重复。 */
    if (!AppMode::IsMirror() && PanelReplay::IsLoaded()) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "回放中");
        ImGui::SameLine();
        ImGui::TextDisabled("%s", PanelReplay::StatusLine());
        ImGui::Spacing();
    }

    /* ---- 核心：谁在合成声音 ----
     * 这不是风格选项，是格式兼容问题：
     *   官方 v5 多芯片  只有 libsidplayfp 认
     *   Wothke 的 v4E   只有 WebSid 原生认
     * "自动"按文件头选。 */
    ImGui::TextUnformatted("核心");
    {
        static const char *items[HOST_CORE_N] = {
            "自动", "libsidplayfp", "WebSid"
        };
        int c = host_player_get_core();

        if (c < 0 || c >= HOST_CORE_N) c = 0;

        for (int i = 0; i < HOST_CORE_N; i++) {
            if (ImGui::RadioButton(items[i], c == i)) {
                host_player_set_core(i);
                host_player_reload();
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("谁在跑 6502 / SID。\n"
                              "自动：v4E 走 WebSid；FM/PWM 类 digi 也走 WebSid\n"
                              "（reSIDfp 不做这两类的重建，会退化成噪声）；\n"
                              "其余走 libsidplayfp。");
        }

        /* 说清"实际在用哪个"。选的是"自动"时才值得说 —— 用户自己
         * 指定了核心，再说一遍是他刚点过的那个字，纯噪音。 */
        if (c == 0) {
            int act = host_player_active_core();

            if (act >= 0)
                ImGui::TextDisabled("  实际：%s%s",
                                    act == 1 ? "libsidplayfp" : "WebSid",
                                    host_player_is_playing() ? "" : "（已结束）");
        }
    }

    /* ---- 芯片型号：那块 SID 是 6581 还是 8580 ----
     * 默认跟随文件头 —— HVSC 61157 首里 25542 首声明 8580，
     * 一刀切 6581 会把它们弄错。 */
    ImGui::Spacing();
    ImGui::TextUnformatted("芯片");
    {
        static const char *items[3] = { "跟随文件头", "MOS6581", "MOS8580" };
        int m = host_player_get_model();
        int idx = (m < 0) ? 0 : (m == 0 ? 1 : 2);

        for (int i = 0; i < 3; i++) {
            if (ImGui::RadioButton(items[i], idx == i)) {
                host_player_set_model(i == 0 ? -1 : (i == 1 ? 0 : 1));
                host_player_reload();
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("SID 芯片型号。模型在初始化时定死，切换会整首重开。");
        }

        /* 跟随文件头时，把"读到什么、用了什么"补一句 —— 否则用户不知道
         * 跟到了哪。强制指定时这行没信息量，不画。 */
        if (idx == 0) {
            int hdr = host_player_header_model();
            int used = host_player_used_model();
            const char *hn = hdr < 0 ? "未写" : hdr ? "8580" : "6581";
            const char *un = used < 0 ? "-" : used ? "8580" : "6581";

            if (hdr >= 0)
                ImGui::TextDisabled("  文件头 %s", hn);
            else if (used >= 0)
                ImGui::TextDisabled("  文件头未写，用 %s", un);
        }
    }

    /* ---- 显示 ---- */
    ImGui::Spacing();
    ImGui::TextUnformatted("钢琴");
    {
        static const char *items[3] = { "空心/按下填充", "反色", "实心+缝" };
        int cur = oled_ui_get_piano_style();

        if (cur < 0 || cur > 2) cur = 0;

        for (int i = 0; i < 3; i++) {
            if (ImGui::RadioButton(items[i], cur == i))
                oled_ui_set_piano_style(i);
        }
    }

    /* ---- 高级：日常用不到，但排障 / 取证时需要 ---- */
    ImGui::Spacing();
    if (ImGui::TreeNode("高级")) {
        int b = host_player_get_backend();

        ImGui::TextDisabled("音频后端");
        if (ImGui::RadioButton("waveOut", b == 0)) {
            host_player_set_backend(0);
            host_player_reload();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("DirectSound", b == 1)) {
            host_player_set_backend(1);
            host_player_reload();
        }

        ImGui::Spacing();
        if (ImGui::Button("导出 PNG", ImVec2(-1, 0))) ExportPng();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("把当前屏幕按 1:1 存成 panel_NN.png");

        ImGui::TreePop();
    }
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
            const float scale = fitScale(ImGui::GetContentRegionAvail().x,
                                       ImGui::GetContentRegionAvail().y);
            DrawPanel(scale, [&](int x, int y) {
                return (fb2048[(y >> 3) * 128 + x] >> (y & 7)) & 1;
            });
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
                     MpyLink::Active() ? "MicroPython 已连上" : "HID 已连上");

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
        const float scale = fitScale(ImGui::GetContentRegionAvail().x,
                                   ImGui::GetContentRegionAvail().y);
        DrawPanel(scale, [](int x, int y) { return MirrorClient::Pixel(x, y); });
        return;
    }

    // 回放模式
    if (PanelReplay::IsLoaded()) {
        const float scale = fitScale(ImGui::GetContentRegionAvail().x,
                                   ImGui::GetContentRegionAvail().y);

        // 有对拍结果就把差异点叠上去（h5 的 DIFF ✗ 红点）
        static int marks[256][2];
        int markCount = 0;
        if (DebugPanels::HasDiff()) {
            markCount = DebugPanels::DiffMarks(marks, 256);
        }

        DrawPanel(scale, [](int x, int y) { return PanelReplay::Pixel(x, y); },
                  marks, markCount);
        return;
    }

    int rot = 0, displayOn = 1, contrast = 0x50;
    uint8_t fb[128 * 16];
    int ok = host_panel_get(fb, sizeof(fb), &rot, &displayOn, &contrast);

    if (!ok) {
        ImGui::TextDisabled("等本机 oled_ui 发出第一帧…");
        return;
    }

    const float scale = fitScale(ImGui::GetContentRegionAvail().x,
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

}
