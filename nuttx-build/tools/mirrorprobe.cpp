/* mirrorprobe.cpp - 无头验证投屏，**链接 GUI 用的同一份 mirror_hid.cpp**
 *
 * 为什么这个才是真测试：
 *
 * 之前我用 t.exe 测，那份是另写的拼帧代码 —— 它收到 46 帧只能证明
 * 板子在吐数据，证明不了 GUI 那条路能收到。用户拿到的 GUI 是 frames=0。
 *
 * 这个程序 include 的就是 src/mirror/mirror_hid.cpp，和 OledSimulator.exe
 * 编进去的是同一个文件、同一个 Open/Poll/Snapshot。它收到帧，GUI 就一定
 * 收到帧；它收不到，GUI 就收不到。
 *
 * 输出：
 *   frames / chunks / bad / half / fails 统计
 *   每收到一帧就落一张 shot_XX.png（128x128 真实像素）
 *   帧缓冲全黑计数（区分"收到数据"和"收到真画面"）
 *
 * 退出码：0 = 收到至少一帧且非全黑；1 = 失败
 */
#include "mirror_hid.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

extern "C" int png_write_rgba(const char *path, const unsigned char *rgba,
                              int w, int h);

int main(int argc, char **argv)
{
    int seconds = (argc > 1) ? atoi(argv[1]) : 10;
    int do_keys = (argc > 2) ? atoi(argv[2]) : 1;

    std::string err;
    printf("[1] MirrorHid::Open()...\n");
    if (!MirrorHid::Open(&err)) {
        printf("    FAILED: %s\n", err.c_str());
        return 1;
    }
    printf("    ok, device open\n");

    MirrorHid::SetGetsPerPoll(54);   /* 一帧 54 个 chunk，一次要满 */

    unsigned char fb[2048];
    unsigned char rgba[128 * 128 * 4];

    unsigned lastFrames = 0;
    int shots = 0;
    int blank = 0;
    int nonblank = 0;

    printf("[2] polling %d s...\n", seconds);

    /* 遥控：每 3 s 发一次 NEXT，验证"发键之后画面确实换了"。
     * 这里用的是 GUI 里同一个 MirrorHid::SendKey，所以它通 GUI 就通。 */
    unsigned keysSent = 0, keysChanged = 0;
    DWORD nextKeyAt = GetTickCount() + 2500;
    unsigned framesAtKey = 0;

    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < (DWORD)seconds * 1000) {
        Sleep(50);

        if (do_keys && GetTickCount() >= nextKeyAt && keysSent < 3) {
            if (MirrorHid::SendKey(1 /* NEXT */, 0)) {
                keysSent++;
                framesAtKey = MirrorHid::Frames();
                printf("    [%lu ms] 发键 NEXT #%u\n",
                       (unsigned long)(GetTickCount() - t0), keysSent);
                nextKeyAt = GetTickCount() + 3000;
            }
        }

        unsigned f = MirrorHid::Frames();
        if (f == lastFrames) continue;
        lastFrames = f;

        if (keysSent && f > framesAtKey && keysChanged < keysSent) {
            keysChanged++;
            printf("    [%lu ms] 发键后画面已更新（%u 帧）\n",
                   (unsigned long)(GetTickCount() - t0), f - framesAtKey);
            framesAtKey = f;
        }

        if (!MirrorHid::Snapshot(fb)) continue;

        /* 判空：2048 字节全 0 就是没画面 */
        int allZero = 1;
        for (int i = 0; i < 2048; i++) {
            if (fb[i]) { allZero = 0; break; }
        }
        if (allZero) blank++; else nonblank++;

        /* 落 PNG：最多 5 张，够看内容也够对比 */
        if (shots < 5) {
            for (int y = 0; y < 128; y++) {
                for (int x = 0; x < 128; x++) {
                    int on = (fb[(y >> 3) * 128 + x] >> (y & 7)) & 1;
                    unsigned char *p = rgba + (y * 128 + x) * 4;
                    if (on) { p[0]=0xD0; p[1]=0xEE; p[2]=0xFF; p[3]=255; }
                    else    { p[0]=0x08; p[1]=0x0E; p[2]=0x14; p[3]=255; }
                }
            }
            char path[64];
            snprintf(path, sizeof(path), "shot_%02d.png", shots);
            if (png_write_rgba(path, rgba, 128, 128) == 0) {
                printf("    frame #%u -> %s%s\n", f, path,
                       allZero ? "  (BLANK!)" : "");
                shots++;
            }
        }
    }

    printf("\n[3] result\n");
    printf("    frames   %u\n", MirrorHid::Frames());
    printf("    chunks   %u\n", MirrorHid::Chunks());
    printf("    bad      %u\n", MirrorHid::BadChunks());
    printf("    half     %u\n", MirrorHid::Incomplete());
    printf("    fails    %u (%u timeout)\n",
           MirrorHid::Fails(), MirrorHid::Timeouts());
    printf("    blank    %d / nonblank %d\n", blank, nonblank);
    printf("    png      %d\n", shots);
    printf("    keys     %u sent (%u 有画面更新), KeysSent()=%u\n",
           keysSent, keysChanged, MirrorHid::KeysSent());

    MirrorHid::Close();

    if (MirrorHid::Frames() == 0) {
        printf("\nRESULT: FAIL - 一帧都没收到\n");
        return 1;
    }
    if (nonblank == 0) {
        printf("\nRESULT: FAIL - 收到帧但全是空白\n");
        return 1;
    }
    if (do_keys && keysSent && keysChanged == 0) {
        printf("\nRESULT: FAIL - 发了键但画面没变（遥控不通）\n");
        return 1;
    }
    printf("\nRESULT: PASS - 收到 %u 帧，%d 帧有真实内容，%d 张 PNG，遥控 %u/%u\n",
           MirrorHid::Frames(), nonblank, shots, keysChanged, keysSent);
    return 0;
}
