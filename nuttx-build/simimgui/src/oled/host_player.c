/* host_player.c - 模拟器里的播放器：libsidplayfp 驱动，喂给 host_sidstate
 *
 * ## 它在这条链上的位置
 *
 *   打开 .sid
 *     -> sid_song_probe()      曲名 / 子曲数（不跑 6502，瞬间返回）
 *     -> sid_lsfp_stream_open() 真 6502 + VIC + CIA（libsidplayfp）
 *     -> 每帧 sid_lsfp_stream_next() 拿到这一帧的 $D400..$D41F 写
 *     -> host_sidstate_write()  写进模拟器那块"板端共享内存"
 *     -> oled_ui.c 的 Status 页读它，画 88 键钢琴 / $D418 音量条 / 曲名
 *
 * 也就是说：**模拟器里屏幕上看到的钢琴，是真曲子驱动出来的**，
 * 不是随机动画。这条链和上板之后（rpfm_rxreport 写 sid_reg）是同一条，
 * 只是"谁写寄存器"从 HID 换成了本机的 libsidplayfp。
 *
 * ## 为什么单独一个线程
 *
 * sid_lsfp_stream_next() 一帧要跑 6502 + VIC + CIA，几十微秒到几毫秒；
 * 而 ImGui 每帧只有十几毫秒预算。放主线程会掉帧，所以独立线程 + Sleep
 * 到帧边界（和板上 Core 1 的思路一致：算得快就睡，不忙等）。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <windows.h>
#include <process.h>

#include "host_player.h"
#include "host_sidstate.h"
#include "host_audio.h"

#include "sid_lsfp.h"
#include "sid_rsid.h"

static volatile int      s_run;
static volatile int      s_pending_subsong;   /* -1 = 无 */
static volatile int      s_pending_file;      /* 0 = 无，否则 ±1 */
static char              s_path[512];
static HANDLE            s_thread;
static volatile int      s_subsong;           /* 当前子曲（0 基） */
static volatile int      s_subsong_n;
static volatile int      s_playing;

int host_player_is_playing(void) { return s_playing; }
int host_player_subsong(void)     { return s_subsong; }

/* 从路径里取目录名（显示在 Status 页底部）。 */
static void path_dirname(const char *path, char *out, size_t cap)
{
    const char *a = strrchr(path, '\\');
    const char *b = strrchr(path, '/');
    const char *sep = (a > b) ? a : b;
    size_t n;

    if (!sep) { snprintf(out, cap, "."); return; }

    n = (size_t)(sep - path);
    if (n >= cap) n = cap - 1;

    /* 再取上一级目录名，屏幕上显示 "games" 比显示整条路径好看 */
    {
        char tmp[512];
        const char *a2, *b2, *sep2;
        size_t n2;

        if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
        memcpy(tmp, path, n);
        tmp[n] = '\0';

        a2 = strrchr(tmp, '\\');
        b2 = strrchr(tmp, '/');
        sep2 = (a2 > b2) ? a2 : b2;
        if (!sep2) { snprintf(out, cap, "%s", tmp); return; }

        n2 = strlen(sep2 + 1);
        if (n2 >= cap) n2 = cap - 1;
        memcpy(out, sep2 + 1, n2);
        out[n2] = '\0';
    }
}

/* 取文件名（不含目录）。 */
static void path_basename(const char *path, char *out, size_t cap)
{
    const char *a = strrchr(path, '\\');
    const char *b = strrchr(path, '/');
    const char *sep = (a > b) ? a : b;

    snprintf(out, cap, "%s", sep ? sep + 1 : path);
}

static void publish_song_info(const char *path, int subsong)
{
    sid_song_info_t info;
    char title[64];
    char dir[64];

    memset(&info, 0, sizeof(info));

    if (sid_song_probe(path, &info) == 0 && info.name[0] != '\0') {
        /* 曲名 + 子曲号：跑马灯会滚，所以长一点没关系 */
        if (info.n_songs > 1) {
            snprintf(title, sizeof(title), "%s  [%d/%d]",
                     info.name, subsong + 1, (int)info.n_songs);
        } else {
            snprintf(title, sizeof(title), "%s", info.name);
        }
        s_subsong_n = info.n_songs;
    } else {
        char base[64];
        path_basename(path, base, sizeof(base));
        snprintf(title, sizeof(title), "%s", base);
        s_subsong_n = 1;
    }

    path_dirname(path, dir, sizeof(dir));

    host_sidstate_set_song(title, dir,
                           subsong + 1, (int)s_subsong_n,
                           1, 1);
    host_sidstate_set_time(8 * 60);    /* 东八区；模拟器里直接取 PC 时间 */
}

/* 打开并跑一首。子曲变化时重开（libsidplayfp 的 selectSong 也能换，
 * 但重开最干净，模拟器不在乎那点开销）。 */
