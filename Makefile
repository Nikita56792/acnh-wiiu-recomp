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
PYTHON       ?= $(if $(wildcard .venv/bin/python),.venv/bin/python,python3)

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

# Optional fail-fast strict dev mode (`make ACNH_STRICT_DEV=1`).
# Left undefined in production builds (both `#if defined(ACNH_STRICT_DEV)` and `!= 0` stay OFF).
ACNH_STRICT_DEV ?= 0
ifeq ($(ACNH_STRICT_DEV),1)
STRICT_DEV_FLAGS := -DACNH_STRICT_DEV=1
else
STRICT_DEV_FLAGS :=
endif

# Optional zero-logging release build (`make ACNH_NO_LOG=1 rpx` -> build/acnh_nolog.rpx).
# Eliminates all LOG()/OSReport/SD log file I/O and the Core 0 AcnhLogWriter thread while
# leaving the default logging build (`build/acnh.rpx`) untouched.
ACNH_NO_LOG ?= 0
ifeq ($(ACNH_NO_LOG),1)
NO_LOG_FLAGS := -DACNH_NO_LOG=1
OBJ_RPX_DIR  := $(BUILD_DIR)/obj_rpx_nolog
TARGET_RPX   := $(BUILD_DIR)/acnh_nolog.rpx
TARGET_ELF   := $(BUILD_DIR)/acnh_nolog.elf
else
NO_LOG_FLAGS :=
endif

ARCH_FLAGS   := -DESPRESSO -D__WIIU__ -mcpu=750 -meabi -mhard-float -mpowerpc-gfxopt -Wa,-m750cl $(STRICT_DEV_FLAGS) $(NO_LOG_FLAGS)
INC_FLAGS    := -Iruntime/include -Iruntime/nvn \
                -I$(WUT_ROOT)/include \
                -I$(PORTLIBS)/wiiu/include \
                -I$(PORTLIBS)/ppc/include

WARN_FLAGS   := -Wall -Wextra \
                -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare

CFLAGS       := $(ARCH_FLAGS) -O2 -ffp-contract=off -flto=auto -ffat-lto-objects -MMD -MP \
                -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -fno-if-conversion -fno-if-conversion2 \
                $(WARN_FLAGS) $(INC_FLAGS)

# Shared runtime helper RPL base flags (non-LTO so acnh_rt.def / nm exports stay simple & predictable)
RPL_CFLAGS   := $(ARCH_FLAGS) -O2 -ffp-contract=off -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -fno-if-conversion -fno-if-conversion2 \
                $(WARN_FLAGS) $(INC_FLAGS)

RPL_HOT_CFLAGS := $(ARCH_FLAGS) -O3 -ffp-contract=off -fomit-frame-pointer -MMD -MP \
                  -ffunction-sections -fdata-sections \
                  -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                  -fno-jump-tables -fno-math-errno -fno-trapping-math \
                  $(WARN_FLAGS) $(INC_FLAGS)

# Espresso L2-tiered -O2 RPX TUs: -O2 -fomit-frame-pointer + fat LTO (shrinks .text ~0.8-1.2 MiB for 2 MiB L2)
O2_CFLAGS    := $(ARCH_FLAGS) -O2 -ffp-contract=off -fomit-frame-pointer -flto=auto -ffat-lto-objects \
                -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                $(WARN_FLAGS) $(INC_FLAGS)

# Top hot inner-loop RPX TUs: -O3 -fomit-frame-pointer + fat LTO (retains -fno-jump-tables for RPL reloc safety;
# drops -fno-if-conversion/-fno-if-conversion2 for cleaner Espresso PPC750 branchless codegen)
HOT_CFLAGS   := $(ARCH_FLAGS) -O3 -ffp-contract=off -fomit-frame-pointer -flto=auto -ffat-lto-objects \
                -MMD -MP -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                $(WARN_FLAGS) $(INC_FLAGS)

# Cold, bypassed cloth, & long-tail state-machine RPX TUs: -Os -fomit-frame-pointer + fat LTO
# to reclaim ~0.5 MiB .text and maximize Espresso Core 1 2 MiB L2 hot-code residency
COLD_CFLAGS  := $(ARCH_FLAGS) -Os -ffp-contract=off -fomit-frame-pointer -flto=auto -ffat-lto-objects -MMD -MP \
                -ffunction-sections -fdata-sections \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                $(WARN_FLAGS) $(INC_FLAGS)

# -fdisable-ipa-icf avoids a deterministic GCC 15.2 LTO lto1 segfault in IPA-ICF while preserving full LTO inlining/DCE.
RPX_LDFLAGS  := $(ARCH_FLAGS) -flto=auto -fdisable-ipa-icf -ffp-contract=off \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
                -fno-jump-tables -fno-math-errno -fno-trapping-math \
                -specs=$(WUT_ROOT)/share/wut.specs \
                -L$(WUT_ROOT)/lib -L$(PORTLIBS)/wiiu/lib -L$(PORTLIBS)/ppc/lib
RPX_LIBS     := -llz4 -lzstd -lz -lwut -lm

