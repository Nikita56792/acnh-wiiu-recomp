# Утилиты, Сборка, Тестирование и Упаковка `acnh-wiiu`

> Состояние на 1 декабря и последние проверенные результаты: [STATUS_2026-12-01.md](STATUS_2026-12-01.md). Последняя сборка — gfx-r16; исходный loading-r1 WUP и текущий RPX имеют разный состав правок. Исторические утверждения ниже о стабильных 30 FPS не являются подтверждением текущей полной игровой стабильности.

> Для сборки `2026-11-30-loading-r1`, её ручного профиля Cemu, актуальных путей и известных дефектов см. [DIAGNOSTIC_2026-11-30.md](DIAGNOSTIC_2026-11-30.md). Для Python-инструментов используйте `.venv/bin/python`.

Актуальный практический справочник по структуре каталога, сборке 13 модулей (`acnh.rpx` + 12 `.rpl`), юнит-тестам Unicorn, модели производительности Real Wii U, прогонам Cemu 2.6 без App Nap, упаковке WUP и деплою на SD-карту Wii U.

---

## 1. Структура каталогов проекта

```text
<workspace>/
├── game/                   # Оригинальный дамп Switch (NSP + decrypted exefs/romfs) — НЕ удалять
├── acnh-wiiu/
│   ├── Makefile            # Сборка build/acnh.rpx и build/acnh_rt.rpl (+ build/acnh_rt.def)
│   ├── docs/               # Актуальная документация (ARCHITECTURE_AND_STATUS.md, TOOLS_AND_WORKFLOW.md)
│   ├── runtime/            # Исходники C рантайма Wii U
│   │   ├── core/           # main_wiiu.c, kernel.c, loader.c, dispatch.c, wiiu_platform.c, rt_rpl_stub.c, simd_ops.c, cpu_atomics.c
│   │   ├── hle/            # game_hot_hle[_t2..t7].c, acnh_perf_hooks.c, fontll_hle.c, nn_os_hot_hle.c, libc_hle.c, input_wiiu.c, vi_wiiu.c, movie_wiiu.c, swkbd_pl_ngc.c, acnh_bot.c
│   │   ├── nvn/            # objects.c, cmdbuf.c, formats.c, tegra.c + gx2/{gx2_device,gx2_replay,gx2_textures,gx2_shaders,gx2_compute_fb}.c
│   │   ├── services/       # audio_wiiu.c, fs_wiiu.c, time_acc_am.c, net_stubs.c
│   │   └── include/        # Заголовки рантайма, HLE (Tiers 1–7, perf_hooks, fontll, nn_os) и simd_hot.h
│   ├── tools/
│   │   ├── recomp/         # gen.py (Turbo v2/v3 + loop-header hoist), lifter.py, simd_c.py, rpl_pack.py, nso.py, analyze.py, hle_symbols_wiiu.txt
│   │   ├── shaders/        # maxwell_to_latte.py (Opt 1–5 + NaN-safe _latte_*), r600_audit.py, pack_cb1.py, extract_and_audit.py
│   │   ├── assets/         # convert_romfs.py, build_romfs_index.py, convert_movie.py, texdecode_cli
│   │   ├── packaging/      # stage_title.py, pack_console.py, test_cemu.py (-NSAppSleepDisabled YES), templates/bootHero16x9.png
│   │   ├── wiiu_perf_model.py # Модель Cemu -> Real Wii U (Espresso CPU, Latte GPU 550 MHz, Retail 864/850 MiB MEM2, MLC/USB/SD load)
│   │   ├── test_save_3/    # Сохранённый эталонный сейв Day 1/2 острова для автотестов Cemu
│   │   └── test_*_hle*.py  # Дифференциальные тесты Unicorn ARM64 vs C (Tiers 1–7, fontll, perf_hooks)
│   └── build/
│       ├── acnh.rpx / acnh.elf       # Главный исполняемый файл Wii U (ACNH_CPUPROF 0)
│       ├── acnh_rt.rpl / acnh_rt.def # Мост-рантайм для 11 игровых RPL
│       ├── rpls/                     # Все 11 скомпилированных игровых RPL (hot_0, main_0..8, sdk_0) для stage_title.py
│       ├── hot_main_addrs.txt        # PGO-упорядоченный список горячих функций для acnh_hot_0.rpl
│       ├── sdk_reachable_addrs.txt   # Reachable-only адреса sdk (10,950 функций -> 3.25 MiB acnh_sdk_0.rpl)
│       ├── sdk_fontll_hot_addrs.txt  # Горячие функции Monotype nn::fontll (-O2 в acnh_sdk_0.rpl)
│       ├── gen_turbo/                # Актуальный сгенерированный C-код (main + sdk)
│       ├── shaders/                  # wiiu_shaders.pak (4,178 пар, 0 ошибок), wiiu_shader_cb1.bin, latte_gsh/
│       ├── romfs_pak/                # WRFX v2 архивы (romfs_0..2.pak <= 1.6 GiB) + romfs_index.bin
│       ├── title/                    # Расшифрованный Wii U титул (code/ [13 модулей], content/, meta/)
│       ├── cemu_x64_root/            # Изолированный профиль Cemu 2.6 с тёплым Vulkan shaderCache
│       └── ACNH_WiiU_WUP/            # Финальный крипто-верифицированный WUP-установщик для Wii U
├── ACNHRecomp-main/        # Референс (NVN/аудио)
└── nx-main/                # Референс (Switch HLE)
```

