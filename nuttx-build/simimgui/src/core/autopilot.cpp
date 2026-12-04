// autopilot.cpp - 无人值守自检
//
// 每一步都调用**按钮背后那个函数**，不是伪造鼠标事件。原因：
//   - 用户的抱怨是"点 connect 就崩溃 / 切模式黑屏"，那是行为层的问题，
//     把那个函数调一遍就复现，不需要真的点；
//   - 伪造事件要过 ImGui 的 hit test，窗口没焦点、布局一改就假失败。
//
// 每一步的判据都是**可观测状态**（帧缓冲 hash 变了没有、是不是全黑），
// 不是"没崩就算过"。切模式黑屏就是这么抓到的：函数没崩，
// 但屏从此不再刷新 —— 进程活着、画面死了。
#include "autopilot.h"

#include "core/crash_handler.h"
#include "core/log_panel.h"
#include "mirror/mirror_hid.h"
#include "oled/host_enc.h"
#include "oled/host_oled_ui.h"
#include "oled/host_panel.h"
#include "panels/input_panel.h"
#include "panels/panel_replay.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace Autopilot {

namespace {

bool        s_enabled = false;
unsigned    s_t0 = 0;
size_t      s_next = 0;
int         s_fail = 0;
bool        s_done = false;

/* 当前动作的观测量 */
unsigned    s_actT0 = 0;
unsigned    s_hashLast = 0;
unsigned    s_hashChanges = 0;
int         s_framesAtStart = 0;
int         s_stepsAtStart = 0;
int         s_swAtStart = 0;
unsigned    s_probeAt = 0;
bool        s_sawBlank = false;
bool        s_sawNonBlank = false;
const char *s_actName = "";
bool        s_actNeedsChange = true;
int         s_actMode = 1;

/* mode 3（投屏 + 遥控）的观测量 */
unsigned char s_mirrorPrev[2048];
bool        s_mirrorSawFrame = false;
bool        s_mirrorSawChange = false;
bool        s_mirrorKeySent = false;
unsigned    s_mirrorKeyAt = 0;
unsigned    s_mirrorFramesAtStart = 0;

FILE       *s_report = nullptr;

std::string ReportPath()
{
    char dir[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, dir, MAX_PATH);
    char *slash = strrchr(dir, '\\');
    if (slash) *slash = 0;
    return std::string(dir) + "\\autopilot_report.txt";
}

void Say(const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (s_report) { fprintf(s_report, "%s\n", line); fflush(s_report); }
    OutputDebugStringA("[autopilot] ");
    OutputDebugStringA(line);
    OutputDebugStringA("\n");

    /* **刻意不调 LogPanel::Add。**
     *
     * LogPanel 的每一行会镜像进 host_conmon，而 oled_ui.c 的 Console 页
     * 一直在读 /dev/conmon —— 也就是"自检自己写日志"会让屏幕上的
     * Console 页不断刷新，自检再用 hash 判"界面静止"就会自我打脸。
     * 这个反馈环正是第一版把"演示没关掉"和"控件在刷"混为一谈的原因。 */
}

/* 动作开始：清掉观测量。
 * mode: 0 = 不判定刷新；1 = 必须有刷新；2 = **必须静止**（手动模式的判据） */
void ActBegin(const char *name, int mode)
{
    s_actName = name;
    s_actT0 = GetTickCount();
    s_hashLast = host_panel_hash();
    s_framesAtStart = host_panel_frames();
    s_stepsAtStart = host_enc_steps_taken();
    s_swAtStart = host_enc_sw_edges();
    s_hashChanges = 0;
    s_sawBlank = false;
    s_sawNonBlank = false;
    s_actMode = mode;
    s_probeAt = 0;
    CrashHandler::Note(name);
    Say("--> %s   [t=%u ms, frames=%d]", name, s_actT0 - s_t0, s_framesAtStart);
}

/* 每帧采样（Tick 里调） */
void ActSample()
{
    unsigned h = host_panel_hash();
    if (h != s_hashLast) { s_hashChanges++; s_hashLast = h; }

    /* 每 200 ms 记一条：哪个动作、累计帧数、主循环还转不转。
     * 这一行是查"屏不刷新"的唯一直接证据 —— 不采样就只能猜。 */
    unsigned now = GetTickCount();
    if (now - s_probeAt >= 200) {
        s_probeAt = now;
        Say("    ....  t+%4u ms  frames=%d  hash=%08X  ui=%d",
            now - s_actT0, host_panel_frames(), h,
            host_oled_ui_running());
    }

    /* mode 3：投屏 + 遥控。观测量全部来自 MirrorHid（板子的真实画面）。
     *
     * 为什么要**发一次按键再去比帧内容**：板子的界面可以合法地静止
     * （停在同一页、动画播完），光看"收到新帧"证明不了遥控通。发一个
     * NEXT 之后画面必须换一页 —— 那才是"主机把按键送到了板上"。 */
    if (s_actMode == 3 && MirrorHid::IsOpen()) {
        unsigned char fb[2048];
        if (MirrorHid::Snapshot(fb)) {
            if (!s_mirrorSawFrame) {
                s_mirrorSawFrame = true;
                memcpy(s_mirrorPrev, fb, sizeof(fb));
            }
            else if (memcmp(fb, s_mirrorPrev, sizeof(fb))) {
                memcpy(s_mirrorPrev, fb, sizeof(fb));
                if (s_mirrorKeySent) s_mirrorSawChange = true;
            }
        }

        /* 先等 1.2 s 收几帧，再发键，之后 2.5 s 看画面变没变 */
        if (!s_mirrorKeySent && now - s_actT0 >= 1200) {
            if (MirrorHid::SendKey(1 /* NEXT */, 0)) {
                s_mirrorKeySent = true;
                s_mirrorKeyAt = now;
                Say("    info  已发遥控 NEXT");
            }
        }
    }

    /* 全黑 = 帧缓冲 2048 字节全 0。有内容的画面哪怕只有几个字也不算黑。
     * 只在前 1.5 s 判定：之后可能是用户/脚本故意关屏。 */
    if (now - s_actT0 < 1500) {
        if (host_panel_blank()) s_sawBlank = true;
        else                    s_sawNonBlank = true;
    }
}

/* 动作结束：判定 */
void ActEnd()
{
    unsigned ms = GetTickCount() - s_actT0;
    int frames = host_panel_frames() - s_framesAtStart;
    int steps  = host_enc_steps_taken() - s_stepsAtStart;
    int swEdges = host_enc_sw_edges() - s_swAtStart;
    bool ok = true;

    /* 判据用**帧数**而不是 hash：画面可以合法地静止（停在同一页、
     * 或者正在看一块不变的屏），但 oled_ui 线程有没有在刷是另一回事。
     * 用 hash 会把"合法的静止"误判成冻结。 */
    if (s_actMode == 1 && frames == 0) {
        ok = false;
        Say("    FAIL  %s —— %u ms 内 oled_ui 一次都没刷新（线程死了/黑屏）",
            s_actName, ms);
    }

    /* mode 2：手动模式下**不许有人喂按键**。
     *
     * 判据是编码器计数器，不是画面 hash —— 这一条是踩过坑才定下来的：
     * LUMEN 首页有 pulse / phase 弹簧动画（oled_ui.c 的 home_update），
     * 画面 hash 一直在变，但那是 UI 自己在动，不是"自走演示没关掉"。
     * 用 hash 判会永远 FAIL，用"/"永远也调不好"。
     *
     * 真正要抓的是：还有人往旋钮队列里塞格子 / 拉 SW 电平。
     * 演示脚本是唯一会这么做的非人类来源，所以 steps/swEdges 一涨就是没关掉。 */
    if (s_actMode == 2 && (steps != 0 || swEdges != 0)) {
        ok = false;
        Say("    FAIL  %s —— 手动模式下仍有人驱动按键：转 %d 格、SW 按下 %d 次"
            "（演示没关掉）", s_actName, steps, swEdges);
    }

    if (s_sawBlank && !s_sawNonBlank) {
        ok = false;
        Say("    FAIL  %s —— 帧缓冲一直全黑", s_actName);
    }

    /* mode 3：投屏 + 遥控。
     *
     * 两个硬判据，缺一不可：
     *   1. 收到帧           —— 板子真的在吐 chunk，主机真的拼得起来
     *   2. 发键后画面变了   —— 遥控真的把板子的界面推动了
     *
     * 没有板子时（MirrorHid 打不开）这一步跳过，由 ActMirrorVerify
     * 把 mode 设成 0，所以这里只处理"连上了"的情况。 */
    if (s_actMode == 3) {
        if (!MirrorHid::IsOpen()) {
            Say("    SKIP  %s —— HID 没连上（无板子）", s_actName);
            return;
        }
        if (!s_mirrorSawFrame) {
            ok = false;
            Say("    FAIL  %s —— 一帧都没收到", s_actName);
        }
        if (!s_mirrorKeySent) {
            ok = false;
            Say("    FAIL  %s —— 遥控按键没发出去", s_actName);
        } else if (!s_mirrorSawChange) {
            ok = false;
            Say("    FAIL  %s —— 发了 NEXT 但画面没变（遥控不通）", s_actName);
        }
    }

    if (ok) Say("    PASS  %s  (%u ms, 上屏 %d 帧, 按键 转%d/SW%d, hash 变 %u 次)",
                s_actName, ms, frames, steps, swEdges, s_hashChanges);
    else {
        Say("    diag  oled_ui 线程 %s, running=%d, frames %d->%d, 强杀 %d 次",
            host_oled_ui_running() ? "在跑" : "**不在跑**",
            host_oled_ui_running(), s_framesAtStart, host_panel_frames(),
            host_oled_ui_forced());
        s_fail++;
    }
}

/* ===== 动作 =====
 *
 * LUMEN 只刷新"脏页"（lm_ui.c:582-592），画面停在同一个页面时一帧都不发。
 * 所以凡是判"线程还活着"，都要先戳一格旋钮制造一次变化。
 *
 * 但"戳"和"判静止"（mode 2）不能同时做 —— 戳了就是自己制造变化。
 * mode 2 改判**编码器计数器**，见 ActEnd 的说明。
 */
void ActDemoOff()
{
    InputPanel::SetDemo(false);
    /* 不戳旋钮：这一步要验的是"没有别人再喂按键了"，
     * 判据是编码器计数器不涨（mode 2），与画面无关。 */
    ActBegin("切到手动操作 (demo off)，无人再驱动按键", 2);
}

void ActKnob()
{
    host_enc_post_steps(1);
    ActBegin("手动模式转一格旋钮", 1);
}

void ActDemoOn()
{
    InputPanel::SetDemo(true);
    host_enc_post_steps(1);
    ActBegin("切回自走演示 (demo on)", 1);
}

void ActConnectHid()
{
    /* 先切回手动。原因不是"为了测这个动作"，而是**判据需要**：
     * LUMEN 只刷脏页（lm_ui.c:582-592），而 demo 脚本里有一段
     * `{ DM_OK, 1, 2600 }` 的静态等待 —— 那 2.6 s 里画面合法地不动。
     * demo 模式下编码器又整段被跳过（oled_ui.c 的 `if (!s_demo)`），
     * 戳旋钮也没用。手动模式里戳一格必定产生脏页，frames 就必须涨，
     * 这样"屏死了"和"画面正好没变"才分得开。 */
    InputPanel::SetDemo(false);
    host_enc_post_steps(1);

    std::string err;
    CrashHandler::Note("MirrorHid::Open");
    bool ok = MirrorHid::Open(&err);
    if (ok) {
        Say("    info  HID 已连上");
        ActBegin("Connect HID + 收帧", 1);
    } else {
        Say("    info  HID 未连上：%s（没有板子，按跳过处理）", err.c_str());
        ActBegin("Connect HID（无板子，只要求不崩）", 0);
    }
}

void ActHidDisconnect()
{
    MirrorHid::Close();
    Say("    info  Close() 阻塞 %lu ms (%s)",
        (unsigned long)MirrorHid::LastCloseMs(), MirrorHid::LastCloseDetail());
    host_enc_post_steps(1);
    ActBegin("Disconnect HID + 转一格", 1);
}

void ActReplayDemo()
{
    PanelReplay::AddDemo();
    ActBegin("载入 DEMO.BIN 回放", 1);
}

/* 断开后再连一次。这一步专门验代次守卫：Close 之后旧 worker 可能还在
 * 一次 1.5 s 的超时里，紧接着 Open 会把 s_run 重新置 1 —— 没有代次
 * 检查的话旧 worker 会"复活"成第二个采集者，两边抢同一个设备。 */
void ActReconnect()
{
    std::string err;
    CrashHandler::Note("MirrorHid::Open (2nd)");
    bool ok = MirrorHid::Open(&err);
    if (ok) {
        Say("    info  第二次连上");
        ActBegin("断开后重连 HID", 1);
    } else {
        Say("    info  第二次未连上：%s", err.c_str());
        ActBegin("断开后重连（无板子，只要求不崩）", 0);
    }
}

/* 投屏 + 遥控一起验（本文件里唯一真正碰板子那条功能链的步骤）。 */
void ActMirrorVerify()
{
    memset(s_mirrorPrev, 0, sizeof(s_mirrorPrev));
    s_mirrorSawFrame = false;
    s_mirrorSawChange = false;
    s_mirrorKeySent = false;
    s_mirrorKeyAt = 0;
    ActBegin("投屏收帧 + 遥控 NEXT", MirrorHid::IsOpen() ? 3 : 0);
    if (!MirrorHid::IsOpen()) {
        Say("    info  HID 没连上，这一步跳过");
    }
}

struct Action {
    unsigned    atMs;
    const char *name;
    void      (*run)();
};

const Action kActions[] = {
    { 2000,  "demo off",        ActDemoOff },
    { 4500,  "knob",            ActKnob },
    { 6500,  "demo on",         ActDemoOn },
    { 9000,  "connect hid",     ActConnectHid },
    { 12500, "mirror + keys",   ActMirrorVerify },
    { 18000, "disconnect hid",  ActHidDisconnect },
    { 20500, "replay demo",     ActReplayDemo },
    { 24000, "reconnect hid",   ActReconnect },
    { 27500, "mirror + keys 2", ActMirrorVerify },
    { 33000, "disconnect hid2", ActHidDisconnect },
};
const size_t kN = sizeof(kActions) / sizeof(kActions[0]);

} // namespace

