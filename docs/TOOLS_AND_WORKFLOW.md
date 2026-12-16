# Tools, Build Pipeline, Verification, and Deployment Workflow

This guide documents the complete offline toolchain and developer workflow for **acnh-wiiu**: environment setup, building the 13 Cafe OS executable modules (`acnh.rpx` + 12 `.rpl` files), running the asset and shader pipelines, passing all Tier-0/Tier-1/Hardware-Twin verification gates, executing automated Cemu 2.6 certification runs, and packaging cryptographically verified WUP installers for real Nintendo Wii U hardware.

---

## 1. Prerequisites & Environment Variables

### 1.1 Required Toolchains & Dependencies

| Component | Version / Packages | Purpose |
| :--- | :--- | :--- |
| **devkitPPC + WUT** | `devkitPro` (`DEVKITPRO=/opt/devkitpro`), `devkitPPC`, `wut` (`1.9.1`), portlibs (`wiiu` / `ppc`: `lz4`, `zstd`, `zlib`) | Compiles `acnh.rpx`, `acnh_rt.rpl`, and all 11 recompiled game `.rpl` modules (`powerpc-eabi-gcc`, `elf2rpl`, `rplexportgen`, `rplimportgen`, `readrpl`). |
| **Python 3.11+ venv** | `.venv/bin/python` with `capstone`, `unicorn`, `lz4`, `zstandard`, `etcpak`, `Pillow`, `numpy` | Runs the static recompiler, shader/asset pipelines, host/Unicorn differential tests, Hardware-Twin auditor, and packaging scripts. `Makefile` automatically picks `.venv/bin/python` when present. |
| **CafeGLSL** | `1.0.0-rc1` (`glslcompiler`) | Compiles translated GLSL 420 shaders into Wii U Latte GX2 `.gsh` binaries. |
| **Java + NUSPacker** | Java 11+ (`java -Xmx4g`) + `NUSPacker.jar` | Encrypts the staged Wii U title tree into a console-installable WUP package (`title.tik`, `title.tmd`, `title.cert`, `*.app`, `*.h3`). |
| **Host C Toolchain & FFmpeg** | `clang` / `cc`, host `lz4` & `zstd` libraries, `ffmpeg` + `ffprobe` | Builds native host tools (`build/acnh_host`, `build/acnh_oracle`, `build/bars_ima_baker`, `tools/assets/texdecode_cli`) and transcodes opening/boot movies to Wii U H.264 Main L3.1. |
| **Cemu** *(optional)* | Cemu `2.6` | Automated isolated certification runs, screenshot capture, invariant checking, and Hardware-Twin performance estimation. |

Quick Python virtual environment setup from the repository root:

```bash
python3 -m venv .venv
.venv/bin/pip install --upgrade pip
.venv/bin/pip install capstone unicorn lz4 zstandard etcpak Pillow numpy
```

### 1.2 Environment Variables

All external inputs (legally dumped game files, console OTP, NUSPacker binary, optional custom boot movie) are supplied via environment variables or explicit CLI flags rather than hardcoded paths:

```bash
# devkitPro toolchain (defaults to /opt/devkitpro in Makefile)
export DEVKITPRO=/opt/devkitpro
export DEVKITPPC=$DEVKITPRO/devkitPPC
export WUT_ROOT=$DEVKITPRO/wut
export PORTLIBS=$DEVKITPRO/portlibs

# Decrypted Nintendo Switch ACNH v1.0.0 dump directory containing:
#   $ACNH_GAME_DIR/exefs/{main,sdk,...}
#   $ACNH_GAME_DIR/romfs/...
#   $ACNH_GAME_DIR/control/icon_AmericanEnglish.dat
export ACNH_GAME_DIR=/path/to/acnh_v100_decrypted

# Real Wii U 1024-byte console otp.bin (Common Key read from offset 0xE0..0xF0; never logged)
export WIIU_OTP_BIN=/path/to/otp.bin

# Path to NUSPacker.jar for encrypted WUP creation
export NUSPACKER_JAR=/path/to/NUSPacker.jar

# Optional: path to opening/boot movie source (defaults to $ACNH_GAME_DIR/romfs/Movie/OpeningMovie.webm)
export WIIU_BOOT_MOVIE=/path/to/OpeningMovie.webm
```

### 1.3 Repository Layout Overview

