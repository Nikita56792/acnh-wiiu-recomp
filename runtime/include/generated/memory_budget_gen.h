// ============================================================================
// AUTO-GENERATED FILE — DO NOT EDIT DIRECTLY
// Source:    acnh-wiiu/specs/memory_budget.toml
// Generator: acnh-wiiu/tools/gen_memory_budget.py
// Verify:    python3 acnh-wiiu/tools/gen_memory_budget.py --verify
// ============================================================================
#ifndef ACNH_MEMORY_BUDGET_GEN_H
#define ACNH_MEMORY_BUDGET_GEN_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- Hardware Bounds ----
#define ACNH_MEM_HW_MEM1_BYTES                 33554432ULL
#define ACNH_MEM_HW_MEM2_TOTAL_BYTES           1073741824ULL
#define ACNH_MEM_HW_MEM2_PRE_ARENA_FLOOR       882900992ULL
#define ACNH_MEM_HW_MEM2_NON_ARENA_IDEAL       88080384ULL
#define ACNH_MEM_HW_MEM2_NON_ARENA_MIN         85983232ULL

// ---- Compact 32-bit Guest Arena Layout ----
#define ACNH_MEM_ARENA_GUEST_LO                0x03200000ULL
#define ACNH_MEM_ARENA_GUEST_HI_CEMU           0x37800000ULL
#define ACNH_MEM_ARENA_HEAP_BASE               0x06400000ULL
#define ACNH_MEM_ARENA_FIXED_PREFIX_BYTES      52428800ULL
#define ACNH_MEM_ARENA_VPOOL_BYTES             2097152ULL
#define ACNH_MEM_ARENA_RETAIL_GUEST_SIZE       796917760ULL
#define ACNH_MEM_ARENA_RETAIL_HEAP_MAX         742391808ULL
#define ACNH_MEM_ARENA_CEMU_GUEST_SIZE         878706688ULL
#define ACNH_MEM_ARENA_CEMU_HEAP_MAX           824180736ULL
#define ACNH_MEM_ARENA_RETAIL_THRESHOLD        786432000ULL
#define ACNH_MEM_ARENA_MIN_HEAP_BYTES          134217728ULL
#define ACNH_MEM_ARENA_ALIGN_BYTES             4194304ULL

#define ACNH_MEM_PREFIX_MAIN_BASE              0x01000000ULL
#define ACNH_MEM_PREFIX_HLE_BASE               0x04AC0000ULL
#define ACNH_MEM_PREFIX_HLE_SIZE               0x00080000ULL
#define ACNH_MEM_PREFIX_TLS_BASE               0x04B40000ULL
#define ACNH_MEM_PREFIX_TLS_SIZE               0x00080000ULL
#define ACNH_MEM_PREFIX_HLE_HEAP_BASE          0x04BC0000ULL
#define ACNH_MEM_PREFIX_HLE_HEAP_SIZE          0x00400000ULL
#define ACNH_MEM_PREFIX_ALIAS_BASE             0x04FC0000ULL
#define ACNH_MEM_PREFIX_ALIAS_SIZE             0x00040000ULL
#define ACNH_MEM_PREFIX_SDK_BASE               0x05000000ULL
#define ACNH_MEM_PREFIX_STACK_BASE             0x06300000ULL
#define ACNH_MEM_PREFIX_STACK_SIZE             0x00100000ULL

// ---- Root Overhead & FldOut*_pbc Cache ----
#define ACNH_MEM_SYS_MGR_RESERVE_RETAIL        6291456ULL
#define ACNH_MEM_SYS_MGR_RESERVE_CEMU          2097152ULL
#define ACNH_MEM_MALLOC_ARENA_RETAIL           2097152ULL
#define ACNH_MEM_MALLOC_ARENA_CEMU             6291456ULL
#define ACNH_MEM_ROOT_OVERHEAD_RETAIL          (ACNH_MEM_SYS_MGR_RESERVE_RETAIL + ACNH_MEM_MALLOC_ARENA_RETAIL)
#define ACNH_MEM_ROOT_OVERHEAD_CEMU            (ACNH_MEM_SYS_MGR_RESERVE_CEMU + ACNH_MEM_MALLOC_ARENA_CEMU)
#define ACNH_MEM_PBC_CACHE_SLOTS               16U
#define ACNH_MEM_PBC_CACHE_SLOT_BYTES          55296U
#define ACNH_MEM_PBC_CACHE_TOTAL_BYTES         884736ULL
#define ACNH_MEM_MALLOC_USABLE_FLOOR           524288ULL

