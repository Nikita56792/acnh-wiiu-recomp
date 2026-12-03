# acnh-wiiu-recomp

Static recompiler, Cafe OS runtime, native C HLE library, NVN-to-GX2 graphics translator, shader compiler pipeline, and RomFS repack toolchain targeting the Nintendo Wii U (Espresso PowerPC 750CL + Latte R600/R700 GPU) for *Animal Crossing: New Horizons* (Nintendo Switch v1.0.0).

---

## 1. Project Status

**Active R&D (Wave 9 WIP).** This repository contains the source code, static recompilation tooling, HLE implementations, and verification suites only. It is not a finished end-user port.

### Current Performance Measurements (Cemu 2.6)

| Scene | Measured Cemu 2.6 FPS | Notes |
| --- | --- | --- |
| Boot / Loading (`LLoadIsland`) | `57–60 FPS` | Light draw budget; adaptive swap interval |
| Airport (`cDeparture`) | `14.5–20.7 FPS` | Dialogue + interior 3D scene |
| 3D Island (outdoor) | `10–14 FPS` (peak `24.3 FPS`) | Bound by single-threaded `AcnhMain` guest CPU |

- **Primary bottleneck:** Single-threaded `AcnhMain` guest CPU budget on Espresso Core 1 (statically lifted 64-bit AArch64 code executing on a 1.24 GHz in-order 32-bit PowerPC 750CL core).
- **Hardware calibration:** Performance projections for retail Wii U (`tools/wiiu_perf_model.py`) currently rely on an uncalibrated `k_guest` factor. Physical Wii U hardware profiling and calibration are pending.
- **Open issues:** Ongoing graphics diagnostics, descriptor exhaustion under extended Cemu runs, save write verification, and unverified HLE coverage are tracked in [`docs/`](docs/).

---

## 2. Architecture Overview

### 2.1 Static Recompiler (`AArch64 -> C -> PowerPC32 Big-Endian`)
- Lifts **149,716** functions from the Nintendo Switch v1.0.0 NSO binaries (`main` and reachable `sdk`) into C99 compiled with `powerpc-eabi-gcc` (`-mcpu=750 -meabi -mhard-float -Wa,-m750cl -fno-jump-tables -fno-if-conversion -fno-if-conversion2`).
- Split across **13 Cafe OS modules**: `acnh.rpx` (runtime, kernel/IPC, NVN->GX2, services, HLE) + 12 `.rpl` modules (`acnh_rt.rpl`, `acnh_hot_0.rpl`, `acnh_main_0..8.rpl`, `acnh_sdk_0.rpl`).
- **PPC32 register promotion:** Reduces stack spills by **-68.3%** compared to naive struct-backed guest register files, alongside loop-header pre-flush hoisting, 32-bit SP narrowing, and NZCV flag fusion.
- **PGO hot-module placement:** Profile-guided ordering packs the hottest lifted functions into `acnh_hot_0.rpl` (**1.22 MiB** in the Wave 9 baseline), sized to stay resident inside Espresso Core 1's **2 MiB L2 cache**.

### 2.2 Native C HLE & Differential Verification
- **62 native C HLE** implementations across Tiers 1–5 (with Espresso Paired Singles SIMD paths where applicable), plus additional experimental HLE tiers in `runtime/hle/` and `nn::os` synchronization primitives (`LightEvent`, `MessageQueue`, `Event`, `ConditionVariable`, `SdkMutex`).
- **20 `nn::fontll` / AES-128** native C intercepts replacing hot font rasterization/cache lookups and save cryptography paths.
- Verified against the original AArch64 machine code using **Unicorn Engine** differential tests: **10,378 / 10,378** passing cases at **0 ULP** (bit-exact register and guest memory equivalence across integer, IEEE-754 float, and endian-swapped memory paths).

### 2.3 NVN -> Latte GX2 Graphics Translator (Core 0)
- Runs on a dedicated **Core 0** GX2 owner thread consuming a lock-free command FIFO fed by `AcnhMain` on Core 1.
- Offline **Maxwell -> GLSL -> CafeGLSL -> R600/Latte** shader pipeline (`tools/shaders/`) covering **4,299** translated shader programs, audited by `r600_audit.py` for stack depth, `r123` collisions, and unsafe `VFETCH` patterns.
- **GX2 optimizations:** **-90%** reduction in redundant `GX2Invalidate` flushes, zero-copy 3-slot UBO ring, lazy render-target binding with value-copied color/depth buffer state, and **MEM1 eDRAM** allocation for primary render targets and the **768×768 D16+HiZ** shadow map (`fb=0`).
- **Resolution & sharpening:** 3D-only dynamic resolution scaling (DRS) paired with Luma AMD Contrast Adaptive Sharpening (CAS), while keeping 2D UI compositing at native **720p**.

