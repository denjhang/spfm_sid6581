// file_browser.cpp - 文件浏览器 / 浏览记录 / 历史文件夹 实现
//
// 全部逻辑照抄参考工程 src/midi/midi_player.cpp 的对应段落，
// 只做三类改动（都是命名和裁剪，不改行为）：
//
//   1. namespace MidiPlayer → FileBrowser
//   2. YM2163::log_command(...) → LogPanel::Add(...)（签名相同，都是 printf 风格）
//   3. RefreshFileList 里的扩展名过滤去掉：原工程只列 .mid/.midi，
//      我们的仿真器要浏览任意文件，所以列全部文件 + 全部目录
//
// 保留原样的部分：面包屑用的 SplitPath、前进后退栈 g_pathHistory +
// g_pathHistoryIndex、每个目录的滚动位置 g_pathScrollPositions、
// 历史文件夹上限 20 条 + INI 持久化。

#include "file_browser.h"
#include "core/log_panel.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <windows.h>

namespace FileBrowser {

// ===== Global Variable Definitions =====

std::vector<FileEntry> g_fileList;
char g_currentPath[MAX_PATH] = {0};
char g_pathInput[MAX_PATH] = {0};
std::vector<std::string> g_pathHistory;
int g_pathHistoryIndex = -1;
int g_selectedFileIndex = -1;
bool g_pathEditMode = false;
bool g_pathEditModeJustActivated = false;
std::map<std::string, float> g_pathScrollPositions;
std::string g_lastExitedFolder;
std::string g_currentPlayingFilePath;
std::map<int, TextScrollState> g_textScrollStates;
int g_hoveredFileIndex = -1;
int g_currentPlayingIndex = -1;
std::vector<std::string> g_folderHistory;
bool g_isWindowDragging = false;
HWND g_mainWindow = NULL;

static const char* g_folderHistoryFile = "simimgui_config.ini";

// ===== UTF-8 / Wide String Utilities =====
// 与参考工程同名函数逐字一致。

std::string WideToUTF8(const std::wstring& wstr) {
    if (wstr.empty()) return std::string();
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), NULL, 0, NULL, NULL);
    std::string strTo(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &strTo[0], size_needed, NULL, NULL);
    return strTo;
}

std::wstring UTF8ToWide(const std::string& str) {
    if (str.empty()) return std::wstring();
    int size_needed = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), NULL, 0);
    std::wstring wstrTo(size_needed, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), &wstrTo[0], size_needed);
    return wstrTo;
}

int UTF8CharCount(const std::string& str) {
    int count = 0;
    for (size_t i = 0; i < str.size(); ) {
        unsigned char c = str[i];
        if      (c < 0x80) i += 1;
        else if (c < 0xE0) i += 2;
        else if (c < 0xF0) i += 3;
        else               i += 4;
        count++;
    }
    return count;
}

size_t UTF8CharOffset(const std::string& str, int charIndex) {
    size_t offset = 0;
    for (int i = 0; i < charIndex && offset < str.size(); i++) {
        unsigned char c = str[offset];
        if      (c < 0x80) offset += 1;
        else if (c < 0xE0) offset += 2;
        else if (c < 0xF0) offset += 3;
        else               offset += 4;
    }
    return offset;
}

std::string TruncateFolderName(const std::string& name, int maxLength) {
    int charCount = UTF8CharCount(name);
    if (charCount <= maxLength) return name;
    int sideLength = (maxLength - 3) / 2;
    size_t prefixEnd   = UTF8CharOffset(name, sideLength);
    size_t suffixStart = UTF8CharOffset(name, charCount - sideLength);
    return name.substr(0, prefixEnd) + "..." + name.substr(suffixStart);
}

// ===== File Browser =====

void RefreshFileList() {
    g_fileList.clear();
    g_selectedFileIndex = -1;

    if (strlen(g_currentPath) > 3) {
        FileEntry parent;
        parent.name = "..";
        parent.fullPath = "";
        parent.isDirectory = true;
        g_fileList.push_back(parent);
    }

    std::wstring wCurrentPath = UTF8ToWide(g_currentPath);
    std::wstring wSearchPath = wCurrentPath + L"\\*";
    WIN32_FIND_DATAW findData;
    HANDLE hFind = FindFirstFileW(wSearchPath.c_str(), &findData);

    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(findData.cFileName, L".") == 0 || wcscmp(findData.cFileName, L"..") == 0)
                continue;
            FileEntry entry;
            entry.name = WideToUTF8(findData.cFileName);
            std::wstring wFullPath = wCurrentPath + L"\\" + findData.cFileName;
            entry.fullPath = WideToUTF8(wFullPath);
            entry.isDirectory = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            // 与参考工程的唯一差别：不再按 .mid/.midi 过滤，目录和文件全列
            g_fileList.push_back(entry);
        } while (FindNextFileW(hFind, &findData));
        FindClose(hFind);
    }

    std::sort(g_fileList.begin(), g_fileList.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.name == "..") return true;
        if (b.name == "..") return false;
        if (a.isDirectory != b.isDirectory) return a.isDirectory;
        return a.name < b.name;
    });
}

