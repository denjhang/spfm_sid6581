/****************************************************************************
 * drivers/usbdev/hiddev.c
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

/* USB HID device class: one interrupt IN and one interrupt OUT endpoint, both
 * carrying opaque 64-byte reports.  The report descriptor declares a vendor
 * usage page with one 64-byte Input and one 64-byte Output report.
 *
 * Deliberately not a generic HID implementation: no report parser, no boot
 * protocol, no idle-rate emulation beyond storing the value.  What it does
 * implement is what a host actually exercises when it opens the device and
 * starts sending frames:
 *
 *   GET_DESCRIPTOR(Device/Config/String/HID/Report)
 *   SET_CONFIGURATION, GET_CONFIGURATION, SET_INTERFACE, GET_INTERFACE
 *   GET_REPORT(Input), SET_REPORT(Output), GET_IDLE, SET_IDLE,
 *   GET_PROTOCOL, SET_PROTOCOL
 *   interrupt OUT transfers, resubmitted from the completion callback
 *
 * The uplink is pulled rather than pushed: the host reads it with
 * GET_REPORT(Input) on EP0, which is exactly what the existing host code does
 * (HidD_GetInputReport).  That keeps the IN endpoint idle and, more to the
 * point, keeps the uplink free of "who owns the IN pipeline" state.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/types.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <debug.h>

#include <nuttx/arch.h>
#include <nuttx/kmalloc.h>
#include <nuttx/spinlock.h>
#include <sys/param.h>
#include <nuttx/usb/usb.h>
#include <nuttx/usb/usbdev.h>
#include <nuttx/usb/usbdev_trace.h>
#include <nuttx/usb/hid.h>
#include <nuttx/usb/hiddev.h>

#ifdef CONFIG_USBHIDDEV_COMPOSITE
#  include <nuttx/usb/composite.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HIDDEV_BUFSIZE   CONFIG_USBHIDDEV_BUFSIZE

#define HIDDEV_MKEPINTIN(d)  (USB_DIR_IN  | (d)->epno[HIDDEV_EP_INTIN_IDX])
#define HIDDEV_MKEPINTOUT(d) (USB_DIR_OUT | (d)->epno[HIDDEV_EP_INTOUT_IDX])

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct hiddev_dev_s;

struct hiddev_driver_s
{
  struct usbdevclass_driver_s    drvr;
  FAR struct hiddev_dev_s       *dev;
};

struct hiddev_dev_s
{
  struct usbdev_devinfo_s     devinfo;

  FAR struct usbdev_s        *usbdev;
  FAR struct usbdev_ep_s     *epintin;
  FAR struct usbdev_ep_s     *epintout;
  FAR struct usbdev_req_s    *ctrlreq;
  FAR uint8_t                *ctrlbuf;

  FAR struct usbdev_req_s    *outreq;
  FAR uint8_t                *outbuf;

  spinlock_t                  lock;
  uint8_t                     config;
  uint8_t                     idle;
  uint8_t                     protocol;
  volatile bool               outpending;
};

struct hiddev_alloc_s
{
  struct hiddev_dev_s    dev;
  struct hiddev_driver_s drvr;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int  hiddev_bind(FAR struct usbdevclass_driver_s *driver,
                        FAR struct usbdev_s *dev);
static void hiddev_unbind(FAR struct usbdevclass_driver_s *driver,
                          FAR struct usbdev_s *dev);
static int  hiddev_setup(FAR struct usbdevclass_driver_s *driver,
                         FAR struct usbdev_s *dev,
                         FAR const struct usb_ctrlreq_s *ctrl,
                         FAR uint8_t *dataout, size_t outlen);
static void hiddev_disconnect(FAR struct usbdevclass_driver_s *driver,
                              FAR struct usbdev_s *dev);

static int  hiddev_setconfig(FAR struct hiddev_dev_s *priv, uint8_t config);
static void hiddev_resetconfig(FAR struct hiddev_dev_s *priv);
static void hiddev_ep0incomplete(FAR struct usbdev_ep_s *ep,
                                 FAR struct usbdev_req_s *req);
static void hiddev_outcomplete(FAR struct usbdev_ep_s *ep,
                               FAR struct usbdev_req_s *req);
static int  hiddev_submit_out(FAR struct hiddev_dev_s *priv);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const struct hiddev_ops_s *g_hiddev_ops;

static const struct usbdevclass_driverops_s g_driverops =
{
  hiddev_bind,           /* bind */
  hiddev_unbind,         /* unbind */
  hiddev_setup,          /* setup */
  hiddev_disconnect,     /* disconnect */
  NULL,                  /* suspend */
  NULL,                  /* resume */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: hiddev_ep0incomplete
 ****************************************************************************/

