// debug_panels.cpp - 面板状态表 / 命令流 / 对拍
//
// 逐块对应 simh5/index.html 的三个右栏：
//   renderStat(p)    →  状态表（显示/对比度/寻址模式/当前页列/起始行/…）
//   renderCmds(p)    →  命令流（cmd / data 两类，带序号）
//   diffCurrent()    →  对拍（选参考帧 WSHOTnn.txt，算差异点）
//
// 布局照参考工程的 StatusArea 用法：一个 ImGui::BeginChild 里放 tab bar，
// 没有另起窗口。

#include "debug_panels.h"
#include "panel_replay.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"

#include "imgui/imgui.h"
#include "core/log_panel.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace DebugPanels {

static int   s_diffTotal = -1;
static int   s_diffOutside = 0;
static int   s_marks[256][2];
static int   s_markCount = 0;

static bool  s_onlyCmd = false;
static char  s_refPath[MAX_PATH] = {0};

bool HasDiff() { return s_diffTotal >= 0 && s_markCount > 0; }

int DiffMarks(int out[][2], int cap)
{
    int n = s_markCount < cap ? s_markCount : cap;
    for (int i = 0; i < n; i++) {
        out[i][0] = s_marks[i][0];
        out[i][1] = s_marks[i][1];
    }
    return n;
}

// ===== 状态表（对应 h5 renderStat）=====

static void RenderStatTable()
{
    PanelReplay::PanelStat st;
    PanelReplay::GetStat(&st);

    auto row = [](const char *k, const char *fmt, ...) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("%s", k);
        ImGui::TableSetColumnIndex(1);
        va_list ap;
        va_start(ap, fmt);
        ImGui::TextV(fmt, ap);
        va_end(ap);
    };

    if (ImGui::BeginTable("##stat", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 110);
        ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);

        row("显示", st.on ? "ON (0xAF)" : "OFF (0xAE)");
        row("对比度", "0x%02X", st.contrast);
        {
            static const char *am[] = { "水平", "垂直", "页", "?" };
            row("寻址模式", "%s", (st.addrMode >= 0 && st.addrMode < 4) ? am[st.addrMode] : "?");
        }
        row("当前页 / 列", "%d / %d", st.page, st.col);
        row("起始行", "%d", st.startLine);
        row("段重映射 0xA1", "%s", st.segRemap ? "是" : "否");
        row("COM 扫描 0xC8", "%s", st.comRemap ? "是" : "否");
        row("反显 0xA7", "%s", st.inverse ? "是" : "否");
        row("整屏点亮 0xA5", "%s", st.entireOn ? "是" : "否");
        row("多路复用 0xA8", "0x%02X", st.mux);
        row("COM 偏移 0xD3", "%d", st.offset);
        row("电荷泵 0x8D", "0x%02X", st.chargePump);

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("——");
        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("——");

        row("事务段数", "%u", st.segs);
        row("数据字节", "%u", st.dataBytes);
        row("命令字节", "%u", st.cmdBytes);
        row("点亮像素", "%d / %d", st.litPixels, 128 * 128);

        ImGui::EndTable();
    }
}

// ===== 命令流（对应 h5 renderCmds）=====

static void RenderCmdList()
{
    ImGui::Checkbox("只看命令", &s_onlyCmd);

    int n = PanelReplay::TraceCount();
    if (n == 0) {
        ImGui::TextDisabled("（还没有载入数据）");
        return;
    }

    ImGui::BeginChild("##cmds", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);

    // 用 Clipper 防止几千行全画
    ImGuiListClipper clipper;
    clipper.Begin(n);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
            int isCmd = 0, page = 0, col = 0, cnt = 0;
            const unsigned char *bytes = nullptr;
            PanelReplay::TraceAt(i, &isCmd, &page, &col, &cnt, &bytes);

            if (isCmd) {
                char line[512];
                int p = snprintf(line, sizeof(line), "%04d  cmd  ", i);
                int m = cnt < 16 ? cnt : 16;
                for (int j = 0; j < m && p + 3 < (int)sizeof(line); j++) {
                    p += snprintf(line + p, sizeof(line) - p, "%02X ", bytes[j]);
                }
                ImGui::TextColored(ImVec4(0.56f, 0.71f, 0.91f, 1.0f), "%s", line);
            } else if (!s_onlyCmd) {
                ImGui::TextColored(ImVec4(0.44f, 0.56f, 0.44f, 1.0f),
                                   "%04d  data 页%02d 列%3d × %d", i, page, col, cnt);
            }
        }
    }

    ImGui::EndChild();
}

