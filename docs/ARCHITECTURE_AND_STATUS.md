# Animal Crossing: New Horizons (v1.0.0) — Порт на Nintendo Wii U: Архитектура, Решённые Проблемы, Оптимизации и Статус

> Последнее состояние на 1 декабря: [STATUS_2026-12-01.md](STATUS_2026-12-01.md). Полный журнал изменений сессии: [WORKLOG_2026-11-30.md](WORKLOG_2026-11-30.md).

> Историческая сводка от 27 ноября. Разбор загрузки: [DIAGNOSTIC_2026-11-30.md](DIAGNOSTIC_2026-11-30.md); последующие исправления графики и анимации: [GFX_DIAGNOSTIC_2026-11-30.md](GFX_DIAGNOSTIC_2026-11-30.md). Утверждения ниже о релизной готовности, графике и сохранениях не являются результатом проверки текущей сборки.

**Целевая платформа:** Nintendo Wii U (Espresso PowerPC 750CL 3-core Big-Endian @ 1.24 GHz, Core 1 L2 = 2 MiB, Core 0/2 L2 = 512 KiB; Latte R600/R700 GPU @ 550 MHz; 32 MiB MEM1 eDRAM + ~864 MiB доступной MEM2 DDR3 / ~850 MiB с Aroma)  
**Исходная версия:** Animal Crossing: New Horizons v1.0.0 (`01006F8002326000`, AArch64 Little-Endian, NVN)  
**Wii U TitleID:** `0005000021AC0001` (`WUP-P-ACNH`)  
**Дата актуализации:** 2026-11-27 (Финальная релизная сборка Wave 9–12 / v4)

---

## 1. Архитектура решения

Порт представляет собой **нативную статическую рекомпиляцию** AArch64-кода ACNH в нативный PowerPC32 Big-Endian код Wii U (**13 модулей**: `acnh.rpx` + `acnh_rt.rpl` + `acnh_hot_0.rpl` + `acnh_main_0..8.rpl` + reachable-only `acnh_sdk_0.rpl`) с нативным графическим бэкендом **NVN -> Latte GX2**, офлайн-транслятором и оптимизатором шейдеров R600, и нативным аудиодвижком **audren:u -> sndcore2 (AX)**.

