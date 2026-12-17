// mirror_hid.cpp - HID 上行投屏（PC 端）
//
// ## 一个必须说清楚的教训
//
// 第一版把 Poll() 直接放在 ImGui 主循环里。`HidD_GetInputReport` 是
// **同步控制传输**：设备一不回话，调用就卡到系统超时（约 5 秒）。
// 实测后果是主循环掉到 0.2 fps —— 界面定格，用户看到的就是"点 connect 就崩了"。
// 自检报告里那一行 `Connect HID + 收帧 (5062 ms, 刷新 1 次)` 就是它。
//
// 所以现在：**收帧在独立线程**，主线程只读一份加锁的快照。
// 设备再怎么抽风，UI 也不会跟着停。
//
// ## 拼帧
//
// 按 frame_seq 归组，收满 chunk_total 才认。半帧直接丢，不尝试
// "后半帧 + 下一帧前半帧" —— 那样会显示一张不存在的画面。
#include "mirror_hid.h"
#include "mpy_link.h"
#include "mirror_hid_proto.h"
#include "../core/log_file.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <setupapi.h>

#include <cstdio>
#include <cstring>

#define RPFM_VID 0x2E8A
#define RPFM_PID 0x1090

namespace MirrorHid {

/* 看门狗在匿名命名空间里要用它重新起采集线程，所以先声明在这里，
 * 而不是在匿名命名空间里（那样会变成另一个符号）。 */
bool Open(std::string *err);

namespace {

HANDLE              s_handle = INVALID_HANDLE_VALUE;
HANDLE              s_thread = NULL;
DWORD               s_threadId = 0;
volatile LONG       s_run    = 0;
int                 s_getsPerPoll = 8;
DWORD               s_closeMs = 0;   /* 上次 Close 阻塞了多久（自检用） */
char                s_closeDetail[128];
/* 代次。Close 之后 s_run 会被下一次 Open 重新置 1，旧 worker 若还在
 * 退出路上就会"复活"成第二个采集者，两边抢同一个设备、chunk 交错。
 * 每个 worker 记住自己那一代，对不上就退。 */
volatile LONG       s_gen = 0;
int                 s_failRounds = 0;   /* 连续"整轮一个报告都没拿到"的次数 */
volatile LONG       s_wedged = 0;       /* 1 = 设备不应答（正在/已经自愈） */
volatile LONG       s_recoveries = 0;   /* 自动端口复位成功的次数 */
volatile LONG       s_recovering = 0;   /* 1 = 正在做端口复位 */

/* ===== 看门狗 =====
 *
 * **为什么必须有它**：设备停摆时，卡住的往往不是 GET_REPORT，而是
 * SET_REPORT（发遥控按键那一下）。HidD_SetOutputReport / WriteFile 在
 * 设备楔死时可以**永不返回** —— 实测 libsoak 跑 10 分钟，fails 停在 1、
 * keys 停在 31、recoveries=0，采集线程整个挂在那一次写里，连"连续 3 轮
 * 失败"都数不到，自愈永远等不到触发条件。
 *
 * 所以另起一个看门狗线程，只看"采集线程最后一次成功拿到报告是什么时候"：
 * 超过 10 秒没有任何进展，就对采集线程 CancelSynchronousIo，把它从阻塞的
 * 控制传输里踢出来；采集线程随即拿到失败、数到 3 轮、进入端口复位自愈。
 *
 * CancelSynchronousIo 本身要 ~1.5 s 才返回（要等内核收回挂起的传输），
 * 但它是**有界**的，而且不在 UI 线程上。
 */
volatile LONG       s_progressTick = 0; /* 最后一次成功 GET 的 GetTickCount */
HANDLE              s_workerHandle = NULL;  /* 采集线程句柄（看门狗要用） */
HANDLE              s_workerDev = NULL;     /* 采集线程手里的设备句柄 */
volatile LONG       s_watchRun = 0;     /* 看门狗是否在跑 */
volatile LONG       s_watchKicks = 0;   /* 看门狗踢/重启了多少次 */
volatile LONG       s_watchRestart = 0; /* 1 = 这次 Open 是看门狗发起的 */

/* ===== 上行通道：中断 IN 还是 EP0 =====
 *
 * 2026-12-05 定型：投屏数据必须走**中断 IN**（`ReadFile`），不能走
 * `HidD_GetInputReport`（EP0 控制传输）。
 *
 * 实测证据（干净板子、每次断电重枚举、只发 GET、连 mirror 都删掉让
 * chunk 环恒空）：
 *
 *   342 次/s → 卡在 26,426 次 / 92 秒
 *    92 次/s → 卡在  4,478 次 / 63 秒
 *    20 次/s → 5,908 次跑满 300 秒不卡
 *
 * 也就是说卡死的是 **EP0 控制传输本身**，与 chunk 数据、与遥控 SET 都
 * 无关 —— 用户看到的"只能操作 5 秒"就是它。固件侧现在把状态 + chunk
 * 放在中断 IN 上连续送（`hiddev_push_report` → `rpfm_stream`），EP0 只
 * 承担频率极低的 SET_REPORT / GET_REPORT。
 *
 * 兼容性：老固件的中断 IN 端点从来没武装过，`ReadFile` 会永远等不到
 * 数据。所以这里先试中断 IN，连续超时若干次就退回 GET_REPORT ——
 * 新固件走新路，老固件照旧能看（只是照样会卡）。 */
enum { UPLINK_PROBE = 0, UPLINK_INTR = 1, UPLINK_EP0 = 2 };
volatile LONG       s_uplink = UPLINK_PROBE;
volatile LONG       s_intrFails = 0;    /* 中断 IN 连续拿不到数据的次数 */
volatile unsigned   s_intrReports = 0;

DWORD WINAPI watchdog_thread(LPVOID);

/* 统计与帧缓冲由 worker 线程写、UI 线程读，统一一把锁 */
CRITICAL_SECTION    s_lock;
volatile LONG       s_lockInit = 0;

unsigned            s_frames = 0;
unsigned            s_chunks = 0;
unsigned            s_bad = 0;
unsigned            s_incomplete = 0;
/* worker 写、UI 读，且 worker 不持锁（见 get_once）—— 全部走 Interlocked */
volatile unsigned   s_fails = 0;
volatile unsigned   s_timeouts = 0;

bool                s_have = false;
unsigned char       s_fb[MHID_FRAME_BYTES];

/* 这些只在 worker 线程里用，不需要锁 */
unsigned char       s_partial[MHID_FRAME_BYTES];
bool                s_gotChunk[MHID_CHUNK_TOTAL];
int                 s_curSeq = -1;
int                 s_gotCount = 0;

char                s_status[256];
char                s_statusTmp[256];

/* ===== 待发按键队列 =====
 *
 * **SET_REPORT 必须和 GET_REPORT 串行。** 实测：主机一边满速拉
 * GET_REPORT、一边另开一次 SET_REPORT，设备会把控制端点卡死 ——
 * 之后连 GET_REPORT 都只回 5 秒超时，只有重新上电才回来（e2e 就是这样
 * 卡在第 5 帧的）。
 *
 * 所以 UI 线程**只入队**，真正写设备的是采集线程：它在自己两次取样之间
 * 抽出待发的按键写出去。既然读写都在同一个线程里，就永远不会并发。
 * UI 线程一秒都不等，WriteFile 万一挂住也只是挂住采集线程。 */
#define KEYQ_DEPTH 16
unsigned char       s_keyq[KEYQ_DEPTH];
int                 s_keyHead = 0;
int                 s_keyTail = 0;
unsigned            s_keySeq = 0;
volatile unsigned   s_keysSent = 0;

/* ===== SW 电平（遥控的"按住"状态）=====
 *
 * **为什么要单独一条通道。** 板上 LUMEN 的 SW 是有状态的：
 *   - 页面底部那条按住进度条读的是 `keys.stable` 这个**电平**；
 *   - OK / BACK / 回主页三档由 lm_input 按电平持续时长判定。
 *
 * 以前遥控的 SW 被主机合成成 SendKey(OK/BACK) 两个离散事件 —— 主机按
 * 400/1200 ms 阈值猜，板上根本没有"正在按住"，于是进度条永远不出现、
 * 三档判定也跟着抖。用户的原话："长按回车看不见屏幕底下的动画条，
 * 按键操作特别不稳定。"
 *
 * 现在按下发 level=1、松开发 level=0（CMD_UI_SW 0x39），其余全交给板上的
 * lm_input —— 遥控 SW 和真按键走**同一条**状态机。
 *
 * 电平**不入队**：它是状态，不是事件。总在下一个 GET 之前写出。
 * s_swLevel / s_swDirty 用 Interlocked 交换，UI 线程只置值不等待。 */
volatile LONG       s_swLevel = 0;      /* 最近一次要求板子处于的电平 */
volatile LONG       s_swDirty = 0;      /* 1 = 还没写出去 */
volatile unsigned   s_swSent  = 0;

void ensure_lock(void)
{
    if (InterlockedCompareExchange(&s_lockInit, 1, 0) == 0) {
        InitializeCriticalSection(&s_lock);
    }
}

/* ===== 自动恢复：端口复位 =====
 *
 * 实测（nuttx-build/tools/wedge_evidence_2025-12-05.txt）：板子跑久了
 * EP0 会停摆，设备却仍然枚举着。此时
 *
 *   - 重新打开 HID 句柄       无效（不是主机侧句柄的问题）
 *   - SET_REPORT             也不行（整个 EP0 都停了）
 *   - 串口 reboot            不行
 *   - **USB 端口复位         有效**（内核 reset port，设备重新枚举）
 *   - VBUS 断电             一定有效，但需要物理动作
 *
 * 所以采集线程一旦连续 3 轮一个报告都拿不到，就自己做端口复位，然后
 * 重新打开设备继续收 —— 用户不需要知道这件事发生过，界面也不会停。
 * 这条路径和无头测出来的结果完全一致（tools/soakrecover.exe：300 秒里
 * 自愈 6 次，bad=0，每次都立刻恢复收帧）。
 */
static bool port_reset(void)
{
    DEVINST dn;
    CONFIGRET cr;

    cr = CM_Locate_DevNodeW(&dn, (DEVINSTID_W)L"USB\\VID_2E8A&PID_1090\\0101",
                            CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS) return false;

    CM_Disable_DevNode(dn, CM_DISABLE_UI_NOT_OK);
    Sleep(2000);
    cr = CM_Enable_DevNode(dn, 0);
    return cr == CR_SUCCESS;
}

/* 只打开设备，不碰统计、不起线程。自愈路径要用它重新拿一个句柄。
 *
 * overlapped = true 时带 FILE_FLAG_OVERLAPPED：中断 IN 的 ReadFile 必须
 * 用这种句柄，否则设备没数据时 ReadFile 会**阻塞到有数据为止**，采集
 * 线程就没法响应 Close()。 */
static HANDLE open_handle_ex(bool overlapped)
{
    GUID g;
    HidD_GetHidGuid(&g);

    HDEVINFO di = SetupDiGetClassDevsA(&g, nullptr, nullptr,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    SP_DEVICE_INTERFACE_DATA ifc;
    ifc.cbSize = sizeof(ifc);
    HANDLE found = INVALID_HANDLE_VALUE;

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, nullptr, &g, i, &ifc); i++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &ifc, nullptr, 0, &req, nullptr);

        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        if (!SetupDiGetDeviceInterfaceDetailA(di, &ifc, det, req, nullptr, nullptr)) {
            free(det);
            continue;
        }

        HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING,
                               overlapped ? FILE_FLAG_OVERLAPPED : 0, nullptr);
        free(det);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES a;
        a.Size = sizeof(a);
        if (HidD_GetAttributes(h, &a) && a.VendorID == RPFM_VID &&
            a.ProductID == RPFM_PID) {
            found = h;
            break;
        }
        CloseHandle(h);
    }

    SetupDiDestroyDeviceInfoList(di);
    return found;
}

static HANDLE open_handle(void)
{
    return open_handle_ex(false);
}

/* TerminateThread 之后必须重建：被杀线程可能正停在 Enter/Leave 之间，
 * 那样这把锁就永远没人放，之后 UI 线程第一次 Snapshot() 就挂死。 */
/* TerminateThread 之后必须重建锁：被杀线程可能正停在 Enter/Leave 之间，
 * 那样这把锁就永远没人放。
 *
 * **现在没有人调用它。** 当前策略是"worker 绝不长持锁 + UI 线程绝不等"，
 * 根本没有"必须强杀"这条路径 —— Close() 只置标志就返回，worker 自己
 * 在下一个超时后退出。留着这个函数是为了以后一旦有人在 worker 里加了
 * 跨锁的长操作，这里就是唯一的补救手段；删掉它，下一个人只会想到再去
 * TerminateThread。 */
void rebuild_lock(void)
{
    ensure_lock();
    DeleteCriticalSection(&s_lock);
    InitializeCriticalSection(&s_lock);
}

void reset_partial(void)
{
    s_curSeq = -1;
    s_gotCount = 0;
    memset(s_gotChunk, 0, sizeof(s_gotChunk));
}

/* 帧格式和 rpfm_fs / rpfm_sid 一样（板端 rpfm_rxreport 只认这一种）：
 *
 *   [0] cmd   [1] seq   [2] plen   [3..62] payload   [63] crc8(0..62)
 *   CRC 多项式 0x31、初值 0x00，和板端 rpfm_crc8 逐位一致。
 *
 * WriteFile 的缓冲要**多一个 report id 字节**（HID 驱动的约定），
 * 板端 hiddev.c 见到 65 字节且首字节为 0 就跳过它（fsprobe 也这么写）。 */