---

## 2. Основные команды сборки и проверки

### 2.1. Быстрая сборка `acnh.rpx` и `acnh_rt.rpl` (после правок `runtime/`)
```bash
cd acnh-wiiu-recomp
make -j10 all
cp build/acnh.rpx build/title/code/acnh.rpx
cp build/acnh_rt.rpl build/title/code/acnh_rt.rpl
```

### 2.2. Пересборка 11 игровых RPL (`build/rpls/` -> `build/title/code/`)
> **Важно:** всегда кладите скомпилированные RPL в `build/rpls/`, чтобы `stage_title.py --skip-romfs` подхватывал все 13 модулей и автоматически рассчитывал `cos.xml max_codesize`! При изменении `hot_main_addrs.txt` перегенерируйте все 10 частей `main` (`hot_0` + `main_p0..8`), чтобы `total_funcs_discovered == 149,716`.
```bash
cd acnh-wiiu-recomp
MAIN_NSO="../game/decrypted/bd68bf29c8500e9c88ca844e1a6f77e8/0/main"
SDK_NSO="../game/decrypted/bd68bf29c8500e9c88ca844e1a6f77e8/0/sdk"

python3 tools/recomp/gen.py main "$MAIN_NSO" auto build/gen_turbo/main \
  --rpl-split 9 --inline-addrs build/hot_main_addrs.txt --hot-rpl

python3 tools/recomp/gen.py sdk "$SDK_NSO" auto build/gen_turbo/sdk \
  --only-addrs build/sdk_reachable_addrs.txt --hle tools/recomp/hle_symbols_wiiu.txt

mkdir -p build/rpls
python3 tools/recomp/rpl_pack.py --part hot_0 --rpl-name acnh_hot_0 \
  --src-dir build/gen_turbo/main/hot_0 --out-dir build/obj_turbo/hot_0 \
  --rpl-out build/rpls/acnh_hot_0.rpl --include runtime/include \
  --rt-import-def build/acnh_rt.def --clean-intermediates -j 10

for p in 0 1 2 3 4 5 6 7 8; do
  python3 tools/recomp/rpl_pack.py --part main_p${p} --rpl-name acnh_main_${p} \
    --src-dir build/gen_turbo/main/main_p${p} --out-dir build/obj_turbo/main_p${p} \
    --rpl-out build/rpls/acnh_main_${p}.rpl --include runtime/include \
    --rt-import-def build/acnh_rt.def --clean-intermediates -j 10 || exit 1
done

python3 tools/recomp/rpl_pack.py --part sdk --rpl-name acnh_sdk_0 \
  --src-dir build/gen_turbo/sdk --out-dir build/obj_turbo/sdk \
  --rpl-out build/rpls/acnh_sdk_0.rpl --include runtime/include \
  --rt-import-def build/acnh_rt.def --clean-intermediates -j 10
```

