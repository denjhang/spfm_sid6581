#!/usr/bin/env bash
# 无头探针构建：mirrorprobe 链接 GUI 的 mirror_hid.cpp / png_write.c
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SIM=$HERE/../simimgui
SRC=$HERE/../nuttx-patch

g++ -O2 -std=c++11 -o "$HERE/mirrorprobe.exe" \
    "$HERE/mirrorprobe.cpp" \
    "$SIM/src/mirror/mirror_hid.cpp" \
    "$SIM/src/core/png_write.c" \
    -I"$SIM/src" -I"$SIM/src/core" -I"$SIM/src/mirror" \
    -I"$SRC/boards/arm/rp23xx/common/src" \
    -lhid -lsetupapi -lwinmm

echo "built $HERE/mirrorprobe.exe"

g++ -O2 -std=c++11 -o "$HERE/libsoak.exe" \
    "$HERE/libsoak.cpp" \
    "$SIM/src/mirror/mirror_hid.cpp" \
    "$SIM/src/core/png_write.c" \
    -I"$SIM/src" -I"$SIM/src/core" -I"$SIM/src/mirror" \
    -I"$SRC/boards/arm/rp23xx/common/src" \
    -lhid -lsetupapi -lwinmm -lcfgmgr32

echo "built $HERE/libsoak.exe"
