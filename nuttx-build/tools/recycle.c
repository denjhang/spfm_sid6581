/* recycle.c - 验证"~30 秒/三万字楔死"到底是设备侧还是主机侧句柄的问题。
 *
 * 每 N 秒关掉 HID 句柄再重新打开，然后接着拉。如果重新打开之后就恢复，
 * 那楔死是**主机侧**（句柄/内核队列）的，不是板子；如果打开新句柄也没用，
 * 才是设备侧。
 *
 * 用法: recycle <总秒数> <每N秒重开> [间隔ms]
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static HANDLE hopen(void)
{
    GUID g; HidD_GetHidGuid(&g);
    HDEVINFO di = SetupDiGetClassDevsA(&g, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA it; it.cbSize = sizeof it;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &it); i++) {
        DWORD r = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &it, NULL, 0, &r, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A d = malloc(r);
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &it, d, r, NULL, NULL)) { free(d); continue; }
        HANDLE t = CreateFileA(d->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, 0, NULL);
        free(d);
        if (t == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a; a.Size = sizeof a;
        if (HidD_GetAttributes(t, &a) && a.VendorID == 0x2E8A && a.ProductID == 0x1090) {
            SetupDiDestroyDeviceInfoList(di);
            return t;
        }
        CloseHandle(t);
    }
    SetupDiDestroyDeviceInfoList(di);
    return INVALID_HANDLE_VALUE;
}

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 120;
    int reopen_s = argc > 2 ? atoi(argv[2]) : 20;
    int gap_ms = argc > 3 ? atoi(argv[3]) : 2;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    HANDLE h = hopen();
    if (h == INVALID_HANDLE_VALUE) { puts("no dev at start"); return 1; }

    unsigned char q[65];
    long gets = 0, chunks = 0, fails = 0, reopens = 0;
    DWORD t0 = GetTickCount();
    DWORD lastOpen = t0;

    for (;;) {
        DWORD el = GetTickCount() - t0;
        if ((int)(el / 1000) >= total_s) break;

        if (reopen_s > 0 && (int)((GetTickCount() - lastOpen) / 1000) >= reopen_s) {
            CloseHandle(h);
            Sleep(150);
            h = hopen();
            reopens++;
            lastOpen = GetTickCount();
            printf("[%5lu ms] reopen #%ld -> %s\n", (unsigned long)el, reopens,
                   h == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
            if (h == INVALID_HANDLE_VALUE) { puts("device gone"); return 1; }
        }

        memset(q, 0, 65);
        if (!HidD_GetInputReport(h, q, 65)) {
            fails++;
            printf("[%5lu ms] get failed #%ld (gets so far %ld)\n",
                   (unsigned long)el, fails, gets);
            /* 失败时也试试重开，看是不是句柄层面的 */
            CloseHandle(h);
            Sleep(300);
            h = hopen();
            reopens++;
            lastOpen = GetTickCount();
            printf("          reopen -> %s\n",
                   h == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
            if (h == INVALID_HANDLE_VALUE) return 1;
            continue;
        }

        gets++;
        if (q[21] == 'M' && q[22] == 'R') chunks++;
        if (fails > 50) break;
        Sleep(gap_ms);
    }

    printf("\nRESULT: %ld gets, %ld chunks, %ld fails, %ld reopens in %lu ms\n",
           gets, chunks, fails, reopens, (unsigned long)(GetTickCount() - t0));
    if (fails == 0) puts("SURVIVED");
    CloseHandle(h);
    timeEndPeriod(1);
    return fails ? 1 : 0;
}
