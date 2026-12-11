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
#include "host_engine.h"
#include "host_meta.h"

#include "sid_rsid.h"
#include "mirror_shm.h"

/* 子曲列表：**条数永远等于文件头的子曲数**，名字/时长有就填、没有就空。
 *
 * 为什么条数不能等于"查到几名字"：HVSC 里没有的文件（DIY 改过的、
 * 别处下的、sid/rsid/ 下那批）查不到名字，但用户照样要能用旋钮浏览
 * 和切子曲。名字是锦上添花，导航是基本功能。
 *
 * 所以这里：
 *   1. 先按文件头的 n_songs 建满 n 条（名字留空）
 *   2. 能查到 HVSC 元数据就用它填名字和时长（条数以文件头为准）
 */
/* scan_dir / path_basename 的定义在后面，publish_file_list 要用。 */
static int  scan_dir(const char *dir, char paths[][512], int cap);
static void path_basename(const char *path, char *out, size_t cap);
static char s_dir[512];
static int  s_dir_n;

/* 数据库里查不到时长时的兜底值（.sid 头里确实没有长度）。 */
#define PLAY_SECONDS  300

/* 当前子曲（0 基）。定义在下面，publish_subsong_list 要读。 */
static volatile int s_subsong;

/* 当前这首的目标时长（秒）。数据来自 Songlengths.md5；查不到就用
 * PLAY_SECONDS 兜底。进度条和"到点换曲"都用它 —— 之前写死 300 s，
 * 所以屏幕上永远是 5:00，用户看出来了。 */
static int s_track_len = 0;      /* 秒，只给界面显示 */
static int s_track_ms  = 0;      /* 毫秒，判定何时切曲 */

/* 曲尾余量：数据库给的是"最后一个音符结束"，实际还需要一点尾巴
 * （混响/包络 release）。用户要求"完整播完再切，至少留 0.5 秒"。 */
#define ADV_TAIL_MS  500

static void publish_subsong_list(const char *path)
{
    static char      names[MSHM_SUB_SLOTS][META_NAME_MAX];
    const char      *ptrs[MSHM_SUB_SLOTS];
    host_meta_sub_t  meta[MSHM_SUB_SLOTS];
    uint16_t         lens[MSHM_SUB_SLOTS];
    sid_song_info_t  info;
    const char      *md5;
    int              n, i;

    memset(names, 0, sizeof names);

    memset(&info, 0, sizeof info);
    n = (sid_song_probe(path, &info) == 0) ? (int)info.n_songs : 0;
    if (n <= 0) n = 1;
    if (n > MSHM_SUB_SLOTS) n = MSHM_SUB_SLOTS;

    for (i = 0; i < n; i++)
    {
        ptrs[i] = names[i];
        lens[i] = 0;
    }

    /* 数据库内置在 exe 里，直接查；查不到说明这首不在 HVSC 中 */
    md5 = host_engine_md5();
    if (md5 != NULL && md5[0] != 0)
    {
        int m = host_meta_query(md5, meta, n);

        for (i = 0; i < m && i < n; i++)
        {
            snprintf(names[i], META_NAME_MAX, "%s", meta[i].name);
            lens[i] = meta[i].len_s;
        }
    }

    host_sidstate_set_subsongs(ptrs, lens, n);

    /* 当前这一首的长度：库里没有就用兜底值 */
    {
        int idx = s_subsong;        /* 当前正在播的子曲（0 基） */

        if (idx < 0 || idx >= n) idx = 0;
        s_track_len = lens[idx] > 0 ? (int)lens[idx] : PLAY_SECONDS;
        s_track_ms  = meta[idx].len_ms;
    }
}

static volatile int      s_run;
static volatile int      s_pending_subsong;   /* -1 = 无 */
static volatile int      s_file_reload;       /* 1 = 换文件（路径已改好） */
static char              s_path[512];
static HANDLE            s_thread;

static volatile int      s_subsong_n;
static volatile int      s_playing;
static volatile int      s_backend = HOST_AUDIO_BACKEND_WINMM;
static void             *s_hwnd;

/* SID 芯片模型：-1 = 跟随 .sid 文件头（默认），0 = 强制 6581，
 * 1 = 强制 8580。
 *
 * 为什么默认是"跟随"而不是 6581：HVSC 61157 首里 25542 首文件头写的是
 * 8580、24574 首写 6581、725 首两者皆可、10316 首没写。一刀切强制
 * 6581 会把这 25542 首的音色弄错。改这个只影响**下一首** ——
 * 模型是 libsidplayfp 初始化时定死的。 */
