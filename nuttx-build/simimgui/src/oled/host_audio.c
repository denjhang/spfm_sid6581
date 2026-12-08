/* host_audio.c - 模拟器的声音输出（只抄 libvgm 的后端，不带它的框架）
 *
 * ## 抄的是哪两段
 *
 * libvgm（modizer 的 vgm_libs）里真正干活的是两个后端文件：
 *
 *   audio/AudDrv_WinMM.c      WinMM / waveOut   541 行
 *   audio/AudDrv_DSound.cpp   DirectSound       600 行
 *
 * 这里照抄它们的**核心部分**：
 *   - _Start 里算 bufSmpls/bufSize、建缓冲区、waveOutPrepareHeader、
 *     CreateThread + SetThreadPriority(TIME_CRITICAL → HIGHEST) 降级
 *   - 线程里"哪个 buffer 空了就调 FillBuffer 填满再 Write"
 *   - _Stop 里先让线程退出、再 Reset、再 Unprepare、最后 Close
 *   - DirectSound 的 GetCurrentPosition / Lock / Unlock 双段写环形缓冲
 *
 * **没有抄**（用户明确不要）：
 *   - AudioStream.c（564 行，十几个后端的统一函数指针表）
 *   - AUDIO_DRV / AUDIO_OPTS / AERR_* 结构体与错误码
 *   - utils/OSThread|Signal|Mutex_Win.c 三个包装（直接用 Win32）
 *
 * ## 为什么不卡
 *
 * libvgm 的模型是**驱动线程拉取**：后台线程按真实时间发现缓冲播完，
 * 就调 FillBuffer 现算下一块。播放线程只往事件队列塞 (t_ms, reg, val)，
 * **永不阻塞**。上一版卡顿就是因为渲染在播放线程里、队列满了 Sleep(2)，
 * 把 20 ms 的帧节拍拖成 30~40 ms。
 *
 * ## 渲染
 *
 * reSIDfp，和 build\lsfpref.exe、sidvgmplay --model lsfp 同一份
 * `sid_lsfp_render_*`。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define DIRECTSOUND_VERSION 0x0600

#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>

#include "host_audio.h"
#include "sid_lsfp.h"

#define AUD_RATE      44100
#define AUD_USEC_BUF  10000       /* 10 ms 一块（libvgm 默认值） */
#define AUD_BUFS      8           /* 80 ms 总延迟 */
#define AUD_CH        1           /* SID 单声道 */

#define EVQ_SIZE      8192        /* 事件队列：够几秒钟的余量 */

typedef struct { long long smp; uint8_t reg; uint8_t val; } evq_ent_t;

static CRITICAL_SECTION s_evq_lock;
static int              s_evq_inited;
static evq_ent_t        s_evq[EVQ_SIZE];
static unsigned         s_evq_head, s_evq_tail, s_evq_dropped;

static sid_lsfp_render_t *s_render;
static long long          s_smp_pos;    /* 已渲染样本数 = 时间轴 */
static long long          s_smp_base;   /* 当前流 t_ms=0 对应的样本位置 */
static volatile int       s_running;
static int                s_backend = -1;

/* 诊断：音频线程因为队列空（断粮）而补静音的次数。正常应为 0。 */
static volatile unsigned s_underruns;
static volatile long long s_rendered;     /* 累计渲染样本数 */

static void evq_push(long long smp, uint8_t reg, uint8_t val)
{
  unsigned next = (s_evq_head + 1) % EVQ_SIZE;

  if (next == s_evq_tail) {
    s_evq_tail = (s_evq_tail + 1) % EVQ_SIZE;
    s_evq_dropped++;
  }
  s_evq[s_evq_head].smp = smp;
  s_evq[s_evq_head].reg = reg;
  s_evq[s_evq_head].val = val;
  s_evq_head = next;
}

/* ---- 填充回调（驱动线程调用，对应 libvgm 的 FillBuffer） ------------- */

static UINT32 fill_buffer(UINT32 bufSize, void *data)
{
  short  *out = (short *)data;
  size_t  frames = bufSize / sizeof(short);
  size_t  done = 0;

  if (!s_render || frames == 0) {
    memset(data, 0, bufSize);
    return bufSize;
  }

  /* 断粮检测：**本块要渲染的区间里一条事件都没有**才算。
   *
   * 不能只看"队列是否为空" —— 很多曲子一个 10 ms 块内确实没有寄存器写
   * （音符在 sustain，6502 下一帧才动），那是正常的，不是断粮。
   * 判据：队列头的事件样本位置已经在本块结束之后 = 本块完全没数据可放。 */
  {
    long long block_end = s_smp_pos + (long long)frames;

    EnterCriticalSection(&s_evq_lock);
    if (s_evq_tail != s_evq_head && s_evq[s_evq_tail].smp > block_end
        && s_smp_pos > (long long)(AUD_RATE * 0.2))
      s_underruns++;     /* 下一批事件还在未来，本块只能补静音 */
    LeaveCriticalSection(&s_evq_lock);
  }

  while (done < frames) {
    size_t chunk = frames - done;

    EnterCriticalSection(&s_evq_lock);
    while (s_evq_tail != s_evq_head) {
      long long delta = s_evq[s_evq_tail].smp - (s_smp_pos + (long long)done);

      if (delta <= 0) {
        sid_lsfp_render_write(s_render, s_evq[s_evq_tail].reg, s_evq[s_evq_tail].val);
        s_evq_tail = (s_evq_tail + 1) % EVQ_SIZE;
        continue;
      }
      if ((long long)chunk > delta) chunk = (size_t)delta;
      break;
    }
    LeaveCriticalSection(&s_evq_lock);

    sid_lsfp_render_render(s_render, out + done, chunk);
    done += chunk;
  }

  s_smp_pos += (long long)frames;
  s_rendered += (long long)frames;
  return (UINT32)(frames * sizeof(short));
}

