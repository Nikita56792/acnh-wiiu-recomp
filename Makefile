# Master Wii U Cafe OS (devkitPPC + WUT 1.9.1) build for acnh-wiiu
# Produces:
#   - build/acnh.rpx      (Main Wii U executable containing full runtime/HLE/IPC/NVN/GX2)
#   - build/acnh_rt.rpl   (Shared helper RPL exporting simd_ops + cpu_atomics + hook bridge)
#   - build/acnh_rt.def   (Export definition file for split game RPL imports via rplimportgen)

DEVKITPRO ?= /opt/devkitpro
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
WUT_ROOT  ?= $(DEVKITPRO)/wut
PORTLIBS  ?= $(DEVKITPRO)/portlibs

export DEVKITPRO
export DEVKITPPC
export PATH := $(DEVKITPRO)/tools/bin:$(DEVKITPPC)/bin:$(PATH)

CC           := $(DEVKITPPC)/bin/powerpc-eabi-gcc
NM           := $(DEVKITPPC)/bin/powerpc-eabi-nm
SIZE         := $(DEVKITPPC)/bin/powerpc-eabi-size
ELF2RPL      := $(DEVKITPRO)/tools/bin/elf2rpl
RPLEXPORTGEN := $(DEVKITPRO)/tools/bin/rplexportgen
READRPL      := $(DEVKITPRO)/tools/bin/readrpl

BUILD_DIR    := build
OBJ_RPX_DIR  := $(BUILD_DIR)/obj_rpx
OBJ_RPL_DIR  := $(BUILD_DIR)/obj_rt_rpl

TARGET_RPX   := $(BUILD_DIR)/acnh.rpx
TARGET_ELF   := $(BUILD_DIR)/acnh.elf
TARGET_RPL   := $(BUILD_DIR)/acnh_rt.rpl
TARGET_RPL_ELF := $(BUILD_DIR)/acnh_rt.elf
RT_DEF       := $(BUILD_DIR)/acnh_rt.def
RT_EXPORTS_S := $(OBJ_RPL_DIR)/acnh_rt_exports.S
RT_EXPORTS_O := $(OBJ_RPL_DIR)/acnh_rt_exports.o

ARCH_FLAGS   := -DESPRESSO -D__WIIU__ -mcpu=750 -meabi -mhard-float -Wa,-m750cl
INC_FLAGS    := -Iruntime/include -Iruntime/nvn \
                -I$(WUT_ROOT)/include \
                -I$(PORTLIBS)/wiiu/include \
                -I$(PORTLIBS)/ppc/include

WARN_FLAGS   := -Wall -Wextra \
                -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare

CFLAGS       := $(ARCH_FLAGS) -O2 -ffp-contract=off -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -fno-if-conversion -fno-if-conversion2 \
                $(WARN_FLAGS) $(INC_FLAGS)

# Shared runtime helper RPL base flags
RPL_CFLAGS   := $(ARCH_FLAGS) -O2 -ffp-contract=off -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -fno-if-conversion -fno-if-conversion2 \
                $(WARN_FLAGS) $(INC_FLAGS)

# Hot handwritten C runtime TUs: -O3 -fomit-frame-pointer (retains -fno-jump-tables for RPL reloc safety;
# drops -fno-if-conversion/-fno-if-conversion2 for cleaner Espresso PPC750 branchless codegen)
HOT_CFLAGS   := $(ARCH_FLAGS) -O3 -ffp-contract=off -fomit-frame-pointer -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-jump-tables -fno-math-errno -fno-trapping-math \
                $(WARN_FLAGS) $(INC_FLAGS)

# Cold runtime TUs: -Os to keep L1I/L2 footprint small
COLD_CFLAGS  := $(ARCH_FLAGS) -Os -ffp-contract=off -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -fno-if-conversion -fno-if-conversion2 \
                $(WARN_FLAGS) $(INC_FLAGS)

RPX_LDFLAGS  := $(ARCH_FLAGS) -specs=$(WUT_ROOT)/share/wut.specs \
                -L$(WUT_ROOT)/lib -L$(PORTLIBS)/wiiu/lib -L$(PORTLIBS)/ppc/lib
RPX_LIBS     := -llz4 -lzstd -lz -lwut -lm

RPL_LDFLAGS  := $(ARCH_FLAGS) -nostartfiles \
                -specs=$(WUT_ROOT)/share/wut.specs -specs=$(WUT_ROOT)/share/rpl.specs \
                -L$(WUT_ROOT)/lib -L$(PORTLIBS)/ppc/lib
RPL_LIBS     := -lm -lc -lgcc

