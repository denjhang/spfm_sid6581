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
#include <nuttx/kthread.h>
#include <nuttx/board.h>
#include <nuttx/debug.h>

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

/* board_reset(3) is the BOOTSEL request in rp23xx_reset.c */

#define USBGUARD_STATUS_BOOTSEL  3

/****************************************************************************
 * Private Data
 ****************************************************************************/

static volatile bool g_usbguard_enumerated;
static volatile bool g_usbguard_bootsel;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int rp23xx_usbguard_thread(int argc, FAR char *argv[])
{
  int waited_ms = 0;

  for (; ; )
    {
      if (g_usbguard_bootsel)
        {
          /* Requested over the HID channel.  The console is about to vanish,
           * so there is nothing to log to; the reboot is the reply.
           */

          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (!g_usbguard_enumerated &&
          waited_ms >= USBGUARD_TIMEOUT_S * 1000)
        {
          _err("USB did not enumerate in %d s - rebooting to BOOTSEL\n",
               USBGUARD_TIMEOUT_S);
          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      usleep(USBGUARD_POLL_MS * 1000);
      waited_ms += USBGUARD_POLL_MS;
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