static void play_loop(void)
{
    int subsong = (s_pending_subsong >= 0) ? s_pending_subsong : 0;

    for (; s_run; ) {
        char err[256] = { 0 };
        sid_lsfp_stream_t *st;
        double frame_ms;
        unsigned last;
        int want_subsong = -1;      /* 内层置它表示"换子曲后重开" */

        st = sid_lsfp_stream_open(s_path, subsong, err, sizeof(err));
        if (!st) {
            host_sidstate_set_song("(open failed)", err, 1, 1, 1, 1);
            s_playing = 0;
            s_run = 0;
            break;
        }

        s_subsong = subsong;
        publish_song_info(s_path, subsong);
        s_playing = 1;

        frame_ms = sid_lsfp_stream_frame_ms(st);

        /* 声音：按曲子的 PAL/NTSC 时钟开 reSIDfp + waveOut。
         * 打不开（没有声卡）不影响屏幕，静音继续跑。 */
        {
            sid_song_info_t hdr;
            double clock_hz = 985248.0;

            if (sid_song_probe(s_path, &hdr) == 0 && hdr.clock_hz > 0) {
                clock_hz = hdr.clock_hz;
            }

            if (host_audio_open(clock_hz, 0) != 0) {
                fprintf(stderr, "host_audio: no output device, silent\n");
            }
        }

        last = GetTickCount();

        while (s_run) {
            const sid_event_t *ev = NULL;
            size_t n = 0;
            double target;
            DWORD now;

            /* 换子曲：跳出内层，删掉流重开 */
            if (s_pending_subsong >= 0) {
                want_subsong = s_pending_subsong;
                s_pending_subsong = -1;
                break;
            }

            /* 换文件：模拟器这边只有一首，先只记日志 */
            if (s_pending_file != 0) {
                s_pending_file = 0;
            }

            if (sid_lsfp_stream_next(st, &ev, &n) != 0) {
                /* 曲终（.sid 其实不会终，只有 RSID 会）。从头再来。 */
                break;
            }

            for (size_t i = 0; i < n; i++) {
                host_sidstate_write(ev[i].reg, ev[i].val);
                host_audio_write(ev[i].reg, ev[i].val);
            }

            /* 渲染这一帧的音频（PAL 一帧 = 19.96 ms = 880 个 44.1 kHz 样本）。
             * 丢进队列会自己按实时节流，所以这里不需要再看表。 */
            host_audio_render((size_t)(frame_ms * 44.1 + 0.5));

            /* 每 2 s 校一次时间（板上是 10 s，模拟器里勤一点便于观察） */
            {
                static unsigned last_time = 0;
                if (GetTickCount() - last_time > 2000) {
                    last_time = GetTickCount();
                    host_sidstate_set_time(8 * 60);
                }
            }

            target = (double)(GetTickCount() - last) + frame_ms;
            now = GetTickCount();
            if ((double)(now - last) < target) {
                DWORD wait = (DWORD)(target - (double)(now - last));
                if (wait > 0) Sleep(wait);
            }
        }

        sid_lsfp_stream_close(st);
        host_audio_close();

        if (!s_run) break;

        /* **只在曲终时回 0，换子曲时用新值。** 早先这里无条件
         * `if (s_pending_subsong < 0) subsong = 0`，于是刚切完的子曲
         * 又被拧回第 1 首 —— 屏幕上永远显示 [1/16]。 */
        subsong = (want_subsong >= 0) ? want_subsong : 0;
    }

    s_playing = 0;
}

static unsigned __stdcall player_thread(void *arg)
{
    (void)arg;
    play_loop();
    return 0;
}

int host_player_open(const char *path, int subsong)
{
    host_player_stop();

    snprintf(s_path, sizeof(s_path), "%s", path);
    s_pending_subsong = subsong;
    s_pending_file = 0;
    s_run = 1;

    s_thread = (HANDLE)_beginthreadex(NULL, 0, player_thread, NULL,
                                     0, NULL);
    return s_thread ? 0 : -1;
}

void host_player_stop(void)
{
    if (s_thread) {
        s_run = 0;
        WaitForSingleObject(s_thread, 3000);
        CloseHandle(s_thread);
        s_thread = NULL;
    }
    s_playing = 0;
}

void host_player_next_subsong(int delta)
{
    int want = s_subsong + delta;

    if (s_subsong_n <= 0) return;
    if (want < 0) want = s_subsong_n - 1;
    if (want >= s_subsong_n) want = 0;

    s_pending_subsong = want;
}

/* 板端 nav 环 -> 播放器动作。模拟器里由主循环每帧调一次，
 * 等价于板上"旋钮意图经 HID 回到 rpfm_sid"。 */
void host_player_pump_nav(void)
{
    uint8_t op;
    int16_t arg;

    while (host_sidstate_nav_pop(&op, &arg)) {
        if (op == 1) {          /* MSHM_NAV_SUBSONG */
            host_player_next_subsong(arg);
        } else if (op == 2) {   /* MSHM_NAV_FILE */
            /* 模拟器只载入一首，暂不处理 */
        }
    }
}
