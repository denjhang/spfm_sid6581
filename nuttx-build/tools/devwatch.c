/* devwatch.c - 数"我们的板子"和"键盘"各自掉了多少次，验证端口复位会不会
 * 连累同一个 root hub 上的键盘。
 *
 * 背景（实测拓扑，2026-12-05）：
 *   USB\VID_2E8A&PID_1090\0101   parent=ROOT_HUB30  Port_#0002.Hub_#0001
 *   USB\VID_1EA7&PID_0064        parent=ROOT_HUB30  Port_#0001.Hub_#0001  ← 键盘
 * 两个在**同一个 root hub** 上。所以板子的每一次端口复位/重新枚举都有可能
 * 在键盘那一路造成短暂中断 —— 这正是用户说的"打字被干扰"。
 *
 * 用法: devwatch <秒> [每隔几毫秒查一次]
 */
#include <windows.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>

static int present(const wchar_t *id)
{
    DEVINST dn;
    if (CM_Locate_DevNodeW(&dn, (DEVINSTID_W)id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return 0;
    ULONG status = 0, problem = 0;
    if (CM_Get_DevNode_Status(&status, &problem, dn, 0) != CR_SUCCESS)
        return 0;
    return (status & DN_HAS_PROBLEM) == 0;
}

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 300;
    int poll_ms = argc > 2 ? atoi(argv[2]) : 250;

    /* 注意：C 字符串里反斜杠要写成两个。实例 ID 也允许从命令行给，
     * 因为换主板/换 USB 口时那串 & 后面的路径会变。 */
    const wchar_t *board = L"USB\\VID_2E8A&PID_1090\\0101";
    const wchar_t *kbd   = L"USB\\VID_1EA7&PID_0064\\5&32414a01&0&1";

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== devwatch %ds poll %dms (board vs keyboard, same root hub) ===\n",
           total_s, poll_ms);

    int b_prev = present(board), k_prev = present(kbd);
    int b_drops = 0, k_drops = 0, b_seen = b_prev, k_seen = k_prev;
    DWORD t0 = GetTickCount(), lastRep = t0;

    printf("start: board=%d keyboard=%d\n", b_prev, k_prev);

    while ((int)((GetTickCount() - t0) / 1000) < total_s) {
        int b = present(board), k = present(kbd);

        if (b_prev && !b) {
            b_drops++;
            printf("[%6lu ms] BOARD GONE\n", (unsigned long)(GetTickCount() - t0));
        }
        if (k_prev && !k) {
            k_drops++;
            printf("[%6lu ms] >>> KEYBOARD GONE (collateral!) <<<\n",
                   (unsigned long)(GetTickCount() - t0));
        }
        if (!b_prev && b) b_seen++;
        if (!k_prev && k) k_seen++;
        b_prev = b; k_prev = k;

        DWORD now = GetTickCount();
        if (now - lastRep >= 30000) {
            lastRep = now;
            printf("[%6lu ms] board drops=%d keyboard drops=%d\n",
                   (unsigned long)(now - t0), b_drops, k_drops);
        }
        Sleep(poll_ms);
    }

    printf("\n=== RESULT ===\n");
    printf("  board 消失 %d 次\n", b_drops);
    printf("  keyboard 消失 %d 次\n", k_drops);
    printf("  %s\n", k_drops ? "键盘被连累（同一 root hub 的复位会波及它）"
                              : "键盘全程没掉 —— 板子的复位没有波及它");
    return k_drops ? 2 : 0;
}
