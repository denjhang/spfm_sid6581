#!/usr/bin/env bash
# Apply the NuttX HID device class patch, then build.
#
# The patch is kept as loose files under nuttx-build/nuttx-patch/ so it can be
# re-applied to a fresh NuttX checkout without a git dependency: NuttX lives in
# WSL outside this repository, so `git apply` would need its own patch series.
#
# Usage:  bash nuttx-build/apply_hiddev.sh [--build]
set -euo pipefail

NUTTX=${NUTTX:-/home/administrator/nuttx-ws/nuttx}
PATCH=$(cd "$(dirname "$0")" && pwd)/nuttx-patch
PICOTOOL=/home/administrator/picotool/build

echo "==> nuttx tree: $NUTTX"
[ -d "$NUTTX" ] || { echo "no such tree"; exit 1; }

echo "==> copying driver sources"
cp "$PATCH/drivers/usbdev/hiddev.c"        "$NUTTX/drivers/usbdev/hiddev.c"
cp "$PATCH/drivers/usbdev/hiddev_desc.c"   "$NUTTX/drivers/usbdev/hiddev_desc.c"
cp "$PATCH/include/nuttx/usb/hiddev.h"     "$NUTTX/include/nuttx/usb/hiddev.h"

echo "==> copying board-side RPFM protocol handler"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c"

echo "==> copying the boot-time USB guard"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_usbguard.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_usbguard.c"

echo "==> copying the file-transfer command handler"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_fscmd.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_fscmd.c"

echo "==> copying the mirror shared-memory device"
cp "$PATCH/boards/arm/rp23xx/common/src/mirror_shm.c"    "$NUTTX/boards/arm/rp23xx/common/src/mirror_shm.c"
cp "$PATCH/boards/arm/rp23xx/common/src/mirror_shm.h"    "$NUTTX/boards/arm/rp23xx/common/src/mirror_shm.h"

echo "==> copying the heartbeat LED"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_heartbeat.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_heartbeat.c"

echo "==> copying the GPIO character-device lower half"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_gpio_dev.c"

echo "==> copying the SPI media-change callback stubs"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_spicallback.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_spicallback.c"

echo "==> copying the Core 1 owner (bare-metal second core)"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_core1.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_core1.c"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_core1.h" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_core1.h"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_sched.c" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_sched.c"
cp "$PATCH/boards/arm/rp23xx/common/src/rp23xx_sched.h" \
   "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_sched.h"

echo "==> copying the SID source, bus layer and status LEDs"
for f in rp23xx_sid_source.c rp23xx_sid_source.h \
         rp23xx_sid_hw.c rp23xx_sid_hw.h \
         rp23xx_led.c rp23xx_led.h \
         rp23xx_blackbox.c rp23xx_blackbox.h; do
    cp "$PATCH/boards/arm/rp23xx/common/src/$f" \
       "$NUTTX/boards/arm/rp23xx/common/src/$f"
done

echo "==> hooking Core 1 (Make.defs / bringup / flash park / timer1 / LEDs)"
python3 "$PATCH/boards/arm/rp23xx/rp23xx_core1_hook.py"

echo "==> hooking the crash black box"
python3 "$PATCH/boards/arm/rp23xx/rp23xx_blackbox_hook.py"



if ! grep -q 'rp23xx_hidrpfm' "$NUTTX/boards/arm/rp23xx/common/src/Make.defs"; then
    python3 - "$NUTTX/boards/arm/rp23xx/common/src/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
anchor = "ifeq ($(CONFIG_USBDEV_COMPOSITE),y)"
assert anchor in s, "Make.defs anchor not found"
block = ("ifeq ($(CONFIG_USBHIDDEV_COMPOSITE),y)\n"
         "  CSRCS += rp23xx_hidrpfm.c\n"
         "  CSRCS += rp23xx_usbguard.c\n"
         "  CSRCS += rp23xx_fscmd.c\n"
         "  CSRCS += rp23xx_heartbeat.c\n"
         "  CSRCS += rp23xx_gpio_dev.c\n"
         "  CSRCS += rp23xx_spicallback.c\n"
         "  CSRCS += mirror_shm.c\n"
         "endif\n\n")
s = s.replace(anchor, block + anchor, 1)
open(p, 'w').write(s)
print("   inserted into board Make.defs")
PY
else
    # The block is already there; make sure every file this patch ships is
    # listed in it.  Idempotent, so re-running after adding a file works.
    python3 - "$NUTTX/boards/arm/rp23xx/common/src/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
anchor = "  CSRCS += rp23xx_hidrpfm.c\n"
assert anchor in s, "hidrpfm line not found"
want = ["rp23xx_usbguard.c", "rp23xx_fscmd.c", "rp23xx_heartbeat.c",
        "rp23xx_gpio_dev.c", "rp23xx_spicallback.c", "mirror_shm.c"]
add = ""
for f in want:
    if f not in s:
        add += "  CSRCS += %s\n" % f
if add:
    s = s.replace(anchor, anchor + add, 1)
    open(p, 'w').write(s)
    print("   added:" + add.replace("\n", " "))
else:
    print("   already present in board Make.defs")
PY
fi

echo "==> hooking the handler into bringup"
if ! grep -q 'rp23xx_hidrpfm_initialize' "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c"; then
    python3 - "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()

