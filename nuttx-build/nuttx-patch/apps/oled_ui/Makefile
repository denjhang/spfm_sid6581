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
# 实时投屏走 HID 上行（boards/arm/rp23xx/common/src/mirror_shm.c + mirror.elf）。
# CDC 那条（mirror_stream.c）先不进固件：HID 已经枚举好、不用开第二路 CDC。
# 真要切回串口，把下面这行的注释去掉，并把 mirror_proto.h 放到能 include 的地方。
# CSRCS += mirror_stream.c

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
CFLAGS += -I$(APPDIR)/../nuttx/boards/arm/rp23xx/common/src
CFLAGS += -DLM_USER_CONFIG
CFLAGS += -fsingle-precision-constant

include $(APPDIR)/Application.mk
