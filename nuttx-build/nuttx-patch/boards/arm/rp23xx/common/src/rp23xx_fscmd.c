/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_fscmd.c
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

/* File transfer over the RPFM HID link.
 *
 * The wire protocol is the one the bare-metal firmware speaks
 * (rp2350/src/rpfm_fs_cmd.c), so the host tool's frame parsing is unchanged.
 * The backend is different: littlefs on raw flash became a POSIX VFS path,
 * which on this board is /mnt/xipfs.
 *
 * Why not the CDC console + dd: /dev/console is a tty, and its line
 * discipline rewrites bytes on the way in.  Measured on hardware: an
 * uploaded 0x0d arrived as 0x0a and gained an extra 0x0a, and a 0x03 aborted
 * the transfer outright.  No throttling fixes that - a terminal is not a
 * pipe.  HID frames carry a CRC8, so a corrupted frame is rejected instead
 * of silently written.
 *
 * ---------------------------------------------------------------------------
 * Why this file has a thread
 * ---------------------------------------------------------------------------
 *
 * Both HID directions run in interrupt context: SET_REPORT and GET_REPORT
 * arrive through rp23xx_dispatchrequest() <- rp23xx_ep0setup() <-
 * rp23xx_usbinterrupt().  NuttX's VFS takes sleeping locks, and an xipfs
 * write erases a 4 KB block (tens of milliseconds).  Doing either from the
 * ISR deadlocks the kernel, so the split is not a style choice:
 *
 *   ISR (SET_REPORT)   copy the frame into a queue, post a semaphore, return
 *   fscmd thread       pop, run the VFS operation, publish the reply
 *   ISR (GET_REPORT)   copy the published reply out, if there is one
 *
 * The consequence for the host is that a reply is not available on the very
 * next control transfer.  rp2350/tools/rpfm_link.c therefore polls
 * GET_REPORT until the FS magic appears (rpfm_link_read_raw + a retry loop in
 * rpfm_fs_send).  Against the bare-metal firmware the first read already
 * matches, so the same host binary still works there with zero added cost.
 *
 * Three protocol constraints carried over verbatim, each removing a class of
 * state bug:
 *
 *   1. One file open at a time.  OPEN implicitly closes the previous one.
 *      No handle table, so no handle leak.
 *   2. Writes go straight through to the filesystem.  xipfs keeps its own
 *      prog cache; another layer would only delay the moment the data is
 *      safe.
 *   3. Directory listing walks with a cursor.  One frame holds one name, so
 *      LIST carries an index and re-walks.  Reading a directory is a memcpy,
 *      so this costs microseconds and removes "cache the whole directory".
 *
 * xipfs specifics: the namespace is flat and a file is written once at
 * creation, then immutable.  That is exactly the shape of "upload a file",
 * so it needs no translation.  Overwriting is unlink-then-create, which is
 * what OPEN_W does.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#include <nuttx/irq.h>
#include <nuttx/kthread.h>
#include <nuttx/semaphore.h>
#include <nuttx/debug.h>
#include <nuttx/usb/hiddev.h>

#if defined(CONFIG_USBHIDDEV) && defined(CONFIG_USBHIDDEV_COMPOSITE)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RPFM_FRAME_SIZE   64

/* Commands, copied from rp2350/src/protocol.h so the two stay identical */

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

#define CMD_FS_FIRST    CMD_FS_LIST
#define CMD_FS_LAST     CMD_FS_ABORT

/* Reply layout, frame byte 8 onward */

#define FS_REPLY_MAGIC0   0xF1
#define FS_REPLY_MAGIC1   0xF2
#define FS_REPLY_HDR      20                    /* absolute frame offset */
#define FS_REPLY_DATA     (RPFM_FRAME_SIZE - FS_REPLY_HDR)   /* 44 */

#define FS_FLAG_DIR       0x01
#define FS_FLAG_END       0x02

#define FS_WRITE_MAX      56

/* Where the host's "/" actually lives on this board */

#define FS_ROOT           "/mnt/xipfs"

/* /mnt/xipfs + host path.  The host always sends a leading '/', so one
 * separator is enough.
 */

#define FS_PATH_MAX       128

/* Pending-command queue.  The host is strictly serial (one command, one
 * reply), so anything deeper than 2 is slack for a host that pipelines.
 */

#define FS_QUEUE_LEN      32

