#!/bin/bash
set -e
NUTTX=/home/administrator/nuttx-ws/nuttx
cd "$NUTTX"
bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/apply_hiddev.sh 2>&1 | tail -4
bash /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/sync_apps.sh 2>&1 | tail -4
PATH=/home/administrator/picotool/build:$PATH make -j8 2>&1 | tail -12
cp "$NUTTX/nuttx.uf2" /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/nuttx-hidmirror-build.uf2
md5sum /mnt/e/working/zcode-projects/spfm_sid6581/nuttx-build/nuttx-hidmirror-build.uf2