static void hiddev_ep0incomplete(FAR struct usbdev_ep_s *ep,
                                 FAR struct usbdev_req_s *req)
{
  if (req->result || req->xfrd != req->len)
    {
      uinfo("EP0 result=%d xfrd=%u len=%u\n",
            req->result, (unsigned)req->xfrd, (unsigned)req->len);
    }
}

/****************************************************************************
 * Name: hiddev_submit_out
 *
 * Description:
 *   Arm the next interrupt OUT read.  Called from the completion handler and
 *   from setconfig, so it runs in interrupt context and must not block.
 *
 ****************************************************************************/

static int hiddev_submit_out(FAR struct hiddev_dev_s *priv)
{
  int ret;

  if (priv->outreq == NULL || priv->outpending)
    {
      return OK;
    }

  priv->outreq->len      = HIDDEV_BUFSIZE;
  priv->outreq->flags    = 0;
  priv->outreq->priv     = priv;
  priv->outreq->callback = hiddev_outcomplete;
  priv->outpending       = true;

  ret = EP_SUBMIT(priv->epintout, priv->outreq);
  if (ret < 0)
    {
      priv->outpending = false;
      uerr("ERROR: EP_SUBMIT failed: %d\n", ret);
    }

  return ret;
}

/****************************************************************************
 * Name: hiddev_outcomplete
 *
 * Description:
 *   A report arrived on the interrupt OUT endpoint.  Hand it to the
 *   application and immediately re-arm.
 *
 ****************************************************************************/

static void hiddev_outcomplete(FAR struct usbdev_ep_s *ep,
                               FAR struct usbdev_req_s *req)
{
  FAR struct hiddev_dev_s *priv = (FAR struct hiddev_dev_s *)req->priv;

  priv->outpending = false;

  if (req->result == OK && req->xfrd > 0)
    {
      FAR const uint8_t *buf = req->buf;
      size_t len = req->xfrd;

      /* If the host sent a report ID it is the first byte.  This descriptor
       * has no Report ID item, so Windows prepends a zero and strips nothing
       * on the way back; drop it here so the application always sees the
       * frame starting at the command byte.
       */

      if (priv->outreq->xfrd == HIDDEV_BUFSIZE + 1 || buf[0] == 0x00)
        {
          /* Only strip when the length says there is an extra byte */

          if (priv->outreq->xfrd == HIDDEV_BUFSIZE + 1)
            {
              buf++;
              len--;
            }
        }

      if (g_hiddev_ops != NULL && g_hiddev_ops->rxreport != NULL)
        {
          g_hiddev_ops->rxreport(buf, len);
        }
    }

  /* Re-arm.  A short read (zero length) is not an error: the host may have
   * aborted the transfer, and we simply listen again.
   */

  hiddev_submit_out(priv);
}

/****************************************************************************
 * Name: hiddev_epconfigure
 ****************************************************************************/

static int hiddev_epconfigure(FAR struct usbdev_ep_s *ep, bool in,
                              bool last)
{
  struct usb_epdesc_s epdesc;

  if (ep == NULL)
    {
      return -EINVAL;
    }

  epdesc.len            = USB_SIZEOF_EPDESC;
  epdesc.type           = USB_DESC_TYPE_ENDPOINT;
  epdesc.addr           = (uint8_t)ep->eplog;
  epdesc.attr           = USB_EP_ATTR_XFER_INT;
  epdesc.mxpacketsize[0] = LSBYTE(HIDDEV_BUFSIZE);
  epdesc.mxpacketsize[1] = MSBYTE(HIDDEV_BUFSIZE);
  epdesc.interval       = 1;

  UNUSED(in);

  return EP_CONFIGURE(ep, &epdesc, last);
}

