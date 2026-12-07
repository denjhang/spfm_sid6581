// browser_panels.cpp - 四个保留面板的 ImGui 绘制
//
// 全部逐字来自参考工程 src/core/gui_renderer_impl.cpp：
//
//   RenderFileBrowserPanel()   ← 原 RenderMIDIPlayer() 第 143-415 行「File Browser」段
//   RenderLogPanel()           ← 原 RenderLog() 第 1064-1106 行
//   RenderFolderHistoryPanel() ← 原 RenderMIDIFolderHistory() 第 1221-1253 行
//
// 唯一改动（都是名字，不改逻辑）：
//   MidiPlayer::  →  FileBrowser::
//   g_midiFolderHistory → g_folderHistory
//   ClearMIDIFolderHistory() → ClearFolderHistory()
//   RemoveMIDIFolderHistoryEntry() → RemoveFolderHistoryEntry()
//   YM2163::ClearLogBuffer() → LogPanel::Clear()
//   YM2163::GetLogBuffer()   → LogPanel::Get()
//
// 有一处**必须**改的语义：原工程点中一个文件会 LoadMIDIFile + PlayMIDI
// （调 YM2163 硬件）。我们没有 MIDI 播放器，所以点中文件只做两件事：
// 记录 g_currentPlayingFilePath，并往日志里写一行。
// 这个占位点将来换成「把文件交给 oled_ui / LUMEN」。

#include "core/gui_renderer.h"
#include "core/log_panel.h"
#include "file_browser.h"
#include "panels/panel_replay.h"
#include "oled/host_player.h"
#include "oled/host_sidstate.h"

#include "imgui/imgui.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>