```text
.
├── Makefile                # Cafe OS build: all, rpx, rt_rpl, verify, verify-tier0, verify-tier1, verify-all, clean
├── Makefile.host           # Native host headless runner (build/acnh_host + build/obj_host/libacnh_gen_host.a)
├── Makefile.oracle         # Incremental <3s Shadow HLE Differential Oracle (build/acnh_oracle)
├── specs/                  # memory_budget.toml, resource_skip_policy.toml, golden_heap_*.htrc, wiiu_twin_calibration.json
├── runtime/                # C runtime (core/, hle/, nvn/, nvn/gx2/, services/, include/)
├── tools/
│   ├── recomp/             # gen.py, lifter.py, simd_c.py, rpl_pack.py, strip_rpl_none_relocs.py, hle_symbols_wiiu.txt
│   ├── shaders/            # maxwell_to_latte.py, r600_audit.py, pack_cb1.py, extract_and_audit.py
│   ├── assets/             # convert_romfs.py, build_romfs_index.py, bars_ima_baker.c, repack_fast_romfs.py, convert_movie.py
│   ├── packaging/          # stage_title.py, pack_console.py, test_cemu.py, templates/
│   ├── oracle/             # audit_registry.py, run_oracle.py
│   ├── san/                # 5 multithreaded SMP/MEM2 sanitizer tests + wut_mock/
│   └── sim/                # heap_replay.c (offline 14-language heap simulator)
└── build/                  # Generated ELF/RPX/RPLs, shaders, WRFX v2 packs, staged title/, WUP output, diagnostics/
```

---

## 2. Building the Runtime & Recompiled RPLs

### 2.1 Building the Wii U Runtime (`acnh.rpx` & `acnh_rt.rpl`)