unsigned char crc8_frame(const unsigned char *d, int n)
{
    unsigned char c = 0;
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int j = 0; j < 8; j++)
            c = (c & 0x80) ? (unsigned char)((c << 1) ^ 0x31)
                           : (unsigned char)(c << 1);
    }
    return c;
}

/* 采集线程里调：把队列里的按键全部写出去。
 *
 * **只能在这个线程调**：它同时也在发 GET_REPORT，两者天然串行。
 * 一旦从 UI 线程单独发一次 SET_REPORT，设备控制端点会卡死（实测）。 */
void flush_keys(HANDLE h)
{
    for (;;) {
        int tail = s_keyTail;
        if (tail == s_keyHead) return;

        unsigned char ev = s_keyq[tail & (KEYQ_DEPTH - 1)];
        s_keyTail = tail + 1;

        unsigned char b[65];
        memset(b, 0, sizeof(b));
        b[0] = 0;                       /* report id */
        b[1] = 0x38;                    /* CMD_UI_KEY */
        b[2] = (unsigned char)(s_keySeq++ & 0xff);
        b[3] = 1;                       /* plen */
        b[4] = ev;
        b[64] = crc8_frame(b + 1, 63);

        DWORD n = 0;
        DWORD w0 = GetTickCount();
        BOOL okWrite = WriteFile(h, b, sizeof(b), &n, nullptr);
        DWORD wms = GetTickCount() - w0;

        /* 每一次真实的下行写都落一行。用户的抱怨"按键特别卡 / 长按看不到
         * 动画条 / 经常说 USB 断联"全在这一行上：wms 就是遥控的写时延，
         * 上百毫秒就是卡的原因；失败就是断联的那一刻。 */
        LogFile::Line("key: ev=0x%02X seq=%u -> %s in %lu ms",
                      ev, (unsigned)(b[2] & 0xff),
                      okWrite ? "ok" : "FAIL", (unsigned long)wms);

        if (!okWrite) {
            /* 写失败就丢掉这一格：重试会把采集线程卡在控制端点上，
             * 那样连帧都收不到了。按键是"按一下算一下"的东西。 */
            s_keyTail = tail;
            return;
        }
        s_keysSent++;
    }
}

/* 采集线程里调：把"SW 电平"写出去（CMD_UI_SW 0x39）。
 *
 * 电平是**状态**，所以不入队、不重试、总用最新的值：UI 线程按下 → 
 * level=1，松开 → level=0，中间那一段不需要任何事件。板子每帧把它和
 * 物理按键 OR 起来，进度条和三档判定全部由 lm_input 按时间完成。
 *
 * 只在电平真的变过时才写（dirty 标志），所以一直按住不会持续占链路。 */
void flush_sw(HANDLE h)
{
    if (InterlockedExchange(&s_swDirty, 0) == 0) return;

    LONG lvl = InterlockedCompareExchange(&s_swLevel, 0, 0);

    unsigned char b[65];
    memset(b, 0, sizeof(b));
    b[0] = 0;                           /* report id */
    b[1] = 0x39;                        /* CMD_UI_SW */
    b[2] = (unsigned char)(s_keySeq++ & 0xff);
    b[3] = 1;                           /* plen */
    b[4] = (unsigned char)(lvl ? 1 : 0);
    b[64] = crc8_frame(b + 1, 63);

    DWORD n = 0;
    DWORD w0 = GetTickCount();
    BOOL okWrite = WriteFile(h, b, sizeof(b), &n, nullptr);
    DWORD wms = GetTickCount() - w0;

    LogFile::Line("sw: level=%ld seq=%u -> %s in %lu ms",
                  (long)lvl, (unsigned)(b[2] & 0xff),
                  okWrite ? "ok" : "FAIL", (unsigned long)wms);

    if (!okWrite) {
        /* 写失败就把 dirty 立回去，下一轮再试 —— 电平是状态，
         * 丢掉一次会让板子一直以为键按着（或一直以为没按）。 */
        InterlockedExchange(&s_swDirty, 1);
        return;
    }

    s_swSent++;
}

/* 一次 GET_REPORT（EP0），返回 true 表示拿到了报告。
 *
 * **绝不在这里拿 s_lock**：这是唯一会阻塞几秒的调用（设备不回话时
 * Windows 的 HID 控制传输要等超时）。如果它持着锁，UI 线程就会跟着卡。
 * 计数改用 Interlocked，worker 全程不碰锁。
 *
 * 句柄**按值传入**：Close() 会把全局 s_handle 清成 INVALID，worker 若
 * 去读那个全局就会用到一个已经失效/已关闭的句柄。 */
bool get_once(HANDLE h, unsigned char *rbuf)
{
    memset(rbuf, 0, 65);
    rbuf[0] = 0;                       /* report id */

    if (!HidD_GetInputReport(h, rbuf, 65)) {
        DWORD e = GetLastError();
        InterlockedIncrement((volatile LONG *)&s_fails);
        if (e == 121 /* ERROR_SEM_TIMEOUT */ || e == 1460)
            InterlockedIncrement((volatile LONG *)&s_timeouts);
        return false;
    }
    return true;
}

/* 一次中断 IN 读取（新固件的上行）。
 *
 * 和 get_once 的区别是**它不经过 EP0**：设备按 bInterval 主动把报告推到
 * 端点上，主机只是取走。所以这里没有 5 秒超时那种灾难，只有"这一拍没
 * 数据"。用 overlapped + 事件等一个有限的时间，超时就取消，绝不无限阻塞。
 *
 * 读句柄必须是用 FILE_FLAG_OVERLAPPED 打开的（open_read_handle）。
 *
 * 布局：ReadFile 给的是**不含 report id** 的 64 字节报告，而调用方
 * （以及 EP0 那条路）都按 "rbuf[0] = report id, 数据从 rbuf+1 开始"
 * 解析，所以这里数据放到 rbuf+1，rbuf[0] 补 0。
 *
 * 返回 1 = 拿到一份，0 = 这一拍没有（超时/取消），-1 = 句柄级错误。 */
