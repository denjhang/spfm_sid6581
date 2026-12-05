/* intrprobe.c - 验证中断 IN 上行是否真的在流。
 *
 * 新固件把投屏数据从 EP0 (HidD_GetInputReport) 搬到了**中断 IN**。
 * 这个工具只做一件事：用 overlapped ReadFile 读，数每秒多少份、
 * 帧头是不是 'M','R'、frame_seq 有没有在走。
 *
 * 用法: intrprobe <秒>
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define VID 0x2E8A
#define PID 0x1090

static HANDLE open_dev(DWORD flags)
{
    GUID g; HidD_GetHidGuid(&g);
    HDEVINFO di = SetupDiGetClassDevsA(&g, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    SP_DEVICE_INTERFACE_DATA it; it.cbSize = sizeof it;
    HANDLE found = INVALID_HANDLE_VALUE;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &it); i++) {
        DWORD r = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &it, NULL, 0, &r, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A d =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(r);
        if (!d) continue;
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &it, d, r, NULL, NULL)) {
            free(d); continue;
        }
        HANDLE t = CreateFileA(d->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, flags, NULL);
        free(d);
        if (t == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a; a.Size = sizeof a;
        if (HidD_GetAttributes(t, &a) && a.VendorID == VID && a.ProductID == PID) {
            found = t; break;
        }
        CloseHandle(t);
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 10;

    setvbuf(stdout, NULL, _IONBF, 0);

    HANDLE h = open_dev(FILE_FLAG_OVERLAPPED);
    if (h == INVALID_HANDLE_VALUE) { printf("no device\n"); return 1; }

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);

    printf("=== intrprobe %ds (overlapped ReadFile, 中断 IN) ===\n", total_s);

    DWORD t0 = GetTickCount();
    long reports = 0, chunks = 0, empty = 0, errs = 0;
    int lastSeq = -1, got = 0;
    long frames = 0;
    DWORD lastPrint = t0;
    DWORD maxWait = 0;

    while ((int)((GetTickCount() - t0) / 1000) < total_s) {
        unsigned char b[65];
        OVERLAPPED ov;
        DWORD n = 0;
        DWORD w0 = GetTickCount();

        memset(&ov, 0, sizeof ov);
        ov.hEvent = ev;
        ResetEvent(ev);
        memset(b, 0, sizeof b);

        BOOL ok = ReadFile(h, b, 65, &n, &ov);
        if (!ok) {
            DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) {
                errs++;
                printf("ReadFile err %lu\n", (unsigned long)e);
                Sleep(50);
                continue;
            }
            DWORD w = WaitForSingleObject(ev, 1000);
            if (w != WAIT_OBJECT_0) {
                CancelIo(h);
                WaitForSingleObject(ev, 500);
                empty++;
                continue;
            }
            if (!GetOverlappedResult(h, &ov, &n, FALSE)) { errs++; continue; }
        }

        DWORD dt = GetTickCount() - w0;
        if (dt > maxWait) maxWait = dt;

        if (n == 0) { empty++; continue; }
        reports++;

        /* ReadFile 给的是含 report id 的 65 字节，数据从 b[1] 开始，
         * 所以 payload 的 20..21 落在 b[21..22]。 */
        if (b[21] == 'M' && b[22] == 'R') {
            chunks++;
            int seq = b[23], tot = b[25];
            if (seq != lastSeq) { lastSeq = seq; got = 0; }
            if (++got == tot) { frames++; got = 0; }
        }

        if (GetTickCount() - lastPrint >= 1000) {
            lastPrint = GetTickCount();
            printf("  %5.1fs  reports=%ld  chunks=%ld  frames=%ld  empty=%ld  maxWait=%lums\n",
                   (GetTickCount() - t0) / 1000.0, reports, chunks, frames,
                   empty, (unsigned long)maxWait);
        }
    }

    DWORD lived = GetTickCount() - t0;
    printf("\n=== RESULT ===\n");
    printf("  活了      %lu ms\n", (unsigned long)lived);
    printf("  报告      %ld  (%.0f/s)\n", reports, reports * 1000.0 / lived);
    printf("  chunk     %ld\n", chunks);
    printf("  帧        %ld\n", frames);
    printf("  空等      %ld\n", empty);
    printf("  错误      %ld\n", errs);
    printf("  最长等待  %lu ms\n", (unsigned long)maxWait);
    printf("  判定      %s\n",
           reports > 0 && frames > 0 ? "PASS (中断 IN 在流)"
                                     : "FAIL (没有数据)");

    CloseHandle(ev);
    CloseHandle(h);
    return reports > 0 ? 0 : 2;
}
