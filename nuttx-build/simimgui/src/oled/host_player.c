/* host_player.c - 模拟器的播放控制：开曲 / 换曲 / 进度，一行音频都不用管
 *
 * 链路：
 *
 *   host_sidengine.cpp   原版 libsidplayfp（play/mix/getSidStatus）
 *   host_audio.c         驱动线程按声卡进度向引擎要样本
 *   host_player.c        这里：开曲、换曲、把进度和曲名写进 host_sidstate
 *   host_sidstate.c      板端那块共享内存的替身，oled_ui.c 直接读
 *
 * 注意**这里没有任何节拍**：不 Sleep 到帧边界、不算 deadline、不看队列水位。
 * 速度完全由声卡时钟决定 —— 声卡放多少，引擎就生成多少。所以下面这个
 * 线程只做低频的杂事（进度、5 分钟换曲、子曲切换），100 ms 醒一次即可。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <windows.h>
#include <process.h>

#include "host_player.h"
#include "host_sidstate.h"
#include "host_audio.h"
#include "host_sidengine.h"

#include "sid_rsid.h"

static volatile int      s_run;
static volatile int      s_pending_subsong;   /* -1 = 无 */
static char              s_path[512];
static HANDLE            s_thread;
static volatile int      s_subsong;           /* 当前子曲（0 基） */
static volatile int      s_subsong_n;
static volatile int      s_playing;
static volatile int      s_backend = HOST_AUDIO_BACKEND_WINMM;
static void             *s_hwnd;

/* 每首固定放 300 s（.sid 没有长度元数据），到点换下一首。 */
#define PLAY_SECONDS  300

/* 内置曲目表：上面这些放完了就按目录往下走。路径相对仓库根。 */
static const char *s_builtin[] =
{
    "sid/games/A_Pig_Quest.sid",
    "sid/games/Great_Giana_Sisters_PSID.sid",
    "sid/games/R-Type.sid",
};
#define BUILTIN_N ((int)(sizeof(s_builtin) / sizeof(s_builtin[0])))

void host_player_set_backend(int backend) { s_backend = backend; }
int  host_player_get_backend(void)        { return s_backend; }
void host_player_set_hwnd(void *hwnd)     { s_hwnd = hwnd; }

int host_player_is_playing(void) { return s_playing; }
int host_player_subsong(void)    { return s_subsong; }

