// debug_panels.h - 面板状态表 / 命令流 / 对拍（对应 h5 右侧三块）

#ifndef DEBUG_PANELS_H
#define DEBUG_PANELS_H

namespace DebugPanels {

// StatusArea 里画，三块用 tab 切换（和 h5 的「面板/状态/命令流」一致）
void Render();

// 对拍差异点，供 oled_panel.cpp 叠加红点
// 返回点数，写入 out（最多 cap 个）
int DiffMarks(int out[][2], int cap);

// 是否已经跑过对拍且结果不一致
bool HasDiff();

} // namespace DebugPanels

#endif
