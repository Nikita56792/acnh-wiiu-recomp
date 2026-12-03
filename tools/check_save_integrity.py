#!/usr/bin/env python3
"""Read-only ACNH v1.0.0 save checker; never repairs hashes or writes save data.

Region definitions: kwsch/NHSE, NHSE.Core/Hashing/FileHashRevision.cs (REV_100).
Checks the decrypted payload using MurmurHash3 x86_32, seed zero.
"""
import argparse
import json
from pathlib import Path
import struct
import subprocess

MASK = 0xffffffff
REGIONS = {
    'main.dat': (0xac0938, [
        (0x108, 0x1d6d4c), (0x1d6e58, 0x323384),
        (0x4fa2e8, 0x35ac4), (0x52fdb0, 0x3607c),
        (0x565f38, 0x35ac4), (0x59ba00, 0x3607c),
        (0x5d1b88, 0x35ac4), (0x607650, 0x3607c),
        (0x63d7d8, 0x35ac4), (0x6732a0, 0x3607c),
        (0x6a9428, 0x35ac4), (0x6deef0, 0x3607c),
        (0x715078, 0x35ac4), (0x74ab40, 0x3607c),
        (0x780cc8, 0x35ac4), (0x7b6790, 0x3607c),
        (0x7ec918, 0x35ac4), (0x8223e0, 0x3607c),
        (0x858460, 0x2684d4)]),
    'personal.dat': (0x6bc50, [(0x108, 0x35ac4), (0x35bd0, 0x3607c)]),
    'postbox.dat': (0xb44580, [(0x100, 0xb4447c)]),
    'photo_studio_island.dat': (0x263b4, [(0x100, 0x262b0)]),
    'profile.dat': (0x69508, [(0x100, 0x69404)]),
}


def parameter(table, index):
    seed = table[table[index] & 127]
    state = []
    for i in range(4):
        seed = (0x6c078965 * (seed ^ (seed >> 30)) + i + 1) & MASK
        state.append(seed)

    def next_word():
        t = (state[0] ^ (state[0] << 11)) & MASK
        state[:] = [*state[1:], (t ^ (t >> 8) ^ state[3] ^ (state[3] >> 19)) & MASK]
        return state[3]

    for _ in range(2 * ((table[table[index + 1] & 127] & 15) + 1)):
        next_word()
    return bytes(next_word() >> 24 for _ in range(16))


def murmur(data):
    h = 0
    for (k,) in struct.iter_unpack('<I', data):
        k = (k * 0xcc9e2d51) & MASK
        k = ((k << 15) | (k >> 17)) & MASK
        h ^= (k * 0x1b873593) & MASK
        h = ((h << 13) | (h >> 19)) & MASK
        h = (h * 5 + 0xe6546b64) & MASK
    h ^= len(data)
    h ^= h >> 16
    h = (h * 0x85ebca6b) & MASK
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & MASK
    return h ^ (h >> 16)


def check(root):
    results = []
    for path in sorted(root.rglob('*.dat')):
        if path.name not in REGIONS:
            continue
        entry = {'path': str(path.relative_to(root)), 'regions': 0, 'failed': []}
        try:
            header = path.with_name(path.stem + 'Header.dat').read_bytes()
            if len(header) < 0x300 or struct.unpack_from('<H', header, 0xe)[0] != 0:
                raise ValueError('expected v1.0.0 header (revision 0)')
            table = struct.unpack_from('<128I', header, 0x100)
            proc = subprocess.run(['openssl', 'enc', '-d', '-aes-128-ctr',
                                   '-K', parameter(table, 0).hex(), '-iv', parameter(table, 2).hex()],
                                  input=path.read_bytes(), capture_output=True)
            if proc.returncode:
                raise ValueError('AES decryption failed')
            data = proc.stdout
            size, regions = REGIONS[path.name]
            if len(data) != size:
                raise ValueError(f'expected size {size:#x}, got {len(data):#x}')
            entry['regions'] = len(regions)
            for offset, length in regions:
                stored = struct.unpack_from('<I', data, offset)[0]
                actual = murmur(memoryview(data)[offset + 4:offset + 4 + length])
                if stored != actual:
                    entry['failed'].append({'offset': hex(offset), 'size': hex(length),
                                            'stored': hex(stored), 'actual': hex(actual)})
        except (OSError, ValueError, struct.error) as exc:
            entry['error'] = str(exc)
        results.append(entry)
    return {'save': str(root), 'ok': bool(results) and (root / 'main.dat').is_file()
            and all(not e['failed'] and 'error' not in e for e in results), 'files': results}


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('save', type=Path)
    args = ap.parse_args()
    result = check(args.save)
    print(json.dumps(result, indent=2))
    raise SystemExit(0 if result['ok'] else 1)
