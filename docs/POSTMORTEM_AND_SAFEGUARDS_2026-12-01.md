# Постмортем проблем и защитные механизмы (Волны 23–26)

**Дата:** 1 декабря 2026  
**Область:** Все ранее не зафиксированные дефекты, регрессии и архитектурные сбои, выявленные и устранённые в волнах 23–26 (после [STATUS_2026-12-01.md](STATUS_2026-12-01.md) и [WORKLOG_2026-11-30.md](WORKLOG_2026-11-30.md)), с верифицированными путями, символами и превентивными проверками для Cemu и реальной Wii U.

---

## Сводная таблица устранённых дефектов (Волны 23–26)

| № | Класс проблемы | Ключевые файлы | Коренная причина | Итог / проверка |
|---|---|---|---|---|
| 1 | Краш Cemu Vulkan: исчерпание `131,072 TextureSamplers` | [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c) | Утечка адресов `LatteTextureVk` из динамического кольца UBO/GMem | 4 фиксированных double-buffered `Tex2dPool` (616 eager / 624 max слотов, `9.78 MiB`), `t2w=0` |
| 2 | Скачок края диалога `+12.99px`, джиттер и «гигантский курсор» | [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c) | Cemu v2.6 игнорирует `GX2_INVALIDATE_MODE_TEXTURE`; ложные попадания `_quickStochasticHash()` | `+1` sentinel-строка с монотонным nonce `s_tex2d_nonce` (`fill_tex2d_sentinel_row()`) |
| 3 | Пропадающие буквы кириллицы (`И`, `Е`, `ъ`, `Т`) | [loader.c](../runtime/core/loader.c), [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c) | Преждевременный сброс `FlagMask_Plotting` (`0x02`) до завершения растеризации/флаша | Атомики `s_font_update_in_flight` + `s_font_update_epoch`, барьер `CompleteTextureCache`, `DCFlushRange` |
| 4 | Повреждение хеша региона #2 сохранения `main.dat` | [loader.c](../runtime/core/loader.c), [libc_hle.c](../runtime/hle/libc_hle.c), [fs_wiiu.c](../runtime/services/fs_wiiu.c) | TOCTOU-гонка при алиасинге shadow-буфера + in-place шифротекст в живой RAM | Синхронная запись на `AcnhMain` + нативный MurmurHash3 + потоковый `SaveStreamCrypt`, `24/24 PASS` |
| 5 | Пропадающие прямоугольные участки травы / рельефа | [game_hot_hle_t3.c](../runtime/hle/game_hot_hle_t3.c), [acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c) | `enable_small_prop_cull` отсекал 10×10 тайлы `FldUnit` (`spr=7.071 < 7.5f`) | `enable_small_prop_cull=false`, запрет small-prop cull в `0x0166cf30` |
| 6 | Кремово-белый блок поверх минут часов HUD (`11: [box]`) и нет плашки дня недели | [maxwell_to_latte.py](../tools/shaders/maxwell_to_latte.py) | `discover_extra_bnsh_pairs()` не сканировал `Layout/*.zs` | `+121` шейдер (вкл. все 3 варианта `LClock`), всего `4,299`, `sh_miss=0` |
| 7 | Лаг волос/одежды, рывки анимаций, мерцание тента, чёрные деревья / выкл. DOF | [gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c), [acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c) | `DCFlushRange` вместо `GX2Invalidate` в UBO-ринге; петля RT/Tex `TexA` при пропуске SSAO; потерьные гейты cloth/stagger | Всегда `GX2Invalidate` в `ubo_ring_flush_dirty()`; сброс `*(this+0x420)+0x6c8`; удалены потерьные гейты |
| 8 | Зелёные 4×4 пиксельные блоки на глазах NPC/жителей/игрока | [convert_romfs.py](../tools/assets/convert_romfs.py), [downscale_wiiu_textures.py](../tools/assets/downscale_wiiu_textures.py) | 4×4 RGB565-квантование BC1/DXT1 превращало стык коричневого/белого/синего в оливково-зелёный | Все 462 модели / 7,392 `mEye_Alb` → безпотерьный `128×64 RGBA8_SRGB` + пересчёт RSTB |
| 9 | Краш `w25_soak_v3` (`f_115e200`, `SIGBUS`/10, 188,417 `oob-guard`) и зависание `f=3206` | [rpl_pack.py](../tools/recomp/rpl_pack.py), [Makefile](../Makefile) | GCC PPC `-O2` включал `-ffp-contract=fast` → асимметричный `fmadds` ломал Hoare quicksort | Глобально `-ffp-contract=off` (при сохранении явных `__builtin_fmaf` → `fmadds`) |
| 10 | Регрессия W25: чёрные деревья/сорняки и чёрные океанские скалы/пена | [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c) | Дубликаты `sort_key` при нестабильном `HeapSort` (`f_2a28b60`), коллизия `"Post"`, рассинхрон `mShaderMode` (`+0x101`) | Уникальные плоские ключи в шаге `0x102`, 5-PC denylist `applyRenderBuffer`, сброс `+0x101`, SMP-тест |
| 11 | Пропавшие южный/восточный/западный пляжи и OOM (`FldOut*`, `PltFlw*`, `AppStaticHeap`, `PocketMenu`) | [loader.c](../runtime/core/loader.c), [main_wiiu.c](../runtime/core/main_wiiu.c) | Предзагрузка 84 `FldOut*_pbc` (`+4.48 MiB`), `root_overhead=8M` вместо `9.86M`, `AresMemoryMgrLayoutHeap=2.0M` | Блок `FldOut*_pbc`, `root_overhead=10M`, арена `728M`, пересчёт пулов `cScene`/`ResUnitMgr`/`XLink` |
| 12 | Просадка нативной MEM2 до `167M` и фрагментация 16 MiB MEM1 | [cmdbuf.c](../runtime/nvn/cmdbuf.c), [gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c), [gx2_shaders.c](../runtime/nvn/gx2/gx2_shaders.c) | Начальный сегмент overflow `16K`, удержание старых слотов, смешение `need_contig` и `need_total` в MEM1, раздутый fetch-кэш | `OVERFLOW_INIT_MAX=2K`, обрезка нетекущих слотов, раздельный MEM1 reclaim, `FETCH_CACHE_CAP=512` + `fields[8]` |
| 13 | Тихий обход 46 новых нативных C HLE Tier-23 | [gen.py](../tools/recomp/gen.py), [loader.c](../runtime/core/loader.c) | Внутримодульные прямые вызовы `f_<addr>(c)` и 1-инструкционный thunk `0x02ab7c50` миновали `hle_override()` | Добавление в `NO_DIRECT_CALL` и `EXCLUDE_FROM_HOT_EMIT` + явный override `0x02ab7c50` |

---

## 1. Краш Cemu Vulkan: исчерпание пула `131,072 TextureSamplers`

### Симптомы
В длительных прогонах (например, `r16` на 189.65 с) Cemu v2.6 аварийно завершался с `SIGABRT` (`signal 6`): `Failed to allocate descriptor sets` при достижении лимита `131,072` (фактически ~`131,063`) `TextureSamplers` в Vulkan.

