#!/usr/bin/env bash
# build.sh - 把板上那一份 oled_ui.c + LUMEN 原样编成 WASM
#
# 判据（M2）：oled_ui.c 和 vendor/ 里一个字节都不改；这个脚本只负责
#   1) 顶替两个平台层（sh1107_page.c / enc.c）→ wasm/stubs.c
#   2) 用 -Dmain=oled_ui_main 把它的 main() 变成可调用入口 → wasm/bridge.c
#   3) -O2、无 -ffast-math（浮点必须逐位可复现）
#
#   bash nuttx-build/simh5/wasm/build.sh
#
# 产物：nuttx-build/simh5/wasm/out/oled_ui.js + oled_ui.wasm
#
# emscripten 的安装与坑见 docs/SDK_应用层分离与模拟器框架.md §6.2.1
# 简要：LLVM_ROOT 必须指向 ucrt64/opt/emscripten-llvm/bin（clang 24），
#       PATH 里要有 ucrt64/bin（clang 需要 libz-1.dll）。

set -e
cd "$(dirname "$0")"

APP="../../nuttx-patch/apps/oled_ui"
OUT="out"
EMCC="${EMCC:-/d/msys64/ucrt64/lib/emscripten/emcc}"

if [ ! -f "$APP/oled_ui.c" ]; then
  echo "找不到 $APP/oled_ui.c" >&2
  exit 2
fi
if [ ! -x "$EMCC" ]; then
  echo "找不到 emcc：$EMCC" >&2
  echo "装法见 docs/SDK_应用层分离与模拟器框架.md §6.2.1" >&2
  exit 2
fi

export PATH="/d/msys64/ucrt64/bin:/d/msys64/usr/bin:$PATH"

mkdir -p "$OUT"

# 板上那一份的全部源文件（照 Makefile，去掉 sh1107_page.c 和 enc.c）
SRCS="
  $APP/oled_ui.c
  stubs.c
  bridge.c
  $APP/vendor/core/lm_anim.c
  $APP/vendor/core/lm_gfx.c
  $APP/vendor/core/lm_input.c
  $APP/vendor/core/lm_math.c
  $APP/vendor/core/lm_overlay.c
  $APP/vendor/core/lm_settings.c
  $APP/vendor/core/lm_ui.c
  $APP/vendor/widget/lm_icons.c
  $APP/vendor/widget/lm_menu.c
  $APP/vendor/widget/lm_widgets.c
  $APP/vendor/fonts/u8g2_fonts_subset.c
  $APP/vendor/u8g2/u8g2_setup.c
  $APP/vendor/u8g2/u8g2_font.c
  $APP/vendor/u8g2/u8g2_ll_hvline.c
  $APP/vendor/u8g2/u8g2_hvline.c
  $APP/vendor/u8g2/u8g2_intersection.c
  $APP/vendor/u8g2/u8g2_kerning.c
  $APP/vendor/u8g2/u8x8_setup.c
  $APP/vendor/u8g2/u8x8_display.c
  $APP/vendor/u8g2/u8x8_cad.c
  $APP/vendor/u8g2/u8x8_byte.c
  $APP/vendor/u8g2/u8x8_gpio.c
  $APP/vendor/u8g2/u8x8_8x8.c
"

INCS="
  -I$APP/vendor
  -I$APP/vendor/core
  -I$APP/vendor/widget
  -I$APP/vendor/fonts
  -I$APP/vendor/u8g2
  -I$APP
  -I.
"

# 关键：main 改名，别和 emscripten 的 main 冲突；ASYNCIFY 让主循环能 yield。
DEFS="-Dmain=oled_ui_main -DLM_USER_CONFIG -fsingle-precision-constant"

EXPORTS='["_sim_boot","_sim_set_enter","_sim_post_step","_sim_fb","_sim_dump_frame","_sim_state","_sim_pixel_xy","_malloc","_free"]'

echo "== emcc =="
"$EMCC" $SRCS $INCS $DEFS \
  -O2 \
  -std=gnu11 \
  -Wall \
  -sASYNCIFY \
  -sASYNCIFY_STACK_SIZE=65536 \
  -sALLOW_MEMORY_GROWTH=0 \
  -sINITIAL_MEMORY=2097152 \
  -sEXPORTED_FUNCTIONS="$EXPORTS" \
  -sEXPORTED_RUNTIME_METHODS='["ccall","cwrap","HEAPU8"]' \
  -sMODULARIZE=1 \
  -sEXPORT_NAME=createOledUI \
  -sENVIRONMENT=web,node \
  -o "$OUT/oled_ui.js"

echo "   $(ls -l "$OUT/oled_ui.wasm" | awk '{print $5}') bytes wasm"
