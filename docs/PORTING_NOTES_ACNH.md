# Animal Crossing: New Horizons — Wii U Clean-Room Porting Notes

This document summarizes the ACNH-specific systems engineering challenges encountered while bringing *Animal Crossing: New Horizons* (v1.0.0, ARM64 / Nintendo Switch) to retail Wii U hardware (tri-core 1.243 GHz PowerPC 750CL Espresso, Latte R600-family GPU, 32 MiB MEM1 eDRAM, ~844–855 MiB usable MEM2 DDR3), along with the clean-room runtime solutions validated through Waves Q, T, W.9, W.10, W.10.2-safe, and W.10.3-safe.

---

## 1. 57-Tier Native C HLE Architecture

Static ARM64-to-PowerPC recompilation handles game control flow and cold code cleanly, but hitting playable frame rates on Espresso requires replacing hot leaf, physics, culling, animation, math, and draw-submission paths with native C implementations that remain bit-identical to the original binary.

### Scale & Modular Layout
- **57 progressive HLE tiers** spanning **82 C translation units** under `runtime/hle/`, implementing **2,278 unique overridden PCs** across **2,385 `hle_override` sites** (`2,221` in `main`, `57` in `sdk`), supplemented by `9` `rt_register_hook` probes, `246` `hle_register` service/runtime entries, and `29` math-symbol overrides (`k_math_syms`).
- Hot code placement is shaped specifically for Core 1's **2 MiB L2 cache**: `.text.hot` in `acnh.rpx` is packed to `1.32 MiB` (`1,349.4 KiB`) while `acnh_hot_0.rpl` houses `3,230` profiled hot functions in `3.375 MiB` uncompressed `.text` (with 126 dead HLE wrappers pruned and `1,666` `hot0_blr_ic` sites fixed to hit the inline thread-private `dcache`).

### The `NO_DIRECT_CALL` Contract
- Recompiled code normally emits direct `bl` branches for intra-RPL calls, which silently bypass runtime dispatch overrides if a target PC is later replaced by HLE.
- Every overridden PC is registered in `tools/recomp/gen.py`'s **`NO_DIRECT_CALL`** set (`2,343+` entries) so both intra-RPL and cross-RPL callers lower to `rt_call` / `rt_tail`.
- Two mandatory Tier-0 gates enforce this contract on every build:
  - `tools/oracle/audit_registry.py`: verifies **0 unguarded direct calls** across all overridden PCs (e.g., retaining `0x029d81c0` across W.9 `acnh_main_1.rpl` and eliminating 211 bypasses across 37 HLE targets during `acnh_hot_0.rpl` rebuilds).
  - `tools/verify_vtable_coverage.py`: verifies **`95,232 / 95,232` (100.000%)** `.text` function pointers across **`76,042`** C++ vtables.

### Espresso Paired-Singles SIMD (0-ULP)
- Espresso's 32-bit Gekko/PPC750CL FPU exposes Paired-Singles (`ps_*`) 2-wide single-precision SIMD instructions. Over **5,655 Paired-Singles instructions** (`+1,219` added in Wave W alone, plus native DSP kernels in `audio_wiiu.c`) accelerate:
  - **Physics & Cloth**: 30 Hz `SpringBone` (`t38_phive_as.c`: 380 PS; `t18_phive.c`: 160 PS) and `PhiveCloth` constraint solvers (`t17_cloth.c`).
  - **Animation & Skeleton/Culling**: skeletal transforms and bounding-sphere tests (`t3.c` `0x0295a1d0`, `t8.c` `0x0295bf10`, `t12_mdl.c` 308 PS).
  - **Matrix & VFX Math**: `vfx_mat4_*` (`t14_gfx.c` 300 PS), `0x02aca390` (`t36_jq_nngfx.c` 90 PS), and `0x02b246f0` (`t54_wave_q11.c` 44 PS).
- **Hard PPC750CL Codegen Rules** (enforced by post-LTO binary audits in `tools/verify_binary_contracts.py`):
  - **0** approximate reciprocal estimates (`ps_res` / `ps_rsqrte`).
  - **0** unintended fused multiply-adds (`ps_madd*`) in unfused ARM64 reference kernels (`-ffp-contract=off`).
  - **`<= 12` volatile FPRs** per kernel to prevent register-save churn.
  - **0 C `double` live-range carriers** across branch/call boundaries (`0` `fmr`/`stfd`/`lfd` touching live PS registers, resolving 3 P0 `ps1` lane-corruption bugs discovered in `t17_cloth.c`).
  - Bit-identical scalar `#else` fallbacks for host builds and sanitizers.

