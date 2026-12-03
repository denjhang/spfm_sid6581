// mirror_panel.cpp - 实时镜像的连接面板
//
// 对应串口工具的"选口 + 连上"，但没有终端 —— 只收帧包。
// 连上之后 StatusArea 会切到镜像模式，屏幕面板显示板子上的实际画面。

#include "mirror_panel.h"
#include "mirror/mirror_client.h"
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
