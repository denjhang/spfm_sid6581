/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_usbguard.c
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

/* Two escape hatches, so a broken USB descriptor stack never needs a human
 * to hold a button.
 *
 * The whole console is USB (CONFIG_CDCACM_CONSOLE + CONFIG_NSH_USBCONSOLE).
 * If the composite descriptor fails to enumerate, the board is alive and
 * running but unreachable: no NSH, no `reboot bootloader`, no way to replace
 * the firmware except a physical BOOTSEL press.  That happened once already.
 *
 *   1. Boot timeout.  A low-priority kernel thread waits USBGUARD_TIMEOUT_S
 *      for the HID class to report itself configured - which only happens
 *      after the host has fetched the configuration descriptor and issued
 *      SET_CONFIGURATION, i.e. after enumeration actually succeeded.  If it
 *      never happens, the board resets itself into BOOTSEL.
 *
 *   2. Remote request.  CMD_BOOTSEL arriving on the RPFM HID channel sets a
 *      flag; the same thread sees it and resets into BOOTSEL.  This is the
 *      hands-free flashing path that works even when CDC is broken, as long
 *      as HID enumerated.
 *
 * Both land in the ROM's BOOTSEL mode, where the host sees the RPI-RP2
 * mass-storage drive and can drop a known-good uf2 with a plain file copy.
 *
 * The thread never exits.  It is priority 90 with a 2 KB stack and sleeps
 * 500 ms at a time, so it costs nothing.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <nuttx/kthread.h>
#include <nuttx/board.h>
#include <nuttx/debug.h>
#include <nuttx/timers/watchdog.h>

#include <spawn.h>

#if defined(CONFIG_USBHIDDEV_COMPOSITE) && defined(CONFIG_BOARDCTL_RESET)

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* How long to wait for the host to finish enumerating.  Windows takes well
 * under a second; twenty seconds is slack for a hub reset storm or a slow
 * hub, and still short enough that a broken image does not sit there
 * looking like a dead board.
 */

#define USBGUARD_TIMEOUT_S   20
#define USBGUARD_POLL_MS     500

/* Hardware watchdog.  A deadlocked USB stack is indistinguishable from a
 * working one over the wire - the device still enumerates, it simply stops
 * answering - so the only way the board recovers on its own is to notice that
 * this thread stopped running.
 *
 * Ten seconds is chosen against the longest legitimate interrupt blackout:
 * rp23xx_flash_mtd.c disables interrupts around one 4 KB sector erase, which
 * is a few tens of milliseconds.  Anything within two orders of magnitude of
 * that is still safe, so the value is about how fast a hang should be fixed,
 * not about margins.
 */

#define USBGUARD_WDT_TIMEOUT_MS  10000
#define USBGUARD_WDT_KICK_MS     1000

/* board_reset(3) is the BOOTSEL request in rp23xx_reset.c */

/* ui auto-start + reset forensics, see nuttx-patch/rp23xx_ui_autostart.py */
#define USBGUARD_STATUS_BOOTSEL  3

/* Auto-start of the display application.
 *
 * The app is an ELF on the littlefs volume, started exactly the way NSH would
 * start it.  Two details matter:
 *
 *   - The volume may not be mounted yet when the guard first wakes up; the
 *     mount happens later in the boot.  So the spawn is retried, not attempted
 *     once.  USBGUARD_SPAWN_RETRY_MS is deliberately slow: a failure is normal
 *     during the first second and there is no point hammering it.
 *
 *   - posix_spawn() is not reentrant from a thread that already holds the
 *     heap.  It is called here from a 2 KB kernel thread with nothing else
 *     going on, so that is fine.
 */

#define USBGUARD_APP_PATH        "/mnt/xipfs/oled_ui"
#define USBGUARD_APP_ARGV0       "oled_ui"

/* Start-up rotation.  The panel is mounted sideways in this build, so the UI
 * comes up rotated.  Rotation is not persisted yet (see
 * docs/NuttX_屏幕应用_使用说明.md 3.4b); when it is, this argument goes away
 * and the stored value is used instead. */

#define USBGUARD_APP_ROT         "--rot=90"
/* mirror auto-start, see nuttx-patch/rp23xx_mirror_autostart.py */
#define USBGUARD_MIRROR_PATH     "/mnt/xipfs/mirror"
#define USBGUARD_SPAWN_RETRY_MS  500
#define USBGUARD_SPAWN_GIVEUP_MS 60000

