// replay_panel.cpp - 回放模式的 LeftPane（对应 h5 左栏那个文件列表框）
//
// h5 左栏从上到下：
//   [打开文件] [打开目录]
//   [DEMO]
//   < 文件列表（名字 + 大小，选中的高亮）>
//   [<] [>] [▶ 播放]  fps [2]
//
// 这里照抄这个顺序。文件列表用 Selectable，选中高亮由 ImGui 自己做。

#include "replay_panel.h"
#include "panel_replay.h"
#include "core/log_panel.h"

#include "imgui/imgui.h"

#include <cstdio>
#include <string>

namespace ReplayPanel {

static int  s_fpsEdit = 2;
static bool s_fpsInit = false;

void Tick(double dt)
{
    PanelReplay::Tick(dt);
}

void Render()
{
    if (!s_fpsInit) {
        s_fpsInit = true;
        s_fpsEdit = PanelReplay::Fps();
    }

    // ---- 载入 ----
    if (ImGui::Button("Add DEMO.BIN", ImVec2(-1, 0))) {
        PanelReplay::AddDemo();
        LogPanel::Add("demo added: DEMO.BIN");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("内置示例：25 条初始化 + 16 页竖纹，\n"
                          "用来确认解析链路本身是通的（同 h5 的 DEMO 按钮）");
    }

    ImGui::Spacing();
    ImGui::TextDisabled("Click .bin in the browser to add it.");
    ImGui::Spacing();
    ImGui::Separator();

    // ---- 文件列表 ----
    int n = PanelReplay::Count();
    float footerH = 70.0f;
    float listH = ImGui::GetContentRegionAvail().y - footerH;
    if (listH < 60.0f) listH = 60.0f;

    ImGui::BeginChild("##replaylist", ImVec2(0, listH), true);

    if (n == 0) {
        ImGui::TextDisabled("(empty)");
        ImGui::TextWrapped("把 WTRACE*.BIN 拖进窗口，或点上面的 Add DEMO.BIN。");
    } else {
        int sel = PanelReplay::Selected();
        for (int i = 0; i < n; i++) {
            unsigned sz = PanelReplay::SizeAt(i);
            char label[320];
            snprintf(label, sizeof(label), "%s##rl%d", PanelReplay::NameAt(i), i);

            bool isSel = (i == sel);
            if (ImGui::Selectable(label, isSel)) {
                PanelReplay::Select(i);
            }

            // 大小右对齐
            char szbuf[32];
            if (sz < 1024) snprintf(szbuf, sizeof(szbuf), "%u B", sz);
            else           snprintf(szbuf, sizeof(szbuf), "%.1f KB", sz / 1024.0);

            float tw = ImGui::CalcTextSize(szbuf).x;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - tw);
            ImGui::TextDisabled("%s", szbuf);
        }
    }

    ImGui::EndChild();

    // ---- 播放控制 ----
    ImGui::Separator();

    float bw = (ImGui::GetContentRegionAvail().x - 8.0f) / 3.0f;

    if (ImGui::Button("<", ImVec2(bw, 0))) PanelReplay::Step(-1);
    ImGui::SameLine();
    if (ImGui::Button(">", ImVec2(bw, 0))) PanelReplay::Step(1);
    ImGui::SameLine();

    bool playing = PanelReplay::IsPlaying();
    if (ImGui::Button(playing ? "Pause" : "Play", ImVec2(bw, 0))) {
        PanelReplay::SetPlaying(!playing);
    }

    ImGui::SetNextItemWidth(60);
    if (ImGui::InputInt("fps##replay", &s_fpsEdit, 1, 5)) {
        PanelReplay::SetFps(s_fpsEdit);
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        s_fpsEdit = PanelReplay::Fps();
    }

    ImGui::Spacing();
    ImGui::Separator();

    // ---- 旋转 ----
    int rot = PanelReplay::Rotation();
    ImGui::Text("Recorded rotation");
    if (ImGui::RadioButton("0", rot == 0))      PanelReplay::SetRotation(0);
    ImGui::SameLine();
    if (ImGui::RadioButton("90", rot == 90))    PanelReplay::SetRotation(90);
    ImGui::SameLine();
    if (ImGui::RadioButton("180", rot == 180))  PanelReplay::SetRotation(180);
    ImGui::SameLine();
    if (ImGui::RadioButton("270", rot == 270))  PanelReplay::SetRotation(270);

    ImGui::Spacing();
    if (ImGui::Button("Back to LIVE", ImVec2(-1, 0))) {
        PanelReplay::Unload();
        LogPanel::Add("replay unloaded, back to live");
    }
}

} // namespace ReplayPanel