### Unicorn ARM64 0-ULP Differential Testing & Shadow HLE Oracle
- Every native C HLE kernel is differentially tested against the original ARM64 `exefs/main` machine code executing inside **Unicorn Engine** across randomized, boundary, NaN/denormal, and memory-layout test vectors, requiring **0-ULP floating-point error and 0-byte guest RAM diff** (`102+` host/Unicorn test suites, including `t3` 1,677/1,677, `t12_sys` 874/874, `t56_wave_w` 314/314, `t57_wave_w4` 193/193).
- At runtime integration level, the **Shadow HLE Oracle** (`tools/oracle/run_oracle.py`) cross-checks HLE execution against lifted reference code under live game state (**0 divergences across `76,032` calls and `6/6` World-State Probes**).

---

## 2. Parallelizing ACNH Across 3 Espresso Cores

The Wii U's asymmetric cache topology (Core 1: **2 MiB L2**; Cores 0 and 2: **512 KiB L2** each) and Cafe OS's cooperative/priority-preemptive scheduler require keeping Core 1 focused on the main simulation/render frame while offloading burst work to Cores 0 and 2 without starving GX2 submission (Core 0, prio 10) or real-time 48 kHz audio (Core 2, prio 8/9).

### `ActorMultiCalc` P0–P3 Lock-Free Work-Stealing & Micro-Fanout (`t12_sys.c`)
- **`ActorMultiCalc::calc` (`0x01049cd0`)** runs Phases **P0, P2, and P3** across all 3 cores using priority-group pre-scanning, spin-first generation barriers, and 1-shot worker wakeups (reducing per-frame wakeups from 6 to 2).
- **Phase P1** classifies actors into parallel-safe buckets (`heavy` with `p1_hcache` metadata caching, `wave1a`, `light`) versus strictly serialized managers (`FieldObjMgr`, `FieldObjSubMgr`, `PlantMgr`, `PlayerCamVisMgr`, `Spawner`, `FtrActor`). A dedicated mutex `g_t12_npc_p1_ai_mtx` serializes only the shared global navigation-mesh access inside `NpcAct::calcPhase1` (`0x01c1e2e0` → `*(0x042f9000)`), letting 8–10 daytime villagers run concurrently on 5-star islands.
- **Micro-fanout & real-hardware unthrottling**:
  - Strict 2-way `c0_micro_gate` micro-fanout engages only when `in_sz1_grp != 0`, incrementing `wseq` on abort-reopen (`c2_p23_gate`) so stale workers cannot claim next-wave slots.
  - Real-hardware throttling bugs were eliminated by decoupling `c0_lag_us` measurement from Core 0 GX2 replay via `gx2_idle_seq`, replacing permanent Core 2 P3 `wave_done = 1` termination under `aud_near` with cooperative `aud_bail = 1` + `wiiu_thread_yield()`, and fixing Core 0 heavy-villager steal paths when Core 2 is occupied by `ACNHAudrenC2`.
  - Four speculative Wave-1B promotions (`FtrActor`, `FieldObjMgr`, `PlayerCamVisMgr`, `PlantMgr`) were proven non-thread-safe by audit and removed.

### `ModelScene` / `Layer3D` / `DepthShadow` Render SMP (`t22_render_smp.c`)
- **`gsys::ModelScene::calc` (`0x02b4ced0`)**: widens `Large`, `Middle`, and `Small` draw queues (`sync_mode = 0`) to `core_mask = 0x7` with isolated per-core `DisplayListPool` arenas and deterministic sort keys (`dl+0x25c`).
- **`agl::lyr::RenderDisplay::drawRenderSteps` (`0x02a27fe0`)**: instead of falling back serially for an entire `gsys::Layer3D`, splits `RenderSteps` and `DrawMethods` around stateful `applyRenderBuffer` barriers (`0x02ab4980`, `0x0175ab10`, `0x0247b340`, `0x02c806d0`, `0x0176a660`). Contiguous stateless batches fan out into **flat depth-1 DisplayLists** (`<= 6` sub-DLs with strictly monotonic `sort_key`), avoiding nested depth-2 `CMD_CALL` chains and keeping DRS and `shadow_peek` intact in `gx2_replay`.
- **Fine-grained `ModelScene::draw` (`0x02adea80`) & Coarse `DepthShadow` (`0x02aa1200`)**:
  - Shape distribution uses calibrated splits (`24%` Core 1 / `38%` Core 2 / `38%` Core 0 for 3-way; `40% / 60%` for 2-way; Real Wii U thresholds `md_min = 6`, `md_3way = 12`).
  - `t22_try_dispatch_depth_shadow_c2()` offloads the entire `agl::DepthShadow::draw` pass (~100–160 shadow draws) onto Core 2 under key `cur_key + 1` while Core 1 immediately builds `ShadowMask`, lighting, sky, water, and opaque passes under `cur_key + 2`. Populating both `arr2[1]` and `arr2[2]` in `t53_wave_q4.c`, validating the `ModelSceneShadow*` pointer chain, and running `acnh_perf_shadow_async_prepare()` exclusively on Core 1 eliminated the Wave W.2 Core 0 `AcnhRndSmp0` DSI (`DAR = g_mem_base + 0x0b`).
