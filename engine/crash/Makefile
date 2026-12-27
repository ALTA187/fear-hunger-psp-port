TARGET = crash
OBJS = main.o entry.o
PRX_EXPORTS = exports.exp
USE_KERNEL_LIBS = 1
CFLAGS = -O2 -G0 -Wall
ASFLAGS = -G0
LIBS =
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