// 点中一个文件时做什么。
//   .bin  = 板上录的 WTRACE 原始事务流 → 交给面板模型回放（和 h5 一样）
//   其它   = 只记日志
// 这个函数就是「h5 里那条载入路径」在 ImGui 这边的入口。
static bool EndsWithNoCase(const char *path, const char *ext)
{
    size_t n = strlen(path);
    size_t m = strlen(ext);
    if (n <= m) return false;
    if (path[n - m - 1] != '.') return false;
    for (size_t i = 0; i < m; i++) {
        char a = path[n - m + i];
        char b = ext[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

static void OnFileSelected(const char *path)
{
    std::string err;

    /* .sid / .psid / .rsid：直接开播，然后请求界面**按操作逻辑**走到
     * 播放器页（退页 -> 转轮播 -> 按 OK，全套动画）。
     *
     * 单击就播，是桌面播放器的习惯，也和板上"转一格就切曲"一致。
     * 先 stop() 再 open()，避免两条流同时往共享内存灌寄存器。 */
    if (EndsWithNoCase(path, "sid")) {
        host_player_stop();

        if (host_player_open(path, 0) == 0) {
            LogPanel::Add("play: %s", path);
            host_sidstate_request_player();
        } else {
            LogPanel::Add("play failed: %s", path);
        }
        return;
    }

    if (EndsWithNoCase(path, "bin")) {
        // 用 Add 而不是 Load：h5 的语义是"追加到列表然后切过去"，
        // 这样 < > 和 Play 能在多个 .bin 之间翻
        if (PanelReplay::Add(path, &err)) {
            LogPanel::Add("replay: %s", path);
        } else {
            LogPanel::Add("replay failed: %s (%s)", path, err.c_str());
        }
    } else if (EndsWithNoCase(path, "txt")) {
        // WSHOTnn.txt —— 当对拍参考帧（对应 h5 里 txt 进 refs 列表）
        if (PanelReplay::LoadReference(path, &err)) {
            LogPanel::Add("reference: %s", path);
        } else {
            LogPanel::Add("reference rejected: %s (%s)", path, err.c_str());
        }
    } else {
        LogPanel::Add("selected: %s", path);
    }
}

// ===== RenderFileBrowserPanel =====
// 原 RenderMIDIPlayer() 的「File Browser」段，逐行照搬。

void RenderFileBrowserPanel() {
    // File browser
    ImGui::Text("File Browser");
    ImGui::Separator();

    if (ImGui::Button("<", ImVec2(25, 0))) FileBrowser::NavigateBack();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back");
    ImGui::SameLine();
    if (ImGui::Button(">", ImVec2(25, 0))) FileBrowser::NavigateForward();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Forward");
    ImGui::SameLine();
    if (ImGui::Button("^", ImVec2(25, 0))) FileBrowser::NavigateToParent();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Up to parent directory");
    ImGui::SameLine();

    if (!FileBrowser::g_pathEditMode) {
        float availWidth = ImGui::GetContentRegionAvail().x;
        std::vector<std::string> segments = FileBrowser::SplitPath(FileBrowser::g_currentPath);

        std::vector<float> buttonWidths;
        std::vector<std::string> accumulatedPaths;
        std::string accumulatedPath;
        ImGuiStyle& style = ImGui::GetStyle();
        float framePaddingX = style.FramePadding.x;
        float itemSpacingX = style.ItemSpacing.x;
        float buttonBorderSize = style.FrameBorderSize;

        for (size_t i = 0; i < segments.size(); i++) {
            if (i == 0) accumulatedPath = segments[i];
            else {
                if (accumulatedPath.back() != '\\') accumulatedPath += "\\";
                accumulatedPath += segments[i];
            }
            accumulatedPaths.push_back(accumulatedPath);
            ImVec2 textSize = ImGui::CalcTextSize(segments[i].c_str());
            float bw = textSize.x + framePaddingX * 2.0f + buttonBorderSize * 2.0f + 4.0f;
            buttonWidths.push_back(bw);
        }

        ImVec2 separatorTextSize = ImGui::CalcTextSize(">");
        float separatorWidth = separatorTextSize.x + itemSpacingX * 2.0f;
        ImVec2 ellipsisTextSize = ImGui::CalcTextSize("...");
        float ellipsisButtonWidth = ellipsisTextSize.x + framePaddingX * 2.0f + buttonBorderSize * 2.0f + 4.0f;
        float ellipsisWidth = ellipsisButtonWidth + separatorWidth;
        float safeAvailWidth = availWidth - 10.0f;
        int firstVisibleSegment = (int)segments.size() - 1;
        float usedWidth = (segments.size() > 0) ? buttonWidths.back() : 0.0f;
        for (int i = (int)segments.size() - 2; i >= 0; i--) {
            float segmentWidth = buttonWidths[i] + separatorWidth;
            float neededEllipsis = (i > 0) ? ellipsisWidth : 0.0f;
            if (usedWidth + segmentWidth + neededEllipsis > safeAvailWidth) break;
            else { usedWidth += segmentWidth; firstVisibleSegment = i; }
        }

        ImVec2 barStartPos = ImGui::GetCursorScreenPos();
        float barHeight = ImGui::GetFrameHeight();
        ImGui::BeginGroup();

        if (firstVisibleSegment > 0) {
            if (ImGui::Button("...##ellipsis")) {
                FileBrowser::g_pathEditMode = true;
                FileBrowser::g_pathEditModeJustActivated = true;
                strcpy(FileBrowser::g_pathInput, FileBrowser::g_currentPath);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", FileBrowser::g_currentPath);
            ImGui::SameLine();
            ImGui::TextDisabled(">");
            ImGui::SameLine();
        }

        for (size_t i = firstVisibleSegment; i < segments.size(); i++) {
            if (i > (size_t)firstVisibleSegment) {
                ImGui::SameLine(); ImGui::TextDisabled(">"); ImGui::SameLine();
            }
            std::string displayName = FileBrowser::TruncateFolderName(segments[i], 20);
            char buttonId[256];
            snprintf(buttonId, sizeof(buttonId), "%s##seg%d", displayName.c_str(), (int)i);
            if (ImGui::Button(buttonId)) FileBrowser::NavigateToPath(accumulatedPaths[i].c_str());
            if (displayName != segments[i] && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", segments[i].c_str());
        }

        ImGui::EndGroup();
        ImVec2 barEndPos = ImGui::GetItemRectMax();
        float usedBarWidth = barEndPos.x - barStartPos.x;
        float emptySpaceWidth = availWidth - usedBarWidth;
        if (emptySpaceWidth > 10.0f) {
            ImGui::SetCursorScreenPos(ImVec2(barEndPos.x, barStartPos.y));
            ImGui::InvisibleButton("##AddressBarEmptySpace", ImVec2(emptySpaceWidth, barHeight));
            if (ImGui::IsItemClicked(0)) {
                FileBrowser::g_pathEditMode = true;
                FileBrowser::g_pathEditModeJustActivated = true;
                strcpy(FileBrowser::g_pathInput, FileBrowser::g_currentPath);
            }
        }
    } else {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputText("##PathInput", FileBrowser::g_pathInput, MAX_PATH,
                ImGuiInputTextFlags_EnterReturnsTrue)) {
            FileBrowser::NavigateToPath(FileBrowser::g_pathInput);
            FileBrowser::g_pathEditMode = false;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            FileBrowser::g_pathEditMode = false;
            FileBrowser::g_pathEditModeJustActivated = false;
            strcpy(FileBrowser::g_pathInput, FileBrowser::g_currentPath);
        } else if (!FileBrowser::g_pathEditModeJustActivated && !ImGui::IsItemActive() && !ImGui::IsItemFocused()) {
            FileBrowser::g_pathEditMode = false;
            strcpy(FileBrowser::g_pathInput, FileBrowser::g_currentPath);
        }
        if (FileBrowser::g_pathEditModeJustActivated) {
            ImGui::SetKeyboardFocusHere(-1);
            FileBrowser::g_pathEditModeJustActivated = false;
        }
    }

    ImGui::BeginChild("FileList", ImVec2(-1, 0), true);

    std::string currentPathStr(FileBrowser::g_currentPath);
    if (strlen(FileBrowser::g_currentPath) > 0)
        FileBrowser::g_pathScrollPositions[currentPathStr] = ImGui::GetScrollY();

    static std::string lastRestoredPath;
    if (currentPathStr != lastRestoredPath && FileBrowser::g_pathScrollPositions.count(currentPathStr) > 0) {
        ImGui::SetScrollY(FileBrowser::g_pathScrollPositions[currentPathStr]);
        lastRestoredPath = currentPathStr;
    }

    FileBrowser::g_hoveredFileIndex = -1;
    for (int i = 0; i < (int)FileBrowser::g_fileList.size(); i++) {
        const FileBrowser::FileEntry& entry = FileBrowser::g_fileList[i];
        bool isSelected = (FileBrowser::g_selectedFileIndex == i);
        bool isExitedFolder = (!FileBrowser::g_lastExitedFolder.empty() && entry.isDirectory
                               && entry.name == FileBrowser::g_lastExitedFolder);
        bool isPlayingPath = false;
        bool isPlayingFile = false;
        if (!FileBrowser::g_currentPlayingFilePath.empty()) {
            if (entry.isDirectory) {
                std::string entryPath = entry.fullPath;
                if (entryPath.back() != '\\') entryPath += '\\';
                if (FileBrowser::g_currentPlayingFilePath.find(entryPath) == 0) isPlayingPath = true;
            } else if (entry.fullPath == FileBrowser::g_currentPlayingFilePath) {
                isPlayingFile = true;
            }
        }

        std::string label;
        if (entry.name == "..") label = "[UP] " + entry.name;
        else if (entry.isDirectory) label = "[DIR] " + entry.name;
        else label = entry.name;

        if (isExitedFolder) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.2f, 1.0f));
        else if (isPlayingFile) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 1.0f, 0.5f, 1.0f));
        else if (isPlayingPath) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.7f, 1.0f, 1.0f));
        ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
        float availWidth = ImGui::GetContentRegionAvail().x;
        bool needsScrolling = textSize.x > availWidth;
        bool isHovered = false;

        if (needsScrolling) {
            ImVec2 cursorPos = ImGui::GetCursorScreenPos();
            ImVec2 itemSize = ImVec2(availWidth, ImGui::GetTextLineHeightWithSpacing());
            ImGui::InvisibleButton(("##item" + std::to_string(i)).c_str(), itemSize);
            isHovered = ImGui::IsItemHovered();

            if (ImGui::IsItemClicked()) {
                FileBrowser::g_selectedFileIndex = i;
                if (entry.name == "..") {
                    FileBrowser::NavigateToParent();
                } else if (entry.isDirectory) {
                    FileBrowser::g_lastExitedFolder.clear();
                    FileBrowser::NavigateToPath(entry.fullPath.c_str());
                } else {
                    // 原工程这里 LoadMIDIFile + PlayMIDI；本项目只记路径交给上层
                    FileBrowser::g_currentPlayingIndex = i;
                    FileBrowser::g_currentPlayingFilePath = entry.fullPath;
                    OnFileSelected(entry.fullPath.c_str());
                }
            }

            bool shouldScroll = (isSelected || isExitedFolder || isHovered);

            if (shouldScroll) {
            if (!FileBrowser::g_textScrollStates.count(i)) {
                FileBrowser::TextScrollState state;
                state.scrollOffset = 0.0f; state.scrollDirection = 1.0f;
                state.pauseTimer = 1.0f;
                state.lastUpdateTime = std::chrono::steady_clock::now();
                FileBrowser::g_textScrollStates[i] = state;
            }
            FileBrowser::TextScrollState& scrollState = FileBrowser::g_textScrollStates[i];
            auto now = std::chrono::steady_clock::now();
            float deltaTime = std::chrono::duration<float>(now - scrollState.lastUpdateTime).count();
            scrollState.lastUpdateTime = now;

            if (scrollState.pauseTimer > 0.0f) scrollState.pauseTimer -= deltaTime;
            else {
                float scrollSpeed = 30.0f;
                scrollState.scrollOffset += scrollState.scrollDirection * scrollSpeed * deltaTime;
                float maxScroll = textSize.x - availWidth + 20.0f;
                if (scrollState.scrollOffset >= maxScroll) {
                    scrollState.scrollOffset = maxScroll; scrollState.scrollDirection = -1.0f; scrollState.pauseTimer = 1.0f;
                } else if (scrollState.scrollOffset <= 0.0f) {
                    scrollState.scrollOffset = 0.0f; scrollState.scrollDirection = 1.0f; scrollState.pauseTimer = 1.0f;
                }
            }
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            if (isPlayingFile) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), IM_COL32(40,80,50,255));
            else if (isSelected) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_Header));
            else if (isHovered) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_HeaderHovered));
            drawList->PushClipRect(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), true);
            drawList->AddText(ImVec2(cursorPos.x - scrollState.scrollOffset, cursorPos.y), ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
            drawList->PopClipRect();
            } else {
                // Not scrolling - draw static text and erase scroll state
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                if (isPlayingFile) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), IM_COL32(40,80,50,255));
                else if (isSelected) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_Header));
                else if (isHovered) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_HeaderHovered));
                drawList->AddText(cursorPos, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
                if (FileBrowser::g_textScrollStates.count(i) > 0)
                    FileBrowser::g_textScrollStates.erase(i);
            }
        } else {
            ImVec2 cursorPos = ImGui::GetCursorScreenPos();
            ImVec2 itemSize = ImVec2(availWidth, ImGui::GetTextLineHeightWithSpacing());
            ImGui::InvisibleButton(("##item" + std::to_string(i)).c_str(), itemSize);
            isHovered = ImGui::IsItemHovered();

            if (ImGui::IsItemClicked()) {
                FileBrowser::g_selectedFileIndex = i;
                if (entry.name == "..") {
                    FileBrowser::NavigateToParent();
                } else if (entry.isDirectory) {
                    FileBrowser::g_lastExitedFolder.clear();
                    FileBrowser::NavigateToPath(entry.fullPath.c_str());
                } else {
                    FileBrowser::g_currentPlayingIndex = i;
                    FileBrowser::g_currentPlayingFilePath = entry.fullPath;
                    OnFileSelected(entry.fullPath.c_str());
                }
            }
            isHovered = ImGui::IsItemHovered();

            ImDrawList* drawList = ImGui::GetWindowDrawList();
            if (isPlayingFile) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), IM_COL32(40,80,50,255));
            else if (isSelected) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_Header));
            else if (isHovered) drawList->AddRectFilled(cursorPos, ImVec2(cursorPos.x + availWidth, cursorPos.y + itemSize.y), ImGui::GetColorU32(ImGuiCol_HeaderHovered));
            drawList->AddText(cursorPos, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
        }

        if (isHovered) FileBrowser::g_hoveredFileIndex = i;
        if (isExitedFolder || isPlayingFile || isPlayingPath) ImGui::PopStyleColor();
    }

    ImGui::EndChild();
}