# All runtime C sources linked into acnh.rpx (excludes rt_rpl_stub.c which belongs only to acnh_rt.rpl)
RPX_SRCS     := $(filter-out runtime/core/rt_rpl_stub.c, \
                    $(sort $(wildcard runtime/core/*.c) \
                           $(wildcard runtime/hle/*.c) \
                           $(wildcard runtime/services/*.c) \
                           $(wildcard runtime/nvn/*.c) \
                           $(wildcard runtime/nvn/gx2/*.c)))

RPX_OBJS     := $(patsubst runtime/%.c,$(OBJ_RPX_DIR)/%.o,$(RPX_SRCS))

# Sources compiled into acnh_rt.rpl
RPL_SRCS     := runtime/core/rt_rpl_stub.c \
                runtime/core/cpu_atomics.c \
                runtime/core/simd_ops.c
RPL_OBJS     := $(patsubst runtime/%.c,$(OBJ_RPL_DIR)/%.o,$(RPL_SRCS))

.PHONY: all rpx rt_rpl verify clean

all: rpx rt_rpl

rpx: $(TARGET_RPX)

rt_rpl: $(TARGET_RPL)

# Hot / cold per-TU optimization tiers for acnh.rpx and acnh_rt.rpl
HOT_RPX_OBJS := $(OBJ_RPX_DIR)/core/simd_ops.o \
                $(OBJ_RPX_DIR)/core/cpu_atomics.o \
                $(OBJ_RPX_DIR)/core/dispatch.o \
                $(OBJ_RPX_DIR)/core/kernel.o \
                $(OBJ_RPX_DIR)/core/ipc.o \
                $(OBJ_RPX_DIR)/core/runtime_bridge.o \
                $(OBJ_RPX_DIR)/services/audio_wiiu.o \
                $(OBJ_RPX_DIR)/nvn/cmdbuf.o \
                $(OBJ_RPX_DIR)/nvn/gx2/gx2_replay.o \
                $(OBJ_RPX_DIR)/nvn/gx2/gx2_textures.o \
                $(OBJ_RPX_DIR)/hle/nn_os_hot_hle.o \
                $(OBJ_RPX_DIR)/hle/fontll_hle.o \
                $(patsubst runtime/%.c,$(OBJ_RPX_DIR)/%.o,$(wildcard runtime/hle/game_hot_hle*.c))

COLD_RPX_OBJS := $(OBJ_RPX_DIR)/core/loader.o \
                 $(OBJ_RPX_DIR)/hle/acnh_bot.o \
                 $(OBJ_RPX_DIR)/services/net_stubs.o \
                 $(OBJ_RPX_DIR)/hle/movie_wiiu.o

$(HOT_RPX_OBJS): CFLAGS := $(HOT_CFLAGS)
$(COLD_RPX_OBJS): CFLAGS := $(COLD_CFLAGS)
$(RPL_OBJS): RPL_CFLAGS := $(HOT_CFLAGS)

$(OBJ_RPX_DIR)/%.o: runtime/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET_ELF): $(RPX_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(RPX_LDFLAGS) $(RPX_OBJS) $(RPX_LIBS) -o $@

$(TARGET_RPX): $(TARGET_ELF)
	$(ELF2RPL) $< $@
	@echo "Built $@ ($$(stat -f%z $@ 2>/dev/null || stat -c%s $@) bytes)"

$(OBJ_RPL_DIR)/%.o: runtime/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RPL_CFLAGS) -c $< -o $@

# Auto-generate acnh_rt.def from all defined global text symbols in rt_rpl_stub.o + cpu_atomics.o + simd_ops.o
$(RT_DEF): $(RPL_OBJS)
	@mkdir -p $(BUILD_DIR)
	@{ \
		echo ":NAME acnh_rt"; \
		echo ":TEXT"; \
		$(NM) --defined-only -g -p $(RPL_OBJS) \
			| awk '$$2 == "T" && $$3 != "__rpl_start" && $$3 != "rt_atomic_lock" && $$3 != "rt_atomic_unlock" && $$3 != "rt_dispatch_miss" { print $$3 }' \
			| sort -u; \
	} > $@

$(RT_EXPORTS_S): $(RT_DEF)
	@mkdir -p $(OBJ_RPL_DIR)
	$(RPLEXPORTGEN) $< $@

$(RT_EXPORTS_O): $(RT_EXPORTS_S)
	$(CC) $(ARCH_FLAGS) -c $< -o $@

$(TARGET_RPL_ELF): $(RPL_OBJS) $(RT_EXPORTS_O)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(RPL_LDFLAGS) $(RPL_OBJS) $(RT_EXPORTS_O) $(RPL_LIBS) -o $@

$(TARGET_RPL): $(TARGET_RPL_ELF)
	$(ELF2RPL) -r $< $@
	@echo "Built $@ ($$(stat -f%z $@ 2>/dev/null || stat -c%s $@) bytes)"

verify: rpx rt_rpl
	@echo "=== Checking strong undefined symbols in $(TARGET_ELF) & $(TARGET_RPL_ELF) ==="
	@! $(NM) -u $(TARGET_ELF) | awk '$$1 == "U"' | grep -q . || (echo "ERROR: undefined symbols in $(TARGET_ELF)" && $(NM) -u $(TARGET_ELF) | awk '$$1 == "U"' && exit 1)
	@! $(NM) -u $(TARGET_RPL_ELF) | awk '$$1 == "U"' | grep -q . || (echo "ERROR: undefined symbols in $(TARGET_RPL_ELF)" && $(NM) -u $(TARGET_RPL_ELF) | awk '$$1 == "U"' && exit 1)
	@echo "ZERO strong undefined symbols in $(TARGET_ELF) and $(TARGET_RPL_ELF)!"
	@echo "=== readrpl -h $(TARGET_RPX) ==="
	$(READRPL) -h $(TARGET_RPX)
	@echo "=== readrpl -h $(TARGET_RPL) ==="
	$(READRPL) -h $(TARGET_RPL)
	@echo "=== readrpl -x $(TARGET_RPL) ==="
	$(READRPL) -x $(TARGET_RPL)

clean:
	rm -rf $(OBJ_RPX_DIR) $(OBJ_RPL_DIR) $(TARGET_ELF) $(TARGET_RPX) $(TARGET_RPL_ELF) $(TARGET_RPL) $(RT_DEF)

-include $(RPX_OBJS:.o=.d) $(RPL_OBJS:.o=.d)