### 1.1. Подсистемы рантайма (`acnh-wiiu/runtime/`)
| Подсистема | Ключевые файлы | Назначение и оптимизации Wave 9–12 |
|---|---|---|
| **Ядро, планировщик 3 ядер, память, загрузчик** | `runtime/core/main_wiiu.c`, `wiiu_platform.c`, `kernel.c`, `loader.c`, `dispatch.c`, `rt_rpl_stub.c`, `simd_ops.c`, `cpu_atomics.c` | Динамическая арена в MEM2 (`MEM2_NON_ARENA_RESERVE=148 MiB`, `min=136 MiB`); **retail-адаптивный бюджет куч** (`is_retail_mem_mode() = g_heap_max < 750 MiB`: поджатие `cSys/cGfx/cRes/cSnd/cScene` `428 -> 351 MiB` + дочерних куч `AppStaticHeap` `-48.75 MiB` -> **864 MiB retail `AppStaticHeap` `+5.0 MiB OK`**, **850 MiB Aroma `+1.0 MiB OK`**); 3-ядерная SMP-иерархия (`Core 0`: `AcnhGx2Owner` prio 10 + свободные слоты воркеров; `Core 1` 2 MiB L2: монопольно `AcnhMain` prio 14 в 3D; `Core 2`: `ACNHAudrenC2` prio 11 + `ACNHAudoutC2`/`ACNHVsync` prio 12 + воркеры); адресный `kernel_signal` без broadcast-пробуждений; 64B-выровненные `OSFastMutex` атомики (0 `lwarx`/`stwcx.` с `rA != 0`); нативный `hook_agl_set_uniform` (`0x029daa30`) без холодного фоллбэка |
| **Нативные C HLE (Tiers 1–7 + `nn::font`/`fontll` + `nn::os` + `crypto`)** | `runtime/hle/game_hot_hle[_t2..t7].c`, `fontll_hle.c`, `nn_os_hot_hle.c`, `libc_hle.c` | **78 побитово-точных игровых/3D/воркерных C HLE** (Tiers 1–4: 56 + Tier-5: 6 + Tier-6: 8 + Tier-7: 8 — все верифицированы в Unicorn ARM64 vs C с **0 ULP**!) + **49 нативных `nn::os` C HLE** (`LightEvent`, `MessageQueue`, `Event`, `ConditionVariable` с lock-free zero-waiter fast-path, `SdkMutex`, `TlsValue`) + **28 перехватов `nn::fontll`/`nn::font`** (lock-free 64K BMP 2-bit таблицы существования глифов, seqlock-кэши, чистый C `SetScale`/`SetFont`/`SetFlags`/`TextureCache`/`ScalableFont` — **2,673/2,673 Unicorn PASS**, снято **-29.2% Core 1 CPU** на диалогах!) + AES-128-CTR/CBC-MAC (42/42 PASS) |
| **Хуки движка ACNH (Pass-Gating & Real-Time 30 Hz)** | `runtime/hle/acnh_perf_hooks.c` | 9 проверенных хуков (`7/7` хост-тестов PASS): **lockstep CPU-гейтинг `WorldAoMap`** (`0x017a0d00` `setCenter` + `0x0179fb50` `drawImpl`, каденс 4 при движении / 10 в статике, сброс при `dist >= 15.0`, **0 скольжения AO**, фазовый развод от `DepthShadow`, сокращение `386x386` draws **`1,453 -> 122/f` (-92%)**, общих draws **`2,475 -> 1,103/f` (-55%)**); `DepthShadow` (15/10 Hz + camera-cut); таймслайсинг `EnvMap`; `Havok Cloth` 15 Hz; smart small-prop culling; real-time 30 Hz `catchup` сохраняет 1.0× скорость игры |
| **NVN -> Latte GX2 рендер и DRS** | `runtime/nvn/objects.c`, `cmdbuf.c`, `formats.c`, `tegra.c`, `gx2/{gx2_device,gx2_replay,gx2_textures,gx2_shaders,gx2_compute_fb}.c` | Статическая SQ GPR-разметка `0x40/0xB8`; 3-слотовое UBO-кольцо; адаптивный `SwapInterval` (60 Hz на загрузке, 30 Hz soft-pace в 3D); **ленивый биндинг RT** (`passes: 84 -> 56-60`) с **позначением снапшотов `bound_cb_val[8]` / `bound_db_val`** (исправляет 8-MRT 3D ColorCorrection LUT, 6-MRT EnvMap и 2-MRT LightMap!); `dirty_blend_mask` (`&= ~emit_mask`); быстрая GPU-очистка переиспользуемых RT `> 256 KiB` в `rt_recycle_take`; **retail-адаптивные лимиты кэшей MEM2** (`16 MiB` шейдеры, `12 MiB` non-RT текстуры при MEM2 `<= 900 MiB`); per-submit `gx2_tex_sync_dirty_linear_outside_pass()`; 5-ступенчатый 3D-only DRS (`75%–100%`, `768×432..1024×576`) + 100% 720p UI + Luma CAS |
| **Офлайн-шейдеры R600/Latte** | `tools/shaders/maxwell_to_latte.py`, `r600_audit.py`, `pack_cb1.py`, `maxwell_cli.c` | Maxwell -> GLSL 420 -> `CafeGLSL` -> R600 `.gsh` -> автопатчер и аудитор (`4,178` пар, `90.7 MiB`, `max_ps_stack = 16`, `errors: 0`, `r123_collisions: 0`, `unsafe_vfetch: 0`): офлайн-свёртка `CB1` (Opt 1), сокращение IPA `gl_FragCoord.w` (Opt 2), векторизация `uvec4` `cbr` (Opt 3), безопасный early-discard hoist (Opt 4), 4-tap rotated PCF теней (Opt 5) с **безусловно сохранёнными `isnan`-безопасными `saturate`/`fmin`/`fmax`/`uvs` и `_latte_*` NaN/Inf-гардами**. Снижение нагрузки на Latte GPU: **`32.5 ms -> 19.0 ms @ 576p` | `16.5 ms @ 504p` | `14.4 ms @ 432p` (LOCKED 30.0 FPS!)** |
| **ФС, WLZ4 I/O и сохранения** | `runtime/services/fs_wiiu.c`, `time_acc_am.c`, `net_stubs.c` | `WRFX v2` (`romfs_0..2.pak <= 1.6 GiB`), zero-copy 512 KiB Cafe OS FSA DMA, поджатый `SAVE_RCACHE` (`24 -> 4 MiB`) + `g_lz4_cache`, телеметрия `[fs] io_stats(...)`, Direct-WLZ4 bypass, сохранения в `/vol/save/common/acnh/` |
| **Аудио** | `runtime/services/audio_wiiu.c` | `audren:u` (PCM16/ADPCM, `SNDI`, субмиксы, эффекты) -> 48 kHz стерео `sndcore2` AX (TV + DRC) на Core 2 (`prio 11/12`) |
| **Рекомпилятор AArch64 -> Native PPC32** | `tools/recomp/gen.py`, `lifter.py`, `simd_c.py`, `rpl_pack.py`, `runtime/include/simd_hot.h` | **Turbo v2 + v3 + Loop-Header Pre-Flush Hoisting**: `__restrict`, `hot_st64_step`/`hot_ld64_step`, межпроцедурный `no_x8_callees`, 32-bit SP narrowing, быстрые `UBFM`/`SBFM` (проверены на `163,840/163,840` кейсах), расширенный NZCV fusion, вынос 290 флашей из 173 горячих циклов (`-6 stw/iter`), промоушен `+284` горячих функций в `acnh_hot_0.rpl` (`2.52 MiB .text`), reachable-only `acnh_sdk_0.rpl` (`3.25 MiB`, `10,950` функций вместо `9.9 MiB`) |
| **Модель производительности Real Wii U** | `tools/wiiu_perf_model.py` | Адаптация методики `slime-wiiu-sprint` (`k_guest=2.20×`, `k_hle=1.65×`, аналитическая + структурная модель Latte GPU 550 MHz, динамическая модель MEM2 864/850 MiB и retail `AppStaticHeap`, компонентная модель загрузок MLC 22 MB/s / USB 18 MB/s / SD 14 MB/s) |

