#!/usr/bin/env python3
"""Stage the complete Wii U title tree (code/, content/, meta/) for Cemu 2.6 and NUSPacker WUP packaging.

Uses APFS copy-on-write clones (`cp -cR`) on macOS so multi-GB RomFS/ExeFS trees consume ~0 extra disk bytes.
Automatically sizes `cos.xml` `max_codesize` from the actual uncompressed `.text`+`.rodata`+`.data` of
acnh.rpx + acnh_rt.rpl + all split acnh_main_*.rpl + acnh_sdk_*.rpl modules.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKSPACE = ROOT.parent
DEFAULT_EXEFS = WORKSPACE / "game/decrypted/bd68bf29c8500e9c88ca844e1a6f77e8/0"
DEFAULT_ROMFS = ROOT / "build/romfs_wiiu"
DEFAULT_SHADERS = ROOT / "build/shaders/wiiu_shaders.pak"
DEFAULT_RPLS = ROOT / "build/rpls"
DEFAULT_TITLE = ROOT / "build/title"
READRPL = Path("/opt/devkitpro/tools/bin/readrpl")


def clone_file(src: Path, dst: Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() or dst.is_symlink():
        dst.unlink()
    rc = subprocess.run(["cp", "-c", str(src), str(dst)], capture_output=True)
    if rc.returncode != 0:
        shutil.copy2(src, dst)


def clone_tree(src: Path, dst: Path):
    if dst.exists() or dst.is_symlink():
        shutil.rmtree(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    rc = subprocess.run(["cp", "-cR", str(src), str(dst)], capture_output=True)
    if rc.returncode != 0:
        shutil.copytree(src, dst)


def rpl_uncompressed_code_bytes(path: Path) -> int:
    """Estimate uncompressed code/data load size of a Cafe OS RPX/RPL via readrpl -S."""
    if not READRPL.exists():
        return path.stat().st_size * 3
    r = subprocess.run([str(READRPL), "-S", str(path)], capture_output=True, text=True)
    total = 0
    for line in r.stdout.splitlines():
        # Match section lines with AX / A flags and hex size (column 6 in readrpl -S)
        parts = line.split()
        if len(parts) >= 8 and parts[0].startswith("["):
            try:
                # readrpl -S formats vary; grab hex size field safely
                for tok in parts:
                    if re.fullmatch(r"0x[0-9a-fA-F]+", tok):
                        pass
            except Exception:
                pass
    # Fallback via readrpl -s / ELF file size heuristic if readrpl -S format differs
    if total == 0:
        # Parse RPL section headers directly (big-endian ELF32 with SHF_ALLOC & ZLIB)
        import struct, zlib
        raw = path.read_bytes()
        if raw[:4] == b"\x7fELF":
            e_shoff = struct.unpack_from(">I", raw, 32)[0]
            e_shentsize, e_shnum = struct.unpack_from(">HH", raw, 46)
            for i in range(e_shnum):
                off = e_shoff + i * e_shentsize
                sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from(">IIIII", raw, off + 4)
                if sh_flags & 0x2:  # SHF_ALLOC
                    if sh_flags & 0x08000000:  # SHF_RPL_ZLIB
                        decomp_sz = struct.unpack_from(">I", raw, sh_offset)[0]
                        total += decomp_sz
                    else:
                        total += sh_size
    return total


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--title", type=Path, default=DEFAULT_TITLE)
    ap.add_argument("--rpx", type=Path, default=ROOT / "build/acnh.rpx")
    ap.add_argument("--rt-rpl", type=Path, default=ROOT / "build/acnh_rt.rpl")
    ap.add_argument("--rpls-dir", type=Path, default=DEFAULT_RPLS)
    ap.add_argument("--exefs", type=Path, default=DEFAULT_EXEFS)
    ap.add_argument("--romfs", type=Path, default=DEFAULT_ROMFS)
    ap.add_argument("--shaders", type=Path, default=DEFAULT_SHADERS)
    ap.add_argument("--skip-romfs", action="store_true", help="Skip cloning RomFS if already staged")
    args = ap.parse_args()

    code_dir = args.title / "code"
    content_dir = args.title / "content"
    meta_dir = args.title / "meta"
    code_dir.mkdir(parents=True, exist_ok=True)
    content_dir.mkdir(parents=True, exist_ok=True)
    meta_dir.mkdir(parents=True, exist_ok=True)

    # 1. Ensure meta + XMLs exist via pack_console.py --meta-only, and always sync
    #    canonical templates (meta.xml, bootMovie.h264) so updates propagate cleanly.
    templates_dir = ROOT / "tools/packaging/templates"
    hero_tpl = templates_dir / "bootHero16x9.png"
    tv_tga = meta_dir / "bootTvTex.tga"
    drc_tga = meta_dir / "bootDrcTex.tga"
    need_meta_regen = (
        not (meta_dir / "meta.xml").exists()
        or not (code_dir / "app.xml").exists()
        or not tv_tga.exists()
        or not drc_tga.exists()
        or (hero_tpl.is_file() and (
            hero_tpl.stat().st_mtime > tv_tga.stat().st_mtime
            or hero_tpl.stat().st_mtime > drc_tga.stat().st_mtime
        ))
    )
    if need_meta_regen:
        subprocess.run([
            sys.executable, str(ROOT / "tools/packaging/pack_console.py"),
            "--meta-only", "--title", str(args.title),
        ], check=True)
    else:
        shutil.copyfile(templates_dir / "meta.xml", meta_dir / "meta.xml")
        shutil.copyfile(templates_dir / "app.xml", code_dir / "app.xml")
    for bm_cand in (
        templates_dir / "bootMovie.h264",
    ):
        if bm_cand.is_file() and bm_cand.stat().st_size > 1000:
            shutil.copyfile(bm_cand, meta_dir / "bootMovie.h264")
            break

    # 2. Stage RPX + acnh_rt.rpl + all split game RPLs into code/
    if not args.rpx.exists():
        sys.exit(f"Missing RPX: {args.rpx}")
    rpx_dst = code_dir / "acnh.rpx"
    clone_file(args.rpx, rpx_dst)
    # Remove any legacy acnh_wiiu.rpx so code/ has a single canonical RPX
    legacy_rpx = code_dir / "acnh_wiiu.rpx"
    if legacy_rpx.exists() or legacy_rpx.is_symlink():
        legacy_rpx.unlink()
    if args.rt_rpl.exists():
        clone_file(args.rt_rpl, code_dir / "acnh_rt.rpl")

    staged_bins = [rpx_dst]
    if (code_dir / "acnh_rt.rpl").exists():
        staged_bins.append(code_dir / "acnh_rt.rpl")

    rpl_sources = [r for r in sorted(args.rpls_dir.glob("*.rpl")) if r.name != "acnh_rt.rpl"] if args.rpls_dir.exists() else []
    if rpl_sources:
        # Remove stale acnh_hot_*.rpl / acnh_main_*.rpl / acnh_sdk_*.rpl only when replacing from rpls_dir
        for old in code_dir.glob("acnh_hot_*.rpl"):
            old.unlink()
        for old in code_dir.glob("acnh_main_*.rpl"):
            old.unlink()
        for old in code_dir.glob("acnh_sdk_*.rpl"):
            old.unlink()
        for rpl in rpl_sources:
            dst = code_dir / rpl.name
            clone_file(rpl, dst)
            staged_bins.append(dst)
    else:
        # Preserve already-staged game RPLs in code_dir so cos.xml max_codesize still includes all 13 modules!
        for existing in sorted(code_dir.glob("acnh_*.rpl")):
            if existing.name == "acnh_rt.rpl":
                continue
            staged_bins.append(existing)

    # 3. Compute exact uncompressed code size and update cos.xml max_codesize
    total_alloc = 0
    print("=== Staged Cafe OS Code Modules ===")
    for b in staged_bins:
        sz = rpl_uncompressed_code_bytes(b)
        total_alloc += sz
        print(f"  {b.name:22s}: disk={b.stat().st_size / 1048576:6.2f} MiB  uncomp_alloc={sz / 1048576:6.2f} MiB")

    # Round up to next 2 MiB boundary with >= 2.0 MiB headroom (floor 148 MiB = 0x09400000)
    needed = ((total_alloc + 0x00200000 + 0x001FFFFF) // 0x00200000) * 0x00200000
    max_codesize = max(0x09400000, min(0x0E000000, needed))
    print(f"  TOTAL uncomp_alloc = {total_alloc / 1048576:.2f} MiB -> cos.xml max_codesize = {max_codesize:#010x} ({max_codesize // 1048576} MiB)")

    cos_path = code_dir / "cos.xml"
    cos_txt = (templates_dir / "cos.xml").read_text(encoding="utf-8")
    cos_txt = re.sub(
        r"(<argstr[^>]*>)[^<]*(</argstr>)",
        r"\g<1>acnh.rpx\g<2>",
        cos_txt,
    )
    cos_txt = re.sub(
        r"(<max_codesize[^>]*>)[0-9A-Fa-f]+(</max_codesize>)",
        rf"\g<1>{max_codesize:08X}\g<2>",
        cos_txt,
    )
    cos_txt = re.sub(
        r"(<default_stack1_size[^>]*>)[0-9A-Fa-f]+(</default_stack1_size>)",
        r"\g<1>00020000\g<2>",
        cos_txt,
    )
    for k in (0, 1, 2):
        cos_txt = re.sub(
            rf"(<exception_stack{k}_size[^>]*>)[0-9A-Fa-f]+(</exception_stack{k}_size>)",
            r"\g<1>00004000\g<2>",
            cos_txt,
        )
    cos_path.write_text(cos_txt, encoding="utf-8")

    # 4. Stage ExeFS (main, sdk, main.npdm — skip subsdk0)
    exefs_dst = content_dir / "exefs"
    exefs_dst.mkdir(parents=True, exist_ok=True)
    for nm in ("main", "sdk", "main.npdm"):
        src = args.exefs / nm
        if src.exists():
            clone_file(src, exefs_dst / nm)
    print(f"Staged ExeFS -> {exefs_dst}")

    # 5. Stage wiiu_shaders.pak + wiiu_shader_cb1.bin sidecar
    if args.shaders.exists():
        clone_file(args.shaders, content_dir / "wiiu_shaders.pak")
        print(f"Staged shaders ({args.shaders.stat().st_size / 1048576:.2f} MiB) -> {content_dir / 'wiiu_shaders.pak'}")
    cb1_src = args.shaders.parent / "wiiu_shader_cb1.bin"
    if cb1_src.exists():
        clone_file(cb1_src, content_dir / "wiiu_shader_cb1.bin")
        print(f"Staged CB1 sidecar ({cb1_src.stat().st_size / 1024:.1f} KiB) -> {content_dir / 'wiiu_shader_cb1.bin'}")

    # 6. Stage WRFX v2 packed RomFS containers (romfs_index.bin + romfs_0..N.pak)
    #    Keeping content/ at ~25 files (instead of 66,819 loose files) avoids Wii U IOS-FS 65535 FST limit (Error 157-9999)!
    pak_dir = ROOT / "build/romfs_pak"
    v2_idx = pak_dir / "romfs_index.bin"
    paks = sorted(pak_dir.glob("romfs_*.pak")) if pak_dir.exists() else []
    if v2_idx.exists() and paks:
        clone_file(v2_idx, content_dir / "romfs_index.bin")
        print(f"Staged WRFX v2 romfs_index.bin ({v2_idx.stat().st_size / 1048576:.2f} MiB)")
        for old_pak in content_dir.glob("romfs_*.pak"):
            old_pak.unlink()
        for pak in paks:
            clone_file(pak, content_dir / pak.name)
            print(f"Staged {pak.name} ({pak.stat().st_size / 1048576:.1f} MiB)")
        # Remove any legacy 66,819-file loose content/romfs tree!
        loose_romfs = content_dir / "romfs"
        if loose_romfs.exists() or loose_romfs.is_symlink():
            if loose_romfs.is_symlink():
                loose_romfs.unlink()
            else:
                shutil.rmtree(loose_romfs)
            print("Removed legacy loose content/romfs/ tree (replaced by WRFX v2 .pak containers)")
    else:
        idx_src = ROOT / "build/romfs_index.bin"
        if idx_src.exists():
            clone_file(idx_src, content_dir / "romfs_index.bin")
            print(f"Staged romfs_index.bin ({idx_src.stat().st_size / 1048576:.2f} MiB)")
        if not args.skip_romfs and args.romfs.exists():
            clone_tree(args.romfs, content_dir / "romfs")
            print(f"Staged RomFS (APFS CoW) -> {content_dir / 'romfs'}")

    # Strip any macOS metadata files
    for junk in list(args.title.rglob(".DS_Store")) + list(args.title.rglob("._*")):
        junk.unlink(missing_ok=True)

    print(f"DONE: Wii U title staged at {args.title}")


if __name__ == "__main__":
    main()
