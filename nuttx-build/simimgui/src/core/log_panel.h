// log_panel.h - 日志面板共用的文本缓冲
//
// 参考工程里日志是 YM2163::log_command() 写的（chip_control.cpp），
// 我们要把芯片层整个拿掉，所以留这一个最小替身：同样的可变参数签名，
// 写到同一个 s_log 缓冲，由 RenderLog() 读。

#ifndef LOG_PANEL_H
#define LOG_PANEL_H

#include <string>

namespace LogPanel {

// 追加一行（自动加时间戳和换行），超过 32 KB 时从头部裁掉
void Add(const char* fmt, ...);

// RenderLog() 用
const std::string& Get();
void Clear();

// 崩溃报告用：只要最后 maxBytes 字节（从整行处切），不需要格式化。
std::string DumpTail(size_t maxBytes);

} // namespace LogPanel

#endif // LOG_PANEL_H
