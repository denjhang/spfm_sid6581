// crash_handler.cpp - 未处理异常时落一份可读的证据
//
// 为什么需要：模拟器点一下按钮就整个进程消失，Windows 只给一个
// "已停止工作"对话框，没有任何线索。这个文件在进程里装一个
// SetUnhandledExceptionFilter，出事时把
//
//   crash_report.txt   异常码、出错地址、所在模块+偏移、最近的面板操作
//   crash.dmp          完整 minidump（可以用 Visual Studio / windbg 打开）
//
// 写到 exe 同目录。故意的：用户拿到的是文件，不是"再点一次看看"。
#include "crash_handler.h"

#include <windows.h>
#include <dbghelp.h>

#include <cstdio>
#include <cstring>

#include "core/log_panel.h"

#pragma comment(lib, "dbghelp.lib")

namespace {

char s_lastAction[512] = "(none)";

LONG WINAPI Filter(EXCEPTION_POINTERS *ep)
{
    char dir[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, dir, MAX_PATH);
    char *slash = strrchr(dir, '\\');
    if (slash) *slash = 0;

    char txtPath[MAX_PATH];
    char dmpPath[MAX_PATH];
    _snprintf(txtPath, sizeof(txtPath), "%s\\crash_report.txt", dir);
    _snprintf(dmpPath, sizeof(dmpPath), "%s\\crash.dmp", dir);

    DWORD code = ep->ExceptionRecord->ExceptionCode;
    void *addr = ep->ExceptionRecord->ExceptionAddress;

    /* 出错地址落在哪个模块里 —— 光有地址没用，得知道是 exe 还是系统 dll */
    HMODULE mod = nullptr;
    char modName[64] = "?";
    unsigned long modOff = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &mod) && mod) {
        char full[MAX_PATH];
        GetModuleFileNameA(mod, full, MAX_PATH);
        const char *b = strrchr(full, '\\');
        _snprintf(modName, sizeof(modName), "%s", b ? b + 1 : full);
        modOff = (unsigned long)((const char *)addr - (const char *)mod);
    }

    FILE *f = fopen(txtPath, "wb");
    if (f) {
        fprintf(f, "code   = 0x%08lX\n", (unsigned long)code);
        fprintf(f, "addr   = %p\n", addr);
        fprintf(f, "module = %s+0x%lX\n", modName, modOff);
        fprintf(f, "action = %s\n", s_lastAction);
        if (code == EXCEPTION_ACCESS_VIOLATION &&
            ep->ExceptionRecord->NumberParameters >= 2) {
            fprintf(f, "av     = %s address 0x%p\n",
                    ep->ExceptionRecord->ExceptionInformation[0]
                        ? "WRITE to" : "READ from",
                    (void *)ep->ExceptionRecord->ExceptionInformation[1]);
        }
        fprintf(f, "\n--- log tail ---\n%s\n", LogPanel::DumpTail(8192).c_str());
        fclose(f);
    }

    HANDLE hf = CreateFileA(dmpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei;
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hf,
                          MiniDumpNormal, &mei, nullptr, nullptr);
        CloseHandle(hf);
    }

    /* 不要弹对话框：autopilot 无人值守跑的时候，进程应该直接死，让脚本
     * 看到退出码然后去读 crash_report.txt。 */
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

void CrashHandler::Install()
{
    SetUnhandledExceptionFilter(Filter);
}

void CrashHandler::Note(const char *what)
{
    _snprintf(s_lastAction, sizeof(s_lastAction), "%s", what ? what : "(null)");
}
