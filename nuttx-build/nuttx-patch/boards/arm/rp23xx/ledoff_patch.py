#!/usr/bin/env python3
"""Keep the onboard LED dark.

Two independent sources light GPIO25 and neither of them is our code:

1. boards/arm/rp23xx/raspberrypi-pico-2/src/rp23xx_boardinitialize.c drives
   the pin high in rp23xx_boardearlyinitialize(), so the board is lit from
   reset until the first task runs.

2. arch/arm/src/common/arm_createstack.c calls
   board_autoled_on(LED_STACKCREATED) every time any task is created, and
   board.h maps LED_STACKCREATED to 1 (on).  That is why the LED comes back
   after every ELF app: the next task's stack creation turns it on again.

So a program that writes the latch low only stays dark until the next task.
The fix has to be here, in the board definition: map LED_STACKCREATED to 0
and drive the pin low at early init.
"""
import io
import sys

BOARD_H = ("/home/administrator/nuttx-ws/nuttx/boards/arm/rp23xx/"
           "raspberrypi-pico-2/include/board.h")
BOARD_INIT = ("/home/administrator/nuttx-ws/nuttx/boards/arm/rp23xx/"
              "raspberrypi-pico-2/src/rp23xx_boardinitialize.c")


def patch_board_h():
    s = io.open(BOARD_H, encoding="utf-8").read()
    old = "#define LED_STACKCREATED  1  /* Idle stack created      ON     */"
    new = ("/* 2026-12-01: mapped to 0, not 1.  arm_createstack.c calls\n"
           " * board_autoled_on(LED_STACKCREATED) for every task created, so a 1\n"
           " * here lights the onboard LED again after every ELF app and every\n"
           " * kernel thread.  The LED is unwanted; keep it off.\n"
           " */\n"
           "#define LED_STACKCREATED  0  /* Idle stack created      OFF    */")
    if new in s:
        print("  board.h: already patched")
        return
    assert old in s, "LED_STACKCREATED definition not found"
    io.open(BOARD_H, "w", encoding="utf-8", newline="\n").write(
        s.replace(old, new, 1))
    print("  board.h: LED_STACKCREATED -> 0")


def patch_board_init():
    s = io.open(BOARD_INIT, encoding="utf-8").read()
    old = "  rp23xx_gpio_put(BOARD_GPIO_LED_PIN, true);\n}"
    new = ("  /* Drive it low: this used to be `true`, lighting the board from\n"
           "   * reset until the first task.\n"
           "   */\n\n"
           "  rp23xx_gpio_put(BOARD_GPIO_LED_PIN, false);\n}")
    if new in s:
        print("  boardinitialize.c: already patched")
        return
    assert old in s, "early-init LED write not found"
    io.open(BOARD_INIT, "w", encoding="utf-8", newline="\n").write(
        s.replace(old, new, 1))
    print("  boardinitialize.c: early LED write -> false")


patch_board_h()
patch_board_init()
print("done")
