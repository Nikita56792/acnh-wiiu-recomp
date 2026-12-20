# acnh-wiiu-recomp

Static recompilation port of ***Animal Crossing: New Horizons* (Nintendo Switch v1.0.0 → Nintendo Wii U)** — Title ID `0005000021AC0001` (`WUP-P-ACNH`) — targeting retail Cafe OS hardware (Espresso 3-core PowerPC 750CL @ 1.243 GHz + Latte R600/R700 GPU @ 550 MHz, 32 MiB MEM1 eDRAM, 1 GiB MEM2 DDR3).

- **Current Milestone:** **Wave W.10.5-safe** (`2026-12-20`) — builds on W.10.3-safe (W.9 37-minute zero-crash retail core + 4 isolated user fixes + Tent-exit UI Draw / Worker1 concurrency fix) with deferred `SoundUpdate` preCalc synchronization and `audren` `voice_apply_stop` stop→play reset fix
- **Gameplay Video:** [Animal Crossing: New Horizons Wii U port (YouTube)](https://www.youtube.com/watch?v=qVywyFRl4sI)
- **Source Target:** *Animal Crossing: New Horizons* v1.0.0 (`01006F8002326000`, AArch64 Little-Endian, NVN)
- **Companion Framework & Porting Handbook:** [`switch-wiiu-recomp`](https://github.com/Nikita56792/switch-wiiu-recomp) — reusable Switch-to-Wii U static recompilation architecture, toolchain patterns, and hardware porting methodology distilled from this port

> **Source-Only Repository:** This repository contains clean-room recompiler tooling, Cafe OS C runtime, native HLE implementations, shader translators, asset pipelines, and verification suites only. No copyrighted Nintendo ROMs, game assets, shaders, saves, console keys, or compiled game binaries are included.

---

## Gameplay Video

[![Animal Crossing: New Horizons Wii U port](https://img.youtube.com/vi/qVywyFRl4sI/maxresdefault.jpg)](https://www.youtube.com/watch?v=qVywyFRl4sI)

Watch on YouTube: [https://www.youtube.com/watch?v=qVywyFRl4sI](https://www.youtube.com/watch?v=qVywyFRl4sI)

---

## 1. Status & Retail Wii U Hardware Benchmarks

Wave **W.10.3-safe** builds on **Wave W.10.2-safe (Option A)** — pairing the verified **Wave W.9** retail console core (37 minutes of continuous play on physical Wii U hardware with zero crashes, zero `ORANGE` memory warnings, and verified saves) with four targeted user-facing fixes, safe synchronization hardening, and the **Tent-exit UI Draw / Worker1 concurrency fix**, without speculative scheduler or memory-pool churn.

### Retail Wii U Hardware Measurements (Wave W.9 Baseline — 37 min, 0 Crashes)

Measured directly on physical retail Wii U hardware (`sd:/acnh_wiiu.log`, 37-minute session covering title, outdoor island exploration, Resident Services tent, Nook Miles, NPC dialogues, and saves, with 30 Hz dynamic outdoor shadows enabled):

| Workload / Metric (Retail Wii U) | Wave W.8.2 | Wave W.9 Baseline | Delta / Notes |
| --- | ---: | ---: | --- |
| **Outdoor `MainField` (`draws >= 650`)** | `18.18 FPS` | **`18.70 FPS`** (`n = 161`) | **`+0.52 FPS`** · `c1_active = 45.98 ms`; Seg 1 up to **`20.55 FPS`**, Seg 3 steady **`19.05 FPS`** |
| **Indoor / Tent (`Resident Services`)** | `21.20 FPS` | **`21.75 FPS`** (`n = 88`) | **`+0.55 FPS`** · `c1_active = 43.40 ms`, `0` RT OOM / `fb-tex`, clean atlas coherency |
| **Title Screen (`cTitle` 3D)** | `20.50 FPS` | **`21.10 FPS`** steady (`20.75` avg) | **`+0.25 FPS`** · stable across full title cycle |
| **Free `MEM2` (median)** | `8 MiB` (`39 ORANGE`) | **`23 MiB` (`0 ORANGE`)** | **`+15 MiB`** via 29.7 MiB Foreground Bucket (`vbo_ev -43.8%`, `tex_ev -48.3%`) |
| **Async Save Write Latency** | — | **`0.33–0.43 s`** | Down from `155.8 s` synchronous stall; **`15/15`** verified on retail Wii U + **`24/24`** MurmurHash3 regions |
| **Nook Miles (`cSonkatsuResultMain`)** | `5.82 s` (crash) | **`3.67 s` (`7/7`, 0 crashes)** | **`-37%`** load latency; `0` `fatal-guard` / `oob-guard` |
| **Audio (`48 kHz` AX DSP)** | `stale = 0` | **`stale = 0`** | 100% voice & ocean ambience stability with Paired-Singles mixer |

### What Wave W.10.2-safe / W.10.3-safe Add Over the W.9 Core

1. **1-Pass Luma-FXAA 3.11 Console + DRS Floor Adjustment:** Branchless FXAA 3.11 Console (`ps_gprs = 9`, `0` stack, `0` R600 audit errors) enabled down to `DRS >= 62.5%` with DRS-aware GPU hysteresis, tent recovery to **`87.5%` + FXAA**, and Direct 576p HW Scanout when FXAA steps down.
2. **Live MyDesign Brush Strokes (`cMyDesignEdit`):** CPU-writable linear texture tracking (`linear_hash`, `backend_pool_written`, `0x029d81c0` dirty hook) renders brush strokes in 1 frame on the 2D preview, 3D easel, and grid prior to saving.
3. **Bulletin Board Stylus Recovery (`cBoard`):** Bounded touch-release pending window (`120 ms`) and `GetTouchScreenStates<16>` timestamp gating prevent stylus input lockups after closing `SwkbdPage`, plus input state reset on HOME Menu entry.
4. **HOME Menu UI Canvas Integrity:** Preserves `was_gpu_owned` / `was_rt` texture flags and persistent `oekaki` render targets (`512×320` / `1230×780`), relocates MEM1 targets cleanly on Foreground Release with `GX2Invalidate(CB|DB)`, and idempotently reinitializes MEM1 on Acquire.
5. **Safe Runtime Hardening & Hardware-Twin Calibration:**
   - All critical Dekker synchronization barriers (`t12`, `t19`, `t22`, `audio_wiiu`, `gx2_device`, `cmdbuf`) hardened with `rA = 0` `lwarx`/`stwcx.` atomic sequences (eliminating a Cemu 2.6 NOP-`hwsync` JIT bug while cutting `acnh.elf` `hwsync` count `274 → 211` and weighted barriers `3,665 → 3,479.5`).
   - 2-zone HEAD/TAIL `movie_slab` RT allocation, `t22_mask_busy_helper_cores()` invariant, `kernel_notify_stage_loading()`, and `thr+0xb0` bit-0 lock guard.
   - **Wii U Hardware-Twin** (`tools/wiiu_hardware_twin.py`): calibrated against paired physical Wii U and Cemu logs (**`RMSE = 0.805 FPS`** initial W.6/W.7 fit; refined to `0.611 FPS` on 3-wave W.6/W.7/W.8.2 phase calibration, predicting real W.9 hardware within **`-0.67 ms / -1.4%`**).
6. **Tent-Exit UI Draw / Worker1 Concurrency Hardening (Wave W.10.3-safe):**
   - Permanently serializes `UILoad #0/#1` onto a single Espresso core in all modes (`0x1` Core 1 in `LOAD`, `0x2` Core 0 in `3D`) and joins in-flight async `eui::Calc` on Core 1 before UI/Scene `ExpHeap` teardown (`loader.c`) and at `RenderDisplay::draw` entry (`t30_ui_draw.c`).
   - Closes EUI worker state/manager switch races (seq_cst `xchg`/fence post-publish re-checks and bounded idle drain on `mgr` switch, plus `draws >= 180` gating in `t12_sys.c`), removes the `eui::Screen::Draw` `ReadWriteLock` bypass, adds `Pane::Draw`/`LayoutEx::draw` pointer/vtable guards (`t30_ui_draw.c`), and validates layer/vtable invariants on the `0x02a29050` job path (`t10.c`).

**Honest Bottleneck Assessment:** Latte GPU (`~22.8 ms` on dense `MainField` frames), MEM1 eDRAM (`fb = 0`), and MEM2 DDR3 (`23 MiB` free, `0 ORANGE`) all have substantial headroom. The remaining ceiling on outdoor `MainField` (`18.70–20.55 FPS`) is **Espresso Core 1 single-threaded CPU execution** (`~46 ms` active across `ActorMultiCalc`, model/render prep, and remaining lifted game code).

---

## 2. Technical Architecture

### 2.1 AArch64 → C → PowerPC32 Static Recompiler

- **13 Cafe OS Modules (`149,716` disjoint lifted functions):** `acnh.rpx` (runtime, kernel/IPC, NVN→GX2, services, HLE) + `acnh_rt.rpl` (shared helper exports) + `acnh_hot_0.rpl` + `acnh_main_0..8.rpl` + reachable-only `acnh_sdk_0.rpl`. Total staged Cafe OS Code Area fits inside `151 MiB` (`cos.xml max_codesize = 0x09800000`).
- **3-Tier Espresso L2 Optimization (`Makefile`, Fat LTO):** Compiled with `devkitPPC` (`powerpc-eabi-gcc -mcpu=750 -meabi -mhard-float -mpowerpc-gfxopt -Wa,-m750cl -ffp-contract=off -fno-jump-tables -flto=auto -ffat-lto-objects`, linked with `-fdisable-ipa-icf`):
  - **`HOT_CFLAGS` (`-O3`, 39 TUs):** `simd_ops`, `cpu_atomics`, `dispatch` (stackless 2-stage 64-bit multiplicative Bloom + `CPU_HAS_INLINE_DCACHE`), `audio_wiiu`, `cmdbuf`, `gx2_replay`, `gx2_device`, `libc_hle`, `nn_os_hot_hle`, and hot MainField HLE tiers (`_savegpr`/`_restgpr` tail calls reduced `-97.3%`).
  - **`O2_CFLAGS` (`-O2`, 6 TUs):** `kernel`, `wiiu_platform`, `tegra`, `gx2_textures`, `acnh_perf_hooks`, `setjmp_hle`.
  - **`COLD_CFLAGS` (`-Os`, 38 TUs) + `NO_HOT_SECTION_RPX_OBJS`:** Moves cold runtime and Core 0 replay out of `.text.hot`, compacting `.text.hot` to **`1.32 MiB`** so hot Core 1 runtime code stays resident in Espresso Core 1's **2 MiB L2 cache**.
- **PGO Hot Module (`acnh_hot_0.rpl`):** Packs **`3,230` hot functions** into **`3.375 MiB` `.text`** with zero live HLE bypasses and fixed `hot0_blr_ic` inline caching across `1,666` call sites.
- **RPL Relocation Stripping (`tools/recomp/strip_rpl_none_relocs.py`):** Eliminates **`5,648,639` dead `R_PPC_NONE` relocations (`92.03%`)** across the 12 `.rpl` modules — saving **`14.81 MiB`** on disk and **`64.64 MiB`** of boot-time zlib decompression.

### 2.2 Native C HLE Library & Bit-Exact Verification

- **2,278 unique guest PCs** intercepted via **`2,385` `hle_override` registrations** (`2,221` in `main`, `57` in `sdk`) across **57 HLE tiers** (`82` C files in `runtime/hle/`), alongside `9` `rt_register_hook`, `246` `hle_register`, and `29` `k_math_syms` entries.
- **100% C++ Vtable Coverage:** Verified statically across all staged RPLs — **`76,042 / 76,042` vtables** and **`95,232 / 95,232` (100.000%)** `.text` function pointers resolve cleanly (`tools/verify_vtable_coverage.py`).
- **0-ULP Unicorn Verification:** Native C HLE packs (including Espresso Paired-Singles SIMD paths, `nn::fontll`, AES-128-CTR, math/matrix/culling/Phive/AS/XLink leaves) are differentially tested against original AArch64 machine code in **Unicorn Engine** and the Shadow HLE Differential Oracle (`tools/oracle/run_oracle.py`) at **0 ULP** register and guest-memory equivalence.

### 2.3 3-Core Espresso SMP Topology

| Espresso Core | L2 Cache | Primary Threads & Responsibilities |
| --- | ---: | --- |
| **Core 1** (`WIIU_CORE_MAIN`) | **2 MiB** | `AcnhMain` (prio `14`: `GameFramework::procFrame_`, `ActorMgr`, `MainScene`, `eui`, Layer3D display list recording); `main()` Cafe OS `ProcUI` pump (prio `12`, elevated to `10` on Release/Exit) |
| **Core 0** (`WIIU_CORE_AUX`) | **512 KiB** | `AcnhGx2Owner` (prio `10`: GX2 PM4 command replay, async FIFO, descriptor ring, Foreground Release/Acquire); `AcnhCondTimer` / `AcnhMsC0` (`13`); `AcnhRndSmp0` / `UILoad` (`15`); `ActorCalcSub1` / `SeadWorker1`; `AppJobC0`; `AcnhAudBgC0` (`18`); `AcnhLogWriter` (`29`) |
| **Core 2** (`WIIU_CORE_IO`) | **512 KiB** | `ACNHAudrenC2` (`8`), `ACNHAudoutC2` (`9`), `aal` (`12`), `AcnhPresent` / `AcnhMsC2` (`13`), `AcnhRndSmp2` (`14`), `ActorCalcSub0` / `SeadWorkerC2` (`15`), `DepthShadow` coarse C2 worker, `AppJobC2`, `Lp::Sys::VibrationThread` (`20`), `ACNHSaveC2` (`22`, boosted to `10` on flush/shutdown) |

- **`ActorMultiCalc` SMP (`t12_sys.c`):** 3-core parallel execution across Phases 0/1/2/3 with spin-first generation barriers, 1-shot worker wakeups, per-bucket work classification, and `g_t12_npc_p1_ai_mtx` protecting the global villager navmesh singleton.
- **Render SMP (`t22_render_smp.c`):** 3-core `gsys::ModelScene::calc` (`core_mask = 0x7`) with isolated per-core `DisplayListPool` arenas, stateless batch splitting in `agl::lyr::RenderDisplay::drawRenderSteps`, fine-grained `ModelScene::draw`, coarse parallel `DepthShadow` on Core 2, and `t22_mask_busy_helper_cores()` + Dekker `done_cv` synchronization.
- **3-Core `FieldRenderCulling` Pass 2 (`C1+C2+C0`):** Parallelized visibility/horizon culling with Core 0 fallback when Core 2 is servicing audio.

### 2.4 NVN → Latte GX2 Graphics Backend

- **Asynchronous Core 0 Owner (`gx2_device.c`, `gx2_replay.c`):** Dedicated `AcnhGx2Owner` drains a 64-slot job FIFO and a 4,096-entry descriptor ring (`s_desc_ring`), paired with a 3-slot `4.5 MiB` UBO ring (`wraps = 0`), `t2w = 0` staging pools, and `GX2SetSwapInterval(1u)` 60 Hz hardware flips governed by a 30 FPS phase-locked soft pacer (avoiding 30→15 FPS VSync cliff quantization).
- **Offline R600/Latte Shader Pipeline (`tools/shaders/`):** Full Maxwell → GLSL → CafeGLSL → R600/Latte translation across `BNSH` and all 10 `BAHS` v9 `.sharcb` archives: **`7,459` shader pairs** (`wiiu_shaders.pak`, streamed in `<= 64 KiB` chunks + `5,106` CB1 sidecar entries). Audited statically by `r600_audit.py`: **`ok: true`, `errors: 0`**, `unsafe_vfetch: 0`, `r123_collisions: 0`, `tex_raw_hazards: 0`, `broken_sample_c_dref: 0`, `gpr_partition_violations: 0`.
- **8-Step 3D-Only DRS & Direct 576p HW Scanout:** Dynamically scales 3D scene resolution in `64×36` increments from `56.25%` (`576×324`) to `100%` (`1024×576`) while keeping 2D UI/HUD at native `1280×720`, shadow maps (`768×768 D16+HiZ` in MEM1), NV12 video, and DoF mip chains unscaled. Outputs via `GX2SetTVScale(1280, 720)` with Direct HW Scanout, 1-pass Luma-FXAA 3.11 Console, and DRC GamePad mirroring.
- **MEM1 eDRAM & 29.7 MiB Foreground Bucket (`MEM_BASE_HEAP_FG`):** Primary render targets and shadow maps stay in 32 MiB MEM1 (`fb = 0`). The **`30,260 KiB` (~29.7 MiB)** free DDR3 tail of `MEM_BASE_HEAP_FG` after TV/DRC scanbuffers hosts a dynamic `MEMExpHeap` for Raw-LE VBO/IBO caches and rebuildable guest non-RT textures, torn down cleanly prior to `MEMFreeToFrmHeap` on HOME Release and restored on Acquire.

### 2.5 Audio, WRFX v2 RomFS, 14-Language Memory Budget & Platform Services

- **Paired-Singles Audio + Offline ADPCM (`audio_wiiu.c`, `tools/assets/bars_ima_baker.c`):** Translates `audren:u` / `audout:u` to Cafe OS `sndcore2` (AX) at 48 kHz on Core 2 using Espresso Paired-Singles linear resampling, first-write PS mixing, and dirty-mask voice updates (`-40–55%` Core 2 CPU, `stale = 0`). All **`582 / 582` `.bars`** archives are baked offline into IMA-ADPCM.
- **WRFX v2 RomFS (`fs_wiiu.c`, `tools/assets/repack_fast_romfs.py`):** **`66,793` files** (`3,352.8 MiB` across 3 `.pak` containers, down from `6.3 GiB`), ASTC/BC7 transcoded to Latte-native BC1–BC5, Maxwell microcode stripped, 64-byte aligned, Tier 0+1 clustered at the start of `romfs_0.pak`, read via `1 MiB` direct FSA DMA with a fragmentation-resilient index cache and a 48-slot WLZ4 RAM pool (`pbc-cache`).
- **14-Language Zero-Sum Memory Budget (`specs/memory_budget.toml`):** Single declarative source of truth generating `runtime/include/generated/memory_budget_gen.h`, checked for zero drift by `tools/gen_memory_budget.py --verify`. Enforces **`700.00 MiB`** retail (`855 MiB` stock / `844 MiB` Aroma, `760 MiB` guest arena) and **`778.00 MiB`** Cemu Top-6 `sead` partitions (`cSys`, `cGfx`, `cRes`, `cSnd`, `cScene`, `cOthers`), plus the zero-sum locale invariant `ResUnitMgr(L) + MsgHeap(L) == 49.75 MiB` across all **14 ACNH v1.0.0 languages** (`ja`, `en-US`, `en-GB`, `ru`, `ko`, `zh-Hans`, `zh-Hant`, `es`, `es-419`, `it`, `nl`, `fr`, `fr-CA`, `de`).
- **Native Cafe OS Integration:**
  - **ProcUI & HOME Menu (`main_wiiu.c`, `wiiu_platform.c`):** `OSBlockThreadsOnExit()` + `ProcUIInitEx` with bounded save flush, full Foreground Release/Acquire (HOME Menu & resume), and clean `< 1.5 s` shutdown (`ProcUIShutdown(); _Exit(0);`).
  - **Async Save Pipeline (`libc_hle.c`, `fs_wiiu.c`):** 64 KiB block LZ4 plaintext snapshot on Core 1 (`~165 KiB` for a 23 MiB island save, `0.33–0.43 s` on real Wii U), lazy Copy-on-Write, deferred AES-128-CTR encryption + 256 KiB DMA `FSWriteFile` on `ACNHSaveC2` (Core 2), and atomic `.dat` → `*Header.dat` ordering (`15/15` retail + `24/24` MurmurHash3 verified).
  - **NFC / amiibo (`runtime/services/nfc_wiiu.c`):** Bridges Switch `nn::nfp` (`nfp:user`) to Cafe OS `nn_nfp.rpl` for NTAG215 amiibo figures and cards via the Wii U GamePad reader.
  - **GamePad & Pro Controller Rumble (`runtime/hle/input_wiiu.c`):** 0-IPC `VibrationNode::Update` / `SendVibrationValues` intercept driving `VPADControlMotor` (16-bit 120 Hz front-loaded PWM) and `WPADControlMotor`, with guaranteed motor stop across all HOME/Power/exit paths.
  - **Hardware H.264 Video (`runtime/hle/movie_wiiu.c`):** Native Cafe OS `h264.rpl` (`H264DEC`) 1280×720 playback for `cOpeningMovie`.

---

## 3. Repository Layout

```text
.
├── Makefile                        # Cafe OS Wii U build (acnh.rpx, acnh_rt.rpl, verify-tier0/1/all)
├── Makefile.host                   # Host headless runner (null NVN backend)
├── Makefile.oracle                 # Shadow HLE Differential Oracle build
├── LICENSE                         # GNU General Public License v3.0
├── specs/
│   ├── memory_budget.toml          # Single source of truth: 14-language retail/Cemu memory layout
│   ├── resource_skip_policy.toml   # RomFS skip/transform rules & loader provider hooks
│   └── wiiu_twin_calibration.json  # Calibrated Wii U Hardware-Twin parameters
├── runtime/
│   ├── core/                       # Cafe OS entry (main_wiiu), 3-core kernel, loader, dispatch,
│   │                               # wiiu_platform, simd_ops, cpu_atomics, wiiu_twin, ipc, oracle
│   ├── hle/                        # 82 C files: 57 game HLE tiers (2,278 PCs), acnh_perf_hooks,
│   │                               # fontll_hle, nn_os_hot_hle, input_wiiu, movie_wiiu, vi_wiiu, libc_hle
│   ├── nvn/                        # Switch NVN frontend (objects, cmdbuf, formats, tegra) +
│   │   └── gx2/                    # Latte GX2 backend (gx2_device, gx2_replay, gx2_textures,
│   │                               # gx2_shaders, gx2_latte_strict, gx2_compute_fb)
│   ├── services/                   # audio_wiiu (AX + PS SIMD), fs_wiiu (WRFX v2 + async saves),
│   │                               # nfc_wiiu (nn_nfp amiibo), time_acc_am, net_stubs
│   └── include/                    # Runtime/CPU/HLE/SIMD headers & generated/memory_budget_gen.h
├── tools/
│   ├── recomp/                     # AArch64→C recompiler (gen.py, lifter.py, simd_c.py, rpl_pack.py,
│   │                               # strip_rpl_none_relocs.py, nso.py, analyze.py)
│   ├── shaders/                    # maxwell_to_latte.py, maxwell_cli.c, r600_audit.py,
│   │                               # gen_fxaa_present_gsh.py, pack_cb1.py
│   ├── assets/                     # convert_romfs.py, repack_fast_romfs.py, build_romfs_index.py,
│   │                               # bars_ima_baker.c, convert_movie.py, texdecode_cli.c
│   ├── packaging/                  # stage_title.py, pack_console.py, test_cemu.py, XML templates
│   ├── oracle/                     # audit_registry.py, run_oracle.py (Shadow HLE Oracle)
│   ├── san/                        # 7 SMP/MEM2 TSan + ASan/UBSan test harnesses + wut_mock/
│   ├── sim/                        # heap_replay.c (offline 14-language Aroma heap simulator)
│   ├── verify_binary_contracts.py  # Tier-0: 10 static ELF/RPX/RPL safety & barrier contracts
│   ├── verify_vtable_coverage.py   # Tier-0: 100% vtable & .text pointer coverage (95,232/95,232)
│   ├── gen_memory_budget.py        # Tier-0: memory_budget_gen.h generator & zero-drift verifier
│   ├── verify_romfs_completeness.py# Tier-0: WRFX v2, skip policy & 14-language MsgHeap audit
│   ├── wiiu_hardware_twin.py       # Static binary audit & calibrated Real Wii U FPS predictor
│   ├── run_host_tests.py           # Tier-1: parallel host & Unicorn test runner (106 test suites)
│   ├── run_smp_san_suite.py        # Tier-1: SMP TSan + ASan/UBSan suite runner
│   ├── replay_heap_trace.py        # Tier-1: 14 languages × 4 Aroma memory tiers replay gate
│   ├── check_save_integrity.py     # Read-only AES-128-CTR + MurmurHash3 x86_32 save verifier
│   └── test_*.py                   # Host unit & Unicorn 0-ULP differential test suites
└── docs/
    ├── ARCHITECTURE.md             # Deep dive: recompiler, 3-core SMP, NVN→GX2, memory budget
    ├── HARDWARE_BENCHMARKS.md      # Retail Wii U wave-by-wave measurements & Hardware-Twin fit
    ├── PORTING_NOTES_ACNH.md       # ACNH-specific bugs, postmortems, HLE invariants & W.10.2-safe notes
    └── TOOLS_AND_WORKFLOW.md       # Full build, shader/RomFS pipeline, Cemu E2E & SD deploy reference
```

### Documentation

- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — Static recompiler internals, Espresso 3-core SMP topology, NVN→GX2 pipeline, shader architecture, and 14-language memory layout.
- [`docs/HARDWARE_BENCHMARKS.md`](docs/HARDWARE_BENCHMARKS.md) — Wave-by-wave physical retail Wii U telemetry, W.9 37-minute baseline breakdown, and Wii U Hardware-Twin calibration.
- [`docs/PORTING_NOTES_ACNH.md`](docs/PORTING_NOTES_ACNH.md) — ACNH-specific engine bugs, HLE invariants, postmortems, and Wave W.10.2-safe (Option A) engineering notes.
- [`docs/TOOLS_AND_WORKFLOW.md`](docs/TOOLS_AND_WORKFLOW.md) — Complete build, RPL packing, shader/RomFS asset pipeline, Cemu E2E certification, and retail WUP/SD deployment workflow.

---

## 4. Build & Verification Quick Start

### Prerequisites

- **Legally dumped *Animal Crossing: New Horizons* v1.0.0** (decrypted Nintendo Switch ExeFS `main` & `sdk` NSOs and RomFS directory).
- **Your own Wii U console `otp.bin`** (1024 bytes) and `NUSPacker.jar` if packaging encrypted WUP installers for retail hardware.
- **devkitPro** (`devkitPPC`, `wut`, `elf2rpl`, `rplexportgen`, `rplimportgen`, `readrpl`) + Wii U/PPC portlibs (`lz4`, `zstd`, `zlib`).
- **CafeGLSL** (`glslcompiler`) for compiling translated GLSL shaders into Latte `.gsh` binaries.
- **Python 3.11+** (`capstone`, `unicorn`, `lz4`, `zstandard`, `Pillow`) and a host C compiler (`clang` or `gcc` with ASan/UBSan/TSan support).

### Environment Setup

```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITPPC="$DEVKITPRO/devkitPPC"
export WUT_ROOT="$DEVKITPRO/wut"

# Paths to your legally dumped ACNH v1.0.0 files and Wii U OTP
export MAIN_NSO="/path/to/acnh_v100/exefs/main"
export SDK_NSO="/path/to/acnh_v100/exefs/sdk"
export ROMFS_DIR="/path/to/acnh_v100/romfs"
export CAFEGLSL_BIN="/path/to/glslcompiler"
export WIIU_OTP="/path/to/otp.bin"
```

### 1. Build Runtime & Run Automated Verification Gates

```bash
# Build build/acnh.rpx, build/acnh_rt.rpl, and build/acnh_rt.def
make -j$(nproc) all

# Tier-0: 10 binary contracts, HLE registry audit, 14-language memory budget,
#         100% vtable coverage (95,232/95,232), and WRFX v2 completeness
make verify-tier0

# Tier-1: Host & Unicorn 0-ULP differential tests, 14-language heap replay,
#         Shadow HLE Oracle, and SMP TSan + ASan/UBSan suite
make verify-tier1

# Standalone SMP sanitizer suite (TSan + ASan/UBSan) & Hardware-Twin static audit
python3 tools/run_smp_san_suite.py
python3 tools/wiiu_hardware_twin.py audit-binary --strict
```

### 2. Recompile Game RPLs, Translate Shaders & Repack RomFS

```bash
# Lift Switch v1.0.0 main & sdk NSOs and pack into Cafe OS RPL modules
python3 tools/recomp/gen.py main "$MAIN_NSO" auto build/gen_turbo/main --rpl-split 9 --hot-rpl
python3 tools/recomp/gen.py sdk  "$SDK_NSO"  auto build/gen_turbo/sdk  --hle tools/recomp/hle_symbols_wiiu.txt

# Compile hot_0, main_0..8, and sdk_0 into build/rpls/ and strip dead R_PPC_NONE relocations
python3 tools/recomp/rpl_pack.py --part hot_0 --rpl-name acnh_hot_0 \
  --src-dir build/gen_turbo/main/hot_0 --out-dir build/obj_turbo/hot_0 \
  --rpl-out build/rpls/acnh_hot_0.rpl --include runtime/include \
  --rt-import-def build/acnh_rt.def -j $(nproc)
python3 tools/recomp/strip_rpl_none_relocs.py build/rpls/

# Translate Maxwell shaders -> GLSL -> Latte R600 and audit (expect 7,459 pairs, 0 errors)
python3 tools/shaders/maxwell_to_latte.py --romfs "$ROMFS_DIR" --compiler "$CAFEGLSL_BIN" --extra-bnsh-scope all --out build/shaders
python3 tools/shaders/r600_audit.py build/shaders/wiiu_shaders.pak

# Transcode textures (ASTC/BC7 -> BC1-BC5), bake 582 .bars to IMA-ADPCM, and pack WRFX v2
cc -O2 tools/assets/texdecode_cli.c -o tools/assets/texdecode_cli
python3 tools/assets/convert_romfs.py "$ROMFS_DIR" build/romfs_wiiu
python3 tools/assets/repack_fast_romfs.py build/romfs_wiiu build/romfs_pak
```

### 3. Stage Title, Run Cemu E2E Certification & Pack Retail WUP

```bash
# Stage all 13 Cafe OS modules, shaders, RomFS, and XML metadata into build/title/
python3 tools/packaging/stage_title.py --exefs "$(dirname "$MAIN_NSO")" --romfs build/romfs_pak --shaders build/shaders

# Run automated Cemu 2.6 retail-844M fragmentation & invariant certification
python3 tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/cemu_cert \
  --retail-844m-frag --real-wiiu-policy \
  --assert-invariants --fail-on-oom

# Package & cryptographically verify encrypted WUP installer (AES-CBC + TMD + H0-H3 + FST)
python3 tools/packaging/pack_console.py \
  --title build/title \
  --otp "$WIIU_OTP" \
  --out build/ACNH_WiiU_WUP
```

See [`docs/TOOLS_AND_WORKFLOW.md`](docs/TOOLS_AND_WORKFLOW.md) for full RPL loops, 5-star save generation (`create_5star_save.py`), `check_save_integrity.py`, `--wiiu-timing-twin` profiling, and `F_NOCACHE` SD card deployment instructions.

---

## 5. Legal & Clean-Room Notice

This project is an independent reverse-engineering, static-recompilation, and systems-architecture research effort. It is not affiliated with, endorsed by, or sponsored by Nintendo Co., Ltd.

- This repository contains **zero** copyrighted Nintendo ROMs, ExeFS/RomFS game assets, shaders, audio, textures, save files, decryption keys, or compiled game binaries.
- Building or running the recompiled title requires a **legally obtained** dump of *Animal Crossing: New Horizons* (Nintendo Switch v1.0.0) from hardware you own, plus your own Wii U console `otp.bin` when packaging encrypted WUP installers.
- Runtime configuration overrides (such as optional `/vol/external01/acnh_mem.cfg` rollback flags) and clean-room HLE implementations operate strictly on user-supplied game data at build and run time.

---

## Parhelio Links & Support

- **Website:** [parhelio.ru](https://parhelio.ru) (RU/CIS) · [global.parhelio.ru](https://global.parhelio.ru) (Global)
- **Gameplay Video:** [YouTube — Animal Crossing: New Horizons Wii U port](https://www.youtube.com/watch?v=qVywyFRl4sI)
- **Documentation:** [Animal Crossing: New Horizons on Wii U (RU)](https://parhelio.ru/docs/games/animal-crossing/) · [EN](https://parhelio.ru/docs/en/games/animal-crossing/)
- **Companion Toolkit & Sister Port:** [`switch-wiiu-recomp`](https://github.com/Nikita56792/switch-wiiu-recomp) · [`totk-wiiu-recomp`](https://github.com/Nikita56792/totk-wiiu-recomp) (WIP)
- **Parhelio Launcher (All-in-One BYOA):** [parhelio.ru/#launcher](https://parhelio.ru/#launcher) · [GitHub](https://github.com/Nikita56792/parhelio-launcher)
- **Standalone ACNH Wii U Builder (GUI & CLI):** [Nikita56792/parhelio-builders](https://github.com/Nikita56792/parhelio-builders)
- **Support / Donate:** [Boosty](https://boosty.to/parhelios/donate) · [ЮMoney](https://yoomoney.ru/to/4100119696403242)
- **Contact:** [help@parhelio.ru](mailto:help@parhelio.ru)

Independent project, not affiliated with Nintendo or original rights holders.

---

## License

Released under the **GNU General Public License v3.0** — see [LICENSE](LICENSE).

This software is provided **"AS IS"**, without warranty of any kind, express or implied. The entire risk as to the quality, performance, and use of the software is with you (see Sections 15–16 of [LICENSE](LICENSE)).
