#!/bin/bash
# Build one hot-loadable ELF app from nuttx-patch/apps/<name>.
# Usage: mkapp.sh <name>
set -e
export PATH=/home/administrator/picotool/build:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
NAME="$1"
REPO=/mnt/e/working/zcode-projects/spfm_sid6581
APPS=/home/administrator/nuttx-ws/apps
NUTTX=/home/administrator/nuttx-ws/nuttx
SRC=$REPO/nuttx-build/nuttx-patch/apps/$NAME
DEST=$APPS/examples/elf/tests/$NAME

[ -d "$SRC" ] || { echo "no such app: $SRC"; exit 1; }

mkdir -p "$DEST"
cp -a "$SRC"/. "$DEST"/

# 每个 app 目录都要有自己的 Kconfig，否则 kconfig 生成 depend 规则时找不到
# 目标，报 `No rule to make target 'depend'`。内容可以只有版权头。
if [ ! -f "$DEST/Kconfig" ]; then
    cat > "$DEST/Kconfig" <<'KEOF'
############################################################################
# apps/examples/elf/tests/APPNAME/Kconfig
############################################################################
KEOF
    sed -i "s/APPNAME/$NAME/" "$DEST/Kconfig"
fi

python3 - "$APPS/examples/elf/tests/Make.defs" "$NAME" <<'PY'
import sys
p, name = sys.argv[1], sys.argv[2]
s = open(p).read()
line = "  CONFIGURED_APPS += $(APPDIR)/examples/elf/tests/%s\n" % name
if line in s:
    print("already registered")
else:
    anchor = "  CONFIGURED_APPS += $(APPDIR)/examples/elf/tests/hello\n"
    assert anchor in s, "anchor not found"
    s = s.replace(anchor, anchor + line, 1)
    open(p, 'w').write(s)
    print("registered", name)
PY

cd "$NUTTX"
make -j8 2>&1 | grep -viE "^CC:|^AS:|^IN:|^LN:|^Create|^Register|^MK|^AR:|^CP:" | tail -20

echo "=== artifact ==="
ls -l "$APPS/bin/$NAME" && md5sum "$APPS/bin/$NAME"
cp "$APPS/bin/$NAME" "$REPO/nuttx-build/tmp/$NAME.elf"
