/* simrender.c - 把 host_sidengine 的输出写成 wav，用来和 lsfpref.exe 对比
 *
 * 目的只有一个：证明模拟器里听到的声音和原版参考渲染是同一份样本，
 * 而不是"看着像对"。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_sidengine.h"

static void wav_header(FILE *f, unsigned rate, unsigned frames)
{
    unsigned char h[44];
    unsigned data = frames * 2;

    memset(h, 0, 44);
    memcpy(h, "RIFF", 4);
    h[4] = (unsigned char)((36 + data) & 0xFF);
    h[5] = (unsigned char)(((36 + data) >> 8) & 0xFF);
    h[6] = (unsigned char)(((36 + data) >> 16) & 0xFF);
    h[7] = (unsigned char)(((36 + data) >> 24) & 0xFF);
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16; h[20] = 1; h[22] = 1;
    h[24] = (unsigned char)(rate & 0xFF);
    h[25] = (unsigned char)((rate >> 8) & 0xFF);
    h[26] = (unsigned char)((rate >> 16) & 0xFF);
    h[27] = (unsigned char)((rate >> 24) & 0xFF);
    {
        unsigned br = rate * 2;
        h[28] = (unsigned char)(br & 0xFF);
        h[29] = (unsigned char)((br >> 8) & 0xFF);
        h[30] = (unsigned char)((br >> 16) & 0xFF);
        h[31] = (unsigned char)((br >> 24) & 0xFF);
    }
    h[32] = 2; h[34] = 16;
    memcpy(h + 36, "data", 4);
    h[40] = (unsigned char)(data & 0xFF);
    h[41] = (unsigned char)((data >> 8) & 0xFF);
    h[42] = (unsigned char)((data >> 16) & 0xFF);
    h[43] = (unsigned char)((data >> 24) & 0xFF);
    fwrite(h, 1, 44, f);
}

int main(int argc, char **argv)
{
    char  err[256] = { 0 };
    FILE *out;
    short buf[4096];
    long long written = 0;
    long long want;
    double seconds = (argc > 3) ? atof(argv[3]) : 10.0;

    if (argc < 3) {
        fprintf(stderr, "usage: %s song.sid out.wav [seconds]\n", argv[0]);
        return 1;
    }

    if (host_engine_open(argv[1], 0, 44100, 0, err, sizeof err) != 0) {
        fprintf(stderr, "open: %s\n", err);
        return 1;
    }

    out = fopen(argv[2], "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }

    wav_header(out, 44100, 0);

    want = (long long)(seconds * 44100.0);
    while (written < want) {
        size_t n = host_engine_fill(buf, 4096);
        if (n == 0) break;
        if (written + (long long)n > want) n = (size_t)(want - written);
        fwrite(buf, 2, n, out);
        written += (long long)n;
    }

    fclose(out);

    {
        FILE *fix = fopen(argv[2], "r+b");
        if (fix) { wav_header(fix, 44100, (unsigned)written); fclose(fix); }
    }

    host_engine_close();
    printf("frames=%lld (%.3f s)\n", written, (double)written / 44100.0);
    return 0;
}
