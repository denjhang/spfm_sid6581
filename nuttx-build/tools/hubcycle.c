/* hubcycle.c - 找到 2E8A:1090 所在的 USB 端口，对它发
 * IOCTL_USB_HUB_CYCLE_PORT（切断 VBUS 再上电，等于拔插一次线）。
 *
 * 关键：hub 的句柄必须通过 GUID_DEVINTERFACE_USB_HUB 的设备接口路径打开
 * （\\?\usb#...），SPDRP_PHYSICAL_DEVICE_OBJECT_NAME 只给出 \Device\USBPDO-n，
 * 那个不能用来发 hub IOCTL。
 *
 * 用法: hubcycle [VID:PID hex]    默认 2E8A 1090
 */
#include <windows.h>
#include <setupapi.h>
#include <devguid.h>
#include <usbioctl.h>
#include <usbiodef.h>
#include <initguid.h>
#include <usbiodef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 0=空 / 1=别的设备 / 2=目标 / -1=查询失败 */
static int port_probe(HANDLE hub, ULONG port, int vid, int pid)
{
    static UCHAR buf[sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 256];
    PUSB_NODE_CONNECTION_INFORMATION_EX ci = (PUSB_NODE_CONNECTION_INFORMATION_EX)buf;
    DWORD ret = 0;

    memset(buf, 0, sizeof(buf));
    ci->ConnectionIndex = port;
    if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
                         ci, sizeof(buf), ci, sizeof(buf), &ret, NULL))
        return -1;
    if (ci->ConnectionStatus != DeviceConnected) return 0;
    if (ci->DeviceDescriptor.idVendor == vid && ci->DeviceDescriptor.idProduct == pid)
        return 2;
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    int vid = 0x2E8A, pid = 0x1090;
    if (argc > 1) sscanf(argv[1], "%x:%x", &vid, &pid);
    printf("looking for %04X:%04X\n", vid, pid);

    HDEVINFO di = SetupDiGetClassDevsA(&GUID_DEVINTERFACE_USB_HUB, NULL, NULL,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) { printf("enum fail\n"); return 1; }

    SP_DEVICE_INTERFACE_DATA ifc; ifc.cbSize = sizeof(ifc);
    int done = 0, hubs = 0;

    for (DWORD i = 0; !done && SetupDiEnumDeviceInterfaces(di, NULL,
             &GUID_DEVINTERFACE_USB_HUB, i, &ifc); i++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &ifc, NULL, 0, &req, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(di, &ifc, det, req, NULL, NULL)) {
            free(det);
            continue;
        }

        HANDLE hub = CreateFileA(det->DevicePath, GENERIC_WRITE,
                                 FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (getenv("HUBDEBUG")) printf("hub: %s  handle=%p\n", det->DevicePath,
                                       (void *)hub);
        free(det);
        if (hub == INVALID_HANDLE_VALUE) continue;

        USB_NODE_INFORMATION ni;
        memset(&ni, 0, sizeof(ni));
        DWORD ret = 0;
        if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION,
                             &ni, sizeof(ni), &ni, sizeof(ni), &ret, NULL)) {
            CloseHandle(hub);
            continue;
        }

        hubs++;
        ULONG ports = ni.u.HubInformation.HubDescriptor.bNumberOfPorts;

        for (ULONG p = 1; p <= ports && !done; p++) {
            int st = port_probe(hub, p, vid, pid);
            if (st != 2) continue;

            printf("port %lu = target -> cycling\n", p);
            USB_CYCLE_PORT_PARAMS cp;
            memset(&cp, 0, sizeof(cp));
            cp.ConnectionIndex = p;
            if (DeviceIoControl(hub, IOCTL_USB_HUB_CYCLE_PORT,
                                &cp, sizeof(cp), &cp, sizeof(cp), &ret, NULL)) {
                printf("cycle OK  status=%lu\n", cp.StatusReturned);
                done = 1;
            } else {
                printf("cycle FAILED err=%lu\n", GetLastError());
            }
        }

        CloseHandle(hub);
    }

    SetupDiDestroyDeviceInfoList(di);
    if (!hubs) printf("no hub opened\n");
    if (!done) printf("no port cycled\n");
    return done ? 0 : 2;
}
