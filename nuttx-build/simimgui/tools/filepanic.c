/* filepanic.c - 反复切文件，逼出崩溃（headless，不开窗口不出声）
 *
 * 用户报：进文件列表后频繁切文件会闪退，怀疑是新增的
 * host_player_play_file_at() / publish_file_list() 那条链。
 *
 * 这个程序走的就是那条链：open -> play_file_at(各种下标) -> skip_file(±1)
 * -> 每轮都读一遍宿主侧状态，任何越界/空指针都会立刻崩在这里。
 *
 * 引擎用替身（engine_stub），所以不发声、不生成样本。
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "host_player.h"
#include "host_sidstate.h"
#include "host_engine_stub.h"

/* 板端 op 是 MSHM_NAV_FILE，主机侧落到这个函数。 */
extern void host_player_skip_file(int delta);
#include "mirror_shm.h"

int main(int argc, char **argv)
{
    struct mshm_s *shm;
    int rounds = (argc > 2) ? atoi(argv[2]) : 400;
    int i;

    if (argc < 2) {
        fprintf(stderr, "usage: %s song.sid [rounds]\n", argv[0]);
        return 2;
    }

    host_sidstate_init();
    host_engine_stub_reset();

    if (host_player_open(argv[1], 0) != 0) {
        fprintf(stderr, "open failed\n");
        return 1;
    }

    shm = host_sidstate_get();

    for (i = 0; i < rounds; i++) {
        int n;

        Sleep(30);

        n = (int)shm->file_list_n;

        /* 模拟"转轮移光标 + 短按确认"：下标在 0..n-1 里来回跳，
         * 同时混着按"下一首/上一首"。新增功能走的就是这两条路。 */
        if (n > 0) {
            int idx = i % n;

            host_player_play_file_at(idx);
            Sleep(20);
            host_player_play_file_at((idx + 1) % n);
            Sleep(20);
            host_player_skip_file((i & 1) ? 1 : -1);
        }

        /* 顺便也切子曲，两个列表混用 —— 状态机在同一个 status_t 里 */
        if ((i % 5) == 0)
            host_player_play_subsong(i % 3);

        /* 每轮读一遍：越界/脏数据会当场炸在这里 */
        {
            int k;
            volatile int acc = 0;

            acc += (int)shm->file_list_n;
            acc += (int)shm->sub_n;
            acc += (int)shm->tune_format;
            acc += (int)shm->tune_speed;
            acc += (int)shm->sid_chip_n;

            for (k = 0; k < MSHM_SID_CHIPS; k++)
                acc += (int)shm->sid_chip_model[k];

            for (k = 0; k < MSHM_FILE_SLOTS; k++)
                acc += (int)(unsigned char)shm->file_name[k][0];

            for (k = 0; k < MSHM_SUB_SLOTS; k++)
                acc += (int)(unsigned char)shm->sub_name[k][0];

            if (acc == 0x7fffffff) printf("unreachable\n");
        }
    }

    host_player_stop();
    printf("done, rounds=%d, opens=%d closes=%d\n",
           rounds, host_engine_stub_opens(), host_engine_stub_closes());
    return 0;
}
