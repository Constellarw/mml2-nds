SHELL := /bin/bash

export BLOCKSDS ?= /opt/wonderful/thirdparty/blocksds/core
WONDERFUL ?= /opt/wonderful
export PATH := $(WONDERFUL)/toolchain/gcc-arm-none-eabi/bin:$(BLOCKSDS)/tools/dsltool:$(BLOCKSDS)/tools/ndstool:$(PATH)

CC := arm-none-eabi-gcc
AR := arm-none-eabi-ar
NM := arm-none-eabi-nm
READELF := arm-none-eabi-readelf
DSLTOOL := dsltool
NDSTOOL := ndstool
PYTHON ?= python3
NPROC ?= $(shell nproc 2>/dev/null || echo 4)

BUILD ?= build/nds
GEN := $(BUILD)/gen
SD_OVL := $(BUILD)/sd_card/mml2/ovl
NITROFS := $(BUILD)/nitrofs
TARGET_NDS := $(BUILD)/mml2_nds.nds
ELYSIUM := third_party/elysium

COMMON_INCLUDES := 	-Isrc/nds/include/fixinc 	-Isrc/nds/include 	-isystem $(BLOCKSDS)/libs/libnds/include 	-I$(ELYSIUM)/src/port 	-I$(ELYSIUM)/src/port/ps1_library 	-I$(ELYSIUM)/include

BASE_FLAGS := 	-mthumb -mcpu=arm946e-s+nofp 	-funsigned-char -fno-strict-aliasing -fwrapv -fcommon 	-ffunction-sections -fdata-sections 	-D__NDS__ -DARM9 -D__BLOCKSDS__ 	-DMML2_REGION_US=1 -DMML2_REGION_JP=0 	-specs=$(BLOCKSDS)/sys/crts/ds_arm9.specs 	$(COMMON_INCLUDES)

GAME_CFLAGS := $(BASE_FLAGS) -std=gnu90 -Os 	-include $(ELYSIUM)/src/port/game_platform/game_prefix.h 	-Wno-incompatible-pointer-types -w

PORT11_CFLAGS := $(BASE_FLAGS) -std=gnu11 -Os 	-include $(ELYSIUM)/src/port/game_platform/game_prefix.h 	-Wno-incompatible-pointer-types -w

NDS_CFLAGS := $(BASE_FLAGS) -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-incompatible-pointer-types

NDS_ASFLAGS := 	-mcpu=arm946e-s+nofp -D__NDS__ -DARM9 	-specs=$(BLOCKSDS)/sys/crts/ds_arm9.specs

DSL_LDFLAGS := 	-mthumb -mcpu=arm946e-s+nofp -nostdlib 	-specs=$(BLOCKSDS)/sys/crts/ds_arm9_dsl.specs 	-Wl,--emit-relocs -Wl,--unresolved-symbols=ignore-all 	-Wl,--nmagic -Wl,--target1-abs

.PHONY: all nds stage1 partition stage2 clean

all: nds

$(BUILD)/compile_rules.mk: tools/gen_overlays.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/gen_overlays.py --root . --build-dir $(BUILD) --list-rules --out $@

ifneq ($(wildcard $(BUILD)/compile_rules.mk),)
include $(BUILD)/compile_rules.mk
endif

ifneq ($(wildcard $(GEN)/link_rules.mk),)
include $(GEN)/link_rules.mk
endif

# Compile rules
$(BUILD)/obj/game/%.o: $(ELYSIUM)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(GAME_CFLAGS) -c $< -o $@

$(BUILD)/obj/port90/%.o: $(ELYSIUM)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(GAME_CFLAGS) -c $< -o $@

$(BUILD)/obj/port11/%.o: $(ELYSIUM)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(PORT11_CFLAGS) -c $< -o $@

$(BUILD)/obj/nds/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(NDS_CFLAGS) -c $< -o $@

$(BUILD)/obj/nds/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(NDS_ASFLAGS) -c $< -o $@

# Hot GPU/tex path in ARM mode
$(BUILD)/obj/nds/src/nds/gpu_nds.o $(BUILD)/obj/nds/src/nds/gpu_tex_nds.o $(BUILD)/obj/nds/src/nds/gte_nds.o $(BUILD)/obj/nds/src/nds/spu_nds.o: NDS_CFLAGS += -marm