- **Self-Healing Quarantine, Dekker Hardening & `t22_mask_busy_helper_cores()`**:
  - Waiting uses Dekker `done_cv` + `waiter_sleeping` synchronization with a bounded `100 ms` helper timeout (`g_t22_helper_timeout_ns`). Disassembly of Cemu 2.6 revealed that its PowerPC recompiler compiles `sync`/`hwsync`/`lwsync` and `isync` to **0 x86-64 instructions**, whereas `lwarx`/`stwcx.` emits full `LOCK CMPXCHG` / `CASAL` barriers. Moving critical Dekker gates (`t22`, `t12`, `t19`, `audio_wiiu`, `gx2_device`, `cmdbuf`) to `static __attribute__((noinline))` `rA == 0` `lwsync; lwarx/stwcx.; bne-; sync` simultaneously eliminated tent-exit deadlocks under Cemu and cut `63` `hwsync` instructions from `acnh.elf` (`274 -> 211`).
  - Timed-out helpers enter quarantine rather than corrupting active DisplayLists; `t22_wait_helper_done_slow` and `t22_reap_quarantined_helpers_slow` issue self-healing `cv`-nudges to recover delayed workers, and `t22_core_arena_acquire` honors `g_rt_unwind` for clean exit.
  - **`t22_mask_busy_helper_cores()`** is enforced as a hard invariant across **every** render-queue routing path—including low-draw transitions (`draws < 48`)—preventing quarantined or busy helpers from ever receiving new work, while `t22_audren_active()` and `t22_gx2_busy()` prevent audio/GPU contention and `t22_pc_in_stateful_denylist()` shields stateful `nw::vfx` DrawMethods (`0x02c806b0`, `0x02c806c0`).

### 3-Core `FieldRenderCulling` (`t14_wait.c` & `t11_wk.c`)
- `FieldRenderCulling` Pass 2 executes across **3 cores (`C1 + C2 + C0`)** with work-stealing: `t11_audren_active` is checked strictly on `raw_core == 2u` so Core 0 continues culling while Core 2 services audio, and Core 0 yields at block boundaries whenever `t11_gx2_busy()` is asserted.
- A conservative `WorldCurve` horizon plane (`0x0173ca00`, `R_HORIZ = 56u`) in 4×4 block culling reduced outdoor `prop_cull` invocations by **-40.4%**, while `t14_drain_non_sound_app_jobs()` drains `DynamicLightMgr::postCalc` before `ModelScene::calc` Stage 1 without stealing `SoundUpdate` (`0x020512f0`), fixing intermittent night-time tent light flicker.

---

## 3. `sead` / `Ares` Heap Engineering & Memory Containment

Switch's 3.2+ GiB user memory space had to be compressed into a **760 MiB** 32-bit guest arena on retail Wii U (`50 MiB` prefix + `2 MiB` vpool + `708 MiB` heap; `700.00 MiB` across the Top-6 `sead` partitions after `8 MiB` root reserves), while reserving `>= 82–84 MiB` of native MEM2 for Cafe OS, GX2, shaders, and file I/O.

### 14-Language Zero-Sum Memory Budget (`specs/memory_budget.toml`)
All heap partition sizes are generated from a single TOML source of truth and verified for zero drift (`tools/gen_memory_budget.py --verify`) and tested across **112 heap-replay scenarios** (14 languages × 4 Aroma MEM2 tiers × 2 traces, `0 OOM`).

| Locale Group (ACNH v1.0.0) | `MsgHeapTextRes` | `MsgHeap` | `ResUnitMgr` | Invariant Sum |
|---|---:|---:|---:|---:|
| `ja`, `en-US`, `en-GB`, `ru`, `ko`, `zh-Hans`, `zh-Hant` | `13,696 KiB` (`+0 KiB`) | `15.50 MiB` | `34.25 MiB` | **`49.75 MiB`** |
| `es`, `es-419`, `it`, `nl` | `14,464 KiB` (`+768 KiB`) | `16.25 MiB` | `33.50 MiB` | **`49.75 MiB`** |
| `fr`, `fr-CA`, `de` | `15,232 KiB` (`+1,536 KiB`) | `17.00 MiB` | `32.75 MiB` | **`49.75 MiB`** |

- Similarly, fixing the Wave S Nook Miles `FATAL` (`SoundResource` OOM on `UI_SonkatsuResultDialog.bars`, `112,248 B`) used a zero-sum shift (`cSnd` `31.75 -> 34.25 MiB`, `cRes` `97.50 -> 95.00 MiB`, sum fixed at `700.00 MiB`), guarded by `_Static_assert(cSnd - ForXLinkAsset >= 4.00 MiB)` (`2,707 KiB` free headroom, 18.4× increase) plus reverse-tail spill `SoundResource -> ResMgr_CompWeak`.
- Reclaiming the **~29.7 MiB Foreground Bucket** (`MEM_BASE_HEAP_FG`, `30,260 KiB` post-scanbuffer DDR3) as a dynamic `MEMExpHeap` for Raw-LE/Swapped VBO/IBO caches (`mem2 = 0 KiB` across 617/617 samples) and rebuildable guest non-RT textures increased steady free MEM2 on real hardware from **`8 MiB` (`39 ORANGE`) to `23 MiB` (`0 ORANGE`)**.

