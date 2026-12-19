ifeq ($(strip $(PS3DEV)),)
  $(error Set PS3DEV to the ps3dev toolchain root)
endif

PSL1GHT ?= $(PS3DEV)
PORTLIBS := $(PS3DEV)/portlibs/ppu
PREFIX := $(PS3DEV)/ppu/bin/ppu-
CC := $(PREFIX)gcc
LD := $(PREFIX)gcc
AR := $(PREFIX)ar
NM := $(PREFIX)nm
READELF := $(PREFIX)readelf
SPRXLINKER := $(PS3DEV)/bin/sprxlinker
FSELF := $(PS3DEV)/bin/fself
MAKE_SELF_NPDRM := $(PS3DEV)/bin/make_self_npdrm
PKG := $(PS3DEV)/bin/pkg

DEBUG ?= 0
PROFILE ?= 0
ifeq ($(DEBUG),1)
  BUILD := build_dbg
  DEBUG_FLAGS := -DPS3_DEBUG -DZDEBUG -g
else ifeq ($(PROFILE),1)
  # Release code plus the frame probe and the UDP log, for hardware timings.
  BUILD := build_prof
  DEBUG_FLAGS := -DPS3_PROFILE
else
  BUILD := build
  DEBUG_FLAGS :=
endif

SPU_CC := $(PS3DEV)/spu/bin/spu-gcc
BIN2S := $(PS3DEV)/bin/bin2s
PPU_AS := $(PREFIX)as
SPU_CFLAGS := -O2 -Wall -ffunction-sections -fdata-sections -I$(PS3DEV)/spu/include
SPU_LDFLAGS := -Wl,--gc-sections -L$(PS3DEV)/spu/lib
SPU_LIBS := -lsputhread
SPU_MIX_ELF := $(BUILD)/spu/spu_mix.elf
SPU_MIX_OBJ := $(BUILD)/obj/spu_mix_elf.o
SPU_BATCH_ELF := $(BUILD)/spu/spu_batch.elf
SPU_BATCH_OBJ := $(BUILD)/obj/spu_batch_elf.o

TITLE := SRB2Kart
TITLE_ID := KARTPS300
CONTENT_ID := UP0001-$(TITLE_ID)_00-0000000000000000

ifneq ($(wildcard ps3/ICON0.PNG),)
  ICON0 := ps3/ICON0.PNG
else
  ICON0 := $(PS3DEV)/bin/ICON0.PNG
endif

BASE_CFLAGS := -O2 -Wall -mno-altivec -fsigned-char -ffp-contract=off
CPPFLAGS := -D_PS3 -DUNIXCOMMON -DHWRENDER -DNO_IPV6 -DHAVE_BLUA -DHAVE_PNG \
  -DHAVE_ZLIB -DHAVE_CURL -DHAVE_THREADS -DCOMPVERSION $(DEBUG_FLAGS) \
  -Isrc/ps3/include -Isrc/ps3/thirdparty/libogg-1.3.6/include \
  -Isrc/ps3/thirdparty/libvorbis-1.3.7/include -Isrc/ps3/thirdparty/libvorbis-1.3.7/lib \
  -I$(PSL1GHT)/ppu/include -I$(PORTLIBS)/include -I$(PORTLIBS)/include/libpng14
CFLAGS := $(BASE_CFLAGS) -mminimal-toc
LDFLAGS := -Wl,--no-multi-toc -L$(PSL1GHT)/ppu/lib -L$(PORTLIBS)/lib
LIBS := -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lpng14 -lz -lrsx \
  -lgcm_sys -lio -laudio -lsysutil -lrt -llv2 -lnet -lnetctl -lsysmodule -lm

# Full TOC (no -mminimal-toc) only for code the OpenGL renderer runs every frame; the TOC is 64 KB.
RENDERER_HOT := r_bsp r_main r_things v_video p_slopes m_fixed tables \
  p_mobj p_map p_maputl p_user p_tick p_spec p_enemy p_inter p_sight k_kart
HW_HOT := hw_main hw_bsp hw_cache hw_clip hw_draw hw_light hw_md2 r_opengl/r_opengl
HOT_OBJECTS := $(addprefix $(BUILD)/obj/src/,$(addsuffix .o,$(RENDERER_HOT))) \
  $(addprefix $(BUILD)/obj/src/hardware/,$(addsuffix .o,$(HW_HOT)))

PS3_OGG_SOURCES := \
  src/ps3/thirdparty/libogg-1.3.6/src/bitwise.c \
  src/ps3/thirdparty/libogg-1.3.6/src/framing.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/mdct.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/block.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/window.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/synthesis.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/info.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/floor0.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/floor1.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/res0.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/mapping0.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/registry.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/codebook.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/sharedbook.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/smallft.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/vorbisfile.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/analysis.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/bitrate.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/envelope.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/lpc.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/lsp.c \
  src/ps3/thirdparty/libvorbis-1.3.7/lib/psy.c
EXCLUDED_SRCS := src/discord.c src/stun.c src/i_addrinfo.c src/strcasestr.c src/r_draw8.c \
  src/r_draw16.c src/t_facon.c src/t_fsin.c src/t_ftan.c src/t_tan2a.c