/* =====================================================================
 * WinMM / waveOut —— 抄 AudDrv_WinMM.c 的 Start / Stop / WaveOutThread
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

      if (!(h->dwFlags & WHDR_DONE)) continue;

      /* libvgm 的顺序：先 Unprepare 再填，填完重新 Prepare + Write */
      if (h->dwFlags & WHDR_PREPARED)
        waveOutUnprepareHeader(d->hwo, h, sizeof(WAVEHDR));

      h->dwBufferLength = fill_buffer(d->bufBytes, h->lpData);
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

  /* libvgm: bufSmpls = (sampleRate * usecPerBuf + 500000) / 1000000 */
  s_mm.bufSamples = (UINT32)(((UINT64)AUD_RATE * AUD_USEC_BUF + 500000) / 1000000);
  s_mm.bufBytes   = s_mm.bufSamples * wfx.nBlockAlign;
  s_mm.bufCount   = AUD_BUFS;

  if (waveOutOpen(&s_mm.hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
    return -1;

  s_mm.hdr   = (WAVEHDR *)calloc(s_mm.bufCount, sizeof(WAVEHDR));
  s_mm.space = (short *)calloc((size_t)s_mm.bufCount * s_mm.bufSamples, sizeof(short));
  if (!s_mm.hdr || !s_mm.space) {
    waveOutClose(s_mm.hwo); s_mm.hwo = NULL;
    return -1;
  }

  for (i = 0; i < s_mm.bufCount; i++) {
    WAVEHDR *h = &s_mm.hdr[i];

    h->lpData         = (LPSTR)(s_mm.space + (size_t)i * s_mm.bufSamples);
    h->dwBufferLength = s_mm.bufBytes;
    h->dwFlags        = 0;
    waveOutPrepareHeader(s_mm.hwo, h, sizeof(WAVEHDR));
    h->dwFlags |= WHDR_DONE;
  }

  s_mm.state  = 1;
  s_mm.thread = CreateThread(NULL, 0, winmm_thread, &s_mm, 0, NULL);
  if (!s_mm.thread) { waveOutClose(s_mm.hwo); s_mm.hwo = NULL; return -1; }

  /* libvgm 同样提优先级，失败退一档。优先级太低会一顿一顿 —— 
   * 正是他听出来的那种卡。 */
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
 * DirectSound —— 抄 AudDrv_DSound.cpp 的 Start / Stop / 线程 / WriteBuffer
 * ===================================================================== */

typedef struct {
  HWND                hwnd;
  LPDIRECTSOUND       iface;
  LPDIRECTSOUNDBUFFER buf;
  UINT32              bufSize;     /* 整个环形缓冲字节数 */
  UINT32              segSize;     /* 一块的字节数 */
  UINT32              segCount;
  SHORT              *space;
  HANDLE              thread;
  UINT32              writePos;
  volatile int        state;
} dsnd_t;

static dsnd_t s_ds;

/* libvgm 的 GetFreeBytes */
static UINT32 dsnd_free_bytes(dsnd_t *d)
{
  DWORD playPos = 0;

  if (!d->buf) return 0;
  if (d->buf->lpVtbl->GetCurrentPosition(d->buf, NULL, &playPos) != DS_OK) return 0;

  if (d->writePos <= playPos) return playPos - d->writePos;
  return (d->bufSize - d->writePos) + playPos;
}

/* libvgm 的 WriteBuffer：写完环回 0 */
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
      UINT32 n = fill_buffer(d->segSize, d->space);
      if (dsnd_write(d, n, d->space) != 0) break;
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

  co = CoInitializeEx(NULL, COINIT_MULTITHREADED);   /* libvgm 也这么调 */
  if (!(co == S_OK || co == S_FALSE)) return -1;

  if (DirectSoundCreate(NULL, &s_ds.iface, NULL) != DS_OK) return -1;

  /* libvgm 用 SetCooperativeLevel(hWnd, DSSCL_PRIORITY)。没窗口就退到桌面窗口，
   * 否则 CreateSoundBuffer 一定失败。 */
  if (s_ds.iface->lpVtbl->SetCooperativeLevel(s_ds.iface, s_ds.hwnd ? s_ds.hwnd : GetDesktopWindow(),
                                      DSSCL_PRIORITY) != DS_OK)
    return -1;

  memset(&bd, 0, sizeof(bd));
  bd.dwSize        = sizeof(DSBUFFERDESC);
  bd.dwFlags       = DSBCAPS_GLOBALFOCUS;      /* 失焦不静音，libvgm 同款 */
  bd.dwBufferBytes = s_ds.bufSize;
  bd.lpwfxFormat   = &wfx;

  if (s_ds.iface->lpVtbl->CreateSoundBuffer(s_ds.iface, &bd, &s_ds.buf, NULL) != DS_OK) return -1;

  /* 清空整个缓冲（libvgm 的 ClearBuffer） */
  {
    LPVOID p = NULL;
    DWORD  n = 0;

    if (s_ds.buf->lpVtbl->Lock(s_ds.buf, 0, 0, &p, &n, NULL, NULL, DSBLOCK_ENTIREBUFFER) == DS_OK) {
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

int host_audio_open(double clock_hz, int model8580, int backend, void *hwnd)
{
  host_audio_close();

  if (!s_evq_inited) {
    InitializeCriticalSection(&s_evq_lock);
    s_evq_inited = 1;
  }

  EnterCriticalSection(&s_evq_lock);
  s_evq_head = s_evq_tail = 0;
  s_evq_dropped = 0;
  s_smp_pos  = 0;
  /* 新流 t=0 直接对齐"现在"。开头 init burst 的时间戳本来就是 0 附近，
   * 不会迟到；把 s_smp_base 往后推 50 ms 反而会在开头制造 50 ms 静音
   * 并把后面所有事件一起推后，正是"听起来慢半拍"的来源之一。 */
  s_smp_base = 0;
  LeaveCriticalSection(&s_evq_lock);

  s_render = sid_lsfp_render_new(clock_hz, model8580, AUD_RATE);
  if (!s_render) return -1;

  if (backend == HOST_AUDIO_BACKEND_DSOUND) {
    if (dsnd_open(hwnd) != 0) {
      dsnd_close();
      sid_lsfp_render_free(s_render); s_render = NULL;
      return -1;
    }
  } else {
    if (winmm_open() != 0) {
      winmm_close();
      sid_lsfp_render_free(s_render); s_render = NULL;
      return -1;
    }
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

  if (s_render) { sid_lsfp_render_free(s_render); s_render = NULL; }

  s_backend = -1;

  if (s_evq_inited) {
    DeleteCriticalSection(&s_evq_lock);
    s_evq_inited = 0;
  }
}

void host_audio_reset(void)
{
  if (s_render) sid_lsfp_render_reset(s_render);

  if (!s_evq_inited) return;

  EnterCriticalSection(&s_evq_lock);
  s_evq_head = s_evq_tail = 0;
  /* 换曲：时间轴接在当前进度上，不跳 */
  s_smp_base = s_smp_pos;
  LeaveCriticalSection(&s_evq_lock);
}

void host_audio_write(double t_ms, uint8_t reg, uint8_t val)
{
  long long smp;

  if (!s_running || !s_evq_inited) return;

  smp = s_smp_base + (long long)(t_ms * (double)AUD_RATE / 1000.0 + 0.5);

  EnterCriticalSection(&s_evq_lock);
  evq_push(smp, reg, val);
  LeaveCriticalSection(&s_evq_lock);
}

/* 队列里还有多少毫秒的音频没播（最后一个事件的样本位置 - 已渲染位置）。
 * 没有任何事件时返回 0 —— 说明播放线程该往前赶了。
 *
 * 这是**播放线程的节拍源**：只要队列里始终留着 200 ms 左右，
 * 音频设备就永远不会断粮，曲子速度就等于设备的样本率，和 Sleep 的
 * 精度完全无关。 */
int host_audio_queued_ms(void)
{
  long long last;
  long long ahead;

  if (!s_running || !s_evq_inited) return 0;

  EnterCriticalSection(&s_evq_lock);
  if (s_evq_tail == s_evq_head) {
    LeaveCriticalSection(&s_evq_lock);
    return 0;
  }
  /* 队列是环形，最后一个入队项在 head-1 */
  last = s_evq[(s_evq_head + EVQ_SIZE - 1) % EVQ_SIZE].smp;
  LeaveCriticalSection(&s_evq_lock);

  ahead = last - s_smp_pos;
  if (ahead <= 0) return 0;
  return (int)(ahead * 1000 / AUD_RATE);
}

unsigned host_audio_underruns(void) { return s_underruns; }
long long host_audio_rendered(void) { return s_rendered; }

int host_audio_is_open(void)      { return s_running; }
int host_audio_backend(void)      { return s_running ? s_backend : -1; }
unsigned host_audio_dropped(void) { return s_evq_dropped; }