### `UIStageHeap` → `CompWeak` Reverse-Tail Spill Isolation
- To track cross-heap overflow allocations without modifying game object layouts, `loader.c` maintains `g_scene_spills` (`MAX_SCENE_SPILLS = 57,344`, 131,072-slot Knuth backward-shift hash table) paired with a sorted index `g_spill_sorted` for `O(log N)` interior-pointer `findContainHeap` lookups and single-pass `O(N)` `scene_spill_erase_batch_locked()` cleanup.
- Pointer-cache UAF protection (`g_heap_destroy_epoch`, atomic leaf-lock) is strictly decoupled from 3D cache invalidation (`g_scene_destroy_epoch`), and `exp_heap_is_ui_child()` prevents destroying transient UI heaps (such as `cPost` Mailbox) from flushing outdoor 3D caches.
- In Wave W.8.2, `ResUnitMgr`/`UIIconResMgr` consumed the tail of `UIStageHeap`, leaving `cSonkatsuResultMain` (`req = 0`) with 0 bytes after `adjust()` (`operator new(136)` → `NULL` → DSI `DAR = 0x0e9db014`), while `hle_exp_heap_is_include_wrap` only checked `scene_spill_find_owner()` for 5 hardcoded LRs (triggering 32 `fatal-guard 0x2ceb858` and 48 `oob-guard` hits). Wave W.9/W.10 resolved this cleanly:
  - Generalized `scene_spill_find_owner()` + ancestor-matching across `isInclude`, `free`, and `resizeFront`.
  - Reserved `32 KiB` and pre-drained `UIStageHeap` before UI app creation (`lr = 0x0267fa1c`).
  - Isolated `UIStageHeap` overflow strictly into **`g_res_mgr_comp_weak` reverse-tail** (eliminating `UIStageHeap` self-overflow `fatal-guard 0x02988088`) with tagged leak-free cleanup on heap destruction.
  - Blocked `ResUnitMgr` background models (`FldOut*`, `BbsBirdNight`, `FishShadow*`) from spilling into `AresMemoryMgrLayout` (`2,304 KiB`), preventing `cPost` Mailbox layout OOMs (`Layout/Post`, `LIconWrappingL`).

### Ambient Insect Headroom Floors & `ForEventFlowResource` Parent Gating
- **Ambient insect headroom floors**: `UIStageHeap` tail-spill protection thresholds were raised (`11.5M / 12M / 9M / 8M`) and the `is_ambient` headroom floor was raised from **`12.0 MiB` to `13.25 MiB`**, preventing dynamic insect/fish spawns from starving fullscreen UI applications (`cSonkatsuResultMain`, `cBoard`, `cPost`) of contiguous UI heap headroom.
- **`ForEventFlowResource` parent gating**: Complex villager dialogues (`NNPC_Talk_Sequence`, 68 `.bfevfl` resources) overflowed the 512 KiB `ForEventFlowResource` heap and failed 6× on `NNPC_Quest_Delivery_End.bfevfl` (34 KiB), silently aborting conversations. Adding Step 4g tail fallback (`ForEventFlowResource -> SoundResource` preserving `>= 512 KiB` reserve `-> StaticResUnitMgr -> AresMemoryMgrSwkb`) gated strictly to parent `g_for_eventflow_res` (with `hle_exp_heap_is_include_wrap` support at `lr = 0x031f3d08`) eliminated dialogue cancellations at **`+0 B` MEM2 cost**.

### `thr+0xb0` Atomic Lock-Bit-0 Validation & Original `ares` Deadlocks
- In `hle_heap_mgr_find_contain_heap_wrap`, validating the `mFindContainHeapCache` vtable and refusing to touch `thr+0xb0` whenever its **atomic lock bit (`bit 0`)** is set prevented concurrent `UILoad` / heap-lookup corruption during rapid UI teardown.
- Under 3-core LRU eviction, two latent bugs in the original ARM64 `ares` code caused infinite `cFrontOfAirPort` loading hangs (`0 FATAL`): `0x031fc9e0` returned early when `unit->mRefCount > 0` without releasing the global `ares` CriticalSection, and `0x031eb230`/`0x031ead90` (`tryEvictUnused`/`clearUnused`) entered AB-BA deadlocks waiting on in-flight `mc::Job` events while holding `ares_hm+0x70`. Clean-room HLE wrappers (`hle_ares_try_unlink_unit_safe`, `hle_ares_hm_try_evict_unused_safe`, `hle_ares_hm_clear_unused_safe`) restored guaranteed unlock and safe busy-unit skipping, bringing airport arrival down to `12.6 s`.

---

## 4. Gameplay & UI Reliability Fixes