// ===== RenderLogPanel =====
// 原 RenderLog() 逐行照搬，只把日志源换成 LogPanel。

void RenderLogPanel() {
    static bool g_logExpanded = false;

    if (ImGui::CollapsingHeader("Log", g_logExpanded ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        g_logExpanded = true;
        ImGui::SameLine();
        ImGui::Checkbox("Auto-scroll", &g_autoScroll);
        ImGui::SameLine();
        if (ImGui::Button("Clear##Log")) {
            LogPanel::Clear();
            g_logDisplayBuffer[0] = '\0';
            g_lastLogSize = 0;
        }

        const std::string& logBuf = LogPanel::Get();
        size_t copyLen = (logBuf.length() < sizeof(g_logDisplayBuffer) - 1) ?
                         logBuf.length() : sizeof(g_logDisplayBuffer) - 1;
        memcpy(g_logDisplayBuffer, logBuf.c_str(), copyLen);
        g_logDisplayBuffer[copyLen] = '\0';

        bool log_changed = (logBuf.length() != g_lastLogSize);
        g_lastLogSize = logBuf.length();
        if (g_autoScroll && log_changed) g_logScrollToBottom = true;

        float logHeight = 150;
        ImGui::BeginChild("LogScrollRegion", ImVec2(0, logHeight), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImVec2 text_size = ImGui::CalcTextSize(g_logDisplayBuffer, NULL, false, -1.0f);
        float line_height = ImGui::GetTextLineHeightWithSpacing();
        float min_visible_height = ImGui::GetContentRegionAvail().y;
        float input_height = (text_size.y > min_visible_height) ? text_size.y + line_height * 2 : min_visible_height;
        ImGui::InputTextMultiline("##LogText", g_logDisplayBuffer, sizeof(g_logDisplayBuffer),
            ImVec2(-1, input_height), ImGuiInputTextFlags_ReadOnly);
        if (g_logScrollToBottom) {
            ImGui::SetScrollY(ImGui::GetScrollMaxY());
            g_logScrollToBottom = false;
        }
        ImGui::EndChild();
    } else {
        g_logExpanded = false;
    }

    ImGui::Spacing();
}

// ===== RenderFolderHistoryPanel =====
// 原 RenderMIDIFolderHistory() 逐行照搬。

void RenderFolderHistoryPanel() {
    ImGui::Text("Folder History");
    ImGui::SameLine();
    if (ImGui::Button("Clear All##History"))
        FileBrowser::ClearFolderHistory();
    ImGui::Separator();

    float historyHeight = ImGui::GetContentRegionAvail().y - 5;
    ImGui::BeginChild("HistoryRegion", ImVec2(0, historyHeight), true, ImGuiWindowFlags_HorizontalScrollbar);

    if (FileBrowser::g_folderHistory.empty()) {
        ImGui::TextDisabled("No folder history yet...");
        ImGui::TextDisabled("Navigate to folders to build history.");
    } else {
        for (int i = 0; i < (int)FileBrowser::g_folderHistory.size(); i++) {
            const std::string& path = FileBrowser::g_folderHistory[i];
            ImGui::PushID(i);
            size_t lastSlash = path.find_last_of("\\/");
            std::string folderName = (lastSlash != std::string::npos) ? path.substr(lastSlash + 1) : path;
            if (ImGui::Selectable(folderName.c_str(), false))
                FileBrowser::NavigateToPath(path.c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", path.c_str());
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Remove from history"))
                    FileBrowser::RemoveFolderHistoryEntry(i);
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}