/* Reset forensics.
 *
 * POWMAN_SCRATCH survives every reset type on this chip (measured), unlike
 * CHIP_RESET which reads POR after a watchdog reset.  Writing a rolling
 * counter here costs two stores per tick and answers the question the
 * console cannot: was this thread still running when the board went down?
 *
 * SCRATCH0: heartbeat, incremented every loop
 * SCRATCH1: milliseconds the previous iteration actually took (should be 500)
 * SCRATCH2: bit0 = USB enumerated, bit1 = app spawn attempted, bit2 = app ok
 */

#define RP23XX_POWMAN_BASE       0x40100000u
#define USBGUARD_SCR_HEARTBEAT   (RP23XX_POWMAN_BASE + 0xb0u)
#define USBGUARD_SCR_GAP         (RP23XX_POWMAN_BASE + 0xb4u)
#define USBGUARD_SCR_FLAGS       (RP23XX_POWMAN_BASE + 0xb8u)

#define USBGUARD_FLAG_ENUMERATED (1u << 0)
#define USBGUARD_FLAG_SPAWNED    (1u << 1)
#define USBGUARD_FLAG_RUNNING    (1u << 2)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static volatile bool g_usbguard_enumerated;
static volatile bool g_usbguard_bootsel;

static void usbguard_scratch(uint32_t hb, uint32_t gap, uint32_t flags)
{
  *(volatile uint32_t *)USBGUARD_SCR_HEARTBEAT = hb;
  *(volatile uint32_t *)USBGUARD_SCR_GAP       = gap;
  *(volatile uint32_t *)USBGUARD_SCR_FLAGS     = flags;
}

/* Start the display app.  Returns 0 on success, a negative errno otherwise.
 * The pid is not tracked: the app is expected to run for the lifetime of the
 * boot, and if it dies NSH is still there.  Keeping a pid would only add
 * bookkeeping that starts a second instance if the first one exits normally.
 */

static int usbguard_spawn_app(void)
{
  char *argv[3];

  argv[0] = (char *)USBGUARD_APP_ARGV0;
  argv[1] = (char *)USBGUARD_APP_ROT;
  argv[2] = NULL;

  /* NULL actions and NULL envp: posix_spawn() falls back to environ when
   * envp is NULL (libs/libc/spawn), which is exactly what NSH would pass. */

  return posix_spawn(NULL, USBGUARD_APP_PATH, NULL, NULL, argv, NULL);
}

/* Start the mirror consumer.  Optional: if it fails the UI still runs, the
 * host just receives no frame chunks.
 */