// ---- Top-6 sead Partitions ----
#define ACNH_MEM_PARTITIONS_PATCH_OFF          0x029D4DE0ULL
#define ACNH_MEM_PARTITIONS_RETAIL_TOTAL       734003200ULL
#define ACNH_MEM_PARTITIONS_CEMU_TOTAL         815792128ULL
#define ACNH_MEM_COTHERS_IDEAL_RETAIL          348127232ULL
#define ACNH_MEM_COTHERS_FLOOR_RETAIL          308281344ULL
#define ACNH_MEM_COTHERS_FLOOR_CEMU            268435456ULL

// Vanilla v1.0.0 expected table values
#define ACNH_MEM_VANILLA_CSYS                  0x0C0DF000ULL
#define ACNH_MEM_VANILLA_CGFX                  0x0A000000ULL
#define ACNH_MEM_VANILLA_CRES                  0x042271F8ULL
#define ACNH_MEM_VANILLA_CSND                  0x08100000ULL
#define ACNH_MEM_VANILLA_CSCENE                0x22C00000ULL
#define ACNH_MEM_VANILLA_COTHERS               0x607B2000ULL

// Retail (760 MiB arena -> 708 MiB heap_max -> 700.00 MiB total)
#define ACNH_MEM_RETAIL_CSYS                   87556096ULL
#define ACNH_MEM_RETAIL_CGFX                   36175872ULL
#define ACNH_MEM_RETAIL_CRES                   99614720ULL
#define ACNH_MEM_RETAIL_CSND                   35913728ULL
#define ACNH_MEM_RETAIL_CSCENE                 126615552ULL
#define ACNH_MEM_RETAIL_COTHERS                348127232ULL

// Cemu / 2 GiB devkit (838 MiB arena -> 786 MiB heap_max -> 778.00 MiB total)
#define ACNH_MEM_CEMU_CSYS                     122683392ULL
#define ACNH_MEM_CEMU_CGFX                     106692608ULL
#define ACNH_MEM_CEMU_CRES                     71303168ULL
#define ACNH_MEM_CEMU_CSND                     32768000ULL
#define ACNH_MEM_CEMU_CSCENE                   127926272ULL
#define ACNH_MEM_CEMU_COTHERS                  354418688ULL

// ---- ResUnitMgr / StaticResUnitMgr / UIIconResMgr Table ----
#define ACNH_MEM_RES_POOLS_PATCH_OFF           0x029D4E10ULL
#define ACNH_MEM_VANILLA_RES_UNIT_MGR          0x46000000ULL
#define ACNH_MEM_VANILLA_STATIC_RES_UNIT_MGR   0x0B400000ULL
#define ACNH_MEM_VANILLA_UI_ICON_RES_MGR       0x00D00000ULL
#define ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL      35913728ULL
#define ACNH_MEM_STATIC_RES_UNIT_MGR_RETAIL    33292288ULL
#define ACNH_MEM_UI_ICON_RES_MGR_RETAIL        524288ULL
#define ACNH_MEM_RES_UNIT_MGR_MIN_RETAIL       8388608ULL
#define ACNH_MEM_STATIC_RES_UNIT_MGR_MIN_RET   20971520ULL
#define ACNH_MEM_UI_ICON_RES_MGR_MIN_RETAIL    524288ULL
#define ACNH_MEM_RES_UNIT_MGR_CEMU             22544384ULL
#define ACNH_MEM_STATIC_RES_UNIT_MGR_CEMU      49283072ULL
#define ACNH_MEM_UI_ICON_RES_MGR_CEMU          3145728ULL

// ---- UIHeap & Children -> UIStageHeap (14.50 MiB exact) ----
#define ACNH_MEM_UI_HEAP_RETAIL                69468160ULL
#define ACNH_MEM_UI_HEAP_CEMU                  72089600ULL
#define ACNH_MEM_UI_STAGE_MIN_BYTES            15204352ULL
#define ACNH_MEM_UI_LAYOUT_RETAIL              2359296ULL
#define ACNH_MEM_UI_SWKB_RETAIL                3145728ULL
#define ACNH_MEM_UI_SWKB_FORM_RETAIL           524288ULL
#define ACNH_MEM_UI_FONT_RETAIL                7340032ULL
#define ACNH_MEM_UI_UISWKB_RETAIL              18350080ULL
#define ACNH_MEM_UI_STATIC_RETAIL              22544384ULL
#define ACNH_MEM_UI_LAYOUT_CEMU                3145728ULL
#define ACNH_MEM_UI_SWKB_CEMU                  4194304ULL
#define ACNH_MEM_UI_SWKB_FORM_CEMU             786432ULL
#define ACNH_MEM_UI_FONT_CEMU                  7340032ULL
#define ACNH_MEM_UI_UISWKB_CEMU                18874368ULL
#define ACNH_MEM_UI_STATIC_CEMU                22544384ULL
#define ACNH_MEM_UI_LYT_ALLOCATOR_RETAIL       2097152ULL
#define ACNH_MEM_UI_LYT_ALLOCATOR_CEMU         2097152ULL
#define ACNH_MEM_UI_IWNN_RETAIL                262144ULL
#define ACNH_MEM_UI_IWNN_CEMU                  262144ULL

