/* host_audio.c - 模拟器里的声音输出（waveOut 后端）
 *
 * 两件事：reSIDfp 渲染出样本 -> 环形队列 -> 独立线程按 WAVEHDR 节奏送设备。
 *
 * 为什么一个队列：播放线程必须按真实时间喂设备；渲染侧按帧批次算。
 * 两者节奏不同，用队列解耦（与 src/sidvgmplay.c 的 waveOut 线程同一思路）。
 *
 * 渲染器 sid_lsfp_render_* 和 sidvgmplay 的 lsfp 后端是同一份，
 * 所以声音就是 build\lsfpref.exe 的参考音质。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <windows.h>
#include <process.h>

#include "host_audio.h"
#include "sid_lsfp.h"

#define AUD_RATE     44100
#define AUD_BUFFERS  4
#define AUD_BLOCK    1024                  /* samples per WAVEHDR (~23 ms) */
#define AUD_RING     (AUD_BLOCK * 8)         /* ~186 ms 缓冲，压住延迟 */

static HWAVEOUT         s_hwo;
static WAVEHDR          s_hdr[AUD_BUFFERS];
static short           *s_buf[AUD_BUFFERS];
static HANDLE           s_thread;
static CRITICAL_SECTION s_cs;
static volatile int     s_run;
static volatile int     s_stop_req;

static short            s_ring[AUD_RING];
static size_t           s_head;
static size_t           s_tail;

static sid_lsfp_render_t *s_render;

/* ---- ring（调用者负责持锁） ---------------------------------------- */

static size_t ring_fill_locked(void)
{
    return (s_head >= s_tail) ? (s_head - s_tail)
                              : (AUD_RING - (s_tail - s_head));
}

/* 最多写入 room 个；返回实际写入数。 */
static size_t ring_put_locked(const short *src, size_t n)
{
    size_t room = AUD_RING - ring_fill_locked() - 1;
    size_t i;

    if (n > room) n = room;
    for (i = 0; i < n; i++) {
        s_ring[s_head] = src[i];
        s_head = (s_head + 1) % AUD_RING;
    }
    return n;
}

static size_t ring_get_locked(short *dst, size_t n)
{
    size_t got = 0;

    while (got < n && s_tail != s_head) {
        dst[got++] = s_ring[s_tail];
        s_tail = (s_tail + 1) % AUD_RING;
    }
    return got;
}

/* ---- output thread ------------------------------------------------- */

static unsigned __stdcall audio_thread(void *arg)
{
    (void)arg;

    while (s_run) {
        int busy = 0;

        for (int i = 0; i < AUD_BUFFERS && s_run; i++) {
            if (!(s_hdr[i].dwFlags & WHDR_DONE)) continue;

            if (s_hdr[i].dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(s_hwo, &s_hdr[i], sizeof(WAVEHDR));
            }

            EnterCriticalSection(&s_cs);
            {
                size_t got = ring_get_locked(s_buf[i], AUD_BLOCK);
                if (got < AUD_BLOCK) {
                    memset(s_buf[i] + got, 0,
                           (AUD_BLOCK - got) * sizeof(short));
                }
            }
            LeaveCriticalSection(&s_cs);

            s_hdr[i].dwBufferLength = (DWORD)(AUD_BLOCK * sizeof(short));
            s_hdr[i].dwFlags = 0;
            waveOutPrepareHeader(s_hwo, &s_hdr[i], sizeof(WAVEHDR));
            waveOutWrite(s_hwo, &s_hdr[i], sizeof(WAVEHDR));
            busy = 1;
        }

        if (!busy) Sleep(2);
    }

    for (int i = 0; i < AUD_BUFFERS; i++) {
        if (s_hdr[i].dwFlags & WHDR_PREPARED) {
            while (!(s_hdr[i].dwFlags & WHDR_DONE) && !s_stop_req) Sleep(2);
            waveOutUnprepareHeader(s_hwo, &s_hdr[i], sizeof(WAVEHDR));
        }
    }
    return 0;
}

/* ---- public -------------------------------------------------------- */

int host_audio_open(double clock_hz, int model8580)
{
    WAVEFORMATEX wfx;

    host_audio_close();

    memset(&wfx, 0, sizeof wfx);
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = 1;
    wfx.nSamplesPerSec  = AUD_RATE;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = 2;
    wfx.nAvgBytesPerSec = AUD_RATE * 2;

    if (waveOutOpen(&s_hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL)
        != MMSYSERR_NOERROR) {
        s_hwo = NULL;
        return -1;
    }

    InitializeCriticalSection(&s_cs);
    s_head = s_tail = 0;
    s_stop_req = 0;

    memset(s_hdr, 0, sizeof s_hdr);
    for (int i = 0; i < AUD_BUFFERS; i++) {
        s_buf[i] = (short *)calloc(AUD_BLOCK, sizeof(short));
        s_hdr[i].lpData         = (LPSTR)s_buf[i];
        s_hdr[i].dwBufferLength = 0;
        s_hdr[i].dwFlags        = WHDR_DONE;
    }

    s_render = sid_lsfp_render_new(clock_hz, model8580, AUD_RATE);
    if (!s_render) {
        host_audio_close();
        return -1;
    }

    s_run = 1;
    s_thread = (HANDLE)_beginthreadex(NULL, 0, audio_thread, NULL, 0, NULL);
    if (!s_thread) {
        host_audio_close();
        return -1;
    }
    return 0;
}

void host_audio_close(void)
{
    if (s_thread) {
        s_run = 0;
        s_stop_req = 1;
        WaitForSingleObject(s_thread, 2000);
        CloseHandle(s_thread);
        s_thread = NULL;
    }

    if (s_render) {
        sid_lsfp_render_free(s_render);
        s_render = NULL;
    }

    if (s_hwo) {
        waveOutReset(s_hwo);
        for (int i = 0; i < AUD_BUFFERS; i++) {
            if (s_hdr[i].dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(s_hwo, &s_hdr[i], sizeof(WAVEHDR));
            }
            free(s_buf[i]);
            s_buf[i] = NULL;
        }
        waveOutClose(s_hwo);
        s_hwo = NULL;
    }
}

void host_audio_reset(void)
{
    if (s_render) sid_lsfp_render_reset(s_render);

    EnterCriticalSection(&s_cs);
    s_head = s_tail = 0;
    LeaveCriticalSection(&s_cs);
}

void host_audio_write(uint8_t reg, uint8_t val)
{
    if (s_render) sid_lsfp_render_write(s_render, reg, val);
}

void host_audio_render(size_t frames)
{
    short tmp[512];

    if (!s_render || frames == 0) return;

    while (frames > 0) {
        size_t chunk = frames > 512 ? 512 : frames;
        const short *p;
        size_t left;

        sid_lsfp_render_render(s_render, tmp, chunk);

        p = tmp;
        left = chunk;
        while (left > 0) {
            size_t put;

            EnterCriticalSection(&s_cs);
            put = ring_put_locked(p, left);
            LeaveCriticalSection(&s_cs);

            if (put == 0) {
                /* 队列满：等播放线程吃掉一点，自己给自己节流到实时 */
                Sleep(2);
                continue;
            }

            p += put;
            left -= put;
        }

        frames -= chunk;
    }
}

int host_audio_is_open(void)
{
    return s_hwo != NULL;
}
