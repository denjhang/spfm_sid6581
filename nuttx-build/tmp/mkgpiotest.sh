#!/bin/bash
set -e
export PATH=/home/administrator/picotool/build:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
REPO=/mnt/e/working/zcode-projects/spfm_sid6581
APPS=/home/administrator/nuttx-ws/apps
NUTTX=/home/administrator/nuttx-ws/nuttx
DEST=$APPS/examples/elf/tests/gpiotest

mkdir -p "$DEST"
cp "$REPO/nuttx-build/nuttx-patch/apps/gpiotest/gpiotest.c" "$DEST/"
cp "$REPO/nuttx-build/nuttx-patch/apps/gpiotest/Makefile"   "$DEST/"

python3 - "$APPS/examples/elf/tests/Make.defs" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
line = "  CONFIGURED_APPS += $(APPDIR)/examples/elf/tests/gpiotest\n"
if 'gpiotest' in s:
    print("already registered")
else:
    anchor = "  CONFIGURED_APPS += $(APPDIR)/examples/elf/tests/hello\n"
    assert anchor in s
    s = s.replace(anchor, anchor + line, 1)
    open(p, 'w').write(s)
    print("registered")
PY

cd "$NUTTX"
make -j8 2>&1 | grep -viE "^CC:|^AS:|^IN:|^LN:|^Create|^Register|^MK|^AR:|^CP:" | tail -15
echo "=== artifact ==="
ls -l "$APPS/bin/gpiotest" && md5sum "$APPS/bin/gpiotest"
cp "$APPS/bin/gpiotest" "$REPO/nuttx-build/tmp/gpiotest.elf"
