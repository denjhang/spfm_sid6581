#!/bin/bash
# 在 WSL 里重编固件（不烧）。由 Windows 侧用 wsl.exe -d Ubuntu-24.04 -- bash 调用。
set -e
NUTTX=/home/administrator/nuttx-ws/nuttx
cd "$NUTTX"
bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/apply_hiddev.sh 2>&1 | tail -3
PATH=/home/administrator/picotool/build:$PATH make -j8 2>&1 | tail -8
cp "$NUTTX/nuttx.uf2" /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/nuttx-hidmirror-build.uf2
md5sum /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/nuttx-hidmirror-build.uf2