# OpenGL renderer on ps3gl; hw3sound.c is the unused 3D sound driver.
HW_SOURCES := $(filter-out src/hardware/hw3sound.c,$(wildcard src/hardware/*.c)) \
  src/hardware/r_opengl/r_opengl.c
SOURCES := $(filter-out $(EXCLUDED_SRCS),$(wildcard src/*.c)) $(HW_SOURCES) \
  $(wildcard src/blua/*.c) $(wildcard src/ps3/*.c) \
  $(wildcard src/ps3/gl/*.c) $(wildcard src/ps3/thirdparty/*.c) \
  $(PS3_OGG_SOURCES)
OBJECTS := $(patsubst %.c,$(BUILD)/obj/%.o,$(SOURCES))
SETJMP_OBJ := $(BUILD)/obj/src/ps3/ps3_setjmp.o
ELF := $(BUILD)/srb2kart_ps3.elf
COMPTIME_HEADER := $(BUILD)/gen/comptime.h

.PHONY: all clean self pkg linkcheck undef tocprobe

all: $(ELF)

$(BUILD)/obj/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/obj/src/comptime.o: CPPFLAGS += -I$(BUILD)/gen
$(BUILD)/obj/src/comptime.o: $(COMPTIME_HEADER)

$(BUILD)/obj/src/ps3/%.o: CFLAGS := $(BASE_CFLAGS)
$(BUILD)/obj/src/ps3/thirdparty/%.o: CFLAGS := $(BASE_CFLAGS) -mminimal-toc -Wno-unused-variable
$(BUILD)/obj/src/ps3/i_sound.o: CFLAGS += -Wno-unused-variable
$(HOT_OBJECTS): CFLAGS := $(BASE_CFLAGS)

$(SETJMP_OBJ): src/ps3/ps3_setjmp.S
	@mkdir -p $(@D)
	$(CC) -mno-altivec -c $< -o $@

$(COMPTIME_HEADER):
	@mkdir -p $(@D)
	@revision=$$(git -c safe.directory='*' rev-parse --short=8 HEAD 2>/dev/null || echo unknown); \
	  printf 'const char *compbranch = "ps3";\nconst char *comprevision = "%s";\n' "$$revision" > $@

$(SPU_MIX_ELF): src/ps3/spu/spu_mix.c src/ps3/spu/spu_mix_shared.h
	@mkdir -p $(@D)
	$(SPU_CC) $(SPU_CFLAGS) $(SPU_LDFLAGS) -o $@ src/ps3/spu/spu_mix.c $(SPU_LIBS)

$(SPU_MIX_OBJ): $(SPU_MIX_ELF)
	@mkdir -p $(@D)
	$(BIN2S) -a 128 $(SPU_MIX_ELF) | $(PPU_AS) -o $@

$(SPU_BATCH_ELF): src/ps3/spu/spu_batch.c src/ps3/spu/spu_batch_shared.h
	@mkdir -p $(@D)
	$(SPU_CC) $(SPU_CFLAGS) $(SPU_LDFLAGS) -o $@ src/ps3/spu/spu_batch.c $(SPU_LIBS)

$(SPU_BATCH_OBJ): $(SPU_BATCH_ELF)
	@mkdir -p $(@D)
	$(BIN2S) -a 128 $(SPU_BATCH_ELF) | $(PPU_AS) -o $@

$(BUILD)/obj/src/ps3/ps3_spubatch.o $(BUILD)/obj/src/hardware/r_opengl/r_opengl.o: src/ps3/spu/spu_batch_shared.h

$(ELF): $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ)
	$(CC) $(LDFLAGS) -o $@ $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ) $(LIBS)

self: $(ELF)
	$(SPRXLINKER) $(ELF)
	$(FSELF) $(ELF) $(BUILD)/EBOOT.BIN

pkg: $(ELF)
	$(SPRXLINKER) $(ELF)
	@rm -rf $(BUILD)/pkg
	@mkdir -p $(BUILD)/pkg/USRDIR
	$(MAKE_SELF_NPDRM) $(ELF) $(BUILD)/pkg/USRDIR/EBOOT.BIN $(CONTENT_ID)
	python3 make_sfo.py $(BUILD)/pkg/PARAM.SFO --title "$(TITLE)" --appid $(TITLE_ID)
	cp $(ICON0) $(BUILD)/pkg/ICON0.PNG
	$(PKG) --contentid=$(CONTENT_ID) $(BUILD)/pkg/ $(BUILD)/srb2kart_ps3.pkg

linkcheck: $(ELF)
	bash tools/ps3/linkcheck.sh $(ELF)

undef: $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ)
	@$(CC) $(LDFLAGS) -o $(BUILD)/undef.elf $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ) $(LIBS) > $(BUILD)/undef.log 2>&1 || true
	bash tools/ps3/undef.sh $(BUILD)/undef.log

$(BUILD)/tocprobe.elf: $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ)
	$(CC) $(LDFLAGS) -Wl,--unresolved-symbols=ignore-all -o $@ $(SETJMP_OBJ) $(OBJECTS) $(SPU_MIX_OBJ) $(SPU_BATCH_OBJ) $(LIBS)

tocprobe: $(BUILD)/tocprobe.elf
	bash tools/ps3/linkcheck.sh $(BUILD)/tocprobe.elf

clean:
	rm -rf build build_dbg build_prof

# Header dependencies from -MMD, so a header edit rebuilds every object that uses it.
-include $(OBJECTS:.o=.d)
