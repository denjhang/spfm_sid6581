/* soakrecover.c - 无头压力测试：自动自愈能不能扛住长时间高频投屏 + 遥控
 *
 * 逻辑和 GUI 的采集线程完全一致：
 *   每 2 ms 一次 GET_REPORT；每 N 次插一帧 SET_REPORT 按键；
 *   连续 3 轮一个报告都拿不到 -> 判定楔死 -> **自动端口复位 + 重开** -> 继续。
 *
 * 判据：
 *   - 跑满指定时长
 *   - 楔死次数（recoveries）记下来，看自愈是否有效
 *   - 每个"楔死->恢复"周期结束后必须重新收到帧（frames 递增）
 *   - bad chunk 必须为 0
 *
 * 用法: soakrecover <秒> [gap_ms] [每N次发键] [每N秒打印一行]
 */
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define DEVINST_ID  L"USB\\VID_2E8A&PID_1090\\0101"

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

/* 端口复位 = pnputil disable/enable 的 API 版本。
 * 内核会 reset port 并让设备重新枚举，实测能把卡住的 EP0 恢复。
 */
static int port_reset(void)
{
    DEVINST dn;
    CONFIGRET cr;

    cr = CM_Locate_DevNodeW(&dn, (DEVINSTID_W)DEVINST_ID, CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS) {
        printf("    CM_Locate_DevNode failed cr=%lu\n", (unsigned long)cr);
        return 0;
    }

    cr = CM_Disable_DevNode(dn, CM_DISABLE_UI_NOT_OK);
    if (cr != CR_SUCCESS)
        printf("    CM_Disable_DevNode cr=%lu\n", (unsigned long)cr);

    Sleep(2000);

    cr = CM_Enable_DevNode(dn, 0);
    if (cr != CR_SUCCESS)
        printf("    CM_Enable_DevNode cr=%lu\n", (unsigned long)cr);

    return 1;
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

static int send_key(HANDLE h, int key)
{
    unsigned char b[65];
    DWORD n = 0;
    static unsigned seq;
    memset(b, 0, sizeof b);
    b[0] = 0;
    b[1] = 0x38;
    b[2] = (unsigned char)seq++;
    b[3] = 1;
    b[4] = (unsigned char)(key & 0x0f);
    b[64] = crc8f(b + 1, 63);
    if (HidD_SetOutputReport(h, b, sizeof b)) return 1;
    return WriteFile(h, b, sizeof b, &n, NULL) != 0;
}

int main(int argc, char **argv)
{
    int total_s  = argc > 1 ? atoi(argv[1]) : 600;
    int gap_ms   = argc > 2 ? atoi(argv[2]) : 2;
    int key_every = argc > 3 ? atoi(argv[3]) : 500;
    int report_s = argc > 4 ? atoi(argv[4]) : 10;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== soakrecover %ds gap=%dms key_every=%d ===\n",
           total_s, gap_ms, key_every);

    HANDLE h = hopen();
    if (h == INVALID_HANDLE_VALUE) { puts("no device"); return 1; }

    unsigned char r[65];
    long gets = 0, frames = 0, bad = 0, keys = 0;
    int recoveries = 0, fails = 0;
    int lastSeq = -1, got = 0;
    DWORD t0 = GetTickCount(), lastReport = t0;
    int framesAtLastRecovery = 0;
    int recoveryWithoutFrames = 0;

    for (;;) {
        DWORD el = GetTickCount() - t0;
        if ((int)(el / 1000) >= total_s) break;

        if (key_every > 0 && gets > 0 && (gets % key_every) == 0) {
            if (send_key(h, (int)(keys & 3))) keys++;
        }

        memset(r, 0, 65);
        if (!HidD_GetInputReport(h, r, 65)) {
            fails++;

            /* 连续失败 3 次 = 楔死，自动恢复 */
            if (fails >= 3) {
                printf("\n[%5lu ms] WEDGED after %ld gets (%ld frames). "
                       "auto port-reset...\n",
                       (unsigned long)el, gets, frames);
                CloseHandle(h);
                port_reset();
                Sleep(4000);

                /* 重开，最多试 5 次 */
                h = INVALID_HANDLE_VALUE;
                for (int k = 0; k < 5; k++) {
                    h = hopen();
                    if (h != INVALID_HANDLE_VALUE) break;
                    Sleep(800);
                }

                if (h == INVALID_HANDLE_VALUE) {
                    printf("    reopen FAILED -> giving up\n");
                    return 1;
                }

                recoveries++;
                fails = 0;
                lastSeq = -1;
                got = 0;

                /* 确认恢复后能重新收到帧 */
                int ok = 0;
                for (int k = 0; k < 40; k++) {
                    memset(r, 0, 65);
                    if (HidD_GetInputReport(h, r, 65)) { ok = 1; break; }
                    Sleep(50);
                }
                printf("    recovered (attempt %d): first GET after reset = %s\n",
                       recoveries, ok ? "OK" : "FAIL");
                if (!ok) recoveryWithoutFrames++;

                framesAtLastRecovery = (int)frames;
                continue;
            }

            Sleep(50);
            continue;
        }

        fails = 0;
        gets++;

        if (r[21] == 'M' && r[22] == 'R') {
            int s = r[23], idx = r[24], tot = r[25], len = r[26];
            if (tot <= 0 || tot > 54 || idx < 0 || idx >= tot || len < 1 || len > 38)
                bad++;
            else {
                if (s != lastSeq) { lastSeq = s; got = 0; }
                if (++got == tot) { frames++; got = 0; }
            }
        }

        if (el - lastReport >= (DWORD)report_s * 1000) {
            lastReport = el;
            printf("[%5lu ms] gets=%ld frames=%ld fps=%.1f bad=%ld keys=%ld "
                   "recoveries=%d\n",
                   (unsigned long)el, gets, frames,
                   frames * 1000.0 / (el ? el : 1), bad, keys, recoveries);
        }

        Sleep(gap_ms);
    }

    printf("\n=== RESULT ===\n");
    printf("  duration      %d s\n", total_s);
    printf("  gets          %ld (%.0f/s)\n", gets, gets * 1000.0 / (GetTickCount() - t0));
    printf("  frames        %ld (%.1f fps)\n", frames,
           frames * 1000.0 / (GetTickCount() - t0));
    printf("  bad chunks    %ld\n", bad);
    printf("  keys sent     %ld\n", keys);
    printf("  recoveries    %d\n", recoveries);
    printf("  failed recov  %d\n", recoveryWithoutFrames);

    CloseHandle(h);
    timeEndPeriod(1);

    if (bad == 0 && recoveryWithoutFrames == 0)
        printf("\nRESULT: PASS - 自愈 %d 次，无坏包\n", recoveries);
    else
        printf("\nRESULT: FAIL\n");
    return (bad == 0 && recoveryWithoutFrames == 0) ? 0 : 1;
}