#define FS_WORKER_STACK   4096
#define FS_WORKER_PRIO    110

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct fsreq_s
{
  uint8_t cmd;
  uint8_t seq;
  uint8_t len;
  uint8_t payload[60];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static int      s_fd = -1;              /* the one open file, -1 = none */
static uint32_t s_xfer;                 /* bytes moved since open */

/* Reply slot.  Written by the worker, read by the GET_REPORT ISR. */

static uint8_t           s_reply[RPFM_FRAME_SIZE - 8];
static volatile uint32_t s_reply_len;
static volatile uint8_t  s_reply_seq;

/* The seq of the command being executed.  reply_reset() stamps it into the
 * reply before publishing the length, so a reader that sees a non-zero length
 * always sees the matching seq.  Getting this order wrong loses replies: the
 * ISR would take the new payload under the previous command's seq, the host
 * would reject it as "not mine", and the reply would be gone for good.
 */

static uint8_t           s_active_seq;

/* Staging length.  Cleared first and published last, so the ISR never sees a
 * reply that is half written.  Publishing inside reply_reset() (which is what
 * the first version did) let a reader take the 12-byte header of a LIST reply
 * before reply_put() appended the name - the host then read a nameless entry.
 */

static uint32_t          s_pending_len;

/* Pending commands, filled by the SET_REPORT ISR */

static struct fsreq_s    s_queue[FS_QUEUE_LEN];
static volatile uint32_t s_qhead;
static volatile uint32_t s_qtail;

static sem_t             s_work;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: fs_build_path
 *
 * Description:
 *   Turn the host's root-relative path into a VFS path.
 *
 ****************************************************************************/

static int fs_build_path(FAR const uint8_t *payload, uint8_t len,
                         FAR char *out, size_t outlen)
{
  if (len == 0 || payload[0] != '/')
    {
      return -EINVAL;
    }

  snprintf(out, outlen, "%s%.*s", FS_ROOT, (int)len, payload);
  return 0;
}

/****************************************************************************
 * Name: reply_reset
 ****************************************************************************/

static void reply_reset(uint8_t status, uint32_t value, uint32_t aux)
{
  /* Take the reply off the air first, then rewrite it.  Order matters: a
   * reader that sees a non-zero length must see a complete reply.
   */

  s_reply_len = 0;

  memset(s_reply, 0, sizeof(s_reply));
  s_reply[0] = FS_REPLY_MAGIC0;          /* frame byte 8 */
  s_reply[1] = FS_REPLY_MAGIC1;
  s_reply[2] = 1;                        /* version */
  s_reply[3] = status;
  s_reply[4]  = (uint8_t)(value & 0xFF);
  s_reply[5]  = (uint8_t)((value >> 8) & 0xFF);
  s_reply[6]  = (uint8_t)((value >> 16) & 0xFF);
  s_reply[7]  = (uint8_t)((value >> 24) & 0xFF);
  s_reply[8]  = (uint8_t)(aux & 0xFF);
  s_reply[9]  = (uint8_t)((aux >> 8) & 0xFF);
  s_reply[10] = (uint8_t)((aux >> 16) & 0xFF);
  s_reply[11] = (uint8_t)((aux >> 24) & 0xFF);
  s_pending_len = FS_REPLY_HDR - 8;      /* header only, no payload */
}

static void reply_put(FAR const void *p, uint32_t n)
{
  uint32_t room = sizeof(s_reply) - (FS_REPLY_HDR - 8);

  if (n > room)
    {
      n = room;
    }

  memcpy(s_reply + (FS_REPLY_HDR - 8), p, n);
  s_pending_len = (FS_REPLY_HDR - 8) + n;
}

/****************************************************************************
 * Name: fs_close_current
 ****************************************************************************/

static void fs_close_current(void)
{
  if (s_fd >= 0)
    {
      close(s_fd);
      s_fd = -1;
    }
}

/****************************************************************************
 * Name: fs_do_list
 ****************************************************************************/

static void fs_do_list(FAR const uint8_t *payload, uint8_t len)
{
  FAR DIR *dir;
  FAR struct dirent *ent;
  struct stat st;
  char dirpath[FS_PATH_MAX];
  char fullpath[FS_PATH_MAX + 64];
  char name[64];
  uint32_t want;
  uint32_t idx = 0;
  uint32_t total;
  uint32_t size = 0;
  uint32_t flags = 0;
  bool found = false;
  int ret;

  if (len < 2)
    {
      reply_reset(EINVAL, 0, 0);
      return;
    }

  want = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8);

  if (len > 2)
    {
      ret = fs_build_path(payload + 2, (uint8_t)(len - 2), dirpath,
                          sizeof(dirpath));
      if (ret < 0)
        {
          reply_reset((uint8_t)-ret, 0, 0);
          return;
        }
    }
  else
    {
      strlcpy(dirpath, FS_ROOT, sizeof(dirpath));
    }

  dir = opendir(dirpath);
  if (dir == NULL)
    {
      reply_reset((uint8_t)errno, 0, 0);
      return;
    }

  /* One pass: grab entry `want` and count the rest while we are here.  The
   * name is copied out immediately because the next readdir overwrites it.
   */

  while ((ent = readdir(dir)) != NULL)
    {
      if (strcmp(ent->d_name, ".") == 0 ||
          strcmp(ent->d_name, "..") == 0)
        {
          continue;
        }

      if (idx == want)
        {
          strlcpy(name, ent->d_name, sizeof(name));
          found = true;
        }

      idx++;
    }

  total = idx;
  closedir(dir);

  if (!found)
    {
      /* Past the end means "listing finished", not an error */

      reply_reset(0, 0, (total << 8) | FS_FLAG_END);
      return;
    }

  /* Size and type come from stat: readdir's d_type is not reliable across
   * every filesystem backend.
   */

  snprintf(fullpath, sizeof(fullpath), "%s/%s", dirpath, name);

  if (stat(fullpath, &st) == 0)
    {
      size = (uint32_t)st.st_size;
      if (S_ISDIR(st.st_mode))
        {
          flags = FS_FLAG_DIR;
        }
    }

  reply_reset(0, size, (total << 8) | flags);
  reply_put(name, (uint32_t)strlen(name) + 1);
}

