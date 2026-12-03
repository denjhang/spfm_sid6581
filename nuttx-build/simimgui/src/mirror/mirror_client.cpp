// mirror_client.cpp - 串口实时镜像客户端
//
// 切包策略：**按魔数重同步**，不假设字节流是对齐的。
//
// 串口打开的那一刻我们站在流的中间，可能正好截在某个包的一半。
// 所以缓冲里一有 4 个字节就先找 "MSH1"，找到后等满 2058 字节，
// CRC 通过就吃、不通过就把**这个魔数之后的一个字节**当作新起点继续找。
// 这样最坏情况只丢一帧，不会永久错位。
//
// 为什么不用"按长度切"：一旦中间丢了几个字节，按长度切会永久错位，
// 而且 CRC 全错之后没有任何线索能重新对上。

#include "mirror_client.h"
#include "mirror_proto.h"
#include "panels/panel_model.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <vector>

namespace MirrorClient {

namespace {

HANDLE       s_port = INVALID_HANDLE_VALUE;
std::string  s_portName;
int          s_baud = 0;

std::vector<unsigned char> s_buf;

unsigned     s_frames = 0;
unsigned     s_bad = 0;
unsigned     s_drops = 0;
int          s_lastSeq = -1;

bool         s_have = false;
unsigned char s_fb[MIRROR_FB_BYTES];
int          s_rot = 0;
int          s_displayOn = 1;
unsigned char s_pageCache[16][128];
bool         s_pageCacheValid = false;

char         s_status[256];

void invalidate_cache() { s_pageCacheValid = false; }

} // namespace

bool Open(const char *port, int baud, std::string *err)
{
    Close();

    if (!port || !port[0]) {
        if (err) *err = "empty port name";
        return false;
    }

    char path[64];
    snprintf(path, sizeof(path), "\\\\.\\%s", port);

    s_port = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING, 0, nullptr);
    if (s_port == INVALID_HANDLE_VALUE) {
        if (err) *err = "cannot open port";
        return false;
    }

    DCB dcb;
    ZeroMemory(&dcb, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(s_port, &dcb)) {
        if (err) *err = "GetCommState failed";
        CloseHandle(s_port);
        s_port = INVALID_HANDLE_VALUE;
        return false;
    }

    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity   = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary  = TRUE;
    dcb.fParity  = FALSE;
    /* 关掉流控：固件那边也是裸发 */
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl  = DTR_CONTROL_DISABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fRtsControl  = RTS_CONTROL_DISABLE;
    dcb.fOutX = FALSE;
    dcb.fInX  = FALSE;

    if (!SetCommState(s_port, &dcb)) {
        if (err) *err = "SetCommState failed";
        CloseHandle(s_port);
        s_port = INVALID_HANDLE_VALUE;
        return false;
    }

    COMMTIMEOUTS to;
    ZeroMemory(&to, sizeof(to));
    to.ReadIntervalTimeout        = MAXDWORD;   /* 有数据就立刻返回 */
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant   = 0;
    SetCommTimeouts(s_port, &to);

    PurgeComm(s_port, PURGE_RXCLEAR | PURGE_TXCLEAR);

    s_portName = port;
    s_baud = baud;
    s_buf.clear();
    s_frames = s_bad = s_drops = 0;
    s_lastSeq = -1;
    s_status[0] = 0;
    return true;
}

void Close()
{
    if (s_port != INVALID_HANDLE_VALUE) {
        CloseHandle(s_port);
        s_port = INVALID_HANDLE_VALUE;
    }
    s_portName.clear();
    s_baud = 0;
    s_buf.clear();
}

bool IsOpen() { return s_port != INVALID_HANDLE_VALUE; }

const char *PortName() { return s_portName.c_str(); }
int Baud() { return s_baud; }

