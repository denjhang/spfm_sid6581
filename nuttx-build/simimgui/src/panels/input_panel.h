// input_panel.h - 旋钮 + SW 的操作面板

#ifndef INPUT_PANEL_H
#define INPUT_PANEL_H

namespace InputPanel {

// LeftPane 里画
void Render();

// 每帧喂一次键盘（在 ImGui::NewFrame 之后调）
void PumpKeyboard();

// 当前是否在 demo 模式（demo 模式下输入无效，屏幕上自己巡游）
bool IsDemo();
void SetDemo(bool demo);

} // namespace InputPanel

#endif
