/* libsoak.cpp - 对 **GUI 真正用的那份 mirror_hid.cpp** 做无头压测。
 *
 * 其它几个压测工具都是自己写了一遍采集循环；这个直接链接 GUI 的库，
 * 所以测的就是 OledSimulator 投屏模式里跑的那段代码（含自动端口复位）。
 *
 * 判据：
 *   - 跑满指定时长，Frames() 必须持续增长（自愈后能继续收帧）
 *   - 最长"帧数不增长"的时长（自愈所需时间的上界）
 *   - 自愈次数、坏包数
 *   - 结束时必须没有 Wedged() 残留
 *
 * 用法: libsoak <秒> [每隔N秒打印一行]
 */
#include "mirror_hid.h"
#include "core/png_write.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

int main(int argc, char **argv)
{
    int total_s = argc > 1 ? atoi(argv[1]) : 300;
    int report_s = argc > 2 ? atoi(argv[2]) : 30;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== libsoak %ds (真实 mirror_hid.cpp) ===\n", total_s);

    std::string err;
    if (!MirrorHid::Open(&err)) {
        printf("Open failed: %s\n", err.c_str());
        return 1;
    }

    unsigned lastFrames = 0, maxStallMs = 0;
    DWORD t0 = GetTickCount(), lastFrameAt = t0, lastReport = t0;
    unsigned keys = 0;
    int stuckNow = 0;

    unsigned char fb[2048];

    while ((int)((GetTickCount() - t0) / 1000) < total_s) {
        Sleep(100);

        unsigned f = MirrorHid::Frames();
        DWORD now = GetTickCount();

        if (f != lastFrames) {
            lastFrames = f;
            lastFrameAt = now;
            stuckNow = 0;
        } else {
            DWORD stalled = now - lastFrameAt;
            if (stalled > maxStallMs && f > 0) maxStallMs = stalled;
            /* 超过 15 秒没有新帧就是真的出问题了（自愈应该 3~6 秒完成） */
            if (f > 0 && stalled > 15000) stuckNow = 1;
        }

        /* 每 5 秒按一次 NEXT，模拟真实遥控流量 */
        if ((now / 5000) != ((now - 100) / 5000)) {
            MirrorHid::SendKey(1, 0);
            keys++;
        }

        if (now - lastReport >= (DWORD)report_s * 1000) {
            lastReport = now;
            printf("[%5lu ms] frames=%u chunks=%u bad=%u half=%u fails=%u "
                   "keys=%u recoveries=%u kicks=%u wedged=%d recovering=%d "
                   "stall=%lums\n",
                   (unsigned long)(now - t0), MirrorHid::Frames(),
                   MirrorHid::Chunks(), MirrorHid::BadChunks(),
                   MirrorHid::Incomplete(), MirrorHid::Fails(),
                   MirrorHid::KeysSent(), MirrorHid::Recoveries(),
                   MirrorHid::WatchdogKicks(),
                   MirrorHid::Wedged() ? 1 : 0, MirrorHid::Recovering() ? 1 : 0,
                   (unsigned long)(now - lastFrameAt));
            MirrorHid::Snapshot(fb);           /* 保持和 GUI 一样的读法 */
        }
    }

    printf("\n=== RESULT ===\n");
    printf("  duration      %d s\n", total_s);
    printf("  frames        %u (%.1f fps)\n", MirrorHid::Frames(),
           MirrorHid::Frames() * 1000.0 / (GetTickCount() - t0));
    printf("  chunks        %u\n", MirrorHid::Chunks());
    printf("  bad           %u\n", MirrorHid::BadChunks());
    printf("  half          %u\n", MirrorHid::Incomplete());
    printf("  fails         %u (%u timeout)\n", MirrorHid::Fails(),
           MirrorHid::Timeouts());
    printf("  keys          %u\n", MirrorHid::KeysSent());
    printf("  recoveries    %u\n", MirrorHid::Recoveries());
    printf("  watch kicks   %u\n", MirrorHid::WatchdogKicks());
    printf("  max stall     %lu ms\n", (unsigned long)maxStallMs);
    printf("  wedged now    %s\n", MirrorHid::Wedged() ? "YES" : "no");

    int pass = (MirrorHid::Frames() > 0 && MirrorHid::BadChunks() == 0 &&
                !MirrorHid::Wedged() && maxStallMs < 20000);

    MirrorHid::Close();
    timeEndPeriod(1);

    printf("\nRESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