### Custom Designs (`cMyDesignEdit`) Live Brush Strokes
- **Root cause**: ACNH writes custom-design brush pixels directly from CPU into a guest linear texture (`pool_flags & 0x06`, `!for_rt`) before saving. Because `LINEAR_RENDER_TARGET_BIT (0x40)` stayed set in `b->is_rt`, the GX2 backend treated the texture as GPU-owned and never re-uploaded CPU edits until a save forced recreation.
- **Solution (`gx2_textures.c`, `loader.c`, `gen.py`)**:
  1. Cleared `LINEAR_RENDER_TARGET_BIT (0x40)` (`skip_lin_rt_flag`) from `b->is_rt` for CPU-writable linear non-RT textures.
  2. Added a per-backend **`linear_hash`** (`LINEAR_HASH_CAP = 512`) to detect pixel mutations cheaply.
  3. Added `backend_pool_written(dst_ga, 4096)` (guarded by `guest_va_ok()`) inside `hook_mydesign_copy_1x` and hooked **`0x029d81c0`** (`hle_mydesign_tex_get_name_dirty_wrap` at `lr = 0x0168fb78`, protected in `NO_DIRECT_CALL`).
  - Result: every brush stroke appears within **1 frame** on the 2D preview, 3D easel, and editor grid prior to saving.

### Bulletin Board (`cBoard`) Stylus & Software Keyboard Touch Reliability
- **Touch ring protocol (Wave T)**: Disassembly of `guiTouchManager::updateInput` (`main+0x14b8f60`) showed ACNH commits a key tap (`onDecide`) only when `GetTouchScreenStates<16>` delivers an explicit `TouchAttribute::End` (`attributes = 2`) matching the active `finger_id`. `input_wiiu.c` was rebuilt around `vpad.tpFiltered1`, last-valid `(x, y)` retention across ADC dropouts, a true 16-entry ring emitting `Start (1) -> Hold (0) -> End (2)`, 1-frame fast-tap latching, and a non-destructive read-only `GetTouchScreenState<1>`.
- **Bulletin Board post-keyboard lockup (Wave W.10)**: When `SwkbdPage` closes on `cBoard`, ACNH tears down `guiTouchManager`, stopping `GetTouchScreenStates<16>` polling. A stylus tap right after teardown could leave `count = 1` permanently latched in `GetTouchScreenState<1>`, locking out button controls. Adding **`g_touch_rel_pending_ns` (`120 ms` max expiry)** and **`g_last_states16_ns` (`250 ms` ring activity window)** ensures pending releases expire cleanly if `States<16>` stops draining, while `wiiu_input_release_foreground()` clears latched touch/button state when entering the HOME Menu (`test_touch_screen_hid.py`: 10/10 PASS).

### HOME Menu UI Canvas Persistence & ProcUI Lifecycle
- **Root cause**: Opening the native Wii U HOME Menu (`PROCUI_STATUS_RELEASE_FOREGROUND`) requires releasing MEM1 and Foreground heaps to Cafe OS. On return (`ACQUIRE`), evicted GPU-rendered UI canvases (`oekaki` drawings, passport photos, render targets) were either lost or overwritten by stale guest RAM copies.
- **Solution (`nvn.h`, `gx2_textures.c`, `gx2_device.c`, `wiiu_platform.c`)**:
  - Added **`was_gpu_owned`** and **`was_rt`** metadata flags on `NvnTexture` so re-acquired surfaces never reload stale raw guest RAM over GPU-authored contents.
  - Marked persistent drawing buffers with **`is_persistent_oekaki_rt`** (`512×320` / `1230×780`).
  - Extended `gx2_textures_release_mem1_on_owner()` to **relocate live MEM1 surfaces into MEM2** (with `wiiu_mem2_movie_alloc_rt()` fallback) before destroying `MEM_BASE_HEAP_MEM1`, preceded by a global **`GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_DEPTH_BUFFER, NULL, 0)`** before `GX2Flush()`.
  - Made `wiiu_mem1_reinit()` idempotent on `ACQUIRE` and enforced strict ProcUI ordering: `main()` runs at Cafe OS prio `12` (above `AcnhMain = 14`), parks `AcnhGx2Owner` via lock-free atomics strictly *before* `ProcUIDrawDoneRelease()`, and exits cleanly via `ProcUIShutdown(); _Exit(0);` in `< 1.5 s`.