int read_once(HANDLE hr, HANDLE ev, unsigned char *rbuf, DWORD timeoutMs)
{
    OVERLAPPED ov;
    DWORD got = 0;
    BOOL ok;

    memset(&ov, 0, sizeof(ov));
    ov.hEvent = ev;
    ResetEvent(ev);

    memset(rbuf, 0, 65);

    /* **必须读 65 字节**，不是 64。
     *
     * HID 的 InputReportByteLength 含 1 字节 report ID，驱动要求请求长度
     * 正好等于它；少一字节 ReadFile 直接失败（GetLastError()=1784
     * ERROR_INVALID_USER_BUFFER），一个字节都收不到。踩过一次。
     *
     * 读回来的 rbuf[0] 是 report ID（本设备恒 0），后面 64 字节才是报告 ——
     * 和 EP0 那条路的布局完全一致，所以解析代码不用分叉。 */
    ok = ReadFile(hr, rbuf, 65, &got, &ov);
    if (!ok) {
        DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING) {
            return -1;
        }

        DWORD w = WaitForSingleObject(ev, timeoutMs);
        if (w != WAIT_OBJECT_0) {
            CancelIo(hr);
            WaitForSingleObject(ev, 1000);
            return 0;
        }

        if (!GetOverlappedResult(hr, &ov, &got, FALSE)) {
            return -1;
        }
    }

    if (got == 0) return 0;            /* 0 长度 = 这一拍没有内容 */
    return 1;
}

/* worker 线程：不停地收，收到的整帧落进 s_fb。
 *
 * 参数是**一个 struct**：自己那份设备句柄 + 自己那一代代次。
 * 句柄不能读全局 —— Close() 会把 s_handle 清掉；代次不能省 ——
 * Close 之后紧接着 Open 会把 s_run 重新置 1，旧 worker 若还在
 * 退出路上就会"复活"，变成两个采集者抢同一个设备。
 * 句柄的生命周期由 worker 自己管，退出时关掉。 */
struct WorkerArg {
    HANDLE       h;
    LONG         gen;
};

/* ===== 看门狗线程 =====
 *
 * 采集线程可能永远卡在一次 SET_REPORT 里（实测：10 分钟里 fails 停在 1、
 * keys 停在 31、recoveries=0 —— 整个线程挂在那一次写里）。那时它自己数
 * 不到"连续 3 轮失败"，自愈逻辑永远不会被触发。
 *
 * 更糟的是：**进程里还握着那个设备的句柄时，CM_Disable_DevNode 会一直
 * 阻塞**（驱动卸载不了）。实测第二次进这个分支时 `recovering=1` 就再没
 * 下来，deadline 一路涨到 92 秒 —— 看门狗自己也卡死了。
 *
 * 所以这里必须是**硬重启**，按顺序：
 *   1. CancelSynchronousIo —— 温和手段，先试
 *   2. 3 秒内还是没进展 ⇒ TerminateThread 采集线程（它是唯一卡住的人）
 *   3. 关掉它手里的设备句柄（现在没人持有，端口复位才做得动）
 *   4. rebuild_lock()：被杀线程可能正停在 Enter/Leave 之间
 *   5. 端口复位（此时能成功）
 *   6. 重新 Open()：起一个全新的采集线程
 */
DWORD WINAPI watchdog_thread(LPVOID)
{
    /* 8 s 没进展就动手。正常情况下每 ~110 ms 就刷新一次
     * （一帧 54 个 chunk × 2 ms），所以 8 s 一定是卡住了。 */
    const DWORD kStallMs = 8000;

    while (InterlockedCompareExchange(&s_watchRun, 1, 1) != 0) {
        Sleep(1000);

        if (InterlockedCompareExchange(&s_recovering, 1, 1) != 0) continue;

        DWORD last = (DWORD)InterlockedCompareExchange(&s_progressTick, 0, 0);
        if (GetTickCount() - last < kStallMs) continue;

        InterlockedIncrement(&s_watchKicks);
        InterlockedExchange(&s_wedged, 1);
        InterlockedExchange(&s_recovering, 1);

        /* 1) 温和手段：让卡住的那次同步 I/O 返回失败 */
        HANDLE wh = s_workerHandle;
        if (wh != NULL && wh != INVALID_HANDLE_VALUE) {
            CancelSynchronousIo(wh);
            Sleep(3000);
        }

        last = (DWORD)InterlockedCompareExchange(&s_progressTick, 0, 0);

        if (GetTickCount() - last < 3000) {
            /* 温和手段生效：采集线程已经醒了，剩下交给它的自愈逻辑 */
            InterlockedExchange(&s_recovering, 0);
            continue;
        }

        /* 2) 硬手段：杀掉采集线程，释放设备句柄 */
        InterlockedExchange(&s_run, 0);
        if (wh != NULL && wh != INVALID_HANDLE_VALUE) {
            TerminateThread(wh, 0);
            CloseHandle(wh);
            s_workerHandle = NULL;
        }

        HANDLE dh = s_workerDev;
        if (dh != NULL && dh != INVALID_HANDLE_VALUE) {
            CloseHandle(dh);
            s_workerDev = NULL;
        }
        s_handle = INVALID_HANDLE_VALUE;

        /* 被杀线程可能正停在锁里 */
        rebuild_lock();

        /* 3) 端口复位（现在没人在用那个设备了，能成功） */
        port_reset();
        Sleep(1500);

        InterlockedExchange(&s_recovering, 0);
        InterlockedExchange(&s_wedged, 0);

        /* 4) 重新起一个采集线程。Open() 会先 Close()（此时已是空状态）。
         * s_watchRestart 让 Close 别把看门狗自己也停掉 —— 这次重启是
         * 看门狗自己发起的。 */
        if (InterlockedCompareExchange(&s_watchRun, 1, 1) != 0) {
            std::string err;
            InterlockedExchange(&s_watchRestart, 1);
            Open(&err);
            InterlockedExchange(&s_watchRestart, 0);
            InterlockedIncrement(&s_recoveries);
        }

        Sleep(3000);
    }

    return 0;
}

/* 取一份上行报告。三态：
 *
 *   1  拿到了
 *   0  这一拍没有（中断 IN 空一拍，不算失败）
 *  -1  失败（真出错 / 老固件的 EP0 超时）
 *
 * 优先中断 IN。连续 kIntrGiveUp 拍一个字节都没有，就判定这块板子的
 * 固件还是老的（端点没武装），退回 EP0 —— 老固件至少还能用，只是照样
 * 会卡；新固件一上来第一拍就能拿到。 */
int fetch_report(HANDLE h, HANDLE hr, HANDLE ev, unsigned char *rbuf)
{
    if (InterlockedCompareExchange(&s_uplink, 1, 1) != UPLINK_EP0 &&
        hr != INVALID_HANDLE_VALUE) {
        int r = read_once(hr, ev, rbuf, 200);

        if (r > 0) {
            s_intrFails = 0;
            s_intrReports++;

            if (InterlockedCompareExchange(&s_uplink, UPLINK_INTR, UPLINK_INTR)
                == UPLINK_PROBE) {
                InterlockedExchange(&s_uplink, UPLINK_INTR);
                LogFile::Line("uplink: 中断 IN 已通（bInterval=1ms，不再走 EP0）");
            }
            return 1;
        }

        if (r == 0) {
            if (++s_intrFails < 8) {
                return 0;
            }

            /* 8 × 200 ms 都没有一个字节：这块板子的中断 IN 没被武装，
             * 也就是老固件。退回 EP0，行为和 v1.14 完全一样。 */
            InterlockedExchange(&s_uplink, UPLINK_EP0);
            LogFile::Line("uplink: 中断 IN 无数据（老固件？）→ 退回 EP0");
        }
    }

    return get_once(h, rbuf) ? 1 : -1;
}

