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
         "endif\n\n")
s = s.replace(anchor, block + anchor, 1)
open(p, 'w').write(s)
print("   inserted into board Make.defs")
PY
elif ! grep -q 'rp23xx_usbguard' "$NUTTX/boards/arm/rp23xx/common/src/Make.defs"; then
    python3 - "$NUTTX/boards/arm/rp23xx/common/src/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
anchor = "  CSRCS += rp23xx_hidrpfm.c\n"
assert anchor in s
s = s.replace(anchor, anchor + "  CSRCS += rp23xx_usbguard.c\n", 1)
open(p, 'w').write(s)
print("   guard added to board Make.defs")
PY
else
    echo "   already present in board Make.defs"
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
