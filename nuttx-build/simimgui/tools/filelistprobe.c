/* filelistprobe.c - 验证"从 ImGui 文件浏览器切曲后，OLED 文件列表的
 * file_cur / file_list_n 有没有跟着变"。不开声卡、不开窗口。
 *
 * 用法: filelistprobe.exe a.sid b.sid [c.sid ...]
 * 每首打开后等 300 ms（play_loop 已经把 publish_* 跑完），打印
 * shm 里的 file_cur / file_n / file_list_n 以及列表内容。
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "host_player.h"
#include "host_sidstate.h"
#include "host_engine_stub.h"
#include "mirror_shm.h"

int main(int argc, char **argv)
{
    int i, k;

    if (argc < 3) {
        fprintf(stderr, "usage: %s a.sid b.sid ...\n", argv[0]);
        return 2;
    }

    host_engine_stub_reset();
    host_sidstate_init();

    for (i = 1; i < argc; i++) {
        const struct mshm_s *shm;

        host_player_open(argv[i], 0);
        Sleep(400);                     /* 让 play_loop 跑完 publish_* */

        shm = host_sidstate_get();
        printf("[%d] %s\n", i, argv[i]);
        printf("    title='%s' dir='%s'\n", (const char *)shm->title,
               (const char *)shm->dirname);
        printf("    file_cur=%u file_n=%u  file_list_n=%u  opens=%d\n",
               shm->file_cur, shm->file_n, shm->file_list_n,
               host_engine_stub_opens());
        for (k = 0; k < shm->file_list_n && k < 8; k++)
            printf("      %2d %-30s%s\n", k + 1, (const char *)shm->file_name[k],
                   (k + 1 == (int)shm->file_cur) ? "   <= cur" : "");
        host_player_stop();
    }
    return 0;
}