int Poll()
{
    if (s_port == INVALID_HANDLE_VALUE) return 0;

    /* 把串口里现有的字节全部抽干 */
    unsigned char chunk[4096];
    DWORD got = 0;

    for (;;) {
        if (!ReadFile(s_port, chunk, sizeof(chunk), &got, nullptr)) break;
        if (got == 0) break;
        s_buf.insert(s_buf.end(), chunk, chunk + got);
        if (got < sizeof(chunk)) break;    /* 没更多了 */
    }

    if (s_buf.empty()) return 0;

    int accepted = 0;

    /* 按魔数重同步切包 */
    size_t i = 0;
    while (s_buf.size() - i >= MIRROR_PKT_LEN) {
        /* 找魔数 */
        if (!(s_buf[i]     == MIRROR_MAGIC0 && s_buf[i + 1] == MIRROR_MAGIC1 &&
              s_buf[i + 2] == MIRROR_MAGIC2 && s_buf[i + 3] == MIRROR_MAGIC3)) {
            i++;
            continue;
        }

        const unsigned char *pkt = s_buf.data() + i;
        if (!mirror_check_packet(pkt)) {
            s_bad++;
            i++;                 /* 从魔数后一字节继续找 */
            continue;
        }

        int seq = (int)(pkt[4] | ((unsigned)pkt[5] << 8));
        if (s_lastSeq >= 0) {
            int expect = (s_lastSeq + 1) & 0xFFFF;
            if (seq != expect) {
                /* 差多少算丢多少（回绕按 16 位算） */
                int gap = (seq - expect) & 0xFFFF;
                if (gap > 0 && gap < 1000) s_drops += (unsigned)gap;
            }
        }
        s_lastSeq = seq;

        int len = (int)(pkt[8] | ((unsigned)pkt[9] << 8));
        if (len <= 0 || len > MIRROR_FB_BYTES) len = MIRROR_FB_BYTES;

        memcpy(s_fb, pkt + MIRROR_HDR_LEN, (size_t)len);
        if (len < MIRROR_FB_BYTES) {
            memset(s_fb + len, 0, (size_t)(MIRROR_FB_BYTES - len));
        }

        s_rot       = pkt[6];
        s_displayOn = (pkt[7] & MIRROR_FLAG_DISPLAY_ON) ? 1 : 0;
        s_have      = true;
        s_frames++;
        accepted++;

        invalidate_cache();

        snprintf(s_status, sizeof(s_status),
                 "%s @%d  ·  %u frames  ·  %u bad  ·  %u dropped  ·  rot %d",
                 s_portName.c_str(), s_baud, s_frames, s_bad, s_drops, s_rot);

        i += MIRROR_PKT_LEN;
    }

    /* 把已经处理掉的前缀丢掉。保留 i 之后的部分（可能是个半包）。 */
    if (i > 0) {
        s_buf.erase(s_buf.begin(), s_buf.begin() + (long)i);
    }

    /* 缓冲失控保护：正常最多留一个半包（< 2058 字节） */
    if (s_buf.size() > MIRROR_PKT_LEN * 4) {
        s_buf.erase(s_buf.begin(), s_buf.end() - MIRROR_PKT_LEN * 2);
    }

    return accepted;
}

unsigned Frames() { return s_frames; }
unsigned BadPackets() { return s_bad; }
unsigned Drops() { return s_drops; }

bool HaveFrame() { return s_have; }

int Rotation() { return s_rot; }
int DisplayOn() { return s_displayOn; }

int Pixel(int x, int y)
{
    if (!s_have || !s_displayOn) return 0;

    /* 和 panel_replay 一样的反变换：逻辑坐标 → 面板坐标 */
    int c, r;
    switch (s_rot) {
        case 90:  c = 127 - y; r = x;         break;
        case 180: c = 127 - x; r = 127 - y;   break;
        case 270: c = y;       r = 127 - x;   break;
        default:  c = x;       r = y;         break;
    }

    if (c < 0 || c >= 128 || r < 0 || r >= 128) return 0;
    return (s_fb[(r >> 3) * 128 + c] >> (r & 7)) & 1;
}

const char *StatusLine() { return s_status; }

void Reset()
{
    s_have = false;
    s_frames = s_bad = s_drops = 0;
    s_lastSeq = -1;
    s_buf.clear();
    s_status[0] = 0;
    invalidate_cache();
}

} // namespace MirrorClient