RPL_LDFLAGS  := $(ARCH_FLAGS) -nostartfiles \
                -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables \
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

.PHONY: all rpx rt_rpl verify verify-tier0 verify-tier1 verify-all clean

all: rpx rt_rpl

rpx: $(TARGET_RPX)

rt_rpl: $(TARGET_RPL)

# Hot / O2 / cold per-TU optimization tiers for acnh.rpx and acnh_rt.rpl (Espresso 2 MiB L2 tiering)
HOT_RPX_OBJS := $(OBJ_RPX_DIR)/core/simd_ops.o \
                $(OBJ_RPX_DIR)/core/cpu_atomics.o \
                $(OBJ_RPX_DIR)/core/dispatch.o \
                $(OBJ_RPX_DIR)/services/audio_wiiu.o \
                $(OBJ_RPX_DIR)/nvn/cmdbuf.o \
                $(OBJ_RPX_DIR)/nvn/gx2/gx2_replay.o \
                $(OBJ_RPX_DIR)/nvn/gx2/gx2_device.o \
                $(OBJ_RPX_DIR)/hle/acnh_perf_hooks.o \
                $(OBJ_RPX_DIR)/hle/libc_hle.o \
                $(OBJ_RPX_DIR)/hle/nn_os_hot_hle.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t3.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t5.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t6.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t7.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t10.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t11_wk.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t12_sys.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t12_mdl.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t12_nvn.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t13_fld.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t14_gfx.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t16_cull.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t18_phive.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t22_render_smp.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t23_gsys.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t28_world_hot.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t31_audio_dsp.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t34_p1_serial.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t36_jq_nngfx.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t38_phive_as.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t40_render_jq.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t41_amc_p23_hot.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t44_amc_hot.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t49_wave_l_render_leaves.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t54_wave_q11.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t55_wave_q13.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t56_wave_w.o \
                $(OBJ_RPX_DIR)/hle/game_hot_hle_t57_wave_w4.o

COLD_RPX_OBJS := $(OBJ_RPX_DIR)/core/loader.o \
                 $(OBJ_RPX_DIR)/core/main_wiiu.o \
                 $(OBJ_RPX_DIR)/core/ipc.o \
                 $(OBJ_RPX_DIR)/core/runtime_bridge.o \
                 $(OBJ_RPX_DIR)/core/acnh_render_trace.o \
                 $(OBJ_RPX_DIR)/core/acnh_telemetry.o \
                 $(OBJ_RPX_DIR)/core/wiiu_twin.o \
                 $(OBJ_RPX_DIR)/hle/acnh_bot.o \
                 $(OBJ_RPX_DIR)/hle/fontll_hle.o \
                 $(OBJ_RPX_DIR)/hle/input_wiiu.o \
                 $(OBJ_RPX_DIR)/hle/vi_wiiu.o \
                 $(OBJ_RPX_DIR)/hle/nvn_boot.o \
                 $(OBJ_RPX_DIR)/hle/swkbd_pl_ngc.o \
                 $(OBJ_RPX_DIR)/hle/movie_wiiu.o \
                 $(OBJ_RPX_DIR)/nvn/objects.o \
                 $(OBJ_RPX_DIR)/nvn/formats.o \
                 $(OBJ_RPX_DIR)/nvn/gx2/gx2_latte_strict.o \
                 $(OBJ_RPX_DIR)/nvn/gx2/gx2_shaders.o \
                 $(OBJ_RPX_DIR)/nvn/gx2/gx2_compute_fb.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t13_hk.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t15_ui_hk.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t16_misc.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t18_p1.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t23_world.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t27_cold_leaves.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t30_ui_draw.o \
                 $(OBJ_RPX_DIR)/hle/game_hot_hle_t33_island_cold.o \
                 $(OBJ_RPX_DIR)/services/fs_wiiu.o \
                 $(OBJ_RPX_DIR)/services/time_acc_am.o \
                 $(OBJ_RPX_DIR)/services/nfc_wiiu.o \
                 $(OBJ_RPX_DIR)/services/net_stubs.o

O2_RPX_OBJS  := $(OBJ_RPX_DIR)/core/kernel.o \
                $(OBJ_RPX_DIR)/core/wiiu_platform.o \
                $(OBJ_RPX_DIR)/nvn/tegra.o \
                $(OBJ_RPX_DIR)/nvn/gx2/gx2_textures.o \
                $(OBJ_RPX_DIR)/hle/setjmp_hle.o \
                $(filter-out $(HOT_RPX_OBJS) $(COLD_RPX_OBJS),$(patsubst runtime/%.c,$(OBJ_RPX_DIR)/%.o,$(wildcard runtime/hle/game_hot_hle*.c)))

$(O2_RPX_OBJS): CFLAGS := $(O2_CFLAGS)
$(HOT_RPX_OBJS): CFLAGS := $(HOT_CFLAGS)
$(COLD_RPX_OBJS): CFLAGS := $(COLD_CFLAGS)
$(RPL_OBJS): RPL_CFLAGS := $(RPL_HOT_CFLAGS)

