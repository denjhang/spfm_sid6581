// Standalone PC regression. Use an isolated directory containing R-Type.sid
// and Robots.sid. Link wrappers count successful opens and real audio fills.
#include <windows.h>
#include <cstdio>
#include "mirror_shm.h"
#include "oled/host_player.h"
#include "oled/host_sidstate.h"
#include "oled/host_audio.h"

static volatile LONG starts, fills, short_fills;
static DWORD epoch;
extern "C" int __real_host_audio_open(int, void *);
extern "C" size_t __real_host_engine_fill_stereo(short *, size_t);
extern "C" int __wrap_host_audio_open(int backend, void *window) {
    int result = __real_host_audio_open(backend, window);
    if (!result) {
        InterlockedIncrement(&starts);
        printf("  audio start %ld at %lu ms\n", starts, GetTickCount() - epoch);
    }
    return result;
}
extern "C" size_t __wrap_host_engine_fill_stereo(short *out, size_t frames) {
    size_t n = __real_host_engine_fill_stereo(out, frames);
    if (n != frames) InterlockedIncrement(&short_fills);
    InterlockedIncrement(&fills);
    return n;
}

static bool verify(const char *action, int file, int sub, int expected) {
    auto *m = host_sidstate_get();
    for (int i = 0; i < 400 && (starts < expected || m->file_cur != file ||
             m->subsong_cur != sub); ++i) Sleep(10);
    LONG previous = fills;
    Sleep(850);
    printf("%s file=%d sub=%d opens=%u audio=%ld fills=%ld short=%ld\n",
           action, m->file_cur, m->subsong_cur, (unsigned)m->file_seq,
           starts, fills - previous, short_fills);
    return m->file_list_n == 2 && m->file_cur == file && m->subsong_cur == sub &&
           m->file_seq == (unsigned)expected && starts == expected &&
           fills > previous && !short_fills && host_audio_is_open();
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    host_sidstate_init();
    epoch = GetTickCount();
    bool ok = true;
    for (int i = 1; i <= 2; ++i) {
        if (host_player_open(argv[i], 0)) return 2;
        host_sidstate_request_player();
        ok &= verify("PC click", i, 1, i);
    }
    auto *m = host_sidstate_get();
    mshm_nav_push(m, MSHM_NAV_FILE_AT, 0);
    host_player_pump_nav();
    ok &= verify("file list", 1, 1, 3);
    mshm_nav_push(m, MSHM_NAV_FILE, 1);
    host_player_pump_nav();
    ok &= verify("hold+turn", 2, 1, 4);
    mshm_nav_push(m, MSHM_NAV_PLAY, 1);
    host_player_pump_nav();
    ok &= verify("subsong", 2, 2, 5);
    host_player_stop();
    return ok ? 0 : 1;
}
