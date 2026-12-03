// mirror_hid.cpp - HID 上行投屏（PC 端）
//
// 设备发现照抄 rp2350/tools/rpfm_link.c（同一块板、同一套 VID/PID，
// 那份代码在这台机器上验过）。
//
// 拼帧：按 frame_seq 归组，收满 chunk_total 才认。半帧直接丢，
// 不尝试"用后半帧 + 下一帧前半帧"拼 —— 那样会显示一张不存在的画面。

#include "mirror_hid.h"
#include "mirror_hid_proto.h"

#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>

#include <cstdio>
#include <cstring>
#include <vector>

#define RPFM_VID 0x2E8A
#define RPFM_PID 0x1090

namespace MirrorHid {

namespace {

HANDLE       s_handle = INVALID_HANDLE_VALUE;
int          s_getsPerPoll = 8;

unsigned     s_frames = 0;
unsigned     s_chunks = 0;
unsigned     s_bad = 0;
unsigned     s_incomplete = 0;

bool         s_have = false;
unsigned char s_fb[MHID_FRAME_BYTES];

// 正在拼的那一帧
int           s_curSeq = -1;
unsigned char s_partial[MHID_FRAME_BYTES];
bool          s_gotChunk[MHID_CHUNK_TOTAL];
int           s_gotCount = 0;

char          s_status[256];

void reset_partial()
{
    s_curSeq = -1;
    s_gotCount = 0;
    memset(s_gotChunk, 0, sizeof(s_gotChunk));
}

} // namespace

bool Open(std::string *err)
{
    Close();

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
            s_handle = h;
            Reset();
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
    if (s_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(s_handle);
        s_handle = INVALID_HANDLE_VALUE;
    }
    reset_partial();
    s_status[0] = 0;
}

bool IsOpen() { return s_handle != INVALID_HANDLE_VALUE; }

void SetGetsPerPoll(int n)
{
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    s_getsPerPoll = n;
}

int GetsPerPoll() { return s_getsPerPoll; }

int Poll(int getsPerFrame)
{
    if (s_handle == INVALID_HANDLE_VALUE) return 0;

    int gets = getsPerFrame > 0 ? getsPerFrame : s_getsPerPoll;
    int done = 0;

    /* 每次 GET_REPORT 回来 64 字节：前 20 是 RPFM，20..63 是投屏 chunk */
    unsigned char rbuf[65];

    for (int k = 0; k < gets; k++) {
        memset(rbuf, 0, sizeof(rbuf));
        rbuf[0] = 0;                       /* report id */

        if (!HidD_GetInputReport(s_handle, rbuf, sizeof(rbuf))) break;

        const unsigned char *pay = rbuf + 1 + MHID_PAYLOAD_OFS;

        /* 没开投屏：魔数不在，直接跳过 */
        if (pay[0] != MHID_MAGIC0 || pay[1] != MHID_MAGIC1) continue;

        int frame_seq   = pay[2];
        int chunk_idx   = pay[3];
        int chunk_total = pay[4];
        int chunk_len   = pay[5];

        if (chunk_total <= 0 || chunk_total > MHID_CHUNK_TOTAL ||
            chunk_idx < 0 || chunk_idx >= chunk_total ||
            chunk_len <= 0 || chunk_len > MHID_DATA_MAX) {
            s_bad++;
            continue;
        }

        s_chunks++;

        /* 换帧了：上一帧没收齐，丢掉 */
        if (frame_seq != s_curSeq) {
            if (s_curSeq >= 0 && s_gotCount > 0 && s_gotCount < chunk_total) {
                s_incomplete++;
            }
            reset_partial();
            s_curSeq = frame_seq;
            memset(s_partial, 0, sizeof(s_partial));
        }

        if (!s_gotChunk[chunk_idx]) {
            s_gotChunk[chunk_idx] = true;
            s_gotCount++;
        }

        int off = chunk_idx * MHID_DATA_MAX;
        memcpy(s_partial + off, pay + 6, (size_t)chunk_len);

        if (s_gotCount >= chunk_total) {
            memcpy(s_fb, s_partial, sizeof(s_fb));
            s_have = true;
            s_frames++;
            done++;
            reset_partial();
        }
    }

    snprintf(s_status, sizeof(s_status),
             "HID 2E8A:1090  ·  %u frames  ·  %u chunks  ·  %u bad  ·  %u half",
             s_frames, s_chunks, s_bad, s_incomplete);

    return done;
}

unsigned Frames()     { return s_frames; }
unsigned Chunks()     { return s_chunks; }
unsigned BadChunks()  { return s_bad; }
unsigned Incomplete() { return s_incomplete; }

bool HaveFrame() { return s_have; }

int Pixel(int x, int y)
{
    if (!s_have) return 0;

    /* HID 上行发的是**逻辑帧**（旋转已在板上做过），
     * 不像串口那条发的是旋转前的原始帧，所以这里不做反变换。 */
    if (x < 0 || x >= 128 || y < 0 || y >= 128) return 0;
    return (s_fb[(y >> 3) * 128 + x] >> (y & 7)) & 1;
}

const char *StatusLine() { return s_status; }

void Reset()
{
    s_frames = s_chunks = s_bad = s_incomplete = 0;
    s_have = false;
    memset(s_fb, 0, sizeof(s_fb));
    reset_partial();
    s_status[0] = 0;
}

} // namespace MirrorHid