### 2.3. Пересборка и аудит шейдеров R600 (`wiiu_shaders.pak`)
```bash
cd acnh-wiiu-recomp
python3 tools/shaders/maxwell_to_latte.py --extra-bnsh-scope all --workers 10
cp build/shaders/wiiu_shaders.pak build/title/content/wiiu_shaders.pak
python3 tools/shaders/r600_audit.py build/title/content/wiiu_shaders.pak
# Ожидается: ok: true, total: 4178, errors: 0, r123_collisions: 0, zero_ubo_tex_ld_vs: 0
```

### 2.4. Юнит-тесты Unicorn (ARM64 vs C, 0 ULP) и хуки движка
```bash
cd acnh-wiiu-recomp
python3 tools/test_acnh_perf_hooks.py   # 7/7 PASS (WorldAoMap, DepthShadow, EnvMap, Cloth, Catchup, Cull)
python3 tools/test_game_hot_hle_t5.py   # Tier-5: 720/720 PASS
python3 tools/test_game_hot_hle_t6.py   # Tier-6: 960/960 PASS
python3 tools/test_game_hot_hle_t7.py   # Tier-7: 1,024/1,024 PASS
python3 tools/test_fontll_hle.py        # nn::font / fontll: 2,673/2,673 PASS
```

### 2.5. Автоматизированный тест на Cemu 2.6 + модель Real Wii U
> **Важно (macOS App Nap):** всегда запускайте под `caffeinate -i -d` (и убедитесь, что `defaults write info.cemu.Cemu NSAppSleepDisabled -bool YES`), иначе macOS замедляет фоновый Cemu в `5.3×` на E-ядрах!

**Сценарий A — сохранённый остров (`tools/test_save_3`):**
```bash
echo 1 > build/cemu_x64_root/cemu-isolated/portable/sdcard/acnh_bot.txt
caffeinate -i -d python3 tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/cemu_run_island \
  --seed-save tools/test_save_3 \
  --marker "[ACNH]" --hold-after-marker 190 \
  --shot-at 60,90,120,150,175 --timeout 260
python3 tools/wiiu_perf_model.py build/cemu_run_island/acnh_wiiu.log
```

**Сценарий B — чистый старт (аэропорт `cDeparture`):**
```bash
caffeinate -i -d python3 tools/packaging/test_cemu.py \
  --rpx build/title/code/acnh.rpx \
  --cemu-root build/cemu_x64_root \
  --output build/cemu_run_airport \
  --marker "[ACNH]" --hold-after-marker 110 \
  --shot-at 50,80,100 --timeout 185
python3 tools/wiiu_perf_model.py build/cemu_run_airport/acnh_wiiu.log
```

### 2.6. Стейджинг, упаковка крипто-верифицированного WUP и деплой на SD
1. Проверить: `ACNH_CPUPROF 0` в `runtime/core/kernel.c`, в `build/title/` **нет** `acnh_bot.txt`, все 11 RPL лежат в `build/rpls/`.
2. Собрать и крипто-верифицировать WUP:
```bash
python3 tools/packaging/stage_title.py --skip-romfs
python3 tools/packaging/pack_console.py
# Ожидается: CRYPTO-VERIFIED PASS! и build/ACNH_WiiU_WUP/00000000.app <= 32 KiB
```
3. Для переноса на SD-карту Wii U скопировать `build/ACNH_WiiU_WUP/` в `sd:/install/ACNH_WiiU_WUP/` и выполнить `dot_clean -m /Volumes/<SD>` (0 файлов `._*` / `.DS_Store`).
4. После прогона на реальной консоли Wii U передать лог `/vol/external01/acnh_wiiu.log` в `python3 tools/wiiu_perf_model.py <wiiu.log>` для точной калибровки `k_guest` и финального тюнинга DRS/порогов.
