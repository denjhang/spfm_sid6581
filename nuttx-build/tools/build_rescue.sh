#!/usr/bin/env bash
# "诊断 + 救板子 + 压测" 这一整套工具的统一构建脚本。
#
# 它们解决的问题：板子 EP0 卡死（GET_REPORT / SET_REPORT 全部 5 秒超时），
# 设备却仍然枚举着；串口发不出 reboot，人又可能不在板子旁边。
#
#   wedgediag   卡死瞬间分步定性（同句柄 / 重开 / OUT 方向 / 串口）
#   dualprobe   同时握串口 + HID，验证"串口能不能当活着的见证"
#   soak        按节奏硬灌 GET_REPORT，量"多久会卡"
#   soakrecover 长压测 + **自动端口复位自愈**，出 PASS/FAIL
#   unwedge     对已经卡死的板子逐个试恢复手段
#   serreboot   纯 WriteFile 发 reboot（不碰任何控制请求）
#   hidbootsel  通过 HID 发 CMD_BOOTSEL，让板子自己复位进 BOOTSEL
#   hubcycle    对 USB 端口发 IOCTL_USB_HUB_CYCLE_PORT（真断 VBUS）
#   recycle     每 N 秒重开句柄，分清主机侧还是设备侧
#
# 必须在 MSYS2 里构建（Git Bash 的 gcc 不是 mingw 那个）。
set -e
HERE=$(cd "$(dirname "$0")" && pwd)

CFLAGS="-O1 -Wall"
HIDLIB="-lhid -lsetupapi"

gcc $CFLAGS -o "$HERE/serreboot.exe"    "$HERE/serreboot.c"
gcc $CFLAGS -o "$HERE/hidbootsel.exe"   "$HERE/hidbootsel.c"  $HIDLIB
gcc $CFLAGS -o "$HERE/hubcycle.exe"     "$HERE/hubcycle.c"    -lsetupapi -luuid
gcc $CFLAGS -o "$HERE/soak.exe"         "$HERE/soak.c"        $HIDLIB -lwinmm
gcc $CFLAGS -o "$HERE/recycle.exe"      "$HERE/recycle.c"     $HIDLIB -lwinmm
gcc $CFLAGS -o "$HERE/wedgediag.exe"    "$HERE/wedgediag.c"   $HIDLIB -lwinmm
gcc $CFLAGS -o "$HERE/dualprobe.exe"    "$HERE/dualprobe.c"   $HIDLIB -lwinmm
gcc $CFLAGS -o "$HERE/soakrecover.exe"  "$HERE/soakrecover.c" $HIDLIB -lwinmm -lcfgmgr32
gcc $CFLAGS -o "$HERE/unwedge.exe"      "$HERE/unwedge.c"     $HIDLIB

echo "built:"
for t in serreboot hidbootsel hubcycle soak recycle wedgediag dualprobe soakrecover unwedge; do
    echo "  $HERE/$t.exe"
done