### 2-Zone HEAD/TAIL `movie_slab` RT Allocation (`4,608 KiB` MyDesign RT OOM Fix)
- **Root cause**: Small `< 64 KiB` dynamic VBO/IBO/tex2d allocations fragmented the contiguous `movie_slab` heap (`23.5 MiB` shared between `H264DEC 1280×720` and large render targets), causing OOM / `fb-tex` failures when `cMyDesignEdit` allocated `4,608 KiB` (`0x29`) render targets or DIY WorkCraft / `cCharaMake` spiked RT demand.
- **Solution (`wiiu_platform.c`, `gx2_replay.c`, `gx2_textures.c`)**:
  - Routed `< 64 KiB` VBO/IBO/tex2d allocations to general `wiiu_mem2_alloc()` ahead of `movie_slab`.
  - Split `wiiu_mem2_movie_alloc_rt()` into a **2-zone HEAD/TAIL allocator** at the **`>= 1,536 KiB` boundary**, separating large persistent/editor RTs (like `4,608 KiB` MyDesign RTs) from smaller transient RTs to eliminate external fragmentation.
  - Added `wiiu_mem2_movie_set_h264_reserved(bool)` (holding the full `23,551 KiB` reserve only during New Game / `cOpeningMovie`), Step 2b `min_idle = 8` retired-RT fallback, and 5-stage zero-GPU-stall `gx2_tex_rt_oom_rescue()`. Result: **`0` RT OOMs and `0` `fb-tex`** across New Game, `cCharaMake`, DIY WorkCraft, and `cMyDesignEdit`.

### Additional Visual & Shader Parity Milestones
- **Offline Shader Completeness**: Extended `maxwell_cli.c` / `maxwell_to_latte.py` to scan all 10 `BAHS` v9 (`.sharcb`) archives alongside `BNSH`, growing `wiiu_shaders.pak` to **`7,459` R600 shader pairs** (`0` `r600_audit.py` errors, `0` uncached Maxwell draws) and eliminating Camera/Passport solid-gray fallback rectangles.
- **Opening Movie & Emotions**: Fixed `gx2_replay_end_active_pass()` wiping `s_st.pending_rt_bind` during `CopyBufferToTexture` (restoring bright `cOpeningMovie` playback at `Draws/f: 3` without `+ Skip` UI), demoted the 15 `Mnp_*` GPU-SO compute emitters (`Mnp_HappyRipple`, `Mnp_RacCheerful`, `Mnp_Think`, `Mnp_Blush`) to CPU simulation at `EntryResource` load time (`0x028ef280`), and integrated branchless **FXAA 3.11 Console** (`9` PS GPRs, `0` stack) down to `62.5%` DRS with free Direct HW Scanout fallback.

---

## 5. Save Integrity, Audio, Rumble & amiibo

### Asynchronous Save Pipeline (`155.8 s` → `0.22–0.43 s` Core 1 Pause)
- **Original bottleneck**: On real Wii U NAND/MLC, synchronous AES-128-CTR encryption and small 4–16 KiB `FSWriteFile` writes on Core 1 stalled `AcnhMain` for up to **`155.8 s`**, exacerbated by `OpenFile(Write)` copying 23 MiB prior to `SetSize(0)` and by `f_1f21350` issuing a redundant `SetFileSize(exact_same_size)` that bypassed the async queue.
- **Clean-room architecture (`libc_hle.c`, `fs_wiiu.c`)**:
  - **Core 1 (Snapshot only)**: Captures a **64 KiB block-chunked LZ4 plaintext snapshot** using static BSS state (compressing a 23.0 MiB 5-star save to `~170 KiB` in non-contiguous 64 KiB slabs — `0` stack growth, `0` AES, `0` disk I/O on Core 1), paired with lazy Copy-on-Write (`cow_mutated`, no-op `if (unsz == f->size) break;` in `SetSize`).
  - **Core 2 (`ACNHSaveC2`, prio 22; boosted to 10 on flush/exit with an 8 s exit drain budget)**: Runs T-table **AES-128-CTR** (`0` `isync` in the inner loop, 3-state atomic TSan-safe table init, `504 B` max stack) and streams through a 64B-aligned **256 KiB DMA** `FSWriteFile` buffer (`s_save_io_buf`).
  - **Crash-safe ordering & cryptographic verification**: Enforces a 2-pass commit barrier (`.dat` payload strictly before `*Header.dat`; coalescing cannot leapfrog headers). Real-console runs confirm **`0.33–0.43 s`** Core 1 pauses (`0.22–0.28 s` in Cemu), and `tools/check_save_integrity.py` verifies **`24 / 24` Murmur3 regions** across all 5 save files (`main.dat` 19/19, `personal.dat` 2/2, `photo_studio_island.dat` 1/1, `postbox.dat` 1/1, `profile.dat` 1/1).

### Audio (`audren:u` → `sndcore2` / AX)
- Dedicated Core 2 audio threads (`ACNHAudrenC2` prio 8, `ACNHAudoutC2` prio 9) drive native Cafe OS `sndcore2` (AX) at 48 kHz (`stale = 0`, 100% voice polyphony including ocean ambience).
- Wave W.4 replaced scalar DSP mixing in `audio_wiiu.c` with an **Espresso Paired-Singles linear resampler** (`0` `xoris`/`lfd`/`stfd`), optimized ADPCM shifts (`mullw 128 -> 86`), first-write PS `mix_store_*` / fused stereo, and 48B `SplitDest`/`ChanRes` dirty bitmasks—cutting Core 2 audio CPU load by **`40–55%`**.
- All **582 / 582 `.bars`** sound banks were baked offline to IMA-ADPCM (`-160.47 MiB` RomFS, eliminating runtime `10 MiB` MEM2 spikes and startup CPU conversion).

