// app_mode.h - 明确的两个工作模式（模拟 / 投屏）
//
// ## 为什么要有这个东西
//
// 以前"投屏"不是一个模式，而是"HID 恰好连上了"这个副作用：屏幕上显示
// 谁、按键发给谁，全靠 MirrorHid::IsOpen() 临时判断。后果是用户要自己
// 去左栏那一堆折叠块里找 Connect 按钮，找到了也不知道点完之后界面会
// 变成什么样 —— 面板上没有任何"我现在在哪个模式"的字样。
//
// 现在改成显式的两态，由**窗口顶部那排按钮**唯一决定：
//
//   模拟模式：本机跑同一份 oled_ui.c，屏幕 = 本机帧缓冲，按键 = 本机编码器
//   投屏模式：连板子，屏幕 = 板子实时画面，按键 = 遥控发到板上
//
// 所有"该看哪一路、该发给谁"的判断都只读 Current()，不再看连接状态。
// 连接失败时停在本来的模式里并给出原因，不会出现"半投屏"这种中间态。

#ifndef APP_MODE_H
#define APP_MODE_H

#include <string>

namespace AppMode {

enum Mode {
    MODE_SIM    = 0,   // 本机模拟（不碰硬件）
    MODE_MIRROR = 1,   // 投屏 + 遥控（连板子）
};

Mode Current();
bool IsMirror();
bool IsSim();

// 切模式。切到 MIRROR 会打开 HID；打开失败则**保持原模式**并返回 false，
// 原因写进 LastError()。切到 SIM 一定会成功（只关 HID）。
bool SwitchTo(Mode m);

const char *Name(Mode m);         // "模拟" / "投屏"
const char *LastError();          // 上一次失败的原因，没有就是空串
unsigned    SwitchCount();        // 成功切换过几次（自检判据用）

// 顶部那排模式按钮。返回 true 表示这一帧发生了模式切换。
bool RenderBar();

} // namespace AppMode

#endif
