#!/usr/bin/env python3
"""Create a genuine, integrity-verified ACNH v1.0.0 (REV_100) 4-5 Star populated island save.

Starts from a valid v1.0.0 base save (`build/seed_save`) and populates:
  - 10 resident villagers (`Animal[0..9]`) with verified v1.0.0 species/variants/personalities
  - 10 upgraded villager houses (`NpcHouseList[0..9]`, HouseLevel=2, HouseStatus=2, shape-matched styles)
  - Full 2-story Player Mansion (`PlayerHouseList[0]`, HouseLevel=8, PA04, 1600 storage)
  - Companion facility levels verified from v1.0.0 `getFacilityModelUniqueID` (`0x01103550`):
      * Nook's Cranny upgraded (`GSaveShop @ 0x40EDF0 = 3` -> `StrcMarketA02`, door -> `IdrMarket02`)
      * Able Sisters (`GSaveTailorShop @ 0x40EE1C = 2` -> `StrcTailorA00`, door -> `IdrTailor`)
      * Upgraded Museum (`GSaveMuseum @ 0x411B88 = 3` -> `StrcMuseumA01`, door -> `IdrMuseumEnt01`, 24/7!)
      * Built Campsite (`GSaveCampSite @ 0x4F65F0 = 2` -> `StrcCampsiteA00`)
      * Upgraded Resident Services (`BuildingType=20`, `OfficeConstruction1=0` -> `StrcOfficeA01`, 24/7!)
  - 21 total structures: 17 buildings + 2 Bridges (`bt=26`) + 2 Inclines (`bt=27`) on PBC-verified
    non-overlapping flat dry coordinates (`tx in [13..97], ty <= 82`)
  - 450-550+ placed outdoor v1.0.0 furniture items (1x1, 2x1, 3x3 fountains), fences, blooming flowers,
    and fruit/cedar/bamboo trees in `FieldItem` Layer 0 with exact `0xFFFD` extension cells
  - Progression & 5-star flags in `EventFlagLand` + optional Blathers/Isabelle intro flags in
    `Villager0/personal.dat` so Museum & Resident Services can be toured cleanly
  - Recomputed MurmurHash3 x86_32 checksums + AES-128-CTR re-encryption verified 100% via
    `tools/check_save_integrity.py`.
"""
import argparse
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from check_save_integrity import REGIONS, check, murmur, parameter  # noqa: E402

# ACNH v1.0.0 (MainSaveOffsets10) offsets inside decrypted main.dat (0xac0938 bytes)
GSAVE_LAND_START = 0x108
OFF_ANIMAL = GSAVE_LAND_START + 0x08          # 10 x 0x12AB0
VILLAGER_SIZE = 0x12AB0

OFF_EVENT_FLAG_LAND = GSAVE_LAND_START + 0x200FF4  # 1024 x i16
GSAVE_MAIN_FIELD = GSAVE_LAND_START + 0x2017F4
OFF_FIELD_ITEM_L0 = GSAVE_MAIN_FIELD + 0x00000     # 224 x 192 x 8 = 0x54000
OFF_FIELD_ITEM_L1 = OFF_FIELD_ITEM_L0 + 0x54000    # 0x54000
OFF_FIELD_FLAG_0 = OFF_FIELD_ITEM_L0 + 0xA8000     # 0x1500
OFF_LAND_MAKING = GSAVE_MAIN_FIELD + 0xAAA00       # 112 x 96 x 14 = 0x24C00
OFF_STRUCTURES = GSAVE_MAIN_FIELD + 0xCF600        # 46 x 0x14

OFF_PLAYER_HOUSE = GSAVE_LAND_START + 0x2DBAA0     # 8 x 0x26400
OFF_NPC_HOUSE = GSAVE_LAND_START + 0x40DAA0        # 10 x 0x1D4
NPC_HOUSE_SIZE = 0x1D4

# Companion facility level offsets (u32, verified from 0x01103550 getFacilityModelUniqueID)
OFF_SHOP_LEVEL = 0x40EDF0      # GSaveShop + 0x00 -> 3 = StrcMarketA02 (upgraded Nook's Cranny)
OFF_TAILOR_LEVEL = 0x40EE1C    # GSaveShop + 0x2C -> 2 = StrcTailorA00 (Able Sisters)
OFF_MUSEUM_LEVEL = 0x411B88    # GSaveMuseum + 0x00 -> 3 = StrcMuseumA01 (upgraded Museum; NEVER 4 in v1.0.0!)
OFF_CAMPSITE_LEVEL = 0x4F65F0  # GSaveCampSite + 0x00 -> 2 = StrcCampsiteA00 (built deck)

# personal.dat EventFlagPlayer offset (verified for v1.0.0)
OFF_PERSONAL_EVENT_FLAGS = 0xB0D8