### GamePad NFC / amiibo (`nn_nfp`, `runtime/services/nfc_wiiu.c`)
- Clean-room HLE bridge translating Switch `nn::nfp` (`nfp:user` / `IUserManager` / `IUser`) directly onto native Cafe OS **`nn_nfp.rpl`**, enabling retail NTAG215 amiibo figures and cards on the Wii U GamePad across Resident Services, the Campsite, and Harv's Photopia (verified by `tools/test_nfc_amiibo.py`).

### Zero-Idle-Cost `VibrationNode` Rumble Forwarding (`input_wiiu.c`, `time_acc_am.c`)
- Fixed the `wiiu_rumble_side()` handle mask bug (which previously rejected Handheld `0x20` handles) and revived ACNH's **`nn::hid::VibrationNode::Update` (`0x0535cec0`)** graph with a lock-fast idle-skip path (**`< 1 µs` overhead when idle**, fixing the 256-step cap `active = true` edge case) and **0-IPC interception** of `nn::hid::detail::SendVibrationValues` (`0x05350c10`, requiring no `acnh_sdk_0.rpl` rebuild).
- `Lp::Sys::VibrationThread` is pinned to Core 2 (prio 20). Active waveforms drive GamePad **`VPADControlMotor`** via an 8-level 16-bit front-loaded PWM pattern (consistent duty on 120 Hz real hardware and 8×16 ms Cemu, `<= 7.8 Hz` sustain updates, **`0` IPC calls when idle**) and Pro Controller **`WPADControlMotor`** via 50 ms PWM gated by `WPADIsMotorEnabled()`. All 4 HOME/Power/exit paths invoke `wiiu_rumble_release_foreground()` / `wiiu_rumble_shutdown()` so motors can never remain stuck on.

---

## 6. Reliability Engineering Lesson: W.10 / W.10.1 vs W.10.2-safe

The progression from Wave W.9 (`37 min` real Wii U soak, `0` crashes, `18.70 FPS` `MainField`, `23 MiB` free MEM2) through Waves W.10, W.10.1, and W.10.2-safe produced one of the most important operational lessons of the port.

### What Happened in W.10 and W.10.1
Wave W.10 bundled four cleanly scoped user fixes (FXAA 3.11 + `62.5%` DRS, live `MyDesign` strokes, `cBoard` stylus fix, HOME Menu UI canvas persistence) together with aggressive, multi-subsystem performance experiments:
1. **Cafe OS Core 0 Priority Inversion & Cross-Core UI Race**: `UILoad #0` was elevated to **prio `14` on Core 0**—strictly higher than Core 0's frame/render workers (`AcnhRndSmp0 = 15`, `UIJob1 = 15`, `ActorCalcSub1 = 16`)—while `UILoad #1` ran concurrently on Core 2 (`prio 15`), 18 `ldr` workers were boosted during `ui-destroy`, and `AppJobW` received join-boosts. On real hardware, running `UILoadC0` concurrently with `UILoadC2` raced inside `eui::PaneFactory`, while prio-14 preemption disrupted Core 0 frame workers and locking `UILoad` off Core 1's 2 MiB L2 during `LOAD` slowed building-entry transitions by `2.14×`.
2. **Speculative Mid-Draw Memory Churn**: Expanding `mem2-cmdbuf` (`8M -> 9M`) and letting lazy `TEX2D_TIER_XS_EXT` tiers fall through into `wiiu_mem2_alloc()` / `emergency_reclaim()` mid-draw risked reclaiming active shader pointers (`sp` UAF) during `cMyDesignEdit -> cMyDesignList` teardown.
3. **20 Unverified `-O2` RPL Promotions**: Promoting 20 `nn::ui2d`/`eui`/`UIAppMgr`/`cPost` functions across 6 rebuilt `acnh_main_*.rpl` modules widened the blast radius at the exact same time.

Although W.10 posted strong raw FPS on real Wii U (`MainField` `22.03 FPS`, `Indoor` `26.29 FPS`), hardware testing immediately hit a `UILoadC0` DSI crash at `0x02ce3090` exiting `cMyDesignEdit` and long black screens entering buildings. **W.10.1** hotfixed both immediate symptoms (re-serializing `UILoad #0/#1`, blocking lazy `XS_EXT` fallback to `emergency_reclaim()`, unlocking `0x7` affinity in `LOAD` mode, cutting building-entry `3D -> LOAD` lag from `1.43 s` to `0.06 s`), but left the speculative scheduler, memory-churn, and RPL surface tangled together.