DWORD WINAPI poll_thread(LPVOID param)
{
    WorkerArg *wa = (WorkerArg *)param;
    HANDLE h = wa->h;
    LONG gen = wa->gen;
    delete wa;

    unsigned char rbuf[65];

    /* 中断 IN 的读句柄必须是 overlapped 的（见 open_handle_ex），
     * 否则设备这一拍没数据时 ReadFile 会把线程按在那里，Close 就等不到
     * 它退出。写（SET_REPORT）仍用原来那个非 overlapped 的 h。 */
    HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    HANDLE hr = open_handle_ex(true);

    if (hr == INVALID_HANDLE_VALUE || ev == NULL) {
        InterlockedExchange(&s_uplink, UPLINK_EP0);
        LogFile::Line("uplink: 打不开 overlapped 句柄，走 EP0");
    }

    HANDLE self = NULL;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                    GetCurrentProcess(), &self, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    s_threadId = GetCurrentThreadId();

    /* running()：标志还立着 **且** 还是自己那一代 */
    auto running = [gen]() {
        return InterlockedCompareExchange(&s_run, 1, 1) != 0 &&
               InterlockedCompareExchange(&s_gen, gen, gen) == gen;
    };

    InterlockedExchange(&s_progressTick, (LONG)GetTickCount());

    while (running()) {
        /* 中断 IN 模式下不用 GetsPerPoll：read_once 自己有 200 ms 超时，
         * 设备有数据就返回，天然跟着设备的 bInterval 走。 */
        int gets = (InterlockedCompareExchange(&s_uplink, 1, 1) == UPLINK_INTR)
                       ? 1 : s_getsPerPoll;
        int done = 0;

        /* 先发按键再收帧：两者都在这一个线程里，永远串行。
         * 顺序反过来也行，但"发完立刻能收到新画面"更符合直觉。 */
        flush_keys(h);
        flush_sw(h);

        /* **连续多轮一个报告都拿不到，就认定设备不应答，停手。**
         *
         * 实测（v5 固件）：高频 GET_REPORT 打一段时间之后，板子的 EP0
         * 会彻底不应答 —— 之后每次调用都等满 5 秒超时，**重新打开句柄
         * 也没用**，只有断电/复位才能恢复（见 docs/实时投屏_HID.md §5）。
         *
         * 那是固件侧的问题，主机这边唯一能做的是别再撞：否则界面会
         * 一直卡在 5 秒超时的节奏里，看起来像整个程序挂了。 */
        if (s_failRounds >= 3 && !s_recovering && running()) {
            /* **不再停手，改为自愈。**
             *
             * 以前这里直接 s_run = 0 收摊，用户看到"设备已停止应答，
             * 请重新上电"。可是实测端口复位（内核 reset port）就能救回来
             * （见上面 port_reset 的注释），而这一步完全是软件能做的。
             *
             * 采集线程自己做，UI 线程不受影响：界面顶上会短暂显示
             * "正在恢复"，一般 3~6 秒后画面自己回来。
             */
            InterlockedExchange(&s_wedged, 1);
            InterlockedExchange(&s_recovering, 1);

            int recovered = 0;

            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;

            if (hr != INVALID_HANDLE_VALUE) {
                CloseHandle(hr);
                hr = INVALID_HANDLE_VALUE;
            }

            if (port_reset()) {
                Sleep(1200);

                for (int k = 0; k < 6 && running(); k++) {
                    h = open_handle();
                    if (h != INVALID_HANDLE_VALUE) {
                        unsigned char probe[65];
                        memset(probe, 0, sizeof(probe));
                        if (HidD_GetInputReport(h, probe, 65)) {
                            recovered = 1;
                            break;
                        }
                        CloseHandle(h);
                        h = INVALID_HANDLE_VALUE;
                    }
                    Sleep(700);
                }

                /* 中断 IN 的句柄要在重新枚举之后单独再开一次 —— 它绑的是
                 * 旧的接口实例，端口复位之后就失效了。 */
                if (recovered) {
                    hr = open_handle_ex(true);
                    InterlockedExchange(&s_uplink, UPLINK_PROBE);
                    s_intrFails = 0;
                }
            }

            if (recovered) {
                InterlockedIncrement(&s_recoveries);
                s_failRounds = 0;
                InterlockedExchange(&s_wedged, 0);
                InterlockedExchange(&s_recovering, 0);
                reset_partial();
                continue;               /* 用新句柄继续收 */
            }

            /* 复位也没救回来：这次真的停手，但是把话说清楚 */
            InterlockedExchange(&s_recovering, 0);
            InterlockedExchange(&s_run, 0);
            return 0;
        }

        for (int k = 0; k < gets && running(); k++) {
            /* **EP0 模式下每次取样前必须让出 2 ms。**
             *
             * 这里原来是 `if (k && (k & 15) == 0) Sleep(2)` —— 一轮只取
             * 8 次（GetsPerPoll 默认 8），k 永远到不了 16，于是**一次都
             * 没睡**。整轮 8 次 GET_REPORT 背靠背打出去，下一轮紧接着
             * 又来，实际就是无节流连打。后果就是 EP0 楔死。
             *
             * 中断 IN 模式不需要这个节流：read_once 自己带 200 ms 超时，
             * 设备没数据时它就在那儿等，本来就是"按设备节奏"。 */
            int got;

            if (InterlockedCompareExchange(&s_uplink, 1, 1) != UPLINK_INTR) {
                Sleep(2);
            }

            got = fetch_report(h, hr, ev, rbuf);
            if (got < 0) {
                /* 失败就退一步：设备不应答时不要连着撞 8 次，
                 * 每次都是一整个超时窗口。 */
                s_failRounds++;
                Sleep(20);
                break;
            }

            if (got == 0) {
                /* 中断 IN 空一拍：没数据，但设备活着 —— 不算失败。 */
                continue;
            }

            /* 拿到一个报告就把"连续失败轮数"清零 —— 只要还有数据在来，
             * 就不该判死。同时刷新看门狗看到的进展时刻。 */
            s_failRounds = 0;
            InterlockedExchange(&s_progressTick, (LONG)GetTickCount());

            const unsigned char *pay = rbuf + 1 + MHID_PAYLOAD_OFS;

            if (pay[0] != MHID_MAGIC0 || pay[1] != MHID_MAGIC1) continue;

            int frame_seq   = pay[2];
            int chunk_idx   = pay[3];
            int chunk_total = pay[4];
            int chunk_len   = pay[5];

            if (chunk_total <= 0 || chunk_total > MHID_CHUNK_TOTAL ||
                chunk_idx < 0 || chunk_idx >= chunk_total ||
                chunk_len <= 0 || chunk_len > MHID_DATA_MAX) {
                EnterCriticalSection(&s_lock); s_bad++; LeaveCriticalSection(&s_lock);
                continue;
            }

            EnterCriticalSection(&s_lock); s_chunks++; LeaveCriticalSection(&s_lock);

            /* 换帧了：上一帧没收齐，丢掉 */
            if (frame_seq != s_curSeq) {
                if (s_curSeq >= 0 && s_gotCount > 0 && s_gotCount < chunk_total) {
                    EnterCriticalSection(&s_lock); s_incomplete++; LeaveCriticalSection(&s_lock);
                }
                reset_partial();
                s_curSeq = frame_seq;
                memset(s_partial, 0, sizeof(s_partial));
            }

            if (!s_gotChunk[chunk_idx]) {
                s_gotChunk[chunk_idx] = true;
                s_gotCount++;
            }

            /* 越界钳制：最后一包 53*38 + 34 = 2048 正好，但设备若报大一点
             * 就只能写到帧尾 —— 少了这段就是 4 字节越界。 */
            int off = chunk_idx * MHID_DATA_MAX;
            if (off >= MHID_FRAME_BYTES) continue;
            int n = chunk_len;
            if (n > MHID_FRAME_BYTES - off) n = MHID_FRAME_BYTES - off;
            memcpy(s_partial + off, pay + 6, (size_t)n);

            if (s_gotCount >= chunk_total) {
                EnterCriticalSection(&s_lock);
                memcpy(s_fb, s_partial, sizeof(s_fb));
                s_have = true;
                s_frames++;
                LeaveCriticalSection(&s_lock);

                done++;
                reset_partial();
            }
        }

        snprintf(s_statusTmp, sizeof(s_statusTmp),
                 "HID 2E8A:1090  ·  %s  ·  %u frames  ·  %u chunks  ·  %u bad  ·  %u half",
                 InterlockedCompareExchange(&s_uplink, 1, 1) == UPLINK_INTR
                     ? "INTR" : "EP0",
                 s_frames, s_chunks, s_bad, s_incomplete);

        EnterCriticalSection(&s_lock);
        memcpy(s_status, s_statusTmp, sizeof(s_status));
        LeaveCriticalSection(&s_lock);

        /* 中断 IN 模式不睡：设备每 1 ms 推一份，Sleep 只会把读数留给
         * 驱动的队列，反而丢帧。EP0 模式仍然要那 2 ms 节流。 */
        if (done == 0 &&
            InterlockedCompareExchange(&s_uplink, 1, 1) != UPLINK_INTR) {
            Sleep(2);
        }
    }

    /* 自己收尾：设备句柄是参数传进来的，线程句柄是自己复制的那份。
     * 两者都由这里关 —— Close() 那边已经放弃所有权了。
     *
     * 定时器精度也由这里还：Close() 不等我们（那是"点断开不卡 UI"的
     * 前提），所以它不敢提前降精度，否则我们还挂在一次超时里的时候
     * Sleep(2) 又变成 15.6 ms。 */
    /* 退出前把 SW 电平收尾成 0：这一句在**采集线程自己**里执行，所以
     * 不会和 GET/SET_REPORT 并发（Close() 只改状态，不碰设备）。
     * 板子重新配置时也会清零，这个是双保险。 */
    if (h != INVALID_HANDLE_VALUE) {
        InterlockedExchange(&s_swLevel, 0);
        InterlockedExchange(&s_swDirty, 1);
        flush_sw(h);
        CloseHandle(h);
    }
    if (hr != INVALID_HANDLE_VALUE) CloseHandle(hr);
    if (ev != NULL) CloseHandle(ev);
    if (self) CloseHandle(self);
    timeEndPeriod(1);
    return 0;
}

} // namespace

