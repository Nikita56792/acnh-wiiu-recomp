# Animal Crossing: New Horizons (v1.0.0) — Wii U Port Architecture

> **Reusable Engine Documentation:** This document covers the game-specific architecture of **acnh-wiiu-recomp** (*Animal Crossing: New Horizons* v1.0.0, TitleID `01006F8002326000` → Wii U `0005000021AC0001` / `WUP-P-ACNH`). For the title-agnostic AArch64-to-PowerPC static lifter, generic HOS/Cafe OS runtime primitives, and reusable Maxwell-to-Latte shader translation toolchain, see the companion **[`switch-wiiu-recomp`](../../switch-wiiu-recomp/README.md)** repository (`docs/ARCHITECTURE.md`).

**Target Hardware:** Nintendo Wii U — IBM Espresso PowerPC 750CL (3 Big-Endian cores @ 1.243 GHz; Core 1 L2 = `2 MiB`, Core 0 & Core 2 L2 = `512 KiB`), AMD Latte R600/R700 GPU @ 550 MHz (320 ALUs / 16 TMUs), `32 MiB` MEM1 eDRAM, `1,024 MiB` MEM2 DDR3 (~`855 MiB` retail / ~`844 MiB` Aroma pre-arena available; enforced minimum floor `842 MiB`).  
**Baseline Release:** Wave W.10.2-safe (W.9 Rock-Solid Core + 4 Isolated User Fixes).

---

## 1. System Overview & End-to-End Pipeline

`acnh-wiiu-recomp` is a **native static recompilation** of *Animal Crossing: New Horizons* v1.0.0 from Nintendo Switch AArch64 (Little-Endian, NVN) directly into native Wii U PowerPC32 (Big-Endian, Cafe OS / Latte GX2) machine code, paired with a bit-exact (0-ULP) C High-Level Emulation (HLE) runtime and offline-repacked shader and RomFS assets.

```mermaid
flowchart LR
    A["Switch NSO Binaries\n(main + sdk, AArch64 LE)"] --> B["Static Lifter\n(tools/recomp/lifter.py, gen.py)"]
    B --> C["devkitPPC (PPC 750CL BE)\nFat LTO + 3-Tier L2 CFLAGS"]
    C --> D["acnh.rpx (.text.hot 1.32 MiB)\n+ acnh_rt.rpl (Bridge)"]
    C --> E["10 Main RPLs (hot_0 + main_0..8)\n+ Reachable acnh_sdk_0.rpl"]
    D --> F["strip_rpl_none_relocs\n(-92.03% R_PPC_NONE)"]
    E --> F
    F --> G["Cafe OS Title Layout\n13 Modules (~151 MiB Code Area)"]
    H["Switch Shaders\n(BNSH + 10 BAHS v9)"] --> I["Offline R600 Translator\n(maxwell_to_latte.py)"] --> J["wiiu_shaders.pak (7,459 pairs)\n+ wiiu_shader_cb1.bin (5,106)"]
    K["Switch RomFS\n(.bars + game data)"] --> L["Offline Asset Pipeline\n(bars_ima_baker + repack_fast_romfs)"] --> M["WRFX v2 (66,793 files)\n3 .pak + 582/582 IMA-ADPCM"]
    J --> G
    M --> G
```

### 1.1. Cafe OS Module Layout & Code Area Budget

All compiled code is staged into **13 Cafe OS modules** (`build/title/code/`), fitting within a **`151 MiB`** Cafe OS code area (`149.56 MiB` raw / `150.50 MiB` 64 KiB-aligned, configured as `cos.xml max_codesize = 0x09800000` / `152 MiB`, down from `164 MiB`):

| Module(s) | Count | Role & Key Metrics |
|---|---:|---|
| `acnh.rpx` | 1 | Main Cafe OS executable hosting the core runtime, NVN→GX2 backend, SMP schedulers, and 82 HLE C units. Hot working set `.text.hot` compressed to **`1.32 MiB`** to stay resident in Core 1's `2 MiB` L2 cache. |
| `acnh_rt.rpl` | 1 | Shared runtime bridge exported via `acnh_rt.def`, providing ABI-stable entry points for all recompiled game RPLs. |
| `acnh_hot_0.rpl` | 1 | Hot-path lifted code extracted from `main` NSO (`3,230` functions, `3.375 MiB` `.text`), rebuilt with `0` unguarded HLE bypasses. |
| `acnh_main_0.rpl`–`acnh_main_8.rpl` | 9 | Strictly disjoint static partitions of the remaining `main` NSO (`149,716` total unique functions across `hot_0` + `main_0..8` — 10 `main`-NSO RPLs). |
| `acnh_sdk_0.rpl` | 1 | Reachable-only static recompilation of the Nintendo Switch `sdk` NSO (`--only-addrs`), minimizing MEM2 code footprint. |

### 1.2. Compilation Tiers, HLE Coverage & Relocation Stripping

- **3-Tier Espresso L2 Optimization (`Makefile`):** Compiled with `devkitPPC` (`powerpc-eabi-gcc -mcpu=750 -meabi -mhard-float -mpowerpc-gfxopt -Wa,-m750cl -ffp-contract=off -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-jump-tables` + fat LTO `-flto=auto -ffat-lto-objects`, linked with `-fdisable-ipa-icf`):
  - **`HOT_CFLAGS` (`-O3`, 39 TUs):** `simd_ops`, `cpu_atomics`, `dispatch` (2-stage stackless 64-bit Bloom filter + `CPU_HAS_INLINE_DCACHE`), `audio_wiiu`, `cmdbuf`, `gx2_replay`, `gx2_device`, `libc_hle`, `nn_os_hot_hle`, and hot MainField HLE tiers (`_savegpr`/`_restgpr` tail-call overhead reduced by `-97.3%`).
  - **`O2_CFLAGS` (`-O2`, 6 TUs):** `kernel`, `wiiu_platform`, `tegra`, `gx2_textures`, `acnh_perf_hooks`, `setjmp_hle`.
  - **`COLD_CFLAGS` (`-Os`, 38 TUs) + `NO_HOT_SECTION_RPX_OBJS` (`-DACNH_NO_HOT_SECTION=1`):** Cold startup, I/O, NFC, movie, shader loading, and Core 0 replay units are placed outside `.text.hot` so Core 1's `1.32 MiB` hot code section avoids L2 thrashing.
