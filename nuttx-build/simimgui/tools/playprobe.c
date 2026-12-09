/* playprobe.c - 验证"点一次只播一遍"，不开窗口、不出声
 *
 * 用户报的现象：点一个 .sid，第一遍只响 0.2 秒就停，然后又从头完整播
 * 一遍。怀疑是 host_player_open() 写进去的 s_pending_subsong 没人清，
 * play_loop 的 100 ms 轮询把它当成"用户要求换子曲"，于是刚打开的那首
 * 被关掉重开。
 *
 * 这个程序不碰声卡：它把 host_engine 的输出直接扔掉，只数
 * "host_engine_open 被调了几次"。一次点击应该只有 1 次 open。
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "host_player.h"
#include "host_sidstate.h"
#include "host_engine_stub.h"

int main(int argc, char **argv)
{
    int t, opens0, opens1;

    if (argc < 2) {
        fprintf(stderr, "usage: %s song.sid [seconds]\n", argv[0]);
        return 2;
    }

    host_engine_stub_reset();

    if (host_player_open(argv[1], 0) != 0) {
        fprintf(stderr, "open failed\n");
        return 1;
    }

    /* 等 play_loop 进入第一次 open */
    for (t = 0; t < 200 && host_engine_stub_opens() == 0; t++)
        Sleep(10);

    opens0 = host_engine_stub_opens();
    printf("after click: opens=%d\n", opens0);

    /* 观察 1.5 s —— 足够复现"0.2 秒后重开" */
    Sleep(1500);
    opens1 = host_engine_stub_opens();
    printf("1.5 s later: opens=%d\n", opens1);

    host_player_stop();
    Sleep(200);

    if (opens0 != 1) {
        printf("FAIL: 点击时应只 open 1 次，实际 %d\n", opens0);
        return 1;
    }
    if (opens1 != 1) {
        printf("FAIL: 1.5 s 内又重开了 %d 次（应保持 1）\n", opens1);
        return 1;
    }

    printf("PASS: 一次点击只播一遍\n");
    return 0;
}
