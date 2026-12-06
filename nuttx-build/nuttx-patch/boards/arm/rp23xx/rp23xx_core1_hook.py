#!/usr/bin/env python3
"""把 Core 1 的启动 / 诊断 / flash-park 钩进 NuttX 板级代码。

改动四处，全部幂等：

  1. `boards/.../common/src/Make.defs`   加 rp23xx_core1.c
  2. `rp23xx_common_bringup.c`           开机启动 Core 1 + 注册 /dev/core1
  3. `arch/arm/src/rp23xx/rp23xx_flash_mtd.c`
        `rp23xx_flash_run()` 里加 park/unpark（弱符号，未定义时为空操作）
  4. `boards/.../raspberrypi-pico-2/defconfig`（或当前 .config）
        `# CONFIG_RP23XX_TIMER1 is not set` —— timer1 整块让给 Core 1

为什么 timer1 必须让出来
------------------------
`sched.c`（下一步要搬进来的裸机调度器）用 timer1 的 alarm 当唤醒源。
现在 `rp23xx_common_bringup.c` 把 timer0/timer1 都注册成了 /dev/timerN，
两边抢同一组寄存器，症状是"Core 1 偶尔睡过头 20 ms" —— 那种 bug 查不出来。
"""
import io, os, sys

NUTTX = "/home/administrator/nuttx-ws/nuttx"
MARK = "RPFM-CORE1-OWNERSHIP"

def read(p):
    return io.open(p, encoding="utf-8", newline="").read()

def write(p, s):
    io.open(p, "w", encoding="utf-8", newline="").write(s)

def nl_of(s):
    return "\r\n" if "\r\n" in s else "\n"

def blk(nl, *lines):
    return "".join(l + nl for l in lines)

# ---- 1) Make.defs -------------------------------------------------------

def patch_make():
    p = f"{NUTTX}/boards/arm/rp23xx/common/src/Make.defs"
    s = read(p)
    nl = nl_of(s)
    anchor = "  CSRCS += rp23xx_hidrpfm.c" + nl
    assert anchor in s, "Make.defs anchor"
    add = ""
    for f in ("rp23xx_core1.c", "rp23xx_sched.c", "rp23xx_sid_hw.c",
              "rp23xx_sid_source.c", "rp23xx_led.c"):
        if f not in s:
            add += "  CSRCS += " + f + nl
    if add:
        s = s.replace(anchor, anchor + add, 1)
        write(p, s)
        print("   Make.defs:" + add.replace(nl, " ").strip())
    else:
        print("   Make.defs: already present")

# ---- 2) bringup ---------------------------------------------------------

def patch_bringup():
    p = f"{NUTTX}/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c"
    s = read(p)
    nl = nl_of(s)

    # v1（第 0 步）只启动 Core 1；v2 还要先装 SID 硬件和源。
    # 已经有 v2 就跳过；只有 v1 的话先把它整段摘掉再装 v2，别叠加。

    if "RPFM-CORE1-OWNERSHIP-V2" in s:
        print("   bringup: already hooked (v2)")
        return

    old_decl = blk(nl,
        "/* RPFM-CORE1-OWNERSHIP */",
        "int rp23xx_core1_start(void);",
        "int rp23xx_core1_register(void);",
        "",
    )
    old_body = blk(nl,
        "  /* RPFM-CORE1-OWNERSHIP ---- Core 1 归裸机，NuttX 只调度 Core 0 ----",
        "   *",
        "   * 启动它、给它一个 /dev/core1 心跳，并且在擦 flash 时把它停住",
        "   * （flash 驱动里有弱符号调用，见 rp23xx_core1.c 的文件头）。",
        "   */",
        "",
        "  ret = rp23xx_core1_start();",
        "  if (ret < 0)",
        "    {",
        "      serr(\"ERROR: Core 1 failed to start: %d\\n\", ret);",
        "    }",
        "  else",
        "    {",
        "      ret = rp23xx_core1_register();",
        "      if (ret < 0)",
        "        {",
        "          serr(\"ERROR: /dev/core1 registration failed: %d\\n\", ret);",
        "        }",
        "    }",
        "",
    )
    if old_decl in s:
        s = s.replace(old_decl, "", 1)
        print("   bringup: removed v1 declarations")
    if old_body in s:
        s = s.replace(old_body, "", 1)
        print("   bringup: removed v1 body")

    decl_anchor = "#ifdef CONFIG_USBHIDDEV_COMPOSITE" + nl
    if decl_anchor not in s:
        raise SystemExit("bringup: declaration anchor missing")

    s = s.replace(decl_anchor, blk(nl,
        "/* RPFM-CORE1-OWNERSHIP-V2 */",
        "int  rp23xx_core1_start(void);",
        "int  rp23xx_core1_register(void);",
        "void rp23xx_sid_bringup(void);",
        "",
    ) + decl_anchor, 1)

    body = blk(nl,
        "  /* RPFM-CORE1-OWNERSHIP-V2 ---- Core 1 归裸机，NuttX 只调度 Core 0",
        "   *",
        "   * 顺序有讲究：",
        "   *   1. SID 硬件 + sid 源先起来。必须排在 spidev_setup 之后 ——",
        "   *      NuttX 的 .config 把 GPIO0-3 登记成了 SPI0，SPI 驱动初始化",
        "   *      时会把它们切成 SPI 功能，我们再切回 PIO。",
        "   *   2. sid 源注册进调度器（此时 Core 1 还没跑，队列是空的）。",
        "   *   3. 最后才启动 Core 1 —— 它一进 sched_run() 就开始查队首。",
        "   */",
        "",
        "  rp23xx_sid_bringup();",
        "",
        "  ret = rp23xx_core1_start();",
        "  if (ret < 0)",
        "    {",
        "      serr(\"ERROR: Core 1 failed to start: %d\\n\", ret);",
        "    }",
        "  else",
        "    {",
        "      ret = rp23xx_core1_register();",
        "      if (ret < 0)",
        "        {",
        "          serr(\"ERROR: /dev/core1 registration failed: %d\\n\", ret);",
        "        }",
        "    }",
        "",
    )

    tail = "  return ret;\n}\n"
    idx = s.rfind(tail)
    assert idx > 0, "bringup tail anchor"
    s = s[:idx] + body + s[idx:]
    write(p, s)
    print("   bringup: SID hw + source registered, then Core 1 started")

