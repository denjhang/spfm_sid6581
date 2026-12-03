# Makefile - 增量构建 oled_ui.c + LUMEN → WASM
#
# 为什么不用"一条 emcc 编全部"的写法：那样每次改动都重编 26 个 .c，
# 再对整块 wasm 跑一遍优化，完全没有增量。正常 C 项目的节奏是
# 只编改动的那个 .c（约 1 秒）+ 链接。
#
#   make -j8      # 增量
#   make clean
#
# emscripten 安装/配置的坑见 docs/SDK_应用层分离与模拟器框架.md §6.2.1

APP    := ../../nuttx-patch/apps/oled_ui
OUT    := out
OBJ    := obj
EMCC   ?= /d/msys64/ucrt64/lib/emscripten/emcc

# 板上 Makefile 里的同一批源文件，去掉 sh1107_page.c / enc.c（由 stubs.c 顶替）
APP_SRCS := \
  $(APP)/oled_ui.c \
  $(APP)/vendor/core/lm_anim.c \
  $(APP)/vendor/core/lm_gfx.c \
  $(APP)/vendor/core/lm_input.c \
  $(APP)/vendor/core/lm_math.c \
  $(APP)/vendor/core/lm_overlay.c \
  $(APP)/vendor/core/lm_settings.c \
  $(APP)/vendor/core/lm_ui.c \
  $(APP)/vendor/widget/lm_icons.c \
  $(APP)/vendor/widget/lm_menu.c \
  $(APP)/vendor/widget/lm_widgets.c \
  $(APP)/vendor/fonts/u8g2_fonts_subset.c \
  $(APP)/vendor/u8g2/u8g2_setup.c \
  $(APP)/vendor/u8g2/u8g2_font.c \
  $(APP)/vendor/u8g2/u8g2_ll_hvline.c \
  $(APP)/vendor/u8g2/u8g2_hvline.c \
  $(APP)/vendor/u8g2/u8g2_intersection.c \
  $(APP)/vendor/u8g2/u8g2_kerning.c \
  $(APP)/vendor/u8g2/u8x8_setup.c \
  $(APP)/vendor/u8g2/u8x8_display.c \
  $(APP)/vendor/u8g2/u8x8_cad.c \
  $(APP)/vendor/u8g2/u8x8_byte.c \
  $(APP)/vendor/u8g2/u8x8_gpio.c \
  $(APP)/vendor/u8g2/u8x8_8x8.c

SIM_SRCS := stubs.c bridge.c

SRCS := $(APP_SRCS) $(SIM_SRCS)

# 目标文件名拍平到 obj/（vendor 里没有同名 .c）
OBJS := $(patsubst %.c,$(OBJ)/%.o,$(notdir $(SRCS)))

# make 靠 vpath 找源文件，规则才能写成最简单的 obj/%.o: %.c
vpath %.c $(APP) $(APP)/vendor/core $(APP)/vendor/widget \
          $(APP)/vendor/fonts $(APP)/vendor/u8g2 .

INCS := -I$(APP)/vendor -I$(APP)/vendor/core -I$(APP)/vendor/widget \
        -I$(APP)/vendor/fonts -I$(APP)/vendor/u8g2 -I$(APP) -I.

# -Dmain=oled_ui_main：把 oled_ui.c 的 main() 改名成可调用入口（bridge.c 用）
# -DLM_USER_CONFIG：启用 lm_user_config.h（128x128）
# 不加 -ffast-math：浮点必须逐位可复现
DEFS := -Dmain=oled_ui_main -DLM_USER_CONFIG

CFLAGS := -O2 -std=gnu11 -Wall $(INCS) $(DEFS)

EXPORTS := '["_sim_boot","_sim_set_enter","_sim_post_step","_sim_fb","_sim_dump_frame","_sim_state","_sim_pixel_xy","_malloc","_free"]'

.PHONY: all clean check

all: $(OUT)/oled_ui.js

$(OBJ)/%.o: %.c
	@mkdir -p $(OBJ)
	$(EMCC) -c $(CFLAGS) $< -o $@

# ASYNCIFY 会让链接阶段对整块 wasm 插桩，很慢。默认关；
# 需要主循环持续跑（浏览器里动画）时才开：make ASYNCIFY=1
ASYNCIFY ?= 0
ifeq ($(ASYNCIFY),1)
ASFLAGS := -sASYNCIFY -sASYNCIFY_STACK_SIZE=65536
else
ASFLAGS :=
endif

$(OUT)/oled_ui.js: $(OBJS) check
	@mkdir -p $(OUT)
	$(EMCC) $(OBJS) -O2 -o $@ \
	  $(ASFLAGS) \
	  -sALLOW_MEMORY_GROWTH=0 \
	  -sINITIAL_MEMORY=2097152 \
	  -sEXPORTED_FUNCTIONS=$(EXPORTS) \
	  -sEXPORTED_RUNTIME_METHODS='["ccall","cwrap","HEAPU8"]' \
	  -sMODULARIZE=1 \
	  -sEXPORT_NAME=createOledUI \
	  -sENVIRONMENT=web,node

check:
	@test -f $(APP)/oled_ui.c || (echo "缺 $(APP)/oled_ui.c" >&2; exit 2)
	@test -x $(EMCC) || (echo "缺 emcc: $(EMCC)" >&2; exit 2)

clean:
	rm -rf $(OBJ) $(OUT)
