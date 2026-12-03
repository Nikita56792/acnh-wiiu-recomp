# Карта нагрузки Real Wii U SoC и инженерный анализ GPU-оффлоада (`acnh-wiiu`)

**Дата:** 1 декабря 2026  
**База измерений:**
- Прогон Волны 26 (Cemu 2.6, retail-арена `728 MiB`, `DAY1_FREE_ROAM` + `cTitle` + `2D UI`): [acnh_wiiu.log](../build/diagnostics/w26_final_soak/acnh_wiiu.log)
- Калибровка на физической консоли Nintendo Wii U (Espresso `1.243 GHz` + Latte `550 MHz`, `855 MiB` retail MEM2): [real_wiiu_boot4.log](../build/real_wiiu_boot4.log), [real_wiiu_boot6.log](../build/real_wiiu_boot6.log), [real_wiiu_boot7.log](../build/real_wiiu_boot7.log)
- Калиброванная аналитическая модель производительности: [tools/wiiu_perf_model.py](../tools/wiiu_perf_model.py)
- Актуальный рантайм: [gx2_device.c](../runtime/nvn/gx2/gx2_device.c), [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c), [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c), [gx2_shaders.c](../runtime/nvn/gx2/gx2_shaders.c), [gx2_compute_fb.c](../runtime/nvn/gx2/gx2_compute_fb.c), [gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h), [kernel.c](../runtime/core/kernel.c), [main_wiiu.c](../runtime/core/main_wiiu.c), [audio_wiiu.c](../runtime/services/audio_wiiu.c), [fs_wiiu.c](../runtime/services/fs_wiiu.c), [game_hot_hle_t12_sys.c](../runtime/hle/game_hot_hle_t12_sys.c), [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c).

---

## Краткое резюме (Executive Summary)

1. **Главное узкое место на реальной Wii U сейчас — Espresso CPU Core 1 (игровой поток `AcnhMain`), на втором месте — Core 0 (`AcnhGx2Owner` GX2-реплей):**
   - В агрегированной 3D-медиане острова (`Playable Outdoor Island`, `2,319` draws, `49` passes, `RP=22`, [wiiu_perf_model.py](../tools/wiiu_perf_model.py)): **Core 1 = `55.0 ms`** (`+25.0 ms` сверх целевого потолка `30.0 ms`), **Core 0 = `40.7 ms`** (`+10.7 ms` сверх `30.0 ms` при `k_rep=9.5x`), **Latte GPU = `21.3 ms`** (`-6.7 ms` ниже потолка `28.0 ms`).
   - В пиковом живом геймплее **`DAY1_FREE_ROAM`** (`cMainFieldPlayerHouse`, t = `78..105 s`, медиана `2,613` draws, пик `2,912` draws): **Core 1 = `69.8 ms`** (`50.25 ms` в Cemu), **Core 0 = `42.8 ms`** (`4.50 ms` в Cemu), **Latte GPU = `23.1–24.8 ms`**.
2. **Где реально есть свободные ресурсы на SoC:**
   - **Espresso Core 2** (загружен лишь на `~25–45%` вне коротких барьеров `amc`/`jq`; `ACNHAudrenC2` занимает `~2 ms`, `ACNHSaveC2` — эпизодически).
   - **Espresso Paired Singles (`PS0`/`PS1`, 2×FP32 SIMD)** на всех 3 ядрах (сейчас задействованы только в `t5`/`t6`, простаивают в `t17`/`t20`/`t23`/`t24`/`t25`).
   - **Нативная MEM2:** после оптимизаций W26 (`cmdbuf` + MEM1 reclaim + `728 MiB` арена) свободно **`+40..+57 MiB`** на Retail `855M` / Aroma `850M`.
   - **Audio DSP (96 MHz)** и **H.264 UVD** почти не загружены (но UVD не программируем для GPGPU, а AX DSP используется лишь 2 стерео-голосами вывода).
   - **Latte GPU (`550 MHz`) НЕ простаивает на 90%!** На острове в `1024×576` он уже занят на **`64–74%`** от `33.3 ms` (`21.3–24.8 ms`), оставляя **`~3.2–6.7 ms`** чистого запаса до целевого потолка `28.0 ms` (и `~8.5–12.0 ms` до жёсткого `33.3 ms`).
3. **Ответ по GPU-оффлоаду (перенос работы с CPU на Latte GPU через свои шейдеры / GX2):**
   - **Классический GPGPU-перенос игровой логики/физики/костей (`calcMtx`, `hclSimulateOperator`, `calcWindSway`) на Latte GPU НЕ ОКУПАЕТСЯ и ВРЕДЕН:** у GX2 нет Compute Shaders, любое чтение результата обратно на CPU (readback) вносит stall `20–33 ms` (убивая 3-стадийный конвейер `Core 1 || Core 0 || Latte`), а лишние GPU-пасы напрямую догружают **Core 0 (`rep_ms`)** и **PM4 Command Processor**, который и так съедает `8.5–9.7 ms` при `2,319–2,849` draws.
   - **Единственный GPU-оффлоад с гарантированно высоким ROI и нулевым риском для графики/стабильности — аппаратный Little-Endian fetch на Latte (`SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP = 0` и `GX2_ENDIAN_SWAP_NONE`) вместо CPU byte-swap (`copy_le32_to_be32` / `vbo_swap_fields`) в [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c)** (на реальной консоли Wii U это полностью отключает своп `Tex2dPool` и VBO на Core 0 ценой `0.0 ms` на GPU!), плюс замена мелких `GX2ClearColor` на 1-треугольный clear без сброса `GX2ContextState`.
   - **Для разгрузки Core 1 (`55–70 ms → ≤30 ms`) главный рычаг — не GPU, а CPU:** (а) диагностика и реальная активация `t22-smp` (в `w26_final_soak` зафиксировано `fanouts=0, serial_fb=0`!), (б) Paired Singles в горячих C HLE (`t17/t20/t23/t24/t25`), (в) вынос остатка `amc`/`jq` на Core 2 и (г) сокращение числа draw calls (`2,319–2,849 → ≤1,100`) через безпотерьный батчинг/инстансинг, что одновременно разгрузит **Core 1, Core 0 и Latte PM4**.

---

## 1. Полная карта нагрузки, задержек и свободных ресурсов всех блоков Real Wii U SoC

### 1.1. Сводная таблица по всем блокам SoC (3 ключевых профиля нагрузки)

Расчёты на реальную консоль приведены по калиброванным множителям [tools/wiiu_perf_model.py](../tools/wiiu_perf_model.py) из [real_wiiu_boot4..7.log](../build/real_wiiu_boot7.log):
- Core 1 (`AcnhMain`): `k_guest = 1.35x` (остров / 3D `cTitle`) и `1.25x` (`2D UI`), плюс `+2.0 ms` аппаратного AX-bus floor;
- Core 0 (`AcnhGx2Owner`): `k_rep = 9.50x` (текущее значение с полными инвалидациями; в скобках приведено `6.0x` после оптимизации реплея/zero-swap);
- Latte GPU (`550 MHz`): профиль **`Agent 7 Optimized`** @ `1024×576` (`drs=100%`, среднее Structural + Analytical).