GRID_W_HALF = 224   # 7 acres x 32 half-tiles
GRID_H_HALF = 192   # 6 acres x 32 half-tiles
GRID_W_FULL = 112   # 7 acres x 16 full-tiles
GRID_H_FULL = 96    # 6 acres x 16 full-tiles
ACRE_BORDER_HALF = 32  # Building coords = relHalf + 32

# Real grass bounds on the base seed save (verified from FldOut*_pbc; beaches start at tx<13, tx>97, ty>=83)
GRASS_X_MIN = 14
GRASS_X_MAX = 96
GRASS_Y_MIN = 16
GRASS_Y_MAX = 81

ITEM_NONE = 0xFFFE
ITEM_EXT = 0xFFFD

# 10 authentic ACNH v1.0.0 villagers (verified against NmlNpcParam.bcsv & StructureHouse*Param.bcsv):
# (species, variant, personality, wall, roof, door, name)
# Uses 3 cohesive neighborhood exterior themes across the 10 upgraded houses (saving ~10 MiB duplicate house models while keeping all 10 unique villagers & houses).
VILLAGERS = [
    (15, 9,  7, 0x0E, 0x13, 0x02, "Rocket"),   # gor09 Uchi
    (3,  7,  1, 0x0F, 0x14, 0x03, "Coach"),    # bul07 Jock
    (4,  0,  0, 0x10, 0x15, 0x10, "Bob"),      # cat00 Lazy
    (4,  19, 6, 0x0E, 0x13, 0x02, "Ankha"),    # cat19 Snooty
    (9,  0,  4, 0x0F, 0x14, 0x03, "Fauna"),    # der00 Normal
    (10, 0,  4, 0x10, 0x15, 0x10, "Goldie"),   # dog00 Normal
    (11, 16, 4, 0x0E, 0x13, 0x02, "Molly"),    # duk16 Normal
    (32, 17, 3, 0x0F, 0x14, 0x03, "Marshal"),  # squ17 Smug
    (34, 0,  2, 0x10, 0x15, 0x10, "Chief"),    # wol00 Cranky
    (29, 1,  5, 0x0E, 0x13, 0x02, "Dotty"),    # rbt01 Peppy
]

# Verified v1.0.0 1x1 outdoor furniture items (ItemParam.bcsv + ItemSize.bcsv == S_1_0x1_0 = 2x2 half-tiles)
# Realistic 5-star island palette (9 distinct 1x1 styles + 4 multi-tile + 3x3 fountain = 14 unique sets across ~194 placed furniture items)
FTR_1X1 = [
    3816,  # streetlamp
    1628,  # garden lantern
    3595,  # park clock
    1185,  # phone box
    1802,  # drink machine
    1829,  # cypress plant
    331,   # birdbath
    1626,  # iron garden chair
    1429,  # campfire
]

# Verified v1.0.0 multi-tile outdoor furniture: (item_id, width_half, height_half)
FTR_2X1 = [
    (3346, 4, 2),  # public bench
    (3617, 4, 2),  # stall
    (8419, 4, 2),  # garden wagon
    (971,  4, 2),  # snack machine
]
FTR_FOUNTAIN = (8031, 6, 6)  # 3x3 fountain

# Verified v1.0.0 fences (FgMainParam.bcsv, 1x1 = 2x2 half-tiles)
FENCES = [
    60346,  # FenceVerticalWood
    60160,  # FenceWallRenga (brick)
    60374,  # FenceLog
    60373,  # FenceHorizontalWood
    60351,  # FenceBamboo
]

# Verified v1.0.0 blooming flowers (FgMainParam.bcsv, 1x1 = 2x2 half-tiles)
FLOWERS = [
    60017, 60020, 60043, 60152, 60154,  # Cosmos
    60223, 60226, 60229, 60232, 60235, 60238,  # Tulips
    60244, 60247, 60250, 60256, 60259,  # Pansies
    60262,  # White Rose
    60378, 60388, 60392, 60394, 60395, 60397,  # Hyacinths
    60380, 60425, 60429, 60430, 60431,  # Mums
    60379, 60435, 60441, 60443, 60445,  # Windflowers
]

# Verified v1.0.0 mature trees (FgMainParam.bcsv, 1x1 = 2x2 half-tiles)
TREES = [
    60000,  # Oak
    60009,  # Cedar
    60001,  # Apple
    60002,  # Orange
    60104,  # Pear
    60105,  # Cherry
    60106,  # Peach
    60022,  # Bamboo
]

WEED_IDS = {60543, 60544, 60545, 60546, 60547, 60548, 60549}