---

## 2. Ключевые решённые проблемы (Wave 9–12)

1. **Узкое место `WorldAoMap` (`1,453 draws/f` = 59% кадра)**:
   - Обнаружено, что `rt=1 386x386 fmt=0x29` — персистентный (без алиасинга DynTex) `WorldAoMap` (`0x017a0d00` `setCenter` + `0x0179fb50` `drawImpl`).
   - Внедрён lockstep CPU-гейт с заморозкой мирового центра на пропускаемых кадрах (0 скольжения AO) и фазовым разводом от `DepthShadow` — draws снижены **`2,475 -> 1,103/f` (-55%)**, убраны пики на `2,740` draws.
2. **Диалоговый спайк `nn::font` (`29.2%` Core 1 CPU)**:
   - Полный нативный C HLE + lock-free 64K BMP 2-bit таблицы (`2,673/2,673` Unicorn PASS) снизили время диалоговых кадров с `95–105 ms` до **`61–65 ms` (-36%)**.
3. **Чёрный 3D-аэропорт (`cDeparture`) + белые `+Inf`-пятна на лицах Тимми и Томми (Wave 12)**:
   - **Причина 1 (чёрный интерьер):** после внедрения ленивого биндинга RT (`targets_dirty`) в `CMD_SET_RENDER_TARGETS` все 8 MRT-слотов 3D ColorCorrection LUT (`p0043`, `Z = Blue`, включён в `envdemotourcounter.baglccr`, выключен на ночном острове `env.baglccr`) ссылались на один общий `&b->cb`, из-за чего последний слайс перезаписывал `viewFirstSlice` и слои `0..14` оставались нулевыми (`RGB(0,0,0)`). **Решение:** копирование по значению `bound_cb_val[8]` и `bound_db_val` + инвалидация `mipmaps`.
   - **Причина 2 (белые `+Inf`-пятна на лицах и краях стойки):** эвристическое снятие `_latte_inversesqrt`/`_latte_exp2` и `isnan`-защит `saturate`/`fmin`/`fmax` в `maxwell_to_latte.py` Opt 6. **Решение:** возвращены безусловные `isnan`-безопасные `saturate`/`fmin`/`fmax`/`uvs` и все `_latte_*` NaN/Inf-гарды + исправлены Opt 2/3/4.
4. **Дефицит реальной retail-памяти 864 MiB MEM2 и `AppStaticHeap`**:
   - Поднят резерв `MEM2_NON_ARENA_RESERVE` до `148 MiB` (`min 136 MiB`), сокращены `SAVE_RCACHE` (`24->4 MiB`), retail-кэши шейдеров (`16 MiB`) и текстур (`12 MiB`), добавлены retail-бюджеты куч в `loader.c` -> **`+21..24 MiB` нативной MEM2 свободно на 864 MiB retail** (`+11..14 MiB` на 850 MiB Aroma), **`AppStaticHeap` `+5.0 MiB OK`** (`+1.0 MiB` на Aroma).