| Блок Wii U SoC | Аппаратная спецификация | `DAY1_FREE_ROAM` (`cMainFieldPlayerHouse`, ~2,613 drw, 49 pass) | `cTitle` 3D / медиана острова (~2,319 drw, 49–61 pass) | `2D UI` (steady `cGrowUp`/`cTitle`, ~93 drw, 54 pass) | Целевой бюджет (30 FPS) | Свободный запас / Статус |
|---|---|---|---|---|---|---|
| **Espresso Core 1** (`AcnhMain`) | PPC 750CL `1.243 GHz`, **2 MiB L2**, 32+32 KiB L1 | **`69.8 ms`** (`50.25 ms` Cemu) — **233% бюджета** | **`55.0 ms`** (`39.3 ms` Cemu) — **183% бюджета** | **`6.4 ms`** (`3.52 ms` Cemu) — **21%** | `≤ 30.0 ms` | **Жёсткий перегруз (`+25..+40 ms`)**, главный ботлнек |
| **Espresso Core 0** (`AcnhGx2Owner` + OS/IPC) | PPC 750CL `1.243 GHz`, **512 KiB L2**, 32+32 KiB L1 | **`42.8 ms`** (`4.50 ms` Cemu; `27.0 ms` @ `6x`) | **`40.7 ms`** (`4.28 ms` Cemu; `25.7 ms` @ `6x`) | **`16.9 ms`** (`1.78 ms` Cemu; всплеск `46.4 ms` при смене сцены) | `≤ 30.0 ms` | **Перегруз (`+10.7..+12.8 ms`)** в 3D; при `k_rep=6x` входит в бюджет |
| **Espresso Core 2** (`AX` + `Worker` + `Save`) | PPC 750CL `1.243 GHz`, **512 KiB L2**, 32+32 KiB L1 | **`~14–22 ms`** (активен в `amc`/`jq` + `~2 ms` AX) | **`~10–16 ms`** (активен в `amc`/`jq` + `~2 ms` AX) | **`~5–8 ms`** (`jq` + `~2 ms` AX) | `≤ 30.0 ms` | **Свободно `~35–65%`** (`10–18 ms`/кадр); лучший CPU-резерв |
| **Espresso Paired Singles** (SIMD 2×FP32) | 32×(PS0, PS1) на ядро, 1 `ps_madd`/такт | Используется только в `t5`/`t6` (`<15%` hot FP) | `<15%` hot FP | `<5%` | — | **Свободно `>85%`** потенциала в `t17`/`t20`/`t23`/`t24`/`t25` |
| **MEM1 (eDRAM)** | **32 MiB** на кристалле, **`~35 GB/s`** | Занято `~29.6 MiB`, **`3,205 KiB` свободно** (`fb=0`) | Занято `~29.6 MiB`, **`3,214 KiB` свободно** (`fb=0`) | Занято `~29.7 MiB`, **`3,080 KiB` свободно** (`fb=0`) | `≥ 512 KiB` free, `fb=0` | **~90% занято** (оптимально утилизировано, без проливов в MEM2) |
| **MEM2 (DDR3-1600)** | **2 GiB** всего (`1 GiB` app: **`855M` Retail / `850M` Aroma**), **`~12.8 GB/s`** | Арена `728M` + native `~82–93M` → **`+40..+57 MiB` свободно** | Арена `728M` + native `~82–93M` → **`+40..+57 MiB` свободно** | **`+55..+70 MiB` свободно** | `≥ 25M` Retail / `≥ 20M` Aroma | **PASS с хорошим запасом** (`+40..+57 MiB` на консоли) |
| **Latte GPU** (R700 / TeraScale 2) | **`550 MHz`**, 320 VLIW5 ALU (64×5), 16 TMU, 8 ROP (4 eff) | **`23.1–24.8 ms`** (`69–74%` от `33.3 ms`) | **`21.3 ms`** (`64%` от `33.3 ms`; `23.1 ms` с тенями) | **`4.9 ms`** (`15%` от `33.3 ms`) | `≤ 28.0 ms` (потолок `33.3 ms`) | **Умеренный запас: `3.2–6.7 ms` до `28 ms`** (`8.5–12.0 ms` до `33.3 ms`) |
| **Audio DSP (`sndcore2 AX`)** | **96 MHz** 16-bit DSP + DMA | 2 AX-голоса (L+R 48 kHz), 10–11 sw-голосов `audren`, `ax_cur_delta=479,952` | 10–11 sw-голосов, `0` underruns | 1–2 sw-голоса | `0` underruns | **DSP свободен на `>90%`** (микс и ADPCM идут на CPU Core 2) |
| **Starbuck IOP + IOS-FS + AES/SHA HW** | ARM926EJ-S + DMA/FSA + HW AES/SHA | Потоковый I/O минимален в steady; пики при смене зоны/сейве (`5.4–7.6 MB/s`, `10 ms/rd`) | То же; сейв `save_ms ≈ 15–27 ms`/запись (sw AES-CTR) | Загрузки сцен (`38–40 s` на MLC/SD при 30 Hz VSync) | `< 60 s` boot | **В 3D-геймплее почти простаивает**; HW AES недоступен из Cafe OS напрямую |
| **H.264 HW Decoder (UVD)** | `h264.rpl` аппаратный декодер NV12 | `0%` (простаивает) | `0%` (простаивает) | Только `OpeningMovie.h264` | — | **100% свободен в игре**, но fixed-function (непригоден для GPGPU) |
| **DRC GamePad H.264 Encoder** | Аппаратный кодер `854×480` Wi-Fi | Постоянный 60 Hz scanout (`1` `GX2CopyColorBufferToScanBuffer`) | То же | То же | — | Автономный fixed-function блок, на CPU/ALU не влияет |

---

### 1.2. Espresso CPU: детальный разбор по 3 ядрам (`Core 0`, `Core 1`, `Core 2`)