/* 从路径里取上一级目录名（显示在 Status 页底部）。 */
static void path_dirname(const char *path, char *out, size_t cap)
{
    const char *a = strrchr(path, '\\');
    const char *b = strrchr(path, '/');
    const char *sep = (a > b) ? a : b;
    size_t n;

    if (!sep) { snprintf(out, cap, "."); return; }

    n = (size_t)(sep - path);
    if (n >= cap) n = cap - 1;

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

/* ---- 5 分钟到点后的换曲 --------------------------------------------
 *
 * 顺序：内置曲目表 -> 当前目录的下一首 -> 目录末尾回到第 1 首。
 */
static int  s_builtin_idx = -1;     /* -1 = 不在内置表里 */
static char s_dir[512];

static int scan_dir(const char *dir, char paths[][512], int cap)
{
    char          pat[600];
    WIN32_FIND_DATAA fd;
    HANDLE        h;
    int           n = 0;

    snprintf(pat, sizeof(pat), "%s/%s", dir, "*.sid");
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;

    do {
        const char *e = fd.cFileName;
        size_t      len = strlen(e);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (len < 5) continue;
        if (n >= cap) break;

        snprintf(paths[n], 512, "%s/%s", dir, e);
        n++;
    } while (FindNextFileA(h, &fd));

    FindClose(h);
    return n;
}

static void player_advance_track(void)
{
    static char paths[256][512];
    int         n, i, cur = -1;

    if (s_builtin_idx >= 0 && s_builtin_idx + 1 < BUILTIN_N) {
        s_builtin_idx++;
        snprintf(s_path, sizeof(s_path), "%s", s_builtin[s_builtin_idx]);
        return;
    }

    n = scan_dir(s_dir, paths, 256);
    if (n <= 0) {
        s_builtin_idx = 0;
        snprintf(s_path, sizeof(s_path), "%s", s_builtin[0]);
        return;
    }

    for (i = 0; i < n; i++) {
        const char *a = strrchr(paths[i], '/');
        const char *b = strrchr(s_path, '/');
        const char *c = strrchr(s_path, 0x5C);
        const char *cur_name = (c > b) ? c : b;

        if (a && cur_name && strcmp(a, cur_name) == 0) { cur = i; break; }
    }

    i = (cur < 0) ? 0 : (cur + 1) % n;
    s_builtin_idx = -1;
    snprintf(s_path, sizeof(s_path), "%s", paths[i]);
}

/* 打开一首并开始出声。子曲变化时整首重开（比 selectSong 干净）。 */
static void play_loop(void)
{
    int subsong = (s_pending_subsong >= 0) ? s_pending_subsong : 0;

    for (; s_run; ) {
        char err[256] = { 0 };
        int  adv_file = 0;
        int  want_subsong = -1;

        if (host_engine_open(s_path, subsong, 44100, 0,
                             err, sizeof err) != 0) {
            host_sidstate_set_song("(open failed)", err, 1, 1, 1, 1);
            s_playing = 0;
            s_run = 0;
            break;
        }

        s_subsong = subsong;
        publish_song_info(s_path, subsong);
        s_playing = 1;

        if (host_audio_open(s_backend, s_hwnd) != 0)
            fprintf(stderr, "host_audio: backend %d failed, silent\n", s_backend);

        host_sidstate_set_progress(0, PLAY_SECONDS);

        /* 只做低频杂事。声音的时刻完全不在这里。
         *
         * 顺手每 10 s 打一次 SPEED：墙钟 vs libsidplayfp 自己的 time()。
         * 因为没有任何自制节拍，这两列必须完全相等；不相等就说明声卡
         * 没按它声明的采样率在走，和引擎无关。 */
        {
            LARGE_INTEGER freq, t0, now;
            double el0;

            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&t0);
            el0 = host_engine_elapsed();

            while (s_run) {
                int el;

                Sleep(100);

                if (s_pending_subsong >= 0) {
                    want_subsong = s_pending_subsong;
                    s_pending_subsong = -1;
                    break;
                }

                el = (int)host_engine_elapsed();
                if (el > PLAY_SECONDS) el = PLAY_SECONDS;
                host_sidstate_set_progress(el, PLAY_SECONDS);

                QueryPerformanceCounter(&now);
                if ((now.QuadPart - t0.QuadPart) >= freq.QuadPart * 10) {
                    double wall = (double)(now.QuadPart - t0.QuadPart) / freq.QuadPart;
                    double sim  = host_engine_elapsed() - el0;

                    fprintf(stderr, "SPEED wall=%.3f sim=%.3f ratio=%.5f\n",
                            wall, sim, sim / wall);
                    t0 = now;
                    el0 = host_engine_elapsed();
                }

                if (host_engine_ended() || el >= PLAY_SECONDS) {
                    adv_file = 1;
                    break;
                }
            }
        }

        /* 顺序不能反：先停驱动线程，再销毁引擎。 */
        host_audio_close();
        host_engine_close();
        host_sidstate_clear_regs();

        if (!s_run) break;

        if (adv_file) {
            player_advance_track();
            subsong = 0;
            continue;
        }

        subsong = (want_subsong >= 0) ? want_subsong : 0;
    }

    s_playing = 0;
    host_audio_close();
}

static unsigned __stdcall player_thread(void *arg)
{
    (void)arg;
    play_loop();
    return 0;
}

int host_player_open(const char *path, int subsong)
{
    const char *a, *b, *sep;

    host_player_stop();

    snprintf(s_path, sizeof(s_path), "%s", path);

    a = strrchr(path, 0x5C);
    b = strrchr(path, '/');
    sep = (a > b) ? a : b;
    if (sep) {
        size_t n = (size_t)(sep - path);
        if (n >= sizeof(s_dir)) n = sizeof(s_dir) - 1;
        memcpy(s_dir, path, n);
        s_dir[n] = 0;
    } else {
        snprintf(s_dir, sizeof(s_dir), ".");
    }

    s_builtin_idx = -1;
    for (int i = 0; i < BUILTIN_N; i++) {
        const char *p = strrchr(s_builtin[i], '/');
        const char *q = strrchr(s_path, '/');
        const char *w = strrchr(s_path, 0x5C);
        const char *nm = (w > q) ? w : q;

        if (p && nm && strcmp(p, nm) == 0) { s_builtin_idx = i; break; }
    }
    s_pending_subsong = subsong;
    s_run = 1;

    s_thread = (HANDLE)_beginthreadex(NULL, 0, player_thread, NULL, 0, NULL);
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
    host_audio_close();
}

void host_player_next_subsong(int delta)
{
    int want = s_subsong + delta;

    if (s_subsong_n <= 0) return;
    if (want < 0) want = s_subsong_n - 1;
    if (want >= s_subsong_n) want = 0;

    s_pending_subsong = want;
}

/* 板端 nav 环 -> 播放器动作。模拟器里由主循环每帧调一次。 */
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
