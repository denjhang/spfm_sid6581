// input_panel.h - 旋钮 + SW 的操作面板

#ifndef INPUT_PANEL_H
#define INPUT_PANEL_H

namespace InputPanel {

// LeftPane 里画
void Render();

// 每帧喂一次键盘（在 ImGui::NewFrame 之后调）
void PumpKeyboard();

// 连上 HID 之后就进"遥控"：按键发给板子，本机模拟那份停手
bool Remote();
void StopLocalScript();   // 切进投屏模式时停掉本机节奏脚本
void ReleaseLocalInputs();// 切模式时把本机三路 SW 电平全部清零
void RemoteStep(int dir);
void RemoteSwDown();
void RemoteSwUp();
void RemoteSwTick();   // 每帧调：补发"按住 >= 1200 ms 回主页"

// 当前是否在 demo 模式（demo 模式下输入无效，屏幕上自己巡游）
bool IsDemo();
void SetDemo(bool demo);

} // namespace InputPanel

#endif