def decrypt_file(dat_path: Path, hdr_path: Path) -> tuple[bytearray, bytes, bytes]:
    hdr = hdr_path.read_bytes()
    tbl = struct.unpack_from("<128I", hdr, 0x100)
    key = parameter(tbl, 0)
    iv = parameter(tbl, 2)
    proc = subprocess.run(
        ["openssl", "enc", "-d", "-aes-128-ctr", "-K", key.hex(), "-iv", iv.hex()],
        input=dat_path.read_bytes(),
        capture_output=True,
        check=True,
    )
    return bytearray(proc.stdout), key, iv


def encrypt_bytes(data: bytes, key: bytes, iv: bytes) -> bytes:
    proc = subprocess.run(
        ["openssl", "enc", "-e", "-aes-128-ctr", "-K", key.hex(), "-iv", iv.hex()],
        input=data,
        capture_output=True,
        check=True,
    )
    return proc.stdout


def rehash_and_write(dat_path: Path, data: bytearray, key: bytes, iv: bytes) -> None:
    expected_sz, regions = REGIONS[dat_path.name]
    assert len(data) == expected_sz, f"Unexpected {dat_path.name} size {len(data):#x}"
    for offset, length in regions:
        h = murmur(memoryview(data)[offset + 4 : offset + 4 + length])
        struct.pack_into("<I", data, offset, h)
    dat_path.write_bytes(encrypt_bytes(bytes(data), key, iv))


def get_terrain(data: bytearray, tx: int, ty: int) -> tuple[int, int]:
    """Return (UnitModel, Elevation) at full tile (tx, ty) in 112x96 LandMakingMap."""
    idx = tx * GRID_H_FULL + ty
    um, _, _, _, _, _, elev = struct.unpack_from("<7H", data, OFF_LAND_MAKING + idx * 14)
    return um, elev


def is_flat_dry_grass(data: bytearray, tx: int, ty: int, allow_elev: tuple[int, ...] = (0,)) -> bool:
    if not (GRASS_X_MIN <= tx <= GRASS_X_MAX and GRASS_Y_MIN <= ty <= GRASS_Y_MAX):
        return False
    um, elev = get_terrain(data, tx, ty)
    return um == 0 and elev in allow_elev


def field_idx(rx: int, ry: int) -> int:
    return rx * GRID_H_HALF + ry


def get_item_id(data: bytearray, rx: int, ry: int) -> int:
    return struct.unpack_from("<H", data, OFF_FIELD_ITEM_L0 + field_idx(rx, ry) * 8)[0]


def clear_half_tile(data: bytearray, rx: int, ry: int) -> None:
    if 0 <= rx < GRID_W_HALF and 0 <= ry < GRID_H_HALF:
        idx = field_idx(rx, ry)
        struct.pack_into("<Q", data, OFF_FIELD_ITEM_L0 + idx * 8, ITEM_NONE)
        # Also clear buried bit in FieldItemFlag0
        byte_off = OFF_FIELD_FLAG_0 + (idx >> 3)
        data[byte_off] &= ~(1 << (idx & 7))


def clear_half_rect(data: bytearray, rx0: int, ry0: int, rx1: int, ry1: int) -> None:
    for rx in range(max(0, rx0), min(GRID_W_HALF, rx1)):
        for ry in range(max(0, ry0), min(GRID_H_HALF, ry1)):
            clear_half_tile(data, rx, ry)


def clear_full_rect(data: bytearray, tx0: int, ty0: int, tx1: int, ty1: int) -> None:
    clear_half_rect(data, tx0 * 2, ty0 * 2, tx1 * 2, ty1 * 2)


def place_item(
    data: bytearray,
    reserved_full: set[tuple[int, int]],
    tx: int,
    ty: int,
    item_id: int,
    w_half: int = 2,
    h_half: int = 2,
    rot: int = 0,
    allow_elev: tuple[int, ...] = (0,),
) -> bool:
    """Place an item at full tile (tx, ty) with exact w_half x h_half extension cells."""
    w_full = (w_half + 1) // 2
    h_full = (h_half + 1) // 2
    rx0, ry0 = tx * 2, ty * 2
    if rx0 < 2 or ry0 < 2 or rx0 + w_half > GRID_W_HALF - 2 or ry0 + h_half > GRID_H_HALF - 2:
        return False
    # All tiles of a multi-tile item must share the same elevation and be flat dry grass
    base_elev = None
    for dx in range(w_full):
        for dy in range(h_full):
            if (tx + dx, ty + dy) in reserved_full:
                return False
            if not is_flat_dry_grass(data, tx + dx, ty + dy, allow_elev=allow_elev):
                return False
            _, el = get_terrain(data, tx + dx, ty + dy)
            if base_elev is None:
                base_elev = el
            elif el != base_elev:
                return False
    for dx in range(w_half):
        for dy in range(h_half):
            if get_item_id(data, rx0 + dx, ry0 + dy) != ITEM_NONE:
                return False
    # Write root at (rx0, ry0)
    struct.pack_into("<HBBI", data, OFF_FIELD_ITEM_L0 + field_idx(rx0, ry0) * 8, item_id, rot & 3, 0, 0)
    # Write exact 0xFFFD extension cells
    for dx in range(w_half):
        for dy in range(h_half):
            if dx == 0 and dy == 0:
                continue
            struct.pack_into(
                "<HBBHBB",
                data,
                OFF_FIELD_ITEM_L0 + field_idx(rx0 + dx, ry0 + dy) * 8,
                ITEM_EXT,
                0,
                0,
                item_id,
                dx,
                dy,
            )
    for dx in range(w_full):
        for dy in range(h_full):
            reserved_full.add((tx + dx, ty + dy))
    return True


