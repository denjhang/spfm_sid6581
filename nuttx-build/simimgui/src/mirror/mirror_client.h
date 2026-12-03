// mirror_client.h - 实时镜像：从串口读板上发来的帧包
//
// 三条数据来源，优先级从高到低：
//
//   1. MIRROR —— 串口实时流（板上 mirror_stream.c 每帧发 2058 字节）
//      需要板上有这个模块（要烧一次固件，见 docs/实时镜像协议.md）
//
//   2. REPLAY —— .bin 事务流回放（已实现，不需要板子）
//
//   3. LIVE   —— PC 上跑同一份 oled_ui.c（已实现，不需要板子）
//
// PC 端只做两件事：把字节流切成 2058 字节的包、校验 CRC。
// 像素换算复用 panel_model.c 的 pm_pixel —— 和 replay 完全同一条路径。

#ifndef MIRROR_CLIENT_H
#define MIRROR_CLIENT_H

#include <string>

namespace MirrorClient {

// 打开串口。port 形如 "COM6"，baud 常用 921600（或 115200，5.6 帧/s）。
bool Open(const char *port, int baud, std::string *err);
void Close();
bool IsOpen();

const char *PortName();
int Baud();

// 每帧调一次：把串口缓冲里现有的字节全部读掉并解析。
// 返回这一帧收到的好包数（0 = 没有新帧）。
int Poll();

// ===== 统计 =====
unsigned Frames();       // 好包总数
unsigned BadPackets();   // CRC/魔数不对的次数
unsigned Drops();        // seq 跳号的次数（丢包）

// 最后一次好包的信息
bool HaveFrame();
int  Pixel(int x, int y);     // 逻辑坐标，含 rot 反变换
int  Rotation();
int  DisplayOn();
const char *StatusLine();

// 回到"没有任何镜像数据"的状态
void Reset();

} // namespace MirrorClient

#endif