bool Enabled() { return s_enabled; }

void Begin()
{
    s_enabled = true;
    s_t0 = GetTickCount();

    s_report = fopen(ReportPath().c_str(), "wb");
    Say("OLED Simulator autopilot");
    Say("build   %s %s", __DATE__, __TIME__);
    Say("report  %s", ReportPath().c_str());
    Say("");
}

int ExitCode() { return s_fail ? 1 : 0; }

bool Tick()
{
    if (s_done) return true;

    unsigned now = GetTickCount() - s_t0;

    /* 第一个动作还没开始时不采样：s_actT0 还是 0，
     * 打出来的 t+ 会是一个荒谬的大数（曾经出现过 t+103427796 ms）。 */
    if (s_next > 0) ActSample();

    /* 到下一个动作的时刻 ⇒ 先把上一个判了 */
    if (s_next < kN && now >= kActions[s_next].atMs) {
        if (s_next > 0) ActEnd();
        kActions[s_next].run();
        s_next++;
        return false;
    }

    /* 全部动作跑完，再等 2.5 s 给最后一个动作判定 */
    if (s_next >= kN) {
        unsigned endAt = kActions[kN - 1].atMs + 2500;
        if (now >= endAt) {
            ActEnd();
            Say("");
            Say("%s   (%d 项失败)", s_fail ? "RESULT: FAIL" : "RESULT: PASS", s_fail);
            if (s_report) { fclose(s_report); s_report = nullptr; }
            s_done = true;
            return true;
        }
    }

    return false;
}

} // namespace Autopilot
