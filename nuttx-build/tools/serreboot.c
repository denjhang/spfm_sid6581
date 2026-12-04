/* serreboot.c - 只做一件事：open/close 一次把 DTR 掉下来（放 NSH 出来），
 * 再 open 一次纯 WriteFile 发 "reboot\r"。全程不发任何控制请求。
 *
 * 为什么不能用 pyserial / .NET SerialPort：它们 open() 里会做
 * SetCommState / EscapeCommFunction 之类的控制请求，设备 USB 栈一卡就
 * 永久阻塞（进程 CPU=0）。e2e.c 里已经踩过这个坑，这里照抄那段写法。
 *
 * 用法: serreboot [COMx]      默认 COM7
 */
#include <windows.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    char port[64];
    if (argc > 1) snprintf(port, sizeof(port), "\\\\.\\%s", argv[1]);
    else          snprintf(port, sizeof(port), "\\\\.\\COM7");

    printf("port: %s\n", port);

    HANDLE h = CreateFileA(port, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("open#1 failed err=%lu\n", GetLastError());
        return 1;
    }
    printf("open#1 ok, closing (DTR drop -> hangup)\n");
    CloseHandle(h);
    Sleep(600);

    h = CreateFileA(port, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                    OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("open#2 failed err=%lu\n", GetLastError());
        return 1;
    }
    printf("open#2 ok\n");

    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);

    const char *first = "\r";
    DWORD wr = 0;
    WriteFile(h, first, 1, &wr, &ov);
    WaitForSingleObject(ov.hEvent, 1000);

    ResetEvent(ov.hEvent);
    const char *cmd = "reboot\r";
    wr = 0;
    if (!WriteFile(h, cmd, (DWORD)strlen(cmd), &wr, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) {
            printf("write failed err=%lu\n", GetLastError());
        }
    }
    WaitForSingleObject(ov.hEvent, 1500);
    printf("sent reboot\n");

    /* 读一会儿，看看 NSH 有没有回声 */
    char buf[512];
    for (int i = 0; i < 6; i++) {
        ResetEvent(ov.hEvent);
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof(buf), &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        if (WaitForSingleObject(ov.hEvent, 400) == WAIT_OBJECT_0) {
            DWORD n = 0;
            GetOverlappedResult(h, &ov, &n, FALSE);
            if (n) {
                fwrite(buf, 1, n, stdout);
                fflush(stdout);
            }
        }
    }

    CloseHandle(ov.hEvent);
    CloseHandle(h);
    printf("\n[serreboot done]\n");
    return 0;
}
