############################################################################
# apps/examples/elf/tests/mirror/Makefile
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = mirror
PRIORITY  = 100
STACKSIZE = 2048
MODULE    = m
MAINSRC   = mirror.c

CFLAGS += -I$(APPDIR)/../nuttx/boards/arm/rp23xx/common/src

include $(APPDIR)/Application.mk