// ---- MsgHeap & MsgHeapTextRes ----
#define ACNH_MEM_MSG_HEAP_BASE_RETAIL          16252928ULL
#define ACNH_MEM_MSG_HEAP_BASE_CEMU            17825792ULL
#define ACNH_MEM_MSG_TEXT_RES_BASE             14024704ULL
#define ACNH_MEM_MSG_VOICE_RETAIL              458752ULL
#define ACNH_MEM_MSG_VOICE_CEMU                524288ULL
#define ACNH_MEM_MSG_VOICE_RES_RETAIL          458752ULL
#define ACNH_MEM_MSG_VOICE_RES_CEMU            524288ULL
#define ACNH_MEM_MSG_HEADROOM_MIN              1310720ULL
#define ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST     52166656ULL

// ---- Critical Sub-Heaps ----
#define ACNH_MEM_APP_STATIC_RESERVE_RETAIL     131072ULL
#define ACNH_MEM_APP_STATIC_RESERVE_CEMU       4194304ULL
#define ACNH_MEM_APP_STATIC_FALLBACK           322961408ULL
#define ACNH_MEM_FOR_XLINK_ASSET_RETAIL        31719424ULL
#define ACNH_MEM_FOR_XLINK_ASSET_CEMU          28573696ULL
#define ACNH_MEM_GAME_XLINK_SYS_RETAIL         7077888ULL
#define ACNH_MEM_GAME_XLINK_SYS_CEMU           7077888ULL
#define ACNH_MEM_XLINK_OBJECTS_RETAIL          4718592ULL
#define ACNH_MEM_XLINK_OBJECTS_CEMU            4718592ULL
#define ACNH_MEM_RES_MGR_STATIC_RETAIL         26476544ULL
#define ACNH_MEM_RES_MGR_STATIC_CEMU           26476544ULL
#define ACNH_MEM_CHAR_ANIM_ARENA_BYTES         12582912ULL
#define ACNH_MEM_CHAR_ANIM_ARCHIVE_BYTES       12464128ULL
#define ACNH_MEM_SAVE_HEAP_RETAIL              58195968ULL
#define ACNH_MEM_SAVE_HEAP_CEMU                58720256ULL
#define ACNH_MEM_FIELD_HEAP_RETAIL             10485760ULL
#define ACNH_MEM_FIELD_HEAP_CEMU               11534336ULL
#define ACNH_MEM_STATIC_FIELD_HEAP_RETAIL      9043968ULL
#define ACNH_MEM_NON_STATIC_FIELD_HEAP_RETAIL  1048576ULL
#define ACNH_MEM_GAME_SOUND_SYS_RETAIL         17301504ULL
#define ACNH_MEM_GAME_SOUND_SYS_CEMU           18350080ULL
#define ACNH_MEM_FOR_BGM_STATIC_RETAIL         786432ULL
#define ACNH_MEM_FOR_BGM_STATIC_CEMU           1048576ULL

// ---- Graphics & UnitHeap Caps ----
#define ACNH_MEM_GFX_DISP_MAX_W                1024U
#define ACNH_MEM_GFX_DISP_MAX_H                576U
#define ACNH_MEM_GFX_AGL_WORK_RETAIL           262144ULL
#define ACNH_MEM_GFX_AGL_WORK_CEMU             2097152ULL
#define ACNH_MEM_GFX_DYN_TEX_POOL0_RETAIL      26738688ULL
#define ACNH_MEM_GFX_DYN_TEX_POOL0_CEMU        31457280ULL
#define ACNH_MEM_GFX_DYN_TEX_POOL1             6291456ULL
#define ACNH_MEM_UHEAP_MAIN_BLOCK_BYTES        0x00060000ULL
#define ACNH_MEM_UHEAP_MAIN_MAX_BLOCKS         1U
#define ACNH_MEM_UHEAP_SMALL_BLOCK_BYTES       0x00020000ULL
#define ACNH_MEM_UHEAP_SMALL_MAX_BLOCKS        1U
#define ACNH_MEM_UHEAP_LARGE_BLOCK_BYTES       0x00100000ULL
#define ACNH_MEM_UHEAP_LARGE_MAX_BLOCKS        1U

