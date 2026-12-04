#!/usr/bin/env bash
# 三个"救板子"小工具的构建脚本。
#
# 它们解决的问题：板子 EP0 卡死（GET_REPORT / SET_REPORT 全部 5 秒超时），
# 串口和 HID 都发不出 reboot，人又在几百公里外按不到复位键。
#
#   serreboot   纯 WriteFile 发 reboot（不碰任何控制请求）
#   hidbootsel  通过 HID 发 CMD_BOOTSEL(0x20)，让板子自己复位进 BOOTSEL
#   hubcycle    对 USB 端口发 IOCTL_USB_HUB_CYCLE_PORT（真断电重上电）
#   soak        按给定节奏硬灌 GET_REPORT，用来量"多久会楔死"
#   recycle     每 N 秒重开句柄，用来分清楔死是主机侧还是设备侧
#
# 必须在 MSYS2 里构建（Git Bash 的 gcc 不是 mingw 那个）。
set -e
HERE=$(cd "$(dirname "$0")" && pwd)

CFLAGS="-O1 -Wall"

gcc $CFLAGS -o "$HERE/serreboot.exe"  "$HERE/serreboot.c"
gcc $CFLAGS -o "$HERE/hidbootsel.exe" "$HERE/hidbootsel.c"  -lhid -lsetupapi
gcc $CFLAGS -o "$HERE/hubcycle.exe"   "$HERE/hubcycle.c"    -lsetupapi -luuid
gcc $CFLAGS -o "$HERE/soak.exe"       "$HERE/soak.c"        -lhid -lsetupapi -lwinmm
gcc $CFLAGS -o "$HERE/recycle.exe"    "$HERE/recycle.c"     -lhid -lsetupapi -lwinmm

echo "built:"
echo "  $HERE/serreboot.exe"
echo "  $HERE/hidbootsel.exe"
echo "  $HERE/hubcycle.exe"
echo "  $HERE/soak.exe"
echo "  $HERE/recycle.exe"
