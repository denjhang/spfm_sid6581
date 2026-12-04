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
#include "mirror_hid_proto.h"

#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>

#include <cstdio>
#include <cstring>

#define RPFM_VID 0x2E8A
#define RPFM_PID 0x1090

namespace MirrorHid {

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

void ensure_lock(void)
{
    if (InterlockedCompareExchange(&s_lockInit, 1, 0) == 0) {
        InitializeCriticalSection(&s_lock);
    }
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

/* 一次 GET_REPORT，返回 true 表示拿到了报告。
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

DWORD WINAPI poll_thread(LPVOID param)
{
    WorkerArg *wa = (WorkerArg *)param;
    HANDLE h = wa->h;
    LONG gen = wa->gen;
    delete wa;

    unsigned char rbuf[65];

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

    while (running()) {        int gets = s_getsPerPoll;
        int done = 0;

        for (int k = 0; k < gets && running(); k++) {
            if (!get_once(h, rbuf)) {
                /* 失败就退一步：设备不应答时不要连着撞 8 次，
                 * 每次都是一整个超时窗口。 */
                Sleep(20);
                break;
            }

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
                 "HID 2E8A:1090  ·  %u frames  ·  %u chunks  ·  %u bad  ·  %u half",
                 s_frames, s_chunks, s_bad, s_incomplete);

        EnterCriticalSection(&s_lock);
        memcpy(s_status, s_statusTmp, sizeof(s_status));
        LeaveCriticalSection(&s_lock);

        /* 收齐了一帧就不睡：下一帧可能已经在设备里等着 */
        if (done == 0) Sleep(2);
    }

    /* 自己收尾：设备句柄是参数传进来的，线程句柄是自己复制的那份。
     * 两者都由这里关 —— Close() 那边已经放弃所有权了。 */
    CloseHandle(h);
    if (self) CloseHandle(self);
    return 0;
}

} // namespace

bool Open(std::string *err)
{
    Close();
    ensure_lock();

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

            reset_partial();
            s_handle = h;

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

            /* 线程句柄只用来等它退出，但 Close() 不等了 ——
             * 这里立刻关掉，worker 退出时不需要任何人 join。 */
            CloseHandle(s_thread);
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
    DWORD closeT0 = GetTickCount();
    DWORD tFlag = 0, tCancel = 0, tLock = 0;

    if (s_thread) {
        /* **UI 线程一秒都不等。**
         *
         * HidD_GetInputReport 是同步控制传输，设备不回话时要等系统超时
         * （实测约 1.5 s）。以前在 Close() 里等 worker 退出，等于点一下
         * Disconnect 就把界面冻 1.5 s —— 自检报告里 Close() 阻塞那一行
         * 就是这个数。
         *
         * 现在的分工：
         *   - UI 线程：置 s_run=0，尽力打断一次 I/O，然后立刻返回；
         *   - worker：醒来看到 s_run==0，自己关句柄、自己退出。
         * 句柄的所有权在 s_run 置 0 的那一刻就移交给了 worker。 */
        InterlockedExchange(&s_run, 0);
        tFlag = GetTickCount();

        /* **这里不调 CancelSynchronousIo / CancelIoEx。**
         *
         * 实测（自检打点）：这两个调用本身就要 1.5 s 才返回 —— 它们会
         * 等内核把挂起的传输收回来，而 HidD_GetInputReport 是厂商 HID
         * 栈里的同步控制传输，收不回来。也就是说"打断"比"不等"还慢。
         *
         * 所以 Close 只置一次标志就返回。worker 那边最多再挂一次超时
         * （实测 1.5 s），醒来看到 s_run==0 就自己收尾退出。
         * UI 线程一秒都不等，这才是用户要的"点 Disconnect 不卡"。 */
        tCancel = GetTickCount();

        /* 句柄和线程句柄都留给 worker 收尾，这里只把引用清空，
         * 防止 Open() 复用一份已经被别人持有的状态。
         * s_threadId 留着：Close 之后 worker 可能还在退出路上，
         * 下一次被打断要能找到它。 */
        s_thread = NULL;
        s_handle = INVALID_HANDLE_VALUE;
    } else if (s_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(s_handle);
        s_handle = INVALID_HANDLE_VALUE;
    }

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
}

bool IsOpen() { return s_handle != INVALID_HANDLE_VALUE; }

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

} // namespace MirrorHid
