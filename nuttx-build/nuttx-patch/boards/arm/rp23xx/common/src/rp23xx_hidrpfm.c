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
  uint32_t head = g_head;
  uint32_t tail = g_tail;

  return (head >= tail) ? (head - tail) : (RPFM_MAX_EVENTS - tail + head);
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

static void rpfm_rxreport(FAR const uint8_t *buf, size_t len)
{
  uint8_t cmd;
  uint8_t seq;
  uint8_t plen;
  uint32_t i;

  if (len < 4)
    {
      return;
    }

  cmd  = buf[0];
  seq  = buf[1];
  plen = buf[2];

  if (plen > 60 || len < (size_t)(3 + plen + 1))
    {
      g_status |= STATUS_ERROR;
      return;
    }

  /* CRC covers CMD..payload, i.e. the first 63 bytes.  A short read means the
   * host is not speaking this protocol; ignore rather than latch an error.
   */

  if (len < RPFM_FRAME_SIZE)
    {
      return;
    }

  if (rpfm_crc8(buf, 63) != buf[63])
    {
      g_status |= STATUS_ERROR;
      return;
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
          }
        break;

      case CMD_SID_STEP:
        /* [hold] - the data phase width.  Stored by the bus layer once it
         * exists; accepted here so the host's setup sequence does not error.
         */
        break;

      case CMD_SID_START:
      case CMD_SID_STOP:
        g_status = (cmd == CMD_SID_START) ? STATUS_PLAYING : 0;
        break;

      case CMD_SID_WRITE:
        /* [addr, data] x N, immediate */
        for (i = 0; i + 1 < plen; i += 2)
          {
            rpfm_push(buf[3 + i], buf[3 + i + 1], g_tick);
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
            rpfm_push(buf[3 + i + 2], buf[3 + i + 3], g_tick);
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

      default:
        g_status |= STATUS_ERROR;
        break;
    }
}

/****************************************************************************
 * Name: rpfm_getreport
 *
 * Description:
 *   Host asked for the uplink frame.  Task context.
 *
 ****************************************************************************/

static ssize_t rpfm_getreport(FAR uint8_t *buf, size_t maxlen)
{
  uint32_t used;

  if (maxlen < RPFM_FRAME_SIZE)
    {
      return -EINVAL;
    }

  memset(buf, 0, RPFM_FRAME_SIZE);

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

  /* Diagnostics, so a host with no scope can still see progress:
   * [8..11] accepted writes, [12..15] dropped events.
   */

  buf[8]  = (uint8_t)(g_writes & 0xff);
  buf[9]  = (uint8_t)((g_writes >> 8) & 0xff);
  buf[10] = (uint8_t)((g_writes >> 16) & 0xff);
  buf[11] = (uint8_t)((g_writes >> 24) & 0xff);

  buf[12] = (uint8_t)(g_dropped & 0xff);
  buf[13] = (uint8_t)((g_dropped >> 8) & 0xff);
  buf[14] = (uint8_t)((g_dropped >> 16) & 0xff);
  buf[15] = (uint8_t)((g_dropped >> 24) & 0xff);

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
       * reconnect can still tell whether anything was ever received.
       */

      g_head   = 0;
      g_tail   = 0;
      g_status = 0;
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
    rpfm_rxreport,
    rpfm_getreport,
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

  return hiddev_register(&ops);
}

#endif /* CONFIG_USBHIDDEV && CONFIG_USBHIDDEV_COMPOSITE */
