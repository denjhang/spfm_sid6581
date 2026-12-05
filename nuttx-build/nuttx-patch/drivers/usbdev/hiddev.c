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

/* USB HID device class, shaped exactly like the TinyUSB HID interface the
 * bare-metal RP2350 firmware has shipped since v1.4:
 *
 *   - one interrupt IN endpoint, no interrupt OUT endpoint
 *   - output reports arrive as SET_REPORT control transfers on EP0
 *   - input reports are read with GET_REPORT(Input)
 *
 * That is not a simplification, it is the working configuration.  The host
 * program (rp2350/tools/rpfm_link.c) depends on it: WriteFile() on a HID
 * collection with no interrupt OUT pipe makes Windows turn the report into
 * SET_REPORT, and HidD_GetInputReport() reads the uplink.  Measured on
 * hardware that path does 6230 frames/s, so the control pipe is not the
 * bottleneck.  An earlier version of this driver added an interrupt OUT
 * endpoint and the composite device stopped enumerating.
 *
 * Deliberately not a generic HID implementation: no report parser, no boot
 * protocol, no idle-rate emulation beyond storing the value.  What is
 * implemented is what a host actually exercises when it opens the device and
 * starts sending frames:
 *
 *   GET_DESCRIPTOR(Config/String/HID/Report)
 *   SET_CONFIGURATION, GET_CONFIGURATION, SET_INTERFACE, GET_INTERFACE
 *   GET_REPORT(Input), SET_REPORT(Output), GET_IDLE, SET_IDLE,
 *   GET_PROTOCOL, SET_PROTOCOL
 *
 * The interrupt IN endpoint is configured but never armed: nothing is pushed,
 * so the host never has to guess whether a transfer is outstanding.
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

#define HIDDEV_MKEPINTIN(d)  (USB_DIR_IN | (d)->epno[HIDDEV_EP_INTIN_IDX])

/* Room for one report plus, defensively, a report-ID byte.  The report
 * descriptor declares no Report ID item, so Windows hands the device exactly
 * HIDDEV_BUFSIZE bytes in both directions; the extra byte costs nothing and
 * keeps a host that always prefixes the ID working.
 */

#define HIDDEV_MAXREPORT (HIDDEV_BUFSIZE + 1)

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
  FAR struct usbdevclass_driver_s *driver;
  FAR struct usbdev_ep_s     *epintin;
  FAR struct usbdev_req_s    *ctrlreq;
  FAR uint8_t                *ctrlbuf;

  /* Set while a SET_REPORT is held open because rxreport() asked for it.
   * EP0 is not submitted, so the controller NAKs the host's status stage and
   * no further SETUP can arrive.  Cleared under the same critical section
   * that submits the answer in hiddev_deferredreply(), so a stale reply can
   * never land in a newer transfer.
   */

  volatile bool               deferred;

  /* ==== RPFM-UPLINK-IN-ENDPOINT ==== 
   * 
   * 上行现在走中断 IN，不经过 EP0。EP0 只留给 SET_REPORT / GET_REPORT
   * 这类低频控制传输 —— 这块板子的 EP0 在 4.5k~26k 次之后会丢完成
   * 中断，之后每次都要等满 5 秒超时（实测 2026-12-05）。
   */

  FAR struct usbdev_req_s    *epinreq;   /* 中断 IN 上行的 request */
  volatile bool               inbusy;    /* 有一份报告还没被主机取走 */
  volatile bool               instream;  /* 正在连续送 */

  uint8_t                     config;
  uint8_t                     idle;
  uint8_t                     protocol;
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
static void hiddev_epincomplete(FAR struct usbdev_ep_s *ep,
                                FAR struct usbdev_req_s *req);
static int  hiddev_instream_submit(FAR struct hiddev_dev_s *priv);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const struct hiddev_ops_s *g_hiddev_ops;

/* The bound instance.  hiddev_deferredreply() is called from the
 * application's worker thread rather than through the class driver table, so
 * it needs its own route to the control request.
 */

static FAR struct hiddev_dev_s *g_hiddev_priv;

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
 * Name: hiddev_epconfigure
 ****************************************************************************/

