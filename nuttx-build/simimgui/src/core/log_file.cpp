// log_file.cpp - 追加到文件的日志

#include "log_file.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace LogFile {

namespace {

FILE       *s_f = nullptr;
char        s_path[MAX_PATH] = {0};
long        s_bytes = 0;
const long  kMaxBytes = 4 * 1024 * 1024;      /* 4 MB 就轮转一次 */
CRITICAL_SECTION s_lock;
bool        s_lockInit = false;

void ensure_lock()
{
    if (!s_lockInit) {
        InitializeCriticalSection(&s_lock);
        s_lockInit = true;
    }
}

bool open_default()
{
    char dir[MAX_PATH] = {0};
    if (!GetModuleFileNameA(nullptr, dir, MAX_PATH)) return false;

    char *slash = strrchr(dir, '\\');
    if (slash) *slash = 0;

    snprintf(s_path, sizeof(s_path), "%s\\oled_sim.log", dir);
    s_f = fopen(s_path, "ab");
    return s_f != nullptr;
}

} // namespace

void Init(const char *path)
{
    ensure_lock();
    EnterCriticalSection(&s_lock);

    if (s_f) { LeaveCriticalSection(&s_lock); return; }

    if (path && *path) {
        snprintf(s_path, sizeof(s_path), "%s", path);
        s_f = fopen(s_path, "ab");
    } else {
        open_default();
    }

    if (s_f) {
        /* 记一下起点：分析时"这一行是第几次运行"很重要 */
        fseek(s_f, 0, SEEK_END);
        s_bytes = ftell(s_f);
        fprintf(s_f, "\n===== session start  pid=%lu  =====\n",
                (unsigned long)GetCurrentProcessId());
        fflush(s_f);
    }

    LeaveCriticalSection(&s_lock);
}

void Close()
{
    ensure_lock();
    EnterCriticalSection(&s_lock);
    if (s_f) {
        fprintf(s_f, "===== session end =====\n");
        fclose(s_f);
        s_f = nullptr;
    }
    LeaveCriticalSection(&s_lock);
}

void Line(const char *fmt, ...)
{
    ensure_lock();

    char body[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);

    char line[2200];
    int n = snprintf(line, sizeof(line), "[%02d:%02d:%02d.%03d] %s\n",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);
    if (n < 0) return;

    /* 进程调试器/OutputDebugString 也能看到（VS / DbgView） */
    OutputDebugStringA(line);

    EnterCriticalSection(&s_lock);
    if (s_f) {
        fputs(line, s_f);
        fflush(s_f);                  /* 崩溃时才不会丢最后几行 */
        s_bytes += n;

        if (s_bytes >= kMaxBytes) {
            /* 轮转：保留上一轮，分析时不用在大文件里翻 */
            fclose(s_f);
            char old[MAX_PATH + 8];
            snprintf(old, sizeof(old), "%s.1", s_path);
            DeleteFileA(old);
            MoveFileA(s_path, old);
            s_f = fopen(s_path, "ab");
            if (s_f) fputs(line, s_f);
            s_bytes = s_f ? n : 0;
        }
    }
    LeaveCriticalSection(&s_lock);
}

void Raw(const char *text)
{
    if (!text) return;
    ensure_lock();

    EnterCriticalSection(&s_lock);
    if (s_f) {
        fputs(text, s_f);
        fputc('\n', s_f);
        fflush(s_f);
        s_bytes += (long)strlen(text) + 1;
    }
    LeaveCriticalSection(&s_lock);
}

bool Active() { ensure_lock(); EnterCriticalSection(&s_lock); bool v = s_f != nullptr; LeaveCriticalSection(&s_lock); return v; }const char *Path() { return s_path; }

} // namespace LogFile
