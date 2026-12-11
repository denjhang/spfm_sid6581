// mirror_panel.cpp - LeftPane 里的「投屏状态」一块
//
// **这里不再有 Connect / Disconnect 按钮。**
//
// 投屏是一个模式，由窗口顶部那排按钮唯一决定（core/app_mode.h）。
// 以前这里是"点 Connect 就连上、屏幕就换成板子的"，于是同一件事有两个
// 入口、两种状态来源。
//
// ## 2026-12-11 收敛（第二轮）
//
// 用户第二轮指出："关键是有一些过时的按钮和控件，还有一些描述不清的东西。"
//
// 本轮删掉的是**确认为死**的东西（都写了证据）：
//
//   GetsPerPoll 滑条  只在 uplink==EP0 时被读；板子一响应中断 IN，
//                     uplink 就锁成 UPLINK_INTR（mirror_hid.cpp:595），
//                     再也不回 EP0。v5 起中断 IN 一直是通的 ⇒ 这个滑条
//                     从来没起过作用。
//   串口兜底          MirrorClient::Open() 全工程**没有调用点**；板上对应
//                     的 mirror_stream.c 在 oled_ui/Makefile 里被注释掉
//                     （"CDC 那条先不进固件"）。永远不会连上。
//
// 保留的：帧数（一眼看投屏通不通）、bad/half/fails（真出问题时的唯一线索）、
// 自动恢复状态、重新连接。

#include "mirror_panel.h"
#include "core/app_mode.h"
#include "core/log_panel.h"
#include "mirror/mirror_hid.h"

#include "imgui/imgui.h"

namespace MirrorPanel {

void Render()
{
    if (!AppMode::IsMirror()) {
        /* 模拟模式：顶部模式条已经写明"当前：模拟"，这里只补一句
         * "不碰板子"。原来那两段"要接板子请点顶部按钮 / 板上要跑着
         * oled_ui 和 mirror"是纯文档，收进下面的折叠里。 */
        ImGui::TextDisabled("本机 oled_ui.c 在跑，不碰硬件");
        return;
    }

    /* ---- 投屏中 ----
     *
     * 正常时只要一行帧数。异常才追加，且不摆一堆恒为 0 的统计。
     *
     * 原来另有一行 "chunk N"：它恒等于 帧数 × 54，是帧数的同义反复，
     * 对用户没有额外信息，删掉。 */
    {
        unsigned bad  = MirrorHid::BadChunks();
        unsigned half = MirrorHid::Incomplete();

        ImGui::TextColored(ImVec4(0.45f, 1.0f, 0.65f, 1.0f),
                           "投屏中  帧 %u", MirrorHid::Frames());

        if (bad || half || MirrorHid::Fails())
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f),
                               "异常  bad %u  half %u  fails %u",
                               bad, half, MirrorHid::Fails());
    }

    /* 设备不应答时会**自动**做一次 USB 端口复位，几秒后自己恢复。
     * 只有恢复失败才需要人动手。 */
    if (MirrorHid::Recovering()) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "正在自动恢复…");
    } else if (MirrorHid::Wedged()) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "设备已停止应答");
        ImGui::TextDisabled("板子需要断电重上电。");
        if (ImGui::Button("回到模拟模式", ImVec2(-1, 0))) {
            AppMode::SwitchTo(AppMode::MODE_SIM);
        }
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

    /* **这里删掉了"接收细节"那一整块。** 2026-12-11 清理时确认它两个控件
     * 都是死的：
     *
     *   GetsPerPoll 滑条   只在 `s_uplink == UPLINK_EP0` 时被读。可是板子
     *                      一响应中断 IN，uplink 就锁成 UPLINK_INTR
     *                      （mirror_hid.cpp:595），之后再也不回 EP0。而当前
     *                      固件（v5 起）中断 IN 一直是通的 —— 也就是说这个
     *                      滑条从装上那天起就没起过作用。
     *
     *   串口兜底           MirrorClient::Open() **全工程没有任何调用点**
     *                      （grep 只有头文件注释里提过一句）。板上对应的
     *                      mirror_stream.c 也早在 oled_ui/Makefile 里注释掉了：
     *                      "CDC 那条先不进固件：HID 已经枚举好、不用开第二路
     *                      CDC"。所以这块 UI 永远显示"未连接"，那个
     *                      "断开串口"按钮永远不会出现。
     *
     * 留着只会让人以为"这里能调、能兜底"。真需要排查时，日志和上面的
     * bad/half/fails 计数已经够了。 */
}

} // namespace MirrorPanel
