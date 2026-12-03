# Постмортем Waves 23–26, карта ресурсов Real Wii U и анализ переноса нагрузки на Latte GPU

**Дата:** 1 декабря 2026  
**База верификации:** исходный код `acnh-wiiu` (`runtime/`, `tools/`, `Makefile`), калибровочная модель [wiiu_perf_model.py](../tools/wiiu_perf_model.py) (`real_wiiu_boot4..7.log`), логи прогонов [w26_final_soak/acnh_wiiu.log](../build/diagnostics/w26_final_soak/acnh_wiiu.log), [w25_island_soak/acnh_wiiu.log](../build/diagnostics/w25_island_soak/acnh_wiiu.log), [w25_soak_v3/cemu.log](../build/diagnostics/w25_soak_v3/cemu.log) и [w24_island_prof/acnh_wiiu.log](../build/diagnostics/w24_island_prof/acnh_wiiu.log).  
**Предыдущий снимок состояния:** [STATUS_2026-12-01.md](STATUS_2026-12-01.md) (сборка `2026-11-30-gfx-r16`).

---

## Раздел 1. Незафиксированные проблемы (Waves 23–26): причины, исправления и системная защита на будущее

После фиксации [STATUS_2026-12-01.md](STATUS_2026-12-01.md) (где прогон `r16` упал на `189.65 s` из-за исчерпания дескрипторов Vulkan, а UI-скачок `+12.99 px`, пропадающие буквы, повреждение сейва, пропавшие пляжи и др. оставались открытыми) в волнах 23–26 были расследованы, устранены и проверены следующие критические проблемы.

### 1.1. Краш Cemu Vulkan: исчерпание пула `131,072 TextureSamplers`
- **Симптом:** В длительных прогонах (`r16` на `+189.65 s`) Cemu v2.6 аварийно завершался по `SIGABRT` (`signal 6`, `Failed to allocate descriptor sets`) при достижении лимита `131,072` (фактически `131,063`) `TextureSamplers`.
- **Коренная причина:** Динамические буферы констант (`cb0`, `VS`/`FS` UBO) и `GMem`, проецируемые в 2D-текстуры (`UINT_R32_G32_B32_A32`, ширина `256`, `LINEAR_ALIGNED`, `4,096 B/строка`) для чтения через `texelFetch()`, выделялись со скользящими адресами из кольцевого буфера. Для каждого уникального адреса Cemu создавал новый `LatteTextureVk` и дескриптор сэмплера, что монотонно исчерпывало пул Vulkan.
- **Исправление:** В [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L403-L518) (`tex2d_pool_setup()`, `tex2d_pool_init_tier()`, `tex2d_pool_alloc()`, `tex2d_pool_wrap()`) внедрены 4 изолированных по стадиям двубуферных (ping-pong) пула в MEM2 с жёстко фиксированными адресами:
  - `s_cb0_tex2d_pool`: `2 × 32 XS` = `64` слота (`512 KiB`);
  - `s_fs_tex2d_pool`: `2 × (48 XS + 16 S + 8 M)` = `144` слота (`2,496 KiB`);
  - `s_vs_tex2d_pool`: `2 × (96 XS + 36 S + 12 M)` = `288` слота (`4,608 KiB`);
  - `s_gmem_tex2d_pool`: `2 × (32 XS + 20 S + 8 M)` = `120` eager слотов (`2,400 KiB`) + `8` lazy слотов (`L`/`XL`).
  - Итого: жёсткий потолок **`616` eager (`624` max)** адресов `LatteTextureVk` и **`10,016 KiB` (`9.78 MiB`)** eager MEM2; регистры `GX2Texture` предвычисляются однократно через `gx2_init_texture_regs_cpu_be()`.
- **Результат:** В `w25_island_soak` и `w26_final_soak` зафиксировано `t2w=0` на всех 61 контрольных снимках `[gx2/tex2d]`; исчерпание дескрипторов полностью устранено. Закреплено тестом [tools/test_tex2d_pool.py](../tools/test_tex2d_pool.py).

### 1.2. Скачок 2D UI (`+12.99 px`), дрожание и «гигантский курсор»
- **Симптом:** При валидных CPU-кривых и матрицах край диалогового окна скакал на `~12.99 px` с обратным отскоком на соседнем кадре, курсор дрожал и кратковременно растягивался до «гигантского» размера.
- **Коренная причина:** Cemu v2.6 **игнорирует** `GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, ...)` для переиспользуемых адресов текстур и проверяет изменение содержимого через выборочный `_quickStochasticHash()`. При мелких правках UI-uniforms внутри переиспользуемого слота `Tex2dPool` стохастическое хеширование промахивалось мимо изменённых байтов и выдавало ложный cache-hit с матрицей/масштабом предыдущего draw или предыдущего кадра.
- **Исправление:** В [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L407-L423) и [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L4101-L4161) каждый динамический слот `Tex2dPoolSlot` получил `+1` дополнительную sentinel-строку (`tex_h = data_rows + 1`: `256×2`, `256×5`, `256×17`, `256×65`, `256×257`). При каждой загрузке `fill_tex2d_sentinel_row()` записывает по `y = data_rows` монотонный счётчик `s_tex2d_nonce` (`n ^ c`, шаг константы `0x9e3779b9u`) с шагом 16 байт (`256` записей на `4,096 B`), гарантированно меняя результат `_quickStochasticHash()` и оставаясь 100% невидимой для целочисленного `texelFetch()` (`y < data_rows`).
- **Результат:** Скачки края UI и «гигантский курсор» исчезли; инвариант закреплён в [tools/test_tex2d_pool.py](../tools/test_tex2d_pool.py).

### 1.3. Пропадающие кириллические глифы (`И`, `Е`, `ъ`, `Т`)
- **Симптом:** В русских диалогах и меню часть кириллических букв заменялась пустыми пробелами без повторной отрисовки со стороны `nn::font`.
- **Коренная причина:** Гонка флага `FlagMask_Plotting` (`0x02` по смещению `+0x38` узла глифа) между `ScalableFont::GetGlyph` (`0x02904a70`), `CompleteTextureCache` (`0x02908200`, хвост `0x02904170`) и фоновой растеризацией `UpdateTextureCache` (`0x029076f0`) на Core 2:
  1. `CompleteTextureCache` безусловно снимал `FlagMask_Plotting` со всех узлов, включая стоящие в очереди `need-plot` (`tc + 0x50`).
  2. Ранняя версия ретрая считала глиф готовым при `charWidth (+0x4c) != 0`, хотя `UpdateTextureCache` заполняет `charWidth` **раньше** `leftBearing (+0x4e)`, `ascent (+0x50)`, пикселей атласа и сброса D-кэша Core 2.
