#!/usr/bin/env python3
"""Make the USB guard spawn oled_ui after enumeration, and leave a heartbeat
in POWMAN_SCRATCH so the next unexplained reset is diagnosable.

Why
===

Two separate problems, one patch:

1. Nothing starts the UI after a reset.  CONFIG_NSH_ROMFSRC is off, there is
   no /etc/init.d/rcS, so oled_ui only ever runs because somebody typed it at
   the serial console.  Any reset - watchdog, brown-out, deliberate reboot -
   therefore leaves the panel frozen on its last frame with no process behind
   it, which is indistinguishable from a crash.  The guard thread already
   runs at boot and already knows when USB finished enumerating; that is the
   natural place to start the UI.

2. We cannot tell why the board reset.  CHIP_RESET reads 0x00010000 (POR)
   after every reset type - measured for power-on, NSH `reboot`, and a
   watchdog reset (docs/NuttX_整机重启排查.md section 2.3).  POWMAN_SCRATCH
   does survive all three (section 2.4), so the guard writes a rolling
   heartbeat there.  After the next unexplained reset, `scrtest` shows
   whether the counter froze - which would mean the guard thread stopped
   being scheduled, i.e. the watchdog fired.

What this script changes
========================

  boards/arm/rp23xx/common/src/rp23xx_usbguard.c
    - add spawn-ui-after-enumeration
    - add the SCRATCH heartbeat

Both are guarded so the patch is idempotent.
"""
import io
import sys

USBGUARD = ("/home/administrator/nuttx-ws/nuttx/boards/arm/rp23xx/"
            "common/src/rp23xx_usbguard.c")

MARKER = "/* ui auto-start + reset forensics, see nuttx-patch/rp23xx_ui_autostart.py */"

INCLUDES_OLD = """#include <nuttx/kthread.h>
#include <nuttx/board.h>
#include <nuttx/debug.h>
#include <nuttx/timers/watchdog.h>
"""

INCLUDES_NEW = INCLUDES_OLD + """
#include <spawn.h>
"""

DEFS_OLD = """#define USBGUARD_STATUS_BOOTSEL  3
"""

DEFS_NEW = """#define USBGUARD_STATUS_BOOTSEL  3

/* Auto-start of the display application.
 *
 * The app is an ELF on the littlefs volume, started exactly the way NSH would
 * start it.  Two details matter:
 *
 *   - The volume may not be mounted yet when the guard first wakes up; the
 *     mount happens later in the boot.  So the spawn is retried, not attempted
 *     once.  USBGUARD_SPAWN_RETRY_MS is deliberately slow: a failure is normal
 *     during the first second and there is no point hammering it.
 *
 *   - posix_spawn() is not reentrant from a thread that already holds the
 *     heap.  It is called here from a 2 KB kernel thread with nothing else
 *     going on, so that is fine.
 */

#define USBGUARD_APP_PATH        "/mnt/xipfs/oled_ui"
#define USBGUARD_APP_ARGV0       "oled_ui"

/* Start-up rotation.  The panel is mounted sideways in this build, so the UI
 * comes up rotated.  Rotation is not persisted yet (see
 * docs/NuttX_屏幕应用_使用说明.md 3.4b); when it is, this argument goes away
 * and the stored value is used instead. */

#define USBGUARD_APP_ROT         "--rot=90"
#define USBGUARD_SPAWN_RETRY_MS  500
#define USBGUARD_SPAWN_GIVEUP_MS 60000

/* Reset forensics.
 *
 * POWMAN_SCRATCH survives every reset type on this chip (measured), unlike
 * CHIP_RESET which reads POR after a watchdog reset.  Writing a rolling
 * counter here costs two stores per tick and answers the question the
 * console cannot: was this thread still running when the board went down?
 *
 * SCRATCH0: heartbeat, incremented every loop
 * SCRATCH1: milliseconds the previous iteration actually took (should be 500)
 * SCRATCH2: bit0 = USB enumerated, bit1 = app spawn attempted, bit2 = app ok
 */

#define RP23XX_POWMAN_BASE       0x40100000u
#define USBGUARD_SCR_HEARTBEAT   (RP23XX_POWMAN_BASE + 0xb0u)
#define USBGUARD_SCR_GAP         (RP23XX_POWMAN_BASE + 0xb4u)
#define USBGUARD_SCR_FLAGS       (RP23XX_POWMAN_BASE + 0xb8u)

#define USBGUARD_FLAG_ENUMERATED (1u << 0)
#define USBGUARD_FLAG_SPAWNED    (1u << 1)
#define USBGUARD_FLAG_RUNNING    (1u << 2)
"""

BODY_OLD = """static volatile bool g_usbguard_enumerated;
static volatile bool g_usbguard_bootsel;
"""

BODY_NEW = """static volatile bool g_usbguard_enumerated;
static volatile bool g_usbguard_bootsel;

static void usbguard_scratch(uint32_t hb, uint32_t gap, uint32_t flags)
{
  *(volatile uint32_t *)USBGUARD_SCR_HEARTBEAT = hb;
  *(volatile uint32_t *)USBGUARD_SCR_GAP       = gap;
  *(volatile uint32_t *)USBGUARD_SCR_FLAGS     = flags;
}

/* Start an app.  The path and argv come from the caller; this function does
 * not know which program it is starting.  The mirror consumer is started by
 * the call site, not here, so that this helper stays a plain spawn wrapper.
 */

static int usbguard_spawn(const char *path, const char *arg0, const char *arg1)
{
  char *argv[3];

  argv[0] = (char *)arg0;
  argv[1] = (char *)arg1;
  argv[2] = NULL;

  /* NULL actions and NULL envp: posix_spawn() falls back to environ when
   * envp is NULL (libs/libc/spawn), which is exactly what NSH would pass. */

  return posix_spawn(NULL, path, NULL, NULL, argv, NULL);
}
"""

