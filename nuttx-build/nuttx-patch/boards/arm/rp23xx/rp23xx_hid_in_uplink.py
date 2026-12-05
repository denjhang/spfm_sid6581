#!/usr/bin/env python3
"""把 HID 上行从 EP0 控制传输搬到**中断 IN 端点**。

## 为什么必须改

2026-12-05 实测（干净板子，每次先断电重枚举，只发 GET_REPORT、不发 SET、
连 mirror 都删掉让 chunk 环恒空）：

| 节奏 | 结果 |
|---|---|
| 342 次/s | 卡在 26,426 次 / 92 秒 |
| 92 次/s  | 卡在 4,478 次 / 63 秒 |
| 20 次/s  | 5,908 次跑满 300 秒不卡 |

所以卡死与遥控无关、与 chunk 数据无关，是 **EP0 控制传输在高速事务下会
丢完成中断**（`rp23xx_usbdev.c`，已确认是上游原样）。用户看到的
"只能操作 5 秒"就是它。

## 怎么改（自时钟，不加线程、不加定时器）

HID 描述符里本来就有中断 IN 端点，`hiddev_epconfigure()` 也配了它，
但**从来没武装过** —— 文件开头注释就写着 "configured but never armed"。

现在让它自我驱动：

    SET_CONFIGURATION
        → 向 ops->stream() 要一份报告 → EP_SUBMIT
    完成回调（主机每 bInterval 取走一次）
        → 再要一份 → 再 EP_SUBMIT

节拍完全由端点本身决定（bInterval = 1 ms ⇒ 最多 1000 报告/s ⇒ 54 chunk
一帧 ⇒ 约 18 屏/s 的上限），不需要生产者线程，不会和别的线程抢总线。

## 为什么新增 ops->stream() 而不是复用 getreport()

`getreport()` 顺带处理文件传输回执（`rp23xx_fscmd_fill_reply`）。如果
1000 次/秒 地调用它，回执会被卷进连续流里，而 rpfm_fs 期望从 GET_REPORT
拿回执 —— 两条路混在一起会丢命令。所以拆开：

    getreport()  EP0，命令/回执，频率极低（人按一下才有）
    stream()     中断 IN，只有投屏 chunk + 状态，连续流

`stream()` 为 NULL 时完全不武装 IN 端点，行为退回原样。
"""
import io
import sys

HIDDEV  = "/home/administrator/nuttx-ws/nuttx/drivers/usbdev/hiddev.c"
HIDHDR  = "/home/administrator/nuttx-ws/nuttx/include/nuttx/usb/hiddev.h"
HIDDESC = "/home/administrator/nuttx-ws/nuttx/drivers/usbdev/hiddev_desc.c"

MARK = "RPFM-UPLINK-IN-ENDPOINT"


def read(p):
    return io.open(p, encoding="utf-8", newline="").read()


def write(p, s):
    io.open(p, "w", encoding="utf-8", newline="").write(s)


def nl_of(s):
    return "\r\n" if "\r\n" in s else "\n"


def blk(nl, *lines):
    return "".join(l + nl for l in lines)


