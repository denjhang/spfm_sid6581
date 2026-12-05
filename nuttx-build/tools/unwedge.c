/* unwedge.c - 楔死之后，别的恢复手段有效吗？逐个试。
 *
 * 前提：板子已经楔死（hidprobe 报 err=121）。
 * 依次尝试：
 *   1. 端口复位（pnputil disable/enable，内核 USB 栈的 reset port）
 *   2. 再打开一次 HID（内核会重新下发 GET_DESCRIPTOR 等控制请求）
 *   3. 打印每步是否恢复
 *
 * 用法: unwedge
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

static int probe(void)
{
    HANDLE h = hopen();
    unsigned char r[65];

    if (h == INVALID_HANDLE_VALUE) { printf("    open failed\n"); return 0; }

    memset(r, 0, sizeof r);
    int ok = HidD_GetInputReport(h, r, 65) != 0;
    printf("    GET -> %s   [20..25]=%02X %02X %02X %02X %02X %02X\n",
           ok ? "OK" : "FAIL", r[21], r[22], r[23], r[24], r[25], r[26]);
    CloseHandle(h);
    return ok;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    printf("[0] baseline\n");
    if (probe()) { puts("not wedged, nothing to do"); return 0; }

    printf("[1] pnputil disable/enable USB\\VID_2E8A&PID_1090\\0101\n");
    system("pnputil /disable-device \"USB\\VID_2E8A&PID_1090\\0101\" >nul 2>&1");
    Sleep(2500);
    system("pnputil /enable-device \"USB\\VID_2E8A&PID_1090\\0101\" >nul 2>&1");
    Sleep(6000);
    if (probe()) { puts("RECOVERED by port reset"); return 0; }

    printf("[2] second port reset (some controllers need two)\n");
    system("pnputil /disable-device \"USB\\VID_2E8A&PID_1090\\0101\" >nul 2>&1");
    Sleep(4000);
    system("pnputil /enable-device \"USB\\VID_2E8A&PID_1090\\0101\" >nul 2>&1");
    Sleep(8000);
    if (probe()) { puts("RECOVERED by second port reset"); return 0; }

    printf("[3] wait 20 s without any traffic, then probe\n");
    Sleep(20000);
    if (probe()) { puts("RECOVERED by idle"); return 0; }

    puts("STILL WEDGED -- 需要 VBUS 断电（hubcycle）");
    return 1;
}
