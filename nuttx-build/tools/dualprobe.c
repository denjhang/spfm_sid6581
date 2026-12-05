/* dualprobe.c - 楔死那一刻板子还活着吗？
 *
 * wedgediag 证明：楔死之后新句柄救不回来、串口也读不到 ps 回显。但那次串口
 * 是楔死**之后**才打开的，DTR 掉一次会触发 hangup —— 可能自己把现场毁了。
 *
 * 所以这个工具从第一毫秒开始就同时握着 HID 和串口，并且每秒在串口上发一个
 * 无害的空行（板子 NSH 会回 prompt），于是：
 *
 *   楔死时串口还在回 ⇒ CPU 和串口通路都活，只有 EP0 控制通路死了
 *   楔死时串口也停 ⇒ 整个 USB 栈（或 CPU）被卡住
 *
 * 用法: dualprobe [gap_ms] [max_s] [每N次发一帧按键, 0=不发]
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* ---------------- HID ---------------- */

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
        if (!d) continue;
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &it, d, r, NULL, NULL)) {
            free(d); continue;
        }
        HANDLE t = CreateFileA(d->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, 0, NULL);
        free(d);
        if (t == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a; a.Size = sizeof a;
        if (HidD_GetAttributes(t, &a) && a.VendorID == 0x2E8A &&
            a.ProductID == 0x1090) {
            SetupDiDestroyDeviceInfoList(di);
            return t;
        }
        CloseHandle(t);
    }
    SetupDiDestroyDeviceInfoList(di);
    return INVALID_HANDLE_VALUE;
}

static unsigned char crc8f(const unsigned char *d, int n)
{
    unsigned char c = 0;
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int j = 0; j < 8; j++)
            c = (c & 0x80) ? (unsigned char)((c << 1) ^ 0x31)
                           : (unsigned char)(c << 1);
    }
    return c;
}

static int send_key(HANDLE h)
{
    unsigned char b[65];
    DWORD n = 0;
    memset(b, 0, sizeof b);
    b[0] = 0;
    b[1] = 0x38;          /* CMD_UI_KEY */
    b[2] = 0x11;
    b[3] = 1;
    b[4] = 0;             /* PREV / PRESS */
    b[64] = crc8f(b + 1, 63);
    if (HidD_SetOutputReport(h, b, sizeof b)) return 1;
    return WriteFile(h, b, sizeof b, &n, NULL) != 0;
}

/* ---------------- 串口 ---------------- */

static HANDLE sop(void)
{
    HANDLE h = CreateFileA("\\\\.\\COM7", GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);          /* DTR 掉一次，把 NSH 抢到前台 */
        Sleep(600);
        h = CreateFileA("\\\\.\\COM7", GENERIC_READ | GENERIC_WRITE, 0, NULL,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    }
    return h;
}

static OVERLAPPED g_rov;
static int      g_rov_live;

static void swrite(HANDLE h, const char *s)
{
    OVERLAPPED ov; DWORD n = 0;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!WriteFile(h, s, (DWORD)strlen(s), &n, &ov)) {
        if (GetLastError() == ERROR_IO_PENDING) {
            WaitForSingleObject(ov.hEvent, 300);
            GetOverlappedResult(h, &ov, &n, FALSE);
        }
    }
    CloseHandle(ov.hEvent);
}

