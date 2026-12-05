/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed to the Apache Software Foundation (ASF) under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.  The
 * ASF licenses this file to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance with the
 * License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  See the
 * License for the specific language governing permissions and limitations
 * under the License.
 *
 ****************************************************************************/

/* RPFM protocol on top of the HID device class.
 *
 * This is the same frame format the RP2350 bare-metal firmware uses, so the
 * existing host tools (rp2350/tools/rpfm_link.c, hidbench.exe, rpfm_sid.exe)
 * can talk to it unchanged:
 *
 *   downlink  [CMD, SEQ, LEN, payload..(60), CRC8]   64 bytes
 *   uplink    [ACK, STATUS, BUF_LVL(2), TICK(4), ..] 64 bytes
 *
 * The uplink is pulled: the host asks for it with GET_REPORT(Input), which is
 * what HidD_GetInputReport does.  Nothing is pushed on the interrupt IN
 * endpoint, so the host never has to guess whether a transfer is pending.
 *
 * What is real here: framing, CRC, sequence echo, status/buffer-level/tick,
 * command dispatch, and a bounded event ring.  What is not wired yet: the SID
 * bus itself - bus_sink/sid_hw in the bare-metal tree drive an 11-pin parallel
 * bus from a PIO state machine, and NuttX has no equivalent yet.  Until that
 * exists, register writes are accepted, counted and reported in the reply, so
 * the transport can be validated end to end before the hardware path lands.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <string.h>
#include <errno.h>

#include <nuttx/irq.h>
#include <nuttx/clock.h>
#include <nuttx/usb/hiddev.h>

#include "mirror_shm.h"
#include "mirror_hid_proto.h"

#if defined(CONFIG_USBHIDDEV) && defined(CONFIG_USBHIDDEV_COMPOSITE)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RPFM_FRAME_SIZE   64
#define RPFM_MAX_EVENTS   8192

/* Commands, copied from rp2350/src/protocol.h */

#define CMD_RESET        0x03
#define CMD_WRITE_REG    0x01
#define CMD_QUERY        0x10
#define CMD_BOOTSEL      0x20
#define CMD_SID_EVENTS   0x30
#define CMD_PHI2         0x31
#define CMD_SID_WRITE    0x32
#define CMD_SID_STEP     0x33
#define CMD_SID_START    0x34
#define CMD_SID_STOP     0x35

/* 遥控按键：payload = [ev, ...]，每个 ev 见 mirror_shm.h 的编码。
 * 0x38 是 SID 那一段 0x30..0x35 之后第一个空号，且不与 fscmd 的
 * 0x40..0x4A 文件命令撞车。 */
#define CMD_UI_KEY       0x38

/* SW 电平：payload = [level] (0/1)。和 CMD_UI_KEY 分开是因为它不是
 * “一个事件”，而是一个**状态** —— 板子每帧把它和物理按键 OR 起来。
 *
 * 为什么必须是电平：LUMEN 靠电平的降沿判 OK/BACK、靠电平持续时长判
 * 回主页、靠它算页面底部那条按住进度条。只发按下/松开两个事件的话，
 * 板上根本没有“正在按住”这个状态（见 mirror_shm.h 的 sw_level 注释）。
 */
#define CMD_UI_SW        0x39

#define STATUS_PLAYING   0x01
#define STATUS_BUF_HIGH  0x02
#define STATUS_ERROR     0x04

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct rpfm_event_s
{
  uint32_t due;      /* absolute deadline, µs since start */
  uint8_t  addr;
  uint8_t  data;
};

/* Provided by rp23xx_usbguard.c */

extern void rp23xx_usbguard_enumerated(void);
extern void rp23xx_usbguard_request_bootsel(void);

/* Provided by rp23xx_fscmd.c.  File transfer is queued here and executed on
 * that module's worker thread; see the comment on rp23xx_fscmd.c for why it
 * cannot run in this interrupt.
 */

extern bool     rp23xx_fscmd_is_fs(uint8_t cmd);
extern int      rp23xx_fscmd_submit(uint8_t cmd, uint8_t seq,
                                    FAR const uint8_t *payload, uint8_t len);
extern uint32_t rp23xx_fscmd_fill_reply(FAR uint8_t *buffer, size_t maxlen,
                                        FAR uint8_t *seq);
extern void     rp23xx_fscmd_reset(void);

/* Provided by rp23xx_sid_source.c.  Core 0 (this file) submits; Core 1's
 * scheduler consumes.  The local ring g_events is no longer the playback
 * path - it is kept so the status counters and the dropped/tick reporting
 * keep their existing meaning for the host.
 */

