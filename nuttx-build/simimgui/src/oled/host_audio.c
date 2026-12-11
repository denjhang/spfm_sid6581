/* host_audio.c - 模拟器的声音输出：只做"把引擎生成的样本送到声卡"
 *
 * ## 分工
 *
 *   host_sidengine.cpp  原版 libsidplayfp（play/mix），生成 PCM
 *   host_audio.c        这里，只负责把 PCM 送给 waveOut / DirectSound
 *
 * 这个文件里**没有任何 SID 逻辑**：没有 reSIDfp 实例、没有事件队列、没有
 * 时间戳换算、没有自己的样本计数。驱动线程按声卡进度发现一块缓冲播完了，
 * 就调 host_engine_fill() 要下一块。声卡放多少就生成多少，所以速度由声卡
 * 时钟决定，和 Sleep 精度、和任何定时器都无关。
 *
 * 后端形状照 libvgm 的 AudDrv_WinMM.c / AudDrv_DSound.cpp 的核心：
 *   - Start 里算 bufSmpls、建缓冲、PrepareHeader、起线程、抬优先级
 *   - 线程里"哪块空了就填满再 Write"
 *   - Stop 里先停线程、再 Reset、再 Unprepare、最后 Close
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define DIRECTSOUND_VERSION 0x0600

#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>

#include "host_audio.h"
#include "host_engine.h"

#define AUD_RATE      44100
#define AUD_USEC_BUF  10000       /* 10 ms 一块 */
#define AUD_BUFS      8           /* 80 ms 总延迟 */

/* **立体声。** 这里一直是 1（单声道），是"3SID/4SID 听不出左右"的另一半
 * 根因：两个核心都按文件头的声像把芯片分到左右（libsidplayfp 的 2/3 芯片
 * 固定矩阵、v5 panning，WebSid 的 v4E _target_chan），算完进了
 * host_engine_fill() 就被平均成一条声道，声卡这里又只有一条声道。
 * 2026-12-11 起声卡开 2 声道，用 host_engine_fill_stereo()；单芯片时
 * 两个核心的左右本来就相同（reSIDfp stereo_OneChip / copyMonoSignal），
 * 听感和以前一样。 */
#define AUD_CH        2

static volatile int s_running;
static int          s_backend = -1;

/* =====================================================================
 * WinMM / waveOut
 * ===================================================================== */

typedef struct {
  HWAVEOUT     hwo;
  WAVEHDR     *hdr;
  short       *space;
  UINT32       bufSamples;
  UINT32       bufBytes;
  UINT32       bufCount;
  HANDLE       thread;
  volatile int state;          /* 0 停 / 1 跑 / 2 退出 */
} winmm_t;

static winmm_t s_mm;

static DWORD WINAPI winmm_thread(LPVOID arg)
{
  winmm_t *d = (winmm_t *)arg;

  while (d->state == 1) {
    UINT32 i;
    int did = 0;

    for (i = 0; i < d->bufCount; i++) {
      WAVEHDR *h = &d->hdr[i];
      size_t   got;

      if (!(h->dwFlags & WHDR_DONE)) continue;

      if (h->dwFlags & WHDR_PREPARED)
        waveOutUnprepareHeader(d->hwo, h, sizeof(WAVEHDR));

      got = host_engine_fill_stereo((short *)h->lpData, d->bufSamples);
      /* 引擎没给满（曲子结束）：剩下的补静音，不让设备读到旧数据 */
      if (got < d->bufSamples)
        memset((short *)h->lpData + got * AUD_CH, 0,
               (d->bufSamples - got) * AUD_CH * sizeof(short));

      h->dwBufferLength = d->bufBytes;
      h->dwFlags = 0;
      waveOutPrepareHeader(d->hwo, h, sizeof(WAVEHDR));
      waveOutWrite(d->hwo, h, sizeof(WAVEHDR));
      did++;
    }

    if (!did) Sleep(1);
  }
  return 0;
}

