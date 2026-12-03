// panel_replay.h - .bin（板上 WTRACE 原始事务流）载入 + 回放
//
// 对应 simh5/index.html 的「载入」一节，逐项对齐：
//
//   h5                              →  这里
//   ---------------------------------------------------------------
//   addFiles() 多个 .bin 进列表      →  Add(path)
//   state.files / rebuildFileList()  →  Count() / NameAt() / SizeAt()
//   selectFile(i)                    →  Select(i) / Selected()
//   step(-1) / step(1)               →  Step(d)
//   play() + fps 定时器              →  SetPlaying() / Tick(dt)
//   bDemo → demoBuf()                →  AddDemo()
//
// 注意 h5 里每个文件是独立 `new Panel()` + `feed(bytes)`，所以列表里
// 每一份都保留**自己的**解析结果，来回切换不用重新喂。这里同样如此：
// 每个 entry 存自己的 pm_t（9 KB 一份，24 个文件也就 220 KB）。

#ifndef PANEL_REPLAY_H
#define PANEL_REPLAY_H

#include <string>

namespace PanelReplay {

// ===== 载入列表（对应 h5 的 state.files）=====

// 追加一个 .bin 文件并选中它。已存在同路径则只切换过去。
bool Add(const char *path, std::string *err);

// 生成 h5 的 DEMO.BIN（25 条初始化 + 16 页竖纹图案）并选中
void AddDemo();

int  Count();
const char *NameAt(int i);
unsigned    SizeAt(int i);

int  Selected();
void Select(int i);

// 前后翻（自动绕回，和 h5 的 step() 一样）
void Step(int d);

// ===== 播放（对应 h5 的 play() + fps）=====

void SetPlaying(bool playing);
bool IsPlaying();
void SetFps(int fps);
int  Fps();

// 每帧调一次（dt 秒）。按 fps 到点就 Step(+1)。
void Tick(double dt);

// ===== 当前选中的那一份 =====

bool IsLoaded();
void Unload();           // 清空整个列表并回到 live

int  Pixel(int x, int y);

void SetRotation(int rot);   // 0 / 90 / 180 / 270
int  Rotation();

const char *StatusLine();

// ===== 面板寄存器状态（对应 h5 renderStat）=====

struct PanelStat {
    int on;
    int contrast;
    int addrMode;
    int page;
    int col;
    int startLine;
    int segRemap;
    int comRemap;
    int inverse;
    int entireOn;
    int mux;
    int offset;
    int chargePump;
    unsigned segs;
    unsigned dataBytes;
    unsigned cmdBytes;
    int litPixels;
};

void GetStat(PanelStat *out);

// ===== 命令流（对应 h5 renderCmds）=====

int TraceCount();
void TraceAt(int i, int *isCmd, int *page, int *col, int *n,
             const unsigned char **bytes);

// ===== 对拍（对应 h5 diffCurrent）=====

int  LoadReference(const char *path, std::string *err);
void ClearReference();
bool HasReference();
const char *ReferenceName();

int Diff(int *total, int *outside, int marks[][2], int cap);

} // namespace PanelReplay

#endif
