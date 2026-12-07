// oled_panel.h - 128x128 面板绘制

#ifndef OLED_PANEL_H
#define OLED_PANEL_H

namespace OledPanel {
void Render();

/* 把面板当前显示的 128x128 点阵导出成 PNG（1:1，不放大）。
 * path 为 NULL 时按 panel_NN.png 自增命名。
 * 自检用它留证据 —— 和 GUI 上那个 "Export PNG" 按钮同一条路。 */
bool ExportNow(const char *path);
}

#endif
