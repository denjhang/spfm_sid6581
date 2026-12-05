// log_panel.cpp - 日志面板缓冲实现
//
// **每一行同时追加到 oled_sim.log。** 用户报的现象（按键卡、长按看不到
// 动画条、USB 断联）都发生在一次具体操作里，内存日志一关进程就没了，
// 事后没法分析。文件日志才是底账，见 core/log_file.h。

#include "log_panel.h"
#include "log_file.h"
#include "oled/host_conmon.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <windows.h>

namespace LogPanel {

static std::string s_log;
static const size_t kMaxBytes = 32768;

void Add(const char* fmt, ...)
{
    if (!fmt) return;

    SYSTEMTIME st;
    GetLocalTime(&st);

    char line[2048];
    /* 毫秒是必须的：按键相关的现象都在几十到几百毫秒量级。 */
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] ",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof(line)) n = (int)sizeof(line) - 1;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    s_log += line;
    s_log += '\n';

    /* 文件底账：这一行本身已经带毫秒时间戳，用 Raw 直接落，
     * 不要再套一层（否则变成 "[..] [..] 正文"）。 */
    LogFile::Raw(line);

    // 镜像一份给 Console 页（板上 /dev/conmon 那条 read 路径）
    host_conmon_write(line, (int)strlen(line));
    host_conmon_write("\n", 1);

    // 超限时从头部按行裁掉
    if (s_log.size() > kMaxBytes) {
        size_t cut = s_log.size() - kMaxBytes;
        size_t nl = s_log.find('\n', cut);
        s_log.erase(0, (nl == std::string::npos) ? cut : nl + 1);
    }
}

const std::string& Get() { return s_log; }

void Clear() { s_log.clear(); }

std::string DumpTail(size_t maxBytes)
{
    if (s_log.size() <= maxBytes) return s_log;

    size_t cut = s_log.size() - maxBytes;
    size_t nl  = s_log.find('\n', cut);
    if (nl == std::string::npos) return s_log.substr(cut);
    return s_log.substr(nl + 1);
}

} // namespace LogPanel