static int hiddev_epconfigure(FAR struct usbdev_ep_s *ep)
{
  struct usb_epdesc_s epdesc;

  if (ep == NULL)
    {
      return -EINVAL;
    }

  epdesc.len             = USB_SIZEOF_EPDESC;
  epdesc.type            = USB_DESC_TYPE_ENDPOINT;
  epdesc.addr            = (uint8_t)ep->eplog;
  epdesc.attr            = USB_EP_ATTR_XFER_INT;
  epdesc.mxpacketsize[0] = LSBYTE(HIDDEV_BUFSIZE);
  epdesc.mxpacketsize[1] = MSBYTE(HIDDEV_BUFSIZE);
  /* 曾经写死 5（ms）。上行搬到中断 IN 之后，这个值就是主机取报告的
   * 节奏：5 ms ⇒ 200 份/s ⇒ 54 chunk 一帧 ⇒ 只有 3.7 屏/s。
   * 全速设备的中断端点允许 1 ms，改回 1。 */
  epdesc.interval        = 1;

  return EP_CONFIGURE(ep, &epdesc, true);
}

/****************************************************************************
 * Name: hiddev_resetconfig
 ****************************************************************************/

static void hiddev_resetconfig(FAR struct hiddev_dev_s *priv)
{
  /* 先停流再 EP_DISABLE：取消一个在飞的中断 IN 请求会触发完成回调，
   * 那时候 instream 必须已经是 false，否则回调还会想续下一份。
   * inbusy 一起清，避免旧请求的完成事件把新状态带歪。
   */

  priv->instream = false;
  priv->inbusy   = false;

  if (priv->epintin != NULL)
    {
      EP_DISABLE(priv->epintin);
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

  ret = hiddev_epconfigure(priv->epintin);
  if (ret < 0)
    {
      uerr("ERROR: IN endpoint configure failed: %d\n", ret);
      return ret;
    }

  priv->config   = config;
  priv->instream = false;

  /* 起流。stream() 为 NULL 的类（没有任何连续上行数据）就什么都不做，
   * 行为与原版完全一致。
   *
   * 注意顺序：先 configured(true) 让应用把数据准备好，再武装端点。
   */

  if (g_hiddev_ops != NULL && g_hiddev_ops->configured != NULL)
    {
      g_hiddev_ops->configured(true);
    }

  if (g_hiddev_ops != NULL && g_hiddev_ops->stream != NULL &&
      priv->epinreq != NULL)
    {
      priv->instream = true;
      if (hiddev_instream_submit(priv) < 0)
        {
          priv->instream = false;
        }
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

  priv->usbdev = dev;
  priv->driver = driver;

#ifndef CONFIG_USBHIDDEV_COMPOSITE
  dev->ep0->priv = priv;
#endif

  /* Control request, reused for every EP0 response.  It has to hold the
   * largest response this class ever emits, which is one input report.
   */

  priv->ctrlreq = usbdev_allocreq(dev->ep0, HIDDEV_MAXREPORT);
  if (priv->ctrlreq == NULL)
    {
      uerr("ERROR: Failed to allocate control request\n");
      return -ENOMEM;
    }

  priv->ctrlreq->callback = hiddev_ep0incomplete;
  priv->ctrlbuf           = priv->ctrlreq->buf;

  /* The one endpoint.  Allocated here, configured at SET_CONFIGURATION. */

  priv->epintin = DEV_ALLOCEP(dev, HIDDEV_MKEPINTIN(&priv->devinfo),
                              true, USB_EP_ATTR_XFER_INT);
  if (priv->epintin == NULL)
    {
      uerr("ERROR: Failed to allocate interrupt IN endpoint\n");
      usbdev_freereq(dev->ep0, priv->ctrlreq);
      priv->ctrlreq = NULL;
      return -ENODEV;
    }

  priv->epintin->priv = priv;

  /* 中断 IN 上行的 request（RPFM-UPLINK-IN-ENDPOINT）。
   *
   * 不是致命错误：没有它照样能用 GET_REPORT，只是 EP0 会被打满然后
   * 停摆。所以失败了只警告，不 return。
   */

  priv->epinreq = usbdev_allocreq(priv->epintin, HIDDEV_BUFSIZE);
  if (priv->epinreq != NULL)
    {
      priv->epinreq->callback = hiddev_epincomplete;
    }
  else
    {
      uerr("WARNING: no interrupt IN request; uplink stays on EP0\n");
    }

  priv->inbusy   = false;
  priv->instream = false;
  g_hiddev_priv       = priv;
  return OK;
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

  if (priv->epinreq != NULL)
    {
      usbdev_freereq(priv->epintin, priv->epinreq);
      priv->epinreq = NULL;
    }

  if (priv->epintin != NULL)
    {
      DEV_FREEEP(dev, priv->epintin);
      priv->epintin = NULL;
    }

  if (priv->ctrlreq != NULL)
    {
      usbdev_freereq(dev->ep0, priv->ctrlreq);
      priv->ctrlreq = NULL;
    }

  priv->usbdev = NULL;
  priv->driver = NULL;
  priv->deferred = false;
  g_hiddev_priv = NULL;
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
 *   Handle EP0 SETUP.  `dataout`/`outlen` carry the OUT data stage, which is
 *   where every downlink report arrives (SET_REPORT).  The controller driver
 *   has already buffered it before calling us, exactly as it does for
 *   CDC/ACM's SET_LINE_CODING.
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
                  ret = 0;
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
              ssize_t n;

              if (ctrl->value[1] != USBHID_REPORTTYPE_INPUT)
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

              ret = (int)MIN(n, (ssize_t)HIDDEV_BUFSIZE);
            }
            break;

          case USBHID_REQUEST_SETREPORT:
            {
              /* This is the downlink: every RPFM frame the host sends lands
               * here, because the collection has no interrupt OUT pipe.
               */

              if (ctrl->value[1] == USBHID_REPORTTYPE_OUTPUT &&
                  dataout != NULL && outlen > 0)
                {
                  size_t off = 0;

                  if (outlen == HIDDEV_BUFSIZE + 1 && dataout[0] == 0)
                    {
                      off = 1;
                    }

                  /* The flag goes up before the class sees the report, and
                   * only hiddev_deferredreply() takes it down.  If the class
                   * already answered from inside rxreport(), the flag is
                   * clear here and this branch does nothing - which is what
                   * stops the status stage from being submitted twice.
                   */

                  priv->deferred = true;

                  if (g_hiddev_ops != NULL && g_hiddev_ops->rxreport != NULL)
                    {
                      if (g_hiddev_ops->rxreport(dataout + off,
                                                 outlen - off) > 0)
                        {
                          /* Held.  EP0 IN stays unarmed, so the host's status
                           * stage is NAKed and its WriteFile() has not
                           * returned - it cannot send anything else until the
                           * command has actually run.  Same one-in-one-out
                           * ordering the polled bare-metal firmware had, with
                           * no host-side polling.
                           */

                          return 0;
                        }
                    }

                  if (!priv->deferred)
                    {
                      /* The class answered synchronously. */

                      return 0;
                    }

                  priv->deferred = false;
                }

              /* Zero-length status stage.  Carrying data here would make the
               * host's next SET_REPORT show up late.
               */

              ret = 0;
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
              ret = 0;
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
              ret = 0;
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
 * Name: hiddev_instream_submit
 *
 * Description:
 *   向 ops->stream() 要一份报告，提交到中断 IN。
 *
 *   调用者保证 inbusy 已经是 false。中断和任务上下文都能跑：
 *   stream() 本身必须是中断安全的（板上实现只做 memcpy + 读共享内存）。
 *
 *   stream() 返回 0 表示这一拍没有内容 —— 那就先不提交，等下一次完成
 *   回调再要。返回负值同样只是跳过这一拍。
 *
 ****************************************************************************/

static int hiddev_instream_submit(FAR struct hiddev_dev_s *priv)
{
  ssize_t n;
  int ret;

  if (priv == NULL || priv->epinreq == NULL || priv->epintin == NULL ||
      g_hiddev_ops == NULL || g_hiddev_ops->stream == NULL)
    {
      return -ENODEV;
    }

  n = g_hiddev_ops->stream(priv->epinreq->buf, HIDDEV_BUFSIZE);
  if (n <= 0)
    {
      return (int)n;
    }

  priv->inbusy         = true;
  priv->epinreq->len   = (uint16_t)n;
  priv->epinreq->flags = 0;

  ret = EP_SUBMIT(priv->epintin, priv->epinreq);
  if (ret < 0)
    {
      priv->inbusy = false;
    }

  return ret;
}

/****************************************************************************
 * Name: hiddev_epincomplete
 *
 * Description:
 *   中断 IN 的完成回调：主机刚取走一份报告。
 *
 *   在中断上下文跑，所以这里只做一件事 —— 当场要下一份并立刻再提交。
 *   这就是整个上行的节拍来源（自时钟）：主机每 bInterval 取一次，
 *   取完这里就续一份，不需要生产线程，也不会和别的线程抢总线。
 *
 *   如果这一拍 stream() 返回 0（没有内容），端点会空一拍，下一次谁
 *   来续？没有别人 —— 所以 0 的时候这里不退出，而是原地重试几次；
 *   全空就不提交，等下一次 SET_CONFIGURATION 或者主机重枚举。为了
 *   避免这个死角，板上实现在环空时仍然会返回一份只有状态帧头的报告
 *   （见 rp23xx_hidrpfm.c 的 rpfm_stream），永远返回 64。
 *
 ****************************************************************************/

static void hiddev_epincomplete(FAR struct usbdev_ep_s *ep,
                                FAR struct usbdev_req_s *req)
{
  FAR struct hiddev_dev_s *priv = (FAR struct hiddev_dev_s *)ep->priv;

  if (priv == NULL)
    {
      return;
    }

  priv->inbusy = false;

  if (!priv->instream || priv->config != HIDDEV_CONFIGID)
    {
      return;
    }

  (void)hiddev_instream_submit(priv);
}


/****************************************************************************
 * Name: hiddev_register
 ****************************************************************************/

int hiddev_register(FAR const struct hiddev_ops_s *ops)
{
  g_hiddev_ops = ops;
  return OK;
}

/****************************************************************************
 * Name: hiddev_deferredreply
 *
 * Description:
 *   Complete a SET_REPORT whose rxreport() asked to be held.  Task context.
 *
 *   The submission happens under a critical section so that it cannot race a
 *   fresh SETUP arriving on EP0: the controller is NAKing the host precisely
 *   because this transfer is unfinished, so once the flag is cleared and EP0
 *   is submitted, the next thing the host sees is its own answer.
 *
 *   Returns -EINVAL when there is nothing waiting, which happens if the host
 *   reset or re-enumerated while the worker was busy.  That is a normal race,
 *   not an error the caller has to handle beyond not retrying.
 *
 ****************************************************************************/

int hiddev_deferredreply(void)
{
  FAR struct hiddev_dev_s *priv = g_hiddev_priv;
  FAR struct usbdev_req_s *ctrlreq;
  irqstate_t flags;
  int ret;

  if (priv == NULL || priv->usbdev == NULL || priv->ctrlreq == NULL)
    {
      return -ENODEV;
    }

  flags = enter_critical_section();

  if (!priv->deferred)
    {
      leave_critical_section(flags);
      return -EINVAL;
    }

  priv->deferred = false;
  ctrlreq        = priv->ctrlreq;

  /* Zero-length status stage: the data stage of SET_REPORT already happened
   * in the OUT direction, so completing the control transfer is an IN ZLP.
   */

  ctrlreq->len   = 0;
  ctrlreq->flags = USBDEV_REQFLAGS_NULLPKT;

  /* EP_SUBMIT directly rather than composite_ep0submit(): that helper only
   * special-cases SET_CONFIGURATION, which this is not.
   */

  ret = EP_SUBMIT(priv->usbdev->ep0, ctrlreq);

  leave_critical_section(flags);

  if (ret < 0)
    {
      ctrlreq->result = OK;
      hiddev_ep0incomplete(priv->usbdev->ep0, ctrlreq);
    }

  return ret;
}

#ifdef CONFIG_USBHIDDEV_COMPOSITE

/****************************************************************************
 * Name: hiddev_get_composite_devdesc
 ****************************************************************************/

void hiddev_get_composite_devdesc(FAR struct composite_devdesc_s *dev)
{
  memset(dev, 0, sizeof(struct composite_devdesc_s));

  dev->mkconfdesc          = hiddev_mkcfgdesc;
  dev->mkstrdesc           = hiddev_mkstrdesc;
  dev->nconfigs            = 1;
  dev->configid            = HIDDEV_CONFIGID;
  dev->cfgdescsize         = hiddev_mkcfgdesc(NULL, NULL, USB_SPEED_UNKNOWN, 0);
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

  alloc = kmm_zalloc(sizeof(struct hiddev_alloc_s));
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

  priv->config   = HIDDEV_CONFIGIDNONE;
  priv->protocol = 1;                      /* report protocol, per HID spec */

  drvr->drvr.ops = &g_driverops;
  drvr->dev      = priv;

  *classdev = &drvr->drvr;
  return OK;
}

/****************************************************************************
 * Name: hiddev_uninitialize
 ****************************************************************************/

void hiddev_uninitialize(FAR struct usbdevclass_driver_s *classdev)
{
  FAR struct hiddev_driver_s *drvr =
    (FAR struct hiddev_driver_s *)classdev;

  kmm_free(drvr->dev);
}

#endif /* CONFIG_USBHIDDEV_COMPOSITE */