- **Bit-Exact (0-ULP) Native C HLE & SIMD:** **82 C files** in `runtime/hle/` implement `2,385` `hle_override` hooks across **`2,278` unique guest PCs** (`2,221` in `main`, `57` in `sdk`), plus `9` `rt_register_hook`, `246` `hle_register`, `29` `k_math_syms`, and `2,343` `NO_DIRECT_CALL` guards (`0` unguarded direct HLE bypasses). Vector math and audio hot paths leverage **5,655 Espresso Paired-Singles SIMD instructions**.
- **100% Vtable & Code-Pointer Coverage:** Verified statically across every staged RPL — **`76,042 / 76,042`** C++ vtables and **`95,232 / 95,232` (`100.000%`)** `.text` code pointers resolve to valid recompiled targets or HLE bridges.
- **RPL Relocation Stripping (`tools/recomp/strip_rpl_none_relocs.py`):** Removes **`5,648,639`** empty `R_PPC_NONE` relocations (**`-92.03%`** of all RPL relocations) across all staged modules (`13/13` verified), cutting **`14.81 MiB`** from disk image size and eliminating **`64.64 MiB`** of zlib decompression overhead at boot.
- **Atomic Barrier Discipline:** Load-acquire paths use `cmpw; bne-; isync` instead of heavy `lwsync`, and critical Dekker synchronization points across `t12`, `t19`, `t22`, `audio_wiiu`, `gx2_device`, and `cmdbuf` use `noinline` `rA==0` `lwarx`/`stwcx.` sequences — simultaneously closing Cemu 2.6's NOP-`hwsync` JIT bug and keeping `acnh.elf` barrier totals at **`lwsync=1,851`**, **`hwsync=211`**, **`isync=2,202`** (`weighted = 3,479.5 <= 3,700`).

*(See `switch-wiiu-recomp` for the generic AArch64 instruction lifter, Paired-Singles lowering passes, and RPL packager design.)*

---

## 2. 3-Core Espresso SMP Execution Model

Because Cafe OS schedules threads with **strict preemptive fixed priorities** (lower numeric value = higher priority, no dynamic priority aging across cores), thread affinity and priority ordering are engineered as a strict non-starving ladder tailored to Espresso's asymmetric L2 cache topology.

### 2.1. Core Topology & W.9 Cafe OS Fixed-Priority Ladder

| Espresso Core | L2 Cache | Primary Role | Thread & W.9 Priority Ladder (Highest → Lowest) |
|---|---:|---|---|
| **Core 0** (`WIIU_CORE_AUX`) | `512 KiB` | Latte GX2 command ownership, UI loading, render & actor helpers | `10` `AcnhGx2Owner` (GX2 PM4 ring + async FIFO + `s_desc_ring` + Foreground release/acquire)<br>`13` `AcnhCondTimer` / `AcnhMsC0`<br>`15` `AcnhRndSmp0` / `UILoadC0` (pinned to Core 0 in W.9) / `UIJob1`<br>`16` `SeadWorker1` (early-bails when GX2 is busy) / `ActorCalcSub1` / `AsysParSub1` / `ldr` / `fs`<br>`17` `AppJobC0` (pinned off Core 1)<br>`18` `AcnhAudBgC0` (background audio/XLink, yields to GX2)<br>`—` `Gx2ComputeAux`<br>`29` `AcnhLogWriter` |
| **Core 1** (`WIIU_CORE_MAIN`) | **`2 MiB`** | Main game loop (`acnh.rpx` `.text.hot` = `1.32 MiB`) & ProcUI host | `12` `main()` ProcUI host (strictly above `AcnhMain` so `ProcUIProcessMessages(TRUE)` never starves; boosts to `10` on HOME release/exit)<br>`14` `AcnhMain` (Switch core 0: `App::GameFramework::procFrame_`, `ActorMgr`, `MainScene`, `eui`, Layer3D recording) |
| **Core 2** (`WIIU_CORE_IO`) | `512 KiB` | Real-time audio, `MainScene` & render SMP, rumble, async saves | `8` `ACNHAudrenC2` (audio DSP renderer)<br>`9` `ACNHAudoutC2` (AX output)<br>`12` `aal` (audio abstraction layer)<br>`13` `AcnhPresent` / `AcnhMsC2` (`MainScene` offload)<br>`14` `AcnhRndSmp1` / `AcnhRndSmp2` (Core 2 render SMP worker & `DepthShadow`)<br>`15` `ActorCalcSub0` / `SeadWorkerC2` / `UIJobC2` / `AcnhAudBgC2`<br>`16` `AsysParSub2` / `ldr` / `fs`<br>`17` `AppJobC2` / `Doubutsugo`<br>`20` `Lp::Sys::VibrationThread`<br>`—` `ACNHVsync`<br>`22` `ACNHSaveC2` (async save writer; boosts to `10` on flush/shutdown) |