static int winmm_open(void)
{
  WAVEFORMATEX wfx;
  UINT32 i;

  memset(&s_mm, 0, sizeof(s_mm));

  memset(&wfx, 0, sizeof(wfx));
  wfx.wFormatTag      = WAVE_FORMAT_PCM;
  wfx.nChannels       = AUD_CH;
  wfx.nSamplesPerSec  = AUD_RATE;
  wfx.wBitsPerSample  = 16;
  wfx.nBlockAlign     = (WORD)(wfx.nChannels * wfx.wBitsPerSample / 8);
  wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

  s_mm.bufSamples = (UINT32)(((UINT64)AUD_RATE * AUD_USEC_BUF + 500000) / 1000000);
  s_mm.bufBytes   = s_mm.bufSamples * wfx.nBlockAlign;
  s_mm.bufCount   = AUD_BUFS;

  if (waveOutOpen(&s_mm.hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
    return -1;

  s_mm.hdr   = (WAVEHDR *)calloc(s_mm.bufCount, sizeof(WAVEHDR));
  /* bufSamples 是**帧**数；一块缓冲的 short 数是 bufSamples * AUD_CH */
  s_mm.space = (short *)calloc((size_t)s_mm.bufCount * s_mm.bufSamples * AUD_CH,
                               sizeof(short));
  if (!s_mm.hdr || !s_mm.space) {
    waveOutClose(s_mm.hwo); s_mm.hwo = NULL;
    return -1;
  }

  for (i = 0; i < s_mm.bufCount; i++) {
    WAVEHDR *h = &s_mm.hdr[i];

    h->lpData         = (LPSTR)(s_mm.space + (size_t)i * s_mm.bufSamples * AUD_CH);
    h->dwBufferLength = s_mm.bufBytes;
    h->dwFlags        = 0;
    waveOutPrepareHeader(s_mm.hwo, h, sizeof(WAVEHDR));
    h->dwFlags |= WHDR_DONE;
  }

  s_mm.state  = 1;
  s_mm.thread = CreateThread(NULL, 0, winmm_thread, &s_mm, 0, NULL);
  if (!s_mm.thread) { waveOutClose(s_mm.hwo); s_mm.hwo = NULL; return -1; }

  if (!SetThreadPriority(s_mm.thread, THREAD_PRIORITY_TIME_CRITICAL))
    SetThreadPriority(s_mm.thread, THREAD_PRIORITY_HIGHEST);

  return 0;
}

static void winmm_close(void)
{
  if (!s_mm.hwo) return;

  s_mm.state = 2;
  if (s_mm.thread) {
    WaitForSingleObject(s_mm.thread, 2000);
    CloseHandle(s_mm.thread);
    s_mm.thread = NULL;
  }

  waveOutReset(s_mm.hwo);
  if (s_mm.hdr) {
    UINT32 i;
    for (i = 0; i < s_mm.bufCount; i++) {
      if (s_mm.hdr[i].dwFlags & WHDR_PREPARED)
        waveOutUnprepareHeader(s_mm.hwo, &s_mm.hdr[i], sizeof(WAVEHDR));
    }
  }
  free(s_mm.space); s_mm.space = NULL;
  free(s_mm.hdr);   s_mm.hdr   = NULL;

  waveOutClose(s_mm.hwo);
  s_mm.hwo = NULL;
}

/* =====================================================================
 * DirectSound
 * ===================================================================== */

typedef struct {
  HWND                hwnd;
  LPDIRECTSOUND       iface;
  LPDIRECTSOUNDBUFFER buf;
  UINT32              bufSize;
  UINT32              segSize;
  UINT32              segCount;
  SHORT              *space;
  HANDLE              thread;
  UINT32              writePos;
  volatile int        state;
} dsnd_t;

static dsnd_t s_ds;

static UINT32 dsnd_free_bytes(dsnd_t *d)
{
  DWORD playPos = 0;

  if (!d->buf) return 0;
  if (d->buf->lpVtbl->GetCurrentPosition(d->buf, NULL, &playPos) != DS_OK) return 0;

  if (d->writePos <= playPos) return playPos - d->writePos;
  return (d->bufSize - d->writePos) + playPos;
}

static int dsnd_write(dsnd_t *d, UINT32 size, const void *data)
{
  DWORD  n1 = 0, n2 = 0;
  LPVOID p1 = NULL, p2 = NULL;

  if (d->buf->lpVtbl->Lock(d->buf, d->writePos, size, &p1, &n1, &p2, &n2, 0) != DS_OK)
    return -1;

  memcpy(p1, data, n1);
  d->writePos += n1;
  if (d->writePos >= d->bufSize) d->writePos -= d->bufSize;

  if (p2) {
    memcpy(p2, (const char *)data + n1, n2);
    d->writePos += n2;
    if (d->writePos >= d->bufSize) d->writePos -= d->bufSize;
  }

  d->buf->lpVtbl->Unlock(d->buf, p1, n1, p2, n2);
  return 0;
}

static DWORD WINAPI dsnd_thread(LPVOID arg)
{
  dsnd_t *d = (dsnd_t *)arg;

  while (d->state == 1) {
    int did = 0;

    while (dsnd_free_bytes(d) >= d->segSize) {
      /* segSize 是**字节**数；一帧 = AUD_CH 个 short */
      size_t frames = d->segSize / (sizeof(SHORT) * AUD_CH);
      size_t got    = host_engine_fill_stereo(d->space, frames);

      if (got < frames)
        memset(d->space + got * AUD_CH, 0,
               (frames - got) * AUD_CH * sizeof(SHORT));

      if (dsnd_write(d, d->segSize, d->space) != 0) break;
      did++;
    }

    if (!did) Sleep(1);
  }
  return 0;
}

static int dsnd_open(void *hwnd)
{
  DSBUFFERDESC bd;
  WAVEFORMATEX wfx;
  HRESULT co;

  memset(&s_ds, 0, sizeof(s_ds));
  s_ds.hwnd = (HWND)hwnd;

  memset(&wfx, 0, sizeof(wfx));
  wfx.wFormatTag      = WAVE_FORMAT_PCM;
  wfx.nChannels       = AUD_CH;
  wfx.nSamplesPerSec  = AUD_RATE;
  wfx.wBitsPerSample  = 16;
  wfx.nBlockAlign     = (WORD)(wfx.nChannels * wfx.wBitsPerSample / 8);
  wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

  s_ds.segSize  = ((UINT32)AUD_RATE * AUD_USEC_BUF / 1000000) * wfx.nBlockAlign;
  s_ds.segCount = AUD_BUFS;
  s_ds.bufSize  = s_ds.segSize * s_ds.segCount;

  co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
  if (!(co == S_OK || co == S_FALSE)) return -1;

  if (DirectSoundCreate(NULL, &s_ds.iface, NULL) != DS_OK) return -1;

  if (s_ds.iface->lpVtbl->SetCooperativeLevel(s_ds.iface,
        s_ds.hwnd ? s_ds.hwnd : GetDesktopWindow(), DSSCL_PRIORITY) != DS_OK)
    return -1;

  memset(&bd, 0, sizeof(bd));
  bd.dwSize        = sizeof(DSBUFFERDESC);
  bd.dwFlags       = DSBCAPS_GLOBALFOCUS;
  bd.dwBufferBytes = s_ds.bufSize;
  bd.lpwfxFormat   = &wfx;

  if (s_ds.iface->lpVtbl->CreateSoundBuffer(s_ds.iface, &bd, &s_ds.buf, NULL) != DS_OK)
    return -1;

  {
    LPVOID p = NULL;
    DWORD  n = 0;

    if (s_ds.buf->lpVtbl->Lock(s_ds.buf, 0, 0, &p, &n, NULL, NULL,
                               DSBLOCK_ENTIREBUFFER) == DS_OK) {
      memset(p, 0, n);
      s_ds.buf->lpVtbl->Unlock(s_ds.buf, p, n, NULL, 0);
    }
  }

  s_ds.space = (SHORT *)calloc(s_ds.segSize / sizeof(SHORT) + 2, sizeof(SHORT));
  if (!s_ds.space) return -1;

  s_ds.writePos = 0;
  s_ds.buf->lpVtbl->Play(s_ds.buf, 0, 0, DSBPLAY_LOOPING);

  s_ds.state  = 1;
  s_ds.thread = CreateThread(NULL, 0, dsnd_thread, &s_ds, 0, NULL);
  if (!s_ds.thread) return -1;
  if (!SetThreadPriority(s_ds.thread, THREAD_PRIORITY_TIME_CRITICAL))
    SetThreadPriority(s_ds.thread, THREAD_PRIORITY_HIGHEST);

  return 0;
}

static void dsnd_close(void)
{
  if (!s_ds.iface) return;

  s_ds.state = 2;
  if (s_ds.thread) {
    WaitForSingleObject(s_ds.thread, 2000);
    CloseHandle(s_ds.thread);
    s_ds.thread = NULL;
  }

  if (s_ds.buf) {
    s_ds.buf->lpVtbl->Stop(s_ds.buf);
    s_ds.buf->lpVtbl->Release(s_ds.buf);
    s_ds.buf = NULL;
  }
  s_ds.iface->lpVtbl->Release(s_ds.iface);
  s_ds.iface = NULL;

  free(s_ds.space);
  s_ds.space = NULL;
}

/* =====================================================================
 * 公共 API
 * ===================================================================== */

int host_audio_open(int backend, void *hwnd)
{
  host_audio_close();

  if (backend == HOST_AUDIO_BACKEND_DSOUND) {
    if (dsnd_open(hwnd) != 0) { dsnd_close(); return -1; }
  } else {
    if (winmm_open() != 0) { winmm_close(); return -1; }
  }

  s_backend = backend;
  s_running = 1;
  return 0;
}

void host_audio_close(void)
{
  s_running = 0;
  winmm_close();
  dsnd_close();
  s_backend = -1;
}

int host_audio_is_open(void)   { return s_running; }
int host_audio_backend(void)   { return s_running ? s_backend : -1; }