/* 非阻塞地收一会儿，返回字节数 */
static int sread(HANDLE h, char *out, int cap, int ms)
{
    OVERLAPPED ov; DWORD got = 0; int total = 0;
    DWORD t0 = GetTickCount();
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    while ((int)(GetTickCount() - t0) < ms && total < cap - 1) {
        ResetEvent(ov.hEvent);
        if (!ReadFile(h, out + total, (DWORD)(cap - 1 - total), &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        if (WaitForSingleObject(ov.hEvent, 100) == WAIT_OBJECT_0) {
            DWORD n = 0;
            GetOverlappedResult(h, &ov, &n, FALSE);
            total += (int)n;
        } else {
            CancelIo(h);
        }
    }
    out[total] = 0;
    CloseHandle(ov.hEvent);
    return total;
}

int main(int argc, char **argv)
{
    int gap = argc > 1 ? atoi(argv[1]) : 2;
    int max_s = argc > 2 ? atoi(argv[2]) : 200;
    int every = argc > 3 ? atoi(argv[3]) : 500;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== dualprobe gap=%d max=%ds key_every=%d ===\n", gap, max_s, every);

    HANDLE hh = hopen();
    if (hh == INVALID_HANDLE_VALUE) { puts("HID open failed"); return 1; }
    printf("HID ok\n");

    HANDLE hs = sop();
    if (hs == INVALID_HANDLE_VALUE) {
        printf("serial open failed err=%lu (继续，只是少一路证据)\n", GetLastError());
    } else {
        char b[512];
        swrite(hs, "\r");
        int n = sread(hs, b, sizeof b, 800);
        printf("serial ok, first readback %d bytes\n", n);
    }

    unsigned char r[65];
    long gets = 0, frames = 0;
    int ok = 1, lastSeq = -1, got = 0;
    int serEcho = 0, serMiss = 0;
    DWORD t0 = GetTickCount(), lastSer = 0, lastStat = 0;

    for (;;) {
        DWORD el = GetTickCount() - t0;
        if ((int)(el / 1000) >= max_s) break;

        /* 每秒在串口上敲一个回车，看 NSH 还回不回 prompt */
        if (hs != INVALID_HANDLE_VALUE && el - lastSer >= 1000) {
            char b[512];
            lastSer = el;
            swrite(hs, "\r");
            int n = sread(hs, b, sizeof b, 150);
            if (n > 0) serEcho++;
            else       serMiss++;
            if (el - lastStat >= 5000) {
                lastStat = el;
                printf("[%5lu ms] gets=%ld frames=%ld  serial echo=%d miss=%d\n",
                       (unsigned long)el, gets, frames, serEcho, serMiss);
            }
        }

        if (every > 0 && gets > 0 && (gets % every) == 0) {
            int kok = send_key(hh);
            if (!kok) printf("[%5lu ms] SET_REPORT failed at get %ld\n",
                             (unsigned long)el, gets);
        }

        memset(r, 0, 65);
        if (!HidD_GetInputReport(hh, r, 65)) {
            printf("\n[WEDGE] get #%ld at %lu ms\n", gets, (unsigned long)el);

            /* 楔死之后连续观察 6 秒：串口还在吗？ */
            for (int k = 0; k < 6; k++) {
                char b[512];
                int n;
                int gok;
                DWORD g0;

                swrite(hs, "\r");
                n = sread(hs, b, sizeof b, 400);

                g0 = GetTickCount();
                memset(r, 0, 65);
                gok = HidD_GetInputReport(hh, r, 65) != 0;

                printf("  [+%d s] serial echo=%d bytes | HID GET=%s (%lu ms)\n",
                       k, n, gok ? "ok" : "fail",
                       (unsigned long)(GetTickCount() - g0));
            }

            printf("\n结论：串口");
            if (serMiss > serEcho) printf("也停了");
            else                   printf("一直有回声");
            printf("；HID EP0 不应答。\n");
            break;
        }

        gets++;
        if (r[21] == 'M' && r[22] == 'R') {
            int s = r[23];
            if (s != lastSeq) { lastSeq = s; got = 0; }
            if (++got == r[25]) { frames++; got = 0; }
        }

        Sleep(gap);
    }

    printf("\n=== %ld gets, %ld frames, serial echo=%d miss=%d ===\n",
           gets, frames, serEcho, serMiss);

    if (hh != INVALID_HANDLE_VALUE) CloseHandle(hh);
    if (hs != INVALID_HANDLE_VALUE) CloseHandle(hs);
    timeEndPeriod(1);
    return 0;
}
