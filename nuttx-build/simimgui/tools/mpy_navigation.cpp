// Hardware integration test. Use a folder with two .sid files, first with >=2 subsongs.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "mirror/mpy_link.h"
#include "mirror_shm.h"
#include "oled/host_player.h"
#include "oled/host_sidstate.h"

static unsigned busy, ready, starved;
static unsigned char fb[2048];
static void pump(int ms) {
    DWORD start = GetTickCount();
    while (GetTickCount() - start < (DWORD)ms) {
        int result = MpyLink::Poll(fb);
        if (result < 0) throw "CDC disconnected";
        if (result && (MpyLink::OutputFlags() & 8)) {
            if (MpyLink::OutputFlags() & 0x40) ++ready; else ++busy;
            if (MpyLink::OutputFlags() & 0x20) ++starved;
        }
        if (MpyLink::OutputFlags() & 0x10) throw "Slot failure";
        host_player_pump_nav();
        Sleep(1);
    }
}

static void expect(int file, int sub) {
    auto *s = host_sidstate_get();
    for (int i = 0; i < 30 && (s->file_cur != file || s->subsong_cur != sub); i++) pump(100);
    pump(300);
    for (int i = 0; i < 15 && MpyLink::Hardware() && !(MpyLink::OutputFlags() & 8); ++i)
        pump(100);
    printf("output=%02x file=%d/%d sub=%d/%d nav=%u opens=%u %s\n", MpyLink::OutputFlags(),
           s->file_cur, s->file_list_n, s->subsong_cur, s->sub_n, (unsigned)s->nav_in,
           (unsigned)s->file_seq, s->title);
    // The player publishes the directory once per successful engine open.
    if (s->file_seq != 1 + s->nav_in) throw "Extra or missing track start";
    if (MpyLink::Hardware() && !(MpyLink::OutputFlags() & 8)) throw "DMA not running";
    if (s->file_cur != file || s->subsong_cur != sub || s->file_list_n != 2)
        throw "Unexpected song";
}

static void press(int ms) {
    MpyLink::Switch(true);
    pump(ms);
    MpyLink::Switch(false);
    pump(250);
}

int main(int argc, char **argv) {
    if (argc < 3 || argc > 4) return 2;
    host_sidstate_init();
    MpyLink::Select(atoi(argv[1]));
    std::string err;
    if (!MpyLink::Open(&err)) { puts(err.c_str()); return 2; }
    int status = 0;
    timeBeginPeriod(1);
    try {
        if (!strcmp(argv[2], "--idle")) {
            pump(1400);
            auto *state = host_sidstate_get();
            if (state->file_seq || !state->unix_time ||
                std::abs(std::difftime(std::time(nullptr), state->unix_time)) > 1)
                throw "Clock not synchronized while idle";
            printf("idle utc=%u offset=%d opens=%u\n", (unsigned)state->unix_time,
                   (int)state->tz_off_min, (unsigned)state->file_seq);
            FILE *out = fopen("mpy_idle.bin", "wb");
            if (!out) throw "Cannot save idle capture";
            fwrite(fb, 1, sizeof(fb), out);
            fclose(out);
            MpyLink::Close();
            timeEndPeriod(1);
            return 0;
        }
        if (host_player_open(argv[2], 0)) throw "Failed to open SID";
        pump(2300);
        if (argc == 4 && !strcmp(argv[3], "--list")) {
            press(750);
            pump(900);
            auto *s = host_sidstate_get();
            for (int i = 0; i < s->file_list_n; ++i) printf("%s\n", s->file_name[i]);
            FILE *out = fopen("mpy_files.bin", "wb");
            if (!out) throw "Cannot save OLED capture";
            fwrite(fb, 1, sizeof(fb), out);
            fclose(out);
            printf("mirror=%.1f display=%.1f\n", MpyLink::MirrorRate(), MpyLink::DisplayRate());
            host_player_stop();
            MpyLink::Close();
            timeEndPeriod(1);
            return 0;
        }
        expect(1, 1);
        if (argc == 4) {
            int start = host_sidstate_get()->elapsed_s;
            int seconds = atoi(argv[3]);
            pump(seconds * 1000);
            int elapsed = host_sidstate_get()->elapsed_s - start;
            printf("clock=%d/%d ready=%u busy=%u starved=%u\n", elapsed, seconds, ready, busy, starved);
            printf("mirror=%.1f display=%.1f\n", MpyLink::MirrorRate(), MpyLink::DisplayRate());
            if (abs(elapsed - seconds) > 1 || starved) throw "Timing failure";
        }
        MpyLink::Key(1); pump(300); expect(1, 1);
        press(160); expect(1, 2);
        press(750);
        MpyLink::Key(1); pump(300); expect(1, 2);
        press(160); expect(2, 1);
        if (MpyLink::Hardware()) pump(500);
        MpyLink::Switch(true); pump(130);
        MpyLink::Key(1); pump(150);
        MpyLink::Switch(false); pump(300); expect(1, 1);
        if (host_sidstate_get()->nav_in != 3) throw "Extra or missing navigation";
        // A new short press must still work after the suppressed release.
        MpyLink::Key(0); pump(200);
        MpyLink::Key(1); pump(200); expect(1, 1);
        press(160); expect(2, 1);
        if (host_sidstate_get()->nav_in != 4) throw "Short press lost after hold";
    } catch (const char *why) {
        puts(why);
        status = 1;
    }
    host_player_stop();
    MpyLink::Close();
    timeEndPeriod(1);
    return status;
}