void NavigateToPath(const char* path) {
    std::wstring wPath = UTF8ToWide(path);
    wchar_t wNormalizedPath[MAX_PATH];
    if (GetFullPathNameW(wPath.c_str(), MAX_PATH, wNormalizedPath, NULL) == 0) {
        LogPanel::Add("ERROR: Invalid path: %s", path);
        return;
    }
    DWORD attr = GetFileAttributesW(wNormalizedPath);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        LogPanel::Add("ERROR: Path does not exist: %s", path);
        return;
    }
    std::string normalizedPath = WideToUTF8(wNormalizedPath);
    strcpy(g_currentPath, normalizedPath.c_str());
    strcpy(g_pathInput,   normalizedPath.c_str());
    if (g_pathHistoryIndex < (int)g_pathHistory.size() - 1)
        g_pathHistory.erase(g_pathHistory.begin() + g_pathHistoryIndex + 1, g_pathHistory.end());
    g_pathHistory.push_back(normalizedPath);
    g_pathHistoryIndex = (int)g_pathHistory.size() - 1;
    RefreshFileList();
    LogPanel::Add("Navigated to: %s", normalizedPath.c_str());
    AddToFolderHistory(normalizedPath.c_str());
}

void NavigateBack() {
    if (g_pathHistoryIndex > 0) {
        g_pathHistoryIndex--;
        strcpy(g_currentPath, g_pathHistory[g_pathHistoryIndex].c_str());
        strcpy(g_pathInput, g_currentPath);
        RefreshFileList();
    }
}

void NavigateForward() {
    if (g_pathHistoryIndex < (int)g_pathHistory.size() - 1) {
        g_pathHistoryIndex++;
        strcpy(g_currentPath, g_pathHistory[g_pathHistoryIndex].c_str());
        strcpy(g_pathInput, g_currentPath);
        RefreshFileList();
    }
}

void NavigateToParent() {
    char parentPath[MAX_PATH];
    strcpy(parentPath, g_currentPath);
    size_t len = strlen(parentPath);
    if (len > 0 && parentPath[len - 1] == '\\') { parentPath[--len] = '\0'; }
    char* lastSlash = strrchr(parentPath, '\\');
    if (lastSlash && lastSlash != parentPath) {
        g_lastExitedFolder = std::string(lastSlash + 1);
        *lastSlash = '\0';
        NavigateToPath(parentPath);
    }
}

std::vector<std::string> SplitPath(const char* path) {
    std::vector<std::string> segments;
    std::string pathStr(path);
    if (pathStr.length() >= 2 && pathStr[1] == ':') {
        segments.push_back(pathStr.substr(0, 3));
        pathStr = pathStr.substr(3);
    }
    size_t start = 0, end = 0;
    while ((end = pathStr.find('\\', start)) != std::string::npos) {
        if (end > start) segments.push_back(pathStr.substr(start, end - start));
        start = end + 1;
    }
    if (start < pathStr.length()) segments.push_back(pathStr.substr(start));
    return segments;
}

// ===== Folder History =====
//
// 参考工程这里用 ContainsMIDIFiles(folderPath) 判断"这个目录值不值得记"。
// 我们不关心 MIDI，改成"这个目录存在就记"——浏览记录本身就是目的。

void AddToFolderHistory(const char* folderPath) {
    if (!folderPath || strlen(folderPath) == 0) return;
    for (auto it = g_folderHistory.begin(); it != g_folderHistory.end(); ++it) {
        if (*it == folderPath) { g_folderHistory.erase(it); break; }
    }
    g_folderHistory.insert(g_folderHistory.begin(), folderPath);
    if (g_folderHistory.size() > 20) g_folderHistory.pop_back();
    SaveFolderHistory();
}

void SaveFolderHistory() {
    char iniPath[MAX_PATH];
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    char* lastSlash = strrchr(exePath, '\\');
    if (lastSlash) *(lastSlash + 1) = '\0';
    snprintf(iniPath, MAX_PATH, "%s%s", exePath, g_folderHistoryFile);
    WritePrivateProfileStringA("FolderHistory", NULL, NULL, iniPath);
    for (int i = 0; i < (int)g_folderHistory.size(); i++) {
        char key[16];
        sprintf(key, "Folder%d", i);
        WritePrivateProfileStringA("FolderHistory", key, g_folderHistory[i].c_str(), iniPath);
    }
    WritePrivateProfileStringA("FolderHistory", "Count",
        std::to_string(g_folderHistory.size()).c_str(), iniPath);
}

void LoadFolderHistory() {
    char iniPath[MAX_PATH];
    char exePath[MAX_PATH];
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    char* lastSlash = strrchr(exePath, '\\');
    if (lastSlash) *(lastSlash + 1) = '\0';
    snprintf(iniPath, MAX_PATH, "%s%s", exePath, g_folderHistoryFile);
    int count = GetPrivateProfileIntA("FolderHistory", "Count", 0, iniPath);
    for (int i = 0; i < count; i++) {
        char key[16];
        char line[MAX_PATH];
        sprintf(key, "Folder%d", i);
        GetPrivateProfileStringA("FolderHistory", key, "", line, MAX_PATH, iniPath);
        if (strlen(line) > 0) {
            WIN32_FIND_DATAW findData;
            std::wstring wPath = UTF8ToWide(line);
            HANDLE findHandle = FindFirstFileW(wPath.c_str(), &findData);
            if (findHandle != INVALID_HANDLE_VALUE) {
                FindClose(findHandle);
                g_folderHistory.push_back(line);
            }
        }
    }
}

void ClearFolderHistory() {
    g_folderHistory.clear();
    SaveFolderHistory();
}

void RemoveFolderHistoryEntry(int index) {
    if (index >= 0 && index < (int)g_folderHistory.size()) {
        g_folderHistory.erase(g_folderHistory.begin() + index);
        SaveFolderHistory();
    }
}

void Initialize() {
    LoadFolderHistory();
    wchar_t wExePath[MAX_PATH];
    GetModuleFileNameW(NULL, wExePath, MAX_PATH);
    wchar_t* lastSlashW = wcsrchr(wExePath, L'\\');
    if (lastSlashW) *lastSlashW = L'\0';
    std::string exePath = WideToUTF8(wExePath);
    NavigateToPath(exePath.c_str());
}

} // namespace FileBrowser
