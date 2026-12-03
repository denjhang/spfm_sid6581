#!/usr/bin/env bash
# 把板端改动拉到 WSL 树里，只做编译检查（不烧）
set -e
NUTTX=/home/administrator/nuttx-ws/nuttx
SRC=/mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/nuttx-patch

INC="-I$NUTTX/include -I$NUTTX/arch/arm/include -I$NUTTX/arch/arm/src/rp23xx -I$NUTTX/arch/arm/src/common -I$SRC/boards/arm/rp23xx/common/src"
DEF="-DCONFIG_USBHIDDEV=1 -DCONFIG_USBHIDDEV_COMPOSITE=1 -D__NuttX__"

cp "$SRC/boards/arm/rp23xx/common/src/mirror_shm.c"        "$NUTTX/boards/arm/rp23xx/common/src/"
cp "$SRC/boards/arm/rp23xx/common/src/mirror_shm.h"        "$NUTTX/boards/arm/rp23xx/common/src/"
cp "$SRC/boards/arm/rp23xx/common/src/mirror_hid_proto.h"  "$NUTTX/boards/arm/rp23xx/common/src/"
cp "$SRC/boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c"    "$NUTTX/boards/arm/rp23xx/common/src/"

echo "=== mirror_shm.c ==="
arm-none-eabi-gcc -fsyntax-only $DEF $INC "$NUTTX/boards/arm/rp23xx/common/src/mirror_shm.c" 2>&1 | head -20

echo "=== rp23xx_hidrpfm.c ==="
arm-none-eabi-gcc -fsyntax-only $DEF $INC "$NUTTX/boards/arm/rp23xx/common/src/rp23xx_hidrpfm.c" 2>&1 | head -20

echo "=== apps/mirror/mirror.c ==="
arm-none-eabi-gcc -fsyntax-only $DEF $INC "$SRC/apps/mirror/mirror.c" 2>&1 | head -20

echo "=== apps/oled_ui/oled_ui.c ==="
arm-none-eabi-gcc -fsyntax-only $DEF $INC \
  -I"$SRC/apps/oled_ui/vendor" -I"$SRC/apps/oled_ui/vendor/core" \
  -I"$SRC/apps/oled_ui/vendor/widget" -I"$SRC/apps/oled_ui/vendor/fonts" \
  -I"$SRC/apps/oled_ui/vendor/u8g2" -I"$SRC/apps/oled_ui" \
  -DLM_USER_CONFIG \
  "$SRC/apps/oled_ui/oled_ui.c" 2>&1 | head -20

echo "=== done ==="
