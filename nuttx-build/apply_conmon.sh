#!/usr/bin/env bash
# Apply the /dev/conmon console-mirror patch to a NuttX checkout, then build.
#
# What it adds: a byte stream of everything the serial layer sends to the
# console, published as /dev/conmon.  Deliberately dumb -- the kernel learns
# nothing about screens, fonts or terminals.  A hot-loaded ELF app decides
# what to draw with those bytes (see nuttx-build/nuttx-patch/apps/oled_term).
#
# Idempotent: re-running after a partial apply is safe.
#
# Usage:  bash nuttx-build/apply_conmon.sh [--build]
set -euo pipefail

NUTTX=${NUTTX:-/home/administrator/nuttx-ws/nuttx}
PATCH=$(cd "$(dirname "$0")" && pwd)/nuttx-patch
PICOTOOL=/home/administrator/picotool/build

echo "==> nuttx tree: $NUTTX"
[ -d "$NUTTX" ] || { echo "no such tree"; exit 1; }

echo "==> copying the console-monitor driver"
cp "$PATCH/drivers/serial/serial_conmon.c" "$NUTTX/drivers/serial/serial_conmon.c"

echo "==> patching drivers/serial/Kconfig"
python3 - "$NUTTX/drivers/serial/Kconfig" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "CONFIG_SERIAL_CONMON" in s or "config SERIAL_CONMON" in s:
    print("   already present")
    raise SystemExit(0)

anchor = "config SERIAL_BREAK\n"
assert anchor in s, "SERIAL_BREAK anchor not found"

block = """config SERIAL_CONMON
\tbool "Console output monitor"
\tdepends on SERIAL
\tdefault n
\t---help---
\t\tCopy every byte the serial layer sends to the console into a plain
\t\tbyte stream readable at /dev/conmon.

\t\tThe kernel knows nothing about screens, fonts or terminals here: it
\t\tonly publishes the console byte stream.  Whatever reads /dev/conmon
\t\tdecides what to draw, so the firmware is not tied to any panel.

\t\tThis taps console *output*.  Typed characters are already included,
\t\tbecause the line discipline echoes them back out.

if SERIAL_CONMON

config SERIAL_CONMON_PATH
\tstring "Console monitor device path"
\tdefault "/dev/conmon"
\t---help---
\t\tPath of the character device the console stream is published at.

config SERIAL_CONMON_BUFSIZE
\tint "Console monitor buffer size"
\tdefault 4096
\t---help---
\t\tBytes of console output retained for readers that fall behind.
\t\tWhen the buffer is full the oldest byte is dropped, so a reader
\t\talways sees the most recent output.

endif # SERIAL_CONMON

"""
s = s.replace(anchor, block + anchor, 1)
open(p, "w").write(s)
print("   patched")
PY

echo "==> patching drivers/serial/Make.defs"
python3 - "$NUTTX/drivers/serial/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "serial_conmon.c" in s:
    print("   already present")
    raise SystemExit(0)
anchor = ("ifeq ($(CONFIG_SERIAL_GDBSTUB),y)\n"
          "  CSRCS += serial_gdbstub.c\n"
          "endif\n")
assert anchor in s, "gdbstub anchor not found"
add = anchor + "\nifeq ($(CONFIG_SERIAL_CONMON),y)\n  CSRCS += serial_conmon.c\nendif\n"
s = s.replace(anchor, add, 1)
open(p, "w").write(s)
print("   patched")
PY

echo "==> patching include/nuttx/serial/serial.h"
python3 - "$NUTTX/include/nuttx/serial/serial.h" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "uart_conmon_tap" in s:
    print("   already present")
    raise SystemExit(0)
anchor = "int uart_register(FAR const char *path, FAR uart_dev_t *dev);\n"
assert anchor in s, "uart_register declaration not found"
decl = anchor + """
/****************************************************************************
 * Name: uart_conmon_tap
 *
 * Description:
 *   Copy console output into the /dev/conmon byte stream.  Called by the
 *   serial layer for every block it queues for the console, so the stream
 *   holds command output and the echo of typed input alike.
 *
 ****************************************************************************/

#ifdef CONFIG_SERIAL_CONMON
void uart_conmon_tap(FAR const char *buf, size_t len);
int  uart_conmon_register(void);
#endif
"""
s = s.replace(anchor, decl, 1)
open(p, "w").write(s)
print("   patched")
PY

echo "==> patching drivers/serial/serial.c"
python3 - "$NUTTX/drivers/serial/serial.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "uart_conmon_tap" in s:
    print("   already present")
    raise SystemExit(0)
old = """          chunk = MIN(space, len - nwritten);
          memcpy(&dev->xmit.buffer[head], &buf[nwritten], chunk);
"""
assert old in s, "uart_putxmitbuf memcpy not found"
new = old + """
#ifdef CONFIG_SERIAL_CONMON
          /* Publish console output.  Tapping inside the ring-buffer copy
           * keeps this true for every write path, and picks up the echo of
           * typed characters without any extra work.
           */

          if (dev->isconsole)
            {
              uart_conmon_tap(&buf[nwritten], chunk);
            }
#endif
"""
s = s.replace(old, new, 1)
open(p, "w").write(s)
print("   patched")
PY

echo "==> hooking registration into board bring-up"
python3 - "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "uart_conmon_register" in s:
    print("   already present")
    raise SystemExit(0)

anchor = "int rp23xx_heartbeat_start(void);\n"
assert anchor in s, "heartbeat declaration not found"
s = s.replace(anchor, anchor +
              "\n#ifdef CONFIG_SERIAL_CONMON\n"
              "int uart_conmon_register(void);\n"
              "#endif\n", 1)

anchor2 = "#ifdef CONFIG_DEV_GPIO\n  /* Expose every GPIO line as /dev/gpioN."
assert anchor2 in s, "GPIO block not found"
block = """#ifdef CONFIG_SERIAL_CONMON
  /* Publish the console byte stream at /dev/conmon.  Nothing here knows
   * about screens: this only says "these are the bytes the console made".
   */

  ret = uart_conmon_register();
  if (ret < 0)
    {
      serr("ERROR: Failed to register %s: %d\\n",
           CONFIG_SERIAL_CONMON_PATH, ret);
    }
#endif

"""
s = s.replace(anchor2, block + anchor2, 1)
open(p, "w").write(s)
print("   patched")
PY

echo "==> enabling CONFIG_SERIAL_CONMON"
python3 - "$NUTTX/.config" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
if "CONFIG_SERIAL_CONMON=y" in s:
    print("   already enabled")
    raise SystemExit(0)
s += ("\nCONFIG_SERIAL_CONMON=y\n"
      'CONFIG_SERIAL_CONMON_PATH="/dev/conmon"\n'
      "CONFIG_SERIAL_CONMON_BUFSIZE=4096\n")
open(p, "w").write(s)
print("   enabled")
PY

if [ "${1:-}" = "--build" ]; then
    echo "==> building"
    export PATH="$PICOTOOL:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
    cd "$NUTTX"
    make -j8 2>&1 | tail -12
    echo "==> artifact"
    ls -l "$NUTTX/nuttx.uf2"
    md5sum "$NUTTX/nuttx.uf2"
fi
