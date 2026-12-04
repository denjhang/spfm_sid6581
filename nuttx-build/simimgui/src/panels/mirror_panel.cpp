// mirror_panel.cpp - 实时镜像的连接面板
//
// 对应串口工具的"选口 + 连上"，但没有终端 —— 只收帧包。
// 连上之后 StatusArea 会切到镜像模式，屏幕面板显示板子上的实际画面。

#include "mirror_panel.h"
#include "mirror/mirror_client.h"
#include "mirror/mirror_hid.h"
#include "core/log_panel.h"

#include "imgui/imgui.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace MirrorPanel {

namespace {

std::vector<std::string> s_ports;
int          s_sel = 0;
char         s_portEdit[64] = "COM6";
int          s_baudEdit = 921600;
bool         s_scanned = false;

const int kBauds[] = { 115200, 460800, 921600, 1500000 };
const char *kBaudNames[] = { "115200 (5.6 fps)", "460800 (22 fps)",
                             "921600 (45 fps)", "1500000 (73 fps)" };

// 扫可用串口（注册表 HARDWARE\DEVICEMAP\SERIALCOMM）
void ScanPorts()
{
    s_ports.clear();

    HKEY hkey;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM",
                      0, KEY_READ, &hkey) == ERROR_SUCCESS) {
        char name[256];
        for (DWORD i = 0; ; i++) {
            DWORD nameLen = sizeof(name);
            unsigned char data[256];
            DWORD dataLen = sizeof(data);
            DWORD type;

            if (RegEnumValueA(hkey, i, name, &nameLen, nullptr, &type,
                              data, &dataLen) != ERROR_SUCCESS) break;
            if (type == REG_SZ) s_ports.push_back((char *)data);
        }
        RegCloseKey(hkey);
    }

    if (s_ports.empty()) s_ports.push_back("COM6");   /* 板子默认 */
    s_scanned = true;
}

} // namespace

void Render()
{
    if (!s_scanned) {
        ScanPorts();
        s_sel = 0;
    }

    ImGui::Text("Live Mirror");
    ImGui::Separator();

    // ---- HID（推荐：不用开第二路 CDC，不用改内核配置）----
    if (MirrorHid::IsOpen()) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "HID connected");
        ImGui::Spacing();
        ImGui::Text("frames   %u", MirrorHid::Frames());
        ImGui::Text("chunks   %u", MirrorHid::Chunks());
        ImGui::Text("bad      %u", MirrorHid::BadChunks());
        ImGui::Text("half     %u", MirrorHid::Incomplete());

        /* 失败次数是"设备不应答"的证据。HID 一旦开始超时，
         * 收帧线程会退让而不是死撞，所以这里必须能看到它在涨。 */
        unsigned f = MirrorHid::Fails();
        if (f) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f),
                               "fails    %u (%u timeout)", f, MirrorHid::Timeouts());
        } else {
            ImGui::Text("fails    0");
        }

        ImGui::Spacing();
        ImGui::SetNextItemWidth(-1);
        int g = MirrorHid::GetsPerPoll();
        if (ImGui::SliderInt("##gets", &g, 1, 64)) MirrorHid::SetGetsPerPoll(g);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("每帧向设备要几次 GET_REPORT。\n"
                              "54 次凑一帧 => 8 次/帧(60fps) 约 9 屏/s，\n"
                              "16 次约 18 屏/s。调高会挤占命令通道。");
        }

        ImGui::Spacing();
        if (ImGui::Button("Disconnect##hid", ImVec2(-1, 0))) {
            MirrorHid::Close();
            LogPanel::Add("mirror hid: disconnected");
        }
        return;
    }

    ImGui::TextDisabled("板子上必须已经跑着 mirror，否则收不到任何 chunk");
    if (ImGui::Button("Connect HID (2E8A:1090)", ImVec2(-1, 34))) {
        std::string err;
        if (MirrorHid::Open(&err)) {
            LogPanel::Add("mirror hid: connected");
        } else {
            LogPanel::Add("mirror hid failed: %s", err.c_str());
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("走 HID 上行（MI_02），不需要第二路 CDC。\n"
                          "板上要先跑 mirror.elf，否则收不到 chunk。");
    }

    ImGui::Spacing();
    ImGui::TextWrapped("板上：runelf /mnt/xipfs/oled_ui --rot=90 &");
    ImGui::TextWrapped("      runelf /mnt/xipfs/mirror &");
    ImGui::Separator();
    ImGui::TextDisabled("— or serial (needs 2nd CDC) —");
    ImGui::Spacing();

    if (MirrorClient::IsOpen()) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "Connected");
        ImGui::TextDisabled("%s @ %d", MirrorClient::PortName(), MirrorClient::Baud());

        ImGui::Spacing();
        ImGui::Text("frames   %u", MirrorClient::Frames());
        ImGui::Text("bad pkt  %u", MirrorClient::BadPackets());
        ImGui::Text("dropped  %u", MirrorClient::Drops());

        ImGui::Spacing();
        if (ImGui::Button("Disconnect", ImVec2(-1, 0))) {
            MirrorClient::Close();
            LogPanel::Add("mirror: disconnected");
        }
        if (ImGui::Button("Reset counters", ImVec2(-1, 0))) {
            MirrorClient::Reset();
        }
        return;
    }

    // ---- 未连接 ----

    if (s_ports.size() > 1) {
        ImGui::Text("Port");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##port", s_ports[s_sel].c_str())) {
            for (int i = 0; i < (int)s_ports.size(); i++) {
                bool sel = (i == s_sel);
                if (ImGui::Selectable(s_ports[i].c_str(), sel)) s_sel = i;
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::Text("Port");
        ImGui::SetNextItemWidth(-1);
        ImGui::InputText("##portedit", s_portEdit, sizeof(s_portEdit));
    }

    ImGui::Text("Baud");
    ImGui::SetNextItemWidth(-1);
    int curBaud = 0;
    for (int i = 0; i < 4; i++) if (kBauds[i] == s_baudEdit) curBaud = i;
    if (ImGui::BeginCombo("##baud", kBaudNames[curBaud])) {
        for (int i = 0; i < 4; i++) {
            bool sel = (kBauds[i] == s_baudEdit);
            if (ImGui::Selectable(kBaudNames[i], sel)) s_baudEdit = kBauds[i];
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::Spacing();
    if (ImGui::Button("Connect", ImVec2(-1, 32))) {
        const char *port = (s_ports.size() > 1) ? s_ports[s_sel].c_str() : s_portEdit;
        std::string err;
        if (MirrorClient::Open(port, s_baudEdit, &err)) {
            LogPanel::Add("mirror: %s @ %d", port, s_baudEdit);
        } else {
            LogPanel::Add("mirror failed: %s (%s)", port, err.c_str());
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("板端需要 mirror_stream.c\n见 docs/实时镜像协议.md");
    if (ImGui::Button("Rescan ports", ImVec2(-1, 0))) {
        ScanPorts();
    }
}

} // namespace MirrorPanel
