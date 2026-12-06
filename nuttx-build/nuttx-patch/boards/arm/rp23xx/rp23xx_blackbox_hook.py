#!/usr/bin/env python3
"""Add the crash black box (rp23xx_blackbox.c) to the NuttX tree.

Why
===

A watchdog reset arrives as a hardware reset: no callback, no panic notifier,
no console line.  So the box cannot be "write on crash"; it has to be
"roll while running, land after reset".

Two media, and they are not a partitioning scheme:

  POWMAN_SCRATCH0..7   32 bytes of hardware register that survives all three
                       reset types (measured, docs/NuttX_整机重启排查.md 2.4).
                       Rolled every 500 ms, zero wear, still there afterwards.
                       It exists precisely because the thing that broke may BE
                       the file system.

  /mnt/xipfs/BBOX      one ordinary file in the existing volume.  No new
                       partition, no new mount point, no new allocator - the
                       storage stays entirely under xipfs.

What this script changes (all idempotent, marked RPFM-BLACKBOX)
==============================================================

  boards/arm/rp23xx/common/src/Make.defs
      add rp23xx_blackbox.c

  boards/arm/rp23xx/common/src/rp23xx_common_bringup.c
      call rp23xx_blackbox_boot()        first thing in rp23xx_common_bringup()
      call rp23xx_blackbox_after_mount() right after the xipfs mount succeeds

  boards/arm/rp23xx/common/src/rp23xx_usbguard.c
      route its SCRATCH heartbeat through the black box so the two writers
      cannot fight over the same registers

  boards/arm/rp23xx/common/src/rp23xx_core1.c
      report the scheduler tick count and park count into SCRATCH too, so
      "Core 0 starved" and "Core 1 died" are distinguishable after a reset
"""
import io
import os
import sys

NUTTX = "/home/administrator/nuttx-ws/nuttx"
SRC = f"{NUTTX}/boards/arm/rp23xx/common/src"
MARK = "/* RPFM-BLACKBOX */"


def read(p):
    return io.open(p, encoding="utf-8", newline="").read()


def write(p, s):
    io.open(p, "w", encoding="utf-8", newline="").write(s)


def nl_of(s):
    return "\r\n" if "\r\n" in s else "\n"


def blk(nl, *lines):
    return nl.join(lines) + nl


# ---- 1) Make.defs -------------------------------------------------------

def patch_make():
    p = f"{SRC}/Make.defs"
    s = read(p)
    if "rp23xx_blackbox.c" in s:
        print("   Make.defs: already present")
        return

    nl = nl_of(s)
    anchor = "  CSRCS += rp23xx_core1.c" + nl
    if anchor not in s:
        raise SystemExit("Make.defs: core1 anchor missing")

    s = s.replace(anchor, anchor + "  CSRCS += rp23xx_blackbox.c" + nl, 1)
    write(p, s)
    print("   Make.defs: rp23xx_blackbox.c")


# ---- 2) bringup ---------------------------------------------------------

