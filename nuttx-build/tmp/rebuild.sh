#!/bin/bash
set -e
export PATH=/home/administrator/picotool/build:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
cd /home/administrator/nuttx-ws/nuttx
make -j8 2>&1 | tail -20
echo "=== artifact ==="
ls -l nuttx.uf2
md5sum nuttx.uf2
