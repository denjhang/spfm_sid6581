# 仿真器：ImGui 骨架 —— 精确清单

参考工程：`E:\working\vscode-projects\YM2163-Midi\Denjhang_Music_Player_v16`
目标目录：`nuttx-build/simimgui/`

**用户定的范围（原文）：**
- 「只保留框架布局，只要这个就行了，别的功能基本上都不用」
- 「文件、浏览器左侧边栏、日志区域、历史文件、浏览器记录，这几个是必须要保留的」
- 「禁止自己自创重写，保留原有骨架和全部布局」
- 「先完整地复制代码，然后再改，杜绝自创」

---

## 1. 保留的四样东西 —— 精确到函数和行号

四处全部来自参考工程，**逐字复制，一个字不改**。

| # | 用户说的 | 源文件 | 行范围 | 函数 |
|---|---|---|---|---|
| 1 | 文件 / 浏览器左侧边栏 | `src/core/gui_renderer_impl.cpp` | 143–415 | `RenderMIDIPlayer()` 的 `File Browser` 段 |
| 2 | 浏览器日志区域 | `src/core/gui_renderer_impl.cpp` | 1064–1106 | `RenderLog()` |
| 3 | 历史文件夹 | `src/core/gui_renderer_impl.cpp` | 1221–1253 | `RenderMIDIFolderHistory()` |
| 4 | 浏览器记录（前进/后退/向上 + 滚动位置记忆） | `src/midi/midi_player.cpp` | 107–221、303–311 | `RefreshFileList` / `NavigateToPath` / `NavigateBack` / `NavigateForward` / `NavigateToParent` / `SplitPath` / `InitializeFileBrowser` |

配套必须一起搬的（同文件，同样是上层调用）：

| 源文件 | 行范围 | 内容 |
|---|---|---|
| `src/midi/midi_player.cpp` | 40–103 | `g_midiFolderHistoryFile`、`MidiPlayerState` 构造、`WideToUTF8`、`UTF8ToWide`、`UTF8CharCount`、`UTF8CharOffset`、`TruncateFolderName` |
| `src/midi/midi_player.cpp` | 225–301 | `ContainsMIDIFiles`、`AddToMIDIFolderHistory`、`SaveMIDIFolderHistory`、`LoadMIDIFolderHistory`、`ClearMIDIFolderHistory`、`RemoveMIDIFolderHistoryEntry` |
| `src/midi/midi_player.cpp` | 1–38 | 全局变量定义（`g_fileList`、`g_currentPath`、`g_pathHistory`、`g_pathHistoryIndex`、`g_selectedFileIndex`、`g_pathEditMode`、`g_pathScrollPositions`、`g_lastExitedFolder`、`g_currentPlayingFilePath`、`g_textScrollStates`、`g_hoveredFileIndex`、`g_midiFolderHistory`） |
| `src/midi/midi_player.h` | 全文 177 行 | 类型与声明，逐字复制 |

**唯一允许的改动**：`midi_player.cpp` 里 3 处 `YM2163::log_command(...)` 调用
→ 换成 `LogPanel::Add(...)`（我们自己的日志函数，签名 `(const char* fmt, ...)` 相同）。
因为 `gui_renderer_impl.cpp:143-415` 的浏览器代码本身不碰 YM2163，改这一处就够。

---

## 2. 骨架 —— 精确到行号

| 源文件 | 行范围 | 保留 | 删掉 |
|---|---|---|---|
| `src/main.cpp` | 1–41 | `#include <windows.h> <d3d11.h> <chrono>`、`g_midiUserPaused`、`g_lastActiveTab`、`g_tabSwitched` | 第 12–29 行**除** `core/gui_renderer.h`、`core/config_manager.h`、`midi/midi_player.h` 之外的 11 个 `windows/*` include |
| `src/main.cpp` | 43–167 | DPI 感知、`WNDCLASSEXW`、`CreateWindowW`、`CreateDeviceD3D`、`ShowWindow`、`ImGui::CreateContext`、`io.IniFilename`、`ConfigFlags`（Docking + Viewports）、Tab 颜色、字体（msyh→simsun→default，再 merge malgun + msgothic）、`ImGui_ImplWin32_Init`、`ImGui_ImplDX11_Init` | — |
| `src/main.cpp` | 172–192 | 只留 `MidiPlayer::InitializeFileBrowser();` | 其余 `*Window::Init()` / `SPFMManager::Init()` 共 12 行 |
| `src/main.cpp` | 194–346 | 整个主循环：`PeekMessage` / `Present(0,DXGI_PRESENT_TEST)` 遮挡 / `ResizeBuffers` / `NewFrame` / `DockSpaceHost`（NoTitleBar…）/ MenuBar 「Denjhang's Music Player」/ `DockBuilderRemoveNode`+`AddNode`+`DockWindow`+`Finish` / `DockSpace` / `Render` / `UpdatePlatformWindows` / `Present(1,0)` / `Sleep(16)` | 第 222–235 行的 12 个 `*Window::Update()`；第 306–316 行的 11 个 `*Window::Render()`；第 327 行 `YM2163Window::WantsKeyboardCapture()` |
| `src/main.cpp` | 348–375 | 清理顺序 | 11 个 `*Window::Shutdown()`、`SPFMManager::Shutdown()` |

`DockBuilderDockWindow` 只保留一个窗口名：`"OLED Simulator"`（其余 11 个删）。