**Dynamic `LOAD`-Mode Affinity Switching:** While rendering 3D gameplay (`draws > WORKER_3D_EXIT_DRAWS = 42`), background loaders stay off Core 1 to protect its `2 MiB` L2 cache. On stage/scene transitions (`kernel_notify_stage_loading()` on `UIStageHeap`/`Scene` create & destroy), loader and `UILoad` affinities open to all 3 cores (`0x7`) within ~2 frames (`+0.06 s`), accelerating area transitions.

### 2.2. Multi-Core Workload Parallelization

- **ActorMultiCalc SMP (`ActorMultiCalc::calc`, `runtime/hle/game_hot_hle_t12_sys.c`):**
  - Phases 0, 2, and 3 execute across all 3 cores using priority-group pre-scanning, spin-first generation barriers, and 1-shot worker wakeups (reducing wakeups per frame from 6 to 2).
  - Phase 1 classifies actors into parallel-safe buckets (`heavy` with cached metadata `p1_hcache`, `wave1a` non-insect static actors, `light`), deferred managers (`FieldObjMgr`, `FieldObjSubMgr`, `PlantMgr`, `PlayerCamVisMgr`, `Spawner`, `FtrActor`), and a strict Core 1 serial queue. A dedicated mutex (`g_t12_npc_p1_ai_mtx`) serializes `NpcAct::calcPhase1` AI navmesh queries so 8–10 active villagers cannot race on the global navmesh singleton.
  - Independent `MainScene` steps and deferred `SoundUpdate`/`Doubutsugo` work are offloaded to Core 2 (`AcnhMsC2`) and joined before draw submission.
- **Render SMP (`ModelScene`, `Layer3D`, `DepthShadow` — `runtime/hle/game_hot_hle_t22_render_smp.c`):**
  - `gsys::ModelScene::calc` expands all 3 draw queues (`Large`/`Middle`/`Small`) across `core_mask = 0x7` with isolated per-core `DisplayListPool` arenas and deterministic sorting by unique `dl+0x25c` keys.
  - `agl::lyr::RenderDisplay::drawRenderSteps` partitions `gsys::Layer3D` around stateful `applyRenderBuffer` barriers, fanning out contiguous stateless batches across available cores into **flat depth-1 sub-DisplayLists** (`<= 6` sub-DLs, avoiding depth-2 nested `CMD_CALL` so DRS and `shadow_peek` remain intact) with strictly monotonic `sort_key` values.
  - Fine-grained `ModelScene::draw` uses empirically calibrated splits (`24%` Core 1 / `38%` Core 2 / `38%` Core 0 for 3-way, `40%` / `60%` for 2-way; `md_min = 6`, `md_3way = 12`).
  - Coarse parallel **`DepthShadow`** (`agl::DepthShadow::draw`, ~100–160 shadow draws) dispatches as a single unit onto Core 2 into a dedicated flat DisplayList (`cur_key + 1`) while Core 1 immediately records lighting, sky, water, and opaque geometry (`cur_key + 2`), joining before PostFX submission.
  - Safety guards enforce a `100 ms` helper timeout with quarantine and self-healing Dekker `done_cv` nudging, `t22_mask_busy_helper_cores()` across all routing paths, `t22_gx2_busy()` Core 0 awareness, and zero contention with `ACNHAudrenC2` (`t22_audren_active()`).

### 2.3. Fixed 30 Hz Game Step & 60 Hz Hardware Flip Soft Pacer

ACNH requests NVN `swap_interval = 2` (30 FPS / `33.33 ms`). In `gx2_device.c`, Latte always runs with **`GX2SetSwapInterval(1u)`** (60 Hz hardware flip every `16.67 ms`) governed by a phase-locked **30 FPS software pacer** (`pace_next_deadline_ns()`, `lead_margin_ns = 12 ms`):
- Frames finishing within `33.33 ms` pace cleanly at `30.0 FPS` without speeding up 2D UI.
- Heavy frames slightly exceeding `33.33 ms` (e.g., `36–46 ms`) present on the next VBlank at `50.0 ms` (`20 FPS`) instead of dropping straight to `66.67 ms` (`15 FPS`).
- Global `dt_scale` and catch-up double-ticks are intentionally disabled: ACNH relies on fixed 30 Hz integer counters (`EventFlow`, actor state machines), frame-unit `dt = 1.0f` in `ASController`, and `1/30 s` `PhiveCloth` solvers. Any temporal reduction uses strictly local, bounded conserved-`dt` on isolated non-player subsystems.

---

## 3. Memory Architecture

All guest and native memory partitions are defined declaratively in [`specs/memory_budget.toml`](../specs/memory_budget.toml), compiled into `runtime/include/generated/memory_budget_gen.h`, and statically verified for zero drift against `rt.h`, `main_wiiu.c`, and `loader.c` via `tools/gen_memory_budget.py --verify`.

### 3.1. Hardware Pools & Guest 32-Bit Arena

| Memory Domain | Retail Wii U (`855M` / Aroma `844M`) | Cemu 2.6 (`--retail-844m-frag` optional) |
|---|---:|---:|
| Pre-arena available MEM2 DDR3 | `~855 MiB` stock / `~844 MiB` Aroma (`floor = 842 MiB`) | `> 1,024 MiB` |
| Native MEM2 reserve (outside guest arena) | `84 MiB` ideal / `82 MiB` min | `100 MiB` ideal |
| Guest 32-bit arena (`GUEST_LO = 0x03200000`) | **`760 MiB`** (`50M` prefix + `2M` vpool + `708M` heap) | **`838 MiB`** (`50M` prefix + `2M` vpool + `786M` heap) |
| Root reserves (`SysMgr` + `malloc_arena`) | `6 MiB + 2 MiB = 8 MiB` (incl. `864 KiB` `FldOut*_pbc` cache) | `2 MiB + 6 MiB = 8 MiB` |
| **Top-6 `sead` partition sum** (`is_retail_mem_mode()` `< 750M`) | **`700.00 MiB`** | **`778.00 MiB`** |
| **MEM1 eDRAM** | `32 MiB` (tiered RT allocator + `2 MiB` Tier-2 reserve) | `32 MiB` |
| **Foreground Bucket (`MEM_BASE_HEAP_FG`)** | **`~29.7 MiB`** (`30,260 KiB` dynamic `MEMExpHeap` after scanbuffers) | **`~29.7 MiB`** |