static volatile int      s_model = -1;

/* 正在播这首的两个模型值：文件头声明的 / 实际选中的。
 *
 * **由播放线程写、UI 线程读**，所以只能是普通 int，不能是引擎对象。
 * 原来 UI 直接调 host_engine_header_model()，那函数解引用引擎全局指针
 * g —— 而 g 在切文件时被播放线程 delete/new。频繁切文件时 UI 正好读到
 * 释放后的 Engine，接着解引用里面的 SidTuneInfo* 就是 NULL，崩在
 * OledPanel::RenderOptions()。GDB 栈：
 *
 *   #0 TextInputFramework.dll
 *   #1 host_engine_header_model()
 *   #2 OledPanel::RenderOptions()
 *
 * 现在改成"引擎一开好就拷成两个 int"，UI 只读这两个值，永远不碰 g。 */
static volatile int      s_hdr_model  = -1;
static volatile int      s_used_model = -1;

/* 内置曲目表：上面这些放完了就按目录往下走。路径相对仓库根。 */
static const char *s_builtin[] =
{
    "sid/games/A_Pig_Quest.sid",
    "sid/games/Great_Giana_Sisters_PSID.sid",
    "sid/games/R-Type.sid",
};
#define BUILTIN_N ((int)(sizeof(s_builtin) / sizeof(s_builtin[0])))

void host_player_set_backend(int backend) { s_backend = backend; }

void host_player_set_model(int model) { s_model = model; }
int  host_player_get_model(void)      { return s_model; }

/* 音频核心：0 = 自动（按文件头），1 = libsidplayfp，2 = WebSid。
 * 和 backend / model 一样是**初始化参数**，改了要重开才生效。 */
void host_player_set_core(int core) { host_engine_set_core(core); }
int  host_player_get_core(void)     { return host_engine_get_core(); }

/* 本次实际用的核心（自动模式下解析出来的）。-1 = 没在播。 */
int  host_player_active_core(void)  { return host_engine_active_core(); }

/* 用户选的（含"自动"）在这个文件上会落到哪个核心 —— 界面显示用。 */
int  host_player_resolve_core(const char *path)
{
    return host_engine_resolve_core(host_engine_get_core(), path);
}

/* 这个核心能不能开这个文件；界面把不能选的灰掉。 */
int  host_player_core_can_open(int core, const char *path)
{
    return host_engine_core_can_open(core, path);
}

/* 正在播（或上一次播）的文件路径。界面用它问"这个核心能不能开"。 */
const char *host_player_current_path(void) { return s_path; }

/* 界面要看的两个值：文件头声明了什么、实际用的什么。
 * 都从引擎现取，不在这里缓存 —— 缓存就会和真实状态对不上。 */
int host_player_header_model(void) { return s_hdr_model; }
int host_player_used_model(void)   { return s_used_model; }

/* 只报一次：数据库没编进来的话能立刻看出来 */
static int s_meta_reported;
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

/* 取文件名（不含目录），用来判断"当前这首是目录里的第几个"。
 *
 * **必须同时认 '\' 和 '/'。** 以前这里（以及 dir_index_of /
 * player_advance_track / skip_file 里的同一段）只拿 strrchr(paths[i], '/')
 * 的结果和当前路径的末段比大小 —— 在 Windows 上 paths[] 是 "%s/%s"
 * 拼的（正斜杠），而 s_path 里带的是反斜杠（或混着两种），
 * "c > b" 这种指针比较就把下标算到别的地方去了，于是 file_cur 一直
 * 报 1。用户看到的现象就是：从 ImGui 文件浏览器切了曲，OLED 那边
 * 文件列表的"正在播"还停在老位置。
 */
static const char *path_name_ptr(const char *path)
{
    const char *a = strrchr(path, 0x5C);
    const char *b = strrchr(path, '/');

    return (a > b) ? a + 1 : (b ? b + 1 : path);
}

static int path_name_eq(const char *x, const char *y)
{
    return strcmp(path_name_ptr(x), path_name_ptr(y)) == 0;
}

/* 取文件名（不含目录）。 */
static void path_basename(const char *path, char *out, size_t cap)
{
    const char *a = strrchr(path, '\\');
    const char *b = strrchr(path, '/');
    const char *sep = (a > b) ? a : b;

    snprintf(out, cap, "%s", sep ? sep + 1 : path);
}

/* 目录里有多少首 .sid、当前这首排第几。
 *
 * "file 1/1" 一直不变，用户按住 SW 转轮切了文件也看不出变化 ——
 * 所以这里真去数一次目录。scan_dir() 读的是 s_dir，host_player_open
 * 时已经填好。 */