// ---- 14-Language Message Scaling ----
#define ACNH_MEM_LANG_COUNT                    14U
#define ACNH_MEM_LANG_EXTRA_JA                 0ULL /* JPja */
#define ACNH_MEM_LANG_EXTRA_EN_US              0ULL /* USen */
#define ACNH_MEM_LANG_EXTRA_EN_GB              0ULL /* EUen */
#define ACNH_MEM_LANG_EXTRA_RU                 0ULL /* EUru */
#define ACNH_MEM_LANG_EXTRA_KO                 0ULL /* KRko */
#define ACNH_MEM_LANG_EXTRA_ZH_HANS            0ULL /* CNzh */
#define ACNH_MEM_LANG_EXTRA_ZH_HANT            0ULL /* TWzh */
#define ACNH_MEM_LANG_EXTRA_ES                 786432ULL /* EUes */
#define ACNH_MEM_LANG_EXTRA_ES_419             786432ULL /* USes */
#define ACNH_MEM_LANG_EXTRA_IT                 786432ULL /* EUit */
#define ACNH_MEM_LANG_EXTRA_NL                 786432ULL /* EUnl */
#define ACNH_MEM_LANG_EXTRA_FR                 1572864ULL /* EUfr */
#define ACNH_MEM_LANG_EXTRA_FR_CA              1572864ULL /* USfr */
#define ACNH_MEM_LANG_EXTRA_DE                 1572864ULL /* EUde */

// ============================================================================
// Compile-Time Algebraic Invariants (C11 _Static_assert)
// ============================================================================
_Static_assert(
    ACNH_MEM_ARENA_RETAIL_GUEST_SIZE + ACNH_MEM_HW_MEM2_NON_ARENA_MIN <= ACNH_MEM_HW_MEM2_PRE_ARENA_FLOOR,
    "Retail guest arena + MEM2 min non-arena reserve exceeds pre-arena MEM2 floor");
_Static_assert(
    ACNH_MEM_ARENA_FIXED_PREFIX_BYTES + ACNH_MEM_ARENA_VPOOL_BYTES + ACNH_MEM_ARENA_RETAIL_HEAP_MAX
        == ACNH_MEM_ARENA_RETAIL_GUEST_SIZE,
    "Retail arena geometry mismatch");
_Static_assert(
    ACNH_MEM_ARENA_FIXED_PREFIX_BYTES + ACNH_MEM_ARENA_VPOOL_BYTES + ACNH_MEM_ARENA_CEMU_HEAP_MAX
        == ACNH_MEM_ARENA_CEMU_GUEST_SIZE,
    "Cemu arena geometry mismatch");
_Static_assert(
    ACNH_MEM_ARENA_RETAIL_HEAP_MAX < ACNH_MEM_ARENA_RETAIL_THRESHOLD &&
        ACNH_MEM_ARENA_RETAIL_THRESHOLD <= ACNH_MEM_ARENA_CEMU_HEAP_MAX,
    "Retail threshold must sit strictly between retail and Cemu heap ceilings");
_Static_assert(
    (ACNH_MEM_RETAIL_CSYS + ACNH_MEM_RETAIL_CGFX + ACNH_MEM_RETAIL_CRES +
     ACNH_MEM_RETAIL_CSND + ACNH_MEM_RETAIL_CSCENE + ACNH_MEM_RETAIL_COTHERS)
        == ACNH_MEM_PARTITIONS_RETAIL_TOTAL,
    "Retail Top-6 partition sum must equal expected_retail_total (700.00 MiB)");
_Static_assert(
    ACNH_MEM_PARTITIONS_RETAIL_TOTAL == (ACNH_MEM_ARENA_RETAIL_HEAP_MAX - ACNH_MEM_ROOT_OVERHEAD_RETAIL),
    "Retail Top-6 sum must equal retail_heap_max - root_overhead");
