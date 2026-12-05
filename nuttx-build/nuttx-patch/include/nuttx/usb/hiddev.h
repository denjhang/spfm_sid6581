/****************************************************************************
 * include/nuttx/usb/hiddev.h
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

#ifndef __INCLUDE_NUTTX_USB_HIDDEV_H
#define __INCLUDE_NUTTX_USB_HIDDEV_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <nuttx/usb/usbdev.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The maximum size of one report, in either direction.  A HID interrupt
 * endpoint on a full-speed device tops out at 64 bytes, which is exactly the
 * RPFM frame size.
 */

#ifndef CONFIG_USBHIDDEV_BUFSIZE
#  define CONFIG_USBHIDDEV_BUFSIZE 64
#endif

/* Endpoint indices into struct usbdev_devinfo_s.epno[].
 *
 * One endpoint only.  This mirrors the bare-metal firmware, which ships
 * TinyUSB's TUD_HID_DESCRIPTOR(): one interrupt IN endpoint and nothing else.
 * Output reports arrive as SET_REPORT control transfers on EP0, which is the
 * path TinyUSB serves from tud_hid_set_report_cb().  A second (interrupt OUT)
 * endpoint is what made the first NuttX attempt fail to enumerate.
 */

#define HIDDEV_EP_INTIN_IDX   0
#define HIDDEV_NENDPOINTS     1

/* What this class contributes to a composite device */

#define HIDDEV_NINTERFACES    1
#define HIDDEV_NSTRIDS        1

#define HIDDEV_CONFIGID       1
#define HIDDEV_CONFIGIDNONE   0

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Application callbacks.  rxreport() runs in the EP0 SETUP path (an
 * interrupt handler), from SET_REPORT.  It must be short and must not block,
 * allocate, or take a mutex.
 *
 * getreport() runs in the same context, serving GET_REPORT(Input).
 */

struct hiddev_ops_s
{
  /* One downlink report arrived.  The driver has already stripped the report
   * ID byte if the host sent one, so buf holds the report payload itself.
   *
   * Return 0 to finish the control transfer immediately, or 1 to hold its
   * status stage.  A held transfer is released by hiddev_deferredreply();
   * until then the host's HidD_SetOutputReport()/WriteFile() has not
   * returned, so it cannot issue a second transfer.  A command that takes
   * an unbounded time - a flash erase, a file write - therefore looks atomic
   * from the host's side, which is exactly how the polled bare-metal
   * firmware behaved.
   *
   * This is the deferral usbmsc_setup() performs for Bulk-Only Mass Storage
   * Reset; usbmsc_deferredresponse() in drivers/usbdev/usbmsc.c is the
   * reference implementation, and the reason is the same there: the work
   * happens on a worker thread and blocking the EP0 interrupt would
   * deadlock the kernel.
   */

  CODE int (*rxreport)(FAR const uint8_t *buf, size_t len);

  /* The host asked for an input report.  Fill buf with up to maxlen bytes
   * and return the number written.  A negative return stalls the request.
   */

  CODE ssize_t (*getreport)(FAR uint8_t *buf, size_t maxlen);

  /* RPFM-UPLINK-IN-ENDPOINT：连续上行。NULL 表示这个类没有连续数据，行为与原版
   * 完全一致。
   *
   * getreport() 走 EP0（命令/回执，频率极低）；这个走**中断 IN**，
   * SET_CONFIGURATION 之后由端点自时钟地连续送。
   *
   * 为什么必须分开：EP0 在这块板子上 4.5k~26k 次控制传输之后会丢完成
   * 中断，之后每次都要等满 5 秒超时（实测 2026-12-05）。投屏的数据
   * 速率（几百份/秒）正好能踩到它。中断 IN 不经过 EP0。
   *
   * 在**中断上下文**调用：实现必须只做 memcpy / 读共享内存，不许
   * 分配、不许睡眠、不许拿互斥锁。返回写进 buf 的字节数；返回 0 会
   * 让端点空一拍，实现应当始终返回一份报告（哪怕只有状态帧头）。
   */

  CODE ssize_t (*stream)(FAR uint8_t *buf, size_t maxlen);

  /* The host configured or deconfigured the device.  Useful for resetting
   * protocol state so a reconnect starts clean.  NULL is allowed.
   */

  CODE void (*configured)(bool on);
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#if defined(__cplusplus)
extern "C"
{
#endif

struct composite_devdesc_s;

/* Install the application callbacks.  Must be called before the device is
 * connected (that is, before hiddev_initialize() or before
 * board_composite_connect() runs).
 */

int hiddev_register(FAR const struct hiddev_ops_s *ops);

/* Complete a SET_REPORT whose rxreport() returned 1.  Task context.
 *
 * Clears the held flag and submits the zero-length status stage under a
 * critical section, so it cannot race a SETUP that EP0 was not accepting
 * anyway.  Returns OK, -EINVAL when nothing is waiting (the host reset or
 * re-enumerated while the worker was busy - a normal race, not an error),
 * or -ENODEV before the device is bound.
 */

int hiddev_deferredreply(void);

/* Descriptor helpers, used by the composite glue and by hiddev.c itself.
 * They are declared here because the configuration descriptor of a composite
 * member is assembled by the composite core.
 */

struct usb_epdesc_s;
struct usb_strdesc_s;

int  hiddev_copy_epdesc(bool in, FAR struct usb_epdesc_s *epdesc,
                        FAR struct usbdev_devinfo_s *devinfo);
int  hiddev_mkstrdesc(uint8_t id, FAR struct usb_strdesc_s *strdesc);
int16_t hiddev_mkcfgdesc(FAR uint8_t *buf,
                         FAR struct usbdev_devinfo_s *devinfo,
                         uint8_t speed, uint8_t type);
int  hiddev_getreportdesc(FAR const uint8_t **desc);

#ifdef CONFIG_USBHIDDEV_COMPOSITE

/* Fill in the composite-device template.  The board then overrides
 * classobject / uninitialize / ifnobase / minor / strbase / epno[].
 */

void hiddev_get_composite_devdesc(FAR struct composite_devdesc_s *dev);

int hiddev_classobject(int minor,
                       FAR struct usbdev_devinfo_s *devinfo,
                       FAR struct usbdevclass_driver_s **classdev);

void hiddev_uninitialize(FAR struct usbdevclass_driver_s *classdev);

#else

/* Standalone, non-composite HID device. */

int hiddev_initialize(int minor, FAR void **handle);

#endif

#if defined(__cplusplus)
}
#endif

#endif /* __INCLUDE_NUTTX_USB_HIDDEV_H */