static int dir_count(void)
{
    static char paths[256][512];

    if (s_dir_n <= 0)
        s_dir_n = scan_dir(s_dir, paths, 256);

    return s_dir_n > 0 ? s_dir_n : 1;
}

static int dir_index_of(const char *path)
{
    static char paths[256][512];
    int n, i;

    n = scan_dir(s_dir, paths, 256);
    if (n <= 0) return 1;

    for (i = 0; i < n; i++)
        if (path_name_eq(paths[i], path)) return i + 1;
    return 1;
}

/* 型号 / 格式 / 中断源 —— 播放器页顶部那一行要显示的三件事。
 *
 * 全部只读 .sid 文件头（sid_song_probe 不跑 6502）：
 *   flags >> 4 & 3    0 = 没写，1 = 6581，2 = 8580，3 = 两者皆可
 *   is_rsid           1 = RSID
 *   speed 的对应位     0 = VBI（垂直回扫），1 = CIA 定时器
 *                    speed == 0 表示全部子曲都走 VBI
 *
 * "没写"和"两者皆可"都显示成 MOS ?，因为文件真的没指定 —— 填 6581
 * 会让人以为是从文件里读出来的。 */
static void publish_tune_info(const char *path, int subsong)
{
    sid_song_info_t info;
    int model = -1, fmt = -1, spd = -1;
    int chips = 1, models[MSHM_SID_CHIPS];
    int i;

    memset(&info, 0, sizeof(info));
    for (i = 0; i < MSHM_SID_CHIPS; i++) models[i] = -1;

    if (sid_song_probe(path, &info) == 0)
    {
        int bits = (info.flags >> 4) & 3;

        if      (bits == 1) model = 0;
        else if (bits == 2) model = 1;
        else                model = -1;

        fmt = info.is_rsid ? 1 : 0;

        if (info.speed == 0)
            spd = 0;                      /* 全部 VBI */
        else if (subsong >= 0 && subsong < 32)
            spd = ((info.speed >> subsong) & 1) ? 1 : 0;
        else
            spd = 0;
    }

    /* 芯片数：以 libsidplayfp 实际装了几块为准（它会按 PSID v3/v4 的
     * sidChipBase2/3 字段 AddExtraSid）。sid_song_probe 只读头，数不出
     * 第 2/3 块的合法性，所以这里两个都问，取大的。 */
    {
        int by_engine = host_engine_sid_chips();

        if (by_engine > chips) chips = by_engine;
        if (chips > MSHM_SID_CHIPS) chips = MSHM_SID_CHIPS;

        for (i = 0; i < chips; i++) {
            int m = host_engine_chip_header_model(i);

            /* 文件头没写的，用引擎实际选的（它会按 defaultSidModel 兜底）。 */
            if (m < 0) m = host_engine_chip_model(i);
            models[i] = m;
        }

        if (models[0] < 0) models[0] = model;
    }

    host_sidstate_set_tune_info(fmt, spd);
    host_sidstate_set_chips(chips, models);
}

/* 文件列表：和当前这首同一个目录下的全部 .sid（去掉扩展名）。 */
static void publish_file_list(void)
{
    static char  paths[256][512];
    static char  names[MSHM_FILE_SLOTS][MSHM_SUB_NAME];
    const char  *ptrs[MSHM_FILE_SLOTS];
    int          n, i;

    n = scan_dir(s_dir, paths, 256);
    if (n < 0) n = 0;
    if (n > MSHM_FILE_SLOTS) n = MSHM_FILE_SLOTS;

    for (i = 0; i < n; i++)
    {
        char  base[64];
        char *dot;

        path_basename(paths[i], base, sizeof(base));
        dot = strrchr(base, '.');
        if (dot != NULL) *dot = 0;

        snprintf(names[i], MSHM_SUB_NAME, "%s", base);
        ptrs[i] = names[i];
    }

    host_sidstate_set_file_list(ptrs, n);
    s_dir_n = n > 0 ? n : 1;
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
                           dir_index_of(path), dir_count());
    host_sidstate_set_time(8 * 60);    /* 东八区；模拟器里直接取 PC 时间 */
}

/* ---- 5 分钟到点后的换曲 --------------------------------------------
 *
 * 顺序：内置曲目表 -> 当前目录的下一首 -> 目录末尾回到第 1 首。
 */