### Коренная причина
Динамические буферы констант (`cb0`, `VS`/`FS` UBO) и `GMem`, проецируемые в 2D-текстуры (`UINT_R32_G32_B32_A32`, ширина 256, `LINEAR_ALIGNED`) для чтения через `texelFetch()`, ранее размещались со скользящими адресами из кольцевого буфера. Для каждого нового базового адреса Cemu создавал отдельный объект `LatteTextureVk` и дескриптор сэмплера. Из-за отсутствия ограниченного набора адресов кэш дескрипторов Vulkan монотонно рос до исчерпания пула.

### Исправление
В [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c) (строки 403–518, 2202–2495) введена архитектура фиксированных двубуферных (ping-pong) пулов `Tex2dPool` с жёстко закреплёнными адресами в MEM2:
- **Четыре изолированных по стадиям пула:**
  - `s_cb0_tex2d_pool` (`s_cb0_tex2d_slots`, 64 слота: `2 × 32 XS`, `512 KiB`);
  - `s_fs_tex2d_pool` (`s_fs_tex2d_slots`, 144 слота: `2 × (48 XS + 16 S + 8 M)`, `2,496 KiB`);
  - `s_vs_tex2d_pool` (`s_vs_tex2d_slots`, 288 слотов: `2 × (96 XS + 36 S + 12 M)`, `4,608 KiB`);
  - `s_gmem_tex2d_pool` (`s_gmem_tex2d_slots`, 120 eager слотов + 8 lazy слотов для `Tier-L`/`Tier-XL`, `2,400 KiB` eager).
- **Итоговый верхний предел:** `616` eager (`624` max) постоянных адресов `LatteTextureVk` и ровно `10,016 KiB` (`9.78125 MiB`) eager MEM2.
- **Тиры размеров (`tex2d_tier_for_size()`):** `TEX2D_TIER_XS` (`≤4 KiB`), `S` (`≤16 KiB`), `M` (`≤64 KiB`), `L` (`≤256 KiB`, lazy GMem), `XL` (`≤1024 KiB`, lazy GMem).
- **Ключевые функции:** `tex2d_pool_setup()`, `tex2d_pool_init_tier()`, `tex2d_pool_alloc()`, `tex2d_pool_wrap()`, `tex2d_pool_wait_half()`, `tex2d_pool_flush_dirty()`, `tex2d_pool_clear_last_tex()`, `tex2d_pools_end_frame()`.
- Регистры `GX2Texture` предвычисляются один раз при инициализации через `gx2_init_texture_regs_cpu_be()` (ноль вызовов `GX2InitTextureRegs` на draw).
- **Результат:** число обёрток пула `t2w=0` в стабильном режиме, число `LatteTextureVk` жёстко ограничено сверху. Покрыто регрессионным тестом [tools/test_tex2d_pool.py](../tools/test_tex2d_pool.py).

---

## 2. Скачок края диалога `+12.99px`, джиттер курсора и «гигантский курсор» в 2D UI

### Симптомы
При корректных CPU-кривых и матрицах (см. [STATUS_2026-12-01.md](STATUS_2026-12-01.md)) на записи экрана 2D UI наблюдались: скачок края диалогового окна примерно на `+12.99px` с обратным отскоком на соседнем кадре, джиттер положения курсора и кратковременный «гигантский курсор».

### Коренная причина
После переиспользования фиксированных слотов `Tex2dPool` (или перезаписи тех же адресов UBO-текстур) вызов `GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, ...)` **игнорируется в Cemu v2.6**. Вместо честной инвалидации Cemu опирается на выборочное хеширование содержимого текстуры `_quickStochasticHash()`. При небольших изменениях UI-uniforms (координаты курсора, масштаб, смещение края диалога) стохастическая выборка Cemu промахивалась мимо изменившихся байтов, выдавая ложное попадание в кэш и подставляя матрицу/размер из предыдущего draw или предыдущего кадра.

### Исправление
В [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c) (строки 407, 413–423, 449, 4101–4161, 5598):
- Высота каждого динамического слота `Tex2dPoolSlot` увеличена на `+1` дополнительную служебную (sentinel) строку в конце: `tex_h = data_rows + 1` (`256×2`, `256×5`, `256×17`, `256×65`, `256×257` при шаге строки `4,096 B`).
- При каждой загрузке данных (`fill_tex2d_rows()` с `write_sentinel = true`) функция `fill_tex2d_sentinel_row()` заполняет sentinel-строку по координате `y = data_rows` монотонным счётчиком `s_tex2d_nonce` с перемешиванием константой `0x9e3779b9u` и шагом 16 байт (`256` записей вместо `1,024`).
- Запись каждого 16-байтного блока гарантированно меняет хэш `_quickStochasticHash()` в Cemu v2.6 и полностью исключает ложные кэш-попадания, оставаясь при этом **на 100% невидимой** для целочисленных чтений `texelFetch()` в шейдерах `cb*_tex` / `gmem_tex`, которые обращаются только к `y < data_rows`.
- Инварианты (`GX2_INVALIDATE_MODE_TEXTURE` не используется как единственный механизм в `ubo_ring_alloc`/`gx2_replay_flip_ubo_ring`, проверка sentinel и `s_tex2d_pool_gen`) закреплены в [tools/test_tex2d_pool.py](../tools/test_tex2d_pool.py).

---

## 3. Пропадание кириллических глифов (`И`, `Е`, `ъ`, `Т`)

### Симптомы
В русских диалогах и интерфейсе отдельные кириллические буквы (`И`, `Е`, `ъ`, `Т` и др.) стабильно заменялись пробелом (пустые «дырки» в словах), причём `nn::font` никогда не повторял их отрисовку.

### Коренная причина
Двойная гонка между потоком рендера (`ScalableFont::GetGlyph` `0x02904a70` / `CompleteTextureCache` `0x02908200`) и потоком растеризации шрифтов на Core 2 (`UpdateTextureCache` `0x029076f0`):
1. `CompleteTextureCache` (хвост `0x02904170`) безусловно сбрасывал флаг `FlagMask_Plotting` (`0x02`, смещение `+0x38` узла глифа) на **всех** узлах, включая те, что ещё находились в очереди `need-plot` (`tc + 0x50`) или уже были отвязаны работающим `UpdateTextureCache`.
2. Ранняя версия ретрая в `GetGlyph` считала глиф готовым сразу после того, как поле `charWidth` (`+0x4c`) становилось ненулевым — однако `UpdateTextureCache` записывает `charWidth` **до** записи `leftBearing` (`+0x4e`), `ascent` (`+0x50`), пикселей в линейный атлас и сброса D-кэша Core 2. В результате `FlagMask_Plotting` снимался преждевременно, и GPU сэмплировал пустой участок атласа.

