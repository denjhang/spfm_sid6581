// oled_panel.h - 128x128 面板绘制

#ifndef OLED_PANEL_H
#define OLED_PANEL_H

#include "imgui/imgui.h" 

namespace OledPanel {
void Render();

/* 选项（钢琴样式 / 音频后端）。画在**左栏**，不要画在屏幕上方 ——
 * 那会把 128x128 的可视区域挤小。 */
void RenderOptions();

/* 把面板当前显示的 128x128 点阵导出成 PNG（1:1，不放大）。
 * path 为 NULL 时按 panel_NN.png 自增命名。
 * 自检用它留证据 —— 和 GUI 上那个 "Export PNG" 按钮同一条路。 */
bool ExportNow(const char *path);

/* 上一次画出来的屏幕矩形（屏幕坐标）。返回 false = 还没画过。
 * ScreenInput 用它做"鼠标在不在屏上"的命中判定 —— 屏幕是 draw list
 * 画的，没有 ImGui item 可以 IsItemHovered。 */
bool ScreenRect(ImVec2 *mn, ImVec2 *mx);
}

#endif
