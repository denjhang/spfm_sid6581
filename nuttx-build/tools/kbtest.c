/* kbtest.c - 量"键盘打字响应"，并检查有没有外来按键注入。
 *
 * 用户的怀疑（2026-12-05）："下位机在干扰键盘，导致我打字被干扰"。
 *
 * 怎么判：自己用 SendInput 打一批固定按键，用 GetAsyncKeyState 轮询量
 * "注入 -> 系统看到按下"的延迟；同时盯住**我们从来没注入过**的键，
 * 只要它们自己变成按下，就说明有别的设备在以 HID 键盘身份注入事件。
 *
 * 用法: kbtest <秒> [标签]
 *   基线跑一次、投屏压测期间再跑一次，两个数字直接比。
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --keys=arrows 时改成用方向键/回车打（GUI 在投屏模式下只认这几个），
 * 这样测到的就是"GUI 收到键 -> 发到板上"这条真实路径。 */
static WORD kProbe[15] = { 'A','S','D','F','G','H','J','K','L','Q','W','E','R','T','Y' };
static void use_arrows(void)
{
    kProbe[0] = VK_UP;    kProbe[1] = VK_DOWN;  kProbe[2] = VK_RETURN;
    kProbe[3] = VK_LEFT;  kProbe[4] = VK_RIGHT;
}
#define NPROBE 15

/* 只检查这些我们绝不注入的键，用来抓外来注入 */
static const WORD kForeign[] = { VK_ESCAPE, VK_F1, VK_F2, VK_F5, VK_F9, VK_F12,
                                 VK_TAB, VK_BACK, VK_NUMLOCK, VK_SCROLL,
                                 VK_LSHIFT, VK_RCONTROL, VK_LMENU, VK_RWIN,
                                 '1','2','3','4','5','6','7','8','9','0',
                                 VK_OEM_1, VK_OEM_2, VK_OEM_3, VK_OEM_5 };
#define NFOREIGN (int)(sizeof(kForeign)/sizeof(kForeign[0]))

static int down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static void inject_down(WORD vk)
{
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    SendInput(1, &in, sizeof(in));
}

static void inject_up(WORD vk)
{
    INPUT in; memset(&in, 0, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
}

static int cmp(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 15;
    const char *tag = argc > 2 ? argv[2] : "run";
    int arrows = (argc > 3 && strcmp(argv[3], "arrows") == 0);
    if (arrows) use_arrows();

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== kbtest %ds  tag=%s ===\n", total_s, tag);

    /* 先清一遍可能残留的状态 */
    for (int i = 0; i < NPROBE; i++) if (down(kProbe[i])) inject_up(kProbe[i]);
    for (int i = 0; i < NFOREIGN; i++) if (down(kForeign[i])) inject_up(kForeign[i]);
    Sleep(300);

    int lat[4096]; int nlat = 0, missed = 0;
    int foreign = 0;
    DWORD t0 = GetTickCount();
    int seq = 0;

    while ((int)((GetTickCount() - t0) / 1000) < total_s) {
        WORD vk = kProbe[seq % NPROBE];
        seq++;

        DWORD a = GetTickCount();
        inject_down(vk);

        /* 1 ms 粒度轮询，最多等 500 ms */
        DWORD seen = 0;
        for (;;) {
            if (down(vk)) { seen = GetTickCount() - a; break; }
            if (GetTickCount() - a > 500) break;
            Sleep(1);
        }
        if (seen || down(vk)) {
            if (nlat < (int)(sizeof(lat)/sizeof(lat[0]))) lat[nlat++] = (int)seen;
        } else {
            missed++;
        }

        /* 松手，等它真的抬起来 */
        inject_up(vk);
        for (int w = 0; w < 200 && down(vk); w++) Sleep(1);

        /* 顺带看不该按下的键有没有自己按下去 */
        for (int i = 0; i < NFOREIGN; i++) {
            if (down(kForeign[i])) {
                foreign++;
                printf("  !! FOREIGN key down: vk=0x%02X at %lu ms\n",
                       kForeign[i], (unsigned long)(GetTickCount() - t0));
                inject_up(kForeign[i]);
            }
        }

        Sleep(40);
    }

    qsort(lat, nlat, sizeof(int), cmp);
    printf("\n=== 键盘响应（%s）===\n", tag);
    printf("  注入次数      %d\n", seq);
    printf("  系统看到按下  %d  (丢 %d)\n", nlat, missed);
    if (nlat) {
        int sum = 0; for (int i = 0; i < nlat; i++) sum += lat[i];
        printf("  延迟 min/中位/p95/max  %d / %d / %d / %d ms\n",
               lat[0], lat[nlat/2], lat[(int)(nlat*0.95)], lat[nlat-1]);
        printf("  延迟平均      %.1f ms\n", (double)sum / nlat);
    }
    printf("  外来按键注入  %d 次\n", foreign);

    timeEndPeriod(1);
    return foreign ? 2 : 0;
}