### Исправление
1. В [runtime/core/loader.c](../runtime/core/loader.c) (строки 3625–3787, 5206–5208):
   - Введены атомарные счётчики `s_font_update_in_flight` и `s_font_update_epoch` (обновляются через `loader_atomic_inc_u32()` / `loader_atomic_dec_u32()` с барьерами acquire/release).
   - `hle_font_update_tex_cache_wrap()` (`0x029076f0`): инкрементирует `s_font_update_in_flight`, вызывает оригинальный `UpdateTextureCache`, немедленно вызывает `gx2_tex_notify_font_atlas_updated()`, ставит `__ATOMIC_RELEASE`, инкрементирует `s_font_update_epoch` и только затем декрементирует `s_font_update_in_flight`.
   - `hle_font_complete_tex_cache_wrap()` (`0x02908200`): ожидает завершения активного батча (`font_wait_update_in_flight_bounded(50ms)`) до и после оригинального `CompleteTextureCache`, восстанавливает бит `0x02` (`FlagMask_Plotting`) для всех узлов, всё ещё оставшихся в интрузивном списке `tc + 0x50`, и уведомляет GPU-атлас.
   - `hle_font_get_glyph_w22()` (`0x02904a70`) + `font_node_plot_done()` + `font_node_in_need_plot_list()`: двойная проверка `s_font_update_in_flight == 0` вокруг чтения `charWidth != 0` и проверки списка `need-plot` полностью закрывает TOCTOU-окно (ограниченное ожидание до 50 мс при активной растеризации, 12 мс в простое).
2. В [runtime/nvn/gx2/gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c) (строки 2218–2255):
   - `gx2_tex_notify_font_atlas_updated()` под `#ifdef __WIIU__` выполняет `DCFlushRange()` по всем отслеживаемым zero-copy линейным атласам шрифтов на Core 2 **до** инкремента `s_font_atlas_write_gen` и установки `s_linear_tex_explicit_dirty = 1`, гарантируя, что Core 1 (`gx2_tex_sync_dirty_linear_outside_pass()` + `GX2Invalidate(CPU_TEXTURE)`) увидит все пиксели новых глифов.

---

## 4. Повреждение хеша региона #2 сохранения `main.dat`

### Симптомы
При повторной загрузке сохранения игра отклоняла `main.dat` как повреждённый из-за несовпадения контрольной суммы MurmurHash3 в регионе #2 (крупнейший игровой регион `0x323384` байт).

### Коренная причина
Для экономии `14.12 MiB` RAM на Wii U (`-10.75 MiB` `main.dat` + `-3.37 MiB` `personal[8]`) `SaveMgr` алиасит shadow-буферы напрямую на живые структуры (`s_save_main_ptr` / `s_save_pers_ptr` в [loader.c](../runtime/core/loader.c), строки 2812–2849). При штатной асинхронной записи на `SaveProcThread` возникли сразу два источника коррупции:
1. **TOCTOU-гонка:** пока `SaveProcThread` считал MurmurHash3 и шифровал алиасированный буфер, `AcnhMain` продолжал мутировать живые игровые данные региона #2.
2. **In-place шифротекст в живой RAM:** гостевой код `0x01f29600` вызывал `EncryptAes128CtrPartial(dst=shadow, src=shadow)` (`lr=0x01f29744`), записывал буфер через `IFile::Write`, а затем расшифровывал обратно (`lr=0x01f297a0`). Пока буфер был зашифрован в RAM, любой читатель/писатель видел шифротекст и ломал состояние мира/хеш.

### Исправление
1. **Синхронная диспетчеризация записи на `AcnhMain`** ([runtime/core/loader.c](../runtime/core/loader.c), строки 2852–2894, 5196): `hle_save_thread_push_job()` (`0x010d45c0`, callsite `lr=0x01faf278`, метод `0x01fb2f10`) проверяет биты записи `req_flags & 0x38`. Операции чтения (`bits [2:0]`) остаются асинхронными на `SaveProcThread`, а запись (`bits [5:3]`) синхронно исполняет `SaveProc::executeSave` (`0x01fb3010`) прямо на `AcnhMain` (физический коммит на диск уже асинхронен на Core 2 в `fs_wiiu.c`).
2. **Нативные HLE MurmurHash3_x86_32** ([runtime/hle/libc_hle.c](../runtime/hle/libc_hle.c), строки 1217–1279; [loader.c](../runtime/core/loader.c), строки 5194–5195): `hle_murmur3_32_seed0()` (`0x01025220`) и `hle_murmur3_32()` (`0x01025230`) через `murmur3_x86_32_host()` ускоряют расчёт хеша на порядок, минимизируя время синхронного сейва.
3. **Потоковый AES-128-CTR без шифротекста в RAM (`SaveStreamCrypt`)** ([runtime/hle/libc_hle.c](../runtime/hle/libc_hle.c), строки 986–1108; [runtime/services/fs_wiiu.c](../runtime/services/fs_wiiu.c), строки 2840–2866):
   - В `hle_aes128_ctr_partial()` при вызове шифрования (`lr=0x01f29744`, `dst==src`, `src_off==0`) ключи/IV/диапазон и `tid` сохраняются в `s_save_stream_crypt`, а гостевая RAM остаётся **100% plaintext**.
   - В `fs_wiiu.c` обработчик `IFile::Write` вызывает `save_stream_crypt_read(f->buf + off, a->addr, sz)`, который на лету шифрует поток AES-128-CTR с точным учётом смещения `block_off`/`intra_off` прямо в буфер записи файла (плюс для файлов `>= 1 MiB` рост буфера `f->buf` заменён на выравнивание по `64 KiB` вместо удвоения степени двойки, что экономит ~`10 MiB` пиковой MEM2).
   - Ответный вызов дешифровки (`lr=0x01f297a0`) просто снимает флаг `s_save_stream_crypt.active = 0`, вдвое сокращая CPU-стоимость AES.
4. **Верификация:** `24/24 PASS` в [tools/test_save_crypto_murmur.py](../tools/test_save_crypto_murmur.py) (бит-в-бит против реального ARM64-машинного кода `0x01025220..0x0102532c`, Big-Endian пути, невыровненных смещений, переноса 128-бит счётчика, изоляции потоков и проверки синтаксиса `powerpc-eabi-gcc`).

---

## 5. Пропадающие прямоугольные участки травы и рельефа

### Симптомы
При движении камеры на острове целые прямоугольные куски травы/почвы периодически исчезали и снова появлялись (выглядело как «дыры» в земле).

### Коренная причина
Оптимизация `enable_small_prop_cull` (отсечение мелких пропов по радиусу ограничивающей сферы `spr < 7.5f`) применялась внутри `FieldUnitModelMgr` (`0x0166cf30`). Реальные 10×10 тайлы травы `FldUnit` имеют радиус ограничивающей сферы `spr = 7.071` (`5√2 < 7.5f`), а части тела игрока `PlayerBody` FSHP — `spr = 0.36..5.83`. В результате валидные тайлы земли отбрасывались как «мелкие пропы».

### Исправление
- В [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c) (строка 283) отключено по умолчанию: `cfg->enable_small_prop_cull = false`.
- В [runtime/hle/game_hot_hle_t3.c](../runtime/hle/game_hot_hle_t3.c) (строки 1770–1803) полностью удалена логика small-prop culling из `0x0166cf30` (`FieldUnitModelMgr`) с явным комментарием-запретом; сохранена только точная безпотерьная проверка теневых каскадов `helper_shadow_in_any_cascade()`, не затрагивающая флаг видимости основного прохода `w26`.