bool Open(std::string *err)
{
    Close();
    ensure_lock();
    if (MpyLink::Selected()) {
        Reset();
        return MpyLink::Open(err);
    }

    /* **把系统定时器精度提到 1 ms。**
     *
     * Windows 默认的 Sleep 粒度是 ~15.6 ms，所以采集线程里那句
     * `Sleep(2)` 实际睡 15 ms —— 8 次取样就 120 ms，54 个 chunk 要
     * 0.8 秒才凑一帧：实测只有 **1.2 屏/s**，看起来就像"画面一顿一顿"。
     *
     * timeBeginPeriod(1) 让 Sleep(2) 真的睡 2 ms，一帧 ≈ 110 ms ≈ 9 屏/s。
     * 这个调用是进程级的，Close() 里配对 timeEndPeriod(1)。
     * 代价是整机定时器分辨率变高（多耗一点电），对一个调试工具完全可以接受。 */
    timeBeginPeriod(1);

    GUID g;
    HidD_GetHidGuid(&g);

    HDEVINFO di = SetupDiGetClassDevsA(&g, nullptr, nullptr,
                                       DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) {
        if (err) *err = "SetupDiGetClassDevs failed";
        return false;
    }

    SP_DEVICE_INTERFACE_DATA ifc;
    ifc.cbSize = sizeof(ifc);

    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(di, nullptr, &g, i, &ifc); i++) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &ifc, nullptr, 0, &req, nullptr);

        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
            (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(req);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);

        if (!SetupDiGetDeviceInterfaceDetailA(di, &ifc, det, req, nullptr, nullptr)) {
            free(det);
            continue;
        }

        HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        free(det);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES a;
        a.Size = sizeof(a);
        if (HidD_GetAttributes(h, &a) && a.VendorID == RPFM_VID &&
            a.ProductID == RPFM_PID) {
            SetupDiDestroyDeviceInfoList(di);

            EnterCriticalSection(&s_lock);
            s_frames = s_chunks = s_bad = s_incomplete = s_fails = s_timeouts = 0;
            s_have = false;
            memset(s_fb, 0, sizeof(s_fb));
            s_status[0] = 0;
            LeaveCriticalSection(&s_lock);

            /* 按键队列跨连接不清：上一次没发出去的按键留着，
             * 新连接一建立就按原顺序发出去，比悄悄丢掉更符合预期。 */

            reset_partial();
            s_handle = h;
            s_failRounds = 0;
            InterlockedExchange(&s_wedged, 0);

            /* 每次连接都重新探测上行通道：不知道这块板子刷的是新固件还是
             * 老的，让 fetch_report 用实际数据说话。 */
            InterlockedExchange(&s_uplink, UPLINK_PROBE);
            s_intrFails = 0;
            s_intrReports = 0;

            InterlockedExchange(&s_run, 1);
            InterlockedIncrement(&s_gen);

            WorkerArg *wa = new WorkerArg;
            wa->h = h;
            wa->gen = InterlockedCompareExchange(&s_gen, 0, 0);

            s_thread = CreateThread(nullptr, 0, poll_thread, wa, 0, nullptr);
            if (!s_thread) {
                InterlockedExchange(&s_run, 0);
                delete wa;
                CloseHandle(h);
                s_handle = INVALID_HANDLE_VALUE;
                if (err) *err = "CreateThread failed";
                return false;
            }

            /* 线程句柄要留着：看门狗要用它对采集线程 CancelSynchronousIo。
             * 以前这里立刻关掉（"worker 退出时不需要任何人 join"），但
             * 那也让"把一个卡在控制传输里的线程踢出来"失去了唯一的手段。 */
            s_workerHandle = s_thread;
            s_workerDev    = h;     /* 看门狗要用它关句柄 */
            s_thread = NULL;        /* 所有权移交给 s_workerHandle */

            /* **只允许一个看门狗。**
             *
             * 看门狗自己会调 Open() 重启采集线程，而 Open() 开头会走
             * Close()。如果每次都无条件再起一个看门狗，重启 N 次就堆了
             * N 个看门狗，它们会同时对同一个线程动手 —— 越救越乱。
             * 用 CompareExchange 保证只有一个能创建成功。 */
            if (InterlockedCompareExchange(&s_watchRun, 1, 0) == 0) {
                HANDLE wd = CreateThread(nullptr, 0, watchdog_thread,
                                         nullptr, 0, nullptr);
                if (wd) CloseHandle(wd);
            }

            return true;
        }
        CloseHandle(h);
    }

    SetupDiDestroyDeviceInfoList(di);
    if (err) *err = "device 2E8A:1090 not found";
    return false;
}