### 2.4 Audio & RomFS Asset Pipeline
- **Audio (`runtime/services/audio_wiiu.c`):** Translates Switch `audren:u` / `audout:u` (PCM16/ADPCM voices, submixes, `SNDI` effects) to Cafe OS `sndcore2` (AX DSP) at **48 kHz** stereo for both TV and DRC (GamePad), pinned to Core 2.
- **RomFS Repack (`tools/assets/`):** Transcodes Switch ASTC and BC7 textures to Latte-native **BC1–BC5** formats, strips Maxwell microcode, and packs RomFS into **WLZ4** (`WRFX v2`) archives capped at `<= 1.6 GiB` per `.pak` for Cafe OS filesystem limits, reducing total RomFS size from **6.3 GB to 3.4 GB**.

---

## 3. Repository Layout

```text
.
├── Makefile                    # Wii U Cafe OS build (build/acnh.rpx, build/acnh_rt.rpl, build/acnh_rt.def)
├── Makefile.host               # Native host headless runner (build/acnh_host, null NVN backend)
├── runtime/
│   ├── core/                   # Cafe OS entrypoint, 3-core scheduler, guest memory loader, dispatch, SIMD/atomics
│   ├── hle/                    # Native C HLE packs (game_hot_hle*.c), fontll, nn::os, perf hooks, input/VI/movie
│   ├── include/                # Runtime, CPU state, endian-safe guest memory, HLE, and SIMD headers
│   ├── nvn/                    # Switch NVN API frontend + gx2/ Latte GX2 replay, texture, and shader backend
│   └── services/               # Cafe OS service bridges (audio_wiiu, fs_wiiu, time/acc/am, net stubs)
├── tools/
│   ├── recomp/                 # AArch64 -> C static recompiler (gen.py, lifter.py, simd_c.py, rpl_pack.py, nso.py)
│   ├── shaders/                # Maxwell -> GLSL -> R600/Latte translator, CB1 packer, and r600_audit.py
│   ├── assets/                 # RomFS texture transcoding (ASTC/BC7 -> BC1-BC5), WLZ4 index builder, movie conversion
│   ├── packaging/              # Wii U title staging, NUSPacker WUP packaging, Cemu automation, XML templates
│   ├── wiiu_perf_model.py      # Cemu -> retail Wii U SoC performance and MEM2 budget estimator
│   └── test_*.py               # Unicorn ARM64-vs-C differential tests and runtime unit tests
└── docs/                       # Architecture notes, diagnostics, postmortems, and workflow logs
```

---

## 4. How to Build & Run the Pipeline

### Prerequisites
- A **legally dumped** copy of *Animal Crossing: New Horizons* **v1.0.0** (decrypted Switch ExeFS `main`/`sdk` NSOs and RomFS). No game data, keys, or Nintendo binaries are included in this repository.
- **devkitPro** (`devkitPPC`, `wut`, `elf2rpl`, `rplexportgen`, `rplimportgen`, `readrpl`) and PPC/Wii U portlibs (`lz4`, `zstd`, `zlib`).
- **CafeGLSL** (`glslcompiler`) for compiling translated GLSL shaders into Latte `.gsh` binaries.
- **Python 3.11+** with `capstone`, `unicorn`, `lz4`, `zstandard`, and `Pillow` (for recompilation, asset conversion, and Unicorn differential testing).
- Host C compiler (`clang` or `gcc`) for `tools/assets/texdecode_cli.c`, `tools/shaders/maxwell_cli.c`, and `Makefile.host`.

### 1. Build the Wii U Runtime (`acnh.rpx` + `acnh_rt.rpl`)

```bash
export DEVKITPRO=/opt/devkitpro
make -j$(nproc) all
make verify
```

Outputs `build/acnh.rpx`, `build/acnh_rt.rpl`, and `build/acnh_rt.def` (checked for zero strong undefined symbols).