---

## 6. Кремово-белый блок поверх минут часов HUD (`11: [box]`) и пропавшая плашка дня недели

### Симптомы
В левом нижнем углу HUD на часах (`LClock`) вместо цифр минут отображался сплошной кремово-белый прямоугольник (`11: [box]`), а плашка с днём недели вообще не рисовалась.

### Коренная причина
При оффлайн-трансляции шейдеров Maxwell → Latte утилита [tools/shaders/maxwell_to_latte.py](../tools/shaders/maxwell_to_latte.py) в функции `discover_extra_bnsh_pairs()` сканировала `exefs`, `Swkbd`, `System`, `Shader/apkg` и `Effect/*`, но **пропускала каталог `Layout/*.zs`**. Архивы UI (`LClock`, `MenuDevice`, `MyDesignEdit`, `Catalog`, `MsgWin`, `WorkBench` и др.) хранят собственные BNSH-контейнеры внутри `Layout/*.zs`. Из-за отсутствия 3 пар шейдеров `LClock` в пакете рантайм падал на fallback-шейдер (сплошная заливка цветом вершины).

### Исправление
В [tools/shaders/maxwell_to_latte.py](../tools/shaders/maxwell_to_latte.py) (строки 2875–2960) в `discover_extra_bnsh_pairs()` добавлен рекурсивный обход `Layout/*.zs` и `Layout/*.szs` (с fallback на `build/romfs_wiiu/Layout` и декомпрессией Zstd/WLZ4 в `_decompress_bnsh_container()`):
- Обнаружена и скомпилирована `+121` новая пара шейдеров, включая все 3 варианта `LClock`.
- Общее число транслированных шейдеров в паке выросло до `4,299`, счётчик промахов шейдеров в игре упал до `sh_miss=0`.

---

## 7. Лаг волос/одежды, рывки анимаций, мерцание тени тента и чёрные деревья / выкл. DOF

### Симптомы
Комплекс визуальных дефектов на острове:
1. Волосы и рубашка персонажа отставали от движения головы/тела; фоновые анимации (бабочки, рыбы, мельницы, флаги, водопады) и скелеты обновлялись рывками.
2. На тенте палатки Бюро услуг и соседних поверхностях мерцали тени.
3. Периодически деревья темнели до чёрного и отключался эффект глубины резкости (DOF).

### Коренные причины
1. **Устаревшие UBO в `LatteBufferCache` Cemu:** функция `ubo_ring_flush_dirty()` ранее вызывала голый `DCFlushRange()` вместо `GX2Invalidate()`. На Cemu v2.6 чистый сброс D-кэша **не уведомляет `LatteBufferCache`**, из-за чего на чередующихся половинах `ubo_ring` шейдеры получали устаревшие или нулевые срезы UBO (проявлялось как чёрные деревья и отвалившийся DOF).
2. **Петля обратной связи RT/Texture в `ShadowMask` при пропуске SSAO:** при активном гейте SSAO (`hle_perf_ssao_draw()`) текстура SSAO `TexA` (`512×288 R8`) освобождалась и возвращалась в `DynTex`-пул, но флаг активности SSAO по смещению `*(this + 0x420) + 0x6c8` оставался равен `1`. Последующий нехукнутый проход `f_2b265b0` (`ShadowMask`) выделял ту же `TexA` в качестве собственного RenderTarget и одновременно биндил её же как входную текстуру SSAO, порождая feedback-мерцание тени тента.
3. **Потерьные CPU-гейты:**
   - `gate_phive_cloth` страдал от аномалии `nz < -12` живой камеры и пропускал 50% видимой ткани; `gate_havok_cloth` снижал частоту симуляции ткани;
   - `enable_actor_phase_stagger` и `enable_skel_stagger` прореживали частоту обновления видимых акторов и скелетов;
   - `ModelBindLightComponent` (`0x0104b9d0`) в `gate_comp_vtable` прореживал обновление освещения моделей.

### Исправление
1. [runtime/nvn/gx2/gx2_replay.c](../runtime/nvn/gx2/gx2_replay.c) (строки 1724–1749): `ubo_ring_flush_dirty()` **всегда** вызывает `GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | modes), base + start, end - start)` — это одновременно сбрасывает CPU D-кэш на реальной Wii U и корректно инвалидирует `LatteBufferCache` в Cemu (закреплено ассертом `'DCFlushRange' not in ubo_flush_src` в [tools/test_tex2d_pool.py](../tools/test_tex2d_pool.py)).
2. [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c) (строки 3258–3302): в `hle_perf_ssao_draw()` при пропуске SSAO сохраняется исходный байт `s_st.ssao_saved_en` и записывается `0` по адресу `*(this + 0x420) + 0x6c8`, а в `hle_perf_ssao_release()` значение восстанавливается. `ShadowMask` больше не биндит освобождённую `TexA`.
3. [runtime/hle/acnh_perf_hooks.c](../runtime/hle/acnh_perf_hooks.c) (строки 280, 303, 309, 316–318, 2460–2474): отключены `gate_havok_cloth = false`, `gate_phive_cloth = false`, `enable_actor_phase_stagger = false`, `enable_skel_stagger = false` (ткань работает в полные 30 Гц благодаря нативным C HLE); из `gate_comp_vtable` удалены `BodyComponent`, `FtrActionRoot`, `Field` и `ModelBindLightComponent` (`0x0104b9d0`), оставлены исключительно невизуальные компоненты (`XLink`, `Clock`, `LocalWind`).

---

## 8. Зелёные 4×4 пиксельные блоки на глазах Тома Нука, NPC, жителей и игрока

### Симптомы
На крупных планах (диалоги с Томом Нуком, Тимми/Томми, жителями и игроком) вдоль границы радужки, белка глаза и век появлялись отчётливые оливково-зелёные квадраты 4×4 пикселя.

### Коренная причина
При перекодировании текстур Switch (ASTC) в формат, поддерживаемый Wii U Latte (BC1/DXT1, `0x1A`), высококонтрастные текстуры глаз `mEye_Alb.*` попадали под блочное 4×4 RGB565-квантование (а затем дополнительно теряли резкость при половинном даунскейле мип-0). В одном блоке 4×4 одновременно оказывались тёмно-коричневые веки/зрачок, чисто-белый белок и синие/бирюзовые блики: линейная интерполяция двух 16-битных RGB565-конечных точек давала паразитные оливково-зелёные промежуточные цвета.

### Исправление
- В [tools/assets/convert_romfs.py](../tools/assets/convert_romfs.py) (строки 238–242, 358–364, 496–502): добавлен предикат `is_eye_alb_name()` (`"eye_alb" in name.lower()`) и флаг `needs_eye_rgba8`. Все текстуры глаз декодируются напрямую в безпотерьный несжатый формат `RGBA8_SRGB` (`target_hi = 0x0B`, `0x0B06`) с ограничением размера `tex_max_dim <= 128` (`128×64`), минуя BC1/BC3.
- В [tools/assets/downscale_wiiu_textures.py](../tools/assets/downscale_wiiu_textures.py) (строки 39–42, 170): `is_eye_alb_name()` защищает `mEye_Alb.*` от половинного уменьшения мип-0.
- Обработаны все **462 модели персонажей / 7,392 текстуры `mEye_Alb`**, после чего автоматически пересчитана таблица `System/Resource/ResourceSizeTable.srsizetable` (RSTB) с достаточным запасом под увеличившийся размер несжатых мипов.

