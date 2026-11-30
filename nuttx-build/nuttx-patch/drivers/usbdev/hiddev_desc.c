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

/* Descriptors for the HID device class.  The report descriptor is a vendor
 * usage page with one 64-byte Input and one 64-byte Output report - the shape
 * of an RPFM frame, and byte-for-byte the same as TinyUSB's
 * TUD_HID_REPORT_DESC_GENERIC_INOUT(64) so the host-side code that already
 * talks to the TinyUSB firmware keeps working unchanged.
 *
 * There is deliberately no Report ID item.  Windows then uses the "report ID
 * 0" convention: WriteFile() carries a 65-byte buffer whose first byte is 0
 * and is stripped before it reaches the endpoint, so the device sees exactly
 * the 64-byte frame.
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

/* Descriptor lengths for the configuration blob this class emits */

#define HIDDEV_IFDESC_LEN    USB_SIZEOF_IFDESC
#define HIDDEV_HIDDESC_LEN   9

/* USB class code for HID */

#define HIDDEV_CLASSID          USB_CLASS_HID

/* HID class specification release 1.11 */

#define HIDDEV_VERSION          0x0111

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Vendor page, 64-byte input, 64-byte output */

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
 *   Fill in an endpoint descriptor for this class.  Returns the descriptor
 *   length whether or not a buffer was given (the size probe idiom used by
 *   the rest of the USB device layer).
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

  epdesc->len           = USB_SIZEOF_EPDESC;
  epdesc->type          = USB_DESC_TYPE_ENDPOINT;
  epdesc->addr          = in ? (USB_DIR_IN | devinfo->epno[HIDDEV_EP_INTIN_IDX])
                             : (USB_DIR_OUT | devinfo->epno[HIDDEV_EP_INTOUT_IDX]);
  epdesc->attr          = USB_EP_ATTR_XFER_INT;
  epdesc->mxpacketsize[0] = LSBYTE(CONFIG_USBHIDDEV_BUFSIZE);
  epdesc->mxpacketsize[1] = MSBYTE(CONFIG_USBHIDDEV_BUFSIZE);
  epdesc->interval      = 1;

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
 *   interface, one HID descriptor, one interrupt IN and one interrupt OUT
 *   endpoint.  In a composite device the outer configuration descriptor is
 *   supplied by the composite logic, so only the members below are written.
 *
 ****************************************************************************/

int16_t hiddev_mkcfgdesc(FAR uint8_t *buf,
                         FAR struct usbdev_devinfo_s *devinfo,
                         uint8_t speed, uint8_t type)
{
  FAR struct usb_ifdesc_s  *ifdesc;
  FAR struct usbhid_descriptor_s *hid;
  int16_t len = 0;

  if (type == USB_DESC_TYPE_OTHERSPEEDCONFIG)
    {
      /* Full speed only; nothing to vary */
    }

  len = HIDDEV_IFDESC_LEN + 9 + 2 * USB_SIZEOF_EPDESC;

  if (buf == NULL || devinfo == NULL)
    {
      return len;
    }

  /* Interface descriptor */

  ifdesc              = (FAR struct usb_ifdesc_s *)buf;
  ifdesc->len         = USB_SIZEOF_IFDESC;
  ifdesc->type        = USB_DESC_TYPE_INTERFACE;
  ifdesc->ifno        = (uint8_t)devinfo->ifnobase;
  ifdesc->alt         = 0;
  ifdesc->neps        = HIDDEV_NENDPOINTS;
  ifdesc->classid     = HIDDEV_CLASSID;
  ifdesc->subclass    = USBHID_SUBCLASS_NONE;
  ifdesc->protocol    = USBHID_PROTOCOL_NONE;
  ifdesc->iif         = (uint8_t)(devinfo->strbase + 1);
  buf                += USB_SIZEOF_IFDESC;

  /* HID descriptor */

  hid                 = (FAR struct usbhid_descriptor_s *)buf;
  hid->len            = 9;
  hid->type           = USBHID_DESCTYPE_HID;
  hid->hid[0]         = LSBYTE(HIDDEV_VERSION);
  hid->hid[1]         = MSBYTE(HIDDEV_VERSION);
  hid->country        = USBHID_COUNTRY_NONE;
  hid->ndesc          = 1;
  hid->classdesc      = USBHID_DESCTYPE_REPORT;
  hid->desclen[0]     = LSBYTE(HIDDEV_REPORTDESC_LEN);
  hid->desclen[1]     = MSBYTE(HIDDEV_REPORTDESC_LEN);
  buf                += 9;

  /* Interrupt IN, then interrupt OUT */

  buf += hiddev_copy_epdesc(true, (FAR struct usb_epdesc_s *)buf, devinfo);
  buf += hiddev_copy_epdesc(false, (FAR struct usb_epdesc_s *)buf, devinfo);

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