/****************************************************************************
 * Name: hiddev_resetconfig
 ****************************************************************************/

static void hiddev_resetconfig(FAR struct hiddev_dev_s *priv)
{
  if (priv->epintin != NULL)
    {
      EP_DISABLE(priv->epintin);
    }

  if (priv->epintout != NULL)
    {
      if (priv->outpending && priv->outreq != NULL)
        {
          EP_CANCEL(priv->epintout, priv->outreq);
          priv->outpending = false;
        }

      EP_DISABLE(priv->epintout);
    }

  priv->config = HIDDEV_CONFIGIDNONE;

  if (g_hiddev_ops != NULL && g_hiddev_ops->configured != NULL)
    {
      g_hiddev_ops->configured(false);
    }
}

/****************************************************************************
 * Name: hiddev_setconfig
 ****************************************************************************/

static int hiddev_setconfig(FAR struct hiddev_dev_s *priv, uint8_t config)
{
  int ret;

  if (config == priv->config)
    {
      return OK;
    }

  hiddev_resetconfig(priv);

  if (config == HIDDEV_CONFIGIDNONE)
    {
      return OK;
    }

  if (config != HIDDEV_CONFIGID)
    {
      return -EINVAL;
    }

  ret = hiddev_epconfigure(priv->epintout, false, false);
  if (ret < 0)
    {
      uerr("ERROR: OUT endpoint configure failed: %d\n", ret);
      return ret;
    }

  ret = hiddev_epconfigure(priv->epintin, true, true);
  if (ret < 0)
    {
      uerr("ERROR: IN endpoint configure failed: %d\n", ret);
      return ret;
    }

  priv->config = config;

  /* Arm the first OUT read.  Before this the host's first report would be
   * NAKed forever with nothing listening.
   */

  ret = hiddev_submit_out(priv);
  if (ret < 0)
    {
      return ret;
    }

  if (g_hiddev_ops != NULL && g_hiddev_ops->configured != NULL)
    {
      g_hiddev_ops->configured(true);
    }

  return OK;
}

/****************************************************************************
 * Name: hiddev_bind
 ****************************************************************************/

static int hiddev_bind(FAR struct usbdevclass_driver_s *driver,
                       FAR struct usbdev_s *dev)
{
  FAR struct hiddev_dev_s *priv =
    ((FAR struct hiddev_driver_s *)driver)->dev;
  int ret;

  priv->usbdev = dev;

#ifndef CONFIG_USBHIDDEV_COMPOSITE
  dev->ep0->priv = priv;
#endif

  /* Control request, reused for every EP0 response */

  priv->ctrlreq = usbdev_allocreq(dev->ep0, HIDDEV_BUFSIZE);
  if (priv->ctrlreq == NULL)
    {
      uerr("ERROR: Failed to allocate control request\n");
      return -ENOMEM;
    }

  priv->ctrlreq->callback = hiddev_ep0incomplete;
  priv->ctrlbuf           = priv->ctrlreq->buf;

  /* Both endpoints are allocated here but stay unconfigured and disabled
   * until SET_CONFIGURATION.  Allocation happens in bind because the setup
   * handler must not allocate.
   */

  priv->epintout = DEV_ALLOCEP(dev, HIDDEV_MKEPINTOUT(&priv->devinfo),
                               false, USB_EP_ATTR_XFER_INT);
  if (priv->epintout == NULL)
    {
      uerr("ERROR: Failed to allocate interrupt OUT endpoint\n");
      ret = -ENODEV;
      goto errout_with_ctrlreq;
    }

  priv->epintin = DEV_ALLOCEP(dev, HIDDEV_MKEPINTIN(&priv->devinfo),
                              true, USB_EP_ATTR_XFER_INT);
  if (priv->epintin == NULL)
    {
      uerr("ERROR: Failed to allocate interrupt IN endpoint\n");
      ret = -ENODEV;
      goto errout_with_epout;
    }

  priv->epintout->priv = priv;
  priv->epintin->priv  = priv;

  /* The OUT read request and its buffer.  One buffer is enough because only
   * one OUT transfer is ever in flight.
   */

  priv->outreq = usbdev_allocreq(priv->epintout, HIDDEV_BUFSIZE);
  if (priv->outreq == NULL)
    {
      uerr("ERROR: Failed to allocate OUT request\n");
      ret = -ENOMEM;
      goto errout_with_epin;
    }

  priv->outbuf           = priv->outreq->buf;
  priv->outreq->callback = hiddev_outcomplete;
  priv->outreq->priv     = priv;

  return OK;

errout_with_epin:
  DEV_FREEEP(dev, priv->epintin);
  priv->epintin = NULL;
errout_with_epout:
  DEV_FREEEP(dev, priv->epintout);
  priv->epintout = NULL;
errout_with_ctrlreq:
  usbdev_freereq(dev->ep0, priv->ctrlreq);
  priv->ctrlreq = NULL;
  return ret;
}

