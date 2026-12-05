/* swprobe.cpp - 验证"长按 SW"这条路径：板上的按住进度条到底出不出来。
 *
 * 用户的抱怨："长按回车键还看不见屏幕底下的动画条。"
 *
 * 现象的直接原因（2026-12-05 查到）：LUMEN 的进度条读的是**电平**
 * （lm_keys_hold -> keys.stable），而遥控原来只推"按下/松开"两个离散
 * 事件，板上从来没有"正在按住"这个状态 ⇒ 进度永远是 0。
 *
 * 修法：主机按下时发 CMD_UI_SW level=1、松开发 0，板上 port_keys() 把它
 * 和物理按键 OR 起来，交给同一条状态机。
 *
 * 这个工具就是验收：
 *   1. 基线：没按键时，底部那一行（LM_H-1）中心附近不能有长亮条
 *   2. 按住 1.5 秒，期间采样：底部中心亮起的像素数必须明显增加
 *   3. 松开后回到基线
 *
 * 判据故意用"底部那一行的像素数"而不是图片比对：进度条是
 * lm_ui.c render() 里 lm_hline(g, LM_W/2 - w/2, LM_H - 1, w)，画在**最后
 * 一行**，XOR 模式。数这一行的亮点是最直接的证据。
 *
 * 用法: swprobe [按住秒数]     默认 1.5
 */
#include "mirror_hid.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

/* 2 位深灰度噪声：即使底部本来就有一行界面，我们看的是**变化量** */

static unsigned char s_fb[2048];

/* 进度条画在"屏幕底边"——但屏幕是旋转过的（板上默认 --rot=90），
 * 90° 时底边在帧缓冲里是**左边那一列**。所以四条边都数一遍，取最大：
 * 只要有一条边明显变长，就是进度条在长。 */
static int edge_lit(const unsigned char *fb, int edge)
{
    int n = 0;
    for (int i = 0; i < 128; i++) {
        int x, y;
        switch (edge) {
        case 0: x = i;   y = 127; break;   /* 下 */
        case 1: x = i;   y = 0;   break;   /* 上 */
        case 2: x = 0;   y = i;   break;   /* 左 */
        default:x = 127; y = i;   break;   /* 右 */
        }
        n += (fb[(y >> 3) * 128 + x] >> (y & 7)) & 1;
    }
    return n;
}

/* 四条边的中点那 64 个像素（进度条从中点向两边长） */
static int edge_center_lit(const unsigned char *fb, int edge)
{
    int n = 0;
    for (int i = 32; i < 96; i++) {
        int x, y;
        switch (edge) {
        case 0: x = i;   y = 127; break;
        case 1: x = i;   y = 0;   break;
        case 2: x = 0;   y = i;   break;
        default:x = 127; y = i;   break;
        }
        n += (fb[(y >> 3) * 128 + x] >> (y & 7)) & 1;
    }
    return n;
}

/* 取四条边里"中点最亮"的那一条 —— 就是进度条所在的那条 */
static int bar_pixels(const unsigned char *fb, int *which)
{
    int best = -1, bi = 0;
    for (int e = 0; e < 4; e++) {
        int v = edge_center_lit(fb, e);
        if (v > best) { best = v; bi = e; }
    }
    if (which) *which = bi;
    return best;
}

int main(int argc, char **argv)
{
    double hold_s = argc > 1 ? atof(argv[1]) : 1.5;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== swprobe hold %.2f s ===\n", hold_s);

    std::string err;
    if (!MirrorHid::Open(&err)) {
        printf("Open failed: %s\n", err.c_str());
        return 1;
    }

    unsigned char fb[2048];
    DWORD t0 = GetTickCount();
    while (!MirrorHid::Snapshot(fb) && GetTickCount() - t0 < 8000) Sleep(50);
    Sleep(800);

    /* 基线：取 5 次采样里的最大值（界面本身可能有点动静） */
    int base = 0;
    for (int i = 0; i < 5; i++) {
        if (MirrorHid::Snapshot(fb)) {
            int v = bar_pixels(fb, 0);
            printf("  baseline sample %d: longest edge-center run = %d\n", i, v);
            if (v > base) base = v;
        }
        Sleep(120);
    }
    printf("  baseline max = %d\n", base);

    /* 按住 */
    printf("  press SW (SendSw(1))...\n");
    if (!MirrorHid::SendSw(1)) {
        printf("SendSw(1) refused\n");
        MirrorHid::Close();
        return 1;
    }

    int peak = 0;
    DWORD ps = GetTickCount();
    while ((GetTickCount() - ps) < (DWORD)(hold_s * 1000)) {
        if (MirrorHid::Snapshot(fb)) {
            int v = bar_pixels(fb, 0);
            if (v > peak) peak = v;
            printf("    t+%3lu ms  edge-center run = %d\n",
                   (unsigned long)(GetTickCount() - ps), v);
        }
        Sleep(100);
    }

    printf("  peak while held = %d\n", peak);

    /* 松开 */
    MirrorHid::SendSw(0);
    Sleep(1200);

    int after = 0;
    for (int i = 0; i < 4; i++) {
        if (MirrorHid::Snapshot(fb)) {
            int v = bar_pixels(fb, 0);
            if (v > after) after = v;
        }
        Sleep(150);
    }
    printf("  after release = %d\n", after);

    printf("\n=== RESULT ===\n");
    printf("  baseline   %d\n", base);
    printf("  held peak  %d\n", peak);
    printf("  released   %d\n", after);
    printf("  sw sent    %u\n", MirrorHid::SwSent());

    /* 进度条是 128 像素宽、长到一半就 64 个像素；要求至少多亮 8 个才算
     * "看得见"，同时松开后必须回落。 */
    bool grew = (peak >= base + 8);
    bool fell = (after < peak - 4);

    MirrorHid::Close();
    timeEndPeriod(1);

    printf("  grew=%d fell=%d\n", (int)grew, (int)fell);
    printf("\nRESULT: %s\n", (grew && fell) ? "PASS" : "FAIL");
    return (grew && fell) ? 0 : 1;
}