void Close()
{
    if (MpyLink::Active()) {
        MpyLink::Close();
        Reset();
        return;
    }
    DWORD closeT0 = GetTickCount();
    DWORD tFlag = 0, tCancel = 0, tLock = 0;

    /* **判据是"有没有采集线程"，不是 s_thread。**
     *
     * 这里原来写成 `if (s_thread)`，而 Open() 起完线程就把 s_thread 清成
     * NULL（所有权交给 s_workerHandle，看门狗要用）。于是 **Close() 永远
     * 进不了这个分支**，后果是：
     *
     *   - s_run 从来没被置 0，采集线程一直在跑；
     *   - 看门狗也没停，它在模拟模式下照样每 8 秒对板子做一次端口复位；
     *   - 还掉进 else 分支 CloseHandle(s_handle)，把 worker 正用着的
     *     句柄从底下关掉。
     *
     * 切几次模式就积下好几个采集线程 + 好几个看门狗，板子被反复端口复位，
     * 于是**投屏模式永远停在"等第一帧"**。这就是"投屏从来没正常过"的真
     * 正原因（2026-12-05 自检复现：第二次进投屏 frames 冻在 3）。
     */
    bool haveWorker = (s_thread != NULL) || (s_workerHandle != NULL);

    /* **这里不能写 SW=0。**
     *
     * 第一版在这里同步发了一次 CMD_UI_SW(0)，结果是自检直接失败：
     * Close() 跑在 UI 线程上，而采集线程此刻正在做 GET/SET_REPORT ——
     * 两个线程同时打控制端点正是本文件开头反复警告的那件事（设备
     * 会卡到 5 秒超时）。实测：`fails=1 chunks=0`、Close 阻塞 3734 ms。
     *
     * 正确的做法是**只改状态**：把 s_swLevel 清 0 并置 dirty，让采集
     * 线程在退出前顺手把 0 写出去（它本来就串行做这件事）。板子那边
     * 还有第二道保险：USB 断开重新配置时 mirror_shm 的清零分支会把
     * sw_level 归零。
     */
    InterlockedExchange(&s_swLevel, 0);

    if (haveWorker) {
        /* **UI 线程一秒都不等。**
         *
         * HidD_GetInputReport 是同步控制传输，设备不回话时要等系统超时
         * （实测约 1.5 s）。所以这里只发"停"信号就返回：
         *   - s_run = 0：worker 在循环顶部看到就退；
         *   - s_gen++：即使 s_run 又被下一次 Open 置回 1，这个 worker 的
         *     代次也对不上，永远不会"复活"；
         *   - 句柄由 worker 自己 CloseHandle（它手里那份 h），这里不碰。
         */
        InterlockedExchange(&s_run, 0);
        InterlockedIncrement(&s_gen);
        tFlag = GetTickCount();

        /* **这里不调 CancelSynchronousIo / CancelIoEx。**
         *
         * 实测：这两个调用本身就要 1.5 s 才返回（要等内核把挂起的传输
         * 收回来）。"打断"比"不等"还慢，所以 Close 只发信号。 */
        tCancel = GetTickCount();

        s_thread = NULL;
        s_handle = INVALID_HANDLE_VALUE;

        /* **看门狗必须停。** 否则它在模拟模式下也会继续对本设备做端口
         * 复位（它只看 s_progressTick，而这个线程已经不刷新了）。
         *
         * 例外：看门狗自己发起重启时不能停它 —— 它正在这个调用栈上，
         * 停了下一个 Sleep 之后就退出，"自动恢复"就只发生一次。 */
        HANDLE wh = s_workerHandle;
        HANDLE dh = s_workerDev;
        s_workerHandle = NULL;
        s_workerDev    = NULL;

        if (InterlockedCompareExchange(&s_watchRestart, 1, 1) == 0) {
            InterlockedExchange(&s_watchRun, 0);

            /* **保证不留僵尸采集线程，也不留脏设备。**
             *
             * 只发 s_run=0 是不够的：线程可能正卡在一次 HID 控制传输里，
             * 要等 5 秒超时才醒来。那时它手里还握着设备句柄，而切回投屏
             * 会再开一个 —— 两个采集者抢同一个设备，chunk 交错、帧永远
             * 拼不齐。
             *
             * 更要紧的是：**在线程正卡着控制传输的时候硬关句柄，设备侧
             * 会留在"EP0 已发出但没人收尾"的状态**，之后新句柄每一次
             * GET 都不返回（实测：重进投屏 chunks 停在 9 就再也不动）。
             *
             * 所以顺序是：先等它自己退（正常情况 0 ms），实在不行才强杀，
             * 强杀之后**做一次端口复位**把设备恢复到干净状态。
             */
            bool killed = false;

            if (wh) {
                if (WaitForSingleObject(wh, 1500) != WAIT_OBJECT_0) {
                    TerminateThread(wh, 0);
                    rebuild_lock();      /* 可能停在锁里 */
                    killed = true;
                }
                CloseHandle(wh);
            }

            if (killed) {
                if (dh != NULL && dh != INVALID_HANDLE_VALUE) CloseHandle(dh);
                port_reset();            /* 把 EP0 收拾干净，下一次 Open 才干净 */
            }
        } else {
            /* 重启路径：旧 worker 已经被 TerminateThread 掉，句柄已经关了 */
        }
    } else if (s_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(s_handle);
        s_handle = INVALID_HANDLE_VALUE;
    }

    /* 丢帧：下次进投屏必须老老实实从"等第一帧"开始，不能拿上一次的
     * 画面冒充。 */
    ensure_lock();
    EnterCriticalSection(&s_lock);
    s_have = false;
    memset(s_fb, 0, sizeof(s_fb));
    LeaveCriticalSection(&s_lock);

    reset_partial();
    ensure_lock();
    EnterCriticalSection(&s_lock);
    s_status[0] = 0;
    LeaveCriticalSection(&s_lock);
    tLock = GetTickCount();

    s_closeMs = tLock - closeT0;
    snprintf(s_closeDetail, sizeof(s_closeDetail),
             "flag %lu ms, cancel %lu ms, lock %lu ms",
             (unsigned long)(tFlag - closeT0),
             (unsigned long)(tCancel - tFlag),
             (unsigned long)(tLock - tCancel));

    /* 和 Open 里的 timeBeginPeriod(1) 配对。
     *
     * worker 自己退出时也会 timeEndPeriod(1)，重复调用无害（引用计数）。
     * 这里**必须**降回来：采集线程已经不该再存在了，否则整个进程的
     * 定时器精度会一直挂在 1 ms（白白多耗电）。 */
    timeEndPeriod(1);
}

