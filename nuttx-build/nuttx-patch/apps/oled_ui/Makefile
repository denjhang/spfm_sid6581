############################################################################
# apps/examples/elf/tests/oled_ui/Makefile
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = oled_ui
PRIORITY  = 100
STACKSIZE = 8192
MODULE    = m
MAINSRC   = oled_ui.c

CSRCS  = sh1107_page.c
CSRCS += enc.c
# 实时镜像：每帧把画面打成 2058 字节的包从 /dev/ttyGS0 发出去。
# 协议定义在 simimgui/src/mirror/mirror_proto.h（PC 端同一份）。
CSRCS += mirror_stream.c

# LUMEN（core + widget + fonts）
CSRCS += vendor/core/lm_anim.c
CSRCS += vendor/core/lm_gfx.c
CSRCS += vendor/core/lm_input.c
CSRCS += vendor/core/lm_math.c
CSRCS += vendor/core/lm_overlay.c
CSRCS += vendor/core/lm_settings.c
CSRCS += vendor/core/lm_ui.c
CSRCS += vendor/widget/lm_icons.c
CSRCS += vendor/widget/lm_menu.c
CSRCS += vendor/widget/lm_widgets.c
CSRCS += vendor/fonts/u8g2_fonts_subset.c

# 最小 u8g2：只要字体渲染和一个虚拟显示，不要任何真实面板驱动
# （面板在我们自己的 sh1107_page.c 里）
CSRCS += vendor/u8g2/u8g2_setup.c
CSRCS += vendor/u8g2/u8g2_font.c
CSRCS += vendor/u8g2/u8g2_ll_hvline.c
CSRCS += vendor/u8g2/u8g2_hvline.c
CSRCS += vendor/u8g2/u8g2_intersection.c
CSRCS += vendor/u8g2/u8g2_kerning.c
CSRCS += vendor/u8g2/u8x8_setup.c
CSRCS += vendor/u8g2/u8x8_display.c
CSRCS += vendor/u8g2/u8x8_cad.c
CSRCS += vendor/u8g2/u8x8_byte.c
CSRCS += vendor/u8g2/u8x8_gpio.c
CSRCS += vendor/u8g2/u8x8_8x8.c

CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/vendor
CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/vendor/core
CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/vendor/widget
CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/vendor/fonts
CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/vendor/u8g2
# 实时镜像协议头（mirror_proto.h）与 PC 端共用同一个文件，不复制
CFLAGS += -I$(APPDIR)/examples/elf/tests/oled_ui/../../../../../simimgui/src/mirror
CFLAGS += -I$(APPDIR)/../boards/arm/rp23xx/common/src
CFLAGS += -DLM_USER_CONFIG
CFLAGS += -fsingle-precision-constant

include $(APPDIR)/Application.mk
