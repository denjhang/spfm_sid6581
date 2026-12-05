/* cyclefile.cpp - 反复 Open/Close 投屏，验证"切模式"这条路。
 *
 * **为什么需要它**：用户的原话是"GUI 打开投屏模式之后每次都出现那 3 行
 * 文字"（= 永远停在"等第一帧"）。根因在 mirror_hid.cpp 的 Close()：
 *
 *   if (s_thread) { ... }        <-- Open() 里 s_thread 被清成 NULL 了
 *
 * 于是 Close 什么都不做：s_run 还是 1、采集线程还在跑、看门狗还在每 8 秒
 * 给板子做一次端口复位，还掉进 else 分支把 worker 手里的句柄关掉。
 * 切回投屏再开一个 worker，两个采集者抢同一设备 → 帧永远拼不齐。
 *
 * 这个程序就照 GUI 的按钮顺序做：Open → 等帧 → Close → 再来一次。
 * 每一轮都必须重新收到帧，且 fails 必须是 0。GUI 里点按钮走的就是这两
 * 个函数，所以它通就是 GUI 通。
 *
 * 用法: cyclefile <轮数> [每轮最多等几秒]
 */
#include "mirror_hid.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 10;
    int wait_s = argc > 2 ? atoi(argv[2]) : 8;

    setvbuf(stdout, NULL, _IONBF, 0);
    timeBeginPeriod(1);

    printf("=== cyclefile %d rounds ===\n", rounds);

    int pass = 0, fail = 0;
    unsigned char fb[2048];

    for (int i = 1; i <= rounds; i++) {
        std::string err;
        if (!MirrorHid::Open(&err)) {
            printf("[%2d] Open FAILED: %s\n", i, err.c_str());
            fail++;
            Sleep(1500);
            continue;
        }

        /* 等这一轮收齐至少 2 帧；上限 wait_s 秒 */
        DWORD t0 = GetTickCount();
        unsigned frames = 0;
        while ((int)((GetTickCount() - t0) / 1000) < wait_s) {
            Sleep(100);
            frames = MirrorHid::Frames();
            if (frames >= 2) break;
        }

        bool have = MirrorHid::Snapshot(fb);
        DWORD ms = GetTickCount() - t0;

        /* **GUI 里切走的时机往往正撞在一次遥控写之后。**
         *
         * 这是最狠的一步：入队一个 NEXT，等一小会儿让采集线程把它写出去
         * （SET_REPORT 在这块板子上会挂住不返回），然后立刻 Close。
         * 上一版就是死在这里：Close 强杀了卡在写里的线程、关掉句柄，
         * 但没复位端口，于是设备 EP0 留着半截事务，下一次进投屏只能收到
         * 头几个 chunk 就再也不动 —— 用户看到的就是永远"等第一帧"。
         */
        bool keyOk = MirrorHid::SendKey(1 /* NEXT */, 0);
        Sleep(120);

        /* Close 必须快（切模式不能冻 UI），且不能留残线程 */
        DWORD c0 = GetTickCount();
        MirrorHid::Close();
        DWORD closeMs = GetTickCount() - c0;

        bool ok = (frames >= 2) && have && closeMs < 2500;
        printf("[%2d] frames=%u in %lu ms  snapshot=%s  key=%s  close=%lu ms  "
               "fails=%u recoveries=%u -> %s\n",
               i, frames, (unsigned long)ms, have ? "yes" : "no",
               keyOk ? "queued" : "no",
               (unsigned long)closeMs, MirrorHid::Fails(),
               MirrorHid::Recoveries(), ok ? "OK" : "BAD");
        if (ok) pass++; else fail++;

        /* 模拟用户在界面上停一会儿再切回来 */
        Sleep(800);
    }

    MirrorHid::Close();
    timeEndPeriod(1);

    printf("\nRESULT: %s   (%d ok / %d bad)\n",
           fail == 0 && pass == rounds ? "PASS" : "FAIL", pass, fail);
    return (fail == 0 && pass == rounds) ? 0 : 1;
}