### The W.10.2-safe Discipline ("Option A")
Rather than layering more hotfixes onto a speculative diff, **W.10.2-safe** restored engineering ground truth:
- **Archive Every Known-Good & Pre-Rollback Artifact**: Archived W.10.1 (`build/archive/w10_1_pre_rollback/code/`) and W.10.2-safe (`build/archive/w10_2_safe/code/`) and restored all **11 untouched W.9 RPLs** from `build/rpls/` (removing all 20 speculative `-O2` UI promotions while keeping `0x029d81c0` in `NO_DIRECT_CALL`).
- **Preserve the Proven Cafe OS Priority Ladder**: Restored W.9's exact scheduler (`UILoad = 15 @ Core 0`, `ldr = 16`, `fs = 16`, `WORKER_3D_EXIT_DRAWS = 42`, zero prio-14 preemption of Core 0 frame workers, no `ui-destroy` boost or `AppJobW` join-boost).
- **Revert Speculative Churn, Cherry-Pick Only Proven Fixes**: Restored W.9 `mem2-cmdbuf` (`8.0 MiB`) and `FS=32 / VS=384 / GMEM=48` pool caps while keeping strictly the **4 isolated user fixes** (FXAA/DRS, live `MyDesign`, `cBoard` stylus, HOME Menu UI canvas) plus **verified safety invariants** (2-zone HEAD/TAIL `movie_slab` RT allocation, `t22` Dekker/quarantine/`t22_mask_busy_helper_cores()`, Cemu 2.6 `rA=0 lwarx/stwcx.` Dekker, `kernel_notify_stage_loading()`, and `thr+0xb0` lock-bit-0 validation).

### Wave W.10.3-safe: Tent-Exit UI Draw / Worker1 Concurrency Fix
Targeted concurrency hardening eliminated residual Tent-exit races between async UI workers and `eui::Draw` / `UIStageHeap` teardown across five runtime files:
- **`runtime/core/kernel.c`**: Permanently serialized both `UILoad #0` and `UILoad #1` onto a single core in all modes (`0x1` Core 1 in `LOAD`, `0x2` Core 0 in `3D`) and initialized `thread_start()` affinity through `kernel_worker_affinity_for_thread()`, eliminating cross-core `eui::PaneFactory` / `UIStageHeap` races during transitions.
- **`runtime/core/loader.c`**: Added a `WIIU_CORE_MAIN` UI teardown join guard (`t12_eui_calc_join_if_pending()`) in both `ExpHeap::destroyAndGetAllocatableSize` and `~ExpHeap` D2/D0 destructors for `UIStageHeap`, `StageUI`, `Scene`, UI child heaps, `c*`, `PageHolder_*`, and `Layout/` heaps.
- **`runtime/hle/game_hot_hle_t12_sys.c`**: Closed EUI worker publish/drain races (RACE B: seq_cst `xchg`/fence + post-publish re-check and rollback when the EUI frame ends; RACE C: cancel `SIGNALED` slots and bounded spin-yield for `RUNNING`/`TRANS` workers before rebinding `active_mgr`), and gated async `eui::Calc` dispatch on `g_nvn_last_frame_draws >= 180` during transitions.
- **`runtime/hle/game_hot_hle_t30_ui_draw.c`**: Joined pending async `eui::Calc` on `main_cpu` at `agl::lyr::RenderDisplay::draw` (`0x02a27e80`) entry, removed the unsafe `s_t30_eui_draw_st_depth` / `skip_rwlock` bypass so `eui::Screen::Draw` always acquires its `ReadWriteLock`, restored `rt_dispatch` / `x[30]` hygiene in `t30_call`/`t30_tailcall`, and added bounds/vtable/cycle guards in `Pane::Draw` and `LayoutEx::draw`.
- **`runtime/hle/game_hot_hle_t10.c`**: Validated `w8 <= 1`, guest-range `layer`/`lvt`, and `lvt+0x50 == 0x02ab4090` before taking the `0x02a29050` render-job fast path.

### Core Takeaways
1. **Never bundle user-facing bug fixes with speculative scheduler, allocator, or RPL codegen experiments** in the same console build; isolate each performance axis behind a clean archive checkpoint.
2. **Respect Cafe OS's strict Core 0 priority ladder**: `AcnhGx2Owner (10) > AcnhCondTimer/MsC0 (13) > AcnhRndSmp0/UILoad (15) > ActorCalcSub1/ldr (16)`. Letting UI loaders preempt Core 0 frame workers at prio `14`—or splitting non-reentrant `eui::PaneFactory` threads across cores—trades marginal load-screen gains for hard-to-reproduce console crashes.
3. **Validate hardware-sensitive regressions before SD deploy**: Pair TSan/ASan+UBSan SMP suites and 24/24 Murmur3 save checks with the calibrated **Wii U Hardware-Twin** (`tools/wiiu_hardware_twin.py`, `RMSE = 0.611 FPS` across real W.6/W.7/W.8.2/W.9 logs, 10 static+runtime auto-gates) so Espresso L2, barrier, and DDR3 regressions are caught before touching physical hardware.