### 3.2. Top-6 `sead` Partitions & 14-Language Zero-Sum Invariant

| `sead` Partition | Retail (`700.00 MiB`) | Cemu (`778.00 MiB`) | Key Invariants & Redirects |
|---|---:|---:|---|
| `cSys` | `83.50 MiB` | `117.00 MiB` | `-11.00 MiB` via GPU VPool redirect (`ParamMgr_Clear` `1,536 KiB` preserved). |
| `cGfx` | `34.50 MiB` | `101.75 MiB` | `-25.50 MiB` via `DynTex pool0` GPU VPool redirect + `agl::Work` (`256 KiB` retail) + `pool1` (`6 MiB`). |
| `cRes` | `95.00 MiB` | `68.00 MiB` | `ResMgr_CompWeak` + `CharactorAnimation` tail arena (`12.00 MiB`), `k_cw_xlink_reserve = 3 MiB`. |
| `cSnd` | `34.25 MiB` | `31.25 MiB` | Enforces `cSnd - ForXLinkAsset >= 4.00 MiB` (`ForXLinkAsset` `30.25M` retail → `2,707 KiB` free in `SoundResource` + leak-free tail spill to `ResMgr_CompWeak`). |
| `cScene` | `120.75 MiB` | `122.00 MiB` | `+7.00M` + `13.73M` `0xa1` GPU VPool + compacted `UnitHeap` (`Main/Small/Large` `+2.53M`) and `AdditionalHeap`/`NpcParts*`/`HumanParts*` (`+0.9M`); holds 624+ placed items, 21 buildings, and 10 awake villagers. |
| `cOthers` | **`332.00 MiB`** (`floor 294M`) | `338.00 MiB` (`floor 256M`) | `UIHeap` (`UIStageHeap` `14.50M` with Head/Tail `>= 192 KiB` segregation, `32 KiB` reserve, leak-free tagged spill to `Scene`/`CompWeak`), `SaveHeap` (`55.50M`), `ResUnitMgr` + `MsgHeap` (14-language zero-sum pool), and Step 4g `ForEventFlowResource` tail fallback. |

**14-Language Zero-Sum Retail Budget:**  
Across all 14 ACNH v1.0.0 locales, the sum `ResUnitMgr(L) + MsgHeap(L)` is locked at **`49.75 MiB` (`50,944 KiB`)** with `MsgHeapTextRes(L) = 13,696 KiB + msg_extra(L)`:
- **`+0 KiB` (`13,696 KiB`):** `ja` (`JPja`), `en-US` (`USen`), `en-GB` (`EUen`), `ru` (`EUru`), `ko` (`KRko`), `zh-Hans` (`CNzh`), `zh-Hant` (`TWzh`) → `ResUnitMgr = 34.25 MiB`, `MsgHeap = 15.50 MiB`.
- **`+768 KiB` (`14,464 KiB`):** `es` (`EUes`), `es-419` (`USes`), `it` (`EUit`), `nl` (`EUnl`) → `ResUnitMgr = 33.50 MiB`, `MsgHeap = 16.25 MiB`.
- **`+1,536 KiB` (`15,232 KiB`):** `fr` (`EUfr`), `fr-CA` (`USfr`), `de` (`EUde`) → `ResUnitMgr = 32.75 MiB`, `MsgHeap = 17.00 MiB`.

Every locale maintains a verified positive `MsgHeapTextRes` margin (`622.9 KiB` minimum on `USen` up to `5,621.3 KiB` on `CNzh`).

### 3.3. MEM1 eDRAM Tiering, Foreground Bucket & 2-Zone `movie_slab`

```mermaid
flowchart TB
    subgraph MEM1["MEM1 eDRAM (32 MiB)"]
        M1A["Primary Color / Depth RTs\n+ Pinned 768x768 Shadow Slots"]
        M1B["2 MiB Tier-2 Reserve\n+ >=6 MiB Gate for Early N+1 Replay"]
    end
    subgraph FG["Foreground Bucket MEM_BASE_HEAP_FG (~29.7 MiB / 30,260 KiB)"]
        FG1["TV (1024x576) & DRC Scanbuffers"]
        FG2["Dynamic 2-Zone MEMExpHeap (g_fg_epoch)\n• Raw-LE & Swapped VBO/IBO Caches (up to ~10 MiB, cap 3,584)\n• Rebuildable Guest Non-RT Textures (up to ~16 MiB)"]
    end
    subgraph M2["Native MEM2 Reserve (84 MiB retail)"]
        MS1["movie_slab HEAD Zone (<1,536 KiB)\nSmall / Lazy tex2d & Transient Buffers"]
        MS2["movie_slab TAIL Zone (>=1,536 KiB)\nLarge RT Overflow & H.264 Decode Frames"]
        M2G["gen_mem2: cmdbuf (8 MiB), UBO Ring (4.5 MiB),\nShader Cache, g_rom.tables (4.76 MiB)"]
    end
```