_Static_assert(
    (ACNH_MEM_CEMU_CSYS + ACNH_MEM_CEMU_CGFX + ACNH_MEM_CEMU_CRES +
     ACNH_MEM_CEMU_CSND + ACNH_MEM_CEMU_CSCENE + ACNH_MEM_CEMU_COTHERS)
        == ACNH_MEM_PARTITIONS_CEMU_TOTAL,
    "Cemu Top-6 partition sum must equal 778.00 MiB");
_Static_assert(
    ACNH_MEM_PARTITIONS_CEMU_TOTAL == (ACNH_MEM_ARENA_CEMU_HEAP_MAX - ACNH_MEM_ROOT_OVERHEAD_CEMU),
    "Cemu Top-6 sum must equal cemu_heap_max - root_overhead");
_Static_assert(
    ((uint64_t)ACNH_MEM_PBC_CACHE_SLOTS * (uint64_t)ACNH_MEM_PBC_CACHE_SLOT_BYTES)
        == ACNH_MEM_PBC_CACHE_TOTAL_BYTES,
    "PBC cache size must equal slots * slot_bytes");
_Static_assert(
    (ACNH_MEM_PBC_CACHE_TOTAL_BYTES & 0xFFFULL) == 0ULL,
    "PBC cache reserve must be 4 KiB page-aligned");
_Static_assert(
    ACNH_MEM_MALLOC_ARENA_RETAIL - ACNH_MEM_PBC_CACHE_TOTAL_BYTES >= ACNH_MEM_MALLOC_USABLE_FLOOR,
    "Retail malloc_arena minus PBC cache must leave >= 512 KiB usable");
_Static_assert(
    ACNH_MEM_UI_HEAP_RETAIL -
        (ACNH_MEM_UI_LAYOUT_RETAIL + ACNH_MEM_UI_SWKB_RETAIL + ACNH_MEM_UI_SWKB_FORM_RETAIL +
         ACNH_MEM_UI_FONT_RETAIL + ACNH_MEM_UI_UISWKB_RETAIL + ACNH_MEM_UI_STATIC_RETAIL)
        >= ACNH_MEM_UI_STAGE_MIN_BYTES,
    "Retail UIHeap minus children must leave >= 14.50 MiB UIStageHeap");
_Static_assert(
    ACNH_MEM_UI_HEAP_CEMU -
        (ACNH_MEM_UI_LAYOUT_CEMU + ACNH_MEM_UI_SWKB_CEMU + ACNH_MEM_UI_SWKB_FORM_CEMU +
         ACNH_MEM_UI_FONT_CEMU + ACNH_MEM_UI_UISWKB_CEMU + ACNH_MEM_UI_STATIC_CEMU)
        >= ACNH_MEM_UI_STAGE_MIN_BYTES,
    "Cemu UIHeap minus children must leave >= 14.50 MiB UIStageHeap");
_Static_assert(
    ACNH_MEM_FOR_XLINK_ASSET_RETAIL < ACNH_MEM_RETAIL_CSND &&
        ACNH_MEM_FOR_XLINK_ASSET_CEMU < ACNH_MEM_CEMU_CSND,
    "ForXLinkAsset must fit strictly inside cSnd");
_Static_assert(
    (ACNH_MEM_RETAIL_CSND - ACNH_MEM_FOR_XLINK_ASSET_RETAIL) >= (4ULL << 20) &&
        (ACNH_MEM_CEMU_CSND - ACNH_MEM_FOR_XLINK_ASSET_CEMU) >= (4ULL << 20),
    "cSnd minus ForXLinkAsset must leave >= 4.00 MiB SoundResource headroom");
_Static_assert(
    ACNH_MEM_XLINK_OBJECTS_RETAIL < ACNH_MEM_GAME_XLINK_SYS_RETAIL &&
        ACNH_MEM_XLINK_OBJECTS_CEMU < ACNH_MEM_GAME_XLINK_SYS_CEMU,
    "XLink::Objects must fit inside Game::XLink::System");
_Static_assert(
    ACNH_MEM_RES_MGR_STATIC_RETAIL + ACNH_MEM_CHAR_ANIM_ARENA_BYTES < ACNH_MEM_RETAIL_CRES,
    "ResMgr_Static + CharactorAnimation arena must fit inside cRes");
_Static_assert(
    ACNH_MEM_STATIC_FIELD_HEAP_RETAIL + ACNH_MEM_NON_STATIC_FIELD_HEAP_RETAIL <= ACNH_MEM_FIELD_HEAP_RETAIL,
    "FieldHeap children must fit inside FieldHeap (retail)");