static int  s_builtin_idx = -1;     /* -1 = 不在内置表里 */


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

    for (i = 0; i < n; i++)
        if (path_name_eq(paths[i], s_path)) { cur = i; break; }

    i = (cur < 0) ? 0 : (cur + 1) % n;
    s_builtin_idx = -1;
    snprintf(s_path, sizeof(s_path), "%s", paths[i]);
}

/* 打开一首并开始出声。子曲变化时整首重开（比 selectSong 干净）。 */
static void play_loop(void)
{
    int subsong = (s_pending_subsong >= 0) ? s_pending_subsong : 0;

    /* **必须立刻消费掉。** host_player_open() 用 s_pending_subsong 把
     * "从第几首开始"传进来；这里读完不清，下面 100 ms 的轮询
     * （见 while (s_run) 里的 s_pending_subsong >= 0 分支）就会把它当成
     * "用户刚要求换子曲"，把刚打开的这首关掉重开一次 ——
     * 用户看到的现象就是"点一次要播两遍，第一遍只有 0.2 秒"。 */
    s_pending_subsong = -1;

    for (; s_run; ) {
        char err[256] = { 0 };
        int  adv_file = 0;          /* 1 = 走完最后一个子曲，换文件 */
        int  reload   = 0;
        int  want_subsong = -1;

        if (s_file_reload) {
            s_file_reload = 0;
            subsong = 0;
        }

        if (host_engine_open(s_path, subsong, 44100, s_model,
                             err, sizeof err) != 0) {
            host_sidstate_set_song("(open failed)", err, 1, 1, 1, 1);
            s_playing = 0;
            s_run = 0;
            break;
        }

        if (!s_meta_reported) {
            s_meta_reported = 1;
            fprintf(stderr, "meta: built-in db %s\n",
                    host_meta_available() ? "ok" : "MISSING");
        }

        /* 引擎已经开好，此刻读模型是安全的（同一个线程）。 */
        s_hdr_model  = host_engine_header_model();
        s_used_model = host_engine_model();

        s_subsong = subsong;
        publish_song_info(s_path, subsong);
        publish_tune_info(s_path, subsong);
        publish_subsong_list(s_path);
        publish_file_list();
        s_playing = 1;

        if (host_audio_open(s_backend, s_hwnd) != 0)
            fprintf(stderr, "host_audio: backend %d failed, silent\n", s_backend);

        host_sidstate_set_progress(0, s_track_len > 0 ? s_track_len
                                                       : PLAY_SECONDS);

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

                if (s_file_reload) {
                    s_file_reload = 0;
                    reload = 1;
                    break;
                }

                if (s_pending_subsong >= 0) {
                    want_subsong = s_pending_subsong;
                    s_pending_subsong = -1;
                    break;
                }

                {
                    /* 判定用毫秒（数据库精度就是毫秒），并且加 0.5 s 尾巴：
                     * 0:04.498 的曲子要到 4.998 s 才切，不会在第 4 秒
                     * 就把最后半个音符砍掉。 */
                    int lim_s  = s_track_len > 0 ? s_track_len : PLAY_SECONDS;
                    int lim_ms = s_track_ms > 0 ? s_track_ms + ADV_TAIL_MS
                                                : lim_s * 1000;
                    int now_ms = (int)(host_engine_elapsed() * 1000.0);

                    el = now_ms / 1000;
                    if (el > lim_s) el = lim_s;
                    host_sidstate_set_progress(el, lim_s);

                    /* 这一首放完了。**先走下一个子曲**，全部走完才换文件：
                     *
                     *   subsong 0..n-2 放完 -> subsong+1
                     *   subsong n-1   放完 -> 换文件（adv_file）
                     *
                     * 之前这里直接 adv_file=1，等于每 52 秒就跳下一首
                     * 曲子，Robots 第 2..7 子曲永远听不到。
                     */
                    if (host_engine_ended() || now_ms >= lim_ms) {
                        if (s_subsong + 1 < s_subsong_n) {
                            want_subsong = s_subsong + 1;
                            fprintf(stderr,
                                    "advance: subsong %d -> %d "
                                    "(played %d s of %d s)\n",
                                    s_subsong + 1, want_subsong + 1,
                                    now_ms / 1000, lim_ms / 1000);
                        } else {
                            adv_file = 1;
                            fprintf(stderr,
                                    "advance: last subsong %d/%d done, "
                                    "next file\n",
                                    s_subsong + 1, s_subsong_n);
                        }
                        break;
                    }
                }

                QueryPerformanceCounter(&now);
                if ((now.QuadPart - t0.QuadPart) >= freq.QuadPart * 10) {
                    double wall = (double)(now.QuadPart - t0.QuadPart) / freq.QuadPart;
                    double sim  = host_engine_elapsed() - el0;

                    fprintf(stderr, "SPEED wall=%.3f sim=%.3f ratio=%.5f\n",
                            wall, sim, sim / wall);
                    t0 = now;
                    el0 = host_engine_elapsed();
                }


            }
        }

        /* 顺序不能反：先停驱动线程，再销毁引擎。 */
        host_audio_close();

        /* 引擎要没了，先把对外暴露的模型值清空 —— UI 线程读的是这两个
         * int，不是引擎对象。 */
        s_hdr_model  = -1;
        s_used_model = -1;

        host_engine_close();
        host_sidstate_clear_regs();

        if (!s_run) break;

        if (adv_file) {
            player_advance_track();
            subsong = 0;
            continue;
        }

        /* 播完一首 -> 下一个子曲（和手动切子曲走同一条重开路径） */
        if (want_subsong >= 0) {
            subsong = want_subsong;
            continue;
        }

        /* 换文件：路径已由 host_player_skip_file() 改好，重开就行 */
        if (reload) {
            subsong = 0;
            continue;
        }

        subsong = 0;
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
    s_dir_n = 0;                    /* 目录变了，下次 dir_count() 重扫 */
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
/* 按住 SW 转轮 = 切文件。目录里按名字顺序换上一首 / 下一首。
 *
 * 板端只发"意图"，真正的换曲在主机侧做 —— 因为 MVP 阶段曲库在 PC 上，
 * 板上没有曲库索引。这条和 MSHM_NAV_PLAY 的区别是：NAV_FILE 换的是
 * **文件**（并回到第 1 子曲），NAV_PLAY 换的是**同一文件内的子曲**。 */