| 源文件 | 行范围 | 保留 | 删掉 |
|---|---|---|---|
| `src/core/gui_renderer.cpp` | 1–17 | 头文件 | `chip_control.h`、`midi_player.h`、`sn76489_window.h`（三个都删，改 include 我们自己的 `midi_player.h`） |
| `src/core/gui_renderer.cpp` | 19–27 | DX11 全局 6 个 | — |
| `src/core/gui_renderer.cpp` | 29–46 | UI 状态全局（`g_currentOctave`、`g_keyStates`、`g_autoScroll`、`g_logDisplayBuffer`、`g_lastLogSize`、`g_logScrollToBottom`、`g_selectedInstrument`） | `g_pianoKey*` 五行（41–46） |
| `src/core/gui_renderer.cpp` | 50–52 | 三张名字表 | — |
| `src/core/gui_renderer.cpp` | 168–211 | `CreateDeviceD3D` / `CleanupDeviceD3D` | — |
| `src/core/gui_renderer.cpp` | 213–284 | `WndProc` | `WM_HOTKEY` 段（248–263）、`WM_KEYDOWN/UP` 段（265–271）、`WM_DESTROY` 里的 `SN76489Window::Shutdown()` 和 `YM2163::DisconnectHardware()`。键盘改成直接 `ImGui` 接（`io.AddKeyEvent` 由 `ImGui_ImplWin32` 完成），不需要 `HandleKeyPress`。 |
| `src/core/gui_renderer.cpp` | 292 | 删掉 `#include "gui_renderer_impl.cpp"` | — |

`src/core/gui_renderer.cpp` 第 54–166 行（键盘映射表、`SaveInstrumentConfig`、`LoadInstrumentConfigToUI`、`HandleKeyPress`、`HandleKeyRelease`）**整段删掉**。

---

## 3. 新建的最少文件

```
nuttx-build/simimgui/
├─ CMakeLists.txt                 新写（见 §5）
├─ imgui/                         原样保留（13 个文件）
└─ src/
   ├─ main.cpp                    按 §2 修剪后的副本
   ├─ core/
   │   ├─ gui_renderer.h          原样（67 行）
   │   ├─ gui_renderer.cpp        按 §2 修剪后的副本
   │   └─ log_panel.h/.cpp        **新写 30 行**：LogPanel::Add(fmt,...) 往 s_log 追加，
   │                              供 RenderLog() 和 midi_player.cpp 共用
   ├─ midi/
   │   ├─ midi_player.h           原样（177 行，但删掉 MidiFile.h 的 include 和 smf:: 三个 using）
   │   └─ midi_player.cpp         只留 §1 表格里那几段，其余全删
   ├─ panels/
   │   └─ browser_panels.cpp      **新文件**：把 §1 表里三个 Render 函数逐字粘进来
   └─ oled/                       （第 2 阶段才建）
```

`panels/browser_panels.cpp` 的头部只有三行：

```cpp
#include "core/gui_renderer.h"
#include "midi/midi_player.h"
#include "core/log_panel.h"
```

**函数体一个字不改**，连缩进、注释、`static` 局部变量都保留。
`RenderMIDIPlayer()` 改名 `RenderFileBrowserPanel()`，只改名字不改内容
（原函数上半段是 MIDI 播放控制，属于「别的功能」，不搬）。

---

## 4. 明确不要的东西

编译**不包含**这些目录里的任何 `.c/.cpp`：

- `src/windows/*`（10 个芯片窗口，含 vgm 那 8410 行）
- `src/core/vgm_sync.cpp`、`vgm_player_ui.cpp`、`modizer_viz.cpp`、`ym2612_dac.cpp`、`chip_descriptions.cpp`
- `src/core/config_manager.cpp`
- `src/midi/midi_player.cpp` 的播放部分（407 行之后）
- 参考工程的 `libvgm-modizer/`、`midifile/`、`ftdi_driver/` —— 已从 `simimgui/` 删除，不再复制

链接库只要 8 个：`d3d11 dxgi d3dcompiler dwmapi gdi32 comdlg32 ole32 uuid`

不加 `-DAUDDRV_DSOUND`，不链 `dsound winmm z iconv ftd2xx libvgm-*`。

---

## 5. CMakeLists（照抄参考工程的结构，只留能编的部分）

参考工程 `CMakeLists.txt` 的 `imgui_lib` 段（第 48–57 行）原样保留，
`APP_SOURCES` 段（第 76–122 行）换成下面 5 个：

```cmake
set(APP_SOURCES
    src/main.cpp
    src/app_icon.rc
    src/core/gui_renderer.cpp
    src/core/log_panel.cpp
    src/midi/midi_player.cpp
    src/panels/browser_panels.cpp
)
```

`COMMON_INCLUDES` 只留 `src`、`src/core`、`src/midi`、`src/panels`、`imgui`。
`target_link_libraries` 只留 8 个系统库，删掉 `midifile_lib`、`scope_core_lib`、
`whole-archive`、`libftd2xx.a`、4 个 `libvgm-*.a`。

---

## 6. 验收

1. `cmake --build build -j8` 通过，exe 小于 3 MB（参考工程是十几 MB 起）。
2. 窗口起来，顶部菜单栏有「Denjhang's Music Player」。
3. 左侧文件浏览器：面包屑、`[DIR]`/`[UP]`、滚轮、长文件名自动滚动、选中高亮。
4. `<` `>` `^` 三个按钮能用，切目录回来滚动位置记得住。
5. 日志区可折叠、Auto-scroll、Clear、只读多行文本。
6. 历史文件夹列表能点、能右键 Remove、能 Clear All。
