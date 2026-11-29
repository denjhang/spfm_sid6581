/*
 * rpfm_link.h - host side of the RPFM HID protocol, for the RP2350 SID player.
 *
 * Copied from RPFM_Player/src/rpfm_hid.cpp (YM2163-Midi project) and changed in
 * two ways:
 *
 *   1. It is C, not C++, because the player it serves (spfmplayer.c) is C.
 *   2. It carries SID register events instead of YM2413/AY8910 writes.
 *
 * The frame format itself is unchanged and comes straight from the firmware
 * header, so there is one definition of it:
 *
 *     [CMD, SEQ, LEN, payload.., CRC8]      64 bytes, report id 0 in front
 *
 * The SID needs something the YM chips did not: time. A SID register write has
 * to land at a specific microsecond, and the SPFM link could not say that (it
 * had only Path A/B/NOP bytes and no clock). Here the event carries a delta and
 * the firmware applies it against an absolute deadline, so USB jitter never
 * reaches the chip. That is why this protocol is the whole reason the RP2350
 * port exists.
 */
#ifndef RPFM_LINK_H
#define RPFM_LINK_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint8_t  ack_seq;
    uint8_t  status;
    uint16_t buf_level;   /* events queued in the firmware */
    uint32_t tick;
} rpfm_resp_t;

/* Find the player and open it. Returns 0 on success, -1 if no board is
 * present. Does not reset the board: the caller decides when the SID is
 * cleared. */
int  rpfm_link_open(void);
void rpfm_link_close(void);
bool rpfm_link_is_open(void);

/* Command codes, copied from the firmware's src/protocol.h. Only the ones this
 * player uses are repeated here; the rest stay in the firmware header. */
#define CMD_RESET      0x03
#define CMD_BOOTSEL    0x20
#define CMD_QUERY      0x10
#define CMD_SID_EVENTS 0x30
#define CMD_PHI2       0x31
#define CMD_SID_WRITE  0x32
#define CMD_SID_STEP   0x33
#define CMD_SID_START  0x34
#define CMD_SID_STOP   0x35

/* Raw frame. `plen` is the payload length, at most 60. */
bool rpfm_link_send(uint8_t cmd, const uint8_t *payload, uint8_t plen,
                    rpfm_resp_t *resp);

bool rpfm_link_reset(void);          /* CMD_RESET: IC# pulse + clear the queue */
bool rpfm_link_bootsel(void);        /* CMD_BOOTSEL: hands-free flashing */
bool rpfm_set_phi2(int ntsc);        /* CMD_PHI2 */
bool rpfm_set_sid_step(int hold);    /* CMD_SID_STEP: data-phase hold, 1..32 PHI2 periods */
bool rpfm_sid_start(void);           /* CMD_SID_START: release the playback gate */
bool rpfm_sid_stop(void);            /* CMD_SID_STOP: shut the gate, drop the
                                      * queue, forget the timeline. The track
                                      * boundary command - no IC# pulse, so it
                                      * is fast enough to use between two files
                                      * of a playlist. Always follow it with a
                                      * prefill and then rpfm_sid_start(). */

/* Events queued in the firmware, read through the control endpoint. Returns
 * 0 when the board is not answering. */
uint16_t rpfm_link_queue_level(void);

/* ---- SID event stream ------------------------------------------------- *
 * Events are batched into CMD_SID_EVENTS frames ([dt_lo,dt_hi,addr,data] x N,
 * N <= 15). The delta is relative to the previous event, in microseconds, and
 * is applied by the firmware against an absolute deadline. A delta longer than
 * 65535 us cannot be expressed in the field, so it is split: the filler events
 * carry addr = 0xFF, which the firmware treats as "wait, do not write". */

void rpfm_sid_stream_begin(void);    /* reset the batching state */
bool rpfm_sid_push(uint16_t dt_us, uint8_t reg, uint8_t val);
bool rpfm_sid_flush(void);

/* One write with no timestamp: goes out immediately, in order. Used for the
 * mute-all and clear-registers housekeeping around a track change, where the
 * player must not wait for a deadline. */
bool rpfm_sid_write_now(uint8_t reg, uint8_t val);

/* Monotonic microsecond clock (QPC). The player uses one start stamp and waits
 * against absolute deadlines, exactly like the SPFM player does, so a slow
 * frame cannot make the tune drift. */
int64_t rpfm_now_us(void);

/* Send one CMD_QUERY frame and hand back the whole uplink reply verbatim
 * (byte 0 is the report id, always 0). For probes that define their own
 * payload layout in the reply instead of using the standard ACK/STATUS
 * header. Returns false if the board did not answer. */
bool rpfm_link_query_raw(uint8_t *out, size_t out_len);

/* Send any command and return the raw 64-byte uplink frame (report id
 * stripped). This is what the file system client uses: every FS reply has
 * its own layout starting at frame byte 8. */
bool rpfm_link_send_raw(uint8_t cmd, const uint8_t *payload, uint8_t plen,
                        uint8_t *out, size_t out_len);

/* ---- File system (littlefs over HID) --------------------------------- *
 * The device exposes no USB disk; these are the only file operations.
 * A "current file" model is used: only one file is open at a time and an
 * OPEN implicitly closes the previous one, so there is no handle table. */
#define CMD_FS_LIST     0x40
#define CMD_FS_OPEN_R   0x41
#define CMD_FS_OPEN_W   0x42
#define CMD_FS_OPEN_A   0x43
#define CMD_FS_READ     0x44
#define CMD_FS_WRITE    0x45
#define CMD_FS_CLOSE    0x46
#define CMD_FS_REMOVE   0x47
#define CMD_FS_MKDIR    0x48
#define CMD_FS_STAT     0x49
#define CMD_FS_ABORT    0x4A

/* Reply layout, frame byte 8 onward:
 *   [0] 0xF1  [1] 0xF2  [2] version  [3] lfs error (0 = ok)
 *   [4..7]  value LE32   (size / bytes transferred)
 *   [8..11] aux   LE32   (entry count, flags, ...)
 *   [12..]  payload      (name NUL-terminated, or file data) */
typedef struct {
    int      lfs_err;     /* 0 = ok, otherwise the negated LFS_ERR_* */
    uint32_t value;
    uint32_t aux;
    uint32_t data_len;    /* bytes of payload in `data` */
    uint8_t  data[44];
} rpfm_fs_reply_t;

bool rpfm_fs_send(uint8_t cmd, const uint8_t *payload, uint8_t plen,
                  rpfm_fs_reply_t *out);

/* ---- APP loading ------------------------------------------------------ *
 * The APP is an ELF stored in littlefs. Loading it copies its PT_LOAD
 * segments into SRAM at a fixed address and jumps to app_main. It runs
 * synchronously on the device: the USB link stalls until it returns, so
 * this is for short tasks only. */
#define CMD_APP_RUN     0x50

typedef struct {
    int32_t  rc;        /* 0 = ok, otherwise a negative APP_ERR_* */
    uint32_t entry;     /* address that was jumped to */
    uint32_t segs;      /* PT_LOAD segments copied */
    uint32_t bytes;     /* bytes copied (excludes .bss) */
    int32_t  ret;       /* app_main()'s return value */
} rpfm_app_result_t;

bool rpfm_app_run(const char *path, rpfm_app_result_t *out);

#endif /* RPFM_LINK_H */