---

## 9. Падение `w25_soak_v3` (`f_115e200`, `signal 10` в `mallinfo+0x24`, 188,417 `oob-guard`) и зависание `f=3206`

### Симптомы
В длительном прогоне `w25_soak_v3` зафиксированы `188,417` срабатываний `oob-guard`, падение с `signal 10` (`SIGBUS`) в `mallinfo+0x24` внутри перекомпилированной функции `f_115e200`, а также зависание прогона на кадре `f=3206`.

### Коренная причина
GCC для PowerPC (`powerpc-eabi-gcc`) на уровнях `-O2` и `-O3` **по умолчанию включает `-ffp-contract=fast`**, самопроизвольно склеивая независимые операции `fmul` + `fadd` из перекомпилированного ARM64-кода в одну инструкцию FMA (`fmadds`) с промежуточным округлением повышенной точности:
1. Внутри Hoare quicksort `f_115e200` компаратор вычислял скалярное произведение, где компилятор сгенерировал `fmadds` асимметрично для `cmp(a, b)` и `cmp(b, a)`.
2. На **17%** пар векторов возникало расхождение на **1 ULP**, нарушая аксиому строгого слабого порядка (`cmp(a, b) && cmp(b, a)` либо нарушение транзитивности).
3. В **44.3%** прогонов быстрой сортировки Hoare это приводило к бесконечному циклу (`f=3206` stall) или неограниченной рекурсии, которая переполняла 64 КБ хостовый стек PPC потока и затирала соседние структуры `Cpu` и `OSThread` (проявляясь как `188,417` `oob-guard` и краш в `mallinfo+0x24`).

### Исправление
- Флаг **`-ffp-contract=off`** добавлен глобально во все профили компиляции рекомпилятора и рантайма:
  - [tools/recomp/rpl_pack.py](../tools/recomp/rpl_pack.py) (строки 31, 40, 50, 60): `PPC_CFLAGS`, `PPC_T0_CFLAGS`, `PPC_HOT_PS_CFLAGS`, `PPC_HOT_CFLAGS`.
  - [Makefile](../Makefile) (строки 44, 50, 57, 62): `CFLAGS`, `RPL_CFLAGS`, `HOT_CFLAGS`, `COLD_CFLAGS`.
  - Критичные HLE-модули (например, [game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c), строки 51–55) и хостовые тесты (`test_game_hot_hle_t23_world.py`, `test_game_hot_hle_t24_p1_hot.py`, `test_game_hot_hle_t25_phive_grp.py`) также явно задают `-ffp-contract=off` / `#pragma GCC optimize("fp-contract=off")`.
- **Без потери скорости FMA:** для настоящих ARM64-инструкций `fmadd`/`fmsub`/`fmla` кодогенератор [tools/recomp/gen.py](../tools/recomp/gen.py) (строки 515, 4240, 4378) и [runtime/core/simd_ops.c](../runtime/core/simd_ops.c) / [runtime/include/simd.h](../runtime/include/simd.h) / [runtime/include/simd_hot.h](../runtime/include/simd_hot.h) используют явный `__builtin_fmaf()`, который под `-ffp-contract=off` продолжает компилироваться в одну аппаратную инструкцию `fmadds`.

---

## 10. Регрессия Wave 25: сплошные чёрные деревья/сорняки и чёрные океанские скалы/пена

### Симптомы
После внедрения 3-ядерного SMP-распараллеливания `agl::lyr::Renderer` (Tier-22) в речи Тома Нука деревья и сорняки стали сплошными чёрными силуэтами, а океанские скалы и пена также отрисовывались чёрными.

### Коренные причины
В [runtime/hle/game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c) проявились сразу 3 взаимосвязанных дефекта:
1. **Коллизия `sort_key` под нестабильным `HeapSort`:** функция `t22_run_dm_chunk_task()` передавала в `f_2a29b80` (`DisplayListPool::begin`) общий `p->dm_sort_key` вместо уникального `chunk->sort_key`. Ключ совпадал с барьерным DisplayList `0x02ab4980` (`gsys::Layer3D::draw_`), который переключает RenderBuffer/G-Buffer. При финальной сортировке списков (`f_2a2b0c0` → `f_2a28b60` → `sead::PtrArrayImpl::heapSort` `0x02a09530`) нестабильный бинарный HeapSort менял относительный порядок списков с одинаковыми ключами: геометрия рисовалась до или после смены буфера, теряя свет/G-Buffer.
2. **Коллизия со слотом `"Post"`:** при разбиении шага на несколько плоских sub-DL дополнительные ключи вылезали на ключ финального DL `"Post"` этого же слоя, снова вызывая перестановку в `HeapSort`.
3. **Рассинхрон кэша `agl::DrawContext +0x101` (`mShaderMode`):** при параллельном выполнении чанков на разных ядрах и возврате на вызывающее ядро кэшированное поле `mShaderMode` (`+0x101`) не сбрасывалось, из-за чего следующий DrawMethod пропускал привязку шейдера/состояния. Кроме того, требовался полный список stateful-коллбэков, вызывающих `applyRenderBuffer` (`0x02a2b7d0`).

### Исправление
В [runtime/hle/game_hot_hle_t22_render_smp.c](../runtime/hle/game_hot_hle_t22_render_smp.c) (строки 29–37, 91–99, 304, 526–533, 619–652, 1546–1715, 1780–1910):
- **Уникальные плоские ключи в шаге слоя `0x102`:** `t22_run_dm_chunk_task()` передаёт строго уникальный монотонный `chunk->sort_key` в диапазоне `[base_key + 1 .. base_key + 0x100]` (`T22_LAYER_KEY_BUDGET = 0x100u`). Разбиение разрешается только при наличии `out_post_key` из `drawLayer` (`0x02a282f0`), сдвигая `"Post"` на строго больший ключ `out_post_key <= base_key + 0x101 < next_layer_base_key`. Глубина списков остаётся строго плоской (depth-1, без вложенных `CMD_CALL`, что сохраняет `DRS` и `shadow_peek` в `gx2_replay`).
- **Полный 5-PC denylist `applyRenderBuffer`:** аудит всего 40 МБ бинарника `main` выявил все 5 stateful DrawMethod-адресов: `0x02ab4980` (`T22_LAYER3D_STATEFUL_PC`), `0x0175ab10`, `0x0247b340`, `0x02c806d0`, `0x0176a660`. Каждый из них всегда исполняется последовательно на вызывающем ядре на своём точном индексе `j` (с предварительным сбросом открытого serial DL).
- **Инвалидация `mShaderMode` (`+0x101 = 0`):** выполняется на каждом воркере перед началом чанка и на вызывающем ядре после каждой параллельной волны (точное поведение `0x029c36d0(ctx, 0, 0)` при сохранении `+0x108` `mDirtyTextureBitmask`).
- **Верификация:** в [tools/test_game_hot_hle_t22_render_smp.py](../tools/test_game_hot_hle_t22_render_smp.py) добавлен реальный нестабильный `sim_heapsort_dls()` (`SMP Test 6`, 20 кадров), проверяющий строгую уникальность ключей, сброс `+0x101` и отсутствие гонок (`stale=0 collisions=0 races=0`).

