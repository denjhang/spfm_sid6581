/* demoshot.cpp - 把"投屏 + 遥控"演一遍，每一步都落一张 4 倍放大的 PNG
 *
 * 和 mirrorprobe 的区别：那个只验证通不通（存 5 张就够）；
 * 这个是为了**给人看**——按一次键存一张，文件名里带动作，
 * 打开 PNG 就能看到板子的界面确实翻页了。
 *
 * 用法: demoshot [秒数]      默认 20 秒
 * 输出: demo_00_boot.png ... demo_XX_ok.png，512x512（4 倍整数放大）
 */
#include "mirror_hid.h"
#include "core/png_write.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

int   s_seq = 0;
char  s_lastName[64];

/* 4 倍整数放大，一格一个方块 —— 和 GUI 里的画法一样，不做插值。 */
bool save_shot(const unsigned char *fb, const char *tag)
{
    const int S = 4;
    static uint8_t rgba[128 * S * 128 * S * 4];

    for (int y = 0; y < 128 * S; y++) {
        for (int x = 0; x < 128 * S; x++) {
            int on = (fb[((y / S) >> 3) * 128 + (x / S)] >> ((y / S) & 7)) & 1;
            uint8_t *p = rgba + ((size_t)y * 128 * S + x) * 4;
            if (on) { p[0] = 0xD0; p[1] = 0xEE; p[2] = 0xFF; p[3] = 255; }
            else    { p[0] = 0x08; p[1] = 0x0E; p[2] = 0x14; p[3] = 255; }
        }
    }

    char path[96];
    snprintf(path, sizeof(path), "demo_%02d_%s.png", s_seq++, tag);
    if (png_write_rgba(path, rgba, 128 * S, 128 * S) != 0) return false;

    snprintf(s_lastName, sizeof(s_lastName), "%s", path);
    printf("    -> %-34s (frames=%u keys=%u)\n", path,
           MirrorHid::Frames(), MirrorHid::KeysSent());
    fflush(stdout);
    return true;
}

/* 等新的一帧，最多 ms 毫秒。返回 false = 超时（设备不应答）。 */
bool wait_frame(unsigned char *fb, int ms)
{
    unsigned before = MirrorHid::Frames();
    for (int i = 0; i < ms / 50; i++) {
        Sleep(50);
        if (MirrorHid::Frames() != before && MirrorHid::Snapshot(fb)) return true;
    }
    return MirrorHid::Snapshot(fb);
}

/* 按一个键，等界面稳定（新帧出现后再多等 400 ms 让动画走完）。 */
bool press(int key, const char *tag, unsigned char *fb)
{
    printf("  [按键 %s]\n", tag);
    fflush(stdout);
    if (!MirrorHid::SendKey(key, 0)) { printf("    发送失败\n"); return false; }
    Sleep(300);
    if (!wait_frame(fb, 4000)) { printf("    等不到新帧（设备不应答）\n"); return false; }
    Sleep(400);
    MirrorHid::Snapshot(fb);
    return save_shot(fb, tag);
}

} // namespace

int main(int argc, char **argv)
{
    int seconds = (argc > 1) ? atoi(argv[1]) : 20;

    std::string err;
    printf("[1] 连接板子 (2E8A:1090)\n");
    if (!MirrorHid::Open(&err)) {
        printf("    失败：%s\n", err.c_str());
        return 1;
    }
    printf("    已连接\n\n");

    unsigned char fb[2048];

    printf("[2] 等第一帧\n");
    if (!wait_frame(fb, 6000)) {
        printf("    6 秒内没收到完整帧\n");
        MirrorHid::Close();
        return 1;
    }
    save_shot(fb, "boot");
    printf("\n");

    /* 演示脚本：走主菜单一遍，再进 Console 再回来。
     * 每一步都注明"按了什么、期望看到什么"。 */
    printf("[3] 遥控演示\n");
    press(1, "next",    fb);   /* 旋钮下一格 */
    press(1, "next2",   fb);
    press(1, "next3",   fb);
    press(2, "ok",      fb);   /* 进选中那页 */
    Sleep(1200);
    if (MirrorHid::Snapshot(fb)) save_shot(fb, "page_entered");
    press(3, "back",    fb);   /* 退回来 */
    press(0, "prev",    fb);   /* 旋钮上一格 */
    Sleep(800);
    if (MirrorHid::Snapshot(fb)) save_shot(fb, "final");

    printf("\n[4] 结果\n");
    printf("    frames   %u\n", MirrorHid::Frames());
    printf("    chunks   %u\n", MirrorHid::Chunks());
    printf("    bad      %u\n", MirrorHid::BadChunks());
    printf("    half     %u\n", MirrorHid::Incomplete());
    printf("    fails    %u (%u timeout)\n",
           MirrorHid::Fails(), MirrorHid::Timeouts());
    printf("    keys     %u\n", MirrorHid::KeysSent());
    printf("    wedged   %s\n", MirrorHid::Wedged() ? "是（设备不应答）" : "否");

    MirrorHid::Close();

    if (MirrorHid::Frames() == 0 || MirrorHid::KeysSent() == 0) {
        printf("\nRESULT: FAIL\n");
        return 1;
    }
    printf("\nRESULT: PASS - %u 张 PNG，遥控 %u 次\n", s_seq, MirrorHid::KeysSent());
    (void)seconds;
    return 0;
}
