// encoder_panel.cpp - 贴着 128x128 屏幕右侧的旋钮 + SW
//
// 布局（竖条，宽度约 96 px，和屏幕一样高）：
//
//      ┌──────────────┐
//      │   ▲  Prev    │   点一下 = 逆时针一格
//      │              │
//      │   [ 旋钮 ]   │   鼠标滚轮 = 转一格（这里也吃滚轮）
//      │              │
//      │   ▼  Next    │   点一下 = 顺时针一格
//      ├──────────────┤
//      │     SW       │   按住 = 电平 1，松开 = 0
//      └──────────────┘
//
// ## 两条硬约束
//
// 1. **不能抢焦点。** 本进程已经关掉 ImGuiConfigFlags_NavEnableKeyboard，
//    这里的按钮都只用普通 Button/IsItemActive，不调 SetKeyboardFocusHere。
//    键盘那条路在 InputPanel 里走 GetAsyncKeyState，与 ImGui 焦点无关 ——
//    所以点完这些按钮，方向键/回车照样能用。
//
// 2. **SW 必须是电平不是事件。** 板上 3 键布局在"松开"时按按住时长判
//    OK / BACK / 回主页，所以这里用 IsItemActive 拿"正被按住"，写进
//    host_enc 的 BUTTON 那一路电平（与键盘那一路互不覆盖）。

#include "encoder_panel.h"
#include "input_panel.h"
#include "oled/host_enc.h"
#include "core/log_panel.h"

#include "imgui/imgui.h"

namespace EncoderPanel {

namespace {

/* 上一次的 SW 电平，用来只在一发生变化时写 host_enc */
bool s_swHeld = false;

void Step(int dir)
{
    if (InputPanel::Remote()) {
        InputPanel::RemoteStep(dir);
    } else {
        host_enc_post_steps(dir);
    }
}

} // namespace

void Render(float height)
{
    /* 竖条宽度：96 px 够放 "Prev"/"Next" 两个词 + 边距 */
    const float W = 96.f;

    ImGui::BeginGroup();

    /* 顶部留一点，和屏幕顶边对齐 */
    float knobH = height * 0.42f;
    float swH = 56.f;

    /* ---- 旋钮 ---- */
    ImGui::BeginChild("EncKnob", ImVec2(W, knobH), true);

    /* 垂直居中一块 */
    float pad = ImGui::GetContentRegionAvail().y * 0.5f - 44.f;
    if (pad > 0) ImGui::Dummy(ImVec2(0, pad));

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.34f, 0.52f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.30f, 0.46f, 0.70f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.42f, 0.62f, 0.92f, 1.0f));

    if (ImGui::Button("^  Prev", ImVec2(-1, 34))) Step(-1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("旋钮逆时针一格（键盘 ↑ / ← / [）");

    /* 中间那个圆盘 —— 只做视觉，滚轮落在这里也算转一格 */
    {
        ImVec2 p = ImGui::GetCursorScreenPos();
        float r = W * 0.30f;
        ImGui::Dummy(ImVec2(W, r * 2.f + 6.f));

        bool hovered = ImGui::IsItemHovered();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        ImVec2 c(p.x + W * 0.5f, p.y + r + 3.f);
        dl->AddCircleFilled(c, r, IM_COL32(58, 66, 82, 255), 32);
        dl->AddCircle(c, r, hovered ? IM_COL32(120, 190, 255, 255)
                                    : IM_COL32(96, 108, 130, 255), 32, 2.f);
        /* 一个指示点，让它看起来像个真的旋钮 */
        dl->AddCircleFilled(ImVec2(c.x, c.y - r * 0.62f), 2.5f,
                            IM_COL32(190, 220, 255, 255), 8);

        if (hovered) {
            float wheel = ImGui::GetIO().MouseWheel;
            if (wheel > 0.f) Step(-1);
            else if (wheel < 0.f) Step(1);
        }
    }

    if (ImGui::Button("v  Next", ImVec2(-1, 34))) Step(1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("旋钮顺时针一格（键盘 ↓ / → / ]）");

    ImGui::PopStyleColor(3);
    ImGui::EndChild();

    /* ---- SW ---- */
    ImGui::BeginChild("EncSw", ImVec2(W, swH), true);
    {
        float pad = ImGui::GetContentRegionAvail().y * 0.5f - 18.f;
        if (pad > 0) ImGui::Dummy(ImVec2(0, pad));
    }

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.32f, 0.28f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.46f, 0.40f, 0.30f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.80f, 0.66f, 0.32f, 1.0f));

    ImGui::Button(s_swHeld ? "SW HELD" : "SW", ImVec2(-1, 36));

    bool held = ImGui::IsItemActive();
    if (held != s_swHeld) {
        s_swHeld = held;

        if (InputPanel::Remote()) {
            if (held) InputPanel::RemoteSwDown();
            else      InputPanel::RemoteSwUp();
        } else {
            host_enc_set_sw_src(HOST_SW_BUTTON, held ? 1 : 0);
        }
    }

    ImGui::PopStyleColor(3);

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("按住不放，松开时判定：\n"
                          "  < 400ms      OK\n"
                          "  400~1200ms   BACK\n"
                          "  >= 1200ms    回主页（按住即触发）\n"
                          "（键盘 Enter / 空格同效）");
    }

    ImGui::EndChild();

    ImGui::EndGroup();
}

} // namespace EncoderPanel
