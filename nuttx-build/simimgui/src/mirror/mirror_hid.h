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

// 每帧调一次：**现在是个空动作**。
//
// 收帧早就搬到内部线程了。之所以留着这个函数，是因为主循环的调用点
// （MirrorHid::Poll()）是骨架的一部分，删掉会让下面的 Tick 逻辑和
// 参考工程对不上；而且以后若要加"暂停收帧"也是挂这里。
int Poll(int getsPerFrame = 0);

// 调大这个值可以让一帧更快收齐，但会挤占命令通道。
void SetGetsPerPoll(int n);
int  GetsPerPoll();

// ===== 统计 =====
unsigned Frames();       // 收齐的帧数
unsigned Chunks();       // 收到的 chunk 数
unsigned BadChunks();    // 魔数不对 / 序号不对
unsigned Incomplete();   // 因为半帧被丢弃的次数
unsigned Fails();        // GET_REPORT 失败次数
unsigned Timeouts();     // 失败里有多少是设备超时（没应答）

// 设备是否已经彻底不应答（连续 3 轮一个报告都没拿到）。
//
// 采集线程会**自己**做一次 USB 端口复位来恢复（这是实测唯一有效的
// 软件手段），所以 Wedged() 为真通常只持续几秒。真正救不回来时
// 采集线程才停手，那时界面必须把话说清楚。
bool Wedged();

// 正在做端口复位（界面显示"正在恢复…"）。
bool Recovering();

// 已经自动恢复过多少次（0 = 从没卡过）。
unsigned Recoveries();

// 看门狗踢过采集线程多少次。设备楔死时卡住的往往是 SET_REPORT
// （写永不返回），采集线程自己数不到失败轮数；看门狗负责把它踢出来。
unsigned WatchdogKicks();

// 上一次 Close() 阻塞了多久（毫秒）。自检用它判"断开投屏会不会冻住 UI"。
unsigned long LastCloseMs();
const char *LastCloseDetail();   // 分阶段耗时（置标志 / 打断 I/O / 拿锁）

bool HaveFrame();
int  Pixel(int x, int y);

// ===== 遥控按键（主机 → 板上）=====
//
// 走同一个控制端点的 SET_REPORT（CMD_UI_KEY 0x38）。板子那边只知道
// "把事件推进共享内存按键环"，oled_ui 主循环抽出来投 lm_ui_post ——
// 和本地编码器同一个入口，所以遥控不是第二套 UI 逻辑。
//
// key  0 PREV / 1 NEXT / 2 OK / 3 BACK
// kind 0 PRESS / 1 LONG
//
// 返回 false = 没连上或写失败。设备卡住时 WriteFile 也会超时，
// 所以调用点不要在这个返回值上做重试循环。
bool SendKey(int key, int kind = 0);
unsigned KeysSent();

// **SW 电平**（不是事件）：1 = 按住，0 = 松开。
//
// 板上 LUMEN 的 SW 是**有状态**的 —— 底部那条进度条读电平，
// OK / BACK / 回主页三档也全部由它自己按按住时长判。所以遥控必须发
// 电平，不能发"按下/松开两个事件"：
//
//   以前 SendKey(OK/BACK) 是主机按 400/1200 ms 阈值猜出来的，
//   板上根本没有"正在按住"这个状态 ⇒ 进度条永远不出现、
//   三档判定也不稳（用户实测："长按看不见动画条、按键特别不稳定"）。
//
// 现在 SW 走这一条：按下发 1，松开发 0，其余全交给板上的 lm_input。
bool SendSw(int level);
unsigned SwSent();

// 一次性拷走整帧（2048 字节页格式）。ImGui 逐像素调 Pixel() 等于每帧
// 抢 16384 次锁，改成先拷一份再画。返回 false = 还没有帧。
bool Snapshot(unsigned char *out2048);
const char *StatusLine();

void Reset();

} // namespace MirrorHid

#endif
