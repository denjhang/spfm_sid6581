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
#include "core/gui_renderer.h"
#include "oled/host_panel.h"
#include "panel_model.h"
#include "panel_replay.h"

#include "imgui/imgui.h"

#include <cstdio>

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

// 画一块 128x128 点阵。get_pixel(x,y) 返回 0/1。
template <typename Fn>
void DrawPanel(int scale, Fn get_pixel)
{
    const int px = 128 * scale;

    ImVec2 avail = ImGui::GetContentRegionAvail();
    float offX = (avail.x - px) * 0.5f;
    if (offX < 0) offX = 0;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offX);

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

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
    ImGui::Dummy(ImVec2((float)px, (float)px));
}

} // namespace

void OledPanel::Render()
{
    // 回放模式优先
    if (PanelReplay::IsLoaded()) {
        const int scale = fitScale(ImGui::GetContentRegionAvail().x,
                                   ImGui::GetContentRegionAvail().y);
        DrawPanel(scale, [](int x, int y) { return PanelReplay::Pixel(x, y); });
        ImGui::Spacing();
        ImGui::TextDisabled("REPLAY  %s", PanelReplay::StatusLine());
        return;
    }

    int rot = 0, displayOn = 1, contrast = 0x50;
    uint8_t fb[128 * 16];
    int ok = host_panel_get(fb, sizeof(fb), &rot, &displayOn, &contrast);

    if (!ok) {
        ImGui::TextDisabled("waiting for first flush...");
        return;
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
}
