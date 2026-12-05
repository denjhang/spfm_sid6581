/****************************************************************************
 * drivers/usbdev/hiddev_desc.c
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

/* Descriptors for the HID device class.
 *
 * These are a byte-for-byte copy of what the bare-metal RP2350 firmware ships
 * through TinyUSB (rp2350/src/usb_descriptors.c), which is the combination
 * Windows has enumerated on this exact board for a year:
 *
 *   TUD_HID_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_NONE,
 *                      sizeof(desc_hid_report), 0x83,
 *                      CFG_TUD_HID_EP_BUFSIZE, 5)
 *
 *   => one interface, iInterface = 0, subclass/protocol 0,
 *      HID 1.11 descriptor, and exactly ONE interrupt IN endpoint with
 *      bInterval = 5.
 *
 * There is no interrupt OUT endpoint, and that is deliberate - adding one is
 * how the first NuttX attempt broke enumeration.  Output reports reach the
 * device through the control pipe (SET_REPORT on EP0), which is what the host
 * side has always done; it is the same path TinyUSB's
 * hidd_control_xfer_cb() -> tud_hid_set_report_cb() takes.
 *
 * The report descriptor is TinyUSB's TUD_HID_REPORT_DESC_GENERIC_INOUT(64):
 * a vendor usage page with one 64-byte Input and one 64-byte Output report,
 * which is exactly the shape of an RPFM frame.  There is deliberately no
 * Report ID item, so Windows uses the "report ID 0" convention: the 65-byte
 * buffer it passes starts with a zero byte that the HID class driver strips
 * before the 64-byte frame reaches the endpoint.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/usb/usb.h>
#include <nuttx/usb/hid.h>
#include <nuttx/usb/hiddev.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HIDDEV_REPORTDESC_LEN  34

/* Configuration descriptor pieces this class emits.  One interface, one HID
 * descriptor, one interrupt IN endpoint - no more, matching TinyUSB.
 */

#define HIDDEV_IFDESC_LEN    USB_SIZEOF_IFDESC
#define HIDDEV_HIDDESC_LEN   9

/* USB class code for HID */

#define HIDDEV_CLASSID          USB_CLASS_HID

/* HID class specification release 1.11, and the polling interval TinyUSB
 * uses (bInterval = 5, i.e. 5 ms at full speed).
 */

#define HIDDEV_VERSION          0x0111
/* 1 ms，不是原来那个 5 ms。RPFM-UPLINK-IN-ENDPOINT
 *
 * 上行现在走中断 IN：主机的读速率就是 bInterval。
 *   5 ms ⇒ 200 份/s ⇒ 54 chunk 一帧 ⇒ 只有 3.7 屏/s（比原来还慢）
 *   1 ms ⇒ 1000/s   ⇒ 约 18 屏/s
 * 全速设备的中断端点允许 1 ms。 */
#define HIDDEV_BINTERVAL        1

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Vendor page, 64-byte input, 64-byte output - identical to
 * TUD_HID_REPORT_DESC_GENERIC_INOUT(64).
 */

static const uint8_t g_reportdesc[HIDDEV_REPORTDESC_LEN] =
{
  0x06, 0x00, 0xff,        /* Usage Page (Vendor Defined 0xFF00) */
  0x09, 0x01,              /* Usage (0x01) */
  0xa1, 0x01,              /* Collection (Application) */
  0x09, 0x02,              /*   Usage (0x02) */
  0x15, 0x00,              /*   Logical Minimum (0) */
  0x26, 0xff, 0x00,        /*   Logical Maximum (255) */
  0x75, 0x08,              /*   Report Size (8) */
  0x95, 0x40,              /*   Report Count (64) */
  0x81, 0x02,              /*   Input (Data,Var,Abs) */
  0x09, 0x03,              /*   Usage (0x03) */
  0x15, 0x00,              /*   Logical Minimum (0) */
  0x26, 0xff, 0x00,        /*   Logical Maximum (255) */
  0x75, 0x08,              /*   Report Size (8) */
  0x95, 0x40,              /*   Report Count (64) */
  0x91, 0x02,              /*   Output (Data,Var,Abs) */
  0xc0                     /* End Collection */
};

/* Index 0 of the class' string range is the HID interface name */

