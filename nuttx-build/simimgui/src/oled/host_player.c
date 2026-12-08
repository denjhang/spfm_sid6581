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
#include "sim_clock.h"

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

void host_player_set_backend(int backend)
{
    s_backend = backend;
}

int host_player_get_backend(void)
{
    return s_backend;
}

void host_player_set_hwnd(void *hwnd)
{
    s_hwnd = hwnd;
}

unsigned host_player_audio_dropped(void)
{
    return host_audio_dropped();
}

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


/* ---- 5 分钟到点后的换曲 --------------------------------------------
 *
 * 顺序：内置曲目表 -> 当前目录的下一首 -> 目录末尾回到第 1 首。
 *
 * 目录枚举用 FindFirstFile，只认 .sid（大小写不敏感），跳过子目录。
 * 之所以要枚举：用户要求"内置曲目用完之后切换下一曲"，
 * 而 .sid 本身没有播放顺序信息。
 */
static int  s_builtin_idx = -1;     /* -1 = 不在内置表里 */
static char s_dir[512];

/* 把目录里的 .sid 收集成路径数组，返回个数（最多 cap 个）。 */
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

/* 换到下一首：先走内置表，再走目录。 */
static void player_advance_track(void)
{
    static char paths[256][512];
    int         n, i, cur = -1;

    /* 1) 内置表还没走完 */
    if (s_builtin_idx >= 0 && s_builtin_idx + 1 < BUILTIN_N) {
        s_builtin_idx++;
        snprintf(s_path, sizeof(s_path), "%s", s_builtin[s_builtin_idx]);
        return;
    }

    /* 2) 走目录 */
    n = scan_dir(s_dir, paths, 256);
    if (n <= 0) {
        /* 目录读不到：回到内置表第 1 首 */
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

/* 打开并跑一首。子曲变化时重开（libsidplayfp 的 selectSong 也能换，
 * 但重开最干净，模拟器不在乎那点开销）。 */
static void play_loop(void)
{
    int subsong = (s_pending_subsong >= 0) ? s_pending_subsong : 0;

    for (; s_run; ) {
        char err[256] = { 0 };
        sid_lsfp_stream_t *st;
        double frame_ms;
        int64_t t0;
        int    adv_file = 0;        /* 5 分钟到点：换曲 */
        int    want_subsong = -1;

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

        /* 声音：按曲子的 PAL/NTSC 时钟开 reSIDfp + 后端。 */
        {
            sid_song_info_t hdr;
            double clock_hz = 985248.0;

            if (sid_song_probe(s_path, &hdr) == 0 && hdr.clock_hz > 0)
                clock_hz = hdr.clock_hz;

            if (host_audio_open(clock_hz, 0, s_backend, s_hwnd) != 0)
                fprintf(stderr, "host_audio: backend %d failed, silent\n",
                        s_backend);
        }

        t0 = sim_now_us();
        host_sidstate_set_progress(0, PLAY_SECONDS);

        /* ==================================================================
         * 定速：**绝对 deadline，照抄 RPFM 的 replay_buffer()。**
         *
         *   第一帧的 due = t0 + 0
         *   第 k 帧的 due = t0 + k * frame_us
         *
         * 关键点在"绝对"两个字：每帧算的是"从开播到现在应该过去多久"，
         * 不是"再睡这一帧的时长"。所以某一帧晚醒了 5 ms，下一帧自动不再
         * 等待（追赶），整首曲子的总时长永远等于 t0 + N*frame_us。
         *
         * 等待用 sim_wait_until_us()：粗睡到剩 1 ms + 高精度 waitable timer
         * 收尾，不吃 15.6 ms 的默认粒度。
         *
         * **和音频队列无关。** 声音是音频线程按设备时钟独立渲染的，
         * 它只是消费我们提前投递的事件；只要队列不空，声音就精确等于
         * 声卡样本率。
         * ============================================================== */
        {
            int64_t frame_us = (int64_t)(frame_ms * 1000.0 + 0.5);
            int64_t frame_no = 0;
            int64_t prev_due = t0;

            while (s_run) {
                const sid_event_t *ev = NULL;
                size_t n = 0;
                int64_t due;

                /* 换子曲 */
                if (s_pending_subsong >= 0) {
                    want_subsong = s_pending_subsong;
                    s_pending_subsong = -1;
                    break;
                }
                if (s_pending_file != 0)
                    s_pending_file = 0;

                due = t0 + frame_no * frame_us;

                /* 迟到了就立刻追（不补睡），这正是 RPFM 的行为 */
                if (due > sim_now_us())
                    sim_wait_until_us(due);

                if (sid_lsfp_stream_next(st, &ev, &n) != 0)
                    break;                      /* 曲终（只有 RSID 会） */

                /* ev.t_ms 是**从这条流的第一帧算起的绝对时间**
                 * （sid_lsfp.h:63），直接交给 host_audio；
                 * host_audio_open 时已经把 t=0 映射到"现在 + 50 ms"。 */
                for (size_t i = 0; i < n; i++) {
                    host_sidstate_write(ev[i].reg, ev[i].val);
                    host_audio_write(ev[i].t_ms, ev[i].reg, ev[i].val);
                }

                frame_no++;
                prev_due = due;

                /* 速度自检：每 10 s 比一次"墙钟走过的秒数"和"模拟帧数换算的
                 * 秒数"。ratio 必须 ≈1.0000，偏离就是定速有问题。 */
                {
                    static int64_t chk_t0 = 0;
                    static int64_t chk_fr = 0;
                    static long long chk_aud = 0;
                    int64_t now_us = sim_now_us();

                    if (!chk_t0) {
                        chk_t0 = now_us;
                        chk_fr = frame_no;
                        chk_aud = host_audio_rendered();
                    }
                    if (now_us - chk_t0 >= 10000000) {
                        double wall  = (now_us - chk_t0) / 1000000.0;
                        double sim   = (double)(frame_no - chk_fr) * frame_ms / 1000.0;
                        long long audn = host_audio_rendered();
                        double aud_sec = (double)(audn - chk_aud) / 44100.0;

                        fprintf(stderr,
                                "SPEED wall=%.3f sim=%.3f ratio=%.5f audio=%.3f frames=%lld"
                                " underruns=%u dropped=%u\n",
                                wall, sim, sim / wall, aud_sec,
                                (long long)(frame_no - chk_fr),
                                host_audio_underruns(), host_audio_dropped());
                        chk_t0 = now_us;
                        chk_fr = frame_no;
                        chk_aud = audn;
                    }
                }

                /* 校时 + 进度 + 5 分钟换曲（低频） */
                {
                    static int64_t last_time = 0;
                    int64_t now_us = sim_now_us();
                    int     el     = (int)((now_us - t0) / 1000000);

                    if (now_us - last_time > 2000000) {
                        last_time = now_us;
                        host_sidstate_set_time(8 * 60);
                    }

                    if (el > PLAY_SECONDS) el = PLAY_SECONDS;
                    if ((el & 1) == 0)
                        host_sidstate_set_progress(el, PLAY_SECONDS);

                    if (el >= PLAY_SECONDS) {
                        adv_file = 1;
                        break;
                    }
                }
            }

            (void)prev_due;
        }

        sid_lsfp_stream_close(st);
        host_audio_reset();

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

    /* 记住目录（5 分钟换曲时要用） */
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

    /* 打开的是不是内置表里的那一首 */
    s_builtin_idx = -1;
    for (int i = 0; i < BUILTIN_N; i++) {
        const char *p = strrchr(s_builtin[i], '/');
        const char *q = strrchr(s_path, '/');
        const char *w = strrchr(s_path, 0x5C);
        const char *nm = (w > q) ? w : q;

        if (p && nm && strcmp(p, nm) == 0) { s_builtin_idx = i; break; }
    }
    s_pending_subsong = subsong;
    s_pending_file = 0;
    s_run = 1;

    sim_clock_init();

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