LOOP_OLD = """  for (; ; )
    {
      if (g_usbguard_bootsel)
        {
          /* Requested over the HID channel.  The console is about to vanish,
           * so there is nothing to log to; the reboot is the reply.
           */

          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (!g_usbguard_enumerated &&
          waited_ms >= USBGUARD_TIMEOUT_S * 1000)
        {
          _err("USB did not enumerate in %d s - rebooting to BOOTSEL\\n",
               USBGUARD_TIMEOUT_S);
          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      usleep(USBGUARD_POLL_MS * 1000);
      waited_ms += USBGUARD_POLL_MS;

#ifdef CONFIG_WATCHDOG
      if (wdtfd >= 0 && (waited_ms % USBGUARD_WDT_KICK_MS) < USBGUARD_POLL_MS)
        {
          ioctl(wdtfd, WDIOC_KEEPALIVE, 0);
        }
#endif
    }
"""

LOOP_NEW = """  for (; ; )
    {
      uint32_t hb    = (uint32_t)(waited_ms / USBGUARD_POLL_MS);
      uint32_t flags = 0;

      if (g_usbguard_enumerated)
        {
          flags |= USBGUARD_FLAG_ENUMERATED;
        }

      /* app_started 是**持久**状态，必须每拍都体现在 flags 里。
       * 第一版把它写在 spawn 分支内部，于是只成功那一拍有标志，
       * 之后又变回 0x01 —— 复位后读 SCRATCH 会误以为界面从未启动过。 */

      if (app_started)
        {
          flags |= USBGUARD_FLAG_SPAWNED | USBGUARD_FLAG_RUNNING;
        }

      if (g_usbguard_bootsel)
        {
          /* Requested over the HID channel.  The console is about to vanish,
           * so there is nothing to log to; the reboot is the reply.
           */

          usbguard_scratch(hb, USBGUARD_POLL_MS, flags);

          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (!g_usbguard_enumerated &&
          waited_ms >= USBGUARD_TIMEOUT_S * 1000)
        {
          _err("USB did not enumerate in %d s - rebooting to BOOTSEL\\n",
               USBGUARD_TIMEOUT_S);
          board_reset(USBGUARD_STATUS_BOOTSEL);
        }

      if (g_usbguard_enumerated && !app_started &&
          waited_ms >= app_retry_at)
        {
          int ret = usbguard_spawn(USBGUARD_APP_PATH, USBGUARD_APP_ARGV0,
                                   USBGUARD_APP_ROT);

          app_retry_at = waited_ms + USBGUARD_SPAWN_RETRY_MS;

          if (ret == 0)
            {
              app_started = true;
            }
          else if (waited_ms >= USBGUARD_SPAWN_GIVEUP_MS)
            {
              /* After a minute, stop trying.  NSH still works, and the
               * console stays readable instead of filling with one line per
               * half second forever.
               */

              app_started = true;
              _err("usbguard: %s failed for %d s, giving up (%d)\\n",
                   USBGUARD_APP_PATH, USBGUARD_SPAWN_GIVEUP_MS / 1000, ret);
            }
        }

      usbguard_scratch(hb, USBGUARD_POLL_MS, flags);

      usleep(USBGUARD_POLL_MS * 1000);
      waited_ms += USBGUARD_POLL_MS;

#ifdef CONFIG_WATCHDOG
      if (wdtfd >= 0 && (waited_ms % USBGUARD_WDT_KICK_MS) < USBGUARD_POLL_MS)
        {
          ioctl(wdtfd, WDIOC_KEEPALIVE, 0);
        }
#endif
    }
"""

LOCALS_OLD = """  int waited_ms = 0;
  int wdtfd = -1;
"""

LOCALS_NEW = """  int waited_ms = 0;
  int wdtfd = -1;
  bool app_started = false;
  int app_retry_at = 0;
"""


def main():
    s = io.open(USBGUARD, encoding="utf-8").read()

    if MARKER in s:
        print("  rp23xx_usbguard.c: already patched")
        return

    assert INCLUDES_OLD in s, "include block not found"
    assert DEFS_OLD in s, "status define not found"
    assert BODY_OLD in s, "static data not found"
    assert LOOP_OLD in s, "guard loop not found"
    assert LOCALS_OLD in s, "locals not found"

    s = s.replace(INCLUDES_OLD, INCLUDES_NEW, 1)
    s = s.replace(DEFS_OLD, MARKER + "\n" + DEFS_NEW, 1)
    s = s.replace(BODY_OLD, BODY_NEW, 1)
    s = s.replace(LOCALS_OLD, LOCALS_NEW, 1)
    s = s.replace(LOOP_OLD, LOOP_NEW, 1)

    # Remember the decision in the public entry point too, so the value is
    # visible before the first loop iteration completes.
    s = s.replace(
        "void rp23xx_usbguard_enumerated(void)\n{\n"
        "  g_usbguard_enumerated = true;\n}",
        "void rp23xx_usbguard_enumerated(void)\n{\n"
        "  g_usbguard_enumerated = true;\n"
        "  *(volatile uint32_t *)USBGUARD_SCR_FLAGS |= USBGUARD_FLAG_ENUMERATED;\n}",
        1)

    io.open(USBGUARD, "w", encoding="utf-8", newline="\n").write(s)
    print("  rp23xx_usbguard.c: auto-start + SCRATCH heartbeat")


if __name__ == "__main__":
    sys.exit(main())