---

## 11. Пропавшие южный/восточный/западный пляжи и OOM (`FldOut*`, `PltFlw*`, `AppStaticHeap`, `PocketMenu`)

### Симптомы
1. На острове отсутствовали полосы южного, восточного и западного пляжей (и часть цветов `PltFlw*`).
2. После попытки разблокировать `Model/FldOut*` возникла цепочка OOM в `ResUnitMgr`, `StaticResUnitMgr`, `AppStaticHeap`, `XLink::Objects` и при открытии инвентаря `PocketMenu`.

### Коренные причины
1. **Скрытый bloat от `Model/FldOut*_pbc`:** снятие блокировки с `Model/FldOut*` открыло не только 20 визуальных полос берега/скал/аэропорта/рек (`Model/FldOutS*/E*/W*/N*`), но и массовую предзагрузку **84 вариантов файлов коллизий `Model/FldOut*_pbc`** по всем шаблонам карт (`+4.48 MiB` неиспользуемой памяти на старте).
2. **Недооценка `root_overhead`:** резерв `8 MiB` в [loader.c](../runtime/core/loader.c) был меньше фактических `9.86 MiB` (`4 MiB` компактная malloc-арена + `~5.86 MiB` измеренных `[wm]` `sead::SystemManagers`), что вызывало OOM при создании `AppStaticHeap`.
3. **Недостаточный `AresMemoryMgrLayoutHeap`:** размер `2.0 MiB` не вмещал `PocketMenu` (`2,002 KiB` + `LCursor`).

### Исправление
1. **Точечный фильтр ресурсов** ([runtime/core/loader.c](../runtime/core/loader.c), строки 4131–4149, 4253–4267):
   - В `ResUnitMgr` блокируются только дальние горизонты моря `Model/FldOutSea*` (52 файла) и предзагружаемые коллизии `Model/FldOut*_pbc` (84 файла, `-4.48 MiB`), при полном сохранении всех 20 визуальных полос пляжей/скал/аэропорта/рек.
   - Визуальным пляжам (`FldOutS*/E*/W*/N*`), цветам (`PltFlw*`), `FenceShareTexture` и `UnitIconTentSet` разрешён чистый spill в `ResMgr_CompWeak` после LRU-вытеснения (`f_31eb230`).
2. **Точный `root_overhead` и бюджеты под 728 MiB retail-арену** ([runtime/core/loader.c](../runtime/core/loader.c), строки 592–675, 2313–2382; [runtime/core/main_wiiu.c](../runtime/core/main_wiiu.c), строки 291–308):
   - `root_overhead = retail ? 10 MiB : 8 MiB`.
   - `ideal_min_arena = 728 MiB` (`50M` prefix + `2M` VPOOL + `676M` heap → `666M` usable `max_total`, с резервом нативной MEM2 `136 MiB`, жёсткий минимум `122 MiB` для Aroma).
   - Бюджеты 6 корневых куч (retail): `cSys = 95M`, `cGfx = 59M`, `cRes = 65M`, `cSnd = 19M`, `cScene = 114M`, `cOthers = 314M`.
   - Таблица пулов ресурсов `0x039d4e10[0..2]` (retail): `ResUnitMgr = 20.625 MiB` (`20M + 640K`), `StaticResUnitMgr = 31.75 MiB` (`31M + 768K`), третий пул `0.125 MiB` (`128K`).
   - `AresMemoryMgrLayoutHeap` поднят с `2.0 MiB` до `2.50 MiB` (`2560 KiB` retail / `3 MiB` Cemu — `PocketMenu` + `LCursor` помещаются без OOM).
   - `Game::XLink::System = 4.75 MiB` (`4864 KiB`), `XLink::Objects = 2.50 MiB` (`2560 KiB` — вмещает все 20 `FieldOutsideObject` пляжных акторов).

---

## 12. Просадка нативной MEM2 до `167M` и фрагментация простоя 16 MiB MEM1

### Симптомы
В игровом процессе свободная нативная MEM2 проседала до `167 MiB`, а в быстрой 32 MiB eDRAM-памяти MEM1 простаивало до `16 MiB`, которые не могли использоваться RenderTarget'ами (приводя к лишнему переливу RT в MEM2 и падению полосы пропускания на реальной Wii U).

### Коренные причины
1. **Раздувание сегментов командных буферов NVN:** `OVERFLOW_INIT_MAX` в [cmdbuf.c](../runtime/nvn/cmdbuf.c) составлял `16 KiB` на каждый маленький command buffer, а старые отработанные слоты `s != o->slot` у долгоживущих узлов не освобождались.
2. **Ошибочный критерий выделения MEM1 eDRAM:** проверка свободного места в MEM1 требовала, чтобы **один непрерывный блок** покрывал одновременно и `image_size`, и весь страховочный запас (`+3.0 MiB` / `+4.5 MiB`). Из-за фрагментации в `s_rt_recycle` проверка давала ложный отказ, даже когда непрерывного блока хватало под сам RT, а суммарной свободной MEM1 хватало под запас — в итоге RT уезжали в MEM2.
3. **Раздутый статический кэш FetchShader:** массив `s_fetch_cache` имел `FETCH_CACHE_CAP = 1024` и избыточное число полей `VboSwapField` на поток.

### Исправление
1. **[runtime/nvn/cmdbuf.c](../runtime/nvn/cmdbuf.c)** (строки 30, 477–498, 900–1034):
   - `OVERFLOW_INIT_MAX` снижен с `16 KiB` до `2 KiB` (`0x800u`) с геометрическим удвоением (`×2`) последующих сегментов в `overflow_seg()` (**`+14..18 MiB` MEM2**).
   - В `nvn_cmdbuf_trim_overflow()` добавлена обрезка отработанных нетекущих слотов (`s != o->slot`, не закреплённых `pmask` и с `slot_busy_seq[s] <= cur_done_seq`) при простое `> 8` кадров или общем объёме `> 4 MiB` (**`+2..4 MiB` MEM2**).
2. **[runtime/nvn/gx2/gx2_textures.c](../runtime/nvn/gx2/gx2_textures.c)** (строки 403–493, 2098, 2360, 2473):
   - Разделены требования непрерывности и общего запаса в `mem1_has_room(need_contig, need_total, align)`: `wiiu_mem1_max_alloc_bytes(align) >= need_contig && wiiu_mem1_free_bytes() >= need_total`.
   - `gx2_tex_reclaim_mem1_for_alloc()` поэтапно очищает `s_deferred_free` и вытесняет старейшие отработанные записи `s_rt_recycle` до выполнения обоих условий.
   - `rt_tier_allow_mem1()`: `Tier 1` (`image_size`, primary drain), `Tier 2` (`need_contig = image_size`, `need_total = image_size + 3.0 MiB`), `Tier 3` (`image_size <= 6 MiB`, `need_total = image_size + 4.5 MiB`). Возвращает **`+8..12 MiB` MEM2** и восстанавливает заполнение быстрой MEM1 eDRAM.