# ---- 3) flash park ------------------------------------------------------

def patch_flash():
    p = f"{NUTTX}/arch/arm/src/rp23xx/rp23xx_flash_mtd.c"
    s = read(p)
    if MARK in s:
        print("   flash_mtd: already patched")
        return
    nl = nl_of(s)

    # 弱符号声明：放在 g_smp_isolation 附近
    decl_anchor = "static void rp23xx_flash_call(void)"
    if decl_anchor not in s:
        raise SystemExit("flash_mtd: anchor not found")

    decl = blk(nl,
        "/* " + MARK + " ---- 擦写期间让 Core 1 停在 RAM 里 ----",
        " *",
        " * 本文件自己的 smp_isolation 只在 CONFIG_SMP 下编，而 Core 1 不归",
        " * NuttX（CONFIG_SMP_NCPUS=1）。所以改成调板级弱符号：板级提供了",
        " * 就停 Core 1，没提供（或 Core 1 没启动）就是空操作。",
        " */",
        "",
        "void board_flash_park_core1(void) weak_function;",
        "void board_flash_unpark_core1(void) weak_function;",
        "",
    )
    s = s.replace(decl_anchor, decl + decl_anchor, 1)

    # 在 rp23xx_flash_run 里插调用（SMP 分支之后，critical 之前/之后）
    old_run = blk(nl,
        "static void rp23xx_flash_run(void)",
        "{",
        "  irqstate_t flags;",
        "",
    )
    assert old_run in s, "flash_run prologue"
    s = s.replace(old_run, blk(nl,
        "static void rp23xx_flash_run(void)",
        "{",
        "  irqstate_t flags;",
        "",
        "  board_flash_park_core1();",
        "",
    ), 1)

    old_tail = blk(nl,
        "  flags = enter_critical_section();",
        "  rp23xx_flash_call();",
        "  leave_critical_section(flags);",
    )
    assert old_tail in s, "flash_run body"
    s = s.replace(old_tail, blk(nl,
        "  flags = enter_critical_section();",
        "  rp23xx_flash_call();",
        "  leave_critical_section(flags);",
        "",
        "  board_flash_unpark_core1();",
    ), 1)

    write(p, s)
    print("   flash_mtd: park/unpark hooked")

# ---- 4) timer1 + no /dev/leds0 ------------------------------------------

def patch_config():
    for path in (f"{NUTTX}/.config",
                 f"{NUTTX}/boards/arm/rp23xx/raspberrypi-pico-2/defconfig"):
        if not os.path.isfile(path):
            continue
        s = read(path)
        if "RPFM-CORE1-OWNERSHIP" in s:
            print(f"   {os.path.basename(path)}: already patched")
            continue
        old = "CONFIG_RP23XX_TIMER1=y"
        if old not in s:
            print(f"   {os.path.basename(path)}: TIMER1 not enabled, skip")
            continue
        s = s.replace(old,
            "# RPFM-CORE1-OWNERSHIP: timer1 belongs to Core 1 (sched.c alarm)\n"
            "# CONFIG_RP23XX_TIMER1 is not set", 1)
        write(path, s)
        print(f"   {os.path.basename(path)}: CONFIG_RP23XX_TIMER1 disabled")

# ---- 5) WS2812：关掉 /dev/leds0，引脚归 rp23xx_led.c -------------------
#
# NuttX 自带的 ws2812 驱动要 `open("/dev/leds0")` 才会去 PIO 里装程序，而且
# 数据格式是 WWRRGGBB（内部换序），和 v1.9 的 0x00GGRRBB 不一致。我们的
# rp23xx_led.c 自己装一份（PIO2），所以把这套关掉：既省得起个不停猜"到
# 底哪个在管那颗灯"，也避免将来某处 open 一下把 GPIO16 抢走。

def patch_ws2812_config():
    for path in (f"{NUTTX}/.config",
                 f"{NUTTX}/boards/arm/rp23xx/raspberrypi-pico-2/defconfig"):
        if not os.path.isfile(path):
            continue
        s = read(path)
        if "RPFM-LED-OWNERSHIP" in s:
            print(f"   {os.path.basename(path)}: ws2812 already ours")
            continue
        if "CONFIG_WS2812=y" not in s:
            print(f"   {os.path.basename(path)}: CONFIG_WS2812 not enabled, skip")
            continue
        s = s.replace("CONFIG_WS2812=y",
            "# RPFM-LED-OWNERSHIP: GPIO16 drive by rp23xx_led.c (PIO2),\n"
            "# not by /dev/leds0 - the driver only claims the SM on open()\n"
            "# and takes WWRRGGBB while v1.9 pushes 0x00GGRRBB\n"
            "# CONFIG_WS2812 is not set", 1)
        write(path, s)
        print(f"   {os.path.basename(path)}: CONFIG_WS2812 disabled")

if __name__ == "__main__":
    patch_make()
    patch_bringup()
    patch_flash()
    patch_config()
    patch_ws2812_config()