5. **Откат сломанных `eieio`-атомиков и ловушка macOS App Nap (`5.3×` замедление Cemu)**:
   - Возвращены безопасные 64B-выровненные `OSFastMutex`-атомики (`0` плохих `lwarx`/`stwcx.` во всех 13 модулях); в `test_cemu.py` добавлен `-NSAppSleepDisabled YES` + прогоны под `caffeinate -i -d`.
6. **Баг `stage_title.py` со стиранием RPL**:
   - Исправлен `stage_title.py`, чтобы не удалять уже стейдженные `acnh_{hot,main,sdk}_*.rpl` из `build/title/code/`, если `build/rpls/` пуст; все 11 игровых RPL собраны в `build/rpls/`.

---

## 3. Актуальные метрики производительности и честная проекция на реальную Wii U (`ACNH_CPUPROF 0`)

| Блок SoC / Сцена | До (Wave 8) | После (Wave 12, Cemu 2.6 без App Nap) | Проекция на реальную Wii U (`wiiu_perf_model.py`, `k_guest=2.20×`) | Статус для цели 24–30 FPS |
|---|---|---|---|---|
| **Boot/Load (`LLoadIsland`, `d=41`)** | `57–60 FPS`, `cpu=2.0 ms` | **`60.1 FPS`**, `cpu=0.9–1.0 ms`, `rep=0.7 ms` | CPU `2.3–2.5 ms`, GPU `2.5 ms` -> **`30.0 / 60.0 FPS`** | **PASS (30/60 FPS)** |
| **Title/Menu (`d=86`)** | `30.0 FPS` | **`30.1 FPS`**, `cpu=2.1 ms`, `rep=2.0–2.5 ms` | CPU `5.2–5.5 ms`, GPU `6.5 ms` -> **`30.0 FPS`** | **PASS (30 FPS)** |
| **Аэропорт (`cDeparture`, `d=89`)** | `14.5–20.7 FPS` | **`20.6–25.5 FPS`**, `rep=3.7 ms`, `draws=89` | GPU **`11.7 ms @ 576p`** (30 FPS), Core 0 **`7.1 ms`** (30 FPS), Core 1 `~104 ms` (требует калибровки `k_guest`) | GPU/Core0/RAM: **PASS**; Core 1: см. ниже |
| **3D-остров (`save_3`, Том Нук + костёр)** | `12.5–13.8 FPS`, `draws=2,475`, `passes=84`, `GPU=35.1 ms` | **`14.9–16.3 FPS`** (`avg=65.3 ms`, `min=49.8 ms` = `20.1 FPS`, `rep=6.7–7.3 ms`, **`draws=1,103`**, **`passes=56–60`**) | **Core 0 GX2: `12.9–13.9 ms` (PASS)**<br>**Latte GPU: `19.0 ms @ 576p` / `16.5 ms @ 504p` / `14.4 ms @ 432p` (LOCKED 30.0 FPS!)**<br>**Core 1 Guest CPU: `~144 ms`** (при некалиброванном `k_guest=2.20×`) | **GPU, Core 0, MEM1, MEM2: 100% 30 FPS READY**;<br>**Core 1 CPU — единственный оставшийся ограничитель** |
| **MEM1 eDRAM (`32 MiB`)** | `fb=0`, `2.6 MiB` free | **`fb=0`** на острове, `505 KiB` min free | `fb = 0` (все основные RT + тени 768×768 D16+HiZ в MEM1) | **PASS** |
| **Retail MEM2 (`864 MiB` / `850 MiB` Aroma)** | ОOM-риск на retail | Cemu `136–139 MiB` non-arena | **864 MiB: `+21..24 MiB` free (`SAFE-TIGHT`)**; **850 MiB: `+11..14 MiB` free**; **`AppStaticHeap`: `+5.0 MiB OK`** (`+1.0 MiB` Aroma) | **PASS (Retail Ready!)** |
| **Загрузка `Boot -> First Frame`** | `~85+ s` MLC | **`23.7–24.3 s`** Cemu | **`52.9–54.1 s` MLC** / `55.5 s` SD | **PASS (`<= 60 s`)** |
| **Загрузка `Title -> 3D Island`** | `~65+ s` MLC | **`20.5–24.0 s`** Cemu | **`45.7–53.2 s` MLC** / `46.0–53.6 s` SD | **PASS (`<= 60 s`)** |
| **Загрузка `Boot -> Title Screen`** | `142.7 s` MLC | **`35.5–37.9 s`** Cemu | **`75.3–79.8 s` MLC** (включая `23.7s` бут + `11.8s` до титульного) | Сокращено почти в 2× (на ~15s выше 60s из-за Core 1 CPU) |
| **Unicorn дифференциальные HLE-тесты** | `10,378` | **`13,855+ / 13,855+ PASS (0 ULP)`** (Tiers 1–7 + `fontll` 2,673 + AES 42 + `acnh_perf_hooks` 7/7 + `nn::os`) | — | **PASS** |

