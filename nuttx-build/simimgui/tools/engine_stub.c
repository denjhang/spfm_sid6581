/* engine_stub.c - playprobe 用的替身：不开声卡、不跑 SID，只数次数
 *
 * host_player.c 的真实依赖只有这几个 extern，全部在这里给空实现。
 * 唯一有语义的是 open/close 计数：一次点击应该只有 1 次 open、
 * 1 次 close。
 */
#include <stdio.h>
#include <string.h>

#include "host_engine_stub.h"
#include "host_sidengine.h"
#include "host_audio.h"
#include "host_sidstate.h"
#include "host_meta.h"

static volatile int s_opens;
static volatile int s_closes;

void host_engine_stub_reset(void) { s_opens = 0; s_closes = 0; }
int  host_engine_stub_opens(void) { return s_opens; }
int  host_engine_stub_closes(void) { return s_closes; }

/* ---------------- 引擎 ---------------- */

int host_engine_open(const char *path, int subsong, int rate, int model8580,
                     char *err, size_t errlen)
{
    (void)path; (void)subsong; (void)rate; (void)model8580;
    (void)err; (void)errlen;
    s_opens++;
    return 0;
}

void host_engine_close(void) { s_closes++; }

size_t host_engine_fill(short *buf, size_t frames)
{
    (void)buf; (void)frames;
    return 0;
}

size_t host_engine_fill_stereo(short *buf, size_t frames)
{
    (void)buf; (void)frames;
    return 0;
}

double host_engine_elapsed(void) { return 0.0; }
int    host_engine_ended(void)   { return 0; }
int    host_engine_pal(void)     { return 1; }
double host_engine_frame_ms(void) { return 19.6; }
const char *host_engine_md5(void) { return ""; }
int host_engine_sid_chips(void)           { return 1; }
int host_engine_chip_model(int c)         { (void)c; return 0; }
int host_engine_chip_header_model(int c)  { (void)c; return -1; }
int host_engine_model(void)        { return -1; }
int host_engine_header_model(void) { return -1; }

/* ---------------- 音频（什么都不做）---------------- */

int  host_audio_open(int backend, void *hwnd) { (void)backend; (void)hwnd; return 0; }
void host_audio_close(void) { }
int  host_audio_is_open(void) { return 1; }
int  host_audio_backend(void) { return 0; }

/* ---------------- 共享内存替身 ----------------
 *
 * 定义 ENGINES_STUB_REAL_SIDSTATE 时跳过这一段 —— 那时链接的是真的
 * host_sidstate.c（filepanic.c 要读真结构体）。 */
#ifndef ENGINES_STUB_REAL_SIDSTATE

void host_sidstate_set_song(const char *t, const char *d, int a, int b,
                            int c, int e)
{ (void)t; (void)d; (void)a; (void)b; (void)c; (void)e; }

void host_sidstate_set_subsongs(const char *const *names, const uint16_t *lens, int n)
{ (void)names; (void)lens; (void)n; }

void host_sidstate_set_progress(int el, int len) { (void)el; (void)len; }

void host_sidstate_set_tune_info(int format, int speed)
{ (void)format; (void)speed; }

void host_sidstate_write_chip(int chip, uint8_t reg, uint8_t val)
{ (void)chip; (void)reg; (void)val; }

void host_sidstate_set_chips(int n, const int *models)
{ (void)n; (void)models; }

void host_sidstate_set_file_list(const char *const *names, int n)
{ (void)names; (void)n; }
void host_sidstate_set_time(int tz) { (void)tz; }
void host_sidstate_clear_regs(void) { }
int  host_sidstate_nav_pop(uint8_t *op, int16_t *arg)
{ (void)op; (void)arg; return 0; }

#endif /* ENGINES_STUB_REAL_SIDSTATE */

/* ---------------- 元数据 ---------------- */

int host_meta_query(const char *md5, host_meta_sub_t *out, int max)
{ (void)md5; (void)out; (void)max; return 0; }

int host_meta_available(void) { return 1; }