/****************************************************************************
 * Name: fs_execute
 *
 * Description:
 *   Run one command.  Task context only - this is the whole reason the
 *   worker thread exists.
 *
 ****************************************************************************/

static void fs_execute_inner(uint8_t cmd, FAR const uint8_t *payload,
                             uint8_t len)
{
  char path[FS_PATH_MAX];
  struct stat st;
  int ret;

  /* Every command answers.  A stale reply would be worse than an error code:
   * the host reads the uplink once per command and has no other way to tell
   * that the answer belongs to something else.
   */

  reply_reset(0, 0, 0);

  switch (cmd)
    {
      case CMD_FS_LIST:
        fs_do_list(payload, len);
        return;

      case CMD_FS_OPEN_R:
      case CMD_FS_OPEN_W:
      case CMD_FS_OPEN_A:
        {
          int flags;

          if (len < 1)
            {
              reply_reset(EINVAL, 0, 0);
              return;
            }

          ret = fs_build_path(payload, len, path, sizeof(path));
          if (ret < 0)
            {
              reply_reset((uint8_t)-ret, 0, 0);
              return;
            }

          fs_close_current();

          if (cmd == CMD_FS_OPEN_R)
            {
              flags = O_RDONLY;
            }
          else
            {
              /* xipfs refuses to modify an existing file, so OPEN_W means
               * "replace": drop it first.  A missing file is fine.
               */

              if (cmd == CMD_FS_OPEN_W)
                {
                  unlink(path);
                }

              flags = (cmd == CMD_FS_OPEN_A) ? (O_WRONLY | O_CREAT | O_APPEND)
                                             : (O_WRONLY | O_CREAT | O_TRUNC);
            }

          s_fd = open(path, flags, 0666);
          if (s_fd < 0)
            {
              reply_reset((uint8_t)errno, 0, 0);
              return;
            }

          s_xfer = 0;

          uint32_t size = 0;
          if (fstat(s_fd, &st) == 0 && st.st_size > 0)
            {
              size = (uint32_t)st.st_size;
            }

          reply_reset(0, size, 0);
        }
        return;

      case CMD_FS_READ:
        {
          uint32_t n;
          ssize_t got;

          if (s_fd < 0)
            {
              reply_reset(EBADF, 0, 0);
              return;
            }

          if (len < 2)
            {
              reply_reset(EINVAL, 0, 0);
              return;
            }

          n = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8);
          if (n > FS_REPLY_DATA)
            {
              n = FS_REPLY_DATA;
            }

          /* Read straight into the reply payload area, then fix the length.
           * reply_reset() first so a short read cannot leave stale bytes.
           */

          got = read(s_fd, s_reply + (FS_REPLY_HDR - 8), n);
          if (got < 0)
            {
              reply_reset((uint8_t)errno, 0, 0);
              return;
            }

          s_xfer += (uint32_t)got;

          uint32_t tail = (uint32_t)got;
          uint8_t tmp[FS_REPLY_DATA];
          memcpy(tmp, s_reply + (FS_REPLY_HDR - 8), tail);
          reply_reset(0, tail, s_xfer);
          if (tail > 0)
            {
              reply_put(tmp, tail);
            }
        }
        return;

      case CMD_FS_WRITE:
        {
          uint32_t n;
          ssize_t wrote;

          if (s_fd < 0)
            {
              reply_reset(EBADF, 0, 0);
              return;
            }

          if (len < 1)
            {
              reply_reset(EINVAL, 0, 0);
              return;
            }

          n = payload[0];
          if (n > FS_WRITE_MAX)
            {
              n = FS_WRITE_MAX;
            }

          if ((uint32_t)len < n + 1)
            {
              reply_reset(EINVAL, 0, 0);
              return;
            }

          wrote = write(s_fd, payload + 1, n);
          if (wrote < 0)
            {
              reply_reset((uint8_t)errno, 0, 0);
              return;
            }

          s_xfer += (uint32_t)wrote;
          reply_reset(0, (uint32_t)wrote, s_xfer);
        }
        return;

      case CMD_FS_CLOSE:
        {
          uint32_t xfer = s_xfer;

          if (s_fd < 0)
            {
              reply_reset(EBADF, 0, 0);
              return;
            }

          ret = close(s_fd);
          s_fd = -1;
          reply_reset(ret < 0 ? (uint8_t)errno : 0, xfer, 0);
        }
        return;

      case CMD_FS_ABORT:
        fs_close_current();
        s_xfer = 0;
        reply_reset(0, 0, 0);
        return;

      case CMD_FS_REMOVE:
        if (len < 1)
          {
            reply_reset(EINVAL, 0, 0);
            return;
          }

        ret = fs_build_path(payload, len, path, sizeof(path));
        if (ret < 0)
          {
            reply_reset((uint8_t)-ret, 0, 0);
            return;
          }

        fs_close_current();
        ret = unlink(path);
        reply_reset(ret < 0 ? (uint8_t)errno : 0, 0, 0);
        return;

      case CMD_FS_MKDIR:
        if (len < 1)
          {
            reply_reset(EINVAL, 0, 0);
            return;
          }

        ret = fs_build_path(payload, len, path, sizeof(path));
        if (ret < 0)
          {
            reply_reset((uint8_t)-ret, 0, 0);
            return;
          }

        /* xipfs has no directories.  Reporting the failure is better than
         * pretending: a host that later writes into that "directory" would
         * get a confusing error instead of an honest one.
         */

        ret = mkdir(path, 0777);
        reply_reset(ret < 0 ? (uint8_t)errno : 0, 0, 0);
        return;

      case CMD_FS_STAT:
        if (len < 1)
          {
            reply_reset(EINVAL, 0, 0);
            return;
          }

        ret = fs_build_path(payload, len, path, sizeof(path));
        if (ret < 0)
          {
            reply_reset((uint8_t)-ret, 0, 0);
            return;
          }

        ret = stat(path, &st);
        if (ret < 0)
          {
            reply_reset((uint8_t)errno, 0, 0);
            return;
          }

        reply_reset(0, (uint32_t)st.st_size,
                    S_ISDIR(st.st_mode) ? FS_FLAG_DIR : 0);
        return;

      default:
        reply_reset(EINVAL, 0, 0);
        break;
    }
}

