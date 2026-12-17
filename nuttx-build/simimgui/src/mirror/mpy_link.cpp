#include "mpy_link.h"
#include "mirror_shm.h"
#include "oled/host_sidstate.h"
#include "oled/host_player.h"
#include <windows.h>
#include <wincrypt.h>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <chrono>

extern "C" int oled_ui_get_piano_style(void);

namespace MpyLink {
namespace {
HANDLE port = INVALID_HANDLE_VALUE;
OVERLAPPED io{};
OVERLAPPED reader{};
int selected = 0;
enum Stage { Ready, Writing, Reading } stage;
std::deque<int> events;
bool held, playing, playerRequested;
unsigned char output;
DWORD started, received, length;
std::chrono::steady_clock::time_point last;
DWORD rateStart, frames, updates;
float mirrorRate, displayRate;
uint32_t files, subs;
char tx[8192];
unsigned char rx[2058];
constexpr size_t meta = offsetof(mshm_s, sub_seq) - offsetof(mshm_s, info_seq);
constexpr size_t regs = offsetof(mshm_s, nav_head) - offsetof(mshm_s, sid_reg);
constexpr size_t lists = offsetof(mshm_s, sid_reg) - offsetof(mshm_s, sub_seq);
constexpr size_t models = offsetof(mshm_s, nav_head) - offsetof(mshm_s, sid_chip_n);
unsigned char oldMeta[meta], oldModels[models];
bool compact;
static_assert(4 + meta + regs + lists < 6100, "LUM1 payload too large");

bool request(bool hello) {
    host_sidstate_sync_time();
    auto *m = host_sidstate_get();
    auto *base = reinterpret_cast<const unsigned char *>(m);
    unsigned char data[6100]{};
    bool active = host_player_is_playing() != 0;
    int event = -1;
    if (!events.empty()) { event = events.front(); events.pop_front(); }
    if (event == 4 || event == 5) held = event == 5;
    if (event == 0 || event == 1) data[0] = event == 0 ? 255 : 1;
    if (event == 2 || event == 3) data[3] = (event + 1) * 2;
    data[1] = held;
    data[2] = oled_ui_get_piano_style();
    if (!hello && (playerRequested || (active && !playing))) {
        data[3] |= 1;
        playerRequested = false;
    }
    playing = active;
    size_t n = 4;
    bool stream = !hello && Hardware() && files == m->file_seq && subs == m->sub_seq;
    if (stream) {
        int cmd = 0, bytes = 0;
        if (active && !(output & 0x10)) {
            if (output & 0x40)
                bytes = host_player_packet(data+7, (int)(sizeof(data)-7-meta-regs) & ~3, &cmd);
            else cmd = 4;  // both DMA buffers occupied
        }
        data[4] = (unsigned char)cmd;
        data[5] = (unsigned char)bytes;
        data[6] = (unsigned char)(bytes >> 8);
        n = 7 + bytes;
    }
    if (hello) {
        // Synchronize even before a song, file list or display frame exists.
        memcpy(data+n, base+offsetof(mshm_s, unix_time), 8);
        n += 8;
    } else {
        const auto *info = base+offsetof(mshm_s, info_seq);
        const auto *chips = base+offsetof(mshm_s, sid_chip_n);
        bool sendLists = !stream && (files != m->file_seq || subs != m->sub_seq);
        bool shortFrame = compact && !sendLists && !memcmp(oldMeta, info, meta)
                          && !memcmp(oldModels, chips, models);
        size_t bytes = regs;
        if (!shortFrame) {
            memcpy(oldMeta, info, meta);
            memcpy(oldModels, chips, models);
            memcpy(data+n, oldMeta, meta);
            n += meta;
        } else {
            unsigned count = m->sid_chip_n;
            bytes = (count && count <= MSHM_SID_CHIPS ? count : 1) * MSHM_SID_REGS;
        }
        memcpy(data+n, base+offsetof(mshm_s, sid_reg), bytes);
        n += bytes;
        if (sendLists) {
            files = m->file_seq;
            subs = m->sub_seq;
            memcpy(data+n, base+offsetof(mshm_s, sub_seq), lists);
            n += lists;
        }
    }
    memcpy(tx, stream ? "!L2" : "!L1", 3);
    length = sizeof(tx)-3;
    if (!CryptBinaryToStringA(data, (DWORD)n, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF,
                              tx+3, &length)) return false;
    length = 3 + (DWORD)strlen(tx+3);
    tx[length++] = '\n';
    received = 0;
    started = GetTickCount();
    stage = Writing;
    if (!WriteFile(port, tx, length, nullptr, &io) && GetLastError() != ERROR_IO_PENDING)
        return false;
    return ReadFile(port, rx, sizeof(rx), nullptr, &reader) || GetLastError() == ERROR_IO_PENDING;
}

int advance(unsigned char *pixels) {
    DWORD n = 0;
    if (GetTickCount() - started > 1200) return -1;
    if (stage == Writing) {
        if (!GetOverlappedResult(port, &io, &n, FALSE))
            return GetLastError() == ERROR_IO_INCOMPLETE ? 0 : -1;
        if (n != length) return -1;
        stage = Reading;
    }
    if (!GetOverlappedResult(port, &reader, &n, FALSE))
        return GetLastError() == ERROR_IO_INCOMPLETE ? 0 : -1;
    if (!n) return -1;
    {
        received += n;
        if (received == sizeof(rx)) {
            if (memcmp(rx, "LUM1", 4)) return -1;
            output = rx[9] & 0xf8;
            compact = (rx[9] & 4) != 0;
            DWORD ms = GetTickCount() - rateStart;
            ++frames;
            if (compact) updates += (rx[8] >> 4) & 7;
            if (ms >= 1000) {
                mirrorRate = frames * 1000.f / ms;
                displayRate = compact && !(rx[8] & 128) ? updates * 1000.f / ms : -1.f;
                frames = updates = 0;
                rateStart = GetTickCount();
            }
            host_player_output(Hardware());
            if (rx[4] >= 1 && rx[4] <= 4)
                mshm_nav_push(host_sidstate_get(), rx[4], (int16_t)(rx[5] | (rx[6] << 8)));
            memcpy(pixels, rx+10, 2048);
            stage = Ready;
            return 1;
        }
    }
    if (!ReadFile(port, rx+received, (DWORD)sizeof(rx)-received, nullptr, &reader) &&
        GetLastError() != ERROR_IO_PENDING) return -1;
    return 0;
}
}

void Select(int com) { selected = com; }
void RequestPlayer() { if (Active()) playerRequested = true; }
int Selected() { return selected; }
bool Active() { return port != INVALID_HANDLE_VALUE; }
bool Hardware() { return (output & 0x80) != 0; }
float MirrorRate() { return mirrorRate; }
float DisplayRate() { return displayRate; }
unsigned char OutputFlags() { return output; }
const char *OutputStatus() {
    if (!Hardware()) return "PC EMU";
    if (output & 0x10) return "Hardware / 总线错误";
    if (output & 0x20) return "Hardware / 缓冲欠载";
    return output & 8 ? "Hardware / PIO + DMA" : "Hardware / 待机";
}
bool Key(int key) {
    if (key < 0 || key > 3 || events.size() >= 64) return false;
    events.push_back(key);
    return true;
}
bool Switch(bool down) {
    if (events.size() >= 64) events.clear();
    events.push_back(down ? 5 : 4);
    return true;
}
void Close() {
    if (!Active()) return;
    if (Hardware()) {
        host_player_stop();
        output = 0;
        host_player_output(0);
    }
    CancelIoEx(port, nullptr);
    DWORD count;
    GetOverlappedResult(port, &io, &count, TRUE);
    GetOverlappedResult(port, &reader, &count, TRUE);
    CloseHandle(port);
    port = INVALID_HANDLE_VALUE;
    events.clear();
    io = {};
    reader = {};
}
bool Open(std::string *err) {
    char path[40];
    snprintf(path, sizeof(path), "\\\\.\\COM%d", selected);
    port = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (Active()) {
        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        COMMTIMEOUTS timeout{0,0,400,0,400};
        if (BuildCommDCBA("baud=115200 parity=n data=8 stop=1 dtr=on rts=on", &dcb) &&
            SetCommState(port, &dcb) && SetCommTimeouts(port, &timeout)) {
            PurgeComm(port, PURGE_RXCLEAR | PURGE_TXCLEAR);
            held = playing = playerRequested = false;
            files = subs = UINT32_MAX;
            unsigned char first[2048];
            if (request(true)) {
                int status;
                do { Sleep(2); status = advance(first); } while (!status);
                if (status > 0) {
                    last = {};
                    rateStart = GetTickCount();
                    frames = updates = 0;
                    mirrorRate = 0;
                    displayRate = -1;
                    playing = false;
                    return true;
                }
            }
        }
        Close();
    }
    if (err) *err = "COM" + std::to_string(selected) + " 未收到 LUM1，请检查端口和板端 main.py";
    return false;
}
int Poll(unsigned char *pixels) {
    int result = 0;
    if (stage != Ready) {
        result = advance(pixels);
        if (result <= 0) return result;
    }
    auto now = std::chrono::steady_clock::now();
    if (now-last < std::chrono::milliseconds(15)) return result;
    last = now;
    return request(false) ? result : -1;
}
}