def patch_bringup():
    p = f"{SRC}/rp23xx_common_bringup.c"
    s = read(p)
    nl = nl_of(s)

    if MARK not in s:
        # declarations next to the other RPFM ones
        anchor = "int  rp23xx_core1_start(void);" + nl
        if anchor not in s:
            raise SystemExit("bringup: decl anchor missing")

        s = s.replace(anchor, blk(nl,
            "/* RPFM-BLACKBOX */",
            "void rp23xx_blackbox_boot(void);",
            "void rp23xx_blackbox_after_mount(void);",
            "") + anchor, 1)

        # first statement of rp23xx_common_bringup()
        body_anchor = ("int rp23xx_common_bringup(void)" + nl +
                       "{" + nl +
                       "  int ret = 0;" + nl)
        if body_anchor not in s:
            raise SystemExit("bringup: function anchor missing")

        s = s.replace(body_anchor, body_anchor + nl + blk(nl,
            "  /* RPFM-BLACKBOX ---- 开机第一件事",
            "   *",
            "   * 必须排在 usbguard 之前：那个线程 500 ms 就会把 SCRATCH 心跳",
            "   * 重写一遍，旧现场一旦被盖掉，\"响了两声却查不出是谁\"就永远",
            "   * 只能是猜。这里先把上一次的现场读进 RAM 并占住寄存器。",
            "   */",
            "",
            "  rp23xx_blackbox_boot();",
            ""), 1)

        write(p, s)
        print("   bringup: blackbox boot hook")
        s = read(p)
    else:
        print("   bringup: boot hook already present")

    # after xipfs mount
    if "rp23xx_blackbox_after_mount();" not in s:
        mount_old = blk(nl,
            "            ret = nx_mount(\"/dev/rpflash\", \"/mnt/xipfs\", \"xipfs\", 0,",
            "                           \"autoformat\");",
            "            if (ret < 0)",
            "              {",
            "                serr(\"ERROR: Failed to mount xipfs at /mnt/xipfs: %d\\n\",",
            "                     ret);",
            "              }")
        if mount_old not in s:
            raise SystemExit("bringup: mount block not found")

        mount_new = blk(nl,
            "            ret = nx_mount(\"/dev/rpflash\", \"/mnt/xipfs\", \"xipfs\", 0,",
            "                           \"autoformat\");",
            "            if (ret < 0)",
            "              {",
            "                serr(\"ERROR: Failed to mount xipfs at /mnt/xipfs: %d\\n\",",
            "                     ret);",
            "              }",
            "            else",
            "              {",
            "                /* RPFM-BLACKBOX ---- 卷起来了才有地方落盘。",
            "                 * 没有上一次的现场就一个字节都不写。",
            "                 */",
            "",
            "                rp23xx_blackbox_after_mount();",
            "              }")

        s = s.replace(mount_old, mount_new, 1)
        write(p, s)
        print("   bringup: blackbox after-mount hook")


# ---- 3) usbguard: route its heartbeat through the box -------------------

def patch_usbguard():
    p = f"{SRC}/rp23xx_usbguard.c"
    s = read(p)
    nl = nl_of(s)

    old = blk(nl,
        "static void usbguard_scratch(uint32_t hb, uint32_t gap, uint32_t flags)",
        "{",
        "  *(volatile uint32_t *)USBGUARD_SCR_HEARTBEAT = hb;",
        "  *(volatile uint32_t *)USBGUARD_SCR_GAP       = gap;",
        "  *(volatile uint32_t *)USBGUARD_SCR_FLAGS     = flags;",
        "}")

    new = blk(nl,
        "static void usbguard_scratch(uint32_t hb, uint32_t gap, uint32_t flags)",
        "{",
        "  (void)gap;",
        "",
        "  /* RPFM-BLACKBOX ---- 心跳统一由黑匣子写。",
        "   *",
        "   * 它开机时已经把 SCRATCH 的地址分配定下来了（S2 = 本线程心跳、",
        "   * S3 = 本线程 flags），所以这里只报数，不再自己算偏移 —— 两处",
        "   * 各写各的偏移，一旦有一处改了就互相覆盖，那种 bug 查不出来。",
        "   */",
        "",
        "  rp23xx_blackbox_ug_beat(hb, flags);",
        "}")

    if old not in s:
        if "rp23xx_blackbox_ug_beat" in s:
            print("   usbguard: already routed")
            return
        raise SystemExit("usbguard: scratch helper not found")

    s = s.replace(old, new, 1)

    # include
    inc_anchor = "#include <nuttx/kthread.h>" + nl
    if "rp23xx_blackbox.h" not in s:
        s = s.replace(inc_anchor, inc_anchor + nl + '#include "rp23xx_blackbox.h"' + nl, 1)

    write(p, s)
    print("   usbguard: heartbeat routed through the black box")


# ---- 4) core1: publish the scheduler tick count -------------------------

def patch_core1():
    p = f"{SRC}/rp23xx_core1.c"
    s = read(p)
    nl = nl_of(s)

    if "rp23xx_blackbox_core1_beat" in s:
        print("   core1: already publishing")
        return

    inc_anchor = '#include "rp23xx_core1.h"' + nl
    if inc_anchor not in s:
        raise SystemExit("core1: include anchor missing")

    s = s.replace(inc_anchor, '#include "rp23xx_blackbox.h"' + nl + inc_anchor, 1)

    # hook into the fault reporter: the pc is the most valuable single word
    fault_old = blk(nl,
        "static void core1_fault_report(uint32_t ipsr, uint32_t pc, uint32_t lr)",
        "{",
        "  g_core1_fault_ipsr = ipsr & 0x1ffu;")

    fault_new = blk(nl,
        "static void core1_fault_report(uint32_t ipsr, uint32_t pc, uint32_t lr)",
        "{",
        "  /* RPFM-BLACKBOX ---- 出事的那条指令地址进 SCRATCH。",
        "   *",
        "   * 这里只写寄存器，不碰 flash、不打印：HardFault 上下文里什么都",
        "   * 不能相信，但一条 store 到 POWMAN 总是安全的，而且跨复位保留。",
        "   */",
        "",
        "  rp23xx_blackbox_core1_fault(pc);",
        "",
        "  g_core1_fault_ipsr = ipsr & 0x1ffu;")

    if fault_old in s:
        s = s.replace(fault_old, fault_new, 1)
    else:
        print("   core1: WARNING fault reporter shape changed, skipped")

    write(p, s)
    print("   core1: fault pc + include")


