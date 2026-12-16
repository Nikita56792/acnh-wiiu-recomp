# Hardware Benchmarks, Predictive Modeling & Verification (Wave W.10.2-safe)

This document reports measured retail Nintendo Wii U performance, static binary and barrier budgets, the calibrated Wii U Hardware-Twin predictive model, memory and asset footprints, and the full automated verification matrix for **Wave W.10.2-safe** (`acnh-wiiu-recomp`).

**Target Hardware Baseline**
- **CPU:** IBM Espresso 3-core PowerPC 750CL (Big-Endian) @ 1.243 GHz (`32 KiB` L1I / `32 KiB` L1D per core; `2 MiB` L2 on Core 1; `512 KiB` L2 on Core 0 and Core 2)
- **GPU:** AMD Latte R600/R700 @ 550 MHz (`320` ALU, `16` TMU, `32 MiB` MEM1 eDRAM)
- **Memory:** `1 GiB` retail MEM2 DDR3 (`12.8 GB/s`; ~`855 MiB` usable on retail / ~`844 MiB` under Aroma; `842 MiB` pre-arena floor) + `~29.7 MiB` (`30,260 KiB`) dynamic Foreground Bucket (`MEM_BASE_HEAP_FG`)
- **Title Target:** *Animal Crossing: New Horizons* v1.0.0 (`30 FPS` fixed-tick engine, `60 Hz` hardware flip with `30 FPS` soft pacer, dynamic `768×768` 30 Hz directional shadows enabled)

---

## 1. Real Retail Nintendo Wii U Hardware Measurements

All console metrics below come directly from SD diagnostic logs captured on a physical retail Nintendo Wii U (`acnh_wiiu.log`), reported without inflation or synthetic scaling.

### 1.1. Cross-Wave Retail Console Progression

| Retail Wii U Metric / Scene | Wave W.6 | Wave W.7 | Wave W.8.2 | **Wave W.9 (37-min Stable Baseline)** | **Wave W.10 (Experimental)** |
|---|---:|---:|---:|---:|---:|
| **`MainField` Outdoor (`draws >= 650`)** | `14.55 FPS` (`61.91 ms` C1) | `14.20 FPS` (`65.49 ms` C1) | `18.18–18.80 FPS` (`47.39 ms` C1) | **`18.70 FPS`** avg (`n=161`, `45.98 ms` C1) / **Seg 1 `20.55 FPS`** | **`22.03 FPS`** avg / **`22.55 FPS`** med (`39.70 ms` C1) |
| **`Indoor` / Tent** | `20.40–20.50 FPS` | — | `21.20–22.20 FPS` (`42.65 ms` C1) | **`21.75 FPS`** (`n=88`, `43.40 ms` C1) | **`26.29 FPS`** (`DRS 96.9%`, FXAA ON) |
| **`cTitle` (3D Title Screen)** | `18.65 FPS` | `15.90 FPS` | `20.50–22.50 FPS` (`37.65 ms` C1) | **`20.75–21.10 FPS`** (`21.10` steady) | — |
| **Free `MEM2` (median) / `ORANGE`** | — | — | `8 MiB` (`39 ORANGE`) | **`23 MiB` (`0 ORANGE`)** | `0 ORANGE`, `fb-tex = 0` |
| **Nook Miles (`cSonkatsuResultMain`)** | — | — | `5.82 s` (crash) | **`3.67 s`** (`7/7`, `0` crashes) | **`2.78 s`** (`-24.3%` vs W.9) |
| **Core 1 Save Stall / Verified Commits** | — | — | — | **`0.33–0.43 s`** (**`15/15`** verified on HW) | — |
| **Session Stability** | `0 FATAL` | `0 FATAL` (regressed FPS) | 1 Nook Miles DSI at `+760.8 s` | **`37 min` continuous, `0` crashes** | `UILoadC0` DSI on `cMyDesignEdit` exit + building-entry stall |

