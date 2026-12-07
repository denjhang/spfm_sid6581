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
#include "core/app_mode.h"
#include "core/log_panel.h"
#include "core/log_file.h"
#include "file_browser.h"
#include "mirror/mirror_hid.h"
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

/* 遥控那一份状态（和本地完全分开）：
 *   - PRESS/旋钮是**事件**，按下瞬间就发出去；
 *   - SW 需要**按住时长**，所以本地记按下时刻，松开时判三档。
 * 三档阈值抄 lm_input.c：< 400 ms OK、400–1200 ms BACK、>= 1200 ms 回主页。 */
static DWORD s_remoteSwDown = 0;
static bool  s_remoteSwHeld = false;
static bool  s_remoteSwLongSent = false;   /* 按住期已发过 LONG BACK */

/* **模式由 AppMode 唯一决定**，这里不再自己看 MirrorHid::IsOpen()：
 * "投屏"如果不是显式模式，就会出现"屏幕是本机、按键发到板上"这种
 * 谁也说不清的中间态。 */
bool Remote() { return AppMode::IsMirror(); }

bool IsDemo() { return host_demo_is_on() != 0; }

/* 键盘边沿用：上一帧的按下状态。定义放前面是因为 ReleaseLocalInputs()
 * 也要清它，而那个函数在键盘小节之前。 */
static bool s_prevPrev, s_prevNext, s_prevSw;

/* 停掉本机那份节奏脚本（切进投屏模式时调）。
 * 只清"脚本"这一路 SW 电平，键盘/面板按钮的不动 —— 它们本来就在
 * 投屏模式下改走遥控了。 */
void StopLocalScript()
{
    host_demo_set(0);
    host_enc_set_sw_src(HOST_SW_SCRIPT, 0);
}

/* 把所有**本机**输入源清零（三路 SW 电平 + 本地跟踪标志）。
 *
 * 为什么需要这个：切进投屏模式之后 PumpKeyboard 走的是遥控分支，
 * 再也不碰 host_enc_set_sw_src(HOST_SW_KBD, ...)。如果切模式那一刻
 * 用户正按着 Enter，那一路电平就**永久停在 1**；切回模拟模式后
 * port_keys() 一直返回 ENTER，LUMEN 判定为长按 → 自己蹦回主页。
 * 症状是"切回模拟后界面自己乱跳"，而且和按键毫无关系，很难查。 */
void ReleaseLocalInputs()
{
    host_demo_set(0);
    host_enc_set_sw_src(HOST_SW_SCRIPT, 0);
    host_enc_set_sw_src(HOST_SW_KBD, 0);
    host_enc_set_sw_src(HOST_SW_BUTTON, 0);
    s_swKbd = false;
    s_swBtn = false;
    s_prevPrev = s_prevNext = s_prevSw = false;
}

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

// ===== 遥控（板子上真的一起动）=====
//
// 连上 HID 之后，旋钮 / SW 一律走**板上**，本地线程那份模拟驱动就停手 ——
// 否则屏幕上会出现"板和本地各转一格"的双份状态。
// 这就是用户说的"遥控功能"。

void RemoteStep(int dir)
{
    if (!MirrorHid::IsOpen()) return;

    /* 旋钮一格就是一个 PRESS 事件，和板上 pump_encoder() 一模一样。
     * 连转多格就发多次，板端按键环 32 格，够用。 */
    MirrorHid::SendKey(dir > 0 ? 1 /* NEXT */ : 0 /* PREV */, 0);
}

void RemoteSwDown()
{
    if (!MirrorHid::IsOpen()) return;
    if (s_remoteSwHeld) return;

    s_remoteSwHeld = true;
    s_remoteSwDown = GetTickCount();

    /* **只发一个电平，不发事件。**
     *
     * OK（<400 ms）/ BACK（400–1200 ms）/ 回主页（>=1200 ms）三档现在
     * 全部由板上的 lm_input 按电平持续时长判定 —— 和物理按键同一条
     * 状态机。主机不再猜阈值，所以"按下去多久算 BACK"不会因为链路延迟
     * 而错档。
     *
     * 页面底部那条按住进度条也是读这个电平画的，所以它现在会真的动。 */
    MirrorHid::SendSw(1);
}