# Wave W.6+ Espresso 2 MiB unified L2 `.text.hot` packing (strictly <= 1.35 MiB post-LTO):
# Keep these non-Core-1 / medium-frequency / AMC-P23-worker TUs at their full -O2/-O3 codegen
# (0 _savegpr), while reserving `.text.hot` strictly for Core 1's ~1.30-1.33 MiB innermost hot
# working set (dispatch, perf_hooks, libc, cmdbuf, AMC/RenderSMP/NVN/JQ/tbl1/tbl2/PS/draw/t14_gfx/t54 leaves).
# Note: t38_phive_as.o (69.7 KiB SpringBone/LookAt/AS P2/P3, WP5 off-screen skipped & shared with
# Core 0/2 AMC workers) moves out of `.text.hot` (retaining -O3 in HOT_RPX_OBJS), reclaiming room
# for Core 1 render-hot t14_gfx.o (+10.5 KiB: 0x02adba50 + VFX UBO draw) & t54_wave_q11.o
# (+4.5 KiB: RenderBuffer/Layer3D/Scene leaves) -> net -54.7 KiB (~1.38 -> ~1.33 MiB post-LTO).
NO_HOT_SECTION_RPX_OBJS := $(OBJ_RPX_DIR)/core/simd_ops.o \
                           $(OBJ_RPX_DIR)/core/wiiu_twin.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t2.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t4.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t6.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t8.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t9.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t11.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t13_fld.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t16_misc.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t17_cloth.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t18_p1.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t19_p1.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t20_cloth2.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t20_cloth_sub.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t20_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t21_island.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t23_p1.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t23_phive.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t23_world.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t25_phive_grp.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t26_island_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t28_world_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t29_final_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t31_audio_dsp.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t32_player_p23.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t35_human_p23.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t37_xlink_p3.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t38_phive_as.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t39_field_jq_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t41_amc_p23_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t42_main_outside.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t43_as_npc_hot.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t45_render_eui_k.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t46_p1_walk_k.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t47_p23_as_k.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t48_wave_l_nonamc.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t50_wave_m_p1_walk.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t51_wave_m_nonamc_other.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t52_wave_q.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t53_wave_q4.o \
                           $(OBJ_RPX_DIR)/hle/game_hot_hle_t55_wave_q13.o
$(NO_HOT_SECTION_RPX_OBJS): CFLAGS += -DACNH_NO_HOT_SECTION=1

$(OBJ_RPX_DIR)/%.o: runtime/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET_ELF): $(RPX_OBJS)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(RPX_LDFLAGS) $(RPX_OBJS) $(RPX_LIBS) -o $@

$(TARGET_RPX): $(TARGET_ELF)
	$(ELF2RPL) $< $@
	@echo "Built $@ ($$(stat -f%z $@ 2>/dev/null || stat -c%s $@) bytes)"

$(OBJ_RPL_DIR)/%.o: runtime/%.c Makefile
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
	@$(MAKE) --no-print-directory verify-tier0

verify-tier0:
	@echo "=== Stage 1 Tier-0 Binary, Registry, Memory Budget, Vtable & Completeness Gate ==="
	$(PYTHON) tools/verify_binary_contracts.py
	$(PYTHON) tools/oracle/audit_registry.py
	$(PYTHON) tools/gen_memory_budget.py --verify
	@if [ -f tools/verify_vtable_coverage.py ] && [ -f build/title/content/exefs/main ] && [ -d build/gen_turbo/main ]; then \
		$(PYTHON) tools/verify_vtable_coverage.py; \
	fi
	@if [ -f tools/verify_romfs_completeness.py ]; then \
		$(PYTHON) tools/verify_romfs_completeness.py; \
	fi

verify-tier1:
	@echo "=== Tier-1 Host & Unicorn Differential Tests, 14-Lang Heap Replay, Shadow HLE Oracle & SMP-San Gate ==="
	$(PYTHON) tools/run_host_tests.py --all --fail-on-skip
	$(PYTHON) tools/replay_heap_trace.py --trace specs/golden_heap_day1.htrc --trace specs/golden_heap_newgame.htrc
	$(PYTHON) tools/oracle/run_oracle.py
	$(PYTHON) tools/run_smp_san_suite.py

verify-all: all
	@t0=$$($(PYTHON) -c 'import time; print(f"{time.monotonic():.6f}")'); \
	$(MAKE) --no-print-directory verify-tier0 && \
	$(MAKE) --no-print-directory verify-tier1 && \
	$(PYTHON) -c "import time; dt = time.monotonic() - float('$$t0'); print(f'=== verify-all PASSED in {dt:.2f}s ===')"

clean:
	rm -rf $(OBJ_RPX_DIR) $(OBJ_RPL_DIR) $(TARGET_ELF) $(TARGET_RPX) $(TARGET_RPL_ELF) $(TARGET_RPL) $(RT_DEF)

-include $(RPX_OBJS:.o=.d) $(RPL_OBJS:.o=.d)