/****************************************************************************
 * Name: hiddev_unbind
 ****************************************************************************/

static void hiddev_unbind(FAR struct usbdevclass_driver_s *driver,
                          FAR struct usbdev_s *dev)
{
  FAR struct hiddev_dev_s *priv =
    ((FAR struct hiddev_driver_s *)driver)->dev;

  hiddev_resetconfig(priv);

  if (priv->outreq != NULL)
    {
      usbdev_freereq(priv->epintout, priv->outreq);
      priv->outreq = NULL;
    }

  if (priv->epintin != NULL)
    {
      DEV_FREEEP(dev, priv->epintin);
      priv->epintin = NULL;
    }

  if (priv->epintout != NULL)
    {
      DEV_FREEEP(dev, priv->epintout);
      priv->epintout = NULL;
    }

  if (priv->ctrlreq != NULL)
    {
      usbdev_freereq(dev->ep0, priv->ctrlreq);
      priv->ctrlreq = NULL;
    }

  priv->usbdev = NULL;
}

/****************************************************************************
 * Name: hiddev_disconnect
 ****************************************************************************/

static void hiddev_disconnect(FAR struct usbdevclass_driver_s *driver,
                              FAR struct usbdev_s *dev)
{
  FAR struct hiddev_dev_s *priv =
    ((FAR struct hiddev_driver_s *)driver)->dev;

  hiddev_resetconfig(priv);
}

/****************************************************************************
 * Name: hiddev_setup
 *
 * Description:
 *   Handle EP0 SETUP.  `dataout`/`outlen` are only meaningful for requests
 *   with an OUT data stage (SET_REPORT), which the composite core has already
 *   buffered for us.
 *
 ****************************************************************************/