/* 按当前路径 + 当前子曲重开一遍（不换曲）。
 *
 * 换 SID 模型、换音频后端之后想立刻听到效果时用：模型和后端都是
 * 初始化参数，只有重开才生效。 */
void host_player_reload(void)
{
    if (!s_run) return;

    /* 只置子曲请求就够了：内层轮询看到它就 break，外层重开一遍。
     * **不要**动 s_file_reload —— 那条路会把 subsong 强制归零。 */
    s_pending_subsong = (s_subsong >= 0) ? s_subsong : 0;
}

void host_player_skip_file(int delta)
{
    static char paths[256][512];
    int n, i, cur = -1;

    n = scan_dir(s_dir, paths, 256);
    if (n <= 0) return;

    for (i = 0; i < n; i++)
        if (path_name_eq(paths[i], s_path)) { cur = i; break; }

    if (cur < 0) cur = 0;
    i = (cur + delta + n * 4) % n;

    snprintf(s_path, sizeof(s_path), "%s", paths[i]);
    s_builtin_idx    = -1;
    s_pending_subsong = 0;
    s_dir_n = n;

    /* 让 play_loop 重开：置一个"换文件"请求。复用 s_pending_subsong
     * 不够 —— 它只换子曲；这里直接把 s_run 之外的路径改掉，
     * play_loop 下一轮会重新 open（见下面的 flag）。 */
    s_file_reload = 1;
}

/* 文件列表里按 SW：直接跳到第 idx 首（0 基，按目录扫描顺序）。 */
void host_player_play_file_at(int idx)
{
    static char paths[256][512];
    int n;

    if (idx < 0) return;

    n = scan_dir(s_dir, paths, 256);
    if (n <= 0 || idx >= n) return;

    snprintf(s_path, sizeof(s_path), "%s", paths[idx]);
    s_builtin_idx     = -1;
    s_pending_subsong = 0;
    s_dir_n           = n;
    s_file_reload     = 1;
}

void host_player_play_subsong(int subsong)
{
    if (subsong < 0) subsong = 0;
    s_pending_subsong = subsong;
}

void host_player_pump_nav(void)
{
    uint8_t op;
    int16_t arg;

    while (host_sidstate_nav_pop(&op, &arg)) {
        if (op == 1) {          /* MSHM_NAV_SUBSONG */
            host_player_next_subsong(arg);
        } else if (op == 2) {   /* MSHM_NAV_FILE：按住 SW 转轮 = 切文件 */
            host_player_skip_file(arg > 0 ? 1 : -1);
        } else if (op == 3) {   /* MSHM_NAV_PLAY：子曲列表选中的那一项 */
            host_player_play_subsong((int)arg);
        } else if (op == 4) {   /* MSHM_NAV_FILE_AT：文件列表里 SW 确认 */
            host_player_play_file_at((int)arg);
        }
    }
}
