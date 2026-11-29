#ifndef RPFM_PROTOCOL_H
#define RPFM_PROTOCOL_H

#include <stdint.h>

// Frame size
#define RPFM_FRAME_SIZE  64

// Downlink frame (host → device, 64 bytes):
//   [0]  CMD
//   [1]  SEQ
//   [2]  LEN (payload length, 0-60)
//   [3..62] PAYLOAD
//   [63] CRC8

// Uplink frame (device → host, 64 bytes):
//   [0]  ACK (= SEQ)
//   [1]  STATUS
//   [2..3] BUF_LVL (little-endian)
//   [4..63] DATA

// CMD
#define CMD_WRITE_REG   0x01  // [slot, addr, data] × N — YM2413 20µs timing
#define CMD_WRITE_AY    0x08  // [slot, addr, data] × N — AY8910 1µs timing
#define CMD_WRITE_TICK  0x02  // [tick_count, uint24 LE]
#define CMD_RESET       0x03  // [slot_mask]
#define CMD_VGM_DATA    0x04  // [vgm_bytes...]
#define CMD_VGM_START   0x05  // [sample_rate(2B LE)]
#define CMD_VGM_STOP    0x06
#define CMD_QUERY       0x10
#define CMD_BOOTSEL     0x20
#define CMD_SET_DELAY   0x21  // [delay_us(1B)] — set AY8910 PIO write delay (0-20µs)
#define CMD_SET_MUTE    0x0A  // [mask(1B), solo(1B)] — set channel mute mask
#define CMD_SET_ACTIVE_CHIPS 0x0B // [mask(4B LE)] — activate software emulators
#define CMD_SET_EMU_VOLUME   0x0C // [chip_id(1B), volume(1B)] — set per-source volume
#define CMD_WRITE_SCC        0x0D // [port, reg, data] × N — direct SCC emulator write
#define CMD_SID_EVENTS  0x30  // [dt_lo,dt_hi,addr,data] x N — timed SID writes
#define CMD_SID_WRITE   0x32  // [addr,data] x N — immediate SID writes
#define CMD_PHI2        0x31  // [0=PAL 985248, 1=NTSC 1022727]
#define CMD_SID_STEP    0x33  // [hold] — data phase held this many PHI2 periods (1..32)
#define CMD_SID_START   0x34  // no payload — begin consuming queued events
#define CMD_SID_STOP    0x35  // no payload — shut the gate, drop the queue, re-anchor

/* ---- LittleFS over HID (0x40-0x4F) --------------------------------- *
 *
 * There is no MSC: the flash holds littlefs, which Windows cannot read, and
 * faking a FAT view in SRAM was rejected (see src/rpfm_fs.h). These commands
 * are the whole file interface. build/rpfm_fs.exe drives them.
 *
 * Transfers use a "current file" model rather than handles: only one file is
 * open at a time, and an open is implicitly closed by the next FS_OPEN or by
 * FS_CLOSE. That saves a handle table and the state machine bugs that come
 * with it, and the transport is serialised anyway.
 *
 *   FS_LIST   [idx(2B LE)]                  -> uplink carries entry idx
 *   FS_OPEN_R [len][path]       read         -> FS_BEGIN reply with size
 *   FS_OPEN_W [len][path]       write/create -> FS_BEGIN reply
 *   FS_OPEN_A [len][path]       append       -> FS_BEGIN reply
 *   FS_READ   [n(2B LE)]                    -> uplink carries up to n bytes
 *   FS_WRITE  [n][bytes]                    -> 52 bytes max per frame
 *   FS_CLOSE                                -> flush, reply with bytes written
 *   FS_REMOVE [len][path]
 *   FS_MKDIR  [len][path]
 *   FS_STAT   [len][path]                   -> FS_BEGIN-like reply
 *   FS_ABORT                                -> drop without closing cleanly
 */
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

/* ---- APP 加载 (0x50-0x5F) ------------------------------------------- *
 *
 * The APP is an ELF living in littlefs; this loads it into SRAM at a fixed
 * address and jumps to it. No relocation, no symbol resolution (see
 * src/app_abi.h). One command, because there is nothing to sequence:
 *
 *   APP_RUN [len][path]   -> uplink: app_run_t in the FS reply slot
 *
 * The uplink reuses the FS reply layout (magic 'F','S' at frame byte 8) so
 * the host needs no new parsing path. Inside it:
 *   value = rc (APP_OK or negative error), aux = entry address
 *   data[0..3]  segments, data[4..7] bytes copied, data[8..11] app_main() ret
 */
#define CMD_APP_RUN     0x50

#define CMD_NOP         0xFF

// STATUS bits
#define STATUS_PLAYING   0x01
#define STATUS_BUF_HIGH  0x02  // buffer > 75%
#define STATUS_ERROR     0x04

/* ---- File system reply layout --------------------------------------- *
 *
 * The uplink frame keeps its standard 8-byte header, then the FS reply:
 *
 *   [8]      'F'                 [9]  'S'
 *   [10]     version             [11] op status (0 = ok)
 *   [12..15] value, LE32         (file size, bytes read, error code...)
 *   [16..19] aux,   LE32         (entry count / flags / bytes written)
 *   [20..63] payload             (name for LIST, file data for READ)
 *
 * So one frame carries 44 bytes of file data. READ is the hot path: 6846
 * frames/s measured on this link, so 44 B/frame is ~300 KB/s in theory and
 * ~150 KB/s with a backpressure poll every few frames. */
#define FS_REPLY_MAGIC0   0xF1
#define FS_REPLY_MAGIC1   0xF2
#define FS_REPLY_HDR      20
#define FS_REPLY_DATA     (RPFM_FRAME_SIZE - FS_REPLY_HDR)   /* 44 */

/* FS_LIST aux packing: aux = (total << 8) | flags.
 * The name starts at reply byte 12, so the flags cannot live in s_reply[12].
 *   bit0  this entry is a directory
 *   bit1  listing finished, no more entries */
#define FS_FLAG_DIR       0x01
#define FS_FLAG_END       0x02
#define FS_AUX_FLAGS(a)   ((uint32_t)(a) & 0xFF)
#define FS_AUX_TOTAL(a)   ((uint32_t)(a) >> 8)

/* FS_WRITE payload limit: 60 - 1 (length byte) = 59, but keep it a
 * multiple of nothing in particular; the host chunks to this. */
#define FS_WRITE_MAX      56

// CRC8 (Dallas/Maxim polynomial 0x31)
static inline uint8_t rpfm_crc8(const uint8_t *data, uint8_t len) {
    uint8_t crc = 0x00;
    for (uint8_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 0x80)
                crc = (crc << 1) ^ 0x31;
            else
                crc <<= 1;
        }
    }
    return crc;
}

#endif