- **MEM1 `32 MiB` eDRAM Tiering & `2 MiB` Reserve:** Primary color and depth render targets reside in on-die eDRAM. `MEM1_TIER2_RESERVE_BYTES = 2 MiB` protects critical targets from secondary surface pressure, `gx2_tex_reap_deferred()` immediately frees retired frame-N surfaces, and early frame N+1 replay waits for `MEM1 free >= 6 MiB`, maintaining **`fb = 0`** (zero MEM1→MEM2 render-target fallbacks).
- **Dynamic Foreground Bucket (`MEM_BASE_HEAP_FG`, ~`29.7 MiB`):** Cafe OS grants applications a dedicated Foreground DDR3 bucket (`30,260 KiB` remaining @ `0xE0A33000` after TV/DRC scanbuffers). A dynamic 2-zone `MEMExpHeap` tracked by `g_fg_epoch` offloads:
  1. **Raw-LE and byte-swapped VBO/IBO caches** (up to `~10 MiB`, `VBO_CACHE_CAP = 3,584`), keeping MEM2 VBO pressure at `0 KiB`;
  2. **Rebuildable guest non-RT textures** (`!is_rt && !is_depth && !gpu_owned && GUEST_LO..GUEST_HI`, up to `~16 MiB`), with mandatory relocation back to MEM2 whenever a texture is promoted to `gpu_owned` (protecting passport photos and persistent canvases).
  - On HOME/Foreground release, `MEMDestroyExpHeap` runs strictly before `MEMFreeToFrmHeap`; on acquire, the heap is recreated strictly after scanbuffer allocation. Moving these caches into FG raises steady retail free MEM2 from `8 MiB` (`39 ORANGE`) to **`23 MiB` (`0 ORANGE`)** and allows `g_rom.tables` (`4.76 MiB`) to reside in `gen_mem2`, freeing `+4.8 MiB` of contiguous `movie_slab`.
- **2-Zone HEAD/TAIL `movie_slab` RT Isolation:** `wiiu_mem2_movie_alloc_rt()` isolates large allocations (`>= 1,536 KiB`) and small/transient allocations into opposite **HEAD** and **TAIL** zones of `movie_slab`. Combined with `RT_RECYCLE_MED_BYTES = 4 MiB`, lazy `tex2d` allocation via `wiiu_mem2_movie_alloc()`, and 5-step `gx2_tex_rt_oom_rescue()`, this eliminates fragmentation-induced RT OOMs (`fb-tex = 0`) across `cCharaMake`, `cOpeningMovie`, and `cMyDesignEdit`.

---

## 4. Graphics Subsystem (NVN → Latte GX2)

*(For the generic Maxwell-to-GLSL-to-R600 compiler infrastructure and NVN command decoder architecture, see `switch-wiiu-recomp`.)*

### 4.1. Async GX2 Command Buffer Replay (`gx2_device.c`, `gx2_replay.c`, `cmdbuf.c`)

- **Core 0 Owner & Lock-Free Rings:** `AcnhGx2Owner` (Core 0, prio `10`) drains a 64-entry async job FIFO (`GX2_FIFO_CAP = 64`: `BATCH`, `FENCE`, `FLUSH`, `DESTROY_*`, `DESC_SYNC`, `PRESENT`, async `GX2_JOB_EVICT_TEX_RANGE`) paired with a 4,096-entry descriptor/finalization ring (`GX2_DESC_RING_CAP = 4,096`). Each job drains `s_desc_ring` strictly up to `job.desc_tail` before execution, preventing descriptor races and UAFs between Core 1 and Core 0.
- **Zero-Wrap UBO Ring & `tex2d` Staging Pools:** A 3-slot UBO ring (`1.5 MiB/slot = 4.5 MiB` on Wii U; `1 MiB/slot = 3 MiB` in Cemu) combined with persistent `zero_ubo`/`zero_cb0` and a 16×256 B `clear_color_ubo_pool` maintains **`ubo_ring wraps = 0`**. Right-sized `tex2d` staging pools (`FS=32`, `VS=384`, `GMEM=48`, `CB0=2`), coalesced invalidation (`tex2d_emit_coalesced_inval`), and `s_ring_dirty_sync` PowerPC `sync` before draws achieve **`t2w = 0`**.
- **Raw-LE VBO Cache & Deferred `cmdbuf` Trim:** An `O(1)` Raw-LE VBO cache backed by the Foreground Bucket plus a 32-slot direct-mapped L1 hit cache eliminates redundant vertex endian-swapping. `mem2-cmdbuf` (`8 MiB`) trims strictly after `GX2SwapScanBuffers()` outside active Layer3D recording, using a Pass-0 `O(N)` reap followed by a cache-friendly 8-byte `OvfTrimKey` introsort (reducing trim spikes from `31.7 ms` to `< 2.5 ms`).
- **4-Level GPU Watchdog:** Escalates cleanly from `GPU_SAFE_L0_NORMAL` to `L3_SERIAL_DRAW` using bounded timestamp waits (`gx2_wait_timestamp_bounded`) without trusting Cemu's `GX2DrawDone()` return status.

### 4.2. Offline Maxwell → GLSL → Latte R600 Shaders

- **`wiiu_shaders.pak` (`120.65 MiB`):** Contains **`7,459` compiled shader pairs** extracted from `BNSH` and all 10 `BAHS` v9 `.sharcb` archives (`agl_common`, `agl_technique`, `agl_technique_pfx`, `agl_technique_shdw`, `agl_technique_lght`, `agl_technique_lght_lpp`, `agl_technique_proc`, `Park_Proc`, `gsys_resource/common`, `lp_resource`), streamed in `<= 64 KiB` chunks at boot (`-1.28 MiB` startup MEM2).
- **`wiiu_shader_cb1.bin` (`276.4 KiB`):** Sidecar containing **`5,106` CB1 uniform-layout descriptors** for fast constant-buffer remapping.
- **Static ISA Audit (`tools/shaders/r600_audit.py`):** Verified **`ok: true`** across all `7,459` pairs with `0` errors (`0` unsafe `vfetch`, `0` `bad_entry_meta`, `0` `r123` collisions, `0` zero-UBO `tex_ld` in VS, `0` texture RAW hazards, `0` broken `sample_c` DREF, `0` GPR partition violations).

