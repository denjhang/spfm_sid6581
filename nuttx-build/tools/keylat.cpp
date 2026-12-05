/* keylat.cpp - 量"按下 → 板上画面变了"的真实延迟，以及遥控路径的丢键/卡顿。
 *
 * 用户的三个抱怨全部要用数字说话：
 *   1. 按键响应特别卡     -> 每次按键到画面变化的延迟分布
 *   2. 长按看不到动画条   -> 遥控路径到底发没发"按住"这个状态
 *   3. 经常说 USB 断联     -> 一轮里 wedge/recover 了多少次
 *
 * 链的是 GUI 那份 mirror_hid.cpp，用的就是 GUI 的 SendKey / Snapshot，
 * 所以这里的数字就是 GUI 里的数字。
 *
 * 用法: keylat <按键次数> [每两次之间等几毫秒]
 */
#include "mirror_hid.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>

static unsigned char s_prev[2048];

/* 等画面变（最多 timeoutMs）。返回耗时，-1 = 没变 */
static int wait_change(int timeoutMs)
{
    DWORD t0 = GetTickCount();
    unsigned char fb[2048];

    while ((int)(GetTickCount() - t0) < timeoutMs) {
        if (MirrorHid::Snapshot(fb) && memcmp(fb, s_prev, sizeof(fb)) != 0) {
            memcpy(s_prev, fb, sizeof(fb));
            return (int)(GetTickCount() - t0);
        }
        Sleep(5);
    }
    return -1;
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 20;
    int gap = argc > 2 ? atoi(argv[2]) : 400;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== keylat %d presses, gap %d ms ===\n", n, gap);

    std::string err;
    if (!MirrorHid::Open(&err)) {
        printf("Open failed: %s\n", err.c_str());
        return 1;
    }

    /* 等画面稳定：先记两帧相同的内容作为基线 */
    {
        unsigned char fb[2048];
        DWORD t0 = GetTickCount();
        while (!MirrorHid::Snapshot(fb) && GetTickCount() - t0 < 8000) Sleep(50);
        Sleep(1500);                       /* 让界面动画跑完 */
        for (int i = 0; i < 40; i++) {
            unsigned char f2[2048];
            if (!MirrorHid::Snapshot(f2)) { Sleep(50); continue; }
            if (memcmp(f2, fb, sizeof(fb)) == 0) break;
            memcpy(fb, f2, sizeof(fb));
            Sleep(100);
        }
        memcpy(s_prev, fb, sizeof(fb));
    }

    std::vector<int> lat;
    int nochange = 0;

    for (int i = 0; i < n; i++) {
        if (!MirrorHid::SendKey(1 /* NEXT */, 0)) {
            printf("  #%2d SendKey refused (not connected?)\n", i + 1);
            nochange++;
            Sleep(gap);
            continue;
        }

        DWORD t0 = GetTickCount();
        int ms = wait_change(6000);
        if (ms < 0) {
            nochange++;
            printf("  #%2d NO CHANGE within 6 s   (frames=%u fails=%u "
                   "recoveries=%u)\n", i + 1, MirrorHid::Frames(),
                   MirrorHid::Fails(), MirrorHid::Recoveries());
        } else {
            lat.push_back(ms);
            printf("  #%2d %4d ms   (frames=%u keys=%u fails=%u recov=%u)\n",
                   i + 1, ms, MirrorHid::Frames(), MirrorHid::KeysSent(),
                   MirrorHid::Fails(), MirrorHid::Recoveries());
        }
        (void)t0;
        Sleep(gap);
    }

    printf("\n=== 统计 ===\n");
    printf("  按键次数      %d\n", n);
    printf("  画面有变化    %d\n", (int)lat.size());
    printf("  6 秒内无变化  %d\n", nochange);
    printf("  keys 已发出   %u (入队被拒 %d)\n", MirrorHid::KeysSent(),
           n - (int)lat.size() - nochange + nochange);
    if (!lat.empty()) {
        std::sort(lat.begin(), lat.end());
        int sum = 0;
        for (size_t i = 0; i < lat.size(); i++) sum += lat[i];
        printf("  延迟 最小/中位/最大  %d / %d / %d ms\n",
               lat.front(), lat[lat.size() / 2], lat.back());
        printf("  延迟 平均            %.1f ms\n", (double)sum / lat.size());
        int over500 = 0;
        for (size_t i = 0; i < lat.size(); i++) if (lat[i] > 500) over500++;
        printf("  延迟 >500 ms 的次数  %d\n", over500);
    }
    printf("  收帧故障      fails=%u timeouts=%u\n",
           MirrorHid::Fails(), MirrorHid::Timeouts());
    printf("  自动恢复次数  %u (看门狗踢了 %u 次)\n",
           MirrorHid::Recoveries(), MirrorHid::WatchdogKicks());

    bool pass = (nochange == 0 && !lat.empty() && lat.back() < 2000);
    MirrorHid::Close();
    timeEndPeriod(1);

    printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