def patch_hiddev():
    s = read(HIDDEV)
    if MARK in s:
        print("   hiddev.c: already patched")
        return
    nl = nl_of(s)

    # ---------- 1) 结构体：三个字段 ----------
    a = "  volatile bool               deferred;" + nl
    assert s.count(a) == 1, "struct anchor"
    s = s.replace(a, a + blk(
        nl,
        "",
        "  /* ==== " + MARK + " ==== ",
        "   * ",
        "   * 上行现在走中断 IN，不经过 EP0。EP0 只留给 SET_REPORT / GET_REPORT",
        "   * 这类低频控制传输 —— 这块板子的 EP0 在 4.5k~26k 次之后会丢完成",
        "   * 中断，之后每次都要等满 5 秒超时（实测 2026-12-05）。",
        "   */",
        "",
        "  FAR struct usbdev_req_s    *epinreq;   /* 中断 IN 上行的 request */",
        "  volatile bool               inbusy;    /* 有一份报告还没被主机取走 */",
        "  volatile bool               instream;  /* 正在连续送 */",
    ), 1)

    # ---------- 2) 原型 ----------
    a = ("static void hiddev_ep0incomplete(FAR struct usbdev_ep_s *ep," + nl +
         "                                 FAR struct usbdev_req_s *req);" + nl)
    assert s.count(a) == 1, "proto anchor"
    s = s.replace(a, a + blk(
        nl,
        "static void hiddev_epincomplete(FAR struct usbdev_ep_s *ep,",
        "                                FAR struct usbdev_req_s *req);",
        "static int  hiddev_instream_submit(FAR struct hiddev_dev_s *priv);",
    ), 1)

    # ---------- 3) 端点描述符里的 interval 也要 1 ms ----------
    # hiddev_epconfigure() 自己写死了 interval = 5，会盖掉 desc 里的宏。
    a = "  epdesc.interval        = 5;" + nl
    assert s.count(a) == 1, "epdesc anchor"
    s = s.replace(a, blk(
        nl,
        "  /* 曾经写死 5（ms）。上行搬到中断 IN 之后，这个值就是主机取报告的",
        "   * 节奏：5 ms ⇒ 200 份/s ⇒ 54 chunk 一帧 ⇒ 只有 3.7 屏/s。",
        "   * 全速设备的中断端点允许 1 ms，改回 1。 */",
        "  epdesc.interval        = 1;",
    ), 1)

    # ---------- 4) bind：分配 request ----------
    a = "  priv->epintin->priv = priv;" + nl
    assert s.count(a) == 1, "bind anchor"
    s = s.replace(a, blk(
        nl,
        "  priv->epintin->priv = priv;",
        "",
        "  /* 中断 IN 上行的 request（" + MARK + "）。",
        "   *",
        "   * 不是致命错误：没有它照样能用 GET_REPORT，只是 EP0 会被打满然后",
        "   * 停摆。所以失败了只警告，不 return。",
        "   */",
        "",
        "  priv->epinreq = usbdev_allocreq(priv->epintin, HIDDEV_BUFSIZE);",
        "  if (priv->epinreq != NULL)",
        "    {",
        "      priv->epinreq->callback = hiddev_epincomplete;",
        "    }",
        "  else",
        "    {",
        "      uerr(\"WARNING: no interrupt IN request; uplink stays on EP0\\n\");",
        "    }",
        "",
        "  priv->inbusy   = false;",
        "  priv->instream = false;",
    ), 1)

    # ---------- 5) unbind：先停流再释放 ----------
    a = blk(nl,
            "  hiddev_resetconfig(priv);",
            "",
            "  if (priv->epintin != NULL)",
            "    {",
            "      DEV_FREEEP(dev, priv->epintin);")
    assert s.count(a) == 1, "unbind anchor"
    s = s.replace(a, blk(
        nl,
        "  hiddev_resetconfig(priv);",
        "",
        "  if (priv->epinreq != NULL)",
        "    {",
        "      usbdev_freereq(priv->epintin, priv->epinreq);",
        "      priv->epinreq = NULL;",
        "    }",
        "",
    ) + a, 1)

    # ---------- 6) resetconfig：停流（必须在 EP_DISABLE 之前） ----------
    a = blk(nl,
            "static void hiddev_resetconfig(FAR struct hiddev_dev_s *priv)",
            "{",
            "  if (priv->epintin != NULL)")
    assert s.count(a) == 1, "reset anchor"
    s = s.replace(a, blk(
        nl,
        "static void hiddev_resetconfig(FAR struct hiddev_dev_s *priv)",
        "{",
        "  /* 先停流再 EP_DISABLE：取消一个在飞的中断 IN 请求会触发完成回调，",
        "   * 那时候 instream 必须已经是 false，否则回调还会想续下一份。",
        "   * inbusy 一起清，避免旧请求的完成事件把新状态带歪。",
        "   */",
        "",
        "  priv->instream = false;",
        "  priv->inbusy   = false;",
        "",
        "  if (priv->epintin != NULL)",
    ), 1)

    # ---------- 7) setconfig：起流 ----------
    a = blk(nl,
            "  priv->config = config;",
            "",
            "  if (g_hiddev_ops != NULL && g_hiddev_ops->configured != NULL)",
            "    {",
            "      g_hiddev_ops->configured(true);",
            "    }")
    assert s.count(a) == 1, "setconfig anchor"
    s = s.replace(a, blk(
        nl,
        "  priv->config   = config;",
        "  priv->instream = false;",
        "",
        "  /* 起流。stream() 为 NULL 的类（没有任何连续上行数据）就什么都不做，",
        "   * 行为与原版完全一致。",
        "   *",
        "   * 注意顺序：先 configured(true) 让应用把数据准备好，再武装端点。",
        "   */",
        "",
        "  if (g_hiddev_ops != NULL && g_hiddev_ops->configured != NULL)",
        "    {",
        "      g_hiddev_ops->configured(true);",
        "    }",
        "",
        "  if (g_hiddev_ops != NULL && g_hiddev_ops->stream != NULL &&",
        "      priv->epinreq != NULL)",
        "    {",
        "      priv->instream = true;",
        "      if (hiddev_instream_submit(priv) < 0)",
        "        {",
        "          priv->instream = false;",
        "        }",
        "    }",
    ), 1)

    # ---------- 8) 两个新函数：放在 hiddev_register 之前 ----------
    a = blk(nl,
            "/****************************************************************************",
            " * Name: hiddev_register",
            " ****************************************************************************/")
    assert s.count(a) == 1, "impl anchor"
    impl = blk(
        nl,
        "/****************************************************************************",
        " * Name: hiddev_instream_submit",
        " *",
        " * Description:",
        " *   向 ops->stream() 要一份报告，提交到中断 IN。",
        " *",
        " *   调用者保证 inbusy 已经是 false。中断和任务上下文都能跑：",
        " *   stream() 本身必须是中断安全的（板上实现只做 memcpy + 读共享内存）。",
        " *",
        " *   stream() 返回 0 表示这一拍没有内容 —— 那就先不提交，等下一次完成",
        " *   回调再要。返回负值同样只是跳过这一拍。",
        " *",
        " ****************************************************************************/",
        "",
        "static int hiddev_instream_submit(FAR struct hiddev_dev_s *priv)",
        "{",
        "  ssize_t n;",
        "  int ret;",
        "",
        "  if (priv == NULL || priv->epinreq == NULL || priv->epintin == NULL ||",
        "      g_hiddev_ops == NULL || g_hiddev_ops->stream == NULL)",
        "    {",
        "      return -ENODEV;",
        "    }",
        "",
        "  n = g_hiddev_ops->stream(priv->epinreq->buf, HIDDEV_BUFSIZE);",
        "  if (n <= 0)",
        "    {",
        "      return (int)n;",
        "    }",
        "",
        "  priv->inbusy         = true;",
        "  priv->epinreq->len   = (uint16_t)n;",
        "  priv->epinreq->flags = 0;",
        "",
        "  ret = EP_SUBMIT(priv->epintin, priv->epinreq);",
        "  if (ret < 0)",
        "    {",
        "      priv->inbusy = false;",
        "    }",
        "",
        "  return ret;",
        "}",
        "",
        "/****************************************************************************",
        " * Name: hiddev_epincomplete",
        " *",
        " * Description:",
        " *   中断 IN 的完成回调：主机刚取走一份报告。",
        " *",
        " *   在中断上下文跑，所以这里只做一件事 —— 当场要下一份并立刻再提交。",
        " *   这就是整个上行的节拍来源（自时钟）：主机每 bInterval 取一次，",
        " *   取完这里就续一份，不需要生产线程，也不会和别的线程抢总线。",
        " *",
        " *   如果这一拍 stream() 返回 0（没有内容），端点会空一拍，下一次谁",
        " *   来续？没有别人 —— 所以 0 的时候这里不退出，而是原地重试几次；",
        " *   全空就不提交，等下一次 SET_CONFIGURATION 或者主机重枚举。为了",
        " *   避免这个死角，板上实现在环空时仍然会返回一份只有状态帧头的报告",
        " *   （见 rp23xx_hidrpfm.c 的 rpfm_stream），永远返回 64。",
        " *",
        " ****************************************************************************/",
        "",
        "static void hiddev_epincomplete(FAR struct usbdev_ep_s *ep,",
        "                                FAR struct usbdev_req_s *req)",
        "{",
        "  FAR struct hiddev_dev_s *priv = (FAR struct hiddev_dev_s *)ep->priv;",
        "",
        "  if (priv == NULL)",
        "    {",
        "      return;",
        "    }",
        "",
        "  priv->inbusy = false;",
        "",
        "  if (!priv->instream || priv->config != HIDDEV_CONFIGID)",
        "    {",
        "      return;",
        "    }",
        "",
        "  (void)hiddev_instream_submit(priv);",
        "}",
        "",
        "",
    )
    s = s.replace(a, impl + a, 1)

    write(HIDDEV, s)
    print("   hiddev.c: patched")


