// mirror_panel.cpp - LeftPane 里的「投屏」一块
//
// **这里不再有 Connect / Disconnect 按钮。**
//
// 投屏是一个模式，由窗口顶部那排按钮唯一决定（core/app_mode.h）。
// 以前这里是"点 Connect 就连上、屏幕就换成板子的"，于是同一件事有两个
// 入口、两种状态来源，用户看到的是"我点了，但不知道现在到底在哪个模式"。
//
// 这一块只做三件事：
//   1. 说清当前模式，以及"投屏要什么条件"
//   2. 投屏模式下显示收帧统计（frames/chunks/bad/half/fails/keys）
//   3. 提供模式内的操作（调 Gets/poll、重连）

#include "mirror_panel.h"
#include "core/app_mode.h"
#include "core/log_panel.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"

#include "imgui/imgui.h"

namespace MirrorPanel {

static void RenderSerialFallback()
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("串口兜底（第二路 CDC）");
    if (MirrorClient::IsOpen()) {
        ImGui::Text("frames %u  bad %u", MirrorClient::Frames(),
                    MirrorClient::BadPackets());
        if (ImGui::Button("断开串口", ImVec2(-1, 0))) MirrorClient::Close();
    } else {
        ImGui::TextDisabled("HID 不通时才用");
    }
}

void Render()
{
    if (AppMode::IsMirror()) {
        ImGui::TextColored(ImVec4(0.45f, 1.0f, 0.65f, 1.0f),
                           "投屏中（HID 2E8A:1090）");
        ImGui::Spacing();

        ImGui::Text("frames   %u", MirrorHid::Frames());
        ImGui::Text("chunks   %u", MirrorHid::Chunks());
        ImGui::Text("bad      %u", MirrorHid::BadChunks());
        ImGui::Text("half     %u", MirrorHid::Incomplete());

        unsigned f = MirrorHid::Fails();
        if (f) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f),
                               "fails    %u (%u timeout)", f, MirrorHid::Timeouts());
        } else {
            ImGui::Text("fails    0");
        }
        ImGui::Text("keys ok  %u", MirrorHid::KeysSent());

        /* 设备不应答时会**自动**做一次 USB 端口复位（实测唯一有效的
         * 软件手段），几秒后自己恢复。所以这里只报告状态，不再吓人。 */
        if (MirrorHid::Recovering()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                               "正在自动恢复（USB 端口复位）…");
            ImGui::TextWrapped("设备 EP0 停摆了。已自动复位端口并重连，"
                               "几秒后画面会自己回来，不需要动板子。");
        } else if (MirrorHid::Wedged()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f),
                               "设备已停止应答（自动恢复也没成功）");
            ImGui::TextWrapped("板子需要断电重上电。已知极限：同时跑别的"
                               "程序抢同一个 HID 会更快卡死。");
            if (ImGui::Button("回到模拟模式", ImVec2(-1, 0))) {
                AppMode::SwitchTo(AppMode::MODE_SIM);
            }
        } else if (MirrorHid::Recoveries() > 0) {
            ImGui::TextDisabled("已自动恢复 %u 次", MirrorHid::Recoveries());
        }

        ImGui::Spacing();
        ImGui::SetNextItemWidth(-1);
        int g = MirrorHid::GetsPerPoll();
        if (ImGui::SliderInt("##gets", &g, 1, 32)) MirrorHid::SetGetsPerPoll(g);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("每轮向设备要几次 GET_REPORT。\n"
                              "每次取样之间固定 Sleep(2)，54 个 chunk 凑一帧\n"
                              "≈ 4 屏/s。调高只会增加单轮长度，不会更快：\n"
                              "那 2 ms 是必需的节流，去掉板子 EP0 会被打满。");
        }

        ImGui::Spacing();
        if (ImGui::Button("重新连接", ImVec2(-1, 0))) {
            AppMode::SwitchTo(AppMode::MODE_SIM);
            if (!AppMode::SwitchTo(AppMode::MODE_MIRROR)) {
                LogPanel::Add("mirror: 重连失败");
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("断开再连一次（排查设备不应答时用）。\n"
                              "想彻底回本机，点顶部「模拟（本机）」。");
        }

        RenderSerialFallback();
        return;
    }

    /* ---- 模拟模式 ---- */
    ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "模拟模式 —— 不碰板子");
    ImGui::Spacing();
    ImGui::TextWrapped("要接板子看实时画面，点窗口顶部那个"
                       "「投屏（连板子）」按钮。");
    ImGui::Spacing();
    ImGui::TextDisabled("投屏需要板上跑着：");
    ImGui::BulletText("oled_ui --rot=90");
    ImGui::BulletText("mirror");
    ImGui::TextDisabled("（v5 及以后的固件开机自动起这两个）");

    RenderSerialFallback();
}

} // namespace MirrorPanel