### 4.3. 8-Step 3D-Only DRS, 1-Pass Luma-FXAA 3.11 Console & Direct 576p Scanout

- **8-Step 3D-Only Dynamic Resolution Scaling (`s_drs_steps`):** Scales 3D scene buffers in exact `64×36` increments while keeping UI/HUD (`1280×720`), `768×768` D16 shadow maps, `1280×720` NV12 video, and DoF mip chains at **100% native resolution**:

  | Step | Scale | 3D Resolution | Operational Role |
  |---:|---:|---:|---|
  | 0 | `56.25%` | `576×324` | Emergency panic floor on dense outdoor islands (`>= 700` draws) |
  | 1 | `62.50%` | `640×360` | Panic floor (`< 700` draws) & lower FXAA eligibility floor |
  | 2 | `68.75%` | `704×396` | Outdoor island auto floor (`>= 600` draws, DDR3 guardrail) |
  | 3 | `75.00%` | `768×432` | Preventive start on very dense scenes (`>= 800` draws) |
  | 4 | `81.25%` | `832×468` | Mid outdoor step |
  | 5 | `87.50%` | `896×504` | Interior / tent recovery & auto floor (`< 600` draws) |
  | 6 | `93.75%` | `960×540` | Near-native step |
  | 7 | `100.00%` | `1024×576` | Full 576p target (menus, interiors, airport, light outdoor scenes) |

  Retail GPU frame budgets are tuned to stay below MEM2 DDR3 saturation (`eff_high_ms = 24.5 ms`, `eff_up_ms = 18.5 ms`, `eff_panic_ms = 28.5 ms`).
- **1-Pass Luma-FXAA 3.11 Console (`gen_fxaa_present_gsh.py`):** Branchless single-pass console shader (`±0.5`/`±2.0` edge span, `EDGE_THRESHOLD_MIN = 0.0312`, `9` PS GPRs, `0` stack) engaged at `DRS >= 62.5%` with DRS-aware GPU hysteresis (`< 0.999`: `28.5 / 24.5 ms`; `>= 0.999`: `23.0 / 20.0 ms`, `4` frames down / `30` frames up).
- **Direct 576p Hardware Scanout (`hw_scanout_576p = 1`):** Renders the TV output into a `1024×576` color buffer scaled cleanly to `1280×720` via `GX2SetTVScale(1280, 720)` and mirrored to the DRC GamePad. Whenever FXAA disengages under heavy outdoor GPU load, presentation switches to zero-cost **Direct Hardware Scanout** without extra fullscreen post-processing passes.

### 4.4. Latte Strict Validator & Coherence Guarantees

- **Latte Strict Validator (`gx2_latte_strict.h`, `test_latte_strict` 95/95):** Validates GX2 state contracts, surface bindings, GPR/sampler invariants, and pass transitions.
- **Hardware Cache & Surface Hygiene:**
  - `gx2_replay_end_active_pass()` preserves `pending_rt_bind` and `targets_dirty` across `CopyBufferToTexture`/`GX2CopySurface` so 3-draw movie frames never black-screen.
  - Non-RT surface allocation issues full `GX2Invalidate(CPU | COLOR_BUFFER | DEPTH_BUFFER | TEXTURE)` on image and mipmap buffers, and evicted RTs execute `tex_flush_lazy_rt_inval()` before returning memory to `movie_slab` — eliminating Latte cache-coherence corruption on shared texture atlases.
  - CPU-writable linear textures (`pool_flags & 0x06`, `!for_rt`) clear `LINEAR_RENDER_TARGET_BIT (0x40)` and track writes via a 512-entry `linear_hash` (`0x029d81c0` hook), making `MyDesign` brush strokes visible in 1 frame before saving.
  - `NvnTexture` tracks `was_gpu_owned` / `was_rt` and preserves persistent `oekaki` canvases (`512×320`, `1230×780`) across HOME Menu transitions via global `GX2Invalidate(CB | DB, NULL, 0)` and MEM1→MEM2 relocation.
- **Visual-Safe Performance Hooks (`acnh_perf_hooks.c`, runtime-configurable via `acnh_mem.cfg`):** Retains 30 Hz `768×768` directional shadows (`ModelSceneShadow`), 30 Hz clouds (`CloudDrawer`), and Sky-only quarter-res `PlanarRefl` (`256×144 @ 576p`) for bright water reflections; gates SSAO, gameplay DoF (`mode == 0`), and outdoor Bloom on dense island frames (100% enabled in `CharaMake`, airport, interiors, and Photo mode); applies `WorldCurve` horizon culling (`-40.4%` prop culling), `PhiveCloth` LOD 1 with 30 Hz root-bone reprojection (and strict 30 Hz `Player` protection), and lock-free single-word `g_acnh_perf_flags` caching (`isync -93.8%`, `lwsync -82.9%`).

---

## 5. Audio, Filesystem, Saves & Platform Services

### 5.1. Audio Engine (`audren:u` → `sndcore2` / AX)

- Runs on **Core 2** (`ACNHAudrenC2` prio `8`, `ACNHAudoutC2` prio `9`, `aal` prio `12`) with zero starvation from rendering (`t22_audren_active()`).
- Uses an **Espresso Paired-Singles SIMD** linear resampler, first-write PS mixer, and `SplitDest`/`ChanRes` dirty masks, cutting Core 2 audio CPU usage by **`40–55%`** while preserving 100% of voices and ambient ocean audio (`stale = 0`).
- All **582 / 582 `.bars`** audio archives are offline-baked into hardware-friendly **IMA-ADPCM** (`tools/assets/bars_ima_baker.c`).