bool IsOpen() { return MpyLink::Active() || s_handle != INVALID_HANDLE_VALUE; }

void SetGetsPerPoll(int n)
{
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    s_getsPerPoll = n;
}

int GetsPerPoll() { return s_getsPerPoll; }

/* 保留这个签名：worker 自己在收，主线程调它只是"确保线程还在跑"。
 * 返回值恒 0 —— 收帧数看 Frames()。 */
int Poll(int)
{
    if (MpyLink::Active()) {
        unsigned char pixels[2048];
        int result = MpyLink::Poll(pixels);
        if (result > 0) {
            EnterCriticalSection(&s_lock);
            memcpy(s_fb, pixels, sizeof(pixels));
            s_have = true;
            ++s_frames;
            LeaveCriticalSection(&s_lock);
        } else if (result < 0) {
            ++s_fails;
            MpyLink::Close();
        }
        return result;
    }
    return 0;
}

unsigned Frames()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    unsigned v = s_frames; LeaveCriticalSection(&s_lock); return v;
}

unsigned Chunks()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    unsigned v = s_chunks; LeaveCriticalSection(&s_lock); return v;
}

unsigned BadChunks()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    unsigned v = s_bad; LeaveCriticalSection(&s_lock); return v;
}

unsigned Incomplete()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    unsigned v = s_incomplete; LeaveCriticalSection(&s_lock); return v;
}

unsigned Fails()
{
    return (unsigned)InterlockedCompareExchange((volatile LONG *)&s_fails, 0, 0);
}

unsigned Timeouts()
{
    return (unsigned)InterlockedCompareExchange((volatile LONG *)&s_timeouts, 0, 0);
}

bool Wedged()
{
    return InterlockedCompareExchange(&s_wedged, 1, 1) != 0;
}

bool Recovering()
{
    return InterlockedCompareExchange(&s_recovering, 1, 1) != 0;
}

unsigned Recoveries()
{
    return (unsigned)InterlockedCompareExchange(&s_recoveries, 0, 0);
}

unsigned WatchdogKicks()
{
    return (unsigned)InterlockedCompareExchange(&s_watchKicks, 0, 0);
}

bool HaveFrame()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    bool v = s_have; LeaveCriticalSection(&s_lock); return v;
}

int Pixel(int x, int y)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 128) return 0;

    ensure_lock(); EnterCriticalSection(&s_lock);
    int on = s_have
             ? ((s_fb[(y >> 3) * 128 + x] >> (y & 7)) & 1)
             : 0;
    LeaveCriticalSection(&s_lock);
    return on;
}

const char *StatusLine() { return s_status; }

DWORD LastCloseMs() { return s_closeMs; }
const char *LastCloseDetail() { return s_closeDetail; }

bool Snapshot(unsigned char *out2048)
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    bool v = s_have;
    if (v) memcpy(out2048, s_fb, MHID_FRAME_BYTES);
    LeaveCriticalSection(&s_lock);
    return v;
}

void Reset()
{
    ensure_lock(); EnterCriticalSection(&s_lock);
    s_frames = s_chunks = s_bad = s_incomplete = s_fails = s_timeouts = 0;
    s_have = false;
    memset(s_fb, 0, sizeof(s_fb));
    s_status[0] = 0;
    LeaveCriticalSection(&s_lock);
    reset_partial();
}

/* ===== 遥控按键（只入队）=====
 *
 * 真正写给设备的是采集线程（见 flush_keys 的注释：SET_REPORT 和
 * GET_REPORT 必须串行，并发会卡死控制端点）。这里只把事件推进队列，
 * 一秒都不等，所以 UI 线程永远不会因为按键卡住。
 *
 * key  0 PREV / 1 NEXT / 2 OK / 3 BACK
 * kind 0 PRESS / 1 LONG
 */
bool SendKey(int key, int kind)
{
    if (MpyLink::Active()) {
        if (!MpyLink::Key(key)) return false;
        ++s_keysSent;
        return true;
    }
    if (s_handle == INVALID_HANDLE_VALUE) return false;
    if (key < 0 || key > 3) return false;
    if (kind != 0 && kind != 1) kind = 0;

    int head = s_keyHead;
    if (head - s_keyTail >= KEYQ_DEPTH) {
        return false;               /* 队列满：丢掉，别在 UI 线程里等 */
    }

    s_keyq[head & (KEYQ_DEPTH - 1)] =
        (unsigned char)(((kind & 0x0f) << 4) | (key & 0x0f));
    s_keyHead = head + 1;
    return true;
}

unsigned KeysSent()
{
    return s_keysSent;
}

unsigned SwSent()
{
    return s_swSent;
}

bool SendSw(int level)
{
    if (MpyLink::Active()) {
        ++s_swSent;
        return MpyLink::Switch(level != 0);
    }
    if (s_handle == INVALID_HANDLE_VALUE) return false;

    LONG want = level ? 1 : 0;

    /* 只有真的变了才置 dirty：一直按着不重复占链路。
     * 注意**必须比较后再置**，否则按住期间每帧都会写一次。 */
    LONG cur = InterlockedCompareExchange(&s_swLevel, 0, 0);
    if (cur == want) return true;

    InterlockedExchange(&s_swLevel, want);
    InterlockedExchange(&s_swDirty, 1);
    return true;
}

} // namespace MirrorHid