/****************************************************************************
 * Name: fs_execute
 ****************************************************************************/

static void fs_execute(uint8_t cmd, FAR const uint8_t *payload,
                       uint8_t len, uint8_t seq)
{
  s_active_seq = seq;

  fs_execute_inner(cmd, payload, len);

  /* Publish.  The seq goes out before the length, and the length is what tells
   * the ISR a reply exists, so a reader either sees nothing or sees a complete
   * reply carrying the seq of the command that produced it.
   *
   * This must happen before the control transfer is released below: the host
   * issues its GET_REPORT the instant its WriteFile() returns, and if the
   * reply were still being written the host would read a half-built one.
   */

  s_reply_seq = s_active_seq;
  s_reply_len = s_pending_len;

  /* Release the SET_REPORT that was held open for this command.  Until now
   * the host's WriteFile() has not returned, so it cannot have sent anything
   * else.  -EINVAL means the host reset or re-enumerated while this was
   * running, which is a normal race and needs no recovery here.
   */

  hiddev_deferredreply();
}

/****************************************************************************
 * Name: fs_worker
 ****************************************************************************/

static int fs_worker(int argc, FAR char *argv[])
{
  for (; ; )
    {
      struct fsreq_s req;

      while (nxsem_wait_uninterruptible(&s_work) < 0)
        {
        }

      /* Drain the queue.  A partly-filled queue at wakeup is normal: the
       * semaphore counts commands, not batches.
       */

      for (; ; )
        {
          irqstate_t flags = enter_critical_section();

          if (s_qtail == s_qhead)
            {
              leave_critical_section(flags);
              break;
            }

          req = s_queue[s_qtail];
          s_qtail = (s_qtail + 1) % FS_QUEUE_LEN;
          leave_critical_section(flags);

          fs_execute(req.cmd, req.payload, req.len, req.seq);
        }
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_fscmd_is_fs
 ****************************************************************************/

bool rp23xx_fscmd_is_fs(uint8_t cmd)
{
  return cmd >= CMD_FS_FIRST && cmd <= CMD_FS_LAST;
}

/****************************************************************************
 * Name: rp23xx_fscmd_submit
 *
 * Description:
 *   Called from the SET_REPORT interrupt.  Copies the frame into the queue
 *   and wakes the worker.  Returns -ENOMEM if the queue is full, which the
 *   host will see as "no reply" and can retry.
 *
 ****************************************************************************/

int rp23xx_fscmd_submit(uint8_t cmd, uint8_t seq,
                        FAR const uint8_t *payload, uint8_t len)
{
  irqstate_t flags;
  uint32_t next;

  if (len > sizeof(s_queue[0].payload))
    {
      return -EINVAL;
    }

  flags = enter_critical_section();
  next = (s_qhead + 1) % FS_QUEUE_LEN;

  if (next == s_qtail)
    {
      leave_critical_section(flags);
      return -ENOMEM;
    }

  s_queue[s_qhead].cmd = cmd;
  s_queue[s_qhead].seq = seq;
  s_queue[s_qhead].len = len;
  memcpy(s_queue[s_qhead].payload, payload, len);
  s_qhead = next;
  leave_critical_section(flags);

  nxsem_post(&s_work);
  return 0;
}

/****************************************************************************
 * Name: rp23xx_fscmd_fill_reply
 *
 * Description:
 *   Called from the GET_REPORT interrupt.  Copies the published reply into
 *   the uplink frame at byte 8.  Returns 0 when nothing is ready, which is
 *   the host's cue to poll again.
 *
 ****************************************************************************/

uint32_t rp23xx_fscmd_fill_reply(FAR uint8_t *buffer, size_t maxlen,
                                 FAR uint8_t *seq)
{
  irqstate_t flags;
  uint32_t n = s_reply_len;

  if (n == 0)
    {
      return 0;
    }

  *seq = s_reply_seq;

  if (n > maxlen)
    {
      n = (uint32_t)maxlen;
    }

  flags = enter_critical_section();
  memcpy(buffer, s_reply, n);
  s_reply_len = 0;
  leave_critical_section(flags);

  return n;
}

/****************************************************************************
 * Name: rp23xx_fscmd_reset
 ****************************************************************************/

void rp23xx_fscmd_reset(void)
{
  irqstate_t flags;

  fs_close_current();
  s_xfer = 0;

  flags = enter_critical_section();
  s_reply_len = 0;
  s_reply_seq = 0;
  s_qhead = 0;
  s_qtail = 0;
  leave_critical_section(flags);
}

/****************************************************************************
 * Name: rp23xx_fscmd_start
 ****************************************************************************/

int rp23xx_fscmd_start(void)
{
  int ret;

  s_qhead    = 0;
  s_qtail    = 0;
  s_reply_len = 0;
  nxsem_init(&s_work, 0, 0);

  ret = kthread_create("fscmd", FS_WORKER_PRIO, FS_WORKER_STACK,
                       fs_worker, NULL);
  if (ret < 0)
    {
      _err("ERROR: failed to start the FS worker: %d\n", ret);
      return ret;
    }

  return OK;
}

#endif /* CONFIG_USBHIDDEV && CONFIG_USBHIDDEV_COMPOSITE */