_Static_assert(
    ACNH_MEM_FOR_BGM_STATIC_RETAIL < ACNH_MEM_GAME_SOUND_SYS_RETAIL &&
        ACNH_MEM_FOR_BGM_STATIC_CEMU < ACNH_MEM_GAME_SOUND_SYS_CEMU,
    "ForBgmStatic must fit inside Game::Sound::System");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_JA) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_JA)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language ja: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_JA) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_JA) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language ja: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_EN_US) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_EN_US)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language en-US: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_EN_US) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_EN_US) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language en-US: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_EN_GB) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_EN_GB)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language en-GB: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_EN_GB) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_EN_GB) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language en-GB: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_RU) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_RU)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language ru: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_RU) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_RU) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language ru: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_KO) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_KO)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language ko: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_KO) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_KO) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language ko: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_ZH_HANS) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ZH_HANS)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language zh-Hans: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ZH_HANS) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_ZH_HANS) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language zh-Hans: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_ZH_HANT) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ZH_HANT)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language zh-Hant: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ZH_HANT) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_ZH_HANT) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language zh-Hant: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_ES) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ES)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language es: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ES) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_ES) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language es: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_ES_419) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ES_419)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language es-419: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_ES_419) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_ES_419) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language es-419: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_IT) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_IT)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language it: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_IT) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_IT) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language it: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_NL) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_NL)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language nl: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_NL) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_NL) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language nl: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_FR) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_FR)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language fr: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_FR) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_FR) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language fr: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_FR_CA) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_FR_CA)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language fr-CA: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_FR_CA) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_FR_CA) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language fr-CA: Retail MsgHeap headroom below 1280 KiB floor");
_Static_assert(
    (ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - ACNH_MEM_LANG_EXTRA_DE) +
        (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_DE)
        == ACNH_MEM_RES_PLUS_MSG_RETAIL_CONST,
    "Language de: ResUnitMgr + MsgHeap must be language-invariant");
_Static_assert(
    (ACNH_MEM_MSG_HEAP_BASE_RETAIL + ACNH_MEM_LANG_EXTRA_DE) >=
        (ACNH_MEM_MSG_TEXT_RES_BASE + ACNH_MEM_LANG_EXTRA_DE) +
        ACNH_MEM_MSG_VOICE_RETAIL + ACNH_MEM_MSG_VOICE_RES_RETAIL + ACNH_MEM_MSG_HEADROOM_MIN,
    "Language de: Retail MsgHeap headroom below 1280 KiB floor");

// ============================================================================
// Inline Language Budget Helpers (Generated from [[languages]])
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
#define ACNH_MEM_MAYBE_UNUSED __attribute__((unused))
#else
#define ACNH_MEM_MAYBE_UNUSED
#endif

static inline ACNH_MEM_MAYBE_UNUSED uint64_t acnh_lang_extra_bytes(const char *dlang) {
    if (!dlang) {
        return 0ULL;
    }
    if (strcmp(dlang, "fr") == 0 || strcmp(dlang, "fr-CA") == 0 || strcmp(dlang, "de") == 0) {
        return 1572864ULL;
    }
    if (strcmp(dlang, "es") == 0 || strcmp(dlang, "es-419") == 0 || strcmp(dlang, "it") == 0 || strcmp(dlang, "nl") == 0) {
        return 786432ULL;
    }
    return 0ULL;
}

static inline ACNH_MEM_MAYBE_UNUSED uint64_t acnh_res_unit_mgr_retail_bytes(const char *dlang) {
    return ACNH_MEM_RES_UNIT_MGR_BASE_RETAIL - acnh_lang_extra_bytes(dlang);
}

static inline ACNH_MEM_MAYBE_UNUSED uint64_t acnh_msg_heap_retail_bytes(const char *dlang) {
    return ACNH_MEM_MSG_HEAP_BASE_RETAIL + acnh_lang_extra_bytes(dlang);
}

static inline ACNH_MEM_MAYBE_UNUSED uint64_t acnh_msg_heap_cemu_bytes(const char *dlang) {
    return ACNH_MEM_MSG_HEAP_BASE_CEMU + acnh_lang_extra_bytes(dlang);
}

static inline ACNH_MEM_MAYBE_UNUSED uint64_t acnh_msg_heap_text_res_bytes(const char *dlang) {
    return ACNH_MEM_MSG_TEXT_RES_BASE + acnh_lang_extra_bytes(dlang);
}

#endif // ACNH_MEMORY_BUDGET_GEN_H
