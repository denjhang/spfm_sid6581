#!/usr/bin/env bash
# xcheck - 证明 index.html 里那份 Keys 和 vendor/core/lm_input.c 是同一个东西。
#
# 为什么要它：index.html 的按键状态机是手抄的。M3 要用镜像去验板上的交互，
# 如果抄错了，验的就是"我抄得对不对"。这里的对拍是那条推理的地基。
#
# 做法：同一份电平时间线（gen_seq.js 生成），一边喂真的 lm_input.c，
# 一边喂 index.html 里抠出来的 Keys 类，两边的事件序列必须逐字节相同。
#
#   bash nuttx-build/simh5/xcheck/run.sh
#
# 依赖：mingw64 的 gcc 必须在 PATH 里 —— gcc 的 cc1 要加载 libz-1.dll 之类，
# 只给绝对路径不给 PATH 会以 rc=1 静默失败（没有诊断信息，很难查）。

set -e
cd "$(dirname "$0")"

VENDOR="../../nuttx-patch/apps/oled_ui/vendor/core"
CC="${CC:-/d/msys64/mingw64/bin/gcc.exe}"

if [ ! -f "$VENDOR/lm_input.c" ]; then
  echo "找不到 $VENDOR/lm_input.c" >&2
  exit 2
fi

echo "== 编译参考实现 =="
PATH="/d/msys64/mingw64/bin:$PATH" "$CC" -O1 -I "$VENDOR" \
  keys_ref.c "$VENDOR/lm_input.c" -o keys_ref.exe
echo "   keys_ref.exe ok"

echo "== 生成时间线 =="
node gen_seq.js > seq.txt
echo "   $(wc -l < seq.txt) 拍"

echo "== 跑两份实现 =="
./keys_ref.exe < seq.txt | tr -d '\r' > ref.txt
node keys_js.js < seq.txt | tr -d '\r' > js.txt

echo "   ref: $(wc -l < ref.txt) events"
echo "   js : $(wc -l < js.txt) events"

if diff -q ref.txt js.txt > /dev/null; then
  echo
  echo "== PASS：事件序列逐字节相同 =="
else
  echo
  echo "== FAIL：两份实现分家 =="
  diff ref.txt js.txt | head -40
  exit 1
fi
