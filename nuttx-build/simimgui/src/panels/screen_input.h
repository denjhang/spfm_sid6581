// screen_input.h - 屏幕区域自己变成"旋钮 + SW"（不再有独立图标）
//
// 用户的要求原话："去掉旋转编码器图标，当鼠标聚焦模拟器区域，滚轮直接
// 变成旋转编码器，鼠标左键或者右键都是 SW"。
//
// 所以交互全部挂在 **128x128 屏幕那块区域**上：
//
//   鼠标在屏幕区域里滚动滚轮   -> 旋钮转一格（上滚 = 上一项，下滚 = 下一项）
//   鼠标左键按下 / 右键按下     -> SW 电平 1；松开 -> 0（三档由板上按按住时长判）
//
// ## 为什么不抢焦点
//
// 只用 ImGui 的 IsItemHovered / IsMouseDown / GetIO().MouseWheel，**不调
// SetKeyboardFocusHere**，也不做 InvisibleButton 之外的焦点操作。键盘那条
// 路在 InputPanel 里走 GetAsyncKeyState（与 ImGui 焦点无关），所以在这里
// 滚动、点击都不会让方向键 / 回车失灵。
//
// ## 滚轮的一格怎么算
//
// ImGui 的 MouseWheel 是一帧内的浮点累加（触摸板会给出 0.1 这种小数）。
// 这里累加到 ±1 才发一格，避免触摸板轻轻一划就跳好几项。

#ifndef SCREEN_INPUT_H
#define SCREEN_INPUT_H

#include "imgui/imgui.h" 

namespace ScreenInput {

/* 在屏幕绘制完之后调一次。rectMin / rectMax 是刚才画出来的屏幕矩形
 * （屏幕坐标系），用来判"鼠标在不在这块屏上"。
 *
 * 每帧调。内部维护滚轮累加与 SW 电平边沿。 */
void Update(const ImVec2 &rectMin, const ImVec2 &rectMax);

/* 当前鼠标是否在这块屏上（面板可以据此画一个很淡的高亮边） */
bool Hovered();

} // namespace ScreenInput

#endif
