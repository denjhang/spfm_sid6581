/* intrsoak.c - 复刻 GUI 的"新上行"行为，量它到底能撑多久。
 *
 * 这一版 GUI 做的和这里完全一样：
 *
 *   数据   连续 ReadFile 中断 IN（overlapped），设备按 bInterval=1ms 推
 *   遥控   每 600 ms 发一对 SET（CMD_UI_KEY / CMD_UI_SW），走 EP0
 *
 * 旧版本是每秒几百次 GET_REPORT 走 EP0，实测 4.5k~26k 次就楔死
 * （"只能操作 5 秒"）。这个工具用来证明新路径下 EP0 只承担低频 SET，
 * 所以长时间跑不该再楔。
 *
 * 判据：
 *   帧在涨（画面在动）
 *   SET 一个都没失败
 *   GET_REPORT（偶尔探一次，模拟 rpfm_fs 那种低频访问）也不失败
 *
 * 用法: intrsoak <秒>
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

static int send_cmd(HANDLE h, unsigned char cmd, unsigned char payload)
{
    unsigned char b[65];
    static unsigned seq;
    memset(b, 0, sizeof b);
    b[0] = 0;
    b[1] = cmd;
    b[2] = (unsigned char)(seq++ & 0xff);
    b[3] = 1;
    b[4] = payload;
    b[64] = crc8f(b + 1, 63);

    DWORD n = 0;
    return WriteFile(h, b, sizeof b, &n, NULL) ? 1 : 0;
}

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 300;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    HANDLE h = open_dev(0);                 /* 写/GET 用普通句柄 */
    HANDLE hr = open_dev(FILE_FLAG_OVERLAPPED);  /* 中断 IN 用 overlapped */
    if (h == INVALID_HANDLE_VALUE || hr == INVALID_HANDLE_VALUE) {
        printf("no device (h=%p hr=%p)\n", (void *)h, (void *)hr);
        return 1;
    }

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);

    printf("=== intrsoak %ds: 中断 IN 连续收 + 每 600ms 一对 SET ===\n", total_s);

    DWORD t0 = GetTickCount();
    long reports = 0, chunks = 0, frames = 0, empty = 0, rerrs = 0;
    long sets = 0, setfails = 0, gets = 0, getfails = 0;
    DWORD lastPrint = t0;
    DWORD lastKey = t0;
    int   swDown = 0;
    DWORD swAt = 0;
    DWORD maxWait = 0;
    int   lastSeq = -1, got = 0;
    int   wedged = 0;

    while ((int)((GetTickCount() - t0) / 1000) < total_s) {
        /* ---- 按键节奏 ---- */
        if (!swDown && GetTickCount() - lastKey >= 600) {
            if (!send_cmd(h, 0x38, 0x01)) setfails++;  /* CMD_UI_KEY NEXT */
            sets++;
            if (!send_cmd(h, 0x39, 0x01)) setfails++;  /* SW 按下 */
            sets++;
            swDown = 1;
            swAt = GetTickCount();
        } else if (swDown && GetTickCount() - swAt >= 400) {
            if (!send_cmd(h, 0x39, 0x00)) setfails++;  /* SW 松开 */
            sets++;
            swDown = 0;
            lastKey = GetTickCount();
        }

        /* ---- 低频探一次 EP0 GET（模拟 rpfm_fs / 老工具）---- */
        {
            static DWORD lastGet;
            if (GetTickCount() - lastGet >= 1000) {
                lastGet = GetTickCount();
                unsigned char r[65];
                memset(r, 0, 65); r[0] = 0;
                if (HidD_GetInputReport(h, r, 65)) gets++;
                else { getfails++; }
            }
        }

        /* ---- 中断 IN ---- */
        {
            unsigned char b[65];
            OVERLAPPED ov;
            DWORD n = 0;
            DWORD w0 = GetTickCount();

            memset(&ov, 0, sizeof ov);
            ov.hEvent = ev;
            ResetEvent(ev);
            memset(b, 0, sizeof b);

            BOOL ok = ReadFile(hr, b, 65, &n, &ov);
            if (!ok) {
                DWORD e = GetLastError();
                if (e != ERROR_IO_PENDING) {
                    rerrs++;
                    if (rerrs > 50) { wedged = 1; break; }
                    Sleep(50);
                    continue;
                }
                if (WaitForSingleObject(ev, 500) != WAIT_OBJECT_0) {
                    CancelIo(hr);
                    WaitForSingleObject(ev, 500);
                    empty++;
                    continue;
                }
                if (!GetOverlappedResult(hr, &ov, &n, FALSE)) { rerrs++; continue; }
            }

            DWORD dt = GetTickCount() - w0;
            if (dt > maxWait) maxWait = dt;

            if (n == 0) { empty++; continue; }
            reports++;

            if (b[21] == 'M' && b[22] == 'R') {
                chunks++;
                int seq = b[23], tot = b[25];
                if (seq != lastSeq) { lastSeq = seq; got = 0; }
                if (++got == tot) { frames++; got = 0; }
            }
        }

        if (GetTickCount() - lastPrint >= 5000) {
            lastPrint = GetTickCount();
            printf("  %5.0fs  frames=%ld  chunks=%ld  sets=%ld(失败%ld)  "
                   "gets=%ld(失败%ld)  empty=%ld  maxWait=%lums\n",
                   (GetTickCount() - t0) / 1000.0, frames, chunks,
                   sets, setfails, gets, getfails, empty, (unsigned long)maxWait);
        }
    }

    DWORD lived = GetTickCount() - t0;

    printf("\n=== RESULT ===\n");
    printf("  活了        %lu ms (%.0f 秒)\n", (unsigned long)lived, lived / 1000.0);
    printf("  中断IN报告  %ld (%.0f/s)\n", reports, reports * 1000.0 / lived);
    printf("  chunk       %ld\n", chunks);
    printf("  帧          %ld (%.1f 屏/s)\n", frames, frames * 1000.0 / lived);
    printf("  SET         %ld  失败 %ld\n", sets, setfails);
    printf("  GET(EP0)    %ld  失败 %ld\n", gets, getfails);
    printf("  空等        %ld\n", empty);
    printf("  读错误      %ld\n", rerrs);
    printf("  最长等待    %lu ms\n", (unsigned long)maxWait);
    printf("  判定        %s\n",
           (!wedged && frames > 0 && setfails == 0 && getfails == 0)
               ? "PASS（长时间不楔）" : "FAIL");

    CloseHandle(ev);
    CloseHandle(hr);
    CloseHandle(h);
    timeEndPeriod(1);
    return wedged || frames == 0 ? 2 : 0;
}
