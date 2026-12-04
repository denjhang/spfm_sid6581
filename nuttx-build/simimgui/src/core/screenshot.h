// screenshot.h - 把**窗口实际画面**存成 PNG
//
// ## 为什么不用外部截图
//
// 这台机器上 GetDC/CopyFromScreen 抓 DX11 窗口只有白纸（合成器拿不到
// swapchain 的内容），PrintWindow 也一样 —— 两次都试过，出来一片纯白。
// 所以"GUI 到底长什么样"没法从外面拍，只能在进程里从后台缓冲回读。
// 顺便这条路不依赖窗口是否在最前、是否被遮挡，自检全自动也能出图。
//
// ## 怎么用（两步，不能合成一步）
//
//   Screenshot::Request("step_03.png");   // 任何地方、任何时候都能调
//   ...主循环里在 RenderDrawData 之后、Present 之前：
//   Screenshot::Service();                // 真正回读 + 落盘
//
// 为什么要拆开：内容只有在 Present **之前**才是确定的（Present 之后
// DXGI 翻转，旧后台缓冲的内容不再有保证）。而请求的人（自检）不知道
// 渲染进度，所以只能"登记请求"，由主循环在正确的那一拍执行。

#ifndef SCREENSHOT_H
#define SCREENSHOT_H

namespace Screenshot {

// 由 main.cpp 装上来（它才知道 D3D 设备）。返回 true 表示写成功。
typedef bool (*ShotFn)(const char *path);
void SetHook(ShotFn fn);
bool Ready();

// 登记一次截图请求。已经在等一张时不覆盖（先到先得），返回 false。
bool Request(const char *path);

// 主循环调：有请求就回读当前后台缓冲并写 PNG。
bool Service();

unsigned Count();     // 成功写出多少张
unsigned Dropped();   // 请求之后没写成功（设备丢了之类）

} // namespace Screenshot

#endif
