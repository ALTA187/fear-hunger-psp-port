TARGET = fearhunger
OBJS = src/main.o src/json.o src/image.o src/mv.o src/game.o src/script.o src/battle.o src/audio.o src/text.o src/ui.o src/plat_psp.o src/screen.o src/anim.o src/terms.o src/evb.o \
	third_party/ogg/bitwise.o third_party/ogg/framing.o \
	third_party/tremor/mdct.o third_party/tremor/block.o third_party/tremor/window.o \
	third_party/tremor/synthesis.o third_party/tremor/info.o third_party/tremor/floor1.o \
	third_party/tremor/floor0.o third_party/tremor/vorbisfile.o third_party/tremor/res012.o \
	third_party/tremor/mapping0.o third_party/tremor/registry.o third_party/tremor/codebook.o \
	third_party/tremor/sharedbook.o

BUILD_PRX = 1
PSP_FW_VERSION = 660

CFLAGS = -O3 -ffast-math -G0 -Wall -Wextra -std=gnu99 -D_GNU_SOURCE -DVAR_ARRAYS -I$(PSPDEV)/psp/include/freetype2 -Ithird_party/include -Ithird_party/tremor
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)
LIBDIR =

LIBS = -lpspgu -lpspdmac -lpspkubridge -lpspdebug -lpspdisplay -lpspge -lpspctrl -lpsppower -lpsprtc -lpspaudio -lfreetype -lpng -lbz2 -lz -lm
LDFLAGS =

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = Fear and Hunger
ifneq ($(wildcard xmb/ICON0.PNG),)
PSP_EBOOT_ICON = xmb/ICON0.PNG
endif
ifneq ($(wildcard xmb/PIC1.PNG),)
PSP_EBOOT_PIC1 = xmb/PIC1.PNG
endif
ifneq ($(wildcard xmb/SND0.AT3),)
PSP_EBOOT_SND0 = xmb/SND0.AT3
endif
PSP_LARGE_MEMORY = 1

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

# A changed header rebuilds every file that includes it (the .d files), and a
# changed Makefile rebuilds everything: objects that disagree about a struct
# link without an error and crash at the start.
CFLAGS += -MMD -MP
$(OBJS): Makefile
-include $(OBJS:.o=.d)

src/script.o: src/evdiff.inc src/evdtime.inc

# exact arithmetic: 0.9 must stay 0.9 when damage is rounded
src/battle.o: CFLAGS += -fno-fast-math
src/battle.o: src/fhbattle.c src/fighttest.inc src/statustest.inc src/aitest.inc