3. **[runtime/nvn/gx2/gx2_shaders.c](../runtime/nvn/gx2/gx2_shaders.c)** (строка 718) и **[runtime/nvn/gx2/gx2_backend.h](../runtime/nvn/gx2/gx2_backend.h)** (строки 383–391):
   - `FETCH_CACHE_CAP` уменьшен `1024 → 512`, `VBO_SWAP_FIELDS_MAX` установлен в `8` (`VboSwapField fields[8]`), что экономит **`+1.55 MiB`** статической MEM2.

---

## 13. Тихий обход 46 новых нативных C HLE Tier-23 через прямые вызовы внутри RPL и 1-инструкционные thunks

### Симптомы
После добавления 45 новых нативных C HLE Tier-23 (`t23_gsys`, `t23_p1`, `t23_phive`, `t23_world`) профилирование показало, что значительная их часть вообще не вызывалась на горячих путях, а вместо них исполнялся медленный перекомпилированный код в `acnh_hot_0.rpl`.

### Коренная причина
1. **Прямые intra-RPL вызовы:** кодогенератор [tools/recomp/gen.py](../tools/recomp/gen.py) для вызовов внутри одного RPL генерирует прямой C-вызов `f_<addr>(c)` (в обход таблицы диспетчеризации `hle_override()`), если адрес цели не внесён в множество блокировки **`NO_DIRECT_CALL`** (строки 266–400; объединяется с `GAME_HOT_HLE_ADDRS`).
2. **1-инструкционные tail-branch thunks:** адрес `0x02ab7c50` в `acnh_hot_0.rpl` является 1-инструкционным переходником `b 0x02ab7c60` (аналогично ранее обнаруженному `0x0311ed90` → `b 0x0311eda0` в `hclSimulateOperator`). Вызовы на `0x02ab7c50` не перехватывались `hle_override(0x02ab7c60)` и уходили прямо в перекомпилированную версию.
3. **Загрязнение L2-кэша Core 1:** без включения чистых замен в **`EXCLUDE_FROM_HOT_EMIT`** (строки 80–134) мёртвые перекомпилированные копии оставались в `.text` модуля `acnh_hot_0.rpl`.

### Исправление
- В [tools/recomp/gen.py](../tools/recomp/gen.py):
  - Все 45 адресов Tier-23 + thunk `0x02ab7c50` (46 адресов) добавлены в **`NO_DIRECT_CALL`** (строки 388–400) — ни один внутримодульный вызов больше не может обойти `hle_override()`.
  - 45 проверенных чистых замен (без вызовов `dispatch_lookup()` на свой PC) добавлены в **`EXCLUDE_FROM_HOT_EMIT`** (строки 123–134), освобождая L2-кэш Core 1.
- В [runtime/core/loader.c](../runtime/core/loader.c) (строки 5279–5286): добавлена явная привязка thunk'а `hle_override(0x02ab7c50ull, hle_game_02ab7c60, "gsys_Model_calcMtx_thunk")` (наряду с `0x0311ed90` / `0x0311eda0` для `hclSimulateOperator`).

---

## 14. Превентивные защитные механизмы и матрица рисков на будущее

Чтобы ни один из перечисленных выше 13 классов дефектов (и смежные классы на реальной Wii U) не мог незаметно вернуться, ниже зафиксирован обязательный набор проверок и инженерных инвариантов.

### 14.1. Обязательные автоматические проверки сборки и CI

| Проверка | Что ловит | Конкретная реализация / ассерт |
|---|---|---|
| **1. Линт `-ffp-contract=off` (источники + бинарники)** | Повторное появление асимметричных `fmadds` в компараторах/сортировках (как `f_115e200`) | Проверка наличия `-ffp-contract=off` во всех профилях `Makefile`, `tools/recomp/rpl_pack.py` и всех `tools/test_*.py`; выборочный `objdump -d` на отсутствие неожиданных `fmadds`/`fmsubs` в функциях без `__builtin_fmaf`. |
| **2. Линт PPC Espresso: `lwarx`/`stwcx.` с `rA != 0` и запрет `__thread` (TLS)** | Аппаратные зависания/ошибки резервации на Espresso PPC750 и краши TLS в Split-RPL | Дизассемблер-проверка всех `.rpl`/`.rpx` на `lwarx`/`stwcx.` с `rA != 0` (атомики в `__WIIU__` должны использовать только `rA = 0`, как в `game_hot_hle_t22_render_smp.c`) и `readelf -S` / `nm` на отсутствие `.tdata`/`.tbss`/`__tls_get_addr`. |
| **3. Автопроверка согласованности `hle_override()` ↔ `NO_DIRECT_CALL` ↔ `EXCLUDE_FROM_HOT_EMIT`** | Тихий обход новых HLE прямыми вызовами и забытые 1-инструкционные thunks | Python-скрипт при сборке парсит все `hle_override(addr, ...)` и таблицы `*_register()` в `runtime/`, сверяя 100% покрытие в `NO_DIRECT_CALL` в `tools/recomp/gen.py`; отдельно сканирует дизассемблинг `main`/`sdk` на 1-инструкционные `b <override_addr>` thunks и требует их явного override; проверяет, что адреса в `EXCLUDE_FROM_HOT_EMIT` не имеют вызовов `dispatch_lookup(addr)`. |
| **4. Уникальность `sort_key` и фаззинг нестабильного `HeapSort`** | Повтор регрессии W25 (чёрные деревья/скалы из-за перестановки DL) | Регулярный прогон [tools/test_game_hot_hle_t22_render_smp.py](../tools/test_game_hot_hle_t22_render_smp.py) (`sim_heapsort_dls()`), ассерт `chunk->sort_key` строго возрастает внутри `T22_LAYER_KEY_BUDGET` (`0x100`) и `< out_post_key <= base_key + 0x101`, плюс автоматический аудит всех вызовов `0x02a2b7d0` (`applyRenderBuffer`) при изменении списка stateful PC. |
| **5. Контроль бюджетов памяти и watermarks (Retail 728M + Cemu)** | OOM `AppStaticHeap`, `ResUnitMgr`, `StaticResUnitMgr`, `PocketMenu`, просадка MEM2 и фрагментация MEM1 | Автоматический парсер логов soak-прогона с жёсткими порогами: `0` OOM в `ResUnitMgr`/`StaticResUnitMgr`/`AppStaticHeap`/`XLink::Objects`/`AresMemoryMgrLayoutHeap`; нативная MEM2 `>= 180 MiB` на Cemu (и `>= 122 MiB` не-аренного резерва на 728M Retail/Aroma); `t2w == 0` в `[gx2/tex2d]`; `sh_miss == 0`; `oob-guard == 0`; MEM1 утилизация `>= 20 MiB` без ложных переливов Tier 1/2 RT. |
| **6. Комплекс модульных регрессионных тестов** | Регрессии крипто/сейвов, пулов текстур, UBO-ринга, командных буферов и HLE | Обязательный прогон перед релизом: [test_tex2d_pool.py](../tools/test_tex2d_pool.py), [test_save_crypto_murmur.py](../tools/test_save_crypto_murmur.py), [test_nvn_submit_lifetime.py](../tools/test_nvn_submit_lifetime.py), [test_game_hot_hle_t22_render_smp.py](../tools/test_game_hot_hle_t22_render_smp.py), [test_ubo_ring_retirement.py](../tools/test_ubo_ring_retirement.py), [test_resource_heap_eviction.py](../tools/test_resource_heap_eviction.py), [test_acnh_perf_hooks.py](../tools/test_acnh_perf_hooks.py), [test_fontll_hle.py](../tools/test_fontll_hle.py) и всех `test_game_hot_hle_t*.py`. |
| **7. Визуальная регрессия по эталонным скриншотам (Golden Screenshots)** | Тихие визуальные поломки, не вызывающие краш (UI-скачки, пропавшая трава, зелёные глаза, чёрные деревья, пропавшие пляжи/часы) | Набор контрольных сцен в автопрогоне с ROI-сравнением: (а) диалоговое окно + курсор (проверка стабильности края `±1px` и кириллицы `И/Е/ъ/Т`); (б) крупный план лица Тома Нука/игрока (проверка отсутствия зелёных пикселей в `mEye_Alb`); (в) часы HUD `LClock` (цифры минут + плашка дня недели); (г) обзор острова с травой `FldUnit`, деревьями, палаткой и южным/восточным/западным пляжами + океанскими скалами. |