def write_building(
    data: bytearray,
    slot: int,
    btype: int,
    hx: int,
    hy: int,
    angle: int = 0,
    bit: int = 0,
    typ: int = 0,
    targ: int = 0,
    uid: int = 0,
) -> None:
    off = OFF_STRUCTURES + slot * 0x14
    struct.pack_into("<HHHBbHBHI", data, off, btype, hx, hy, angle, bit, typ, targ, uid, 0)


def create_5star_save(base_dir: Path, out_dir: Path) -> dict:
    if out_dir.exists():
        shutil.rmtree(out_dir)
    shutil.copytree(base_dir, out_dir)

    data, key, iv = decrypt_file(base_dir / "main.dat", base_dir / "mainHeader.dat")

    # 1. Populate all 10 Villagers (Animal[0..9]) by cloning valid Animal[0..1] templates
    tmpl_v0 = bytes(data[OFF_ANIMAL : OFF_ANIMAL + VILLAGER_SIZE])
    tmpl_v1 = bytes(data[OFF_ANIMAL + VILLAGER_SIZE : OFF_ANIMAL + 2 * VILLAGER_SIZE])
    for idx, (sp, var, pers, _wall, _roof, _door, _name) in enumerate(VILLAGERS):
        v_off = OFF_ANIMAL + idx * VILLAGER_SIZE
        if idx >= 2:
            data[v_off : v_off + VILLAGER_SIZE] = tmpl_v0 if (idx % 2 == 0) else tmpl_v1
        data[v_off + 0] = sp
        data[v_off + 1] = var
        data[v_off + 2] = pers
        data[v_off + 0x11EFA] = 0  # MoveType = 0 (settled)

    # 2. Upgrade all 10 Villager Houses (NpcHouseList[0..9]) to full houses (HouseLevel=2, HouseStatus=2)
    tmpl_nh = bytes(data[OFF_NPC_HOUSE : OFF_NPC_HOUSE + NPC_HOUSE_SIZE])
    for idx, (_sp, _var, _pers, wall, roof, door, _name) in enumerate(VILLAGERS):
        h_off = OFF_NPC_HOUSE + idx * NPC_HOUSE_SIZE
        if idx >= 2:
            data[h_off : h_off + NPC_HOUSE_SIZE] = tmpl_nh
        struct.pack_into(
            "<IIHHHHHH",
            data,
            h_off,
            2,     # HouseLevel = 2 (full villager house)
            2,     # HouseStatus = 2 (built & occupied)
            wall,
            roof,
            door,
            wall,
            roof,
            door,
        )
        struct.pack_into("<bb", data, h_off + 0x1C4, idx, -1)  # NPC1 = idx, NPC2 = -1
        struct.pack_into("<b", data, h_off + 0x1D0, 0)         # BuildPlayer = 0

    # 3. Upgrade Player House (PlayerHouseList[0]) to HouseLevel=8 (full PA04 2-story mansion + basement)
    struct.pack_into(
        "<IHHHHHH",
        data,
        OFF_PLAYER_HOUSE,
        8,     # HouseLevel = 8 (PA04 mansion, 1600 storage, matches Wall/Roof/Door 0/0/0!)
        0x00,  # HouseWallPA04StandardA
        0x00,  # HouseRoofPA04StandardA
        0x00,  # HouseDoorStandardAR
        0x00,
        0x00,
        0x00,
    )

    # 4. Set Companion Facility Levels (CRITICAL: fresh seed save has 1=*Reserve with NO doors!)
    struct.pack_into("<I", data, OFF_SHOP_LEVEL, 3)      # StrcMarketA02 (upgraded Nook's Cranny)
    struct.pack_into("<I", data, OFF_TAILOR_LEVEL, 2)    # StrcTailorA00 (Able Sisters)
    struct.pack_into("<I", data, OFF_MUSEUM_LEVEL, 3)    # StrcMuseumA01 (upgraded Museum; NEVER 4 in v1.0.0!)
    struct.pack_into("<I", data, OFF_CAMPSITE_LEVEL, 2)  # StrcCampsiteA00 (built deck)

    # 5. Place all 21 Structures using exact RomFS PBC half-tile extents (dx0, dx1, dy0, dy1) from (hx, hy)
    #    (slot, bt, hx, hy, angle, typ, dx0, dx1, dy0, dy1, label, check_dry)
    structures = [
        (0,  22, 160, 209, 0, 0,  -12, +12, -10, +4, "Airport",              False),
        (1,  20, 143, 157, 0, 0,  -11, +13, -7, +13, "ResidentServices",     True),  # Plaza [132..156) x [150..170)
        (2,  1,  162, 180, 0, 0,  -5,  +5,  -6,  +2, "PlayerHouse1",         True),  # spawn world (810, 905)
        (3,  19, 142, 182, 0, 0,  -7,  +7,  -8,  +0, "NooksCranny",          True),  # door world (710, 890)
        (4,  24, 120, 182, 0, 0,  -5,  +5,  -8,  +0, "AbleSisters",          True),  # door world (600, 890)
        (5,  21, 116, 156, 0, 0,  -7,  +13, -8,  +0, "Museum",               True),  # door world (580, 760), 24/7!
        (6,  25, 98,  156, 0, 0,  -4,  +4,  -8,  +0, "Campsite",             True),
        # 10 Upgraded Villager Houses (bt=9..18)
        (7,  9,  176, 150, 0, 0,  -4,  +4,  -6,  +2, "Villager1_Rocket",     True),
        (8,  10, 190, 150, 0, 0,  -4,  +4,  -6,  +2, "Villager2_Coach",      True),
        (9,  11, 176, 166, 0, 0,  -4,  +4,  -6,  +2, "Villager3_Bob",        True),
        (10, 12, 190, 166, 0, 0,  -4,  +4,  -6,  +2, "Villager4_Ankha",      True),
        (11, 13, 176, 182, 0, 0,  -4,  +4,  -6,  +2, "Villager5_Fauna",      True),
        (12, 14, 190, 182, 0, 0,  -4,  +4,  -6,  +2, "Villager6_Goldie",     True),
        (13, 15, 102, 174, 0, 0,  -4,  +4,  -6,  +2, "Villager7_Molly",      True),
        (14, 16, 102, 190, 0, 0,  -4,  +4,  -6,  +2, "Villager8_Marshal",    True),
        (15, 17, 118, 192, 0, 0,  -4,  +4,  -6,  +2, "Villager9_Chief",      True),
        (16, 18, 134, 192, 0, 0,  -4,  +4,  -6,  +2, "Villager10_Dotty",     True),
        # 2 Verified Bridges (bt=26) + 2 Verified Inclines (bt=27)
        (17, 26, 89,  168, 0, 0,  -6,  +6,  -4,  +4, "Bridge1_WestStone03",  False),  # world (445, 840)
        (18, 26, 202, 158, 0, 38, -8,  +8,  -4,  +4, "Bridge2_EastBricks04", False),  # world (1010, 790)
        (19, 27, 142, 98,  1, 0,  -3,  +3,  -6,  +6, "Incline1_NorthStone",  False),  # world (710, 490)
        (20, 27, 210, 102, 1, 4,  -3,  +3,  -6,  +6, "Incline2_EastBrick",   False),  # world (1050, 510)
    ]

    for s in range(46):
        write_building(data, s, 0, 0, 0)

    reserved_full: set[tuple[int, int]] = set()
    for slot, bt, hx, hy, ang, typ, dx0, dx1, dy0, dy1, label, check_dry in structures:
        write_building(data, slot, bt, hx, hy, angle=ang, bit=0, typ=typ, targ=0, uid=0)
        # Convert absHalf [hx+dx0, hx+dx1) x [hy+dy0, hy+dy1) to relHalf = absHalf - 32
        rx0 = (hx + dx0) - ACRE_BORDER_HALF
        rx1 = (hx + dx1) - ACRE_BORDER_HALF
        ry0 = (hy + dy0) - ACRE_BORDER_HALF
        ry1 = (hy + dy1) - ACRE_BORDER_HALF
        tx0 = rx0 // 2
        tx1 = (rx1 + 1) // 2
        ty0 = ry0 // 2
        ty1 = (ry1 + 1) // 2
        if check_dry:
            for tx in range(tx0, tx1):
                for ty in range(ty0, ty1):
                    if not is_flat_dry_grass(data, tx, ty):
                        um, elev = get_terrain(data, tx, ty)
                        raise RuntimeError(
                            f"Structure {label} overlaps non-flat/wet/beach tile ({tx},{ty}) um={um} elev={elev}"
                        )
        # Clear FieldItems & reserve footprint + 1-tile perimeter + 2-tile front walkway south
        clear_full_rect(data, tx0 - 1, ty0 - 1, tx1 + 1, ty1 + 2)
        for tx in range(tx0 - 1, tx1 + 1):
            for ty in range(ty0 - 1, ty1 + 2):
                reserved_full.add((tx, ty))

    # Reserve wide pedestrian avenues for bot & 10 villagers (including Museum & Bridge approaches!)
    # Horizontal: ty=69..70 (Plaza/Museum front), ty=75..76 (Nook/Able/Player front), ty=81 (south walk)
    # West Bridge #1 approach: ty=67..68, tx=20..36; East Bridge #2 approach: ty=62..63, tx=78..95
    # Vertical: tx=42..43 (Museum), tx=49..50, tx=63..65 (Player/Plaza/Airport), tx=69..70, tx=76..77
    for tx in range(31, 83):
        for ty in (69, 70, 75, 76):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)
    for tx in range(20, 38):
        for ty in (67, 68):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)
    for tx in range(78, 95):
        for ty in (62, 63):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)
    for ty in range(54, 83):
        for tx in (42, 43, 49, 50, 64, 65, 69, 70, 76, 77):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)
    # Extra Museum entrance apron (full tx=40..45, ty=61..65 -> world X=560..610, Z=770..810)
    for tx in range(40, 46):
        for ty in range(61, 66):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)
    # Extra PlayerHouse1 front porch & garden apron (tx=60..69, ty=74..78) so doorway & bot start stay clear
    for tx in range(60, 70):
        for ty in range(74, 79):
            reserved_full.add((tx, ty))
            clear_full_rect(data, tx, ty, tx + 1, ty + 1)

    # Clear weeds across the manicured island (including west/east banks)
    weeds_cleared = 0
    for tx in range(GRASS_X_MIN, GRASS_X_MAX + 1):
        for ty in range(44, GRASS_Y_MAX + 1):
            iid = get_item_id(data, tx * 2, ty * 2)
            if iid in WEED_IDS:
                clear_full_rect(data, tx, ty, tx + 1, ty + 1)
                weeds_cleared += 1

    # 6. Place 450-550+ authentic 5-Star Outdoor Decor items across central town + banks + north cliffs
    counts = {"fountain": 0, "ftr_2x1": 0, "ftr_1x1": 0, "fence": 0, "flower": 0, "tree": 0}

    # 6a. Grand 3x3 Fountains in open park squares (central north, west park, east riverside)
    fountain_spots = [(54, 52), (46, 52), (65, 52), (17, 60), (92, 68), (58, 77)]
    for fx, fy in fountain_spots:
        if counts["fountain"] >= 3:
            break
        if place_item(data, reserved_full, fx, fy, FTR_FOUNTAIN[0], FTR_FOUNTAIN[1], FTR_FOUNTAIN[2]):
            counts["fountain"] += 1

    # 6b. Multi-tile (2x1) benches, stalls, garden wagons, snack machines along parks & plazas
    multi_spots = [
        (51, 55), (54, 55), (57, 55), (60, 55),
        (36, 55), (39, 55), (45, 55),
        (35, 65), (38, 65), (46, 66), (46, 68),
        (52, 77), (56, 77), (60, 77), (66, 77),
        (71, 61), (74, 61), (78, 61),
        (71, 71), (74, 71), (78, 71),
        (71, 79), (74, 79), (78, 79),
        (16, 56), (19, 56), (16, 65), (19, 65), (16, 72), (19, 72),
        (91, 56), (94, 56), (91, 66), (94, 66), (91, 74), (94, 74),
    ]
    for i, (mx, my) in enumerate(multi_spots):
        iid, wh, hh = FTR_2X1[i % len(FTR_2X1)]
        if place_item(data, reserved_full, mx, my, iid, wh, hh, rot=0):
            counts["ftr_2x1"] += 1

    # 6c. Fences lining town borders, shopping strips, riverbanks, and parks (~120+ segments)
    fence_lines = [
        [(x, 53, 60346) for x in range(32, 82)],
        [(x, 66, 60160) for x in range(32, 49)],
        [(x, 71, 60374) for x in range(32, 49)],
        [(x, 81, 60373) for x in range(32, 82)],
        [(68, y, 60351) for y in range(54, 81)],
        [(75, y, 60346) for y in range(54, 81)],
        [(22, y, 60374) for y in range(54, 80)],
        [(90, y, 60160) for y in range(54, 80)],
    ]
    for line in fence_lines:
        for fx, fy, fid in line:
            if place_item(data, reserved_full, fx, fy, fid, 2, 2, rot=0):
                counts["fence"] += 1

    # 6d. Rich 1x1 Outdoor Furniture (streetlamps, lanterns, clocks, chairs, phone boxes, plants, etc.)
    ftr_idx = 0
    for tx in range(GRASS_X_MIN + 1, GRASS_X_MAX):
        for ty in range(44, GRASS_Y_MAX + 1):
            in_town = (31 <= tx <= 83 and 52 <= ty <= 81)
            is_lamp = in_town and (ty in (54, 65, 68, 71, 74, 78, 80) and (tx % 3 == 0))
            is_town_decor = in_town and (((tx * 5 + ty * 7) % 3) == 0)
            is_bank_decor = (not in_town) and (ty >= 52) and (((tx * 7 + ty * 11) % 7) == 0)
            if not (is_lamp or is_town_decor or is_bank_decor):
                continue
            if counts["ftr_1x1"] >= 165:
                break
            iid = 3816 if (is_lamp and tx % 6 == 0) else FTR_1X1[ftr_idx % len(FTR_1X1)]
            if place_item(data, reserved_full, tx, ty, iid, 2, 2, rot=(ftr_idx % 4)):
                counts["ftr_1x1"] += 1
                ftr_idx += 1

    # 6e. Fruit, Oak, Cedar & Bamboo Trees framing town parks, banks & north plateaus (spaced >= 3 tiles)
    tree_idx = 0
    for tx in range(GRASS_X_MIN + 1, GRASS_X_MAX, 3):
        for ty in range(20, GRASS_Y_MAX, 3):
            if (tx + ty) % 2 != 0:
                continue
            if counts["tree"] >= 75:
                break
            iid = TREES[tree_idx % len(TREES)]
            if place_item(data, reserved_full, tx, ty, iid, 2, 2, rot=0, allow_elev=(0, 1, 2)):
                counts["tree"] += 1
                tree_idx += 1

    # 6f. Lush blooming flower beds across town lawns, west/east gardens & cliff parks (~200 flowers)
    flw_idx = 0
    for tx in range(GRASS_X_MIN + 1, GRASS_X_MAX):
        for ty in range(36, GRASS_Y_MAX + 1):
            in_town = (31 <= tx <= 83 and 52 <= ty <= 81)
            if in_town:
                if ((tx + ty) % 2) != 0:
                    continue
            else:
                if ((tx * 3 + ty * 5) % 5) != 0:
                    continue
            if counts["flower"] >= 210:
                break
            iid = FLOWERS[flw_idx % len(FLOWERS)]
            if place_item(data, reserved_full, tx, ty, iid, 2, 2, rot=0, allow_elev=(0, 1)):
                counts["flower"] += 1
                flw_idx += 1

    # 7. Set EventFlagLand progression & 5-star flags (all verified against v1.0.0 EventFlagsLandParam.bcsv)
    def set_flag(flag_id: int, val: int) -> None:
        struct.pack_into("<h", data, OFF_EVENT_FLAG_LAND + flag_id * 2, val)

    flags_to_set = {
        # Clear leftover Day-1 & active-construction flags cleanly
        0x000: 0,    # TodayCreateVillage = 0
        0x011: 0,    # TodayStartTown1P = 0
        0x018: 0,    # MarketOpen1stDay1 = 0
        0x021: 0,    # MuseumConstruction1 = 0
        0x023: 0,    # Museum2BuiltToday = 0
        0x028: 0,    # MarketOpen1stDay2 = 0
        0x02F: 0,    # MarketConstruction1 = 0
        0x030: 0,    # MarketConstruction2 = 0
        0x03C: 0,    # BuiltTownOfficeToday = 0
        0x04B: 0,    # TailorConstruction1 = 0
        0x072: 0,    # DonationAmountForMuseum = 0
        0x073: 0,    # OfficeConstruction1 = 0
        0x079: 0,    # RctInTent = 0
        0x07B: 0,    # MuseumTentBuiltToday = 0
        0x07C: 0,    # TailorBuiltToday = 0
        0x0DA: 0,    # SetPrologueBonfire = 0
        0x0DE: 0,    # TkkFirstLiveReserved = 0
        0x0E6: 0,    # CampFirstCamperVisit = 0
        0x0F3: 0,    # CampSiteBuiltToday = 0
        0x10B: 0,    # MuseumConstructionToday = 0
        0x11B: 0,    # Tutorial1PTentLightON = 0
        # Full 5-star progression flags
        0x002: 1,    # TkkFirstLive
        0x003: 1,    # FinishiPC1Prologue
        0x005: 1,    # EnableMarketBuild
        0x00B: 1,    # DoneMuseumConstruction
        0x00C: 1,    # Prologue4BuiltPlayer
        0x00D: 1,    # Plorogue4BuiltMuseum
        0x00E: 1,    # Prologue4BuiltShop
        0x00F: 1,    # Prologue4BuiltNpcAN
        0x010: 1,    # Prologue4BuiltNpcHA
        0x012: 1,    # ShopItemSet
        0x017: 1,    # MarketRemodelingFlag1
        0x020: 1,    # MuseumGrowupEnable1
        0x022: 1,    # Museum2Built
        0x027: 1,    # MarketRemodelingFlag2
        0x02D: 1,    # MarketBuilt
        0x035: 8,    # CountNnpcHouseSpaceSet
        0x03A: 1,    # EnableBuildTownOffice
        0x03B: 1,    # BuiltTownOffice
        0x041: 1,    # IsNpcIncreased
        0x042: 1,    # MuseumBuilt
        0x043: 1,    # TailorBuilt
        0x04E: 1,    # EnableHghStayField
        0x04F: 1,    # EnableTailorBuild
        0x055: 1,    # RcoEnableBuyHousingKit
        0x062: 1,    # AllowNpcInterestActivity
        0x068: 1,    # RcoBuildCampsiteComplete
        0x06C: 1,    # RcoMeetFirstVisitorComplete
        0x06E: 1,    # RcoBuildFirstVisitorsHousingKitComplete
        0x0A0: 1,    # ImmQ_A_Complete
        0x0A1: 1,    # ImmQ_B_Complete
        0x0A2: 1,    # ImmQ_C_Complete
        0x0A8: 1,    # RcmImmQuestComplete
        0x0B1: 1,    # CampSiteBuilt
        0x0B7: 1,    # CampQuestClear
        0x0C1: 1,    # IslandDevQuestComplete
        0x0C2: 30,   # CountTailorAfterBuild
        0x0C3: 30,   # CountMuseumAfterBuild
        0x0C4: 30,   # CountMarket1AfterBuild
        0x0C5: 30,   # CountMarket2AfterBuild
        0x0C6: 30,   # CountOfficeAfterBuild
        0x0C9: 1,    # IslandEvaluationUnlock
        0x0CA: 1,    # IslandEvaluationClearTkkLive
        0x0CC: 1,    # BridgeBuilt
        0x0CD: 1,    # SlopeBuilt
        0x0E0: 1,    # AllowNpcGroupActivity
        0x0E5: 1,    # FlwLilyFirstGrow
        0x0F4: 30,   # CountCampSiteAfterBuild
        0x0FC: 1,    # TownNewsHeardEventStarted
        0x0FD: 750,  # SzaIslandEvaluationBeforeLife (5-star >= 665)
        0x0FE: 550,  # SzaIslandEvaluationBeforeNatural (5-star >= 450)
        0x100: 10,   # SzaIslandEvaluationBeforeDevelopment
        0x109: 1,    # Market2Built
        0x114: 1,    # PAnnounceToday = 1
        0x115: 1,    # AirportOpen = 1
    }
    for fid, val in flags_to_set.items():
        set_flag(fid, val)

    # 8. Recompute main.dat MurmurHash3 x86_32 checksums & re-encrypt
    rehash_and_write(out_dir / "main.dat", data, key, iv)

    # 9. Update Villager0/personal.dat intro flags so Museum & Resident Services skip first-visit cutscenes
    p_dat = out_dir / "Villager0/personal.dat"
    p_hdr = out_dir / "Villager0/personalHeader.dat"
    if p_dat.is_file() and p_hdr.is_file():
        pdata, pkey, piv = decrypt_file(p_dat, p_hdr)
        for pfid in (0x080, 0x08B, 0x09F, 0x0A0, 0x0A1, 0x0A3, 0x261, 0x281, 0x340):
            struct.pack_into("<h", pdata, OFF_PERSONAL_EVENT_FLAGS + pfid * 2, 1)
        rehash_and_write(p_dat, pdata, pkey, piv)

    # 10. Verify 100% integrity across ALL .dat files using read-only check_save_integrity.py
    report = check(out_dir)
    if not report["ok"]:
        raise RuntimeError(f"Save integrity verification FAILED: {report}")

    return {
        "out_dir": str(out_dir),
        "villagers": len(VILLAGERS),
        "structures": len(structures),
        "weeds_cleared": weeds_cleared,
        "placed": counts,
        "placed_total": sum(counts.values()),
        "integrity_ok": report["ok"],
    }


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base", type=Path, default=ROOT / "build/seed_save")
    ap.add_argument("--out", type=Path, default=ROOT / "build/diagnostics/save_5star")
    args = ap.parse_args()
    summary = create_5star_save(args.base, args.out)
    print(f"[create_5star_save] OK -> {summary['out_dir']}")
    print(f"  Villagers  : {summary['villagers']} (all upgraded houses)")
    print(f"  Structures : {summary['structures']} (17 buildings + 2 Bridges + 2 Inclines; companion facility levels set)")
    print(f"  Placed     : {summary['placed_total']} outdoor items {summary['placed']} (weeds cleared: {summary['weeds_cleared']})")
    print(f"  Integrity  : {summary['integrity_ok']}")


if __name__ == "__main__":
    main()
