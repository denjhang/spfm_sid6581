// log_panel.cpp - 日志面板缓冲实现

#include "log_panel.h"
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
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof(line)) n = (int)sizeof(line) - 1;

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    s_log += line;
    s_log += '\n';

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

} // namespace LogPanel