static int hiddev_setup(FAR struct usbdevclass_driver_s *driver,
                        FAR struct usbdev_s *dev,
                        FAR const struct usb_ctrlreq_s *ctrl,
                        FAR uint8_t *dataout, size_t outlen)
{
  FAR struct hiddev_dev_s *priv =
    ((FAR struct hiddev_driver_s *)driver)->dev;
  FAR struct usbdev_req_s *ctrlreq;
  uint16_t value;
  uint16_t len;
  int ret = -EOPNOTSUPP;

  if (priv == NULL || priv->ctrlreq == NULL)
    {
      return -ENODEV;
    }

  ctrlreq = priv->ctrlreq;
  value   = GETUINT16(ctrl->value);
  len     = GETUINT16(ctrl->len);

  if ((ctrl->type & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_STANDARD)
    {
      switch (ctrl->req)
        {
          case USB_REQ_GETDESCRIPTOR:
            {
              uint8_t desctype = ctrl->value[1];

              switch (desctype)
                {
                  case USBHID_DESCTYPE_REPORT:
                    {
                      FAR const uint8_t *desc = NULL;

                      ret = hiddev_getreportdesc(&desc);
                      if (ret > 0)
                        {
                          memcpy(ctrlreq->buf, desc, ret);
                        }
                    }
                    break;

#ifndef CONFIG_USBHIDDEV_COMPOSITE
                  case USB_DESC_TYPE_CONFIG:
                    {
                      ret = hiddev_mkcfgdesc(ctrlreq->buf, &priv->devinfo,
                                             dev->speed, ctrl->value[1]);
                    }
                    break;

                  case USB_DESC_TYPE_STRING:
                    {
                      ret = hiddev_mkstrdesc(ctrl->value[0],
                                    (FAR struct usb_strdesc_s *)ctrlreq->buf);
                    }
                    break;
#endif

                  default:
                    ret = -EOPNOTSUPP;
                    break;
                }
            }
            break;

          case USB_REQ_SETCONFIGURATION:
            {
              if (ctrl->type == 0)
                {
                  ret = hiddev_setconfig(priv, (uint8_t)value);
                }
            }
            break;

#ifndef CONFIG_USBHIDDEV_COMPOSITE
          case USB_REQ_GETCONFIGURATION:
            {
              if (ctrl->type == USB_DIR_IN)
                {
                  ctrlreq->buf[0] = priv->config;
                  ret = 1;
                }
            }
            break;
#endif

          case USB_REQ_SETINTERFACE:
            {
              if (ctrl->type == USB_REQ_RECIPIENT_INTERFACE)
                {
                  ret = OK;
                }
            }
            break;

          case USB_REQ_GETINTERFACE:
            {
              if (ctrl->type == (USB_DIR_IN | USB_REQ_RECIPIENT_INTERFACE))
                {
                  ctrlreq->buf[0] = 0;
                  ret = 1;
                }
            }
            break;

          default:
            break;
        }
    }
  else if ((ctrl->type & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_CLASS)
    {
      switch (ctrl->req)
        {
          case USBHID_REQUEST_GETREPORT:
            {
              uint8_t rpttype = ctrl->value[1];
              ssize_t n;

              if (rpttype != USBHID_REPORTTYPE_INPUT)
                {
                  break;
                }

              if (g_hiddev_ops == NULL || g_hiddev_ops->getreport == NULL)
                {
                  ret = -ENODATA;
                  break;
                }

              n = g_hiddev_ops->getreport(ctrlreq->buf, HIDDEV_BUFSIZE);
              if (n < 0)
                {
                  ret = (int)n;
                  break;
                }

              ret = (int)n;
            }
            break;

          case USBHID_REQUEST_SETREPORT:
            {
              uint8_t rpttype = ctrl->value[1];

              if (rpttype == USBHID_REPORTTYPE_OUTPUT && dataout != NULL &&
                  outlen > 0 && g_hiddev_ops != NULL &&
                  g_hiddev_ops->rxreport != NULL)
                {
                  g_hiddev_ops->rxreport(dataout, outlen);
                }

              ret = OK;
            }
            break;

          case USBHID_REQUEST_GETIDLE:
            {
              ctrlreq->buf[0] = priv->idle;
              ret = 1;
            }
            break;

          case USBHID_REQUEST_SETIDLE:
            {
              priv->idle = ctrl->value[0];
              ret = OK;
            }
            break;

          case USBHID_REQUEST_GETPROTOCOL:
            {
              ctrlreq->buf[0] = priv->protocol;
              ret = 1;
            }
            break;

          case USBHID_REQUEST_SETPROTOCOL:
            {
              priv->protocol = ctrl->value[0];
              ret = OK;
            }
            break;

          default:
            break;
        }
    }

  if (ret >= 0)
    {
      ctrlreq->len   = MIN(len, (uint16_t)ret);
      ctrlreq->flags = USBDEV_REQFLAGS_NULLPKT;

#ifndef CONFIG_USBHIDDEV_COMPOSITE
      ret = EP_SUBMIT(dev->ep0, ctrlreq);
#else
      ret = composite_ep0submit(driver, dev, ctrlreq, ctrl);
#endif
      if (ret < 0)
        {
          ctrlreq->result = OK;
          hiddev_ep0incomplete(dev->ep0, ctrlreq);
        }
    }

  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: hiddev_register
 ****************************************************************************/

int hiddev_register(FAR const struct hiddev_ops_s *ops)
{
  g_hiddev_ops = ops;
  return OK;
}

#ifdef CONFIG_USBHIDDEV_COMPOSITE

/****************************************************************************
 * Name: hiddev_get_composite_devdesc
 ****************************************************************************/

void hiddev_get_composite_devdesc(FAR struct composite_devdesc_s *dev)
{
  memset(dev, 0, sizeof(struct composite_devdesc_s));

  dev->mkconfdesc        = hiddev_mkcfgdesc;
  dev->mkstrdesc         = hiddev_mkstrdesc;
  dev->nconfigs          = 1;
  dev->configid          = HIDDEV_CONFIGID;
  dev->cfgdescsize       = hiddev_mkcfgdesc(NULL, NULL, USB_SPEED_UNKNOWN, 0);
  dev->devinfo.ninterfaces = HIDDEV_NINTERFACES;
  dev->devinfo.nstrings    = HIDDEV_NSTRIDS;
  dev->devinfo.nendpoints  = HIDDEV_NENDPOINTS;
}

/****************************************************************************
 * Name: hiddev_classobject
 ****************************************************************************/

int hiddev_classobject(int minor,
                       FAR struct usbdev_devinfo_s *devinfo,
                       FAR struct usbdevclass_driver_s **classdev)
{
  FAR struct hiddev_alloc_s *alloc;
  FAR struct hiddev_dev_s *priv;
  FAR struct hiddev_driver_s *drvr;

  alloc = (FAR struct hiddev_alloc_s *)kmm_zalloc(sizeof(struct hiddev_alloc_s));
  if (alloc == NULL)
    {
      return -ENOMEM;
    }

  priv = &alloc->dev;
  drvr = &alloc->drvr;

  if (devinfo != NULL)
    {
      memcpy(&priv->devinfo, devinfo, sizeof(struct usbdev_devinfo_s));
    }

  spin_lock_init(&priv->lock);

  priv->config   = HIDDEV_CONFIGIDNONE;
  priv->idle     = 0;
  priv->protocol = USBHID_PROTOCOL_NONE;

  drvr->drvr.ops   = &g_driverops;
  drvr->drvr.speed = USB_SPEED_FULL;
  drvr->dev        = priv;

  *classdev = &drvr->drvr;
  return OK;
}

/****************************************************************************
 * Name: hiddev_uninitialize
 ****************************************************************************/

void hiddev_uninitialize(FAR struct usbdevclass_driver_s *classdev)
{
  if (classdev == NULL)
    {
      return;
    }

  kmm_free(classdev);
}

#else /* CONFIG_USBHIDDEV_COMPOSITE */

/****************************************************************************
 * Name: hiddev_initialize
 ****************************************************************************/

int hiddev_initialize(int minor, FAR void **handle)
{
  FAR struct hiddev_alloc_s *alloc;
  FAR struct hiddev_dev_s *priv;
  FAR struct hiddev_driver_s *drvr;
  int ret;

  UNUSED(minor);

  alloc = (FAR struct hiddev_alloc_s *)kmm_zalloc(sizeof(struct hiddev_alloc_s));
  if (alloc == NULL)
    {
      return -ENOMEM;
    }

  priv = &alloc->dev;
  drvr = &alloc->drvr;

  spin_lock_init(&priv->lock);
  priv->config   = HIDDEV_CONFIGIDNONE;
  priv->protocol = USBHID_PROTOCOL_NONE;

  drvr->drvr.ops   = &g_driverops;
  drvr->drvr.speed = USB_SPEED_FULL;
  drvr->dev        = priv;

  ret = usbdev_register(&drvr->drvr);
  if (ret < 0)
    {
      uerr("ERROR: usbdev_register failed: %d\n", ret);
      kmm_free(alloc);
      return ret;
    }

  if (handle != NULL)
    {
      *handle = alloc;
    }

  return OK;
}

#endif /* CONFIG_USBHIDDEV_COMPOSITE */