extern bool     sid_source_push(uint16_t dt_us, uint8_t addr, uint8_t data);
extern void     sid_source_start(void);
extern void     sid_source_stop(void);
extern void     sid_source_reset(void);
extern uint32_t sid_source_used(void);

/* Provided by rp23xx_sid_hw.c */

extern void     sid_hw_set_hold(uint32_t cycles);
extern void     sid_hw_set_ntsc(int ntsc);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct rpfm_event_s g_events[RPFM_MAX_EVENTS];

static volatile uint32_t g_head;      /* producer: HID OUT callback */
static volatile uint32_t g_tail;      /* consumer: the writer (not yet) */
static volatile uint32_t g_last_seq;
static volatile uint8_t  g_status;
static volatile uint32_t g_writes;    /* accepted register writes */
static volatile uint32_t g_dropped;   /* ring overflow count */
static volatile uint32_t g_tick;      /* playback position, µs */
static volatile bool     g_configured;
static uint8_t           g_phi2_ntsc; /* 0 = PAL 985248, 1 = NTSC 1022727 */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint8_t rpfm_crc8(FAR const uint8_t *data, size_t len)
{
  uint8_t crc = 0x00;
  size_t i;
  int j;

  for (i = 0; i < len; i++)
    {
      crc ^= data[i];
      for (j = 0; j < 8; j++)
        {
          crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31)
                             : (uint8_t)(crc << 1);
        }
    }

  return crc;
}

static uint32_t rpfm_used(void)
{
  /* The queue the scheduler actually drains is the sid source's.  The local
   * g_head/g_tail pair is only kept for the old counter arithmetic, so ask
   * the source where it is. */

  return sid_source_used();
}

