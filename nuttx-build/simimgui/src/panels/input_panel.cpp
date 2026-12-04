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
#include "file_browser.h"
#include "oled/host_enc.h"
#include "oled/host_demo.h"
#include "oled/host_oled_ui.h"

#include "imgui/imgui.h"

#include <windows.h>

namespace InputPanel {

/* 三路 SW 电平各自独立（键盘 / 面板按钮 / 演示脚本），
 * 这里只跟踪 UI 侧那一份用于按钮外观显示。 */
static bool s_swKbd = false;    // 键盘 Enter/Space 当前电平
static bool s_swBtn = false;    // 面板按钮当前电平

bool IsDemo() { return host_demo_is_on() != 0; }

/* 切换演示/手动 = **只开关节奏脚本**，不重启 oled_ui 线程。
 *
 * 以前的实现是 host_oled_ui_stop() + start(argv 带/不带 --demo)。
 * 那是错的：oled_ui.c 的 s_demo / s_quit 是 file-static，旧线程没死透时
 * 新线程把 s_quit 清 0，旧线程就"复活"继续跑它那份 demo —— 于是
 * 不管切哪个模式，自动演示都停不下来。而且重启要 3 秒、屏还会黑一下。
 *
 * 现在两种模式共用同一条编码器通路，区别只是"谁在按"：
 *   演示 = host_demo.c 的定时脚本
 *   手动 = 键盘 / 面板按钮
 * 切换是瞬时的，不动线程、不动 static。 */
void SetDemo(bool demo)
{
    if (demo == IsDemo()) return;

    host_demo_set(demo ? 1 : 0);

    if (!demo) {
        /* 切手动时把脚本那一路的电平清掉，免得演示最后那一下长按
         * 被当成用户操作。**只清脚本那一路**，别动键盘/按钮的。 */
        host_enc_set_sw_src(HOST_SW_SCRIPT, 0);
    }

    LogPanel::Add("mode: %s", demo ? "自走演示" : "手动");
}

// ===== 键盘 =====
//
// 映射照板上三键布局（NEXT / PREV / ENTER）：
//   ↑ 或 ← 或 [   旋钮上一格
//   ↓ 或 → 或 ]   旋钮下一格
//   Enter 或 Space  按住 SW（松开才判定三档）
//
// **用 GetAsyncKeyState，不用 ImGui::IsKeyPressed。**
//
// ImGui 的按键只在"某个 ImGui 窗口有焦点"时才收到，而这台机器上还有
// 文件浏览器输入框、HID 连接面板等一堆控件，用户点一下别处焦点就跑掉了 ——
// 表现就是"键盘不聚焦在模拟器上、按键没反应"。
//
// 另外 main.cpp 里**已经关掉了 ImGuiConfigFlags_NavEnableKeyboard**：
// 开着的时候方向键被 ImGui 的导航层吃掉，焦点会在控件之间乱跳
// （用户的原话："光标键一动，聚焦就跑到 Export PNG 上去了"），
// 回车也变成"激活当前控件"而不是我们的 OK 键。
namespace {

bool s_prevPrev, s_prevNext, s_prevSw;

bool Down(int vk)
{
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void ClearEdge()
{
    s_prevPrev = s_prevNext = s_prevSw = false;
}

} // namespace

void PumpKeyboard()
{
    // 演示模式由脚本驱动，键盘不掺和；但边沿状态要清，
    // 否则切回手动时"上一帧按着"会吃掉第一次按键。
    if (IsDemo()) { ClearEdge(); return; }

    // 正在某个输入框里打字：不抢键（否则在文件名里打不了字）
    if (ImGui::GetIO().WantTextInput) { ClearEdge(); return; }

    // 板上是"上一项/下一项"的旋钮，不分上下左右，所以四个方向都收
    bool prev = Down(VK_UP)   || Down(VK_LEFT)  || Down(VK_OEM_4);  // '['
    bool next = Down(VK_DOWN) || Down(VK_RIGHT) || Down(VK_OEM_6);  // ']'
    bool sw   = Down(VK_RETURN) || Down(VK_SPACE);

    if (prev && !s_prevPrev) host_enc_post_steps(-1);
    if (next && !s_prevNext) host_enc_post_steps(1);

    /* SW 给电平，不给事件（三档按住判定在 lm_input 里）。
     * 只写"键盘"这一路 —— 面板按钮和演示脚本各有各的，互不覆盖。 */
    if (sw != s_swKbd) {
        s_swKbd = sw;
        host_enc_set_sw_src(HOST_SW_KBD, sw ? 1 : 0);
    }

    s_prevPrev = prev; s_prevNext = next; s_prevSw = sw;
}

// ===== 面板 =====

void Render()
{
    ImGui::Text("板上 oled_ui.c");
    ImGui::Separator();
    ImGui::TextDisabled("同一份 C 在本机编译运行");

    ImGui::Spacing();
    ImGui::Text("当前模式");
    if (IsDemo()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "自走演示 —— 界面上看到的一切都是它自己动的");
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "此时旋钮 / SW 被忽略");
    } else {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f),
                           "手动 —— 只响应下面的旋钮 / SW / 键盘");
    }

    ImGui::Spacing();
    bool demo = IsDemo();
    if (ImGui::Checkbox("Demo (self-driving)", &demo)) {
        SetDemo(demo);
        LogPanel::Add("demo mode %s", demo ? "on" : "off");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("开：板上 --demo，完全不碰编码器，界面自己巡游。\n"
                          "关：重启成真实输入模式，才接收下面的按键。\n"
                          "切换会重启那个线程，屏幕上会闪一下。");
    }
    if (ImGui::Button(IsDemo() ? "切到手动操作" : "切回自走演示", ImVec2(-1, 0))) {
        SetDemo(!IsDemo());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("Encoder");

    ImGui::BeginDisabled(IsDemo());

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
    // 只写"面板按钮"这一路，与键盘那一路互不覆盖。
    ImGui::Button(s_swBtn ? "SW (held)" : "SW", ImVec2(-1, 40));
    bool held = ImGui::IsItemActive();
    if (held != s_swBtn) {
        s_swBtn = held;
        host_enc_set_sw_src(HOST_SW_BUTTON, held ? 1 : 0);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("按住不放，松开时判定（键盘 Enter / 空格同效）");
    }

    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Text("Keyboard");
    ImGui::BulletText("↑ / ← / [    旋钮上一项");
    ImGui::BulletText("↓ / → / ]    旋钮下一项");
    ImGui::BulletText("Enter / Space  按住 SW");
    ImGui::BulletText("  < 400ms    OK");
    ImGui::BulletText("  400~1200ms BACK");
    ImGui::BulletText("  > 1200ms   回主页");

    if (!IsDemo()) {
        int pend = host_enc_pending();
        ImGui::Spacing();
        ImGui::TextDisabled("pending steps: %d", pend);

        /* 键盘走 GetAsyncKeyState，与焦点无关。唯一的例外是正在某个
         * 输入框里打字（WantTextInput）—— 那时不抢键，这里要说一声。 */
        if (ImGui::GetIO().WantTextInput) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f),
                               "焦点在输入框 —— 键盘让给文本框，先点空白处");
        }
    }
}

} // namespace InputPanel