### 14.2. Матрица различий: реальная Wii U (Espresso + Latte) vs Cemu v2.6

Любое изменение графического бэкенда, многопоточности или памяти должно проверяться по обоим столбцам — исправление под Cemu не должно ломать железо, а успешный прогон в Cemu не гарантирует корректность на консоли:

| Аспект | Поведение в Cemu v2.6 | Поведение на реальной Wii U (Espresso + Latte) | Обязательный инвариант в коде |
|---|---|---|---|
| **Когерентность D-кэша CPU (Core 0 / 1 / 2)** | Хост x86/ARM64 обеспечивает кэш-когерентность автоматически; пропуск `DCFlushRange` незаметен | Espresso требует явного `DCFlushRange` / `DCInvalidateRange` между CPU и GPU (и аккуратных барьеров между ядрами для линейных GPU-буферов, напр. атлас шрифтов Core 2 → Core 1) | Всегда вызывать `DCFlushRange` перед уведомлением другого ядра/GPU (см. `gx2_tex_notify_font_atlas_updated()`), не полагаться на TSO хоста. |
| **`GX2Invalidate` vs кэш Cemu** | Игнорирует `GX2_INVALIDATE_MODE_TEXTURE` (использует `_quickStochasticHash()`); для UBO требует именно `GX2Invalidate(CPU\|UNIFORM_BLOCK)` (голый `DCFlushRange` обходит `LatteBufferCache`) | `GX2Invalidate` выполняет аппаратный сброс CPU D-кэша и инвалидацию GPU L1/L2 текстурного/константного кэша Latte | В `ubo_ring_flush_dirty()` всегда `GX2Invalidate(CPU\|modes)` (никогда не заменять голым `DCFlushRange`); для переиспользуемых `Tex2dPool` сохранять `+1` sentinel nonce-строку. |
| **Память MEM1 eDRAM (32 MiB) vs MEM2 DDR3** | MEM1 и MEM2 эмулируются в общей хостовой RAM/VRAM без реального штрафа пропускной способности | MEM1 eDRAM в разы быстрее MEM2 DDR3; промах Tier 1/2 RT в MEM2 резко снижает FPS GPU; фрагментация 32 MiB MEM1 критична | Сохранять раздельные `need_contig` и `need_total` в `gx2_tex_reclaim_mem1_for_alloc()` / `rt_tier_allow_mem1()` и агрессивно освобождать отработанные записи `s_rt_recycle`. |
| **Объём MEM2 и Aroma** | `~1,015 MiB` свободной MEM2 (маскирует утечки и OOM) | Retail `~864 MiB`, с Aroma `~850 MiB`; арена `728 MiB` оставляет `122..136 MiB` под Cafe OS + GX2 + FS + потоки | Тестировать все изменения в режиме имитации retail (`acnh_mem.cfg`: `arena_mb=728` и `712`), удерживать `root_overhead=10M` и не допускать возврата `FldOut*_pbc` или 16K overflow-сегментов. |
| **Стек потока и FMA** | Стек 64 КБ, одинаковый код PPC, но тайминги планировщика мягче | Реальный 64 КБ стек PPC750; любая асимметрия FP в сортировке или глубокая рекурсия мгновенно сносит `Cpu`/`OSThread` | Жёсткий `-ffp-contract=off` везде; явный `__builtin_fmaf` только для точных ARM64 FMA-инструкций. |
| **Атомарность и многопоточность** | Эмуляция JIT может скрывать часть гонок между Core 0/1/2 и задержки Core 2 растеризатора | Настоящее параллельное исполнение 3 ядер + строгие требования `lwarx`/`stwcx.` (`rA == 0`) и заметная латентность Core 2 | Все межъядерные очереди (шрифты, `SaveStreamCrypt`, `t22_render_smp`, `cmdbuf` overflow) защищены явными acquire/release атомиками и тестами на гонки. |
| **Целостность сохранений (`main.dat`)** | Быстрая хостовая ФС сглаживает окно TOCTOU | Медленная запись на NAND/SD расширяет окно гонки в разы | Запись сейва всегда синхронно на `AcnhMain` (`hle_save_thread_push_job`), живая RAM всегда plaintext (`SaveStreamCrypt`), коммит на SD/NAND асинхронно на Core 2 из копии `f->buf`. |

### 14.3. Правило при добавлении новых оптимизаций и HLE

1. **Никаких «потерьных» визуальных гейтов без доказательства отсутствия артефактов:** любые гейты вида skip-pass (SSAO, тени, ткань, `ModelBindLightComponent`, `FieldUnitModelMgr`) обязаны проверять все downstream-потребители (флаги вроде `*(this+0x420)+0x6c8`, алиасинг `DynTex`, радиусы ограничивающих сфер `FldUnit`/`PlayerBody`).
2. **Каждый новый `hle_override()` — атомарный коммит из 3 мест:** регистрация в `runtime/`, добавление адреса (и всех его 1-инструкционных thunks) в `NO_DIRECT_CALL` в [tools/recomp/gen.py](../tools/recomp/gen.py), и (только для чистых замен без `dispatch_lookup`) добавление в `EXCLUDE_FROM_HOT_EMIT` + модульный бит-в-бит тест в `tools/test_*.py`.
3. **Каждый новый текстовый/UI/ассетный конвейер обязан обновлять RSTB и проверять `sh_miss=0`:** добавление/изменение BNTX (например, `mEye_Alb`) всегда сопровождается пересчётом `ResourceSizeTable.srsizetable`, а пересборка шейдерного пака — проверкой покрытия `Layout/*.zs`.