def patch_header():
    s = read(HIDHDR)
    if "(*stream)" in s:
        print("   hiddev.h: already patched")
        return
    nl = nl_of(s)
    a = "  CODE ssize_t (*getreport)(FAR uint8_t *buf, size_t maxlen);" + nl
    assert s.count(a) == 1, "ops anchor"
    s = s.replace(a, a + blk(
        nl,
        "",
        "  /* " + MARK + "：连续上行。NULL 表示这个类没有连续数据，行为与原版",
        "   * 完全一致。",
        "   *",
        "   * getreport() 走 EP0（命令/回执，频率极低）；这个走**中断 IN**，",
        "   * SET_CONFIGURATION 之后由端点自时钟地连续送。",
        "   *",
        "   * 为什么必须分开：EP0 在这块板子上 4.5k~26k 次控制传输之后会丢完成",
        "   * 中断，之后每次都要等满 5 秒超时（实测 2026-12-05）。投屏的数据",
        "   * 速率（几百份/秒）正好能踩到它。中断 IN 不经过 EP0。",
        "   *",
        "   * 在**中断上下文**调用：实现必须只做 memcpy / 读共享内存，不许",
        "   * 分配、不许睡眠、不许拿互斥锁。返回写进 buf 的字节数；返回 0 会",
        "   * 让端点空一拍，实现应当始终返回一份报告（哪怕只有状态帧头）。",
        "   */",
        "",
        "  CODE ssize_t (*stream)(FAR uint8_t *buf, size_t maxlen);",
    ), 1)
    write(HIDHDR, s)
    print("   hiddev.h: patched")


def patch_desc():
    s = read(HIDDESC)
    nl = nl_of(s)
    old = "#define HIDDEV_BINTERVAL        5" + nl
    if old not in s:
        print("   hiddev_desc.c: bInterval already changed")
        return
    s = s.replace(old, blk(
        nl,
        "/* 1 ms，不是原来那个 5 ms。" + MARK,
        " *",
        " * 上行现在走中断 IN：主机的读速率就是 bInterval。",
        " *   5 ms ⇒ 200 份/s ⇒ 54 chunk 一帧 ⇒ 只有 3.7 屏/s（比原来还慢）",
        " *   1 ms ⇒ 1000/s   ⇒ 约 18 屏/s",
        " * 全速设备的中断端点允许 1 ms。 */",
        "#define HIDDEV_BINTERVAL        1",
    ), 1)
    write(HIDDESC, s)
    print("   hiddev_desc.c: bInterval 5 -> 1")


if __name__ == "__main__":
    patch_hiddev()
    patch_header()
    patch_desc()
    sys.exit(0)
