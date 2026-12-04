// autopilot.h - 无人值守自检模式
//
// 为什么需要：模拟器的问题（点了崩溃、切模式黑屏）都是"要人点一下才发现"。
// 这个模块把那些点击写成脚本，程序自己跑一遍，每一步都有一个可判定的
// 通过条件，跑完落一份 autopilot_report.txt。
//
// 用法： OledSimulator.exe --autopilot
//   窗口照常创建（D3D 需要），脚本跑完自动退出，退出码 0=全过 1=有失败。
//
// 它刻意调用**按钮背后同一个函数**（InputPanel::SetDemo / MirrorHid::Open），
// 而不是伪造鼠标事件：少一层就可能测不出真 bug，多一层又测不到 ImGui 本身。
#ifndef AUTOPILOT_H
#define AUTOPILOT_H

namespace Autopilot {

// 命令行里有没有 --autopilot
bool Enabled();

// 第一帧之前调一次
void Begin();

// 每帧调一次。返回 true = 脚本跑完，可以退出进程。
bool Tick();

// 退出码：有失败步就 1
int ExitCode();

} // namespace Autopilot

#endif
