// app_mode.cpp - 模拟 / 投屏 两个显式模式
//
// 判据全部集中在这里，别的地方不许自己看 MirrorHid::IsOpen() 决定
// "该显示谁" —— 那样又会退回到"投屏是个副作用"的老毛病。

#include "core/app_mode.h"
#include "core/log_panel.h"
#include "mirror/mirror_hid.h"
#include "mirror/mpy_link.h"
#include "panels/input_panel.h"

#include "imgui/imgui.h"

namespace AppMode {

namespace {

Mode     s_mode = MODE_SIM;
char     s_err[256] = {0};
unsigned s_switches = 0;

void set_err(const char *msg)
{
    snprintf(s_err, sizeof(s_err), "%s", msg ? msg : "");
}

} // namespace

Mode Current()    { return s_mode; }
bool IsMirror()   { return s_mode == MODE_MIRROR; }
bool IsSim()      { return s_mode == MODE_SIM; }
const char *LastError() { return s_err; }
unsigned SwitchCount()  { return s_switches; }

const char *Name(Mode m)
{
    return m == MODE_MIRROR ? "投屏" : "模拟";
}

bool SwitchTo(Mode m)
{
    if (m == s_mode) {
        /* 重复点同一个按钮不做事，但把上一次的错误清掉，
         * 免得"上次失败的红字"一直挂在那儿让人以为又失败了。 */
        set_err("");
        return true;
    }

    if (m == MODE_MIRROR) {
        std::string err;
        if (!MirrorHid::Open(&err)) {
            /* **保持原模式。** 允许"看起来是投屏、其实连不上"是最糟的
             * 中间态：屏幕上是本机画面，按键却发不出去，用户没法判断
             * 到底通没通。 */
            char buf[256];
            snprintf(buf, sizeof(buf), "连不上板子：%s", err.c_str());
            set_err(buf);
            LogPanel::Add("mode: 投屏失败 - %s", err.c_str());
            return false;
        }

        /* 投屏模式下本机那份模拟驱动必须停手：不然自走演示会不停地往
         * 本机编码器里投格子，而屏幕显示的是板子 —— 用户看到的是
         * "我按了没反应，但画面自己在动"。 */
        InputPanel::ReleaseLocalInputs();

        set_err("");
        s_mode = MODE_MIRROR;
        s_switches++;
        LogPanel::Add("mode: 投屏（屏幕和按键都走板子）");
        return true;
    }

    /* 回模拟：关 HID，本机 oled_ui 一直在跑，不用重启。
     *
     * **也要清本机输入电平。** 投屏期间键盘走的是遥控分支，
     * host_enc_set_sw_src(HOST_SW_KBD, ...) 根本没被调用；如果切模式
     * 那一刻正在按 Enter，那一路电平就永久停在 1，切回模拟后
     * port_keys() 一直返回 ENTER → LUMEN 当长按 → 自己蹦回主页。 */
    MirrorHid::Close();
    InputPanel::ReleaseLocalInputs();
    set_err("");
    s_mode = MODE_SIM;
    s_switches++;
    LogPanel::Add("mode: 模拟（本机 oled_ui.c，不碰硬件）");
    return true;
}

/* 顶部模式条。
 *
 * 两个按钮，各自写清楚"点了会发生什么"，当前那个是选中态并且禁用 ——
 * 用户第一眼就能回答"我现在在哪、怎么切"。 */
bool RenderBar()
{
    bool changed = false;
    Mode cur = s_mode;

    const bool mirror = cur == MODE_MIRROR;
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    for (int i = 0; i < 2; ++i) {
        if (i) ImGui::SameLine();
        const bool active = (i == 1) == mirror;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button,
            mirror ? ImVec4(0.15f, 0.55f, 0.35f, 1) : ImVec4(0.20f, 0.45f, 0.75f, 1));
        if (ImGui::Button(i ? "投屏" : "本机模拟", ImVec2(half, 30)) && !active)
            changed = SwitchTo(i ? MODE_MIRROR : MODE_SIM);
        if (active) ImGui::PopStyleColor();
    }
    ImGui::BeginDisabled(IsMirror());
    int com = MpyLink::Selected();
    static int savedCom = 10;
    if (ImGui::RadioButton("HID", !com)) com = 0;
    ImGui::SameLine();
    if (ImGui::RadioButton("MPY", com > 0)) com = savedCom;
    if (com > 0) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("COM");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        ImGui::InputInt("##port", &com, 0, 0);
        if (com < 1 || com > 9999) com = savedCom;
        savedCom = com;
    }
    MpyLink::Select(com);
    ImGui::EndDisabled();
    if (s_err[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.48f, 0.4f, 1));
        ImGui::TextWrapped("%s", s_err);
        ImGui::PopStyleColor();
    }
    return changed;
}

} // namespace AppMode