static const char *g_ifname[1] =
{
  "RPFM Command"
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: hiddev_copy_epdesc
 *
 * Description:
 *   Fill in the interrupt IN endpoint descriptor.  There is only one
 *   endpoint in this class, so the `in` argument exists purely to mirror the
 *   cdcacm_copy_epdesc() signature the composite code expects.
 *
 ****************************************************************************/

int hiddev_copy_epdesc(bool in, FAR struct usb_epdesc_s *epdesc,
                       FAR struct usbdev_devinfo_s *devinfo)
{
  int len = sizeof(struct usb_epdesc_s);

  if (epdesc == NULL)
    {
      return len;
    }

  epdesc->len             = USB_SIZEOF_EPDESC;
  epdesc->type            = USB_DESC_TYPE_ENDPOINT;
  epdesc->addr            = (uint8_t)(USB_DIR_IN |
                              devinfo->epno[HIDDEV_EP_INTIN_IDX]);
  epdesc->attr            = USB_EP_ATTR_XFER_INT;
  epdesc->mxpacketsize[0] = LSBYTE(CONFIG_USBHIDDEV_BUFSIZE);
  epdesc->mxpacketsize[1] = MSBYTE(CONFIG_USBHIDDEV_BUFSIZE);
  epdesc->interval        = HIDDEV_BINTERVAL;

  UNUSED(in);

  return len;
}

/****************************************************************************
 * Name: hiddev_mkstrdesc
 *
 * Description:
 *   Build string descriptor `id`.  In a composite device `id` is already
 *   relative to this class' strbase.
 *
 ****************************************************************************/

int hiddev_mkstrdesc(uint8_t id, FAR struct usb_strdesc_s *strdesc)
{
  FAR const char *str;
  FAR uint8_t *dest;
  size_t len;
  size_t i;

  if (id < 1 || id > HIDDEV_NSTRIDS)
    {
      return -EINVAL;
    }

  str = g_ifname[id - 1];
  len = strlen(str);

  if (strdesc != NULL)
    {
      dest = (FAR uint8_t *)(strdesc + 1);

      for (i = 0; i < len; i++)
        {
          dest[2 * i]     = (uint8_t)str[i];
          dest[2 * i + 1] = 0;
        }

      strdesc->len  = (uint8_t)(2 * len + 2);
      strdesc->type = USB_DESC_TYPE_STRING;
    }

  return (int)(2 * len + 2);
}

/****************************************************************************
 * Name: hiddev_mkcfgdesc
 *
 * Description:
 *   Emit this class' contribution to the configuration descriptor: one
 *   interface, one HID descriptor and one interrupt IN endpoint.  In a
 *   composite device the outer configuration descriptor is supplied by the
 *   composite logic, so only the members below are written.
 *
 ****************************************************************************/

int16_t hiddev_mkcfgdesc(FAR uint8_t *buf,
                         FAR struct usbdev_devinfo_s *devinfo,
                         uint8_t speed, uint8_t type)
{
  FAR struct usb_ifdesc_s  *ifdesc;
  FAR struct usbhid_descriptor_s *hid;
  int16_t len;

  UNUSED(speed);

  if (type == USB_DESC_TYPE_OTHERSPEEDCONFIG)
    {
      /* Full speed only; nothing to vary */
    }

  len = HIDDEV_IFDESC_LEN + HIDDEV_HIDDESC_LEN + USB_SIZEOF_EPDESC;

  if (buf == NULL || devinfo == NULL)
    {
      return len;
    }

  /* Interface descriptor.  iif is 0, exactly like the TinyUSB build: the
   * interface has no string of its own, and Windows is happy with that.
   */

  ifdesc              = (FAR struct usb_ifdesc_s *)buf;
  ifdesc->len         = USB_SIZEOF_IFDESC;
  ifdesc->type        = USB_DESC_TYPE_INTERFACE;
  ifdesc->ifno        = (uint8_t)devinfo->ifnobase;
  ifdesc->alt         = 0;
  ifdesc->neps        = HIDDEV_NENDPOINTS;
  ifdesc->classid     = HIDDEV_CLASSID;
  ifdesc->subclass    = USBHID_SUBCLASS_NONE;
  ifdesc->protocol    = USBHID_PROTOCOL_NONE;
  ifdesc->iif         = 0;
  buf                += USB_SIZEOF_IFDESC;

  /* HID descriptor */

  hid                 = (FAR struct usbhid_descriptor_s *)buf;
  hid->len            = HIDDEV_HIDDESC_LEN;
  hid->type           = USBHID_DESCTYPE_HID;
  hid->hid[0]         = LSBYTE(HIDDEV_VERSION);
  hid->hid[1]         = MSBYTE(HIDDEV_VERSION);
  hid->country        = USBHID_COUNTRY_NONE;
  hid->ndesc          = 1;
  hid->classdesc      = USBHID_DESCTYPE_REPORT;
  hid->desclen[0]     = LSBYTE(HIDDEV_REPORTDESC_LEN);
  hid->desclen[1]     = MSBYTE(HIDDEV_REPORTDESC_LEN);
  buf                += HIDDEV_HIDDESC_LEN;

  /* Interrupt IN endpoint */

  buf += hiddev_copy_epdesc(true, (FAR struct usb_epdesc_s *)buf, devinfo);

  return len;
}

/****************************************************************************
 * Name: hiddev_getreportdesc
 *
 * Description:
 *   Hand out the report descriptor.  Separate from mkcfgdesc because it is
 *   fetched with GET_DESCRIPTOR(Report), not embedded in the config blob.
 *
 ****************************************************************************/

int hiddev_getreportdesc(FAR const uint8_t **desc)
{
  *desc = g_reportdesc;
  return HIDDEV_REPORTDESC_LEN;
}