static int usbguard_spawn_mirror(void)
{
  char *argv[2];

  argv[0] = (char *)"mirror";
  argv[1] = NULL;

  return posix_spawn(NULL, USBGUARD_MIRROR_PATH, NULL, NULL, argv, NULL);
}

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int rp23xx_usbguard_thread(int argc, FAR char *argv[])
{
  int waited_ms = 0;
  int wdtfd = -1;
  bool app_started = false;
  int app_retry_at = 0;

  /* Arm the hardware watchdog.  If this thread ever stops running - a
   * deadlocked driver, a wedged interrupt, an infinite loop in a worker -
   * the chip resets on its own instead of sitting there enumerated but mute.
   * That is the difference between "unplug and reflash" and "wait ten
   * seconds".
   */

#ifdef CONFIG_WATCHDOG
  wdtfd = open(CONFIG_WATCHDOG_DEVPATH, O_RDONLY);
  if (wdtfd < 0)
    {
      _err("usbguard: no %s, running without a watchdog\n",
           CONFIG_WATCHDOG_DEVPATH);
    }
  else
    {
      int timeout = USBGUARD_WDT_TIMEOUT_MS;

      if (ioctl(wdtfd, WDIOC_SETTIMEOUT, (unsigned long)timeout) < 0 ||
          ioctl(wdtfd, WDIOC_START, 0) < 0)
        {
          _err("usbguard: watchdog setup failed, closing it\n");
          close(wdtfd);
          wdtfd = -1;
        }
    }
#endif

  for (; ; )
    {
      uint32_t hb    = (uint32_t)(waited_ms / USBGUARD_POLL_MS);
      uint32_t flags = 0;

      if (g_usbguard_enumerated)
        {
          flags |= USBGUARD_FLAG_ENUMERATED;
        }

      /* app_started 是**持久**状态，必须每拍都体现在 flags 里。
       * 第一版把它写在 spawn 分支内部，于是只成功那一拍有标志，
       * 之后又变回 0x01 —— 复位后读 SCRATCH 会误以为界面从未启动过。 */

      if (app_started)
        {
          flags |= USBGUARD_FLAG_SPAWNED | USBGUARD_FLAG_RUNNING;
        }

      if (g_usbguard_bootsel)
        {
          /* Requested over the HID channel.  The console is about to vanish,
           * so there is nothing to log to; the reboot is the reply.
           */

          usbguard_scratch(hb, USBGUARD_POLL_MS, flags);

          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (!g_usbguard_enumerated &&
          waited_ms >= USBGUARD_TIMEOUT_S * 1000)
        {
          _err("USB did not enumerate in %d s - rebooting to BOOTSEL\n",
               USBGUARD_TIMEOUT_S);
          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (g_usbguard_enumerated && !app_started &&
          waited_ms >= app_retry_at)
        {
          int ret = usbguard_spawn_app();

          app_retry_at = waited_ms + USBGUARD_SPAWN_RETRY_MS;

          if (ret == 0)
            {
              /* 界面起来就顺手起投屏消费者。它失败不影响 UI —— 投屏是
               * 可选的，只是主机收不到画面。开机就起是为了让主机不必先
               * 开串口跑一遍 runelf（那样 DTR 一掉就把进程带走）。
               */

              if (usbguard_spawn_mirror() != 0)
                {
                  _err("usbguard: mirror spawn failed\n");
                }

              app_started = true;
            }
          else if (waited_ms >= USBGUARD_SPAWN_GIVEUP_MS)
            {
              /* After a minute, stop trying.  NSH still works, and the
               * console stays readable instead of filling with one line per
               * half second forever.
               */

              app_started = true;
              _err("usbguard: %s failed for %d s, giving up (%d)\n",
                   USBGUARD_APP_PATH, USBGUARD_SPAWN_GIVEUP_MS / 1000, ret);
            }
        }

      usbguard_scratch(hb, USBGUARD_POLL_MS, flags);

      usleep(USBGUARD_POLL_MS * 1000);
      waited_ms += USBGUARD_POLL_MS;

#ifdef CONFIG_WATCHDOG
      if (wdtfd >= 0 && (waited_ms % USBGUARD_WDT_KICK_MS) < USBGUARD_POLL_MS)
        {
          ioctl(wdtfd, WDIOC_KEEPALIVE, 0);
        }
#endif
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_usbguard_enumerated
 *
 * Description:
 *   Called from the HID class' configured(true) callback, i.e. from the USB
 *   interrupt path the moment SET_CONFIGURATION completes.  Disarms the boot
 *   timeout.
 *
 ****************************************************************************/

void rp23xx_usbguard_enumerated(void)
{
  g_usbguard_enumerated = true;
  *(volatile uint32_t *)USBGUARD_SCR_FLAGS |= USBGUARD_FLAG_ENUMERATED;
}

/****************************************************************************
 * Name: rp23xx_usbguard_request_bootsel
 *
 * Description:
 *   Ask for a reset into BOOTSEL.  Safe to call from an interrupt handler
 *   (the HID SET_REPORT path); the guard thread does the actual reset a
 *   fraction of a second later, so the control transfer that carried the
 *   command is allowed to complete first.
 *
 ****************************************************************************/

void rp23xx_usbguard_request_bootsel(void)
{
  g_usbguard_bootsel = true;
}

/****************************************************************************
 * Name: rp23xx_usbguard_start
 ****************************************************************************/

int rp23xx_usbguard_start(void)
{
  int ret;

  g_usbguard_enumerated = false;
  g_usbguard_bootsel    = false;

  ret = kthread_create("usbguard", 90, 2048,
                       rp23xx_usbguard_thread, NULL);
  if (ret < 0)
    {
      _err("ERROR: failed to start the USB guard: %d\n", ret);
    }

  return ret;
}

#endif /* CONFIG_USBHIDDEV_COMPOSITE && CONFIG_BOARDCTL_RESET */