# Hot Elysium 3D math/render TUs compiled with -O2
$(BUILD)/obj/game/src/render/model_drawing.o \
$(BUILD)/obj/game/src/render/player_model_drawing.o \
$(BUILD)/obj/game/src/render/map_drawing.o \
$(BUILD)/obj/game/src/render/map_drawing_10.o \
$(BUILD)/obj/game/src/render/map_drawing_2.o \
$(BUILD)/obj/game/src/render/model_part_transforms.o \
$(BUILD)/obj/game/src/render/entity_point_culling.o \
$(BUILD)/obj/game/src/render/point_projection.o \
$(BUILD)/obj/game/src/render/point_projection_2.o \
$(BUILD)/obj/game/src/render/map_drawing_4.o \
$(BUILD)/obj/game/src/render/map_drawing_5.o \
$(BUILD)/obj/game/src/render/map_drawing_6.o \
$(BUILD)/obj/game/src/render/map_cell_columns.o \
$(BUILD)/obj/game/src/render/animation_decode.o \
$(BUILD)/obj/game/src/render/animation_pose.o \
$(BUILD)/obj/game/src/render/animation_playback.o \
$(BUILD)/obj/game/src/render/player_drawing.o \
$(BUILD)/obj/game/src/render/player_drawing_2.o \
$(BUILD)/obj/game/src/render/shadows.o \
$(BUILD)/obj/game/src/render/background_layers.o \
$(BUILD)/obj/port90/src/port/ps1_library/matrices.o \
$(BUILD)/obj/port90/src/port/ps1_library/angles.o \
$(BUILD)/obj/port90/src/port/ps1_library/square_roots.o \
$(BUILD)/obj/port90/src/port/ps1_library/memory_copy_and_fill.o \
$(BUILD)/obj/port90/src/port/ps1_library/library_math.o: GAME_CFLAGS += -marm -O2

# Stage 1: compile all .o files and collect symbol table
$(BUILD)/nm_all.txt: $(ALL_GAME_OBJS) $(PORT_OBJS) $(NDS_OBJS)
	@mkdir -p $(BUILD)
	$(NM) -g -P -A $^ > $@

stage1: $(BUILD)/nm_all.txt

# Partition: generate trampolines, manifest, dsl_exports, overlay descriptors, and link_rules.mk
$(GEN)/.stamp: $(BUILD)/nm_all.txt tools/gen_overlays.py
	@mkdir -p $(GEN)
	$(PYTHON) tools/gen_overlays.py --root . --build-dir $(BUILD) --partition --nm-file $(BUILD)/nm_all.txt --out-dir $(GEN)
	@touch $@

partition: $(GEN)/.stamp

# Generated files compile rules
$(BUILD)/obj/gen/dsl_exports.o: $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(CC) $(BASE_FLAGS) -std=gnu11 -Os -fno-builtin -Wno-builtin-declaration-mismatch -c $(GEN)/dsl_exports.c -o $@

$(BUILD)/obj/gen/ovl_manifest.o: $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(CC) $(BASE_FLAGS) -std=gnu11 -Os -c $(GEN)/ovl_manifest.c -o $@

$(BUILD)/obj/gen/ovl_trampolines.o: $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(CC) $(NDS_ASFLAGS) -c $(GEN)/ovl_trampolines.S -o $@

$(BUILD)/obj/gen/ovl_descs/%.o: $(GEN)/ovl_descs/%.c $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(CC) $(BASE_FLAGS) -std=gnu11 -Os -c $< -o $@

# Linker script: standard BlocksDS ds_arm9.ld + KEEP(.rodata.mml2_dsl_exports)
$(GEN)/mml2_arm9.ld: $(BLOCKSDS)/sys/crts/ds_arm9.ld
	@mkdir -p $(GEN)
	awk 'BEGIN { kept = 0 } /\.rodata\.\*/ && !kept { print "        KEEP(*(.rodata.mml2_dsl_exports))"; kept = 1 } { print } END { if (!kept) exit 1 }' $(BLOCKSDS)/sys/crts/ds_arm9.ld > $@

GEN_OBJS := $(BUILD)/obj/gen/dsl_exports.o $(BUILD)/obj/gen/ovl_manifest.o $(BUILD)/obj/gen/ovl_trampolines.o

$(BUILD)/arm9.elf: $(RESIDENT_GAME_OBJS) $(PORT_OBJS) $(NDS_OBJS) $(GEN_OBJS) $(GEN)/mml2_arm9.ld src/nds/link/mml2_arm9.specs
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(RESIDENT_GAME_OBJS) $(PORT_OBJS) $(NDS_OBJS) $(GEN_OBJS) 		-mthumb -mcpu=arm946e-s+nofp 		-specs=src/nds/link/mml2_arm9.specs 		-L$(BLOCKSDS)/libs/libnds/lib 		-Wl,--start-group -lnds9 -lc -lm -Wl,--end-group

$(NITROFS)/ovl/.stamp: $(ALL_OVL_DSLS)
	@mkdir -p $(NITROFS)/ovl
	@touch $@

ICON_BMP := assets/icon.bmp
BANNER_TEXT := Mega Man Legends 2;Capcom
HEADER_TITLE := MEGAMAN LGD2

$(TARGET_NDS): $(BUILD)/arm9.elf $(ALL_OVL_DSLS) $(NITROFS)/ovl/.stamp $(ICON_BMP)
	$(NDSTOOL) -c $@ 		-9 $(BUILD)/arm9.elf 		-7 $(BLOCKSDS)/sys/arm7/main_core/arm7_minimal.elf 		-d $(NITROFS) 		-b $(ICON_BMP) "$(BANNER_TEXT)" 		-g "####" "##" "$(HEADER_TITLE)"

stage2: $(TARGET_NDS)

nds: $(BUILD)/compile_rules.mk
	$(MAKE) -j$(NPROC) stage1
	$(MAKE) partition
	$(MAKE) -j$(NPROC) stage2

clean:
	rm -rf build dist