decl = ("#ifdef CONFIG_USBHIDDEV_COMPOSITE\n"
        "int rp23xx_hidrpfm_initialize(void);\n"
        "int rp23xx_usbguard_start(void);\n"
        "int rp23xx_fscmd_start(void);\n"
        "#endif\n\n")
anchor = "/****************************************************************************\n * Public Functions\n"
assert anchor in s
s = s.replace(anchor, decl + anchor, 1)

body = """#ifdef CONFIG_USBHIDDEV_COMPOSITE
  /* Register the RPFM frame handlers before NSH connects the composite
   * device; the HID class calls into them from its endpoints.
   */

  ret = rp23xx_hidrpfm_initialize();
  if (ret < 0)
    {
      serr("ERROR: Failed to register RPFM HID handlers: %d\\n", ret);
    }

  /* Arm the escape hatch last: if the host never finishes enumerating the
   * composite, this resets the board into BOOTSEL so a uf2 can be copied in
   * without a human pressing the button.
   */

  ret = rp23xx_usbguard_start();
  if (ret < 0)
    {
      serr("ERROR: Failed to start the USB guard: %d\\n", ret);
    }

  /* The file-transfer worker.  CMD_FS_* frames arrive in the USB interrupt,
   * where the VFS may not be touched; the handler queues them and this thread
   * executes them.
   */

  ret = rp23xx_fscmd_start();
  if (ret < 0)
    {
      serr("ERROR: Failed to start the FS worker: %d\\n", ret);
    }
#endif

"""
ret_anchor = "  return ret;\n}\n"
idx = s.rfind(ret_anchor)
assert idx > 0, "tail not found"
s = s[:idx] + body + s[idx:]
open(p, 'w').write(s)
print("   bringup hooked")
PY
else
    echo "   already hooked"
fi


echo "==> hooking the GPIO character devices into bringup"
if ! grep -q 'rp23xx_gpio_dev_initialize' "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c"; then
    python3 - "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_common_bringup.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()

decl = ("#ifdef CONFIG_DEV_GPIO\n"
        "int rp23xx_gpio_dev_initialize(void);\n"
        "#endif\n\n")
anchor = "/****************************************************************************\n * Public Functions\n"
assert anchor in s, "public functions anchor not found"
s = s.replace(anchor, decl + anchor, 1)

body = """#ifdef CONFIG_DEV_GPIO
  /* Expose every GPIO line as /dev/gpioN.  Registration touches no pads, so
   * this cannot steal a pin from I2C, WS2812 or a PIO state machine: a pad is
   * only configured when somebody writes to it.  That is what makes the
   * onboard LED drivable from NSH instead of from a thread that has to be
   * rebuilt into the firmware.
   */

  ret = rp23xx_gpio_dev_initialize();
  if (ret < 0)
    {
      serr("ERROR: Failed to register the GPIO character devices: %d\\n", ret);
    }
#endif

"""
ret_anchor = "  return ret;\n}\n"
idx = s.rfind(ret_anchor)
assert idx > 0, "tail not found"
s = s[:idx] + body + s[idx:]
open(p, 'w').write(s)
print("   gpio devices hooked")
PY
else
    echo "   already hooked"
fi


echo "==> keeping the onboard LED dark"
python3 "$PATCH/boards/arm/rp23xx/ledoff_patch.py"

echo "==> bounding the I2C FIFO waits (a stuck slave must not hang the CPU)"
python3 "$PATCH/boards/arm/rp23xx/rp23xx_i2c_fifo_bound.py"

echo "==> auto-starting the UI after enumeration + reset forensics"
python3 "$PATCH/boards/arm/rp23xx/rp23xx_ui_autostart.py"

# 独立脚本：rp23xx_ui_autostart.py 开头有 MARKER 短路，树里已经打过标记
# 时它整块 return，所以往同一段里再加分支永远不会生效（实测踩过：
# 脚本打印 "already patched"，固件里却一条 mirror 都没有）。这个用另一个
# marker，可以反复跑。
echo "==> auto-starting the mirror consumer too"
python3 "$PATCH/boards/arm/rp23xx/rp23xx_mirror_autostart.py"

echo "==> registering in Make.defs"
if ! grep -q 'CONFIG_USBHIDDEV' "$NUTTX/drivers/usbdev/Make.defs"; then
    python3 - "$NUTTX/drivers/usbdev/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
anchor = "ifeq ($(CONFIG_USBMSC),y)"
block = """ifeq ($(CONFIG_USBHIDDEV),y)
  CSRCS += hiddev.c hiddev_desc.c
endif

"""
assert anchor in s, "Make.defs anchor not found"
s = s.replace(anchor, block + anchor, 1)
open(p, 'w').write(s)
print("   inserted before USBMSC block")
PY
else
    echo "   already present"
fi

echo "==> registering in Kconfig"
if ! grep -q 'menuconfig USBHIDDEV' "$NUTTX/drivers/usbdev/Kconfig"; then
    cat "$PATCH/drivers/usbdev/Kconfig.hiddev" >> "$NUTTX/drivers/usbdev/Kconfig"
    echo "   appended"
else
    echo "   already present"
fi

if [ "${1:-}" = "--build" ]; then
    echo "==> building"
    cd "$NUTTX"
    export PATH="$PICOTOOL:$PATH"
    make -j8
    echo "==> done: $NUTTX/nuttx.uf2"
fi