// ===== 对拍（对应 h5 diffCurrent）=====

static void RenderDiffPanel()
{
    if (!PanelReplay::IsLoaded()) {
        ImGui::TextDisabled("先载入一帧 .bin");
        return;
    }

    ImGui::Text("参考帧（WSHOTnn.txt）:");
    ImGui::SameLine();

    if (PanelReplay::HasReference()) {
        ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.6f, 1.0f), "%s", PanelReplay::ReferenceName());
        ImGui::SameLine();
        if (ImGui::SmallButton("清除")) {
            PanelReplay::ClearReference();
            s_diffTotal = -1;
            s_markCount = 0;
        }
    } else {
        ImGui::TextDisabled("（未载入）");
    }

    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##refpath", "粘贴 WSHOT 的完整路径，回车载入",
                             s_refPath, sizeof(s_refPath),
                             ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemDeactivatedAfterEdit() && s_refPath[0]) {
        std::string err;
        if (PanelReplay::LoadReference(s_refPath, &err)) {
            LogPanel::Add("reference loaded: %s", s_refPath);
            s_diffTotal = -1;
        } else {
            LogPanel::Add("reference failed: %s", err.c_str());
        }
    }

    ImGui::Spacing();

    if (ImGui::Button("对拍", ImVec2(-1, 0))) {
        int tot = 0, out = 0;
        if (PanelReplay::Diff(&tot, &out, s_marks, 256)) {
            s_diffTotal = tot;
            s_diffOutside = out;
            s_markCount = out < 256 ? out : 256;
            LogPanel::Add("diff: %d pixels, %d outside tolerance", tot, out);
        }
    }

    if (s_diffTotal >= 0) {
        bool ok = (s_markCount == 0);
        ImVec4 col = ok ? ImVec4(0.49f, 0.89f, 0.67f, 1.0f)
                        : ImVec4(1.0f, 0.60f, 0.60f, 1.0f);

        ImGui::Spacing();
        ImGui::TextColored(col, "反旋转 %d°", PanelReplay::Rotation());
        ImGui::TextColored(col, "总差异 %d 像素", s_diffTotal);
        ImGui::TextColored(col, "格位外 %d 个 → %s", s_diffOutside, ok ? "一致" : "不一致");
    }
}

// ===== 入口 =====

// 镜像模式下只显示串口统计（寄存器/命令流是 .bin 解析出来的，
// 实时流里没有这些中间量）
static void RenderMirrorInfo()
{
    ImGui::Text("Live Mirror");
    ImGui::Separator();

    if (MirrorHid::IsOpen()) {
        ImGui::Text("link    HID 2E8A:1090");
        ImGui::Spacing();
        ImGui::Text("frames  %u", MirrorHid::Frames());
        ImGui::Text("chunks  %u", MirrorHid::Chunks());
        ImGui::Text("bad     %u", MirrorHid::BadChunks());
        ImGui::Text("half    %u", MirrorHid::Incomplete());
        if (!MirrorHid::HaveFrame()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f),
                               "no frame yet - is mirror.elf running?");
        }
        return;
    }

    ImGui::Text("port    %s", MirrorClient::PortName());
    ImGui::Text("baud    %d", MirrorClient::Baud());
    ImGui::Spacing();
    ImGui::Text("frames  %u", MirrorClient::Frames());
    ImGui::Text("bad     %u", MirrorClient::BadPackets());
    ImGui::Text("dropped %u", MirrorClient::Drops());
    ImGui::Spacing();
    ImGui::Text("rot     %d", MirrorClient::Rotation());
    ImGui::Text("power   %s", MirrorClient::DisplayOn() ? "on" : "off");

    if (!MirrorClient::HaveFrame()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.4f, 1.0f), "no frame yet");
    }
}

void Render()
{
    if (MirrorClient::IsOpen() || MirrorHid::IsOpen()) {
        RenderMirrorInfo();
        return;
    }

    if (ImGui::BeginTabBar("##debugtabs")) {
        if (ImGui::BeginTabItem("面板")) {
            RenderStatTable();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("命令流")) {
            RenderCmdList();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("对拍")) {
            RenderDiffPanel();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

} // namespace DebugPanels
