#!/usr/bin/env python3
"""Build prebuilt Wii U RomFS index (WRFX v1) matching runtime/services/fs_wiiu.c byte-for-byte.

Eliminates 66,792-file recursive FSA directory scanning on Wii U / Cemu startup (~0.02s load).
"""
import argparse
import os
import struct
import time
from pathlib import Path

ROMFS_EMPTY = 0xFFFFFFFF
ROMFS_DATA_START = 0x200
ROM_ENC_RAW = 0
ROM_ENC_WLZ4 = 3
ROM_ENC_WLZ4_ZS = 4
ROM_ENC_WLZ4_SZS = 5


def zstd_raw_framed_size(n: int) -> int:
    if n == 0:
        return 12
    blocks = (n + 131071) // 131072
    return 9 + blocks * 3 + n


def yaz0_raw_framed_size(n: int) -> int:
    return 16 + ((n + 7) // 8) + n


def romfs_name_hash(parent: int, name_bytes: bytes) -> int:
    h = (parent ^ 123456789) & 0xFFFFFFFF
    for b in name_bytes:
        h = (((h >> 5) | ((h << 27) & 0xFFFFFFFF)) ^ b) & 0xFFFFFFFF
    return h


def romfs_bucket_count(n: int) -> int:
    if n < 3:
        return 3
    if n < 19:
        return n | 1
    c = n | 1
    while any(c % p == 0 for p in (2, 3, 5, 7, 11, 13, 17)):
        c += 1
    return c


class DirNode:
    __slots__ = ('name', 'parent', 'dirs', 'files', 'off')
    def __init__(self, name: str, parent):
        self.name = name
        self.parent = parent
        self.dirs = []
        self.files = []
        self.off = 0


class FileNode:
    __slots__ = ('name', 'rel', 'parent', 'size', 'enc', 'off', 'data_off')
    def __init__(self, name: str, rel: str, parent, size: int, enc: int):
        self.name = name
        self.rel = rel
        self.parent = parent
        self.size = size
        self.enc = enc
        self.off = 0
        self.data_off = 0


def probe_file(full_path: str, name: str, st_size: int) -> tuple[int, int]:
    if st_size >= 8:
        with open(full_path, 'rb') as f:
            hdr = f.read(8)
        if hdr[:4] == b'WLZ4':
            orig = struct.unpack_from('>I', hdr, 4)[0]
            if name.endswith('.zs'):
                return zstd_raw_framed_size(orig), ROM_ENC_WLZ4_ZS
            if name.endswith('.szs'):
                return yaz0_raw_framed_size(orig), ROM_ENC_WLZ4_SZS
            return orig, ROM_ENC_WLZ4
    return st_size, ROM_ENC_RAW


def scan_dir(path: str, rel: str, name: str, parent) -> DirNode:
    node = DirNode(name, parent)
    with os.scandir(path) as it:
        entries = [e for e in it if e.name not in ('.', '..') and not e.name.startswith('._') and e.name != '.DS_Store']
    entries.sort(key=lambda e: e.name)
    for e in entries:
        subrel = f'{rel}/{e.name}' if rel else e.name
        if e.is_dir(follow_symlinks=False):
            node.dirs.append(scan_dir(e.path, subrel, e.name, node))
        elif e.is_file(follow_symlinks=True):
            st = e.stat()
            sz, enc = probe_file(e.path, e.name, st.st_size)
            node.files.append(FileNode(e.name, subrel, node, sz, enc))
    return node


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--romfs', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--pack-dir', type=Path, default=None,
                    help='If set, emit WRFX v2 + packed romfs_<N>.pak containers (<=1.6 GiB each) to stay well below Wii U 65535-entry FST limit')
    ap.add_argument('--max-pak-mb', type=int, default=1600,
                    help='Max size per romfs_<N>.pak container in MiB (must stay < 2047 MiB for 32-bit fseek on Wii U)')
    args = ap.parse_args()

    t0 = time.time()
    root = scan_dir(str(args.romfs), '', '', None)

    dirs = [root]
    files = []
    def flatten(d: DirNode):
        for sub in d.dirs:
            dirs.append(sub)
        for f in d.files:
            files.append(f)
        for sub in d.dirs:
            flatten(sub)
    flatten(root)

    dsize = 0
    for d in dirs:
        d.off = dsize
        nl = len(d.name.encode('utf-8'))
        dsize += 0x18 + ((nl + 3) & ~3)

    fsize = 0
    for f in files:
        f.off = fsize
        nl = len(f.name.encode('utf-8'))
        fsize += 0x20 + ((nl + 3) & ~3)

    data = 0
    for f in files:
        data = (data + 15) & ~15
        f.data_off = data
        data += f.size

    nbd = romfs_bucket_count(len(dirs))
    nbf = romfs_bucket_count(len(files))
    dbuck = [ROMFS_EMPTY] * nbd
    fbuck = [ROMFS_EMPTY] * nbf
    dtab = bytearray(max(dsize, 4))
    ftab = bytearray(max(fsize, 4))

    for d in dirs:
        nb = d.name.encode('utf-8')
        parent = d.parent.off if d.parent else 0
        sib = ROMFS_EMPTY
        if d.parent:
            idx = d.parent.dirs.index(d)
            if idx + 1 < len(d.parent.dirs):
                sib = d.parent.dirs[idx + 1].off
        h = romfs_name_hash(parent, nb) % nbd
        prev_h = dbuck[h]
        child_dir = d.dirs[0].off if d.dirs else ROMFS_EMPTY
        child_file = d.files[0].off if d.files else ROMFS_EMPTY
        struct.pack_into('<6I', dtab, d.off, parent, sib, child_dir, child_file, prev_h, len(nb))
        dtab[d.off + 0x18 : d.off + 0x18 + len(nb)] = nb
        dbuck[h] = d.off

    wlz4_cnt = 0
    for f in files:
        nb = f.name.encode('utf-8')
        sib = ROMFS_EMPTY
        # Fast O(1) sibling lookup via per-dir list order
        if f.enc != ROM_ENC_RAW:
            wlz4_cnt += 1
    # Assign siblings in O(N)
    for d in dirs:
        for i, f in enumerate(d.files):
            nb = f.name.encode('utf-8')
            sib = d.files[i + 1].off if i + 1 < len(d.files) else ROMFS_EMPTY
            h = romfs_name_hash(d.off, nb) % nbf
            prev_h = fbuck[h]
            struct.pack_into('<IIQQII', ftab, f.off, d.off, sib, f.data_off, f.size, prev_h, len(nb))
            ftab[f.off + 0x20 : f.off + 0x20 + len(nb)] = nb
            fbuck[h] = f.off

    dhash_off = (ROMFS_DATA_START + data + 3) & ~3
    dmeta_off = dhash_off + 4 * nbd
    fhash_off = dmeta_off + dsize
    fmeta_off = fhash_off + 4 * nbf
    total_size = fmeta_off + fsize

    rom_hdr = bytearray(ROMFS_DATA_START)
    struct.pack_into('<10Q', rom_hdr, 0,
                     0x50,
                     dhash_off, 4 * nbd,
                     dmeta_off, dsize,
                     fhash_off, 4 * nbf,
                     fmeta_off, fsize,
                     ROMFS_DATA_START)

    tables = bytearray()
    tables += struct.pack(f'<{nbd}I', *dbuck)
    tables += dtab[:dsize]
    tables += struct.pack(f'<{nbf}I', *fbuck)
    tables += ftab[:fsize]
    assert len(tables) == total_size - dhash_off

    if args.pack_dir is not None:
        args.pack_dir.mkdir(parents=True, exist_ok=True)
        for old in args.pack_dir.glob('romfs_*.pak'):
            old.unlink()
        max_pak_bytes = int(args.max_pak_mb) * 1024 * 1024
        assert 64 * 1024 * 1024 <= max_pak_bytes < (2040 * 1024 * 1024)

        pak_id = 0
        pak_off = 0
        pak_f = open(args.pack_dir / f'romfs_{pak_id}.pak', 'wb')
        recs = bytearray(len(files) * 24)
        total_disk = 0
        for i, f in enumerate(files):
            src_path = args.romfs / f.rel
            raw = src_path.read_bytes()
            disk_sz = len(raw)
            # Align each entry to 16 bytes inside .pak for fast DMA/cache reads
            pad = (-pak_off) & 15
            if pak_off > 0 and pak_off + pad + disk_sz > max_pak_bytes:
                pak_f.close()
                pak_id += 1
                assert pak_id < 16, 'Too many romfs .pak splits (>16)'
                pak_off = 0
                pad = 0
                pak_f = open(args.pack_dir / f'romfs_{pak_id}.pak', 'wb')
            if pad:
                pak_f.write(b'\x00' * pad)
                pak_off += pad
            entry_off = pak_off
            pak_f.write(raw)
            pak_off += disk_sz
            total_disk += disk_sz
            struct.pack_into('>QIIIBBH', recs, i * 24,
                             ROMFS_DATA_START + f.data_off,
                             f.size, entry_off, disk_sz, pak_id, f.enc, 0)
        pak_f.close()
        npaks = pak_id + 1

        # WRFX v2 48-byte header:
        # 0:4 magic, 4:8 ver=2, 8:12 nfiles, 12:20 tables_off, 20:28 tables_size, 28:36 total_size, 36:40 npaks, 40:48 pad
        wrfx_hdr = struct.pack('>4sIIQQQIQ',
                               b'WRFX', 2, len(files),
                               dhash_off, len(tables), total_size,
                               npaks, 0)
        assert len(wrfx_hdr) == 48

        args.out.parent.mkdir(parents=True, exist_ok=True)
        with open(args.out, 'wb') as out:
            out.write(wrfx_hdr)
            out.write(rom_hdr)
            out.write(tables)
            out.write(recs)

        print(f'[wrfx-v2] wrote {args.out} + {npaks} pak files in {args.pack_dir}: '
              f'{len(dirs)} dirs, {len(files)} files ({wlz4_cnt} WLZ4), '
              f'index={args.out.stat().st_size / 1048576:.2f} MiB, '
              f'paks={total_disk / 1048576:.1f} MiB, virtual={total_size >> 20} MiB in {time.time() - t0:.2f}s')
        return

    str_buf = bytearray()
    recs = bytearray(len(files) * 24)
    for i, f in enumerate(files):
        poff = len(str_buf)
        str_buf += f.rel.encode('utf-8') + b'\x00'
        struct.pack_into('>QQIB3x', recs, i * 24,
                         ROMFS_DATA_START + f.data_off,
                         f.size, poff, f.enc)

    # Exact 48-byte layout matching fs_wiiu.c:
    # 0:4 magic, 4:8 ver, 8:12 nfiles, 12:20 tables_off, 20:28 tables_size, 28:36 total_size, 36:40 strings_sz, 40:48 pad
    wrfx_hdr = struct.pack('>4sIIQQQIQ',
                           b'WRFX', 1, len(files),
                           dhash_off, len(tables), total_size,
                           len(str_buf), 0)
    assert len(wrfx_hdr) == 48

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, 'wb') as out:
        out.write(wrfx_hdr)
        out.write(rom_hdr)
        out.write(tables)
        out.write(recs)
        out.write(str_buf)

    print(f'[wrfx] wrote {args.out}: {len(dirs)} dirs, {len(files)} files ({wlz4_cnt} WLZ4), '
          f'index={args.out.stat().st_size / 1048576:.2f} MiB, virtual={total_size >> 20} MiB in {time.time() - t0:.2f}s')


if __name__ == '__main__':
    main()