### 5.2. Filesystem & RomFS (`WRFX v2`, `fs_wiiu.c`)

- Repacks **`66,793` files** (`237` directories, `6,563.5 MiB` virtual) into **3 `.pak` archives** (`3,352.8 MiB` on disk) with 64-byte alignment and Tier 0+1 startup asset clustering at the beginning of `romfs_0.pak`.
- Streams data via **`1 MiB` direct Cafe OS FSA DMA**, backed by a fragmentation-resistant index cache (`FALLBACK_SLOTS = 2` + static 4 KiB 64B-aligned `s_idx_raw_bounce`), a 48-slot WLZ4 RAM pool (`pbc-cache`), and an on-demand cache covering **`136/136` `Model/FldOut*_pbc`** terrain files (`16 × 54 KiB`).

### 5.3. Asynchronous Save Pipeline (`libc_hle.c` + `fs_wiiu.c`)

1. **Core 1 Snapshot (`0.33–0.43 s` on real Wii U):** Captures a **64 KiB block LZ4 plaintext snapshot** (~`165 KiB` compressed for a `23 MiB` save) with lazy Copy-on-Write so gameplay resumes immediately.
2. **Core 2 Background Commit (`ACNHSaveC2`):** Runs at prio `22` (boosted to `10` on flush/shutdown, with an `8 s` ProcUI exit drain), performing **AES-128-CTR encryption** (no inner-loop `isync`) and **`256 KiB` direct DMA `FSWriteFile`**.
3. **Atomic Ordering:** Writes data `.dat` files strictly before `*Header.dat` in a 2-pass commit. Verified **15/15** on real Wii U hardware and **24/24** MurmurHash3 x86_32 save integrity regions.

### 5.4. ProcUI Lifecycle, NFC/amiibo, Rumble, Touch & Hardware Video

- **ProcUI & Clean HOME Exit (`main_wiiu.c`, `wiiu_platform.c`, `gx2_device.c`):** Native `ProcUIInitEx` + `OSBlockThreadsOnExit()` lifecycle with Core 0 parked strictly *before* `ProcUIDrawDoneRelease()`, idempotent `release_cb`, non-blocking `acquire_cb` + post-ProcUI `acquire_wait`, inter-RPL ProcUI pumping, a pre-Frame-1 boot watchdog, lock-free atomic shutdown/foreground flags (`kernel_main_finished()`), log rotation (`acnh_wiiu.prev.log`), and clean HOME/Power exit in **`< 1.5 s`** (`ProcUIShutdown(); _Exit(0);`).
- **NFC / amiibo (`runtime/services/nfc_wiiu.c`):** Native Wii U GamePad NFC integration through `nn_nfp.rpl`.
- **VPAD & WPAD Rumble (`input_wiiu.c`):** 8-level 16-bit front-loaded PWM via `VPADControlMotor` (120 Hz GamePad) and `WPADControlMotor` (50 ms PWM gated by `WPADIsMotorEnabled()`) for Wii U Pro Controller, driven by `nn::hid::VibrationNode::Update` (`< 1 µs` lock-fast idle-skip) and 0-IPC interception of `nn::hid::detail::SendVibrationValues` on Core 2 (`Lp::Sys::VibrationThread`, prio `20`). Guaranteed motor halt across all 4 HOME/Power/exit paths.
- **GamePad Touchscreen (`input_wiiu.c`):** 16-entry ring buffer emitting `TouchAttribute::End` (`attributes=2`), filtered through `vpad.tpFiltered1`, foreground-gated, and guarded by `120 ms` / `250 ms` release windows so stylus taps across `SwkbdPage` / Bulletin Board (`cBoard`) transitions never stick.
- **Hardware Video Decode (`movie_wiiu.c`):** Uses Cafe OS **`h264.rpl`** for native `1280×720` NV12 decoding (`status=100`) backed by explicit `movie_slab` reservation (`wiiu_mem2_movie_set_h264_reserved`).

---

## 6. Multi-Tier Verification Architecture

Local verification runs end-to-end via `make verify-all` (`all` + `verify-tier0` + `verify-tier1`), complemented by Hardware-Twin binary gating and automated Cemu 2.6 E2E certification.

```mermaid
flowchart LR
    T0["Tier-0 Static Gates\n• Binary/ISA/Stack Contracts (10/10)\n• HLE Registry Audit (0 bypasses)\n• Vtable Coverage (95,232/95,232)\n• Memory Budget (0 drift, 14 langs)\n• RomFS WRFX v2 & R600 Shader Audit"] --> T1["Tier-1 Dynamic & Sanitizer Gates\n• 96 Host & Unicorn Suites\n• Shadow HLE Oracle (0 mismatches)\n• 112-Scenario Heap Replay (0 OOM)\n• WUT-Mock TSan + ASan/UBSan (10/10)"]
    T1 --> HT["Wii U Hardware-Twin\n• audit-binary --strict (4/4)\n• Barrier & L2 Ceilings\n• 3-Point Calibrated Model (-1.4% err)"]
    HT --> E2E["Cemu 2.6 & WUP Certification\n• Island Tour / Timing-Twin / New Game\n• 24/24 Murmur3 Save Integrity\n• Visual Check + Crypto-Verified WUP"]
```

### 6.1. Tier-0: Static Binary, Registry, Budget, Vtable & Asset Gates (`make verify-tier0`)

