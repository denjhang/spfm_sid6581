// screen_input.cpp - 屏幕区域 = 旋钮 + SW
//
// 见 screen_input.h 的说明。要点回顾：
//
//   滚轮          -> 旋钮（上 = 上一项 / 下 = 下一项）
//   左键 / 右键按住 -> SW 电平 1，松开 0
//
// 三个必须注意的地方：
//
// 1. **别和 LeftPane 里那份 InputPanel 打架。** 那份有键盘（GetAsyncKeyState）
//    和面板按钮两路；这里只写"鼠标"这一路。所以 SW 电平走 HOST_SW_BUTTON
//    这一位 —— 和键盘那一位分开，互不覆盖（host_enc.c 里就是为此分源的）。
//
// 2. **滚轮要累加。** ImGui 的 MouseWheel 是浮点；触摸板一次只有 0.1，
//    攒到 ±1 才发一格。
//
// 3. **矩阵判定用 rect，不用 IsItemHovered。** 屏幕是"画上去的"（DrawPanel
//    自己发 draw list 命令），没有对应的 ImGui item，所以手算矩形。

#include "screen_input.h"
#include "input_panel.h"
#include "oled/host_enc.h"
#include "core/log_panel.h"

#include "imgui/imgui.h"

namespace ScreenInput {

namespace {

float  s_wheelAcc = 0.f;
bool   s_hovered  = false;
bool   s_swHeld   = false;

void Step(int dir)
{
    if (InputPanel::Remote()) {
        InputPanel::RemoteStep(dir);
    } else {
        host_enc_post_steps(dir);
    }
}

void SetSw(bool down)
{
    if (down == s_swHeld) return;
    s_swHeld = down;

    if (InputPanel::Remote()) {
        if (down) InputPanel::RemoteSwDown();
        else      InputPanel::RemoteSwUp();
    } else {
        host_enc_set_sw_src(HOST_SW_BUTTON, down ? 1 : 0);
    }
}

} // namespace

bool Hovered() { return s_hovered; }

void Update(const ImVec2 &rectMin, const ImVec2 &rectMax)
{
    ImGuiIO &io = ImGui::GetIO();

    /* 只在窗口前台、且鼠标真的落在屏幕矩形里才算 */
    bool inside = io.MousePos.x >= rectMin.x && io.MousePos.x <= rectMax.x &&
                  io.MousePos.y >= rectMin.y && io.MousePos.y <= rectMax.y;
    s_hovered = inside;

    if (!inside) {
        /* 鼠标移出去：滚轮累加清零，SW 立即松开（否则会一直按着） */
        s_wheelAcc = 0.f;
        SetSw(false);
        return;
    }

    /* 正在某个输入框里打字：让给文本框 */
    if (io.WantTextInput) {
        s_wheelAcc = 0.f;
        SetSw(false);
        return;
    }

    /* ---- 滚轮 = 旋钮 ---- */
    if (io.MouseWheel != 0.f) {
        s_wheelAcc += io.MouseWheel;

        /* ImGui 的 MouseWheel 正 = 滚轮往上推。直觉上"往下滚 = 往下一项"，
         * 所以这里正负和原先相反 —— 用户实测按旧写法手感是反的。 */
        while (s_wheelAcc >= 1.f) {
            s_wheelAcc -= 1.f;
            Step(-1);           /* 上滚 = 上一项 */
        }
        while (s_wheelAcc <= -1.f) {
            s_wheelAcc += 1.f;
            Step(1);            /* 下滚 = 下一项 */
        }
    }

    /* ---- 左键 / 右键 = SW ---- */
    SetSw(ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
          ImGui::IsMouseDown(ImGuiMouseButton_Right));
}

} // namespace ScreenInput
