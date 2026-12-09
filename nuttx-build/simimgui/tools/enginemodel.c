/* enginemodel.c - 走真正的 host_engine_open，读它实际选中的模型
 *
 * 不调用 host_engine_fill()，所以不生成任何样本、不写任何文件。
 */
#include <stdio.h>
#include <string.h>

#include "host_sidengine.h"

static const char *nm(int m)
{
    return m < 0 ? "?" : m ? "8580" : "6581";
}

int main(int argc, char **argv)
{
    char err[256] = { 0 };
    int  modes[3] = { -1, 0, 1 };
    int  i;

    if (argc < 2) { fprintf(stderr, "usage: %s song.sid\n", argv[0]); return 2; }

    for (i = 0; i < 3; i++) {
        if (host_engine_open(argv[1], 0, 44100, modes[i], err, sizeof err) != 0) {
            printf("open(%d): %s\n", modes[i], err);
            return 1;
        }
        printf("mode=%-2d  header=%-4s  selected=%-4s\n",
               modes[i], nm(host_engine_header_model()), nm(host_engine_model()));
        host_engine_close();
    }
    return 0;
}