The master `Makefile` builds the main Cafe OS executable (`build/acnh.rpx`) and the shared helper module (`build/acnh_rt.rpl` + auto-generated `build/acnh_rt.def`) using Espresso-tuned tiered optimization (`-O3` for Core 1 hot paths, `-O2` for general runtime, `-Os` for cold subsystems, fat LTO with `-fdisable-ipa-icf`, and strict `.text.hot` packing <= 1.35 MiB for Core 1's 2 MiB unified L2 cache).

```bash
# Build acnh.rpx, acnh_rt.rpl, and acnh_rt.def (use ACNH_STRICT_DEV=1 for fail-fast dev builds)
make -j all

# Copy updated runtime modules into the staged title tree
cp build/acnh.rpx build/title/code/acnh.rpx
cp build/acnh_rt.rpl build/title/code/acnh_rt.rpl
```

Additional `Makefile` targets:
- `make rpx` / `make rt_rpl` — build `build/acnh.rpx` or `build/acnh_rt.rpl` independently.
- `make verify` — checks zero strong undefined symbols in `build/acnh.elf` and `build/acnh_rt.elf`, runs `readrpl -h` / `readrpl -x`, and executes `verify-tier0`.
- `make clean` — removes intermediate runtime object directories and runtime ELF/RPX/RPL outputs.

### 2.2 Recompiling & Packing the 11 Game RPLs

The AArch64 `main` and `sdk` NSOs are statically lifted to C by `tools/recomp/gen.py`, split into 11 Cafe OS RPLs (`acnh_hot_0`, `acnh_main_0`..`acnh_main_8`, `acnh_sdk_0`) via `tools/recomp/rpl_pack.py`, and stripped of dead `R_PPC_NONE` relocation tombstones via `tools/recomp/strip_rpl_none_relocs.py`.

```bash
MAIN_NSO="$ACNH_GAME_DIR/exefs/main"
SDK_NSO="$ACNH_GAME_DIR/exefs/sdk"

# 1. Lift AArch64 NSO binaries into C translation units (9 main partitions + hot RPL + reachable SDK)
.venv/bin/python tools/recomp/gen.py main "$MAIN_NSO" auto build/gen_turbo/main \
  --rpl-split 9 --inline-addrs build/hot_main_addrs.txt --hot-rpl

.venv/bin/python tools/recomp/gen.py sdk "$SDK_NSO" auto build/gen_turbo/sdk \
  --only-addrs build/sdk_reachable_addrs.txt --hle tools/recomp/hle_symbols_wiiu.txt

# 2. Compile and link all 11 game RPLs against build/acnh_rt.def
mkdir -p build/rpls

.venv/bin/python tools/recomp/rpl_pack.py --part hot_0 --rpl-name acnh_hot_0 \
  --src-dir build/gen_turbo/main/hot_0 --out-dir build/obj_turbo/hot_0 \
  --rpl-out build/rpls/acnh_hot_0.rpl --include runtime/include \
  --rt-import-def build/acnh_rt.def --clean-intermediates -j 10

for p in 0 1 2 3 4 5 6 7 8; do
  .venv/bin/python tools/recomp/rpl_pack.py --part main_p${p} --rpl-name acnh_main_${p} \
    --src-dir build/gen_turbo/main/main_p${p} --out-dir build/obj_turbo/main_p${p} \
    --rpl-out build/rpls/acnh_main_${p}.rpl --include runtime/include \
    --rt-import-def build/acnh_rt.def --clean-intermediates -j 10 || exit 1
done

.venv/bin/python tools/recomp/rpl_pack.py --part sdk --rpl-name acnh_sdk_0 \
  --src-dir build/gen_turbo/sdk --out-dir build/obj_turbo/sdk \
  --rpl-out build/rpls/acnh_sdk_0.rpl --include runtime/include \
  --rt-import-def build/acnh_rt.def --clean-intermediates -j 10

# 3. Strip >92% R_PPC_NONE tombstones from SHT_RELA, recompute tempSize & CRCs, and verify via readrpl -a
.venv/bin/python tools/recomp/strip_rpl_none_relocs.py \
  --in-dir build/rpls --out-dir build/rpls_stripped --verify
mv build/rpls_stripped/*.rpl build/rpls/ && rmdir build/rpls_stripped

# Audit stripped RPLs at any time without modifying files:
.venv/bin/python tools/recomp/strip_rpl_none_relocs.py --check build/rpls/*.rpl
```

`strip_rpl_none_relocs.py` removes ~5.65M dead `R_PPC_NONE` entries (~15.8 MiB on disk and ~64.6 MiB uncompressed inside `OSDynLoad` temporary buffers) while preserving every non-RELA section byte-for-byte, preserving every live relocation in exact order, recomputing `SHT_RPL_FILEINFO.tempSize` and `SHT_RPL_CRCS`, and running `readrpl -a` under `--verify`.

> Keep all 11 compiled game RPLs in `build/rpls/`. When staging, `tools/packaging/stage_title.py` inspects `SHT_RPL_FILEINFO` across all 13 modules to compute the exact Cafe OS Code Area footprint (`textSize + trampAddition + loadSize`, excluding `0x10000000` MEM2 `datamem`) and automatically writes `cos.xml` `max_codesize`.

### 2.3 Building the Host Runner & Shadow HLE Oracle

For fast host-side testing and differential HLE fuzzing (used by Tier-1 gates):

```bash
# Native headless host runner + static archive of lifted game code (build/obj_host/libacnh_gen_host.a)
make -f Makefile.host -j$(nproc 2>/dev/null || sysctl -n hw.ncpu)

# Fast incremental (<3s) Shadow HLE Differential Oracle reusing build/obj_host/
make -f Makefile.oracle
./build/acnh_oracle --fuzz-all --iters 2000 --world-probes
```

---

## 3. Asset & Shader Offline Pipeline

All heavy transcoding, texture swizzle conversion, audio pre-baking, and shader compilation happen offline so Espresso CPU and Latte GPU avoid runtime stalls.

### 3.1 Maxwell -> Latte Shader Translation, R600 Audit & CB1 Packing

1. **Translate and compile shaders** using CafeGLSL `1.0.0-rc1`:

```bash
.venv/bin/python tools/shaders/maxwell_to_latte.py \
  --romfs "$ACNH_GAME_DIR/romfs" \
  --compiler /path/to/cafeglsl-1.0.0-rc1/bin/glslcompiler \
  --extra-bnsh-scope all \
  --workers 10

cp build/shaders/wiiu_shaders.pak build/title/content/wiiu_shaders.pak
```

2. **Audit every compiled R600 `.gsh` binary** inside the packed archive:

```bash
.venv/bin/python tools/shaders/r600_audit.py build/title/content/wiiu_shaders.pak
```

Expected pass criteria: `ok: true`, `total: 4301`, `errors: 0`, `r123_collisions: 0`, `zero_ubo_tex_ld_vs: 0`, `tex_raw_hazards: 0`, `broken_sample_c_dref: 0`, and `gpr_partition_violations: 0`.

3. **Pack Maxwell CB1 compiler constants** into the compact `WCB1` binary-searchable sidecar (`build/title/content/wiiu_shader_cb1.bin`):

```bash
.venv/bin/python tools/shaders/pack_cb1.py \
  --build-dir build/shaders \
  --out build/title/content/wiiu_shader_cb1.bin \
  --mirror build/shaders/wiiu_shader_cb1.bin
```

### 3.2 RomFS Texture Conversion (`convert_romfs.py`)

`tools/assets/convert_romfs.py` recursively unpacks `.zs` (Zstd) and `.szs` (Yaz0) archives, walks SARC / BFRES v9 / BNTX containers, decodes ASTC / BC6H / BC7 via native `tools/assets/texdecode_cli`, resizes oversized textures with straight-alpha mipmap preservation, encodes to GX2-native BC1 / BC3 / BC4 / BC5 via `etcpak`, linearizes Tegra GOB swizzling, repacks archives into Wii U fast LZ4 (`WLZ4`), and updates `System/Resource/ResourceSizeTable.srsizetable` (RSTB):

```bash
.venv/bin/python tools/assets/convert_romfs.py \
  --romfs "$ACNH_GAME_DIR/romfs" \
  --out build/romfs_wiiu \
  --max-dim 512 \
  --workers 10
```

Then build the initial WRFX v2 virtual RomFS pack (`build/romfs_pak/`):

```bash
.venv/bin/python tools/assets/build_romfs_index.py \
  --romfs build/romfs_wiiu \
  --out build/romfs_pak
```

### 3.3 Offline `.bars` IMA-ADPCM Baking & Boot-Order WRFX v2 Repacking

To eliminate runtime Espresso CPU stalls from on-the-fly `.bars` IMA-ADPCM transcoding and optimize MLC/SD sequential read locality, build `bars_ima_baker` (which runs the exact bit-identical algorithm from `runtime/services/fs_wiiu.c`) and repack the WRFX v2 archive into boot-ordered, 64-byte DMA-aligned `.pak` splits (`<= 1600 MiB`, safely below the 2047 MiB FAT32/WFS 32-bit seek limit):

```bash
# Compile the native bit-exact .bars baker
cc -O3 -Wall -Wextra -o build/bars_ima_baker tools/assets/bars_ima_baker.c

# Pre-bake all BIMA-listed Sound/Resource/*.bars banks & repack into Tier 0/1/2 boot order
.venv/bin/python tools/assets/repack_fast_romfs.py \
  --src-dir build/romfs_pak \
  --dst-dir build/romfs_pak_fast \
  --baker build/bars_ima_baker \
  --max-pak-mb 1600 \
  --align 64 \
  --workers 8
```

Verify the summary reports 100% baked BARS (`BIMA runtime count=0`), then install the repacked `romfs_index.bin`, `wiiu_bars_ima.bin`, and `romfs_*.pak` files into `build/romfs_pak/` (and `build/title/content/`).

### 3.4 Opening & Boot Movie Transcoding (`convert_movie.py`)

Wii U's `H264DEC` hardware decoder requires Main Profile Level 3.1 (1280x720@30fps, `yuv420p`, zero B-frames, Annex-B byte-stream with explicit AUD and repeated SPS/PPS on every 30-frame IDR) paired with 48 kHz stereo 16-bit big-endian PCM (`.s16be.pcm`) for zero-swap AX DMA:

```bash
.venv/bin/python tools/assets/convert_movie.py \
  --input "${WIIU_BOOT_MOVIE:-$ACNH_GAME_DIR/romfs/Movie/OpeningMovie.webm}" \
  --out-dir build/romfs_wiiu/Movie
```

---

## 4. Verification Gates

Run the complete build + Tier-0 + Tier-1 verification pipeline with a single command:

```bash
make verify-all
```

Each tier and specialized auditor can also be executed individually.

### 4.1 Tier-0: Static Binary Contracts, HLE Registry, Memory Budget & RomFS (`make verify-tier0`)

```bash
# Run all Tier-0 checks via Make:
make verify-tier0

# Or run individual scripts directly:
# 1. 10 binary/static ELF/RPX/RPL contracts (BAD_LWARX, LWARX_ADDI_R0, FORBIDDEN, R_PPC_TLS,
#    NO_FMA, PROD_PROF_OFF, STACK_CEILINGS <=14 KiB/512 B, UNDEF_SYMS_READRPL, STAGED_TITLE, SOURCE_FRESHNESS)
.venv/bin/python tools/verify_binary_contracts.py
.venv/bin/python tools/verify_binary_contracts.py --require-staged   # strict pre-WUP gate

# 2. HLE override & rt_register_hook consistency against gen.py NO_DIRECT_CALL / HOOKS
.venv/bin/python tools/oracle/audit_registry.py

# 3. Single-source-of-truth specs/memory_budget.toml vs generated C header (0 drift)
.venv/bin/python tools/gen_memory_budget.py --verify

# 4. 100% C++ vtable & .text function-pointer coverage across staged RPLs (95,232/95,232)
.venv/bin/python tools/verify_vtable_coverage.py

# 5. WRFX v2 integrity (66,793 files), 9 skip/transform rules, 6 loader hooks,
#    136/136 FldOut*_pbc (<=55,296 B), and MsgHeapTextRes margins across all 14 languages
.venv/bin/python tools/verify_romfs_completeness.py
```

### 4.2 Wii U Hardware-Twin Static Audit (`tools/wiiu_hardware_twin.py`)

Before running Cemu or flashing an SD card, enforce the Espresso static hardware-twin gate to catch Cemu-invisible real-console regressions (hot-RPL eviction, L2 `.text` budget overflow, `lwsync`/`hwsync`/`isync` barrier bloat, and broken `acnh_read_tb32` timebase codegen):

```bash
.venv/bin/python tools/wiiu_hardware_twin.py audit-binary \
  --elf build/acnh.elf \
  --title-code-dir build/title/code \
  --strict
```

The auditor also provides runtime log analysis (`analyze-log <acnh_wiiu.log> --strict`) and paired Cemu <-> Real Wii U calibration (`calibrate`). For scene-by-scene 24/30 FPS budgets and real-console log reports, use `tools/wiiu_perf_model.py` (`--budgets`, `--gate-30fps <cemu_log>`, `--calibrate <real_wiiu.log> <cemu.log>`).

### 4.3 Tier-1: Host/Unicorn Tests, 14-Language Heap Replay, Shadow Oracle & SMP Sanitizers (`make verify-tier1`)

```bash
# Run all Tier-1 suites via Make:
make verify-tier1

# Or invoke each suite individually:
# 1. All 96 host & Unicorn ARM64-vs-C differential test suites (fail on any skipped test)
#    Tip: pass --jobs 4 on busy hosts to avoid contention with SMP spin tests
.venv/bin/python tools/run_host_tests.py --all --fail-on-skip --jobs 4

# 2. Offline heap trace replay: 14 languages x 4 Aroma tiers (312/308/304/300M) = 56 scenarios/trace
.venv/bin/python tools/replay_heap_trace.py \
  --trace specs/golden_heap_day1.htrc \
  --trace specs/golden_heap_newgame.htrc

# 3. Shadow HLE Differential Oracle (--fuzz-all --iters 2000 --world-probes)
.venv/bin/python tools/oracle/run_oracle.py

# 4. Multithreaded SMP & retail-MEM2 sanitizer suite: 5 tests x (TSan + ASan/UBSan) = 10/10 PASS
.venv/bin/python tools/run_smp_san_suite.py
```

### 4.4 Save Generation & Integrity Verification (`tools/check_save_integrity.py`)

`tools/check_save_integrity.py` performs read-only AES-128-CTR decryption and MurmurHash3 x86_32 checksum verification across all ACNH v1.0.0 (`REV_100`) save files (`main.dat`, `personal.dat`, `postbox.dat`, `photo_studio_island.dat`, `profile.dat`):

```bash
# Generate a valid 4-5 star stress-test save (10 villagers, upgraded buildings, 500+ outdoor items)
.venv/bin/python tools/create_5star_save.py \
  --base tools/test_save_3 \
  --out build/diagnostics/save_5star

# Verify save cryptographic & MurmurHash3 integrity (read-only)
.venv/bin/python tools/check_save_integrity.py tools/test_save_3
.venv/bin/python tools/check_save_integrity.py build/diagnostics/save_5star
```

---

## 5. Automated Cemu 2.6 Certification

`tools/packaging/test_cemu.py` provides an isolated, reproducible Cemu 2.6 certification harness:

- **Isolated CoW Title Cloning**: Clones the staged title tree via APFS copy-on-write (`cp -cR`) into `<output>/title` so concurrent rebuilds never mutate a live Cemu session (disable only when debugging via `--no-snapshot`). Passing `--cemu-root <dir>` reuses an isolated portable Cemu profile and its warm Vulkan `shaderCache` across runs without touching your system Cemu install.
- **Retail Wii U Stress & Hardware-Twin Flags**:
  - `--retail-844m-frag`: Writes `arena_mb=760`, `retail_mem_policy=1`, `mem2_target_total_mb=844`, `mem2_frag_test=1`, `real_wiiu_policy=1` into the isolated run's `sdcard/acnh_mem.cfg` (never modifies `build/title/` or packaged WUPs).
  - `--real-wiiu-policy`: Forces real Wii U runtime policy paths (default on with `--retail-844m-frag`).
  - `--wiiu-twin-telemetry`: Enables `[ACNH/TWIN]` counter telemetry with zero timing overhead (add `--wiiu-timing-twin` to simulate MLC/SD I/O and Latte GPU retire latencies).
  - `--wiiu-twin-gate`: Fails the run (non-zero exit) if any static or runtime Hardware-Twin regression gate fails (optionally compared against `--twin-baseline <prev_result_or_log>`).
- **Automated Log Invariants & Visual Screenshot Checks**:
  - `--assert-invariants` and `--fail-on-oom` (both enabled by default) assert zero fatal crashes (`OSPanic`/`SEGV`/`DSI`/`ISI`/`FDR_FATAL`), zero OOM-NULL/GX2 OOM, zero `trim_to(1024 KiB)` or non-RT MEM2 wipes, zero post-warmup `GX2DrawDone` drains (`drn>=1`), `cmdbuf <= 6656 KiB` (override with `--cmdbuf-max-kib 9216` on dense 5-star islands), steady-state `ax_cur_delta` in `[432000, 528000]`, `BFS reached <= 25000`, `pbc-cache loads > 0` outdoors, and zero critical `[FDR]`/`[watchdog]` anomalies.
  - `--shot-at <csv>` captures timed TV + GamePad (DRC) screenshots; event-driven `[bot-shot]` markers capture `scene_*_tv.png` bursts and automatically run V1-V5 pixel regression gates (`--visual-gates`, optionally enforcing specific scene tags via `--require-shots`). Use `--no-screenshots` and `--exit-on-milestones <csv>` for fast headless runs.

> **macOS App Nap & Host Hygiene:** Always wrap Cemu runs with `caffeinate -i -d` (the harness also passes `-NSAppSleepDisabled YES`) to prevent macOS from throttling background Cemu onto efficiency cores. Avoid concurrent heavy builds during timed benchmarks, record host load (`uptime`), and note that ACNH's in-game day rolls over at `05:00` local time (which can alter weather and render pass counts).

### 5.1 Scenario A — Baseline Island Certification (`tools/test_save_3`)

```bash
caffeinate -i -d .venv/bin/python tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/diagnostics/cemu_cert_island \
  --seed-save tools/test_save_3 \
  --bot-mode 1 \
  --retail-844m-frag \
  --real-wiiu-policy \
  --wiiu-twin-telemetry \
  --wiiu-twin-gate \
  --assert-invariants \
  --fail-on-oom \
  --marker "[ACNH]" --hold-after-marker 190 \
  --shot-at 60,90,120,150,175 --timeout 260
```

### 5.2 Scenario B — 4-5 Star Island & Upgraded Museum Stress Test

```bash
caffeinate -i -d .venv/bin/python tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/diagnostics/cemu_cert_5star \
  --seed-save build/diagnostics/save_5star \
  --bot-mode 2 \
  --retail-844m-frag \
  --real-wiiu-policy \
  --wiiu-twin-telemetry \
  --wiiu-twin-gate \
  --assert-invariants \
  --fail-on-oom \
  --cmdbuf-max-kib 9216 \
  --marker "[ACNH]" --hold-after-marker 380 \
  --shot-at 295,360 --timeout 480
```

### 5.3 Scenario C — Full New Game Flow Certification

```bash
caffeinate -i -d .venv/bin/python tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/diagnostics/cemu_cert_newgame \
  --bot-mode 1 \
  --retail-844m-frag \
  --real-wiiu-policy \
  --wiiu-twin-telemetry \
  --wiiu-twin-gate \
  --assert-invariants \
  --fail-on-oom \
  --marker "[ACNH]" --hold-after-marker 380 \
  --shot-at 60,120,210,270,350 --timeout 450
```

Every run writes `cemu.log`, `acnh_wiiu.log`, captured screenshots, `wiiu_twin_report.json`, and a machine-readable `result.json` into `--output`.

---

## 6. Packaging & Deploying to Real Wii U

### 6.1 Pre-Packaging Checklist

Before generating a WUP installer for console deployment, confirm all gates pass cleanly:

```bash
make verify-all
.venv/bin/python tools/verify_binary_contracts.py --require-staged
.venv/bin/python tools/wiiu_hardware_twin.py audit-binary --strict
```

Confirm that `build/title/` contains:
- Production build flags (`PROD_PROF_OFF`) and **zero** development trigger files (`acnh_bot.txt`, `acnh_mem.cfg`, `acnh_prof.txt`).
- All 13 Cafe OS modules (`acnh.rpx`, `acnh_rt.rpl`, `acnh_hot_0.rpl`, `acnh_main_0..8.rpl`, `acnh_sdk_0.rpl`) and auto-sized `cos.xml` `max_codesize`.

### 6.2 Staging & Cryptographically Verified WUP Packaging

1. **Stage the Wii U title tree** (`code/`, `content/`, `meta/`):

```bash
.venv/bin/python tools/packaging/stage_title.py --skip-romfs
```

2. **Package and independently verify the WUP installer** via `tools/packaging/pack_console.py`:

```bash
.venv/bin/python tools/packaging/pack_console.py \
  --title build/title \
  --out build/ACNH_WiiU_WUP \
  --otp "$WIIU_OTP_BIN" \
  --jar "$NUSPACKER_JAR" \
  --control-icon "$ACNH_GAME_DIR/control/icon_AmericanEnglish.dat" \
  --opening-movie "${WIIU_BOOT_MOVIE:-$ACNH_GAME_DIR/romfs/Movie/OpeningMovie.webm}"
```

`pack_console.py` enforces the following console-compliance and cryptographic guarantees:
- Reads the Wii U Common Key directly from `otp.bin[0xE0:0xF0]` in memory and redacts all key material from logs (`build/nus-work/nuspacker.log`).
- Generates and validates console-compliant `app.xml`, `cos.xml`, `meta.xml` (Title ID `0005000021AC0001` / `WUP-P-ACNH`), uncompressed bottom-left TGA 2.0 meta artwork (`iconTex.tga`, `bootTvTex.tga`, `bootDrcTex.tga`, `bootLogoTex.tga`), `bootSound.btsnd`, and `bootMovie.h264`.
- Strips `.DS_Store` / `._*` sidecars, rejects symlinks, enforces Wii U Error `157-9999` limits (`<= 256` staged files and `00000000.app <= 32 KiB`), and verifies every `.app` stays strictly under the 4 GiB FAT32 limit.
- Runs `NUSPacker.jar` inside an isolated temporary directory, then independently decrypts `title.tik` and every `.app` content using AES-128-CBC to verify the TMD SHA-256, H0-H3 hash trees, decrypted FST, and every packaged file byte-for-byte (`CRYPTO-VERIFIED PASS!`), writing `build/nus-work/package-verification.json`.
- Supports `--meta-only` (regenerate/validate metadata only) and `--verify-only` (re-verify an existing WUP directory).

### 6.3 Safe FAT32 SD Card Copy & Readback SHA-256 Verification

Never deploy multi-gigabyte WUP packages to a FAT32 Wii U SD card using an unverified plain `cp`: OS buffer caching on 1.7-1.9 GiB `.app` files and macOS AppleDouble (`._*`) sidecars can leave incomplete writes (missing `title.tmd` or corrupted blocks) that cause NUSspli / WUP Installer GX2 to reject or hide the installer folder.

Use direct uncached I/O (`F_NOCACHE` on macOS / `os.fsync` per file), strip any OS metadata sidecars, and perform a cold readback SHA-256 check of every file before ejecting `<SD_MOUNT>`:

```bash
SD_MOUNT=/path/to/mounted_wiiu_sd   # Replace with your SD card mount point
DST="$SD_MOUNT/install/ACNH_WiiU_WUP"

.venv/bin/python - "$DST" <<'PY'
import fcntl, hashlib, os, sys
from pathlib import Path

src_dir = Path("build/ACNH_WiiU_WUP")
dst_dir = Path(sys.argv[1])
dst_dir.mkdir(parents=True, exist_ok=True)

def sha256_uncached(path: Path) -> str:
    h = hashlib.sha256()
    fd = os.open(path, os.O_RDONLY)
    try:
        if sys.platform == "darwin":
            fcntl.fcntl(fd, 48, 1)  # F_NOCACHE
        while chunk := os.read(fd, 4 * 1024 * 1024):
            h.update(chunk)
    finally:
        os.close(fd)
    return h.hexdigest()

files = sorted(p for p in src_dir.iterdir() if p.is_file() and not p.name.startswith(("._", ".DS_Store")))
src_hashes = {}
for src in files:
    dst = dst_dir / src.name
    h = hashlib.sha256()
    wfd = os.open(dst, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    try:
        if sys.platform == "darwin":
            fcntl.fcntl(wfd, 48, 1)  # F_NOCACHE
        with src.open("rb") as rf:
            while chunk := rf.read(4 * 1024 * 1024):
                os.write(wfd, chunk)
                h.update(chunk)
        os.fsync(wfd)
    finally:
        os.close(wfd)
    src_hashes[src.name] = h.hexdigest()

for junk in list(dst_dir.glob("._*")) + list(dst_dir.glob(".DS_Store")):
    junk.unlink(missing_ok=True)

for name, expected in src_hashes.items():
    actual = sha256_uncached(dst_dir / name)
    if actual != expected:
        raise SystemExit(f"SHA-256 MISMATCH for {name}: expected {expected}, got {actual}")

print(f"SD VERIFIED PASS: {len(src_hashes)}/{len(src_hashes)} files match SHA-256 -> {dst_dir}")
PY

# Flush filesystem buffers and safely unmount/eject before removing the SD card
sync
# macOS: diskutil eject "$SD_MOUNT"
# Linux: umount "$SD_MOUNT"
```

Install the package on the Wii U using **NUSspli** or **WUP Installer GX2** (from `sd:/install/ACNH_WiiU_WUP/`).

### 6.4 Build Archiving & Post-Console Diagnostics Discipline

Maintain strict provenance for every build flashed to real Wii U hardware so performance measurements and regression baselines remain reproducible:

1. **Archive every console-deployed build** under a release/wave tag (for example `build/diagnostics/<release-tag>/`):
   - `git rev-parse HEAD` and `git status --short` snapshot
   - `build/acnh.elf` (debug symbols for static Hardware-Twin analysis and crash PC symbolization)
   - `build/title/code/cos.xml` and `build/nus-work/package-verification.json`
   - Paired Cemu certification `result.json`, `acnh_wiiu.log`, and `wiiu_twin_report.json`
2. **Collect and analyze real-hardware telemetry** after console testing:
   - Copy `sd:/acnh_wiiu.log` from the Wii U SD card into the matching archive directory.
   - Analyze and compare against Cemu predictions:
     ```bash
     .venv/bin/python tools/wiiu_hardware_twin.py analyze-log \
       build/diagnostics/<release-tag>/real_wiiu.log \
       --elf build/diagnostics/<release-tag>/acnh.elf
     .venv/bin/python tools/wiiu_perf_model.py build/diagnostics/<release-tag>/real_wiiu.log
     ```
   - Re-calibrate the Hardware-Twin model whenever major Espresso/Latte pipeline changes land (`tools/wiiu_hardware_twin.py calibrate`).
3. **Runtime rollback switches without rebuilding**: Individual performance/rendering toggles can be overridden on a test console via `sd:/acnh_mem.cfg` (e.g., `gate_depth_shadow_off=0`, `q16_rigid_cloth=0`, `gate_sound_update=0`, `q16_actor_trim=0`, `gate_planar_refl=0`, `hw_scanout_576p=0`, `enable_fxaa=0`, `b1_midrange_decim=0`, `fg_npc_30hz=0`). Never package `acnh_mem.cfg` inside `build/title/`.
