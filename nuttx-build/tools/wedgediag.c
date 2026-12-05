/* wedgediag.c - 卡死之后到底谁的锅？一次实验把四种可能全测掉。
 *
 * 前提：板子是活的（先跑 revive.ps1）。
 *
 * 流程：
 *   1. 按 gap 节奏连续 GET_REPORT，直到出现一次失败（或超时）
 *   2. 【A】失败后用同一个句柄再试 —— 还失败？
 *   3. 【B】关句柄、重开、再试 —— 新句柄能恢复吗？
 *      B 能恢复  ⇒ 主机侧 per-handle 的问题
 *      B 不能    ⇒ per-device（Windows HID 实例）或设备本身
 *   4. 【C】发一帧 SET_REPORT（CMD_UI_KEY）—— OUT 方向还活着吗？
 *      C 成功    ⇒ 设备活着，只有 EP0 IN 死了
 *   5. 【D】串口发 "ps\r" 读回显 —— 整条 USB 都死了还是只有 HID？
 *   6. 打印全部结论
 *
 * 用法: wedgediag [gap_ms] [max_s]
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* ---------- HID ---------- */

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

/* 一次 GET_REPORT，返回耗时 ms；ok=false 表示失败 */
static int get_once(HANDLE h, unsigned char *r, int *ok)
{
    DWORD t0 = GetTickCount();
    memset(r, 0, 65);
    r[0] = 0;
    *ok = HidD_GetInputReport(h, r, 65) != 0;
    return (int)(GetTickCount() - t0);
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

/* 一帧 SET_REPORT（和 e2e / rpfm_fs 同样的 65 字节格式） */
static int send_key(HANDLE h, int *elapsed)
{
    unsigned char b[65];
    DWORD n = 0;
    DWORD t0 = GetTickCount();
    int ok;

    memset(b, 0, sizeof(b));
    b[0] = 0;
    b[1] = 0x38;      /* CMD_UI_KEY */
    b[2] = 0x01;
    b[3] = 1;
    b[4] = 0;         /* PREV / PRESS */
    b[64] = crc8f(b + 1, 63);

    ok = HidD_SetOutputReport(h, b, sizeof(b)) != 0;
    if (!ok) ok = WriteFile(h, b, sizeof(b), &n, NULL) != 0;
    *elapsed = (int)(GetTickCount() - t0);
    return ok;
}

/* ---------- 串口（只用 CreateFile/WriteFile/ReadFile，见 e2e.c）---------- */

static HANDLE sop(int first)
{
    const char *port = "\\\\.\\COM7";
    HANDLE h = CreateFileA(port, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (first && h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);          /* 掉一次 DTR，把 NSH 抢回前台 */
        Sleep(600);
        h = CreateFileA(port, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    }
    return h;
}

static void swrite(HANDLE h, const char *s)
{
    OVERLAPPED ov; DWORD n = 0;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!WriteFile(h, s, (DWORD)strlen(s), &n, &ov)) {
        if (GetLastError() == ERROR_IO_PENDING) {
            WaitForSingleObject(ov.hEvent, 500);
            GetOverlappedResult(h, &ov, &n, FALSE);
        }
    }
    CloseHandle(ov.hEvent);
}

static int sread(HANDLE h, char *out, int cap, int ms)
{
    OVERLAPPED ov; DWORD got = 0; int total = 0; DWORD t0 = GetTickCount();
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    while ((int)(GetTickCount() - t0) < ms && total < cap - 1) {
        ResetEvent(ov.hEvent);
        if (!ReadFile(h, out + total, (DWORD)(cap - 1 - total), &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        if (WaitForSingleObject(ov.hEvent, 200) == WAIT_OBJECT_0) {
            DWORD n = 0;
            GetOverlappedResult(h, &ov, &n, FALSE);
            total += (int)n;
        }
    }
    out[total] = 0;
    CloseHandle(ov.hEvent);
    return total;
}

int main(int argc, char **argv)
{
    int gap = argc > 1 ? atoi(argv[1]) : 2;
    int max_s = argc > 2 ? atoi(argv[2]) : 60;
    /* 第三个参数：每隔多少秒插一帧 SET_REPORT 按键（0 = 不插）。
     * GUI 投屏模式下按键就是这么混进来的，复现卡死必须带上它。 */
    int key_every = argc > 3 ? atoi(argv[3]) : 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== wedgediag gap=%dms max=%ds ===\n", gap, max_s);

    HANDLE h = hopen();
    if (h == INVALID_HANDLE_VALUE) { puts("no device"); return 1; }

    /* ---- 1. 打到失败为止 ---- */
    unsigned char r[65];
    long gets = 0, frames = 0;
    int ok, lastSeq = -1, got = 0, tot = 0;
    DWORD t0 = GetTickCount();
    int wedged = 0;

    while ((int)((GetTickCount() - t0) / 1000) < max_s) {
        int ms = get_once(h, r, &ok);
        if (!ok) {
            printf("\n[WEDGE] at get #%ld, %.1f s, this call burned %d ms\n",
                   gets, (GetTickCount() - t0) / 1000.0, ms);
            wedged = 1;
            break;
        }
        gets++;
        if (key_every > 0 && (gets % 500) == 0) {
            int kms = 0;
            int kok = send_key(h, &kms);
            if (!kok) printf("[key] SET_REPORT failed (%d ms) at get #%ld\n",
                             kms, gets);
        }
        /* GET_REPORT 缓冲区首字节是 report id，payload 从 r[1] 起；
         * 投屏 chunk 在报告的 20..63 ⇒ r[21..] */
        if (r[21] == 'M' && r[22] == 'R') {
            int s = r[23];
            if (s != lastSeq) { lastSeq = s; got = 0; }
            if (++got == r[25]) { frames++; got = 0; }
        }
        (void)tot;
        Sleep(gap);
    }

    if (!wedged) {
        printf("\nNO WEDGE in %d s: %ld gets, %ld frames (%.1f fps)\n",
               max_s, gets, frames, frames * 1000.0 / (GetTickCount() - t0 + 1));
        CloseHandle(h);
        timeEndPeriod(1);
        return 0;
    }

    /* ---- A. 同一句柄再试 ---- */
    {
        int ms = get_once(h, r, &ok);
        printf("[A] same handle retry : %s (%d ms)\n", ok ? "OK" : "FAIL", ms);
    }

    /* ---- B. 关掉重开 ---- */
    {
        int restored = 0;
        CloseHandle(h);
        Sleep(300);
        for (int k = 0; k < 3; k++) {
            h = hopen();
            if (h == INVALID_HANDLE_VALUE) { printf("[B%d] reopen FAILED\n", k); Sleep(300); continue; }
            int ms = get_once(h, r, &ok);
            printf("[B%d] reopen+GET : %s (%d ms)\n", k, ok ? "OK" : "FAIL", ms);
            if (ok) { restored = 1; break; }
            Sleep(300);
        }
        if (!restored) printf("[B] => 新句柄也救不回来：不是 per-handle 的问题\n");
        else           printf("[B] => 新句柄能恢复：per-handle 问题\n");
    }

    /* ---- C. OUT 方向（SET_REPORT）还活着吗 ---- */
    {
        int ms = 0;
        int okk = send_key(h, &ms);
        printf("[C] SET_REPORT (CMD_UI_KEY) : %s (%d ms)\n", okk ? "OK" : "FAIL", ms);
    }

    /* ---- D. 串口 ---- */
    {
        HANDLE s = sop(1);
        if (s == INVALID_HANDLE_VALUE) {
            printf("[D] serial open FAILED err=%lu\n", GetLastError());
        } else {
            char buf[1024];
            int n;
            swrite(s, "\x03");
            Sleep(200);
            swrite(s, "\rps\r");
            n = sread(s, buf, sizeof buf, 2500);
            printf("[D] serial 'ps' response: %d bytes\n", n);
            if (n > 0) {
                printf("----\n%.*s\n----\n", n > 600 ? 600 : n, buf);
            } else {
                printf("[D] => 串口也没有回显：整条 USB 栈都死了\n");
            }
            CloseHandle(s);
        }
    }

    /* ---- E. 最后再看一眼 HID ---- */
    {
        int ms = get_once(h, r, &ok);
        printf("[E] final GET : %s (%d ms)\n", ok ? "OK" : "FAIL", ms);
    }

    CloseHandle(h);
    timeEndPeriod(1);
    printf("\n=== end ===\n");
    return 0;
}
