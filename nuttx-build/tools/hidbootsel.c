/* hidbootsel.c - 通过 HID SET_REPORT 发 CMD_BOOTSEL(0x20)，让板子自己
 * 复位进 BOOTSEL。只在 EP0 的 IN 方向（GET_REPORT）卡死、OUT 方向
 * （SET_REPORT）还活着的时候才有用 —— 正是现在这个状态。
 *
 * 帧格式与 e2e.c 的 hid_send_key 相同：
 *   65 字节，[0]=report id 0，[1]=cmd，[2]=seq，[3]=plen，[4..]payload，
 *   [64]=crc8([1..63])，poly 0x31。
 */
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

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

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    GUID g; HidD_GetHidGuid(&g);
    HDEVINFO di = SetupDiGetClassDevsA(&g, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) { printf("enum failed\n"); return 1; }

    SP_DEVICE_INTERFACE_DATA ifc; ifc.cbSize = sizeof(ifc);
    HANDLE found = INVALID_HANDLE_VALUE;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, NULL, &g, i, &ifc); i++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &ifc, NULL, 0, &req, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &ifc, det, req, NULL, NULL)) {
            free(det); continue;
        }
        HANDLE t = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        free(det);
        if (t == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a; a.Size = sizeof(a);
        if (HidD_GetAttributes(t, &a) && a.VendorID == 0x2E8A && a.ProductID == 0x1090) {
            found = t; break;
        }
        CloseHandle(t);
    }
    SetupDiDestroyDeviceInfoList(di);

    if (found == INVALID_HANDLE_VALUE) { printf("device not found\n"); return 1; }
    printf("hid opened\n");

    unsigned char b[65];
    memset(b, 0, sizeof(b));
    b[0] = 0;
    b[1] = 0x20;          /* CMD_BOOTSEL */
    b[2] = 0x01;          /* seq */
    b[3] = 0;             /* plen */
    b[64] = crc8f(b + 1, 63);

    DWORD n = 0;
    printf("sending CMD_BOOTSEL...\n");
    if (!HidD_SetOutputReport(found, b, sizeof(b))) {
        DWORD e = GetLastError();
        printf("SetOutputReport failed err=%lu\n", e);
        if (!WriteFile(found, b, sizeof(b), &n, NULL)) {
            printf("WriteFile failed err=%lu\n", GetLastError());
            CloseHandle(found);
            return 1;
        }
    }
    printf("sent (wrote %lu)\n", n);
    CloseHandle(found);
    return 0;
}
