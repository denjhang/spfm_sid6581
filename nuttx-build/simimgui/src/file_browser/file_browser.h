// file_browser.h - 文件浏览器 / 浏览记录 / 历史文件夹
//
// 代码来自参考工程 src/midi/midi_player.h + .cpp 的**非播放部分**，
// 逐字复制；命名改成这个项目该有的名字（原工程是 MIDI 播放器，
// 我们这里只做 SH1107 屏幕仿真，没有 MIDI 也没有播放器）：
//
//   MidiPlayer 命名空间  →  FileBrowser
//   g_fileList            →  g_fileList         （不变，是浏览器自己的东西）
//   g_midiFolderHistory   →  g_folderHistory    （不叫 MIDI，任何目录都能记）
//
// 删掉的（参考工程里的 MIDI 播放部分，本项目不需要）：
//   MidiFile/MidiEvent/MidiEventList 三个 smf:: using（要 midifile 库）
//   MidiPlayerState（含 MidiFile 成员）与 g_midiPlayer
//   LoadMIDIFile / PlayMIDI / PauseMIDI / StopMIDI / UpdateMIDIPlayback /
//   RebuildActiveNotesAfterSeek / GetNextMIDIFileIndex / PlayNextMIDI /
//   PlayPreviousMIDI / FindFirstNoteEvent / GetMIDITotalDuration / FormatTime
//   RegisterGlobalMediaKeys / UnregisterGlobalMediaKeys、HK_/TIMER_ 宏
//
// 判定过滤器也改了：参考工程 RefreshFileList 只显示 .mid/.midi，
// 我们的仿真器要浏览的是**任意文件**（.sidvgm / .elf / .bin 等），
// 所以扩展名过滤整段去掉，只列目录 + 全部文件。

#ifndef FILE_BROWSER_H
#define FILE_BROWSER_H

#include <string>
#include <vector>
#include <map>
#include <chrono>
#include <windows.h>

namespace FileBrowser {

// ===== Types =====
struct FileEntry {
    std::string name;
    std::string fullPath;
    bool isDirectory;
};

struct TextScrollState {
    float scrollOffset;
    float scrollDirection;
    float pauseTimer;
    std::chrono::steady_clock::time_point lastUpdateTime;
};

// ===== 每个面板一份浏览器状态（参考工程里每个 tab 各持一份）=====
struct BrowserState {
    std::vector<FileEntry> fileList;
    char currentPath[MAX_PATH];
    char pathInput[MAX_PATH];
    std::vector<std::string> pathHistory;  // back/forward nav stack
    int pathHistoryIndex;
    int selectedFileIndex;
    bool pathEditMode;
    bool pathEditModeJustActivated;
    std::map<std::string, float> pathScrollPositions;
    std::string lastExitedFolder;
    std::string currentPlayingFilePath;
    std::map<int, TextScrollState> textScrollStates;
    int hoveredFileIndex;
    int currentPlayingIndex;
    std::vector<std::string> folderHistory;  // recent folders dropdown
    const char* historyFile;                 // persistence filename
    bool initialized;

    BrowserState()
        : pathHistoryIndex(-1), selectedFileIndex(-1),
          pathEditMode(false), pathEditModeJustActivated(false),
          hoveredFileIndex(-1), currentPlayingIndex(-1),
          historyFile(nullptr), initialized(false)
    {
        currentPath[0] = 0;
        pathInput[0] = 0;
    }
};

// ===== Global State =====
extern std::vector<FileEntry> g_fileList;
extern char g_currentPath[MAX_PATH];
extern char g_pathInput[MAX_PATH];
extern std::vector<std::string> g_pathHistory;
extern int g_pathHistoryIndex;
extern int g_selectedFileIndex;
extern bool g_pathEditMode;
extern bool g_pathEditModeJustActivated;
extern std::map<std::string, float> g_pathScrollPositions;
extern std::string g_lastExitedFolder;
extern std::string g_currentPlayingFilePath;
extern std::map<int, TextScrollState> g_textScrollStates;
extern int g_hoveredFileIndex;
extern int g_currentPlayingIndex;
extern std::vector<std::string> g_folderHistory;
extern bool g_isWindowDragging;
extern HWND g_mainWindow;

// ===== Utility Functions =====
std::string WideToUTF8(const std::wstring& wstr);
std::wstring UTF8ToWide(const std::string& str);
int UTF8CharCount(const std::string& str);
size_t UTF8CharOffset(const std::string& str, int charIndex);
std::string TruncateFolderName(const std::string& name, int maxLength = 20);

// ===== File Browser =====
void RefreshFileList();
void NavigateToPath(const char* path);
void NavigateBack();
void NavigateForward();
void NavigateToParent();
std::vector<std::string> SplitPath(const char* path);
void Initialize();

// ===== Folder History =====
void AddToFolderHistory(const char* folderPath);
void SaveFolderHistory();
void LoadFolderHistory();
void ClearFolderHistory();
void RemoveFolderHistoryEntry(int index);

} // namespace FileBrowser

#endif // FILE_BROWSER_H
