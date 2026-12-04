// input_panel.cpp - 旋钮 + SW 的操作面板
//
// 这两条路径**必须分开**，和板上 enc.c 一模一样：
//
//   旋钮（上一项 / 下一项）
//     → host_enc_post_steps()
//     → enc_step_pop()
//     → oled_ui.c 的 pump_encoder()  投 LM_KEY_NEXT/PREV + LM_PRESS
//     → lm_ui_post() → 事件队列 → lm_ui_tick
//
//   SW（短按 OK / 400ms BACK / 1200ms 回主页）
//     → host_enc_set_sw(1/0)
//     → enc_sw_pressed()
//     → oled_ui.c 的 port_keys() 返回 LM_KEYBIT(LM_KEY_ENTER)
//     → lm_input 按按住时长判三档
//
// 如果把 SW 也做成"按下就投 LM_KEY_ENTER 事件"，lm_input 拿不到电平，
// 三档就退化成"每次按下都算 OK"。所以这里坚持给**电平**，不给事件。

#include "input_panel.h"
#include "core/log_panel.h"
#include "oled/host_enc.h"
#include "oled/host_oled_ui.h"

#include "imgui/imgui.h"

namespace InputPanel {

static bool s_demo = true;      // 默认 demo（第一次跑起来就能看到东西在动）
static bool s_swDown = false;   // 当前 SW 电平

bool IsDemo() { return s_demo; }

// demo 是 oled_ui.c 启动时的命令行参数，改它必须重启那个线程。
void SetDemo(bool demo)
{
    if (demo == s_demo) return;
    s_demo = demo;

    host_enc_set_sw(0);
    s_swDown = false;

    host_oled_ui_stop();

    if (demo) {
        static const char *argv[] = { "oled_ui", "--demo", NULL };
        host_oled_ui_start(argv, 2);
        LogPanel::Add("restart: demo (self-driving)");
    } else {
        static const char *argv[] = { "oled_ui", NULL };
        host_oled_ui_start(argv, 1);
        LogPanel::Add("restart: live input (encoder + SW)");
    }
}

// ===== 键盘 =====
//
// 映射照板上三键布局的意思来，但用 PC 上更顺手的键：
//   上 / 下 或 [ / ]  → 旋钮上一格 / 下一格
//   空格              → SW 按住（松开才判定，和板上一样）
void PumpKeyboard()
{
    if (s_demo) return;
    if (ImGui::GetIO().WantTextInput) return;   // 正在输入框里打字就不抢键

    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
        host_enc_post_steps(-1);
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_RightBracket))
        host_enc_post_steps(1);

    bool sw = ImGui::IsKeyDown(ImGuiKey_Space);
    if (sw != s_swDown) {
        s_swDown = sw;
        host_enc_set_sw(sw ? 1 : 0);
    }
}

// ===== 面板 =====

void Render()
{
    ImGui::Text("板上 oled_ui.c");
    ImGui::Separator();
    ImGui::TextDisabled("同一份 C 在本机编译运行");

    ImGui::Spacing();
    ImGui::Text("当前模式");
    if (s_demo) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "自走演示 —— 界面上看到的一切都是它自己动的");
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "此时旋钮 / SW 被忽略");
    } else {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f),
                           "手动 —— 只响应下面的旋钮 / SW / 键盘");
    }

    ImGui::Spacing();
    bool demo = s_demo;
    if (ImGui::Checkbox("Demo (self-driving)", &demo)) {
        SetDemo(demo);
        LogPanel::Add("demo mode %s", demo ? "on" : "off");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("开：板上 --demo，完全不碰编码器，界面自己巡游。\n"
                          "关：重启成真实输入模式，才接收下面的按键。\n"
                          "切换会重启那个线程，屏幕上会闪一下。");
    }
    if (ImGui::Button(s_demo ? "切到手动操作" : "切回自走演示", ImVec2(-1, 0))) {
        SetDemo(!s_demo);
        LogPanel::Add("demo mode %s", s_demo ? "on" : "off");
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("Encoder");

    ImGui::BeginDisabled(s_demo);

    if (ImGui::Button("<< Prev", ImVec2(-1, 30))) {
        host_enc_post_steps(-1);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("旋钮上一格（键盘 ↑ 或 [）");

    if (ImGui::Button("Next >>", ImVec2(-1, 30))) {
        host_enc_post_steps(1);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("旋钮下一格（键盘 ↓ 或 ]）");

    ImGui::Spacing();
    ImGui::Text("SW button");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("按住时长决定动作：\n"
                          "  < 400ms         → OK\n"
                          "  400–1200ms      → BACK\n"
                          "  >= 1200ms       → 回主页（按住即触发）");
    }

    // SW 必须给**电平**：按下 = 1，松开 = 0。
    // 用 IsItemActive（"这个按钮正被按住"）拿电平，不能用"点一下投一个事件"。
    ImGui::Button(s_swDown ? "SW (held)" : "SW", ImVec2(-1, 40));
    bool held = ImGui::IsItemActive();
    if (held != s_swDown) {
        s_swDown = held;
        host_enc_set_sw(held ? 1 : 0);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("按住不放，松开时判定（键盘空格同效）");
    }

    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("Keyboard");
    ImGui::BulletText("Up / [   旋钮上");
    ImGui::BulletText("Down / ] 旋钮下");
    ImGui::BulletText("Space    按住 SW");

    if (!s_demo) {
        int pend = host_enc_pending();
        ImGui::Spacing();
        ImGui::TextDisabled("pending steps: %d", pend);
    }
}

} // namespace InputPanel
