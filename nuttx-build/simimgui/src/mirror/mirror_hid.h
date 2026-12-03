// mirror_hid.h - HID 上行投屏（PC 端）
//
// 和 mirror_client（串口 CDC 那套）**接口一样**，所以上层面板不用改：
//
//   MirrorClient::Open("COM6", baud)     ← 串口
//   MirrorHid::Open()                    ← HID（自动找 VID/PID）
//
// 为什么保留两条路：板子上的枚举情况要实测才知道。
// HID 已经枚举好了（VID 2E8A / PID 1090 / MI_02），串口那条要开第二路 CDC。
//
// 取数方式和 RPFM 命令通道共用同一个 GET_REPORT：
//   HidD_GetInputReport(64 字节) → 前 20 字节是 RPFM 状态，20..63 是投屏 chunk
// 所以**不能和 rpfm_fs / rpfm_sid 同时高频轮询**同一个设备：
// 两边都在花 GET_REPORT 的配额。实测 2989 次/s 的情况下，
// 54 次凑一帧 = 55 屏/s，留给命令通道的余量还是很足。

#ifndef MIRROR_HID_H
#define MIRROR_HID_H

#include <string>

namespace MirrorHid {

// 自动找 VID 2E8A / PID 1090 的 HID collection 并打开
bool Open(std::string *err);
void Close();
bool IsOpen();

// 每帧调一次：发 n 次 GET_REPORT（默认 8 次，够 1/7 帧），把 chunk 拼起来。
// 返回这一拍**收齐**的完整帧数（0 = 还没收齐）。
int Poll(int getsPerFrame = 8);

// 调大这个值可以让一帧更快收齐，但会挤占命令通道。
void SetGetsPerPoll(int n);
int  GetsPerPoll();

// ===== 统计 =====
unsigned Frames();       // 收齐的帧数
unsigned Chunks();       // 收到的 chunk 数
unsigned BadChunks();    // 魔数不对 / 序号不对
unsigned Incomplete();   // 因为半帧被丢弃的次数

bool HaveFrame();
int  Pixel(int x, int y);
const char *StatusLine();

void Reset();

} // namespace MirrorHid

#endif