# ---- 5) sched: publish ticks/parks --------------------------------------
def patch_sched():
    p = f"{SRC}/rp23xx_sched.c"
    s = read(p)
    nl = nl_of(s)

    if "rp23xx_blackbox_core1_beat" in s:
        print("   sched: already publishing")
        return

    old = blk(nl,
        "void sched_run(void)",
        "{",
        "  sched_init();",
        "",
        "  for (;;)",
        "    {",
        "      g_core1_ticks++;")

    new = blk(nl,
        "void sched_run(void)",
        "{",
        "  sched_init();",
        "",
        "  for (;;)",
        "    {",
        "      g_core1_ticks++;",
        "",
        "      /* RPFM-BLACKBOX ---- 每 4096 回合往 SCRATCH 报一次。",
        "       *",
        "       * 为什么不每回合写：这是 digi 路径上的循环，一条 store 到",
        "       * POWMAN 虽然便宜，但没有理由每个事件都付。4096 回合在播放",
        "       * 时约 1~4 s、空闲时约 80 s —— 复位后看到\"停在哪\"就够了。",
        "       */",
        "",
        "      if ((g_core1_ticks & 0xfffu) == 0u)",
        "        {",
        "          rp23xx_blackbox_core1_beat(g_core1_ticks, g_core1_parks);",
        "        }")

    if old not in s:
        raise SystemExit("sched: run loop shape changed")

    s = s.replace(old, new, 1)

    inc_anchor = '#include "rp23xx_sched.h"' + nl
    if inc_anchor in s:
        s = s.replace(inc_anchor,
                      inc_anchor + '#include "rp23xx_blackbox.h"' + nl, 1)

    write(p, s)
    print("   sched: Core 1 heartbeat")


# ---- 6) board_reset: mark a clean shutdown ------------------------------

def patch_reset():
    p = f"{SRC}/rp23xx_reset.c"
    if not os.path.exists(p):
        print("   reset: file missing, skipped")
        return

    s = read(p)
    nl = nl_of(s)

    if "rp23xx_blackbox_mark_clean" in s:
        print("   reset: already marked")
        return

    old = blk(nl,
        "int board_reset(int status)",
        "{",
        "  syslog(LOG_INFO, \"reboot status=%d\\n\", status);")

    new = blk(nl,
        "int board_reset(int status)",
        "{",
        "  syslog(LOG_INFO, \"reboot status=%d\\n\", status);",
        "",
        "  /* RPFM-BLACKBOX ---- 正常关机留个标记。",
        "   *",
        "   * 下一次启动读到它就不记黑匣子记录：正常 `reboot` 不是故障，",
        "   * 记下来只会把 2048 行的环形区填满没用的东西。",
        "   */",
        "",
        "  rp23xx_blackbox_mark_clean();")

    if old not in s:
        print("   reset: shape changed, skipped")
        return

    s = s.replace(old, new, 1)

    inc = '#include "rp23xx_rom.h"' + nl
    if inc in s:
        s = s.replace(inc, inc + nl + '#include "rp23xx_blackbox.h"' + nl, 1)
    else:
        s = s.replace("#include <nuttx/debug.h>" + nl,
                      "#include <nuttx/debug.h>" + nl + nl +
                      '#include "rp23xx_blackbox.h"' + nl, 1)

    write(p, s)
    print("   reset: clean-shutdown mark")


def main():
    print("==> blackbox hook")
    patch_make()
    patch_bringup()
    patch_usbguard()
    patch_core1()
    patch_sched()
    patch_reset()
    print("done")


if __name__ == "__main__":
    sys.exit(main())
