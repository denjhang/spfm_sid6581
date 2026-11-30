/****************************************************************************
 * boards/arm/rp23xx/common/src/rp23xx_heartbeat.c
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

/* Heartbeat on the onboard LED (GPIO25 on the Pico 2).
 *
 * The bare-metal firmware blinks this pin every 500 ms and it is the first
 * thing anyone looks at when the board "seems dead" - a steady eye-level
 * answer to "is it running at all", which no log line gives you when the
 * console is USB and USB is what broke.
 *
 * This does not go through /dev/gpio.  CONFIG_DEV_GPIO would add a char
 * device, an ioexpander registration and a second thread for a result that
 * is one SIO register write; the pin is already ours (CONFIG_ARCH_LEDS only
 * touches it at boot and on panic), so a direct write is both smaller and
 * more predictable.  Nothing here can block, fail or be starved by the
 * scheduler: 500 ms is four orders of magnitude longer than any interrupt
 * blackout the flash driver produces.
 *
 * Deliberately a separate thread from usbguard: if the USB guard itself is
 * wedged, the heartbeat stopping is the signal, not a shared failure.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

#include <nuttx/kthread.h>
#include <nuttx/debug.h>

#include <arch/board/board.h>

#include "rp23xx_gpio.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Same half period as the bare-metal firmware.  Fast enough to read as a
 * heartbeat, slow enough that it costs nothing.
 */

#define HEARTBEAT_HALF_MS   500
#define HEARTBEAT_PRIO      90
#define HEARTBEAT_STACK     1024

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int rp23xx_heartbeat_thread(int argc, FAR char *argv[])
{
  bool on = false;

  for (; ; )
    {
      on = !on;
      rp23xx_gpio_put(BOARD_GPIO_LED_PIN, on);
      usleep(HEARTBEAT_HALF_MS * 1000);
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: rp23xx_heartbeat_start
 *
 * Description:
 *   Configure the LED pin as an output and start the blinker.  Called once
 *   from the board bringup.
 *
 ****************************************************************************/

int rp23xx_heartbeat_start(void)
{
  int ret;

  rp23xx_gpio_init(BOARD_GPIO_LED_PIN);
  rp23xx_gpio_setdir(BOARD_GPIO_LED_PIN, true);
  rp23xx_gpio_put(BOARD_GPIO_LED_PIN, false);

  ret = kthread_create("heartbeat", HEARTBEAT_PRIO, HEARTBEAT_STACK,
                       rp23xx_heartbeat_thread, NULL);
  if (ret < 0)
    {
      _err("ERROR: failed to start the heartbeat: %d\n", ret);
    }

  return ret;
}