static void rpfm_push(uint8_t addr, uint8_t data, uint32_t due)
{
  uint32_t next = (g_head + 1) % RPFM_MAX_EVENTS;

  if (next == g_tail)
    {
      /* Full: drop the newest and remember that it happened.  Dropping the
       * newest rather than the oldest keeps the timestamps monotonic, which
       * is what a future consumer relies on when it re-anchors.
       */

      g_dropped++;
      g_status |= STATUS_ERROR;
      return;
    }

  g_events[g_head].due  = due;
  g_events[g_head].addr = addr;
  g_events[g_head].data = data;
  g_head = next;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_hidrpfm_rxreport
 *
 * Description:
 *   Interrupt-OUT completion.  Runs in interrupt context: no allocation, no
 *   blocking, no printf.  Everything here is arithmetic and the ring push.
 *
 ****************************************************************************/

static int rpfm_rxreport(FAR const uint8_t *buf, size_t len)
{
  uint8_t cmd;
  uint8_t seq;
  uint8_t plen;
  uint32_t i;

  if (len < 4)
    {
      return 0;
    }

  cmd  = buf[0];
  seq  = buf[1];
  plen = buf[2];

  if (plen > 60 || len < (size_t)(3 + plen + 1))
    {
      g_status |= STATUS_ERROR;
      return 0;
    }

  /* CRC covers CMD..payload, i.e. the first 63 bytes.  A short read means the
   * host is not speaking this protocol; ignore rather than latch an error.
   */

  if (len < RPFM_FRAME_SIZE)
    {
      return 0;
    }

  if (rpfm_crc8(buf, 63) != buf[63])
    {
      g_status |= STATUS_ERROR;
      return 0;
    }

  g_last_seq = seq;
  g_status  &= ~STATUS_ERROR;

  switch (cmd)
    {
      case CMD_QUERY:
        /* Nothing to do: the reply already carries status, buffer level and
         * tick, so a bare poll is answered by the uplink path.
         */
        break;

      case CMD_RESET:
        g_head   = 0;
        g_tail   = 0;
        g_tick   = 0;
        g_status = 0;

        /* The real playback queue lives in the sid source now, and only Core 1
         * may touch the chip.  Queue the IC# pulse + register clear there. */

        sid_source_reset();
        break;

      case CMD_BOOTSEL:
        /* Ask for a reset into BOOTSEL.  The guard thread performs it half a
         * second later, after this control transfer has been answered, so
         * the host sees its reply instead of a dead pipe.
         */

        rp23xx_usbguard_request_bootsel();
        break;

      case CMD_PHI2:
        if (plen >= 1)
          {
            g_phi2_ntsc = buf[3] ? 1 : 0;
            sid_hw_set_ntsc(g_phi2_ntsc);
          }
        break;

      case CMD_SID_STEP:
        /* [hold] - the /CS low window in PHI2 periods. This is the knob that
         * decides whether a write lands; clamping lives in the bus layer. */

        if (plen >= 1)
          {
            sid_hw_set_hold(buf[3]);
          }
        break;

      case CMD_SID_START:
      case CMD_SID_STOP:
        g_status = (cmd == CMD_SID_START) ? STATUS_PLAYING : 0;

        /* Gate the source rather than the local counters: start opens it and
         * begins a new timeline, stop closes it and drops the backlog. */

        if (cmd == CMD_SID_START)
          {
            sid_source_start();
          }
        else
          {
            sid_source_stop();
          }
        break;

      case CMD_SID_WRITE:
        /* [addr, data] x N, immediate */
        for (i = 0; i + 1 < plen; i += 2)
          {
            (void)sid_source_push(0, buf[3 + i], buf[3 + i + 1]);
            g_writes++;
          }
        break;

      case CMD_SID_EVENTS:
        /* [dt_lo, dt_hi, addr, data] x N, timed relative to the last event */
        for (i = 0; i + 3 < plen; i += 4)
          {
            uint32_t dt = (uint32_t)buf[3 + i] |
                          ((uint32_t)buf[3 + i + 1] << 8);
            g_tick += dt;
            (void)sid_source_push((uint16_t)dt, buf[3 + i + 2],
                                  buf[3 + i + 3]);
            g_writes++;
          }
        break;

      case CMD_WRITE_REG:
        /* [slot, addr, data] x N - the YM/AY path, not wired yet */
        for (i = 0; i + 2 < plen; i += 3)
          {
            g_writes++;
          }
        break;

      case CMD_UI_KEY:
        {
          /* 遥控按键：主机的 SET_REPORT 落在 EP0 中断里，读不了 GPIO、
           * 也不能睡眠，所以只能推进共享内存的按键环；oled_ui 的主循环
           * 抽干它并走和本地编码器同一套 lm_ui_post。这是唯一能让
           * "主机按一下 = 板上按键按一下"成立的地方。
           */

          FAR struct mshm_s *shm = mirror_shm_get();

          for (i = 0; i < plen; i++)
            {
              (void)mshm_key_push(shm, buf[3 + i]);
            }
        }
        break;

      case CMD_UI_SW:
        {
          /* SW 电平。0 = 松开、1 = 按住。
           *
           * oled_ui 的 port_keys() 每帧把它和物理按键 OR 起来交给 LUMEN，
           * 这样遥控的 SW 和真按键走同一条状态机 —— 进度条、OK/BACK/
           * 回主页三档全部由 LUMEN 自己按时间判定，主机不猜阈值。
           */

          FAR struct mshm_s *shm = mirror_shm_get();

          if (shm != NULL && plen >= 1)
            {
              uint32_t lvl = buf[3] ? 1u : 0u;

              if (shm->sw_level != lvl)
                {
                  shm->sw_level = lvl;
                  shm->sw_seq++;
                }
            }
        }
        break;

      default:
        /* File transfer runs on a worker thread: the VFS takes sleeping
         * locks and an xipfs write erases a flash block, neither of which may
         * happen in this interrupt.  Ask the class driver to hold this
         * control transfer open; the worker closes it with
         * hiddev_deferredreply() when the command has actually finished, so
         * the host's WriteFile() does not return in the meantime.  The host
         * therefore sends exactly one command at a time and never polls.
         */

        if (rp23xx_fscmd_is_fs(cmd))
          {
            return rp23xx_fscmd_submit(cmd, seq, buf + 3, plen) == 0 ? 1 : 0;
          }

        g_status |= STATUS_ERROR;
        break;
    }

  return 0;
}

/****************************************************************************
 * Name: rpfm_frame_head
 *
 * Description:
 *   Fill bytes 0..7 (seq / status / queue depth / tick) and 12..19 (the
 *   diagnostic counters).  Bytes 8..11 are cleared so nothing here can be
 *   mistaken for the file-transfer magic 0xF1,0xF2.
 *
 *   Shared by rpfm_getreport() (EP0) and rpfm_stream() (interrupt IN).
 *
 ****************************************************************************/

static void rpfm_frame_head(FAR uint8_t *buf)
{
  uint32_t used;

  used = rpfm_used();
  if (used > (RPFM_MAX_EVENTS * 3 / 4))
    {
      g_status |= STATUS_BUF_HIGH;
    }
  else
    {
      g_status &= ~STATUS_BUF_HIGH;
    }

  buf[0] = (uint8_t)g_last_seq;
  buf[1] = g_status;
  buf[2] = (uint8_t)(used & 0xff);
  buf[3] = (uint8_t)((used >> 8) & 0xff);

  buf[4] = (uint8_t)(g_tick & 0xff);
  buf[5] = (uint8_t)((g_tick >> 8) & 0xff);
  buf[6] = (uint8_t)((g_tick >> 16) & 0xff);
  buf[7] = (uint8_t)((g_tick >> 24) & 0xff);

  buf[8]  = 0;
  buf[9]  = 0;
  buf[10] = 0;
  buf[11] = 0;

  buf[12] = (uint8_t)(g_writes & 0xff);
  buf[13] = (uint8_t)((g_writes >> 8) & 0xff);
  buf[14] = (uint8_t)((g_writes >> 16) & 0xff);
  buf[15] = (uint8_t)((g_writes >> 24) & 0xff);

  buf[16] = (uint8_t)(g_dropped & 0xff);
  buf[17] = (uint8_t)((g_dropped >> 8) & 0xff);
  buf[18] = (uint8_t)((g_dropped >> 16) & 0xff);
  buf[19] = (uint8_t)((g_dropped >> 24) & 0xff);
}

/****************************************************************************
 * Name: rpfm_frame_pop_chunk
 *
 * Description:
 *   Move one mirror chunk out of the shared-memory ring into buf[20..].
 *   Returns 1 when a chunk was moved, 0 when the ring is empty.
 *
 ****************************************************************************/

static int rpfm_frame_pop_chunk(FAR uint8_t *buf)
{
  FAR struct mshm_s *shm = mirror_shm_get();
  FAR struct mshm_chunk_s *c;
  uint32_t head;
  uint32_t tail;
  uint8_t  n;

  if (shm == NULL || !shm->consumer_run)
    {
      return 0;
    }

  head = shm->ring_head;
  tail = shm->ring_tail;

  if (head == tail)
    {
      return 0;
    }

  c = &shm->ring[tail & (MSHM_RING_SLOTS - 1)];
  n = c->len;

  /* 环里存的就是拼好的 payload（含 'M','R' 头），这里只搬 */

  if (n > 0 && n <= MSHM_PAYLOAD_MAX)
    {
      memcpy(&buf[20], c->payload, n);
    }

  shm->ring_tail = tail + 1;
  shm->chunks_out++;

  return 1;
}

/****************************************************************************
 * Name: rpfm_getreport
 *
 * Description:
 *   Host asked for the uplink frame.  Task context (EP0).
 *
 *   指令/回执通道。频率由主机决定，人按一下才有一次，所以这条路留在
 *   EP0 上完全够用 —— 反倒是把投屏数据也走这条路才是真问题（见
 *   rpfm_stream）。
 *
 ****************************************************************************/

static ssize_t rpfm_getreport(FAR uint8_t *buf, size_t maxlen)
{
  uint8_t rseq;
  int     fs_pending;

  if (maxlen < RPFM_FRAME_SIZE)
    {
      return -EINVAL;
    }

  memset(buf, 0, RPFM_FRAME_SIZE);
  rpfm_frame_head(buf);

  /* Bytes 8 on are shared: a pending file-transfer reply owns them as
   * [8]'F' [9]'S' [10]version [11]status [12..15]value [16..19]aux
   * [20..63]payload.  When nothing is pending, bytes 8..11 must not be left
   * holding something that happens to look like the magic - the host treats
   * 0xF1,0xF2 at 8..9 as "this reply is mine".
   */

  fs_pending = (rp23xx_fscmd_fill_reply(buf + 8, RPFM_FRAME_SIZE - 8, &rseq) != 0);

  if (!fs_pending)
    {
      /* 回执没占用，把计数器写回去（head 已经写过一遍，这里是无害的重写，
       * 留着是为了保证 fill_reply 返回 0 时一个字节都没动过这个前提不被
       * 将来的实现改动破坏）。
       */

      buf[12] = (uint8_t)(g_writes & 0xff);
      buf[13] = (uint8_t)((g_writes >> 8) & 0xff);
      buf[14] = (uint8_t)((g_writes >> 16) & 0xff);
      buf[15] = (uint8_t)((g_writes >> 24) & 0xff);

      buf[16] = (uint8_t)(g_dropped & 0xff);
      buf[17] = (uint8_t)((g_dropped >> 8) & 0xff);
      buf[18] = (uint8_t)((g_dropped >> 16) & 0xff);
      buf[19] = (uint8_t)((g_dropped >> 24) & 0xff);
    }
  else
    {
      /* The FS reply belongs to its own request, which is not necessarily
       * the last frame received (a SID batch can arrive while the worker is
       * still writing a block).  Echo that request's seq so the host's
       * seq check identifies the reply correctly.
       */

      buf[0] = rseq;
    }

  /* ---- 投屏：从共享内存的 chunk 环里弹一个，塞进 20..63 ----
   *
   * 这一段的开关完全由 mirror.elf 控制：它不跑就不往环里写，
   * 这里弹出的就是"环空"，payload 保持全 0，主机看到没有 'M','R' 就知道没开。
   *
   * **只在 fs_pending == 0 时才填。** 这两个通道的字节范围是重叠的：
   *
   *   8..63   文件传输回执（fscmd 用满 56 字节）
   *   20..63  投屏 chunk
   *
   * 以前不判断，两边互相覆盖：传文件时回执被 chunk 冲掉（主机收到乱码
   * 文件），投屏时探针把回执当 chunk 读（画面永远拼不齐）。实测证据是
   * 板上 mirror 写的状态日志里出现了 "MR" 魔数 —— 那次日志被回执反写。
   *
   * 有回执的这一拍不发 chunk：主机那边少一个 chunk，那一帧凑不齐会被
   * 整帧丢弃，下一帧重新开始。投屏本来就有这个容错，传文件优先。
   */

  if (!fs_pending)
    {
      (void)rpfm_frame_pop_chunk(buf);
    }

  return RPFM_FRAME_SIZE;
}

/****************************************************************************
 * Name: rpfm_stream
 *
 * Description:
 *   中断 IN 的连续上行。**中断上下文**（HID 中断 IN 的完成回调）。
 *
 *   只送状态 + 投屏 chunk，**绝不碰文件传输回执** —— 回执必须留在 EP0，
 *   因为那是 rpfm_fs 等的那条路，两条路混在一起会丢命令。
 *
 *   永远返回 RPFM_FRAME_SIZE（64），哪怕这一拍环是空的。端点只有拿到
 *   一份新提交才会继续转：返回 0 会让上行永久停住，那比发空帧糟得多。
 *   空拍的 payload 全 0，主机看 20..21 不是 'M','R' 就知道没数据。
 *
 ****************************************************************************/

static ssize_t rpfm_stream(FAR uint8_t *buf, size_t maxlen)
{
  if (maxlen < RPFM_FRAME_SIZE)
    {
      return -EINVAL;
    }

  memset(buf, 0, RPFM_FRAME_SIZE);
  rpfm_frame_head(buf);

  (void)rpfm_frame_pop_chunk(buf);

  return RPFM_FRAME_SIZE;
}

/****************************************************************************
 * Name: rpfm_configured
 ****************************************************************************/

static void rpfm_configured(bool on)
{
  g_configured = on;

  if (on)
    {
      /* SET_CONFIGURATION just completed, which only happens after the host
       * has read our descriptors and accepted them.  That is the signal the
       * boot-time USB guard waits for before it gives up and reboots to
       * BOOTSEL.
       */

      rp23xx_usbguard_enumerated();
    }

  if (!on)
    {
      /* Host went away: drop queued events but keep the counters, so a
       * reconnect can still tell whether anything was ever received.  Any
       * file left open is closed and any pending reply dropped.
       */

      g_head   = 0;
      g_tail   = 0;
      g_status = 0;
      rp23xx_fscmd_reset();
    }
}

/****************************************************************************
 * Name: rp23xx_hidrpfm_initialize
 *
 * Description:
 *   Register the RPFM callbacks with the HID class.  Must run before the
 *   composite device is connected (NSH does that when it starts).
 *
 ****************************************************************************/

int rp23xx_hidrpfm_initialize(void)
{
  static const struct hiddev_ops_s ops =
  {
    rpfm_rxreport,   /* SET_REPORT，EP0，低频 */
    rpfm_getreport,  /* GET_REPORT，EP0，低频（命令/回执探针） */
    rpfm_stream,     /* 中断 IN，连续流：状态 + 投屏 chunk */
    rpfm_configured,
  };

  g_head      = 0;
  g_tail      = 0;
  g_last_seq  = 0;
  g_status    = 0;
  g_writes    = 0;
  g_dropped   = 0;
  g_tick      = 0;
  g_configured = false;

  rp23xx_fscmd_reset();

  /* 投屏共享内存：注册 /dev/mirrorshm，让 oled_ui / mirror.elf 能拿到指针。
   * 放在这里而不是 rp23xx_common_bringup.c：mirror_shm 只服务 HID 上行，
   * 和这个文件是一对，这样 bringup 一个字都不用改。
   * 失败也不影响 HID 本身，所以不当错误处理。
   */

  (void)mirror_shm_initialize();

  return hiddev_register(&ops);
}

#endif /* CONFIG_USBHIDDEV && CONFIG_USBHIDDEV_COMPOSITE */
