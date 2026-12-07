// encoder_panel.h - 贴着屏幕右侧的"旋钮 + SW"紧凑面板
//
// 为什么单独一个面板：LeftPane 里那份 InputPanel 离 128x128 画面太远，
// 视线要来回跳。真实设备上旋钮就在屏幕右边几厘米，这里照那个摆法。
//
// **不抢焦点**：只用普通 ImGui::Button（本进程已关掉
// ImGuiConfigFlags_NavEnableKeyboard），键盘那条路走 GetAsyncKeyState，
// 与 ImGui 焦点无关，所以点这里的按钮不会让方向键/回车失灵。

#ifndef ENCODER_PANEL_H
#define ENCODER_PANEL_H

namespace EncoderPanel {

// 在 StageArea 里、OledPanel::Render() 之后 SameLine 调用。
// height 是面板高度（和屏幕一样高），用来把旋钮居中。
void Render(float height);

}

#endif
