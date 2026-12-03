// panel_replay.h - 把 .bin 文件（板上录的 WTRACE 原始事务流）回放进面板模型
//
// 这是 simh5 里「载入 WTRACE*.BIN」那条路径的 PC 版：
//   1. 读文件
//   2. pm_feed 逐段解析（[len][bytes]，0x40 开头是 GRAM 数据，否则是命令）
//   3. 面板模型自己维护 page/col/起始行/段重映射
//
// **旋转角是必须的**：WTRACE 录的是**面板**坐标下的事务流，而 WSHOT 存的是
// **逻辑**帧（永远是正的）。WALKLOG 里那段 rot0/90/180/270 的走查证明了两者
// 的关系 —— 实测 24 对 trace/shot，只要把旋转角带上，全部 0 差异：
//   WTRACE14 → rot 90、WTRACE16 → rot 180、WTRACE18 → rot 270，其余全是 0。
// 所以回放时要用和录制时相同的角度做一次反变换，屏幕上才是"当时人看到的画面"。

#ifndef PANEL_REPLAY_H
#define PANEL_REPLAY_H

#include <string>

namespace PanelReplay {

// 载入 .bin 并回放。成功返回 true，失败时 err 里带原因。
bool Load(const char *path, std::string *err);

// 卸载（回到 live 模式）
void Unload();

bool IsLoaded();

// 逻辑像素（0/1）。录制时的旋转角由 SetRotation 指定。
int Pixel(int x, int y);

void SetRotation(int rot);   // 0 / 90 / 180 / 270
int  Rotation();

// 状态文字（段数 / 数据字节 / 命令字节）
const char *StatusLine();

// 文件名
const char *FileName();

} // namespace PanelReplay

#endif