void RemoteSwUp()
{
    if (!MirrorHid::IsOpen() || !s_remoteSwHeld) return;

    s_remoteSwHeld = false;
    MirrorHid::SendSw(0);
}

/* 保留这个名字给调用点用（主循环每帧调）。
 * 现在没有任何"到点补发事件"的事要做：板上自己按电平计时。 */
void RemoteSwTick()
{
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

bool Down(int vk)
{
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

/* **"这一帧里有没有按下过" —— 必须用锁存位，不能用当前电平。**
 *
 * GetAsyncKeyState 返回两个位：
 *   0x8000  现在按着
 *   0x0001  自**上一次调用本函数**以来按下过（内核侧锁存，读一次清一次）
 *
 * 主循环 60 fps、一帧 16 ms。真人快速点一下常常只有 20~40 ms，但更快的
 * 连点（或者帧率掉到 30 fps 时）会让"按下"和"松开"整个发生在两帧之间 ——
 * 只读 0x8000 的话这一下**根本看不见**，用户的感觉就是"按了没反应、
 * 按键特别不稳定"。
 *
 * 锁存位就是为这种情况存在的：哪怕按下已经过去，只要这中间读过一次，
 * 那一位就是 1。所以边沿判定改成"当前按着 || 这一帧按下过"。
 *
 * 注意它每次调用都会清掉，所以**每个键每帧只能问一次**（下面 DownEdge
 * 里就是这么用的）。 */
bool PressedEdge(int vk)
{
    SHORT s = GetAsyncKeyState(vk);
    return ((s & 0x8001) != 0);
}

/* **本进程的窗口是不是前台窗口。**
 *
 * 用户的原话："我怀疑下位机在干扰键盘，导致我打字被干扰。"
 * 实测板子根本没有键盘身份（它是 vendor 定义的 HID，service=HidUsb，
 * 子类 None，不在 Keyboard 类里），注入不了按键（kbtest 全程
 * "外来按键注入 0 次"）。真正在干扰他打字的是**这里**：
 *
 *   GetAsyncKeyState 读的是**全局**键盘状态，不看焦点。窗口在后台时，
 *   他打字敲的回车/方向键照样被当成遥控发到板上 —— 板上翻页，他这边的
 *   输入框却在吞字符，看起来就像"键盘被抢了"。
 *
 * 所以：只有本进程的窗口在前台时才接管按键。前台不是我们，就一个键都
 * 不发 —— 打字、切到别的程序、锁屏，全都不受影响。 */
bool GuiFocused()
{
    HWND fg = GetForegroundWindow();
    if (fg == nullptr) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void ClearEdge()
{
    s_prevPrev = s_prevNext = s_prevSw = false;
}

void PumpKeyboard()
{
    // 演示模式由脚本驱动，键盘不掺和；但边沿状态要清，
    // 否则切回手动时"上一帧按着"会吃掉第一次按键。
    if (IsDemo()) { ClearEdge(); return; }

    // 正在某个输入框里打字：不抢键（否则在文件名里打不了字）
    if (ImGui::GetIO().WantTextInput) { ClearEdge(); return; }

    /* 窗口不在前台：完全不接管。这一条就是"打字被干扰"的根治 ——
     * 以前窗口在后台也照样读全局键盘，用户在任何输入框里敲回车都会被
     * 当成遥控 SW 发到板上。 */
    if (!GuiFocused()) { ClearEdge(); return; }

    // 板上是"上一项/下一项"的旋钮，不分上下左右，所以四个方向都收
    //
    /* **用 PressedEdge 而不是 Down：快点的按键不能漏。**
     *
     * 原来的写法是 `prev && !s_prevPrev` —— 只认"上一帧没按、这一帧按着"
     * 的电平跳变。主循环 60 fps，一帧 16 ms，而测试里注入的按键有些只有
     * 几毫秒；那种按键在两帧之间按下又松开，**一帧都看不见**，用户就是
     * "按了没反应"（实测日志：注入 207 次，板上只收到 4 个键）。
     *
     * PressedEdge 读的是 GetAsyncKeyState 的锁存位（0x0001），"这中间
     * 按下过"就算数，所以再快也不会漏。SW 仍然要真实的按下/松开两个
     * 时刻（板上要按持续时间判三档），所以 SW 继续用电平。 */
    bool prev = PressedEdge(VK_UP)   | PressedEdge(VK_LEFT)  | PressedEdge(VK_OEM_4);
    bool next = PressedEdge(VK_DOWN) | PressedEdge(VK_RIGHT) | PressedEdge(VK_OEM_6);
    bool sw   = Down(VK_RETURN) || Down(VK_SPACE);

    /* **连上 HID 就发到板上**，本地模拟那份不再动。
     *
     * 这里的分支必须粗粒度（整个模式二选一），不能"本地也动 + 板也动"：
     * 板上 oled_ui 自己那份状态才是用户眼睛看到的（屏幕面板显示的是
     * 板子的镜像），本地再转一格只是把看不见的另一份状态改掉，
     * 但会让"切回本机模拟"时画面莫名跳一下。 */
    if (Remote()) {
        if (prev && !s_prevPrev) RemoteStep(-1);
        if (next && !s_prevNext) RemoteStep(1);

        if (sw && !s_prevSw) RemoteSwDown();
        else if (!sw && s_prevSw) RemoteSwUp();
        RemoteSwTick();

        s_prevPrev = prev; s_prevNext = next; s_prevSw = sw;
        return;
    }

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
    ImGui::Text("按键");
    ImGui::Separator();

    /* 模式不在这里切 —— 顶部那条是唯一的入口。这里只**说明**按键会去哪，
     * 免得两个地方都能切、状态打架。 */
    if (AppMode::IsMirror()) {
        ImGui::TextColored(ImVec4(0.45f, 1.0f, 0.65f, 1.0f),
                           "投屏模式：按键发给板子（HID 遥控）");
        ImGui::TextDisabled("板上 oled_ui 收到后走它自己的编码器入口");
    } else if (IsDemo()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "模拟模式：本机演示脚本自己在转");
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "此时旋钮 / SW 被忽略");
    } else {
        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f),
                           "模拟模式：按键喂给本机的 oled_ui.c");
    }

    ImGui::Spacing();
    bool demo = IsDemo();
    ImGui::BeginDisabled(AppMode::IsMirror());
    if (ImGui::Checkbox("本机自走演示", &demo)) {
        SetDemo(demo);
        LogPanel::Add("demo mode %s", demo ? "on" : "off");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("让本机那份 oled_ui 自己巡游，用来长时间盯稳定性。\n"
                          "投屏模式下不可用 —— 那时屏幕是板子的画面。");
    }
    ImGui::EndDisabled();

    /* 旋钮 / SW 的**鼠标**操作在屏幕区域上（ScreenInput）：
     *   鼠标在屏上滚轮 = 旋钮，左键/右键 = SW。
     * 这里只留键盘那一条，加上状态显示。 */
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("鼠标：鼠标移到屏上 -> 滚轮转旋钮，左键/右键 = SW");

    ImGui::BeginDisabled(IsDemo() && !AppMode::IsMirror());

    if (ImGui::Button("<< Prev", ImVec2(-1, 30))) {
        if (Remote()) RemoteStep(-1); else host_enc_post_steps(-1);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("旋钮上一格（键盘 ↑ 或 [）");

    if (ImGui::Button("Next >>", ImVec2(-1, 30))) {
        if (Remote()) RemoteStep(1); else host_enc_post_steps(1);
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
        if (Remote()) {
            if (held) RemoteSwDown(); else RemoteSwUp();
        } else {
            host_enc_set_sw_src(HOST_SW_BUTTON, held ? 1 : 0);
        }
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
        ImGui::Spacing();
        if (AppMode::IsMirror()) {
            ImGui::TextDisabled("已发到板子的按键：%u", MirrorHid::KeysSent());
        } else {
            ImGui::TextDisabled("pending steps: %d", host_enc_pending());
        }

        /* 键盘走 GetAsyncKeyState，与焦点无关。唯一的例外是正在某个
         * 输入框里打字（WantTextInput）—— 那时不抢键，这里要说一声。 */
        if (ImGui::GetIO().WantTextInput) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f),
                               "焦点在输入框 —— 键盘让给文本框，先点空白处");
        }
    }
}

} // namespace InputPanel