### 2. Recompile Switch NSOs into Wii U RPL Modules

Point `MAIN_NSO` and `SDK_NSO` to your decrypted Switch v1.0.0 ExeFS binaries:

```bash
python3 tools/recomp/gen.py main "$MAIN_NSO" auto build/gen_turbo/main --rpl-split 9 --hot-rpl
python3 tools/recomp/gen.py sdk  "$SDK_NSO"  auto build/gen_turbo/sdk  --hle tools/recomp/hle_symbols_wiiu.txt

# Compile generated C chunks into Cafe OS RPL modules (example for hot_0, main_0..8, sdk_0)
python3 tools/recomp/rpl_pack.py \
  --part hot_0 --rpl-name acnh_hot_0 \
  --src-dir build/gen_turbo/main/hot_0 \
  --out-dir build/obj_turbo/hot_0 \
  --rpl-out build/rpls/acnh_hot_0.rpl \
  --include runtime/include \
  --rt-import-def build/acnh_rt.def -j 8
```

### 3. Translate & Audit Shaders + Convert RomFS Assets

```bash
# Build host texture decoder helper
cc -O2 tools/assets/texdecode_cli.c -o tools/assets/texdecode_cli

# Translate Maxwell shaders -> GLSL -> Latte .gsh and run static R600 audit
python3 tools/shaders/maxwell_to_latte.py --romfs "$ROMFS_DIR" --compiler "$CAFEGLSL_BIN" --out build/shaders
python3 tools/shaders/r600_audit.py build/shaders/wiiu_shaders.pak

# Transcode textures (ASTC/BC7 -> BC1-BC5) and build WLZ4/WRFX v2 RomFS archives
python3 tools/assets/convert_romfs.py "$ROMFS_DIR" build/romfs_wiiu
python3 tools/assets/build_romfs_index.py build/romfs_wiiu build/romfs_pak
```

### 4. Host Headless Build (Optional)

```bash
make -f Makefile.host -j$(nproc)
./build/acnh_host --max-frames 300 build/title/content
```

### 5. Run Unicorn Differential HLE Verification

Each `tools/test_game_hot_hle*.py` and `tools/test_fontll_hle.py` script compiles the corresponding C HLE module on the host, executes the original AArch64 function in Unicorn Engine from your local v1.0.0 NSO dump, and verifies 0-ULP register and memory equivalence:

```bash
python3 tools/test_game_hot_hle.py
python3 tools/test_game_hot_hle_t5.py
python3 tools/test_fontll_hle.py
python3 tools/test_acnh_perf_hooks.py
```

---

## 5. Known Bottlenecks & Legal Notice

### Known Bottlenecks
1. **Single-threaded `AcnhMain` CPU saturation (Core 1):** While Latte GPU, Core 0 GX2 replay, MEM1 eDRAM (`fb=0`), and retail 864 MiB MEM2 budgets have been tuned toward 30 FPS targets, Core 1 guest CPU execution in dense 3D island scenes remains the limiting factor and has a flat profile across remaining non-HLE functions.
2. **Physical Wii U calibration:** Real-console Espresso L2 cache behavior, memory bandwidth, and thermal/clock behavior have not yet been measured end-to-end to replace the estimated Cemu-to-Wii-U scaling model.
3. **Rendering & stability WIP:** Known UI mask jitter, Cemu descriptor exhaustion on long sessions, and unverified save-write integrity remain open (see [`docs/STATUS_2026-12-01.md`](docs/STATUS_2026-12-01.md)).

### Legal Notice
This project is an independent reverse-engineering and static-recompilation research effort. It is not affiliated with, endorsed by, or sponsored by Nintendo Co., Ltd.

- This repository contains **zero** copyrighted Nintendo code, game assets, shaders, textures, audio, save files, or decryption keys.
- Building or running the recompiled output requires a legally obtained copy of *Animal Crossing: New Horizons* (Nintendo Switch v1.0.0) dumped from your own hardware, along with your own Wii U console keys if packaging WUP installers.

## License

Released under the **GNU General Public License v3.0** — see [LICENSE](LICENSE).

This software is provided **"AS IS"**, without warranty of any kind, express or implied. The entire risk as to the quality, performance, and use of the software is with you (see Sections 15–16 of [LICENSE](LICENSE)).