> **Why Wave W.7 regressed on retail hardware:** Capping `acnh_hot_0.rpl` via `--hot-max-fns 550` evicted `3,136` hot functions into cold `-Os` modules (`acnh_main_0..8.rpl`), adding `+6.1..+7.9 ms/frame` of Espresso L1I/L2 miss traffic largely invisible under Cemu JIT. Restoring `acnh_hot_0.rpl` to `3,230` functions in W.8.2 recovered `+4.60 FPS` on `MainField` and `+6.60 FPS` on `cTitle`, and cut cold boot to `cTitle` by `-32.84 s` (`114.88 s -> 82.04 s`).

### 1.2. Wave W.9: 37-Minute Zero-Crash Retail Baseline

The Wave W.9 retail console run (`real_wiiu_wave_w9_test1`) established the verified stability baseline across 37 minutes of active island gameplay, tent interiors, dialogue, Nook Miles, and saves:

- **Outdoor `MainField` (`draws >= 650`, `n = 161`):** `18.70 FPS` overall average (`c1_active_ms = 45.98 ms`, `c1_wall = 53.6 ms`, broken down into `amc = 23.5 ms`, `oth_act = 7.7 ms`, `mdl = 7.1 ms`, `rdr = 7.0 ms`, `kwait = 6.2 ms`, `gpu = 22.8 ms`). Segment 1 startup averaged **`20.55 FPS`** (`+0.75 FPS` over W.8.2's `19.80 FPS`), and W.8.2's Segment 2 degradation disappeared (Segment 3 held `19.05 FPS` at `c1_active = 44.83 ms`).
- **Indoor / Tent (`n = 88`):** **`21.75 FPS`** (`c1_active_ms = 43.40 ms`), `24 MiB` free MEM2, `0` RT OOM, `0` `fb-tex`.
- **Title Screen (`cTitle`):** **`20.75–21.10 FPS`** (`21.10 FPS` steady state).
- **Memory & Cache Health:** **`23 MiB`** median free MEM2 (`+15 MiB` vs W.8.2) with **`0 ORANGE`** warnings (down from `39`). Offloading Raw-LE VBO/IBO caches and rebuildable guest non-RT textures into the `30,260 KiB` Foreground Bucket (`MEM_BASE_HEAP_FG`) kept `mem2 = 0 KiB` across `617/617` VBO samples and reduced VBO evictions by `-43.8%`, texture evictions by `-48.3%`, and `cmdbuf` trim time by `-37.6%`.
- **Stability & Saves:** **`0` crashes**, `7/7` Nook Miles opens (`3.67 s`, `-37%` vs W.8.2), `5/5` outdoor Flip dialogues without OOM cancellation, `0` audio `stale` frames, and `0` GamePad/Pro rumble regressions. The async Core 1 64 KiB LZ4 snapshot + Core 2 AES-128-CTR / 256 KiB DMA save pipeline (`ACNHSaveC2`) held Core 1 save stalls to **`0.33–0.43 s`** (down from `155.8 s` synchronous NAND writes in Wave T2) with **`15/15`** real-hardware FSA commits verified (`24/24` Murmur3 integrity regions PASS).

### 1.3. Wave W.10 Experimental Results & Why W.10.2-safe Rolled Back Speculative Changes

Experimental Wave W.10 achieved higher retail framerates — **`22.03–22.55 FPS`** outdoor (`c1_active = 39.70 ms`) and **`26.29 FPS`** indoor (`DRS 96.9%`) with **FXAA 3.11 Console ON**, plus `2.78 s` Nook Miles opens and `t2w max = 1` — but exposed two retail-only stability regressions:

1. **`UILoadC0` DSI Crash (`0x02ce3090`) on `cMyDesignEdit -> cMyDesignList` Exit:** Running `UILoad #0` (Core 0) and `UILoad #1` (Core 2) concurrently raced inside `eui::PaneFactory`, while elevating 18 `ldr` workers during `ui-destroy` and allowing lazy `TEX2D_TIER_XS_EXT` pools to fall back into `wiiu_mem2_alloc()` / `emergency_reclaim()` mid-draw risked shader UAF.
2. **Building-Entry Black-Screen Stalls:** Pinning `UILoad` threads off Core 1 during `LOAD` transitions slowed `UIStageHeap -> StageUI` by `2.14x`, and aggressive `ui-destroy` boost / eviction churn interacted with scene teardown.

**Wave W.10.2-safe (Option A)** deliberately chose stability over speculative throughput gains by restoring W.9's proven 37-minute zero-crash core while keeping all four isolated user-facing fixes and verified structural hardening:

| Category | Rolled Back to Proven W.9 Core | Retained in Wave W.10.2-safe |
|---|---|---|
| **RPL Code Layout** | All 11 untouched W.9 RPLs restored (removed 20 unverified W.10 `-O2` `nn::ui2d`/`eui`/`UIAppMgr`/`cPost` promotions) | `0x029d81c0` preserved in `NO_DIRECT_CALL` (verified cross-RPL `rt_call` in W.9 `acnh_main_1.rpl`) |
| **Cafe OS Scheduler** | Exact W.9 priorities & affinity (`UILoad=15@C0`, `ldr=16`, `fs=16`, `WORKER_3D_EXIT_DRAWS=42`); removed prio-14 `UILoad`, `AppJobW` join-boost, `ui-destroy` boost, `s_ui_boost_hot`, and `0x0254e020` hook | `kernel_notify_stage_loading()` on `UIStageHeap`/`Scene` transitions; `thr+0xb0` atomic lock-bit guard (`bit 0`) |
| **Memory & Eviction** | `mem2-cmdbuf` `9.0 -> 8.0 MiB`; `cmdbuf` cooldown `450f -> 150f`; `gx2_replay` XS pools `FS=32 / VS=384 / GMEM=48` (removed mid-gameplay `XS_EXT` reclaim); `RT_RECYCLE_MED_BYTES` `5 -> 4 MiB`; `MEM1_TIER2_RESERVE_BYTES` `5 -> 2 MiB`; `t22` `md_min=6 / md_3way=12` | 2-zone HEAD/TAIL split in `wiiu_mem2_movie_alloc_rt()`; `wiiu_mem2_movie_alloc` for lazy `tex2d` tiers; Cemu 2.6 NOP-`hwsync` Dekker `rA=0 lwarx/stwcx.` hardening across 6 modules (`-63 hwsync`); `t22` quarantine-nudge & `t22_mask_busy_helper_cores()` |
| **User-Facing Fixes** | None rolled back | **(1)** FXAA 3.11 Console + DRS `>= 62.5%` / Tent `87.5%` + Direct HW Scanout; **(2)** Live `cMyDesignEdit` brush strokes before saving; **(3)** Bulletin Board (`cBoard`) stylus/Swkbd fix; **(4)** HOME Menu UI canvas artifact fix |

---

## 2. Static Binary & Barrier Budgets (`acnh.elf` — Wave W.10.2-safe)

Espresso is an in-order dual-issue PowerPC 750CL core with small L1 caches (`32 KiB` I/D) and a `2 MiB` Core 1 L2 cache; redundant memory barriers, oversized hot sections, and empty RPL relocations directly degrade frame times and boot latency.

| Metric | W.10.2-safe Measured | Gate Budget / Contract | Engineering Notes |
|---|---:|---:|---|
| **`acnh.rpx` Binary Size** | `4,163,484 B` | Cafe OS Code Area `<= 152 MiB` (13 modules) | SHA-256 `629daa33a6fe754e...`; `.text.hot` packed to `1.32 MiB` (fits inside Core 1 `2 MiB` L2) |
| **`acnh.elf` `lwsync`** | **`1,851`** | Part of weighted ceiling | Down from `3,660` (pre-W.6) and `2,344` (W.7) via `cmpw; bne-; isync` acquire and lock-free `g_acnh_perf_flags` |
| **`acnh.elf` `hwsync`** | **`211`** | Part of weighted ceiling | Down from `303` (W.7) and `274` (W.9); `-63` via `noinline` `rA=0 lwarx/stwcx.` Dekker consolidation |
| **`acnh.elf` `isync`** | **`2,202`** | Part of weighted ceiling | `0` `isync` in hot AES-128-CTR / CBC-MAC loop and `ParameterObj::lerp` |
| **Weighted Barriers** | **`3,479.5`** | **`<= 3,700.0`** | Formula: `1.0 * lwsync + 2.5 * hwsync + 0.5 * isync` (down from `4,026.5` W.7 baseline) |
| **`acnh_read_tb32()`** | **`2` insns** (`mftb r3; blr`) | Exact `noinline`/`noclone` | Eliminates Cemu 2.6 single-insn `mftb` BB `SIGBUS` and `20x` `mcrf` timer skew |
| **`acnh_hot_0.rpl` Coverage** | **`3,230` fns** (`73.3%` of `4,140` ref) | `>=` threshold (`TWIN_HOT_RPL_COVERAGE`) | `0` direct HLE bypasses; `1,666` `hot0_blr_ic` cold-miss sites fixed |
| **`acnh_hot_0.rpl` `.text`** | **`3.375 MiB`** | **`<= 3.50 MiB`** | Leaves `2.236 MiB` `cos.xml` headroom across all 13 staged modules |
| **`R_PPC_NONE` Stripped (12 `.rpl`)** | **`5,648,639 / 6,138,037` (`92.03%`)** | `13/13` exact structural pass | Disk `-14.81 MiB` (`69.87 -> 54.34 MB`), `OSDynLoad_Acquire` zlib/tempSize `-64.64 MiB` (`-92.02%`), RPL load time `-31%` |
| **Binary Safety Contracts** | **`0` violations** | `10/10` Tier-0 strict | `0` `BAD_LWARX`, `0` `LWARX_ADDI_R0`, `0` `eieio`/`dcbt*`/`dcbi`, `0` `R_PPC_TLS`, `0` unintended FMA, `0` `stwux`, `handle_cpu_exception = 32 B <= 512 B`, max frame `<= 14 KiB`, `95,232/95,232` (`100.000%`) vtable coverage |

---

## 3. Wii U Hardware-Twin Predictive Model

Because desktop emulation (Cemu JIT on Apple Silicon) masks Espresso L1/L2 cache pressure, DDR3 bandwidth, MLC/SD I/O latency, and Latte GPU retirement delays, the project maintains a calibrated hardware-twin model in `tools/wiiu_hardware_twin.py`, `specs/wiiu_twin_calibration.json`, and `runtime/core/wiiu_twin.c`.

### 3.1. Calibration & Predictive Accuracy

The model translates Cemu 6-phase `[ACNH/C1]` telemetry (`amc`, `mdl`, `rdr`, `shd`, `ui`, `sub`, `oth`) and zero-barrier `[ACNH/TWIN]` runtime counters into predicted retail Wii U Core 1 active time and frame rate:

- **Phase Scaling (`specs/wiiu_twin_calibration.json`):** `k_game_base = 2.5143` for gameplay/render phases (`amc`/`mdl`/`rdr`/`shd`/`ui`/`sub`), `k_oth_base = 1.1881` (`oth` relative weight `0.473`), and `ft_overhead_ms = 5.991 ms`.
- **Hardware Penalty Terms:**
  - Hot RPL coverage drop: `cold_rpl_full_drop_ms = 6.69 ms` across `0.85 -> 0.15` hot-list coverage.
  - Weighted PPC barriers: `1.0 ms` per `1,000` weighted barriers relative to the `4,026.5` W.7 baseline (clamped `[-3.0, +6.0] ms`).
  - Dynamic runtime penalties: `cmdbuf` trims above `2/300f` (`3.5x` Espresso scale), `DCFlushRange` (`> 16 KiB/f`), `DCStoreRange` (`> 128 KiB/f`), FIFO waits, and Render SMP starvation.
- **Calibration Residuals:**
  - Initial 2-wave calibration (`W.6` + `W.7`, 6 paired points): **`RMSE = 0.805 FPS`**.
  - Updated 3-wave phase calibration (`W.6`, `W.7`, `W.8.2`, 8 paired points in `specs/wiiu_twin_calibration.json`): **`RMSE = 0.611 FPS`** (`max_abs_err = 0.99 FPS`; leave-one-wave-out W.7 -> W.8.2 error **`+0.05 FPS`**).
  - **Out-of-Sample Retail W.9 Validation (`MainField d >= 650`):** Predicted `19.00 FPS` (`46.65 ms` C1) vs. measured retail Wii U `18.70 FPS` (`45.98 ms` C1) — prediction error of **`-0.67 ms / -1.4%`**.
- **Runtime Timing-Twin (`--wiiu-timing-twin`):** Strictly Cemu-only (hardware-gated off on retail Wii U via `!g_gx2_is_real_wiiu`), simulating `16 MB/s + 1.5 ms` seek MLC/SD reads (`14.8–15.2 MB/s` measured) and `17 ms` Latte GPU retire timing while emitting zero-barrier `[ACNH/TWIN]` counters every 300 frames.

### 3.2. Ten Automated Hardware-Twin Gates

| # | Gate Name | Kind | Contract Enforced |
|---:|---|---|---|
| 1 | `TWIN_HOT_RPL_COVERAGE` | Static | `acnh_hot_0.rpl` retains required coverage of the `4,140`-function hot set (`3,230` fns in W.10.2-safe) |
| 2 | `TWIN_HOT_RPL_TEXT_BUDGET` | Static | `acnh_hot_0.rpl` uncompressed `.text <= 3.50 MiB` (`3.375 MiB` in W.10.2-safe) |
| 3 | `TWIN_BARRIER_BUDGET` | Static | `acnh.elf` weighted barriers `<= 3,700.0` (`3,479.5` in W.10.2-safe) |
| 4 | `TWIN_TB32_INLINE` | Static | `acnh_read_tb32()` compiles to exact 2-instruction `noinline` `mftb r3; blr` |
| 5 | `TWIN_C1_ACTIVE_REGRESSION` | Dynamic | Cemu Island Tour `c1_active_ms` does not regress past calibrated ceiling |
| 6 | `TWIN_RENDER_SMP_ACTIVE` | Dynamic | Core 0/2 Render SMP helper work remains active (`rnd_smp >= 1.2 ms` when `rdr >= 4.0 ms`) |
| 7 | `TWIN_ROM_TABLES_RESIDENT` | Dynamic | `g_rom.tables` stays resident without thrashing (`tbl_ev == 0` in non-movie gameplay) |
| 8 | `TWIN_CMDBUF_NO_THRASH` | Dynamic | `cmdbuf` trim rate remains bounded (`<= 2` trims / `300` frames steady state) |
| 9 | `TWIN_NO_UPLOAD_INCOMPLETE` | Dynamic | Zero incomplete GPU texture/RT uploads (`upload incomplete == 0`, `fb-tex == 0`) |
| 10 | `TWIN_NO_GAMEPLAY_OOM` | Dynamic | Zero gameplay `OOM-NULL`, `ORANGE`/`RED` memory emergencies, or `fatal-guard` triggers |

---

## 4. Memory, Loading & Asset Footprint

### 4.1. Retail MEM2 Partitioning & 14-Language Zero-Sum Heap Margins

Memory geometry is declaratively defined in `specs/memory_budget.toml` and verified for zero drift by `tools/gen_memory_budget.py --verify`. On retail Wii U (`~855 MiB` / Aroma `~844 MiB`), `84 MiB` ideal (`82 MiB` min) is reserved outside the `760 MiB` 32-bit guest arena (`50 MiB` prefix + `2 MiB` vpool + `708 MiB` heap = `8 MiB` root reserves + **`700.00 MiB`** Top-6 `sead` partitions; `778.00 MiB` in Cemu), supplemented by the **`30,260 KiB` (`~29.7 MiB`)** Foreground Bucket (`MEM_BASE_HEAP_FG`).

| `sead` Partition | Retail (`700.00 MiB`) | Cemu (`778.00 MiB`) | Key Invariant |
|---|---:|---:|---|
| `cSys` | `83.50 MiB` | `117.00 MiB` | `-11.00 MiB` via GPU VPool redirect (`ParamMgr_Clear` `1,536 KiB` intact) |
| `cGfx` | `34.50 MiB` | `101.75 MiB` | `-25.50 MiB` via `DynTex pool0` GPU VPool redirect + `pool1` (`6 MiB`) |
| `cRes` | `95.00 MiB` | `68.00 MiB` | `Model/UnitIcon*` enabled; `CharactorAnimation` tail arena (`12.00 MiB`); `k_cw_xlink_reserve = 3 MiB` |
| `cSnd` | `34.25 MiB` | `31.25 MiB` | Enforced `_Static_assert`: `cSnd - ForXLinkAsset >= 4.00 MiB` (`2,707 KiB` free in `SoundResource`) |
| `cScene` | `120.75 MiB` | `122.00 MiB` | Fits `624+` placed items, `21` buildings, and `10` awake daytime villagers |
| `cOthers` | `332.00 MiB` | `338.00 MiB` | `UIStageHeap` (`14.50 MiB`), `SaveHeap` (`55.50 MiB`), plus zero-sum `ResUnitMgr + MsgHeap = 49.75 MiB` |

**14-Language Zero-Sum Retail Invariant (`verify_romfs_completeness.py`):** Across all 14 official ACNH v1.0.0 locales, `ResUnitMgr(L) + MsgHeap(L)` is locked at exactly **`49.75 MiB` (`50,944 KiB`)** while `MsgHeapTextRes(L) = 13,696 KiB + msg_extra(L)`:

| Language Tier | Locales (`14/14` Verified) | `msg_extra` | `MsgHeapTextRes` | `MsgHeap` | `ResUnitMgr` |
|---|---|---:|---:|---:|---:|
| **Tier 0** | `JPja`, `USen`, `EUen`, `EUru`, `KRko`, `CNzh`, `TWzh` | `+0 KiB` | `13,696 KiB` | `15.50 MiB` | `34.25 MiB` |
| **Tier 1** | `EUes`, `USes`, `EUit`, `EUnl` | `+768 KiB` | `14,464 KiB` | `16.25 MiB` | `33.50 MiB` |
| **Tier 2** | `EUfr`, `USfr`, `EUde` | `+1,536 KiB` | `15,232 KiB` | `17.00 MiB` | `32.75 MiB` |

`verify_romfs_completeness.py` confirms positive `MsgHeapTextRes` headroom for all 14 regions (**`622.9 KiB` minimum on `USen`** up to **`5,621.3 KiB` maximum on `CNzh`**), alongside `136/136` on-demand `Model/FldOut*_pbc.Nin_NX_NVN.zs` entries (`53,396 B <= 55,296 B`, 16x `54 KiB` cache slots).

### 4.2. Asset, RomFS & Shader Packaging Footprint

| Asset Subsystem | Before / Unpacked | Packaged (W.10.2-safe) | Savings / Verification |
|---|---:|---:|---|
| **RomFS WRFX v2 (`romfs_0..2.pak`)** | `6,563.5 MiB` virtual (`3,511.8 MiB` pre-V packed) | **`3,352.8 MiB`** (`3` `.pak`, `66,793` files, `237` dirs) | **`-3,210.7 MiB`** vs virtual (`-159.0 MiB` vs pre-V); 64B-aligned; Tier 0 (`3,888` boot files, `274.8 MiB`) + Tier 1 (`7,602` title/island files, `690.4 MiB`) clustered at byte 0 of `romfs_0.pak`; `1 MiB` direct FSA DMA; `66,211/66,211` non-BARS files bit-identical |
| **Audio Banks (`582/582` `.bars`)** | `282.46 MiB` raw | **`121.99 MiB`** (offline IMA-ADPCM) | **`-160.47 MiB`** via verbatim `bars_compress_ima_adpcm()`; `wiiu_bars_ima.bin` reduced to `32 B` `BIMA v1` stub (`count=0`, `0 ms` startup, `0` `10 MiB` MEM2 decode spikes) |
| **Offline R600 Shaders (`wiiu_shaders.pak`)** | Maxwell bytecode (`BNSH` + 10 `BAHS` v9 `.sharcb`) | **`120.65 MiB`** (`126,515,072 B`, **`7,459` pairs**) + `276.4 KiB` (`5,106` CB1 sidecar) | Streaming `<= 64 KiB` loader (`-1.28 MiB` startup MEM2); `r600_audit.py`: **`0` errors** across all `7,459` pairs (`0` unsafe vfetch, `0` r123 collisions, `0` TEX RAW hazards, `0` GPR violations) + `FXAA 3.11 Console` (`ps_gprs=9`, `0` errors) |
| **12 Stripped `.rpl` Modules** | `69.87 MB` disk / `73.66 MB` zlib `tempSize` | **`54.34 MB`** disk / **`5.88 MB`** `tempSize` | **`-14.81 MiB`** disk, **`-64.64 MiB` (`-92.02%`)** `OSDynLoad_Acquire` decompression |
| **Complete WUP Package** | — | **`3,626.9 MiB`** (`32` files, `22 .app`) | Full `AES-CBC + TMD + H0–H3 + FST` crypto verification PASS |

---

## 5. Verification Matrix — Wave W.10.2-safe

Every check below passed on the staged **Wave W.10.2-safe** build (`acnh.rpx` `4,163,484 B`, SHA-256 `629daa33a6fe754e...`):

| Tier | Verification Tool / Suite | Status | Verified Result |
|---|---|---|---|
| **Tier-0** | `tools/verify_binary_contracts.py` | **PASS (`10/10`)** | `0` `BAD_LWARX`, `0` `LWARX_ADDI_R0`, `0` `FORBIDDEN`, `0` `R_PPC_TLS`, `0` unintended FMA, `PROD_PROF_OFF`, `0` `stwux`, `handle_cpu_exception = 32 B <= 512 B`, max frame `<= 14 KiB`, `0` strong `U`, `11/11` W.9 RPLs restored, `strip_rpl_none_relocs` **`13/13` PASS**, `SOURCE_FRESHNESS` OK |
| **Tier-0** | `tools/oracle/audit_registry.py` | **PASS** | **`0`** unguarded direct HLE bypasses; `0x029d81c0` preserved in `NO_DIRECT_CALL` (cross-RPL `rt_call` in W.9 `acnh_main_1.rpl`); `0x0254e020` hook cleanly removed |
| **Tier-0** | `tools/verify_vtable_coverage.py` | **PASS** | **`76,042 / 76,042`** C++ vtables and **`95,232 / 95,232` (`100.000%`)** `.text` pointers verified across all staged RPLs |
| **Tier-0** | `tools/gen_memory_budget.py --verify` | **PASS** | All algebraic invariants across 14 locales (`700.00 MiB` retail / `778.00 MiB` Cemu), **`0` drift** vs. `rt.h` / `main_wiiu.c` / `loader.c` |
| **Tier-0** | `tools/verify_romfs_completeness.py` | **PASS** | WRFX v2 (`66,793` files, `237` dirs, `3` `.pak`, `6,563.5 MiB` virtual), **`8/8`** skip-policy rules, **`6/6`** provider hooks, **`136/136`** `FldOut*_pbc`, **`14/14`** locale `MsgHeapTextRes` margins |
| **Hardware-Twin** | `tools/wiiu_hardware_twin.py audit-binary --strict` | **PASS (`4/4`)** | `acnh_hot_0.rpl` `3,230 fns / 3.375 MiB <= 3.50 MiB`; barriers `lwsync=1,851`, `hwsync=211`, `isync=2,202`, `weighted=3,479.5 <= 3,700.0`; `acnh_read_tb32 = 2 insns` |
| **Sanitizers** | `tools/run_smp_san_suite.py` + `test_t22_render_smp` | **PASS (`10/10` + `6/6`)** | Zero data races or memory errors under ThreadSanitizer and AddressSanitizer + UBSan across all SMP / Dekker / `t22` quarantine suites |
| **Tier-1 Host** | Targeted W.10.2-safe Unit Suites | **PASS (`100%`)** | `test_touch_screen_hid` **`10/10`**, `test_gx2_drs_cas` **`10/10`**, `test_cmdbuf_trim_storm` **`13/13`** (W.9 `8.0M`/`150f`), `test_gx2_replay_wavej` **`9/9`** (W.9 `FS=32/VS=384/GMEM=48`), `test_tex2d_pool` **`9/9`** |
| **E2E Cemu** | Island Tour Certification (`wave_w10_2_safe_island_tour_cert`) | **PASS** | `phase = DONE`; **`0`** fatal / OOM / `fb-tex` / `ORANGE` / `t22-smp` / `t2w` / audio `stale`; **`24/24` Murmur3** save integrity regions **PASS**; visual gates **PASS** |
| **Packaging** | `tools/packaging/pack_console.py` (WUP Crypto Verify) | **PASS** | **CRYPTO-VERIFIED PASS** (`AES-CBC + TMD + H0–H3 + FST`), **`32` files**, **`3,626.9 MiB`** |