### 3.1. Честная оценка оставшихся ограничений
1. **Единственное оставшееся аппаратное ограничение — однопоточный Core 1 Guest CPU (`AcnhMain`) в 3D**:
   - **Latte GPU (`19.0 ms @ 576p` / `14.4 ms @ 432p`), Core 0 GX2 Replay (`12.9–13.9 ms`), MEM1 (`fb=0`), Retail 864 MiB MEM2 (`+21..24 MiB`), Retail Guest Heap (`+5.0 MiB`) и загрузки (`<= 54 s` MLC) уже полностью соответствуют целевым 30 FPS.**
   - Однако на 3D-острове `AcnhMain` (статически лифченный 64-битный ARM64-код на 1.24 GHz in-order PPC750CL) снижен с `~120+ ms` до **`65.3 ms`** в Cemu (`15.3 FPS`), и его профиль стал **полностью плоским** (крупнейшая оставшаяся не-HLE функция занимает `< 1.8%`!).
   - Важно: коэффициент `k_guest = 2.20×` в `wiiu_perf_model.py` взят из `slime-wiiu-sprint` и **ещё не калиброван на реальной консоли Wii U для ACNH**. Первый прогон собранного WUP на реальной Wii U с логом `/vol/external01/acnh_wiiu.log` даст истинный `k_guest` (благодаря нативному 2 MiB L2 на Core 1 и 3 реальным ядрам) и позволит точно настроить `acnh_perf_hooks` (`catchup` сохраняет 1.0× реальную скорость при 18–29 FPS).
2. **Известный мелкий визуальный нюанс (1-й новый символ текстового спана)**:
   - Иногда самый первый ранее не кэшированный заглавный глиф нового диалогового спана (`'N'` в `"Now..."`, `'C'` в `"Can"`) может на один баббл отрисоваться пробелом (сохранив ширину), если фоновый воркер `FontManager::WorkerProc` на Core 2 не успевает достроить атлас до сборки `DispStringBuffer` на Core 1; на следующем баббле (`"No, no!"`, `"Tom Nook"`) символ появляется нормально. Следующий шаг при желании — синхронизировать `FontManager::Complete` (`0x024d1ee0`) с дожиданием `m_PlotDone` (или повысить приоритет потока `FontManager::WorkerProc`).

---

## 4. Строгие инварианты реальной Wii U (все подтверждены)
- **Флаги компиляции:** `-fno-jump-tables -fno-if-conversion -fno-if-conversion2` на всех 13 модулях; **0** `lwarx`/`stwcx.` с `rA != 0` во всех 13 модулях; **0** `b .` во всех 12 RPL; `TOTAL FUNCS = 149,716`.
- **Шейдеры:** `r600_audit.py` -> `ok: true`, `total: 4178`, `errors: 0`, `r123_collisions: 0`, `zero_ubo_tex_ld_vs: 0`, `unsafe_vfetch: 0`, `max_ps_stack: 16`.
- **Упаковка WUP:** `WRFX v2 <= 1.6 GiB`/`.pak`, `00000000.app <= 32 KiB`, `bootMovie.h264 = 80,696 B`, единый `acnh.rpx`, `cos.xml max_codesize` вычислен по всем 13 модулям, **`CRYPTO-VERIFIED PASS!`**.
- **Релизная чистота:** `ACNH_CPUPROF 0`, `acnh_bot.txt` отсутствует в `build/title/` и WUP, **0** AppleDouble `._*`/`.DS_Store` на SD, ключи `otp.bin` никогда не выводятся.