В [runtime/core/kernel.c](../runtime/core/kernel.c#L655-L769) зафиксировано отображение гостевых ядер Switch на физические ядра Wii U Espresso и строгая приоритетная иерархия Cafe OS (меньше число = выше приоритет):
- `Switch Core 0 → WIIU_CORE_MAIN` (**Core 1**, `2 MiB` L2): `AcnhMain` (`prio 14`).
- `Switch Core 1 → WIIU_CORE_AUX` (**Core 0**, `512 KiB` L2): `AcnhGx2Owner` (`prio 10`), `AcnhCondTimer` (`prio 13`), `AcnhProfSampler` (`prio 15`), `AcnhLogWriter` (`prio 29`).
- `Switch Core 2 → WIIU_CORE_IO` (**Core 2**, `512 KiB` L2): `ACNHAudrenC2` (`prio 11`), `ACNHAudoutC2` (`prio 12`), `ACNHSaveC2` (`prio 27`).
- Игровые воркеры (`ActorCalcSub*`, `sead::Worker*`, `AppJobMgr`, `UIJob`): в 3D-режиме (`draws >= 60`) получают маску **`0x7` (все 3 ядра)** с приоритетами `17..19` (строго ниже `AcnhGx2Owner=10`, аудио `11..12`, `AcnhMain=14`, PI-потолка `16`), а фоновые потоки (`sw_prio >= 49`) прибиты к **`0x6` (Core 0 + Core 2)** на приоритетах `22..27`, чтобы не загрязнять `2 MiB` L2 Core 1.

#### Core 0 (`512 KiB` L2) — GX2-реплей, Cafe OS IPC и вспомогательные воркеры
- **Основная нагрузка:** выделенный владелец графики `AcnhGx2Owner` (`prio 10`, [gx2_device.c](../runtime/nvn/gx2/gx2_device.c#L591-L630)) в асинхронном конвейере FIFO на 1 кадр.
  - В `w26_final_soak` на `DAY1_FREE_ROAM`: `rep_ms = 4.50 ms` (Cemu) → на реальной Wii U при калиброванном `k_rep = 9.5x`: **`42.8 ms`** (`+12.8 ms` сверх `30.0 ms`).
  - В медиане острова (`2,319` draws): `rep_ms = 4.28–4.42 ms` (Cemu) → **`40.7–42.0 ms`** на Real Wii U.
  - В `2D UI` (steady, `93` draws, `54` passes): `rep_ms = 1.78 ms` → **`16.9 ms`** (всплески до `rep=4.9–7.95 ms` при смене сцены, например `cTitle@44.37s`, дают `46.4 ms`, а на ранней сборке `real_wiiu_boot4/6.log` 2D-меню держалось на `31.6–32.5 ms`).
- **Что именно съедает `rep_ms` на Core 0 (реальный PPC32):**
  1. **Повторный реплей `2,319–2,912` draw calls и `49–61` render passes** с вызовами `gx2.rpl` (PM4-пакеты), сбросом `GX2ContextState` после `GX2Clear*`/`GX2CopySurface*` ([gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h#L207-L219)).
  2. **Побайтовый LE32→BE32 своп на CPU (`copy_le32_to_be32` через `lwbrx` + sentinel-строка `fill_tex2d_sentinel_row`)** для всех `Tex2dPool` (`cb0`/`fs_tex2d`/`vs_tex2d`/`gmem_tex2d`) и **`vbo_swap_fields()`** для части VBO ([gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L3642-L3701), [L4104-L4160](../runtime/nvn/gx2/gx2_replay.c#L4104-L4160), [L6219-L6277](../runtime/nvn/gx2/gx2_replay.c#L6219-L6277)).
  3. **Инвалидации кэша `GX2Invalidate(CPU | ...)`** в `ubo_ring_flush_dirty()` и `tex2d_pool_flush_dirty()` + промахи `512 KiB` L2 при чтении гостевых буферов.
- **Совместная работа с `t12` и `t22` на Core 0:**
  - В [game_hot_hle_t12_sys.c](../runtime/hle/game_hot_hle_t12_sys.c#L1490-L1590) реализован **GX2-aware double-ended LPT back-claiming**: пока Core 1 и Core 2 забирают тяжёлых акторов с головы массива (`front`), Core 0 берёт лёгких акторов строго по `1` штуке с хвоста (`back`, `batch=1`) — чтобы прерывание со стороны `AcnhGx2Owner` (`prio 10`) никогда не «замораживало» пачку из 4 тяжёлых акторов на барьере. Спин-ожидание на Core 0 ограничено **`25 мкс`** и мгновенно прерывается при `g_gx2_replaying != 0`.
  - В `t22` (`AcnhRndSmp1`, [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c#L744-L764)) действует аналогичный лимит `25 мкс` + мгновенный abort по `g_gx2_replaying`.
- **Сколько свободно на Core 0:** в 3D-сценах на реальной Wii U **при `k_rep = 9.5x` Core 0 НЕ имеет свободного запаса** (`40.7–42.8 ms` > `33.3 ms`). Свободный ресурс (`~6–10 ms`/кадр) появится на Core 0 только после снижения `rep_ms` до `k_rep ≈ 5.5–6.0x` (см. раздел 2.2.5 — аппаратный LE zero-swap на Latte + снижение `draws`).

#### Core 1 (`2 MiB` L2) — `AcnhMain`, фазовая разбивка и скрытый баг `t22-smp`
- **Пофазная разбивка `AcnhMain` по реальным логам `[phase]` в [w26_final_soak/acnh_wiiu.log](../build/diagnostics/w26_final_soak/acnh_wiiu.log):**

| Фаза кадра `[phase]` | `DAY1_FREE_ROAM` (`78..105s`, Cemu ms) | Проекция Real Wii U (`×1.35`, ms) | `cTitle` 3D (`138..156s`, Cemu ms) | Проекция Real Wii U (`×1.35`, ms) | `2D UI` (`113..126s`, Cemu ms) | Что исполняется |
|---|---:|---:|---:|---:|---:|---|
| `amc` (всего `ActorMultiCalc`) | **`28.98`** | **`39.1`** | **`16.59`** | **`22.4`** | `0.53` | Параллельный цикл акторов (`p0 + p1 + p23 + lst`) |
| ↳ `p0` (Phase 0, 3-core SMP) | `1.63` | `2.2` | `1.38` | `1.9` | `0.18` | Пре-обновление акторов |
| ↳ `p1` (Phase 1, serial на Core 1) | **`9.73`** | **`13.1`** | **`4.85`** | **`6.5`** | `0.04` | Последовательная логика, AI, игрок, камера, `FieldObj` |
| ↳ `p23` (Phase 2+3, 3-core LPT) | **`17.27`** | **`23.3`** | **`10.29`** | **`13.9`** | `0.29` | Скелеты (`calcMtx`), физика, ткань (`hclSimulateOperator`), рендер-подготовка |
| ↳ *в т.ч. `grp` (групп. батчи) / `bar` (барьеры)* | `5.96 / 1.15` | `8.0 / 1.6` | `0.69 / 0.73` | `0.9 / 1.0` | `0.00 / 0.07` | Пакетные проходы и ожидание на барьерах |
| `jq` (`FixedSizeJobQueue` / `WorkerMgr`) | **`8.32`** | **`11.2`** | **`9.48`** | **`12.8`** | `6.17` | Граф сцены, `ModelScene::calc`, очереди рендера и UI-джобы |
| `eui` (Layout / 2D HUD / шрифты) | `1.60` | `2.2` | `1.81` | `2.4` | `1.83` | `nw::lyt`, HUD-часы, текст |
| `other` (остаток `cpu_work - (amc+jq+eui)`) | **`11.35`** | **`15.3`** | **`11.39`** | **`15.4`** | `~0.0` | `DisplayList` запись/сортировка (`HeapSort`), NVN submit, ОС/системные тики |
| **AX Audio bus floor (Real HW)** | — | **`+2.0`** | — | **`+2.0`** | — | Постоянный системный пол на шине реальной Wii U (`real_wiiu_boot4..7`) |
| **ИТОГО Core 1** | **`50.25 ms`** | **`69.8 ms`** | **`39.27 ms`** | **`55.0 ms`** | **`3.52 → 6.4 ms`** | **Потолок `30.0 ms` превышен на `+25.0..+39.8 ms`** |

- **L1I / L2 footprint кода на Core 1:**
  - Весь модуль `acnh_hot_0.rpl` (`4,369` функций `0x010001c0..0x03211450`, файл `5.7 MiB`) имеет секцию `.text = 0x4fb170` (**`4.98 MiB`**).
  - Горячее ядро **`t0 + t1` ≈ `1.71 MiB`** (с учётом исключения 45 чистых HLE-замен Tier-23 через `EXCLUDE_FROM_HOT_EMIT` в W26) целиком помещается в **`2 MiB` L2-кэш Core 1**, оставляя `~290 KiB` под горячие структуры `Cpu`, `dcache`, стек и `ActorMultiCalc`-списки.
  - Напротив, L1I (`32 KiB` на ядро) постоянно вымывается на широких графах `p1`/`p23`/`jq` — именно поэтому каждый перевод горячей функции из рекомпилированного C-кода в компактный нативный C HLE даёт двойной эффект (меньше инструкций + выше hit-rate L1I).
- **Критическая находка в логе `w26_final_soak` по `t22-smp`:**
  - На всём протяжении 166-секундного прогона (`f=300..3600`) все 12 дампов телеметрии выдали:
    ```
    [t22-smp] f=3300 fanouts=0 step_waves=0 dm_waves=0 helper_work=0 helper_methods=0 (c0=0 c1=0 c2=0) serial_fb=0
    ```
  - В [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c#L1798-L1973) любой отказ внутри `t22_try_fanout_render_steps()` увеличивает `stat_serial_fb`. Поскольку **`fanouts=0` И `serial_fb=0` одновременно**, функция `t22_try_fanout_render_steps()` **ни разу не вызывалась**! Причина — либо флаг `(dflags0 >> 12) & 1 == 0` (`alloc_dl == 0` в `RenderDisplay+0x710`, режим `"All"` вместо per-step DisplayList на строке [L2170](../runtime/hle/game_hot_hle_t22_render_smp.c#L2170)), либо вызов записи шагов слоя идёт через альтернативный вход (`drawLayerSub` / неперехваченную точку), минуя `0x02a282f0`/`0x02a27fe0`.
  - **Оценка эффекта активации `t22-smp`:** сейчас `jq` (`8.3–9.5 ms` Cemu = `11.2–12.8 ms` Wii U) + `other` (`~11.4 ms` Cemu = `15.4 ms` Wii U, из которых ~`60%` — запись DisplayList слоёв `Layer3D`) исполняются преимущественно на одном ядре. Реальный запуск 2–3-ядерного fan-out `Layer3D` на Core 1 + Core 2 (+ Core 0 в паузах GX2) снимет с Core 1 примерно **`4–7 ms` на Cemu (`5.5–9.5 ms` на Real Wii U)** без единой потери качества!

#### Core 2 (`512 KiB` L2) — Audio, Save, `sead::Worker`, задержки пробуждения
- **Состав потоков на Core 2:**
  1. `ACNHAudrenC2` (`prio 11`) / `ACNHAudoutC2` (`prio 12`, [audio_wiiu.c](../runtime/services/audio_wiiu.c)): софтовый микшер `audren:u` (48 kHz, `240` сэмплов/5 мс, декодирование 4-bit Nintendo DSP-ADPCM + biquad + splitters → стерео-кольцо `AX_RING_SAMPLES = 4096`). В `w26_final_soak` активно `10–11` голосов (`effects=12`, `split_dests=38..47`), реальная загрузка Core 2 — **`~1.5–2.5 ms/кадр` (`5–8%` ядра)**, `ax_cur_delta = 479,952..480,096` за 10 с (`48,000 Hz ± 0.02%`, ноль underrun).
  2. `sead::Worker` / `ActorCalcSub*` (`prio 17`, [kernel.c](../runtime/core/kernel.c#L754)): работают параллельно с Core 1 на фазах `p0`, `p23` и `jq`.
  3. `AcnhRndSmp2` (`t22` helper, [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c#L917)): приоритет выше `sead::Worker` (мгновенно вытесняет его idle-спин `< 1 мкс`), но в `w26_final_soak` простаивал (`c2=0`).
  4. Растеризация шрифтов `ScalableFont::UpdateTextureCache` (`0x029076f0`) и `ACNHSaveC2` (`prio 27`, асинхронный сброс `f->buf` на NAND/SD) — эпизодическая нагрузка.
- **Свободный запас Core 2:** пока Core 1 исполняет последовательную **`p1` (`13.1 ms` Wii U)**, **`eui` (`2.2 ms`)**, **`other` (`15.3 ms`)** и переходы между барьерами, **Core 2 простаивает `~10–18 ms` каждый кадр (`35–60%` времени кадра)**! Это главный незадействованный вычислительный ресурс всей консоли.
- **Реальные задержки пробуждения на Espresso (`OSWaitCond`/`OSSignalCond` vs spin-latch):**
  - Классический путь через `wiiu_cond_signal()` → `OSSignalCond()` / `OSWakeupThread()` в [wiiu_platform.c](../runtime/core/wiiu_platform.c#L1217-L1444) требует захвата мьютекса (`OSLockMutex`), межъядерного IPI-прерывания (Cafe OS scheduler interrupt) и переключения контекста: на реальном Espresso `1.243 GHz` это стоит **`~15–40 мкс`** на пробуждение (а с таймаутом `wiiu_cond_timedwait_ns` дополнительно будит поток `AcnhCondTimer` на Core 0!). При 20–40 мелких барьерах за кадр это превращается в `0.6–1.5 ms` чистых потерь.
  - Внедрённый в Wave 25 **read-only spin-latch** ([game_hot_hle_t12_sys.c](../runtime/hle/game_hot_hle_t12_sys.c#L1029-L1045), [L1141-L1225](../runtime/hle/game_hot_hle_t12_sys.c#L1141-L1225) и [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c#L730-L765)) держит Core 2 в простом `lwz`-опросе (без `lwarx` и без засорения шины когерентности!) на `120–300 мкс` (Core 1: `200 мкс`, Core 0: `25 мкс` с abort по `g_gx2_replaying`). Задержка передачи работы падает с `15–40 мкс` до **`< 1 мкс`**, что уже удержало `bar` в пределах `0.73–1.15 ms` (в Cemu) на весь `ActorMultiCalc`.

---

### 1.3. Память (MEM1, MEM2, кэши L1/L2 и шины)

#### MEM1 (`32 MiB` eDRAM на кристалле, пропускная способность `~35 GB/s`)
- **Текущее состояние (`w26_final_soak`):**
  - На старте доступно `31 MiB` (`33,550,232 B`).
  - После фикса W26 в [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c#L403-L493) (`mem1_has_room(need_contig, need_total, align)` + вытеснение отработанных `s_rt_recycle` + вынос `tv_cb`/`tv_db` в MEM2, освободивший `4.3 MiB` eDRAM) все основные 3D RenderTarget'ы и HiZ (`Tier 1`, `Tier 2` с запасом `+3.0 MiB`, `Tier 3 ≤ 6 MiB` с запасом `+4.5 MiB`) стабильно живут в MEM1.
  - Измеренный минимум свободной MEM1: **`3,080 KiB`** (`~3.0 MiB` из `32 MiB` = **~90.6% эффективной утилизации**), переливов RT в медленную MEM2: **`fb = 0`** (для сравнения: в раннем `real_wiiu_boot4/6.log` было `min=305 KiB` и `fb=3`, что обрушивало fillrate Latte).
- **Свободный ресурс MEM1:** оставшиеся `~3.0 MiB` — это **неприкосновенный буфер против фрагментации** для `Tier 2/3` RT. Размещать в MEM1 дополнительные буферы для GPU-оффлоада **нельзя** — любой пролив основного HDR/G-Buffer/Depth RT в MEM2 (`12.8 GB/s` вместо `35 GB/s`, почти `3×` потеря ПСП!) мгновенно съест весь запас GPU.

#### MEM2 (`2 GiB` DDR3-1600, `~12.8 GB/s`; приложению доступно `~855 MiB` Retail / `~850 MiB` Aroma)
- **Фактическая бухгалтерия памяти по `w26_final_soak` и [main_wiiu.c](../runtime/core/main_wiiu.c#L291-L308):**
  - В `w26_final_soak` (Cemu `1,012 MiB` до арены, `acnh_mem.cfg` → `arena_mb=728`):
    - Гостевая арена: **`728 MiB`** (`50 MiB` static/stack/TLS + `2 MiB` VPOOL + `676 MiB` guest heap → `666 MiB` `max_total` после `root_overhead=10 MiB`).
    - После арены в Cemu: `284 MiB`; минимум свободной MEM2 за весь 166-секундный soak (`DAY1_FREE_ROAM` + save + `cTitle`): **`191 MiB`**.
    - Фактическое пиковое потребление **нативной MEM2** (GX2 cmdbuf `1.5 MiB`, `Tex2dPool 9.78 MiB`, `ubo_ring`, `vbo_cache`, шейдерный/текстурный кэши, `acnh_*.rpl`, FS/WLZ4-буферы, стеки потоков): `284 - 191 = 93 MiB` в Cemu; на реальной Wii U с retail-лимитами кэшей (`-11 MiB` по модели [wiiu_perf_model.py](../tools/wiiu_perf_model.py#L1185)) это **`~82 MiB`**.
  - **Итоговый свободный запас на реальной Wii U:**
    - При динамической арене `716M`/`712M` (проекция [wiiu_perf_model.py](../tools/wiiu_perf_model.py)): **`+57 MiB` на Retail `855M`** / **`+56 MiB` на Aroma `850M`**.
    - При жёсткой retail-арене **`728 MiB`** (фактический код [main_wiiu.c](../runtime/core/main_wiiu.c#L294-L308)): после арены остаётся `127 MiB` (Retail `855M`) / `122 MiB` (Aroma `850M`). За вычетом `~82 MiB` retail-native это даёт **`+45 MiB` на Retail `855M`** и **`+40 MiB` на Aroma `850M`** (в худшем случае без скидки `-11 MiB`: `+34 MiB` Retail / `+29 MiB` Aroma). Оба варианта уверенно проходят гейт (`≥ 25M` Retail / `≥ 20M` Aroma)!
  - **Внутренние резервы в гостевых кучах (`[wm]` из `w26_final_soak`):**
    - Таблица W26 (`666 / 676 MiB`): `cSys=95M`, `cGfx=59M`, `cRes=65M`, `cSnd=19M`, `cScene=114M`, `cOthers=314M`.
    - Скрытые неиспользуемые резервы внутри гостя: `UIHeap` (`13.8 MiB` free), `StaticResUnitMgr` (`5.8 MiB` free), `WideRoadSearch` (`4.7 MiB` free), `ResMgr_CompWeak` (`12.5 MiB` free вне пиков), `Scene` (`103 MiB` free в интерьере / активно на острове).
    - **Замечание по модели:** [wiiu_perf_model.py](../tools/wiiu_perf_model.py#L1075) всё ещё симулирует старую `712M` арену (`cOthers=309M`, `AppStatic=308M`), из-за чего выдаёт ложное предупреждение `-5.4M` против пика `AppStaticHeap=313.4M`. В реальном [main_wiiu.c](../runtime/core/main_wiiu.c#L294) и [loader.c](../runtime/core/loader.c) арена уже `728M` (`cOthers=314M`), что закрывает пик `313.4M`.

#### Кэши L1/L2 и когерентность шины Espresso ↔ Latte
- **L1D / L1I:** `32 KiB + 32 KiB` на каждом ядре (8-way, 32 B cache line).
- **L2:** асимметричный — **`512 KiB` (Core 0) / `2 MiB` (Core 1) / `512 KiB` (Core 2)**.
- **Когерентность CPU↔CPU и CPU↔GPU:**
  - Между ядрами Espresso работает аппаратный MESI-snoop, но на PPC32 требуется аккуратная работа с атомиками: **запрет `lwarx`/`stwcx.` с `rA != 0`** (инвариант Cemu/Espresso) и минимизация лишних RMW в спин-циклах (иначе ping-pong кэш-линий тормозит все 3 ядра).
  - Между CPU и Latte GPU **аппаратной когерентности кэшей НЕТ**: каждый буфер, читаемый GPU (UBO, VBO, `Tex2dPool`, линейный атлас шрифтов с Core 2), обязан проходить через `DCFlushRange` / `GX2Invalidate(CPU | ...)`, а на Cemu 2.6 — строго через `GX2Invalidate` + sentinel-строку (см. [POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md](POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md)).

---

### 1.4. Latte GPU (`550 MHz` R700 / TeraScale 2): реальная загрузка и разбивка

> **Ключевой вывод:** гипотеза «а вдруг Latte GPU почти пустой?» **не подтверждается расчётами и измерениями**. После агрессивных шейдерных оптимизаций Agent 7 (снижение GPR `40–43 → 25–35`, 4-tap PCF вместо 9-tap, `uvec4 cbr`, вынос early discard, фолдинг CB1 в DOF: `-35..53%` ALU, `-52..75%` TMU) GPU перестал быть главным ботлнеком, **но на острове в `1024×576` он всё равно нагружен на `64–74%` кадра (`21.3–24.8 ms` из `33.3 ms`)!**

#### Точная компонентная разбивка Latte GPU (`1024×576`, профиль `Agent 7 Optimized`)

По аналитической (`Model B`) и структурной (`Model A`) моделям [tools/wiiu_perf_model.py](../tools/wiiu_perf_model.py#L855-L949):

| Компонент времени Latte GPU | `cTitle` / медиана острова (`2,319` drw, `RP=22`, без оценки теней) | Остров с теневым проходом (`2,319` drw, `dep=234`, `RP=22`) | Пик `DAY1_FREE_ROAM` (`2,849` drw, `dep=234`, `RP=22`) | `2D UI` (`91` drw, `RP=15`) | Доля и физический ограничитель |
|---|---:|---:|---:|---:|---|
| **PS ALU (VLIW5 320 ALU @ 550 MHz)** | `8.77 ms` | `8.77 ms` | `8.77 ms` | `1.40 ms` | **35–41% GPU**; зависит от числа пикселей (`576p` → `504p` снижает на `-23%`) |
| **PS TMU (16 TMU @ 550 MHz)** | `2.38 ms` | `2.38 ms` | `2.38 ms` | `1.40 ms` | Перекрывается с PS ALU (`+0.28 × min` в волновом пуле R700) |
| **PS ROP / MEM1 fillrate (4 eff ROP)** | `< 0.8 ms` | `< 0.8 ms` | `< 0.8 ms` | `< 0.4 ms` | Пока `fb=0` (все основные RT в `35 GB/s` MEM1), ROP не ограничивает |
| **Vertex Shader (VS ALU + `TEX_LD`)** | `1.16 ms` | `1.32 ms` | `1.59 ms` | `0.47 ms` | `5–6%` GPU (`~180` вершин/draw, скиннинг уже оптимизирован: `48 → 12 TEX_LD`) |
| **Итого Main 3D (`PS + VS`)** | **`10.59 ms`** | **`10.75 ms`** | **`11.02 ms`** | **`3.26 ms`** | — |
| **Shadow Depth Pass (`768×768`)** | `0.00 ms`* | **`1.70 ms`** | **`1.70 ms`** | `0.00 ms` | `*` в `[ACNH/5S]` `dep` не разделён; при `234` shadow-draws = `1.70 ms` |
| **PostFX (`DOF + Bloom + Tone + CAS`)** | **`2.60 ms`** | **`2.60 ms`** | **`2.60 ms`** | `0.93 ms` | `10–12%` GPU (`576p`) |
| **PM4 Command Processor + Setup + RP switch** | **`8.45 ms`** | **`8.45 ms`** | **`9.72 ms`** | `0.47 ms` | **39% всего времени GPU!** Прямо пропорционально `draws` (`2,319–2,849`) и `RP=22`! |
| **ИТОГО Analytical / Structural / Blend** | `21.6 / 20.9 /` **`21.3 ms`** | `23.5 / 22.6 /` **`23.1 ms`** | `25.0 / 24.6 /` **`24.8 ms`** | `4.7 / 5.2 /` **`4.9 ms`** | Потолок модели: **`28.0 ms`** (30 FPS: `33.3 ms`) |
| **Запас до `28.0 ms` / до `33.3 ms`** | **`+6.7 ms` / `+12.0 ms`** | **`+4.9 ms` / `+10.2 ms`** | **`+3.2 ms` / `+8.5 ms`** | **`+23.1 ms` / `+28.4 ms`** | На `896×504` DRS экономит ещё **`-2.5 ms`** (`21.3 → 18.8 ms`) |

#### Важное пояснение про `gpu_ms` в логах реальной консоли (`real_wiiu_boot4..7.log`)
В `real_wiiu_boot4/6/7.log` телеметрия `[ACNH/5S]` показывает `gpu_ms = 34.5..74.8 ms`. Это **НЕ чистое время работы ALU/TMU Latte**, а wall-clock интервал от `t_first_gpu_kick_ns` до `t_gpu_retire` ([gx2_device.c](../runtime/nvn/gx2/gx2_device.c#L1616-L1640)): пока **Core 0 (`rep_ms = 33..67 ms`)** медленно скармливает PM4-команды в командный буфер, GPU периодически простаивает в ожидании следующего `GX2Flush()` и завершается только после последнего вызова реплея на Core 0! Именно поэтому **PM4 Command Processor и Core 0 жёстко сцеплены**:
- При `2,319–2,849` draws/кадр сам PM4/Setup стоит **`8.45–9.72 ms`** на Latte И одновременно перегружает Core 0 (`40.7–42.8 ms`).
- Любой GPU-оффлоад, добавляющий десятки мелких draw/pass на GPU, бьёт сразу по обоим самым чувствительным узлам (Core 0 + Latte PM4).

---

### 1.5. Прочие блоки Wii U SoC

1. **Audio DSP (`96 MHz` / `sndcore2 AX`):**
   - В [audio_wiiu.c](../runtime/services/audio_wiiu.c#L119-L195) открывается ровно **2 AX-голоса** (`voice_l`, `voice_r`, `LPCM16` 48 kHz, без аппаратного SRC, вывод одновременно на `TV` и `DRC`). Весь граф `audren:u` (`10–11` активных голосов из `96`, `4-bit DSP-ADPCM` декод, биквады, сплиттеры, без тяжёлого I3DL2-реверба) считается в C на **Core 2 (`ACNHAudrenC2`)**.
   - **Потенциал:** сам `96 MHz` DSP почти пуст (`>90%` свободно). Теоретически декодирование `ADPCM` и ресемплинг отдельных голосов можно перенести на аппаратные `AXVoice` (`AX_VOICE_FORMAT_ADPCM`), но выигрыш невелик (`~0.5–1.0 ms` на и так свободном Core 2), а сложность точного совпадения фазы со сплиттерами/миксом `audren:u` высока.
2. **Starbuck (ARM926EJ-S IOP) + IOS-FS (MLC/USB/SD) + HW AES/SHA:**
   - Измеренная пропускная способность IOS-FS на реальной консоли ([real_wiiu_boot4/6/7.log](../build/real_wiiu_boot7.log)): **`5.4–7.6 MB/s`**, задержка **`9.0–15.2 ms/read`** (главный тормоз — per-read IPC round-trip в IOS-FS, что уже радикально сглажено контейнерами `romfs_0..2.pak` WRFX v2 и сжатием **WLZ4** в [fs_wiiu.c](../runtime/services/fs_wiiu.c): в `w26_final_soak` прочитано `190.59 MB` с диска → `314.47 MB` после WLZ4, коэффициент `1.65x`, `1,180` чтений).
   - **Сейвы (`SaveStreamCrypt`, [libc_hle.c](../runtime/hle/libc_hle.c#L986-L1108), [fs_wiiu.c](../runtime/services/fs_wiiu.c#L2840-L2866)):** за прогон `w26_final_soak` накоплено `save_reads=39`, `save_mb=114.13 MB`, `save_ms=45.5 ms` (порядка `15–27 ms` на полный цикл сохранения/загрузки `main.dat` + `personal`). Сейчас шифрование `AES-128-CTR` и контрольная сумма `MurmurHash3_x86_32` выполняются синхронно на `AcnhMain` в нативном C (исключая TOCTOU-гонку).
   - **Можно ли отдать AES-128-CTR аппаратному блоку Starbuck?** Нет: аппаратный AES/SHA-движок в Starbuck скрыт за закрытыми IOSU-устройствами (`/dev/crypto`), недоступными непривилегированным user-space приложениям Cafe OS без кастомного IOSU-эксплойта/плагина; кроме того, для потокового шифрования `10 MiB` чанками IPC-накладные расходы и сброс кэшей MEM2 нивелируют выигрыш, а сейв происходит редко (при переходах/автосейвах, не в каждом кадре).
3. **H.264 HW Decoder (`h264.rpl` / UVD):**
   - Подключён в [movie_wiiu.c](../runtime/hle/movie_wiiu.c#L15) для воспроизведения перекодированного `OpeningMovie.h264` (что также позволило урезать гостевую видео-кучу до `1 MiB` в [loader.c](../runtime/core/loader.c#L2572)). В геймплее блок простаивает на 100%, но это строго fixed-function видеодекодер — использовать его для общих вычислений невозможно.
4. **DRC (GamePad) H.264 Encoder:**
   - Аппаратный кодер `854×480` работает автономно от буфера `drc_scan_buf` после вызова `GX2CopyColorBufferToScanBuffer(&g_gx2.tv_cb, GX2_SCAN_TARGET_DRC)` ([gx2_device.c](../runtime/nvn/gx2/gx2_device.c#L1400)). Вмешательства не требует.
5. **Espresso Paired Singles (`PS0`/`PS1`):**
   - Каждое ядро PowerPC 750CL умеет выполнять **2 операции FP32 FMA за 1 такт** (`psq_l`, `ps_madd`, `ps_madds0`, `ps_add`, `ps_mul`), удваивая темп векторной математики `vec3`/`vec4`/`mat34`/`mat44`.
   - В кодовой базе уже доказана их эффективность и 0-ULP корректность под `-ffp-contract=off` в [game_hot_hle_t5.c](../runtime/hle/game_hot_hle_t5.c#L171-L310) и [game_hot_hle_t6.c](../runtime/hle/game_hot_hle_t6.c#L140-L180), однако новейшие горячие HLE-модули (`t17_cloth`, `t20_cloth2`, `t23_gsys`, `t23_world`, `t24_p1_hot`, `t25_phive_grp`) пока написаны в скалярном FP32!

---

## 2. Глубокий инженерный анализ: GPU-оффлоад (перенос работы с CPU на Latte GPU)

### 2.1. Аппаратные реалии Latte (R700) и GX2: жёсткие законы физики

Прежде чем оценивать конкретные алгоритмы, необходимо зафиксировать **4 жёстких ограничения реальной Wii U**:

1. **В GX2 нет Compute Shaders (OpenCL / Vulkan / NVN CS).**
   Latte основан на архитектуре AMD R700 / TeraScale 2 (`RV770`-подобной, эпоха Direct3D 10.1 / OpenGL 3.3). Официальный API `gx2.rpl` (см. заголовки WUT `/opt/devkitpro/wut/include/gx2/shaders.h`) предоставляет ровно **2 механизма GPGPU**:
   - **Render-To-Texture (RTT) Pixel Shader GPGPU:** отрисовка полноэкранного треугольника (`GX2DrawEx(TRIANGLES, 3, 0, 1)`) в `R32F` / `RGBA32F` / `RGBA16F` RenderTarget. Входные данные — текстуры (`texelFetch`) и UBO. Именно этот механизм уже реализован в `run_fullscreen_ps_pass()` в [gx2_compute_fb.c](../runtime/nvn/gx2/gx2_compute_fb.c#L134-L208).
   - **Vertex / Geometry Shader + Stream-Out (Transform Feedback):** линейная запись вершинных/структурных данных напрямую в MEM2-буфер через `GX2SetStreamOutEnable(TRUE)` и флаги `GX2VertexShader::hasStreamOut` / `GX2GeometryShader::hasStreamOut`. **Ограничение:** Cemu 2.6 имеет неполную/хрупкую эмуляцию некоторых путей GX2 Stream-Out и требует отдельного внимания к endianness выводимых слов и отсутствию `GX2DrawIndirect` для динамического количества примитивов без CPU-чтения счётчика.
2. **Закон №1 — Zero-Readback (запрет обратного чтения GPU → CPU):**
   - Конвейер `acnh-wiiu` работает асинхронно в 3 стадии (`Core 1` готовит кадр `N+1` || `Core 0` реплеит кадр `N` || `Latte GPU` рисует кадр `N` / `N-1`).
   - Любая задача, результат которой нужен обратно на CPU в том же кадре, требует `GX2Flush()` + `GX2WaitTimeStamp()`/`GX2DrawDone()` + `DCInvalidateRange()` (и в Cemu — принудительного `GX2CopySurface` в `TM_LINEAR_SPECIAL`, см. [STATUS_2026-12-01.md](STATUS_2026-12-01.md#L26)). Это немедленно вносит **`20–33 ms` простоя** и разрушает весь параллелизм (либо требует 1–2 кадра задержки, что ломает игровую физику, камеру, хитбоксы и синхронизацию с анимациями).
   - **Следствие:** GPU-оффлоад имеет право на жизнь **ТОЛЬКО если результат потребляется самим GPU** (как VBO, текстура, UBO или RT) и **НИКОГДА не читается обратно на CPU**.
3. **Закон №2 — Налог на Core 0 и PM4 Command Processor:**
   - Каждый дополнительный GPU-пасс (смена RenderTarget, бинд шейдеров/UBO/текстур, `GX2Invalidate`, и особенно `GX2Clear*`/`GX2CopySurface*`, вызывающие `gx2_restore_context_state()`) добавляет работу на **Core 0**, который уже перегружен (`40.7–42.8 ms`), и в **PM4 Command Processor** (`8.5–9.7 ms` на GPU).
   - Условие окупаемости любого GPU-оффлоада:
     $$\Delta T_{\text{Core1}} > 0, \quad T_{\text{Core0}}^{\text{new}} \le 30.0\text{ ms}, \quad T_{\text{GPU}}^{\text{new}} \le 28.0\text{ ms}$$
   - При текущем запасе GPU в **`3.2–6.7 ms`** до потолка `28.0 ms` (на `1024×576`) мы **не можем** позволить себе тяжёлые многопроходные GPU-симуляции, но можем спокойно разместить задачи ценой **`0.0–2.0 ms` GPU**, если они снимают заметную нагрузку с Core 1 или Core 0.
4. **Закон №3 — Бит-в-бит детерминизм и отсутствие визуальных артефактов:**
   - Опыт Волн 23–26 ([POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md](POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md)) показал, что любое нарушение порядка буферов, кэш-инвалидации (`GX2Invalidate`), сэмплеров или точности FP немедленно даёт чёрные деревья, скачки UI, отставание ткани или краши.

---

### 2.2. Сводная матрица кандидатов на GPU-оффлоад

| № | Кандидат | Экономия на Core 1 | Цена на Core 0 (`rep_ms`) | Цена на Latte GPU | Риск качества / стабильности | Вердикт |
|---|---|---|---|---|---|---|
| **1** | **Скиннинг / расчёт матриц костей (`gsys::Model::calcMtx`, `0x02ab7c60`)** | Малая (`~0.5–1.5 ms`, т.к. иерархию костей всё равно считать на CPU) | **Плохо (`+1–3 ms`)**: Stream-Out/RTT пассы per-model + смена контекста | `+1.0–2.5 ms` + рост MEM2 на skinning VBO | Высокий (нужны CPU-матрицы для аттачментов, камеры, коллизий, ткани; Stream-Out) | **НЕТ** — ускорять на CPU через Paired Singles + `t23_gsys` |
| **2** | **Havok Cloth (`hclSimulateOperator`, `0x0311eda0`)** | Малая после W25 (`~1–2 ms`: уже нативный C в `t17`/`t20`) | **Плохо (`+1–2 ms`)**: Stream-Out по каждому мешу одежды/волос + аплоад коллайдеров | `+0.8–1.5 ms` | **Очень высокий** (капсульные коллайдеры, многоитерационные ограничения, детерминизм, лаг при телепорте/смене одежды) | **НЕТ** — добивать через Paired Singles на Core 1/2 |
| **3** | **`gx2_compute_fb.c` (перевод в RTT-шейдер на Latte)** | **`0.0 ms`** (сейчас **0** CPU-маршрутов зарегистрировано; 2 CS ACNH `grid=1x1x1` пропущены) | `+0.1–0.3 ms` на каждый включённый CS | `+0.1–0.2 ms` | Средний (оба CS пишут в SSBO, `imgs=0` — нет прямого вывода в RT без переделки) | **НЕ ДЛЯ СКОРОСТИ** (только если аудит покажет визуальную необходимость 2 хешей) |
| **4** | **Ветер листвы/травы (`FieldObj::calcWindSway` `0x0149a6e0`), инстансинг и frustum culling** | Ветер: `~0.2 ms` (уже C в `t24`, вершинное покачивание уже в VS). Culling на GPU невозможен без Indirect/readback | Инстансинг/батчинг на CPU: **`-10..15 ms` на Core 0!** | Инстансинг: **`-4..5 ms` на Latte PM4!** | Низкий при строгом батчинге однородных пропов/травы; высокий при GPU-culling | **Ветер/culling на GPU — НЕТ; CPU-батчинг/инстансинг — ДА (высший приоритет!)** |
| **5** | **Аппаратный LE Endian-Swap на Latte (`WORD4.ENDIAN_SWAP=0` + `GX2_ENDIAN_SWAP_NONE`) вместо CPU `copy_le32_to_be32` / `vbo_swap_fields`** | `0 ms` (косвенно: меньше конкуренции L2/MEM2 и меньше `cpu_wait_ms`) | **ОГРОМНАЯ (`-3.0..7.0 ms` на Real Wii U!)** | **`0.0 ms`** (аппаратный блок fetch Latte) | **Минимальный** (уже подтверждено аппаратным `[gx2/endian-probe]` на `real_wiiu_boot7.log`!) | **ДА — КАНДИДАТ №1!** Делать обязательно для Real Wii U! |
| **6** | **Постпроцесс / SSAO / Shadow / CAS / `GX2CopySurface` / `GX2Clear*`** | `0 ms` (уже на GPU!) | Замена мелких `GX2ClearColor` на 1-tri shader: **`-1.0..2.5 ms` на Core 0** (нет `GX2ContextState` clobber) | `+0.0..0.1 ms` (внутри активного пасса, в MEM1) | Низкий (тривиальный solid-color PS, не трогает `tv_cb` / `GX2ClearDepthStencilEx` HiZ) | **ДА — КАНДИДАТ №2 (точечный)** для color-clear внутри RenderPass |

---

### 2.3. Подробный инженерный разбор каждого кандидата

#### Кандидат 1. GPU-скиннинг и матрицы костей (`gsys::Model::calcMtx`, `0x02ab7c60`)
- **Как работает ACNH сейчас:** вершинный скиннинг (умножение позиций/нормалей на 4 матрицы костей с весами) **уже выполняется на Latte GPU в вершинном шейдере**! В [wiiu_perf_model.py](../tools/wiiu_perf_model.py#L131) приведены замеры скиннингового VS `ac2ba09b`: после оптимизации Agent 7 он занимает `20 GPR`, `131 ALU` и всего `12 TEX_LD` (вместо `48`), а весь VS на `2,319` draws тратит лишь **`1.16–1.59 ms`** на Latte.
- **Что остаётся на CPU (`0x02ab7c60`, уже нативный C в [game_hot_hle_t23_gsys.c](../runtime/hle/game_hot_hle_t23_gsys.c#L531)):**
  1. Обход дерева иерархии костей `world[i] = world[parent[i]] * local[i]`. Это строго последовательная по глубине дерева цепочка зависимостей — на GPU потребовалось бы по 1 RTT-пассу на каждый уровень иерархии (`8–12` проходов с барьерами `GX2Invalidate`), что убьёт Core 0 и PM4.
  2. Вычисленные мировые матрицы костей **немедленно читаются на CPU** другими подсистемами (привязка предметов в руках, камера, хитбоксы, коллайдеры Havok Cloth, эффекты XLink). По Закону №1 (Zero-Readback) переносить их на GPU нельзя.
- **А если делать Stream-Out pre-skinning (1 раз проскинить вершины в буфер, чтобы не скинить повторно в Shadow Pass)?**
  - Теневой проход рисует только малую долю скиннинговых моделей (~`20–40` акторов), а весь VS-этап всех `2,319` draws вместе с тенями стоит всего **`1.32 ms`** на GPU. Экономия на GPU составит `< 0.2 ms`, экономия на CPU — **`0.0 ms`**, при этом добавятся Stream-Out буферы в MEM2 и лишние вызовы на Core 0.
- **Вердикт:** не переносить на GPU. Максимальный эффект даст векторизация `hle_game_02ab7c60` и `hle_game_02ab7990` через **Espresso Paired Singles** (`ps_madds0`/`ps_madd`, 2–3× ускорение матричного 3×4 умножения прямо на Core 1/2).

#### Кандидат 2. Havok Cloth симуляция (`hclSimulateOperator`, `0x0311eda0`)
- **Как работает ACNH сейчас:** в Волнах 25–26 `0x0311eda0` и его thunk `0x0311ed90` полностью переведены в 0-ULP битово-точный нативный C ([game_hot_hle_t17_cloth.c](../runtime/hle/game_hot_hle_t17_cloth.c#L948), [game_hot_hle_t20_cloth2.c](../runtime/hle/game_hot_hle_t20_cloth2.c#L343), [loader.c](../runtime/core/loader.c#L5283)), а потерьные гейты пропуска ткани отключены для плавных 30 Гц без отставания волос/одежды.
- **Почему GPU Stream-Out проигрывает:**
  1. Симуляция Havok Cloth — это не просто `pos += vel * dt`, а граф ограничений (distance constraints, bend constraints, капсульные/сферные коллайдеры тела, pin-веса, лимиты смещения) с последовательными итерациями релаксации.
  2. Результат `hclSimulateOperator` записывается обратно в гостевой буфер позиций/нормалей ткани, откуда `gsys` формирует динамический VBO (и часть полей инспектируется на CPU). Разрыв синхронизации или малейшее расхождение в коллайдерах даст «взрыв» юбок/волос или проваливание сквозь тело персонажа.
  3. **ROI:** после перевода в нативный C (`t17`+`t20`) стоимость cloth в `p23` уже радикально ужата. Добавление **Paired Singles** (4-элементные SIMD-операции в `hclSimulateOperator` и вспомогательных операторах `0x03085a30` / `0x02f831a0`) даст **×1.6–2.0× ускорение** без единого риска для качества и с `0.0 ms` нагрузки на Core 0 и GPU.
- **Вердикт:** не переносить на GPU.

#### Кандидат 3. Существующий диспетчер `runtime/nvn/gx2/gx2_compute_fb.c`
- **Фактический аудит [gx2_compute_fb.c](../runtime/nvn/gx2/gx2_compute_fb.c):**
  - Файл содержит чистый каркас маршрутизации Maxwell Compute Shaders по 64-битному FNV-1a хешу на 2 пути: `ROUTE_CPU` (воркер `Gx2ComputeAux` на Core 2) и `ROUTE_PS_PASS` (`run_fullscreen_ps_pass()` — полноценный RTT fullscreen-triangle пасс на Latte GPU!).
  - **Важный факт:** на 1 декабря 2026 **ни одного вызова `gx2_compute_register_cpu()` и `gx2_compute_register_ps_pass()` во всей кодовой базе нет**! Поток `Gx2ComputeAux` лениво не создаётся, `s_cs_ubo_buf` (`64 KiB`) не выделяется.
  - В 166-секундном прогоне `w26_final_soak` ACNH обратился к Compute Shaders ровно **2 раза** (два уникальных хеша):
    - `[+44.56s] c6894072185aa728 grid=1x1x1 (ubos=14 ssbos=8 imgs=0) - skipped`
    - `[+78.07s] b9271a7ce8ddeaca grid=1x1x1 (ubos=14 ssbos=8 imgs=0) - skipped`
- **Оценка перевода на RTT-шейдер:**
  - Сейчас эти 2 вызова **вообще не тратят CPU** (пропускаются), поэтому перевод их на GPU даст **`0.0 ms` экономии CPU**.
  - Кроме того, у обоих `imgs=0, ssbos=8` — они пишут в SSBO, а не в Image, т.е. `run_fullscreen_ps_pass()` (который биндит `b->images[0]` как `GX2ColorBuffer`) напрямую их не покроет; потребовался бы `Stream-Out` или ремаппинг SSBO → текстура.
  - **Вывод:** `gx2_compute_fb.c` остаётся отличным готовым инструментом, если в будущем обнаружится визуальный эффект, требующий реализации конкретного compute-шейдера, но как источник снятия нагрузки с CPU он даёт `0 ms`.

#### Кандидат 4. Анимация листвы/травы от ветра, инстансинг и culling
- **Ветер листвы и травы:**
  - Сама вершинная деформация крон деревьев, кустов и травы от ветра в ACNH **уже выполняется в вершинном шейдере на GPU** (по параметрам ветра, переданным через UBO).
  - На CPU исполняется только расчёт коэффициентов/состояния покачивания объектов (`FieldObj::calcWindSway`, `0x0149a6e0`), который в W26 уже переведён в компактный нативный C ([game_hot_hle_t24_p1_hot.c](../runtime/hle/game_hot_hle_t24_p1_hot.c#L884)) и занимает всего **`~0.4%` self-CPU** (`< 0.25 ms` на Real Wii U). Выносить `0.25 ms` на GPU бессмысленно.
- **GPU Frustum Culling:**
  - Для настоящего GPU-отсечения нужен `Indirect Draw` (`DrawIndexedIndirect` с буфером аргументов, заполняемым на GPU без участия CPU). У Wii U Latte (R700 / `gx2.rpl`) нет полноценного NVN/Vulkan `MultiDrawIndirectCount` — чтение результатов отсечения обратно на CPU нарушает Закон №1 (Zero-Readback). При этом на CPU `Frustum::isInSphere` (`0x01047660`) уже вынесен в быстрый нативный C ([loader.c](../runtime/core/loader.c#L2205)).
- **Где здесь НАСТОЯЩАЯ золотая жила (CPU-инстансинг / батчинг одинаковых draw calls):**
  - Посмотрите на телеметрию `w26_final_soak`: **`2,319–2,912` draw calls за кадр** при целевом бюджете 30 FPS **`≤ 750` (и 24 FPS `≤ 1,100`)**!
  - Избыточные draw calls создают **тройной удар** по всей системе:
    1. На **Core 1** (`jq` + `other` = `~26–28 ms` на Wii U) — обход моделей и запись тысяч однотипных NVN-команд в DisplayList;
    2. На **Core 0** (`40.7–42.8 ms` на Wii U) — реплей тысяч `GX2DrawIndexedEx` + биндинг UBO/текстур;
    3. На **Latte GPU PM4** (`8.45–9.72 ms` — почти 40% всего GPU!).
  - **Вывод:** безпотерьный инстансинг/мердж статических одинаковых пропов/цветов/травы на стороне CPU/NVN (или подавление избыточных дублирующихся sub-pass/shadow-draws с доказательством отсутствия артефактов, не повторяя ошибку `enable_small_prop_cull` из W23!) даст больше выигрыша на GPU и Core 0, чем любой GPGPU-шейдер!

#### Кандидат 5 (ГЛАВНАЯ НАХОДКА!). Аппаратный Endian-Swap на Latte вместо CPU `copy_le32_to_be32()` и `vbo_swap_fields()`
Это **единственный чистый аппаратный оффлоад с CPU на GPU**, который прямо сейчас заблокирован искусственно и подтверждён реальным аппаратным тестом!

- **Что доказано аппаратным зондом `[gx2/endian-probe]` на реальной Wii U ([real_wiiu_boot7.log](../build/real_wiiu_boot7.log), строка 36):**
  ```
  [+13.72s C0] [gx2/endian-probe] tex/cb: RGBA8=0/1 R10A2=0/1 R11G11=0/1 RGBA16=0/2 R16F=0/0 R32F=0 D24S8=0 R16U=0 U32x4=0
  ```
  Здесь `U32x4=0` означает, что на **реальном железе Wii U `gx2.rpl`** функция `GX2InitTextureRegs()` выставляет `SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP = 0` (**`SQ_ENDIAN_NONE` = нативный Little-Endian!**) для всех 64 форматов текстур, включая `GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32`!
- **Почему тогда [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L4126) сейчас делает CPU byte-swap `copy_le32_to_be32()` для всех `Tex2dPool` (`cb0`, `fs_tex2d`, `vs_tex2d`, `gmem_tex2d`) и `vbo_swap_fields()` для части VBO?**
  - Читаем прямо комментарий в [gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h#L221-L241):
    > *"Real Wii U gx2.rpl GX2InitTextureRegs() writes ENDIAN_SWAP=0 (NONE = Little-Endian) for all 64 formats, whereas **Cemu 2.6 ignores WORD4.ENDIAN_SWAP and unconditionally byte-swaps ONLY UINT/SINT_R32_G32_B32_A32 (8in32) and UINT/SINT_R16_G16_B16_A16 (8in16)**... Pairing BE staging with WORD4.ENDIAN_SWAP for those two formats makes real Latte R700 hardware and Cemu 2.6 decode identically bit-for-bit."*
  - То есть на **реальной Wii U** мы сейчас искусственно:
    1. заставляем Core 0 прогонять каждый динамический `Tex2dPool` UBO/GMem через побайтовый `lwbrx`-цикл **`copy_le32_to_be32()`** (переворачивая Little-Endian → Big-Endian),
    2. записываем в конец `+1` служебную sentinel-строку (`fill_tex2d_sentinel_row()`, `256` записей на каждый аплоад — нужно **только** для обхода `_quickStochasticHash()` в Cemu 2.6!),
    3. а затем заставляем Latte TMU с `SQ_ENDIAN_8IN32` **переворачивать те же самые слова обратно** Big-Endian → Little-Endian!
  - Аналогичная картина с VBO в [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c#L114-L192) и [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L6219-L6277): обычные float-атрибуты (`FLOAT_32_32_32`, `16_16_FLOAT` и т.д.) уже идут zero-copy в сыром LE (`GX2_ENDIAN_SWAP_NONE`), а для ~20 форматов (`_n0` `10_10_10_2`, `_u0` `UNORM16x2`, целые `16`/`32`) CPU делает `vbo_swap_fields()` в `s_vbo_cache` (и занимает MEM2!) только чтобы синхронизироваться с Cemu 2.6, хотя сам аппаратный fetch-блок Latte R700 прекрасно читает **сырой Little-Endian напрямую из гостевой арены** при `GX2_ENDIAN_SWAP_NONE`!
  - Обычные UBO (`GX2SetVertexUniformBlock` / `GX2SetPixelUniformBlock`, [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L4024)) уже используют голый `memcpy` (Latte читает UBO в Little-Endian нативно) — но для постоянных/немодифицируемых между сабмитами UBO и особенно для `Tex2dPool` на реальной Wii U можно убрать и `copy_le32_to_be32()`, и `fill_tex2d_sentinel_row()`!
- **Как безопасно реализовать на реальной Wii U без поломки Cemu 2.6:**
  - Детектировать реальную консоль на старте (`g_is_real_wiiu = (free_mem2_before <= 920 MiB)` или отдельный runtime-флаг; при желании тестировать на Cemu через переключатель):
    1. В `Tex2dPool`: на реальной Wii U оставлять `SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP = 0` (`GX2InitTextureRegs` без патча `regs[2]`), заменить `copy_le32_to_be32()` на быстрый блочный `memcpy` (с `dcbz`/64-bit FP-копированием `lfd`/`stfd` на Espresso!) и отключить `fill_tex2d_sentinel_row()` (`write_sentinel = false` — на реальной Wii U честно работает аппаратная `GX2Invalidate(CPU_TEXTURE)`!). Для неизменяемых выровненных на 256 B статических `GMem`/`tex2d` таблиц возможен **100% zero-copy** прямо из гостевой арены!
    2. В `FetchShader` / VBO: на реальной Wii U перевести верифицированные LE-форматы (`0x12`, `0x69` и др., предварительно сверив 1 раз на аппаратном тесте) на `GX2_ENDIAN_SWAP_NONE` → ноль `vbo_swap_fields()`, экономия **`+4..8 MiB` MEM2** из `s_vbo_cache` и снятие нагрузки с Core 0.
- **Оценка выигрыша:** **`-3.0..7.0 ms` на Core 0** на реальной Wii U, **`0.0 ms` цены на Latte GPU**, **`0` риска для визуального качества** (идентичные биты до GPU, меньше кэш-давления на `512 KiB` L2 Core 0).

#### Кандидат 6. Постпроцесс, SSAO, Shadow, CAS, копирование и очистка буферов
- **Что уже полностью на GPU:**
  - Постпроцесс (`DOF`, `Bloom`, `Tonemap`, `1-pass Luma AMD FidelityFX CAS` `576p → 720p`), `Shadow Pass`, `SSAO` уже выполняются аппаратными шейдерами Latte (`postfx = 2.6 ms`, `shadow = 1.7 ms`).
  - Копирование текстур и поверхностей (`GX2CopySurface` / `GX2CopySurfaceEx`, [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c#L1434-L1438)) и очистки (`GX2ClearColor`, `GX2ClearDepthStencilEx`, [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L7279-L7390)) уже аппаратные — CPU-фолбэков на них нет.
- **Реальная точка оптимизации (снижение цены на Core 0):**
  - В [gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h#L207-L219) зафиксирована особенность `gx2.rpl`: каждый вызов `GX2ClearColor` и `GX2CopySurface` запускает внутренний служебный шейдер `gx2.rpl`, который **разрушает `GX2ContextState`** и сбрасывает режим шейдеров в `UNIFORM_REGISTER`. Из-за этого следующий draw обязан заново заливать весь контекст через `gx2_restore_context_state()` (`GX2SetContextState` + `GX2SetShaderModeEx` + `GX2SetRasterizerClipControlHalfZ`) и полностью сбрасывать state-кэш реплея (`gx2_replay_invalidate_state_cache()`).
  - В `DAY1_FREE_ROAM` происходит `~11–13` очисток за кадр (`clr=11..13`). Замена **очисток цветовых буферов** (`GX2ClearColor` внутри/между RenderPass) на собственный 1-треугольный fullscreen-шейдер (`cas_vbo`, 1 цвет в UBO/константе, depth-off, blend-off) **не трогает `GX2ContextState`**, сохраняет `UNIFORM_BLOCK` и не требует повторного восстановления всего конвейера (очистки глубины `GX2ClearDepthStencilEx` трогать **нельзя**, так как только `GX2ClearDepthStencilEx` корректно делает быстрый HiZ-clear!).
  - **Оценка выигрыша:** **`-1.0..2.5 ms` на Core 0** (минус десятки избыточных PM4-пакетов восстановления состояния), цена на GPU `< 0.1 ms` (внутри быстрой MEM1 eDRAM).

---

## 3. Честный итоговый вердикт и поэтапная дорожная карта к 30 FPS на Real Wii U

### 3.1. Главный архитектурный вывод

На реальной Wii U в текущем состоянии (`w26_final_soak`):
- **Core 1:** `55.0 ms` (медиана острова) / `69.8 ms` (`DAY1_FREE_ROAM`) при цели **`≤ 30.0 ms`** (дефицит **`25–40 ms`**);
- **Core 0:** `40.7–42.8 ms` при цели **`≤ 30.0 ms`** (дефицит **`11–13 ms`**);
- **Latte GPU:** `21.3–24.8 ms` при цели **`≤ 28.0 ms`** (запас **`3.2–6.7 ms`**).

**Перенос игровой логики/физики/скиннинга на GPU не решит проблему Core 1**, потому что:
1. Главные потребители Core 1 (`p1` логика/AI/камера `13.1 ms`, `p23` скелеты/физика/акторы `23.3 ms`, `jq`+`other` граф сцены и запись DisplayList `26.5 ms`) имеют сложную ветвящуюся структуру и требуют результатов **на CPU в этом же кадре**.
2. Свободный запас Latte GPU (`3.2–6.7 ms` на `576p`) слишком мал для тяжёлых GPGPU-проходов и нужен как буфер под пики камеры, дождь/снег, альфа-эффекты и стабильный фреймпейсинг 30 FPS (с подстраховкой DRS `576p → 504p`, дающей ещё `+2.5 ms` запаса).
3. Наоборот, **точечный аппаратный оффлоад на стороне GX2/Latte (LE zero-swap + no-clobber color clear)** в паре с сокращением `draws` полностью закрывает дефицит **Core 0 (`42.8 ms → ≤ 24 ms`)** без каких-либо рисков для графики!

---

### 3.2. Поэтапная дорожная карта (по убыванию реального ROI)

| Этап | Цель / Подсистема | Конкретные действия | Ожидаемый эффект (Real Wii U) | Риск качества / стабильности |
|---|---|---|---|---|
| **Фаза 0 (Немедленно)** | **Core 1 + Core 2 (`t22-smp`)** | Диагностировать, почему в `w26_final_soak` зафиксировано `[t22-smp] fanouts=0 serial_fb=0` (проверить `RenderDisplay+0x710` bit 12 `alloc_dl` и реальный callsite записи `Layer3D`). Включить реальный 3-core fan-out `Layer3D` на Core 1 + Core 2 (оставляя `Core 0` защищённым по `g_gx2_replaying`). | **Core 1: `-5.5..9.5 ms`** (выгружает `jq`+`other` на свободный Core 2!) | Низкий (логика `sort_key` + `mShaderMode` уже проверена `SMP Test 6`) |
| **Фаза 1 (GPU-оффлоад №1 + Core 0)** | **Core 0 (`gx2_replay.c`, `gx2_textures.c`)** | 1. **Real-Wii-U LE zero-swap:** при старте на консоли (`free_mem2 <= 920 MiB`) перевести `Tex2dPool` на `SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP = 0`, убрать `copy_le32_to_be32()` (заменив на 64-bit FP `lfd`/`stfd` `memcpy` / zero-copy для статических таблиц) и отключить Cemu-костыль `fill_tex2d_sentinel_row()`.<br>2. Перевести LE-совместимые VBO-форматы на `GX2_ENDIAN_SWAP_NONE` (убрать `vbo_swap_fields()` на консоли).<br>3. Заменить мелкие `GX2ClearColor` на 1-треугольный fullscreen clear без сброса `GX2ContextState`. | **Core 0: `-5.0..10.0 ms`** (`42.8 → ~32–37 ms`), **GPU: `0.0 ms`**, **MEM2: `+4..8 MiB`** | Минимальный (поведение подтверждено `[gx2/endian-probe]` на `real_wiiu_boot7.log`; Cemu-путь остаётся нетронутым) |
| **Фаза 2 (Тройной удар: C1 + C0 + GPU)** | **Draw calls (`2,319–2,912 → ≤ 1,100`)** | Профилировать состав `2,613` draws в `DAY1_FREE_ROAM` (`[prof/pass]` + `cnts/f`): найти источники избыточных мелких draw calls (трава, цветы, заборы, теневые дубликаты, невидимые sub-meshes) и внедрить безпотерьный CPU-инстансинг/батчинг и/или строго доказанный shadow-cascade/frustum фильтр (с обязательным запретом на потерьный `small_prop_cull` по тайлам `FldUnit`). | **Core 1: `-6..10 ms`**, **Core 0: `-10..15 ms`** (`→ ≤ 22 ms`!), **Latte GPU PM4: `-4.0..5.0 ms`** (`24.8 → ~19.5 ms`) | Средний (требует Golden Screenshots и проверки `FldUnit`/теней/пляжей) |
| **Фаза 3 (Векторизация + SMP)** | **Core 1 (`p1`, `p23`, `amc`) + Paired Singles** | 1. Добавить **Espresso Paired Singles (`psq_l`/`ps_madd`)** в уже готовые нативные C HLE: `t23_gsys` (`calcMtx` `0x02ab7c60`), `t17_cloth` + `t20_cloth2` (`hclSimulateOperator` `0x0311eda0`), `t23_world` (`FieldRenderCache`), `t25_phive_grp`.<br>2. Профилировать `p1` (`9.73 ms` Cemu = `13.1 ms` Wii U в `DAY1_FREE_ROAM`) через `[cpuprof]` и перевести топ-10 оставшихся горячих функций `p1` и `p23` в нативный C HLE + распараллелить независимые группы `p1` на свободный Core 2. | **Core 1: `-12..18 ms`** (`→ ~28–33 ms` в `DAY1_FREE_ROAM`, `≤ 27 ms` в `cTitle`) | Низкий (0-ULP бит-в-бит юнит-тесты + `-ffp-contract=off`) |
| **Фаза 4 (Финальная полировка на реальном железе)** | **Реальная консоль Wii U + DRS + Загрузки** | 1. Снять свежий лог `real_wiiu_boot8.log` на физической консоли для рекалибровки `k_guest` и `k_rep` после Волн 23–26 и Фаз 0–3.<br>2. Разрешить мягкий DRS `1024×576 → 896×504` (с CAS-апскейлом в `720p`) только при `gpu_busy_ms > 27 ms`, гарантируя запас `≥ 5 ms` на Latte даже в самых тяжёлых сценах.<br>3. Убрать штраф `1.8×` 30 Hz VSync на экранах загрузки (разблокировать `SwapInterval=0/1` строго на `Boot/Load`, снижая загрузку до титульника со `108 s` до `< 60 s`). | Стабильные **28–30 FPS** в `DAY1_FREE_ROAM`, **locked 30 FPS** в `cTitle` / интерьерах / `2D UI`, загрузка `< 60 s` | Минимальный |

### 3.3. Чего НЕ делать (анти-паттерны)
- **НЕ переносить `calcMtx`, `hclSimulateOperator`, `FieldObj::calcWindSway` или frustum culling на Latte GPU** — zero-ROI из-за запрета CPU readback, нагрузки на Core 0/PM4 и риска поломки детерминизма/анимаций.
- **НЕ размещать новые буферы в MEM1** (`3,080 KiB` free — строго под защитой `Tier 2/3` RT, чтобы `fb` оставался `0`).
- **НЕ возвращать потерьные гейты** (`enable_small_prop_cull`, `gate_havok_cloth`, `gate_phive_cloth`, `actor/skel stagger`, `ModelBindLightComponent` и неаккуратный пропуск SSAO) — см. [POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md](POSTMORTEM_AND_SAFEGUARDS_2026-12-01.md).
- **НЕ пытаться вызывать аппаратный AES Starbuck из Cafe OS** для `SaveStreamCrypt` — программный нативный C + синхронная запись уже безопасны (`24/24 PASS`) и не влияют на FPS в геймплее.