- **Исправление:**
  1. В [runtime/core/loader.c](../runtime/core/loader.c#L3630-L3789) введены атомарные `s_font_update_in_flight` и `s_font_update_epoch`, обёртки `hle_font_update_tex_cache_wrap()` (`0x029076f0`), `hle_font_complete_tex_cache_wrap()` (`0x02908200`) и доработанная `hle_font_get_glyph_w22()` (`0x02904a70`) с двойной проверкой `font_node_plot_done()` (`s_font_update_in_flight == 0` до и после чтения `charWidth` и проверки списка `tc + 0x50`, ограниченное ожидание до `50 ms` при активном батче / `12 ms` в простое) и восстановлением `0x02` на незавершённых узлах `need-plot`.
  2. В [runtime/nvn/gx2/gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c#L2218-L2255) функция `gx2_tex_notify_font_atlas_updated()` под `#ifdef __WIIU__` выполняет `DCFlushRange()` всех отслеживаемых линейных атласов шрифта на Core 2 **до** инкремента `s_font_atlas_write_gen` и выставления `s_linear_tex_explicit_dirty = 1`, гарантируя последующий `GX2Invalidate(CPU_TEXTURE)` на Core 1.
- **Результат:** Пропуски кириллических глифов устранены (в `w25_island_soak` зафиксированы ретраи `retried=1 ret=0 failed=0`).

### 1.4. Повреждение 2-й области хэша `main.dat`
- **Симптом:** При загрузке созданного сохранения игра отклоняла `main.dat` как повреждённый из-за несовпадения контрольной суммы MurmurHash3 во 2-й области (`offset 0x1d6e58`, длина `0x323384`).
- **Коренная причина:** Для экономии `14.12 MiB` RAM на Wii U `SaveMgr` алиасит shadow-буферы напрямую на живые структуры (`shadow == live`). При асинхронной записи на `SaveProcThread` возникали два дефекта: (1) TOCTOU-гонка — `AcnhMain` изменял живые данные региона #2, пока `SaveProcThread` считал хеш и шифровал буфер; (2) in-place шифрование в `0x01f29600` (`EncryptAes128CtrPartial(dst=shadow, src=shadow)` по `lr=0x01f29744`, запись, затем обратная расшифровка по `lr=0x01f297a0`) временно превращало живую игровую RAM в шифротекст.
- **Исправление:**
  1. **Синхронная запись на `AcnhMain`:** [runtime/core/loader.c](../runtime/core/loader.c#L2852-L2894) — `hle_save_thread_push_job()` (`0x010d45c0`, `lr=0x01faf278`, метод `0x01fb2f10`) перехватывает биты записи `req_flags & 0x38` и синхронно вызывает `SaveProc::executeSave` (`0x01fb3010`) на `AcnhMain` (чтения `bits [2:0]` остаются асинхронными на `SaveProcThread`, а физический коммит на диск уже асинхронен на Core 2 в `fs_wiiu.c`). В `w26_final_soak` подтверждены синхронные записи `[save] sync write on AcnhMain req_flags=0x108`.
  2. **Нативный `MurmurHash3_x86_32`:** [runtime/hle/libc_hle.c](../runtime/hle/libc_hle.c#L1217-L1279) и [runtime/core/loader.c](../runtime/core/loader.c#L5194-L5195) (`hle_murmur3_32_seed0` `0x01025220`, `hle_murmur3_32` `0x01025230`) ускоряют расчёт контрольных сумм на порядок.
  3. **Потоковый AES-128-CTR без шифрования RAM на месте (`SaveStreamCrypt`):** [runtime/hle/libc_hle.c](../runtime/hle/libc_hle.c#L986-L1060) и [runtime/services/fs_wiiu.c](../runtime/services/fs_wiiu.c) — при `lr=0x01f29744` параметры шифра сохраняются в `s_save_stream_crypt`, гостевой буфер остаётся plaintext; `IFile::Write` вызывает `save_stream_crypt_read()`, шифруя поток на лету напрямую в буфер файла, а ответный вызов `lr=0x01f297a0` просто сбрасывает `active = 0` (вдвое меньше CPU на AES).
- **Результат:** `24/24 PASS` в [tools/test_save_crypto_murmur.py](../tools/test_save_crypto_murmur.py); независимая проверка всех 19 регионов `main.dat` и соседних `.dat` через [tools/check_save_integrity.py](../tools/check_save_integrity.py) проходит без ошибок.

### 1.5. Пропавшие прямоугольные куски земли
- **Симптом:** При облёте и беге по острову исчезали целые прямоугольные тайлы травы/земли.
- **Коренная причина:** Эвристика `enable_small_prop_cull` (отсечение объектов со сферой `spr < 7.5f`) применялась внутри `hle_game_0166cf30` (`FieldUnitModelMgr`). Фактический радиус ограничивающей сферы `10×10` тайла земли `FldUnit` равен `5√2 ≈ 7.071 < 7.5f` (а у FSHP тела игрока `PlayerBody` — `0.36..5.83`), из-за чего валидный рельеф вырезался.
- **Исправление:** В [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c#L283) отключено `cfg->enable_small_prop_cull = false`, а из [runtime/hle/game_hot_hle_t3.c](../runtime/hle/game_hot_hle_t3.c#L1781-L1799) полностью удалён `small_prop_cull` внутри `hle_game_0166cf30` (оставлена только безпотерьная проверка теневых каскадов `helper_shadow_in_any_cascade()`, не влияющая на видимость основного прохода `w26`).
- **Результат:** Прямоугольные «дыры» в рельефе полностью устранены.

### 1.6. Бежевый прямоугольник поверх минут часов HUD и пропавший день недели
- **Симптом:** На часах HUD (`LClock`) вместо минут рисовался сплошной бежевый/кремовый блок (`11: [box]`), а плашка дня недели отсутствовала.
- **Коренная причина:** Оффлайн-транслятор шейдеров [tools/shaders/maxwell_to_latte.py](../tools/shaders/maxwell_to_latte.py) (`discover_extra_bnsh_pairs()`) сканировал `exefs`, `Swkbd`, `System`, `Shader/apkg`, `Effect/*`, но пропускал каталог `Layout/*.zs`, где хранятся BNSH-шейдеры UI-архивов (`LClock`, `MenuDevice`, `MyDesignEdit`, `Catalog`, `MsgWin`, `WorkBench` и др.). Отсутствующие шейдеры падали на fallback-заливку.
- **Исправление:** В [tools/shaders/maxwell_to_latte.py](../tools/shaders/maxwell_to_latte.py#L2899-L2910) добавлено рекурсивное сканирование `Layout/*.zs` и `Layout/*.szs` (с поддержкой Zstd и WLZ4).
- **Результат:** Скомпилирован **`+121`** новый шейдер (включая все 3 варианта `LClock`), всего `4,299` шейдеров в паке, счётчик промахов в игре `sh_miss=0`.

### 1.7. Отставание волос/одежды, рваные анимации, мерцание тени козырька палатки
- **Симптом:** Волосы и рубашка персонажа отставали от модели, бабочки/рыбы/ветряки/флаги и скелеты шли с пониженной частотой, тень козырька палатки Бюро услуг мерцала, а на острове периодически чернели деревья и пропадал DOF.
- **Коренные причины:**
  1. `ubo_ring_flush_dirty()` делал голый `DCFlushRange()`, который не уведомляет `LatteBufferCache` в Cemu v2.6 → устаревшие/нулевые UBO на чередующихся половинах кольца (чёрные деревья, сломанный DOF).
  2. При пропуске SSAO в `hle_perf_ssao_draw()` текстура `TexA` (`512×288 R8`) освобождалась, но флаг `*(this + 0x420) + 0x6c8` оставался равен `1`; последующий нехукнутый `f_2b265b0` (`ShadowMask`) выделял ту же `TexA` как собственный RT и одновременно биндил её как входную текстуру SSAO → RT/Tex feedback-мерцание тени козырька.
  3. Потерьные временные гейты (`gate_phive_cloth` с аномалией `nz < -12` живой камеры пропускал 50% видимой ткани; `gate_havok_cloth`, `enable_actor_phase_stagger`, `enable_skel_stagger` и `ModelBindLightComponent` `0x0104b9d0` в `gate_comp_vtable`) резали частоту видимой ткани, скелетов и освещения.
- **Исправление:**
  1. [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c#L1724-L1749): `ubo_ring_flush_dirty()` **всегда** вызывает `GX2Invalidate(GX2_INVALIDATE_MODE_CPU | modes, base + start, end - start)` (работает и на реальной Latte, и в Cemu).
  2. [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c#L3258-L3302): `hle_perf_ssao_draw()` сохраняет и обнуляет байт `*(this + 0x420) + 0x6c8 = 0` на время пропуска SSAO, а `hle_perf_ssao_release()` восстанавливает его.
  3. [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c#L280-L318): отключены `gate_havok_cloth = false`, `gate_phive_cloth = false`, `enable_actor_phase_stagger = false`, `enable_skel_stagger = false` (полные 30 Гц благодаря нативным C HLE ткани); из `gate_comp_vtable` убраны визуальные компоненты (`ModelBindLightComponent`, `BodyComponent`, `FtrActionRoot`, `Field`).

### 1.8. Зелёные 4×4 пиксельные блоки на глазах Тома Нука, особых NPC, жителей и игрока
- **Симптом:** Вдоль контрастных границ радужки, белка и век на глазах персонажей появлялись оливково-зелёные квадраты `4×4` пикселя.
- **Коренная причина:** При конвертации ASTC → BC1/DXT1 (`0x1A`) 4×4-блочное квантование RGB565 интерполировало тёмно-коричневый, белый и синий/бирюзовый в одном блоке, порождая паразитные оливково-зелёные оттенки (усиливавшиеся при половинном даунскейле мип-0).
- **Исправление:** В [tools/assets/convert_romfs.py](../tools/assets/convert_romfs.py#L239) и [convert_romfs.py](../tools/assets/convert_romfs.py#L465-L470) для всех текстур `mEye_Alb.*` включена безпотерьная перекодировка в несжатый `128×64 RGBA8_SRGB` (`0x0B06`, ~`44 KiB/tex`), а в [tools/assets/downscale_wiiu_textures.py](../tools/assets/downscale_wiiu_textures.py#L40) они защищены от половинного даунскейла мип-0. Перекодированы все **462 модели персонажей (`7,392` текстуры `mEye_Alb`)** с автоматическим пересчётом `ResourceSizeTable.srsizetable` (RSTB).
- **Результат:** **`0`** зелёных артефактных пикселей на глазах.

### 1.9. Краш `w25_soak_v3` (`f_115e200`, `signal 10` в `mallinfo`) и зависание `f=3206`
- **Симптом:** В [w25_soak_v3/cemu.log](../build/diagnostics/w25_soak_v3/cemu.log) и [w25_soak_v3/acnh_wiiu.log](../build/diagnostics/w25_soak_v3/acnh_wiiu.log) на `+79.65..80.42 s` зафиксированы `188,417` срабатываний `[oob-guard] RD8 ea=0x413513c0 lr=0x0115e604`, повреждённый `OSThread 0x41383840` (`Pri 444277960`, `UNDEFINED`) и падение `Error: signal 10` (`SIGBUS`) на `IP 0x021ba3b4` в `acnh.mallinfo+0x24` (`wiiu_mem2_free_bytes`), а в параллельных прогонах — зависание на кадре `f=3206`.
- **Коренная причина:** `powerpc-eabi-gcc` на `-O2`/`-O3` по умолчанию использует `-ffp-contract=fast`, самопроизвольно сливая `fmul` + `fadd` в одну FMA-инструкцию `fmadds`. Внутри Hoare quicksort (`f_115e200`) компилятор сгенерировал асимметричные `fmadds` (сливая X-компоненту в pivot/left и Z-компоненту в right), что давало расхождение в **1 ULP** на **17%** пар векторов. Нарушение строгого слабого порядка в **44.3%** сортировок приводило к бесконечному циклу (`f=3206`) или бесконечной рекурсии, которая переполняла 64 КБ PPC-стек потока прямо в соседний `OSThread` и кучу MEM2.
- **Исправление:** Глобально добавлен флаг **`-ffp-contract=off`** во все профили сборки: [Makefile](../Makefile#L44-L62) (`CFLAGS`, `RPL_CFLAGS`, `HOT_CFLAGS`, `COLD_CFLAGS`), [tools/recomp/rpl_pack.py](../tools/recomp/rpl_pack.py#L31-L60) и модульные тесты. В `f_115e200` получено **`0` паразитных `fmadds`**, при этом настоящие ARM64 FMA-инструкции по-прежнему транслируются через явный `__builtin_fmaf()` в одну аппаратную `fmadds` без потери производительности.

### 1.10. Чёрные деревья в речи Тома Нука и чёрные камни в воде (регрессия W25)
- **Симптом:** После внедрения 3-ядерного SMP-рендерера Tier-22 в речи Тома Нука деревья и сорняки, а на берегу — океанские камни и пена стали отрисовываться сплошным чёрным цветом.
- **Коренная причина:** В [runtime/hle/game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c):
  1. `t22_run_dm_chunk_task()` (ранее строка 613, ныне [строка 650](../runtime/hle/game_hot_hle_t22_render_smp.c#L619-L652)) передавал в `f_2a29b80` общий базовый `p->dm_sort_key` вместо уникального `chunk->sort_key`. При финальной сортировке списков нестабильным `sead::PtrArrayImpl::heapSort` (`0x02a09530` из `f_2a2b0c0` → `f_2a28b60`) чанки с одинаковыми ключами переставлялись **раньше** stateful-барьера `0x02ab4980` (`gsys::Layer3D::draw_`, переключающего RenderBuffer/G-Buffer), а дополнительные ключи сталкивались со слотом `"Post"`.
  2. Поле кэша `agl::DrawContext +0x101` (`mShaderMode`) не сбрасывалось при запуске параллельного чанка и после волны на вызывающем ядре, что могло пропускать бинд шейдера/режима.
- **Исправление:** В [runtime/hle/game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c#L91-L99), [строки 529–533, 629–652](../runtime/hle/game_hot_hle_t22_render_smp.c#L625-L652), [строки 1975–2012](../runtime/hle/game_hot_hle_t22_render_smp.c#L1975-L2012):
  - Каждый плоский depth-1 sub-DL получает строго уникальный монотонный `chunk->sort_key` в бюджете `T22_LAYER_KEY_BUDGET = 0x100u` (`[base_key+1 .. base_key+0x100]`), слот `"Post"` сдвигается на `out_post_key <= base_key+0x101`, а в SubDraw-режиме (`display+0x710 & 0x40`) используется фиксированный непересекающийся шаг `step_stride = 0x100 / num_steps`.
  - Введён полный 5-PC denylist всех `applyRenderBuffer` DrawMethod (`0x02ab4980`, `0x0175ab10`, `0x0247b340`, `0x02c806d0`, `0x0176a660`).
  - Добавлен обязательный сброс `mShaderMode` (`draw_ctx + 0x101 = 0`) на каждом воркере и после параллельной волны.
  - В [tools/test_game_hot_hle_t22_render_smp.py](../tools/test_game_hot_hle_t22_render_smp.py#L1549-L1635) добавлен автоматический тест с **реальным нестабильным `sim_heapsort_dls()`** (`SMP Test 6`, 20 кадров: `stale=0 collisions=0 races=0`).

### 1.11. OOM пляжей (`Model/FldOut*`), `AppStaticHeap` OOM и просадка MEM2 до `167M` (+ обход Tier-23 HLE)
- **Симптом:** Отсутствовали южный/восточный/западный пляжи; попытка разблокировать `Model/FldOut*` привела к OOM в `ResUnitMgr`, `AppStaticHeap`, `XLink::Objects` и `PocketMenu`; свободная нативная MEM2 в `w25_island_soak` проседала до **`167M`** (`+19M` retail / `+14M` Aroma — **FAIL**), а в 32 MiB MEM1 простаивало до 16 MiB из-за фрагментации. Дополнительно обнаружился тихий обход 46 новых HLE Tier-23 через прямые intra-RPL вызовы и 1-инструкционный thunk `0x02ab7c50`.
- **Коренные причины:**
  1. `root_overhead = 8M` в `loader.c` был меньше реальных **`9.86M`** (`4M` compact malloc + `~5.86M` `sead::SystemManagers`).
  2. Разблокировка `Model/FldOut*` притянула на старте **84 файла предзагружаемых коллизий `Model/FldOut*_pbc`** (`+4.48 MiB`).
  3. `OVERFLOW_INIT_MAX = 16 KiB` в `cmdbuf.c` и накопление старых слотов держали `~26.1 MiB` overflow-буферов (`w25_island_soak`: `now 26075 KiB`).
  4. `rt_tier_allow_mem1()` в `gx2_textures.c` требовал **единый непрерывный блок** размером `image_size + reserve` вместо раздельной проверки `contig >= image_size` и `total >= image_size + reserve`, выталкивая RT в MEM2.
  5. Статический кэш `s_fetch_cache` в `gx2_shaders.c` занимал избыточные `.bss` (`FETCH_CACHE_CAP = 1024`).
- **Исправление:**
  - [runtime/core/loader.c](../runtime/core/loader.c#L597-L615): возвращён `root_overhead = 10M` (retail); бюджеты под `728 MiB` арену (`676M` heap / `666M` usable): `cSys=95, cGfx=59, cRes=65, cSnd=19, cScene=114, cOthers=314 MiB`; `AresMemoryMgrLayoutHeap` расширен `2.0M → 2.5M`; пулы `0x039d4e10` = `[20.625, 31.75, 0.125] MiB`.
  - [runtime/core/loader.c](../runtime/core/loader.c#L4141-L4145): заблокированы 52 `Model/FldOutSea*` и **84 `Model/FldOut*_pbc` (`+4.48 MiB`)** при полном сохранении всех 20 визуальных полос пляжей/скал/аэропорта/рек.
  - [runtime/core/main_wiiu.c](../runtime/core/main_wiiu.c#L294-L307): `ideal_min_arena = 728M`, резерв нативной MEM2 `136M` (`122M` жёсткий минимум для Aroma).
  - Возвращено **`+25..35 MiB` нативной MEM2**:
    - [runtime/nvn/cmdbuf.c](../runtime/nvn/cmdbuf.c#L30) и [cmdbuf.c](../runtime/nvn/cmdbuf.c#L477-L498): `OVERFLOW_INIT_MAX` `16K → 2K` (`0x800u`) + обрезка отработанных нетекущих слотов `s != o->slot` (объём overflow упал с `26,075 KiB` в `w25_island_soak` до **`9,483 KiB`** в `w26_final_soak` — **`-16.2 MiB`**!).
    - [runtime/nvn/gx2/gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c#L403-L493): разделены `need_contig` и `need_total` в `mem1_has_room()` / `rt_tier_allow_mem1()` (`Tier 2`: `+3.0M total`, `Tier 3`: `<=6M`, `+4.5M total`).
    - [runtime/nvn/gx2/gx2_shaders.c](../runtime/nvn/gx2/gx2_shaders.c#L718) + [gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h): `FETCH_CACHE_CAP` `1024 → 512`, `VBO_SWAP_FIELDS_MAX = 8` (`.bss` **`-1.55 MiB`**).
  - [tools/recomp/gen.py](../tools/recomp/gen.py#L386-L400) + [loader.c](../runtime/core/loader.c): все 46 адресов Tier-23 (включая thunk `0x02ab7c50`) внесены в `NO_DIRECT_CALL` / `EXCLUDE_FROM_HOT_EMIT`.
- **Результат:** В `w26_final_soak` минимальная свободная MEM2 выросла со `167M` до **`191M`** (`+24M` чистого прироста; **`+43..57M` Retail / `+38..56M` Aroma — PASS**), минимальная MEM1 = **`3,080K`** с **`fb = 0`**, OOM = `0`.

---

### 1.12. Системная защита: матрица «Класс риска → Автоматический гейт/защита»

Чтобы ни эти 11 проблем, ни смежные классы сбоев больше никогда не просачивались в сборки:

| Класс риска | Первоисточник (Wave 23–26) | Автоматический гейт / CI-проверка | Жёсткий порог отказа (FAIL) |
|---|---|---|---|
| **Асимметричный FMA в компараторах / сортировках** | `f_115e200` (`w25_soak_v3`, `signal 10`, `f=3206`) | Статический линт всех флагов в `Makefile`, `tools/recomp/rpl_pack.py`, `tools/test_*.py` + выборочный `powerpc-eabi-objdump -d` на рекомпилированных функциях | Отсутствие `-ffp-contract=off` хотя бы в одном профиле или наличие `fmadds`/`fmsubs` в функциях без явного `__builtin_fmaf` |
| **Дубликаты `sort_key` / нестабильный `HeapSort` / рассинхрон `DrawContext +0x101`** | Чёрные деревья/камни W25 (`t22_render_smp.c`) | Обязательный прогон [test_game_hot_hle_t22_render_smp.py](../tools/test_game_hot_hle_t22_render_smp.py) с реальным нестабильным `sim_heapsort_dls()` + аудит вызовов `0x02a2b7d0` (`applyRenderBuffer`) | Любой дубликат `sort_key`, выход за `[base_key .. base_key+0x101]`, `mShaderMode (+0x101) != 0` на старте чанка или неучтённый stateful PC |
| **Тихий пропуск `t22-smp` (`fanouts=0`) или обход HLE прямыми вызовами** | `t22-smp fanouts=0` в `w26_final_soak`; обход 46 HLE Tier-23 | Сборочный скрипт сверки `hle_override()` ↔ `NO_DIRECT_CALL` / `EXCLUDE_FROM_HOT_EMIT` в `gen.py` + поиск 1-инструкционных `b <addr>` thunks в `main`/`sdk` + парсер лога soak | Непокрытый `hle_override()` в `NO_DIRECT_CALL`; в 3D-островном soak `[t22-smp] fanouts == 0` при `g_t22_render_smp_enable == 1` |
| **Утечка `cmdbuf` overflow / рост `Tex2dPool` / `LatteTextureVk`** | Краш `131,072 TextureSamplers`; `26 MiB` `cmdbuf` в `w25` | [test_tex2d_pool.py](../tools/test_tex2d_pool.py) + [test_nvn_submit_lifetime.py](../tools/test_nvn_submit_lifetime.py) + ассерт на лог soak | `t2w > 0`, `cmdbuf overflow > 14 MiB`, использование голого `DCFlushRange` вместо `GX2Invalidate` в `ubo_ring_flush_dirty()` |
| **Фрагментация MEM1 eDRAM и ложный перелив RT в MEM2** | Простой 16 MiB MEM1 в `w25` | Парсер `[ACNH] GX2` / `[ACNH/5S]` из soak-лога | `fb > 0` (перелив RT в MEM2) или `mem1_free < 512 KiB` или избыточный простой `> 12 MiB` в 3D-сцене при `fb > 0` |
| **Рассинхрон `acnh_mem.cfg` / `root_overhead` / `FldOut*_pbc` OOM** | `AppStaticHeap` OOM (`8M` vs `9.86M`), OOM пляжей и `PocketMenu` | Soak-прогон в двух профилях `acnh_mem.cfg` (`arena_mb=728` и `712`) + `wiiu_perf_model.py --gate-30fps` | Любой OOM в логе; `Cemu min_m2 < 180 MiB` (`Retail < +25 MiB` / `Aroma < +20 MiB`); `sum(budgets) + root_overhead > heap_max` |
| **Гонки шрифтов, сейвов и PPC-атомиков (`lwarx` `rA != 0`, `__thread`)** | Пропадание кириллицы; порча 2-го региона `main.dat` | [test_save_crypto_murmur.py](../tools/test_save_crypto_murmur.py) (`24/24`) + [check_save_integrity.py](../tools/check_save_integrity.py) по `mlc` после soak + `objdump` аудит `lwarx`/`stwcx.` и `readelf -S` на `.tdata`/`.tbss` | Любой сбой контрольной суммы `main.dat`/`personal.dat`, `font failed > 0`, `lwarx`/`stwcx.` с `rA != 0` или наличие TLS-секций |
| **Регрессия визуальных ассетов / шейдеров UI и глаз** | Зелёные блоки на глазах `mEye_Alb`; сломанные `LClock` | Проверка `sh_miss == 0` в логе + проверка RSTB после `convert_romfs.py` + ROI-проверка эталонных скриншотов (глаза, `LClock`, диалог кириллицей, пляжи, тень палатки) | `sh_miss > 0`, перекодировка `mEye_Alb` не в `0x0B06`, появление оливково-зелёных пикселей или `oob-guard > 0` |

---

## Раздел 2. Полная карта нагрузки, задержек и свободных ресурсов Real Wii U

Оценка построена по калиброванной модели [tools/wiiu_perf_model.py](../tools/wiiu_perf_model.py) (калибровка по реальным загрузкам железа `real_wiiu_boot4..7.log`: `k_guest = 1.35x + 2.0 ms AX floor` для открытого острова, `k_rep = 9.50x` базовый и `6.0x` после lazy-invalidate, профиль шейдеров `Agent 7 optimized` @ `1024×576 + CAS`) на данных финального прогона **`w26_final_soak`** (открытый остров `MainField` / `cMainFieldPlayerHouse`: `11/19` тёплых 5-секундных окон, `2,319–2,326` draws/f, `50–61` passes/f, `drs=100%`) в сравнении с **`w25_island_soak`** (`1,864` draws/f, `55` passes/f).

### 2.1. Сводная карта всех блоков Wii U SoC и памяти (сцена: открытый остров, цель 30 FPS = `33.33 ms`)

| Подсистема Wii U | Аппаратные характеристики | Факт в Cemu (`w26_final_soak`) | Проекция Real Wii U (`w26` / `w25`) | Порог 30 FPS (Gate) | Запас / Перегруз | Статус |
|---|---|---|---|---|---|---|
| **Espresso Core 1** *(главное ядро, `AcnhMain`, prio 14)* | PPC750CL @ `1.243 GHz`, **2 MiB L2** | `cpu_work = 39.3 ms` *(мед. 13 окон: `40.43 ms`)* | **`55.0 ms`** *(`44.9 ms` в `w25`)* | `≤ 30.0 ms` | **`-25.0 ms` (перегруз 1.83×)** | **ГЛАВНЫЙ BOTTLENECK** |
| **Espresso Core 0** *(GX2 replay `AcnhGx2Owner`, prio 10)* | PPC750CL @ `1.243 GHz`, **512 KiB L2** | `rep_ms = 4.3 ms` *(мед. 13 окон: `4.36 ms`)* | **`40.7 ms`** @ `9.5x` *(`33.6 ms` в `w25`; `~25.8 ms` @ `6.0x`)* | `≤ 30.0 ms` | **`-10.7 ms`** *(при `k_rep=6.0x`: `+4.2 ms`)* | **ВТОРОЙ BOTTLENECK** |
| **Espresso Core 2** *(Audio prio 11–12, Save, Font, SMP-воркеры)* | PPC750CL @ `1.243 GHz`, **512 KiB L2** | `wk_avg = 0.88..0.91` (`w24_prof`), `t22 c2=0` | `~2.0 ms` AX floor + `~6–10 ms` воркеры (`~30–40%` загрузки) | `≤ 30.0 ms` | **`+18..22 ms` свободно (~60% простоя)** | **НЕДОГРУЖЕН** |
| **Latte GPU** *(576p `1024×576` + CAS, `drs=100%`)* | RV7xx/R600 @ `550 MHz`: **320 VLIW5 ALU** (`64/clk`), **16 TMU**, **8 ROP** (`~4` эфф.) | `gpu_ms = 8.0–8.8 ms` *(хост Vulkan)*; `2,319` draws, `61` passes | **`21.3 ms`** *(`20.3 ms` в `w25`)* | `≤ 28.0 ms` *(кадр `33.3 ms`)* | **`+6.7..7.7 ms` до gate (`+12.0..13.0 ms` до 33.3 ms!)** | **СВОБОДНЫЙ ЗАПАС** |
| **MEM1 (eDRAM)** | **32 MiB** on-die eDRAM, **~35 GB/s** | `min = 3,080 KiB`, `fb = 0` *(`3,621 KiB` в `w25`)* | **`3.01 MiB` свободно** (~`29 MiB` RT в eDRAM), **`0` fallback в MEM2** | `≥ 512 KiB`, `fb = 0` | **`+2.5 MiB` сверх порога** | **PASS (оптимально)** |
| **MEM2 (DDR3)** | **1 GiB** @ `12.8 GB/s` (app: `~855–864 MiB` Retail / `~850 MiB` Aroma) | `min = 191 MiB` *(было `167 MiB` в `w25`)*; `cmdbuf ovf = 9.5 MiB` | **`+43..57 MiB` Retail** / **`+38..56 MiB` Aroma** *(+ `~5.5–6.5 MiB` лишних слотов `Tex2dPool`)* | `≥ 25M` Retail / `≥ 20M` Aroma | **`+18..32 MiB` сверх порога** | **PASS (+резерв)** |
| **DSP (Cafe OS AX)** | Выделенный аудио-DSP, 48 kHz | `voices=1..14`, `split_dests=24..49`, `effects=12`, `ax_cur_delta=480096` | Штатный аппаратный микс, CPU-накладные `~2.0 ms` на Core 2 | `480,000 ± 1%` сэмпл/10с | Полный запас, нет xrun | **PASS** |
| **I/O (SD/MLC + WLZ4)** | IOS-FS `5.4–7.6 MB/s`, `~10 ms/rd`; 4×3 FSA пул | `1,180` чтений, `190.59 MB` диск → `314.47 MB` (`1.65×`), `lz4_misses=24` | Узкое место только на загрузках сцен (`~0 ms` в геймплее); `.text` skip сэкономил `17.58 MB` | Без статтеров в геймплее | В геймплее почти `0%` | **PASS (в геймплее)** |
| **DRH (GamePad / DRC)** | Аппаратный H.264-кодер `854×480` | `flip = 0.3–0.6 ms` | Аппаратный scanout, нагрузка на Espresso пренебрежимо мала | `≤ 1.0 ms` | Полный запас | **PASS** |

> **Итог по воротам 30 FPS (`w26_final_soak`):** Проекция FPS на открытом острове — **`17.7 FPS` (`15.0` квантованно на VSync2)** при `Work = 56.5 ms` (в `w25_island_soak`: `21.6 FPS` / `20.0` при `46.4 ms`). Причина 100% на стороне CPU: **Core 1 (`55.0 ms`)** и **Core 0 (`40.7 ms`)**, тогда как **Latte GPU (`21.3 ms`)** стабильно укладывается в 30 FPS с запасом **`6.7–7.7 ms`** до gate и **`12 ms`** до бюджета кадра!

### 2.2. Детализация главного узкого места: Espresso Core 1 (`AcnhMain`)

По 13 островным окнам `[phase]` в [w26_final_soak/acnh_wiiu.log](../build/diagnostics/w26_final_soak/acnh_wiiu.log) (медианы Cemu → проекция Real Wii U `×1.35`):

| Фаза / компонент Core 1 | Медиана Cemu (`w26`) | Проекция Wii U (`×1.35`) | Доля Core 1 | Что происходит и где скрыт резерв |
|---|---:|---:|---:|---|
| **`amc` (ActorMgr::calc, всего)** | **`19.08 ms`** | **`25.76 ms`** | **`46.8%`** | Обновление акторов мира: |
| ├─ `p23` (фазы 2–3: физика, ткань, модель, скелет) | `11.34 ms` | `15.31 ms` | `27.8%` | Главная масса логики акторов (вкл. 30 Hz `PhiveCloth` / `HavokCloth` после отключения потерьных гейтов W24) |
| ├─ `p1` (фаза 1: симуляция/коллизии/ИИ) | `4.95 ms` | `6.68 ms` | `12.1%` | Частично покрыто Tier-23/24/25 HLE |
| ├─ `p0` (фаза 0: ввод/пре-обновление) | `1.43 ms` | `1.93 ms` | `3.5%` | Лёгкая пре-фаза |
| ├─ `grp` (параллельные группы акторов) | `0.92 ms` | `1.24 ms` | `2.3%` | Распараллеливается на Core 0/2 |
| ├─ `bar` (барьеры синхронизации) | `0.85 ms` | `1.15 ms` | `2.1%` | Ожидание воркеров на барьерах |
| └─ `lst` + `pre` | `0.08 ms` | `0.11 ms` | `0.2%` | Обход списков |
| **`jq` (JobQueue / фоновые задачи рендера и мира)** | **`9.22 ms`** | **`12.45 ms`** | **`22.6%`** | Очереди `sead::JobQueue` (`~6,600–6,800` задач / 5с) |
| **`other` (`ModelScene::calc`, `RenderDisplay::drawLayer`, NVN-запись)** | **`~10.4–11.4 ms`** | **`~14.0–15.4 ms`** | **`~25.5%`** | **Критическая находка:** в `w26_final_soak` счётчик `[t22-smp]` показал **`fanouts=0 step_waves=0 dm_waves=0 serial_fb=0`**! Распараллеливание `RenderDisplay` ни разу не сработало (либо `alloc_dl == 0` по биту 12 `dflags0`, либо `t22_claim_idle_helpers()` вернул `0`), оставив ~`5 ms` на Core 1! |
| **`eui` (UI / Layout / EventUI)** | **`1.71 ms`** | **`2.31 ms`** | **`4.2%`** | Интерфейс и HUD |
| **AX Audio bus floor (Real Wii U)** | — | **`+2.00 ms`** | **`3.6%`** | Аппаратный пол шины AX (калибровка `real_wiiu_boot4..7`) |

### 2.3. Резервы памяти MEM2 по данным HWM (`w26_final_soak`)

По телеметрии `[gx2/tex2d]` в [w26_final_soak/acnh_wiiu.log](../build/diagnostics/w26_final_soak/acnh_wiiu.log) максимальная пиковая загрузка (HWM) слотов `Tex2dPool` за весь прогон составила:

| Пул `Tex2dPool` | Выделено (per half) | Пик HWM в `w26_final_soak` | Неиспользуемые слоты (с запасом) | Потенциальная экономия MEM2 |
|---|---:|---:|---:|---:|
| `cb0` (XS) | `32` (`512 KiB`) | **`0 / 32`** | `~28 XS` | `~0.44 MiB` |
| `fs` (XS / S / M) | `48 / 16 / 8` (`2,496 KiB`) | **`8 / 48`, `0 / 16`, `1 / 8`** | `~32 XS, 12 S, 5 M` | `~1.63 MiB` |
| `vs` (XS / S / M) | `96 / 36 / 12` (`4,608 KiB`) | **`63 / 96`, `0 / 36`, `0 / 12`** | `~16 XS, 32 S, 10 M` | `~2.80 MiB` |
| `gmem` (XS / S / M) | `32 / 20 / 8` (`2,400 KiB`) | **`19 / 32`, `1 / 20`, `0 / 8`** | `~8 XS, 16 S, 6 M` | `~1.55 MiB` |
| **Итого резерв** | **`9.78 MiB` eager** | **`t2w = 0`** | **>55% слотов пустуют** | **`~5.5–6.4 MiB`** |

Этот резерв даёт дополнительный запас прочности поверх уже достигнутых `191 MiB` в Cemu (`+43..57 MiB` Retail / `+38..56 MiB` Aroma) без каких-либо рисков для стабильности.

---

## Раздел 3. Архитектурный анализ переноса нагрузки с перегруженного CPU на свободный Latte GPU

Учитывая перегруз **Espresso Core 1 (`55.0 ms`)** и **Core 0 (`40.7 ms`)** при наличии **`~7–8 ms` свободного запаса на Latte GPU** (`21.3 ms` против `28.0 ms` gate и `33.3 ms` кадра), имеет смысл строго и честно оценить, какую часть работы можно безопасно переложить на Latte средствами GX2 и кастомных шейдеров — **без ухудшения картинки и стабильности**.

### 3.1. Аппаратные возможности и жёсткие ограничения Latte (RV7xx / GX2)

1. **Чего в GX2 НЕТ:** на Wii U Latte **отсутствуют** Compute Shaders (CS), SSBO (запись в произвольные буферы), атомарные операции в памяти GPU и indirect draw (`MultiDrawIndirect`). Любой алгоритм, требующий произвольной записи из шейдера в массив, на Latte невыполним напрямую.
2. **Что в GX2 ЕСТЬ:**
   - Полноценные **Vertex, Geometry и Pixel Shaders** (320 VLIW5 ALU @ 550 MHz, 16 TMU);
   - **GX2 Stream-Out (Transform Feedback)** — запись выходных атрибутов Vertex/Geometry Shader обратно в буфер в памяти GPU;
   - **Render-To-Texture (RTT / MRT)** — расчёт 2D-полей/таблиц в пиксельном шейдере с последующим чтением как текстуры;
   - **Hardware Instancing** (`GX2DrawIndexedEx2` с `inst_count > 1` и `GX2_ATTRIB_INDEX_PER_INSTANCE`);
   - **Vertex Texture Fetch (VTF)** — чтение буферов/матриц костей/параметров инстансов в Vertex Shader через `texelFetch()`;
   - **Аппаратный byte-swap в контроллере выборки/DMA Latte**: `GX2_ENDIAN_SWAP_8_IN_32`, `GX2_ENDIAN_SWAP_8_IN_16` в `GX2AttribStream::endianSwap`, аппаратный индексный свап `GX2_INDEX_TYPE_U16_LE` / `GX2_INDEX_TYPE_U32_LE`, и биты `ENDIAN_SWAP` (`SQ_ENDIAN_NONE` / `SQ_ENDIAN_8IN32`) на ресурсах выборки.
3. **Золотое правило (запрет GPU → CPU readback):** Любое чтение результата работы GPU обратно на CPU требует `GX2DrawDone()` (или ожидания timestamp) + `DCInvalidateRange()` (а в Cemu — `GX2CopySurface` в `TM_LINEAR_SPECIAL`). Это вызывает **stall конвейера на `3–10+ ms`** и уничтожает асинхронное перекрытие CPU/GPU между кадрами.  
   **Вывод:** переносить на Latte GPU выгодно **ТОЛЬКО fire-and-forget задачи, чей результат потребляется самим же GPU в том же или следующем проходе**, с нулевым обратным чтением на CPU.

### 3.2. Оценка конкретных кандидатов на перенос на Latte GPU

| № | Кандидат на перенос | Экономия CPU (Core 1 / Core 0) | Нагрузка на Latte GPU | Риск графики / стабильности | Инженерный вердикт |
|---|---|---|---|---|---|
| **1** | **Аппаратный byte-swap VBO / IBO / UBO средствами Latte** (`GX2_ENDIAN_SWAP_8_IN_32`, `8_IN_16`, `GX2_INDEX_TYPE_U32_LE`, `GX2SetVertexUniformBlock` / `Tex2dPool` без CPU `copy_le32_to_be32()` и `vbo_swap_fields()`) | **Core 0:** `-0.8..2.5 ms` на реальной Wii U *(убирает CPU-свап динамических UBO/GMem в [gx2_replay.c:4126,5582](../runtime/nvn/gx2/gx2_replay.c#L4126) и VBO-стагинг в [gx2_replay.c:6219](../runtime/nvn/gx2/gx2_replay.c#L6219) + U32 IBO в [gx2_replay.c:7052](../runtime/nvn/gx2/gx2_replay.c#L7052))* | **`0.0 ms` ALU!** *(делается бесплатно аппаратными блоками Fetch/DMA Latte)* | **Низкий** *(требует точной сверки `GX2_ENDIAN_SWAP_*` между реальным Latte и Cemu v2.6; для U16 IBO `GX2_INDEX_TYPE_U16_LE` уже работает в [gx2_replay.c:7066](../runtime/nvn/gx2/gx2_replay.c#L7066))* | **ПРИОРИТЕТ #1 из GPU-мер** *(чистый бесплатный выигрыш на Core 0 + экономия ~`0.8 MiB` VBO-кэша)* |
| **2** | **Hardware Instancing / батчинг одинаковых мешей** *(трава, цветы, сорняки, деревья, заборы, камни через `GX2DrawIndexedEx2` с `inst_count > 1`)* | **Core 1:** `-2.0..4.5 ms` *(меньше вызовов `DrawMethod` / NVN record)* + **Core 0:** `-4.0..8.0 ms` *(сжатие `2,319` draws/f до `~1,000–1,400`, резко меньше state-биндов и `GX2DrawIndexedEx2`)* | **`-0.5..-1.5 ms`** *(ускорение! меньше draw setup `c_draw_ms100 = 0.38 ms/100 draws` на Latte)* | **Средний** *(нужна аккуратная группировка по одинаковому материалу/шейдеру/текстурам и передача per-instance матриц через `GX2_ATTRIB_INDEX_PER_INSTANCE` или VTF без поломки порядка прозрачных объектов)* | **ПРИОРИТЕТ #2** *(единственная мера, одновременно разгружающая Core 1, Core 0 и Latte setup!)* |
| **3** | **GPU-only ветровая анимация листвы, травы и сорняков** *(`FieldObj::calcWindSway` / вершинное колыхание переносится в параметры кастомного Vertex Shader)* | **Core 1:** `-1.0..2.5 ms` *(пропуск CPU-пересчёта фаз/матриц ветра для статичной растительности)* | **`+0.3..0.8 ms`** *(несколько тригонометрических/VLIW5 операций в VS листвы — легко влезает в `7–8 ms` запас)* | **Средний** *(нужен точный патч конкретных вариантов VS в `Park_UBER_All` с сохранением локальных порывов от игрока/ветра, чтобы не потерять идентичность картинки)* | **ПРИОРИТЕТ #3 (точечно)** *(имеет смысл только после подтверждения доли `calcWindSway` в реальном профиле железа)* |
| **4** | **GPU Skinning / Morph / Vertex-Buffer Stream-Out** | **Core 1:** **`~0..0.5 ms`** *(почти нет потенциала)* | **`+0.5..1.5 ms`** + доп. память под Stream-Out буферы | **Средний–высокий** *(сложная синхронизация барьеров `GX2SetStreamOutBuffer` и отсутствие выигрыша)* | **НЕ РЕКОМЕНДУЕТСЯ сейчас** *(ACNH уже выполняет скиннинг вершин на GPU — см. `Skinned VS ac2ba09b` в `wiiu_perf_model.py`, 12 `TEX_LD` матриц костей; на CPU остаются лишь скелетная иерархия и ткань)* |
| **5** | **Физика ткани (`Havok Cloth` / `Phive Cloth`), ИИ/коллизии (`FieldCollisionMgr`), EventFlow, GPU-Culling с readback** | **Отрицательная** *(задержка readback `3–10 ms` + stall синхронизации перекроют любую экономию)* | `+1..3 ms` + простой GPU в ожидании барьеров | **КРИТИЧЕСКИЙ** *(Havok/Phive Cloth обязаны записывать матрицы обратно в CPU-кости `0x02f61700` и проверять капсулы коллизий; ИИ/EventFlow — ветвистый CPU-код; GPU-cull с readback даёт лаг видимости на 1 кадр и stall)* | **КАТЕГОРИЧЕСКИ НЕЛЬЗЯ** *(нарушает правило запрета GPU→CPU readback и ломает архитектуру)* |

### 3.3. Практический вывод и строгий порядок приоритетов

Переход к кастомным GPU-шейдерам и инстансингу — дорогостоящая по инженерному риску работа. Текущие цифры (`Core 1 = 55.0 ms`, `Core 0 = 40.7 ms`, `Core 2 ~60% свободен`, `Latte GPU = 21.3 ms`) диктуют чёткую двухэтапную стратегию:

#### Этап 1. Сначала дожать 100%-безопасные CPU/SMP-выигрыши и снять замер с реальной Wii U
1. **Разобраться и включить `t22-smp` (`fanouts=0` в `w26_final_soak`):** сейчас готовая и проверенная `HeapSort`-тестом подсистема 3-ядерного распараллеливания `RenderDisplay` в реальном островном прогоне дала `0` фан-аутов (`c0=0 c1=0 c2=0`). Устранение причины простоя (проверка бита 12 `dflags0` / `alloc_dl` и логики `t22_claim_idle_helpers()`) перенесёт часть рендер-сабмита Core 1 на свободный Core 2 — ожидаемая экономия **`~5 ms` на Core 1** при нулевом риске для картинки.
2. **Снизить `rep_ms` на Core 0 (от `40.7 ms` к `≤ 25 ms`):** убрать избыточные вызовы/инвалидации на пути GX2 replay (целевой коэффициент `k_rep` `9.5x → 6.0x` сам по себе переводит Core 0 из `40.7 ms FAIL` в **`~25.8 ms PASS`**!) и сократить число холостых state-биндов на `2,319` draw calls.
3. **Доработать оставшиеся горячие CPU-функции `p23`/`p1`/`jq` на Core 1** (по `[cpuprof]` в `w24_island_prof` и новым замерам) нативными C HLE с обязательной проверкой `NO_DIRECT_CALL`.
4. **Провести контрольный замер на физической Wii U (`real_wiiu_boot8+`)** на сборке Wave 26+: модель `wiiu_perf_model.py` калибровалась по ранним загрузкам `real_wiiu_boot4..7`, и реальные цифры `Core 1 / Core 0 / Latte / MEM1 / MEM2` на актуальном коде (с 46+ новыми HLE и фиксом MEM1) уточнят точный остаточный дефицит.

#### Этап 2. Точечная разгрузка CPU на свободный Latte GPU (только если на реальной Wii U останется перегруз Core 0/1 при свободном Latte)
1. **Шаг 2A — Аппаратный endian-swap на Latte (Core 0, 0 ms GPU ALU):** перенести `copy_le32_to_be32()` / `vbo_swap_fields()` / U32 IBO swap на аппаратный свап Latte там, где поведение идентично на реальной Wii U и Cemu (для Cemu при необходимости сохранить compile/runtime ветку).
2. **Шаг 2B — Hardware Instancing для массовых пропов острова (Core 1 + Core 0 + Latte setup):** объединять однотипные вызовы `FldProcGrass`, цветов, заборов и повторяющихся деревьев в батчи `GX2DrawIndexedEx2` (`inst_count > 1`).
3. **Шаг 2C — Точечный VS-offload ветра листвы/травы (Core 1, `+0.5 ms` Latte):** задействовать оставшийся запас GPU (`21.3 → ~22 ms` против `28 ms` gate) для снятия последних `1–2.5 ms` с Core 1, сохранив 100% визуальную точность оригинальной ACNH.