| Gate Tool | Contract Verified | Baseline Result |
|---|---|---|
| `tools/verify_binary_contracts.py` | `0` `BAD_LWARX`, `0` `LWARX_ADDI_R0`, `0` forbidden PPC ops (`eieio`/`dcbt`/`dcbtst`/`dcbi`), `0` `R_PPC_TLS`, `0` unintended FMA (`-ffp-contract=off`), `PROD_PROF_OFF`, stack ceilings (`0` `stwux`, exception handler `<= 512 B`, max runtime frame `<= 14 KiB`), `0` strong undefined `readrpl` symbols, staged title SHA-256 & `strip_rpl_none_relocs` (`13/13`), source freshness. | **10/10 PASS** |
| `tools/oracle/audit_registry.py` | Verifies every active HLE override is protected by `NO_DIRECT_CALL` across all RPLs. | **PASS (`0` bypasses)** |
| `tools/verify_vtable_coverage.py` | Confirms `76,042 / 76,042` C++ vtables and `95,232 / 95,232` `.text` pointers resolve across all staged RPLs. | **PASS (`100.000%`)** |
| `tools/gen_memory_budget.py --verify` | Checks all algebraic 14-language invariants (`700.00 MiB` retail / `778.00 MiB` Cemu) and `0` drift between `specs/memory_budget.toml`, `memory_budget_gen.h`, `rt.h`, `main_wiiu.c`, and `loader.c`. | **PASS (`0` drift)** |
| `tools/verify_romfs_completeness.py` | Validates WRFX v2 (`66,793` files, `237` dirs, 3 `.pak`s), `resource_skip_policy.toml` rules, `loader.c` provider hooks, `136/136` `FldOut*_pbc`, and `14/14` `MsgHeapTextRes` margins. | **PASS** |
| `tools/shaders/r600_audit.py` | Audits every R600 shader pair in `wiiu_shaders.pak` for ISA, GPR, texture RAW, and `sample_c` hazards. | **PASS (`7,459/7,459`, `0` errors)** |

### 6.2. Tier-1: Host, Unicorn Differential, Shadow Oracle, Heap Replay & WUT-Mock Sanitizers (`make verify-tier1`)

- **Host & Unicorn Differential Suites (`tools/run_host_tests.py`):** **96 parallel test suites** covering lifted AArch64-vs-C equivalence (Unicorn), Latte strict validation (`test_latte_strict` 95/95), DRS/FXAA hysteresis (`test_gx2_drs_cas` 10/10), `cmdbuf` trim storms (`test_cmdbuf_trim_storm` 13/13), GX2 replay & `tex2d` pools (`test_gx2_replay_wavej` 9/9, `test_tex2d_pool` 9/9), HID touch & rumble (`test_touch_screen_hid` 10/10, `test_wiiu_rumble` 7/7), and per-tier game HLE units.
- **Shadow HLE Differential Oracle (`Makefile.oracle`, `tools/oracle/run_oracle.py`):** Runs native C HLE implementations side-by-side against lifted code to assert bit-exact (`0`-mismatch) behavior (`6/6` probes PASS).
- **Multi-Locale Heap Replay Simulator (`tools/replay_heap_trace.py`):** Replays recorded Day-1 and New-Game binary allocation traces (`specs/golden_heap_*.htrc`) across **14 languages × 4 Aroma memory tiers = 56 scenarios per trace** (`112/112` PASS, `0` OOM).
- **WUT-Mock TSan + ASan/UBSan Sanitizer Suite (`tools/run_smp_san_suite.py`, `tools/san/wut_mock/`):** Compiles core SMP, GX2 FIFO/descriptor ring, `t22_render_smp`, `cmdbuf`, and MEM2 allocator code on the host against a Cafe OS WUT mock under **ThreadSanitizer** and **AddressSanitizer + UBSan** (`10/10` + `test_t22_render_smp` `6/6` PASS).

### 6.3. Wii U Hardware-Twin & Automated Cemu 2.6 Certification

- **Wii U Hardware-Twin (`tools/wiiu_hardware_twin.py` + `audit-binary --strict`):** A 3-point real-hardware calibrated performance model (`k_game_base = 2.5143`, `k_oth_base = 1.1881`; validated against real Wii U W.9 logs with **`-0.67 ms / -1.4%`** prediction error) combined with **4/4 static binary gates** enforcing `acnh_hot_0.rpl` `.text <= 3.50 MiB` (`3.375 MiB`), barrier ceilings (`weighted = 3,479.5 <= 3,700`), and W.9 scheduler/pool contracts.
- **Automated Cemu 2.6 E2E Certification (`tools/packaging/test_cemu.py`):** Drives scripted headless/visual playthroughs across three certification profiles:
  1. **Island Tour (`wave_w10_2_safe_island_tour_cert`):** Dense 5-star island walk, interiors, Nook Miles, MyDesign, and save/reload (`phase=DONE`, `0` fatal / OOM / `fb-tex` / `ORANGE` / `t22-smp` / `t2w` / `stale`, **24/24 MurmurHash3 PASS** via `tools/check_save_integrity.py`, visual PASS).
  2. **Timing-Twin (`--wiiu-timing-twin` + `--retail-844m-frag`):** Reproduces real Wii U `~15 MB/s` storage latency and retail `844 MiB` MEM2 fragmentation (`24/24` Murmur3 PASS, `0` OOM).
  3. **Fresh New Game (`cDeparture → cCharaMake → cOpeningMovie → ISLAND_ARRIVAL`):** Exercises character creation, `h264.rpl` `1280×720` video playback (`status=100`), `movie_slab` reclamation, and island landing (`0` RT OOM / `fb-tex` / `ORANGE`, visual PASS).
- **WUP Packaging (`tools/packaging/pack_console.py`):** Produces a crypto-verified retail Wii U WUP installer (`32` files, `3,626.9 MiB`) ready for console installation.
