#!/usr/bin/env python3
"""Clean-Room Release Kit & Runtime Pack Builder for Animal Crossing: New Horizons Wii U.

Produces 100% clean-room release artifacts containing ZERO Nintendo binaries, ROMs,
game assets, encryption keys, or personal developer paths:

  Artifact A — ACNH_WiiU_Runtime_<version>.zip (~4.2 MB)
    - acnh.rpx (default: build/acnh_nolog.rpx)
    - acnh_rt.rpl (default: build/acnh_rt.rpl)
    - acnh_rt.def
    - templates/{app.xml, cos.xml, meta.xml} (XMLs only; excludes artwork/audio/video)
    - include/*.h (+ subdirs from runtime/include needed to compile lifted C)
    - runtime_manifest.json (version, titleId, createdAt, SHA-256 table)

  Artifact B — acnh-builder-kit-<os>-<arch>.tar.gz (or .zip)
    - tools/recomp/{nso.py, analyze.py, lifter.py, simd_c.py, gen.py, rpl_pack.py,
                    strip_rpl_none_relocs.py, acnh_rt.def, hle_symbols_wiiu.txt}
    - tools/shaders/{extract_and_audit.py, maxwell_to_latte.py, pack_cb1.py, r600_audit.py}
    - tools/assets/{convert_romfs.py, convert_movie.py, strip_maxwell_ucode.py,
                    optimize_romfs_ram.py, downscale_wiiu_textures.py,
                    build_romfs_index.py, repack_fast_romfs.py}
    - tools/packaging/acnh_build_pipeline.py
    - data/{hot_main_addrs.txt, sdk_reachable_addrs.txt, shader_variants.txt} (validated clean-room address & shader variant lists)
    - runtime_pack/ (byte-identical copy of Artifact A)
    - bin/{texdecode_cli, bars_ima_baker, maxwell_cli, glslcompiler, ffmpeg, ffprobe}
    - devkitpro/ (optional --include-devkitpro: minimal relocatable devkitPPC C + WUT tools)
    - python/ (optional --python-standalone / --pip-wheels)
    - kit_info.json (kitVersion, os, arch, runtimeVersion, SHA-256 table)

  Artifact C — acnh-builder-kit-manifest.json
    - schemaVersion: 1, kitVersion, runtimeVersion, runtimePack, and kits map for
      macos-arm64, windows-x64, linux-x64 (Parhelio Launcher & ACNH Wii U Builder format).

Built-in Clean-Room Security Audit runs automatically before every archive is finalized,
and can also be invoked standalone via `--audit <path-to-dir-or-archive>`.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import dataclass, field
from datetime import datetime, timezone
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile


SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = SCRIPT_DIR.parents[1]

EXPECTED_TITLE_ID = "0005000021AC0001"
EXPECTED_PRODUCT_CODE = "WUP-P-ACNH"
MANIFEST_SCHEMA_VERSION = 1
DEFAULT_KIT_VERSION = "1.5.2"
DEFAULT_MACOS_MAX_MINOS = "12.0"
DEFAULT_LINUX_MAX_GLIBC = "2.36"
DEFAULT_MIRROR_BASE_URL = "https://dl.parhelio.ru/releases"

STANDARD_PLATFORMS: tuple[tuple[str, str, str], ...] = (
    ("macos", "arm64", "tar.gz"),
    ("windows", "x64", "zip"),
    ("linux", "x64", "tar.gz"),
)

# Exact clean XML templates permitted in Artifact A (templates/).
ALLOWED_TEMPLATE_XMLS: tuple[str, ...] = (
    "app.xml",
    "cos.xml",
    "meta.xml",
)

# Minimum core runtime headers required to compile lifted C modules.
REQUIRED_RUNTIME_HEADERS: tuple[str, ...] = (
    "rt.h",
    "cpu.h",
    "simd.h",
    "simd_hot.h",
    "guest_mem.h",
    "kernel.h",
    "wiiu_platform.h",
)

# Exact tool files bundled into Artifact B (relative to repo root).
KIT_TOOL_FILES: tuple[str, ...] = (
    # tools/recomp
    "tools/recomp/nso.py",
    "tools/recomp/analyze.py",
    "tools/recomp/lifter.py",
    "tools/recomp/simd_c.py",
    "tools/recomp/gen.py",
    "tools/recomp/rpl_pack.py",
    "tools/recomp/strip_rpl_none_relocs.py",
    "tools/recomp/acnh_rt.def",
    "tools/recomp/hle_symbols_wiiu.txt",
    # tools/shaders
    "tools/shaders/extract_and_audit.py",
    "tools/shaders/maxwell_to_latte.py",
    "tools/shaders/pack_cb1.py",
    "tools/shaders/r600_audit.py",
    # tools/assets
    "tools/assets/convert_romfs.py",
    "tools/assets/convert_movie.py",
    "tools/assets/strip_maxwell_ucode.py",
    "tools/assets/optimize_romfs_ram.py",
    "tools/assets/downscale_wiiu_textures.py",
    "tools/assets/build_romfs_index.py",
    "tools/assets/repack_fast_romfs.py",
)

KIT_PIPELINE_FILE = "tools/packaging/acnh_build_pipeline.py"

KIT_DATA_ADDR_FILES: tuple[str, ...] = (
    "hot_main_addrs.txt",
    "sdk_reachable_addrs.txt",
)

KIT_SHADER_VARIANTS_FILE = "shader_variants.txt"
MIN_SHADER_VARIANTS_COUNT = 100

# Exact minimal devkitPro tools required by tools/recomp/rpl_pack.py.
DEVKITPRO_TOOLS_BIN: tuple[str, ...] = (
    "elf2rpl",
    "rplexportgen",
    "rplimportgen",
    "readrpl",
)

DEVKITPPC_BIN_TOOLS: tuple[str, ...] = (
    "powerpc-eabi-gcc",
    "powerpc-eabi-as",
    "powerpc-eabi-ld",
    "powerpc-eabi-size",
    "powerpc-eabi-objdump",
)

DEVKITPPC_LIBEXEC_TOOLS: tuple[str, ...] = (
    "cc1",
    "collect2",
)

DEVKITPPC_TARGET_LIBS: tuple[str, ...] = (
    "libc.a",
    "libm.a",
    "libsysbase.a",
)

# ---------------------------------------------------------------------------
# Clean-Room Security Audit Rules
# ---------------------------------------------------------------------------

FORBIDDEN_EXACT_NAMES: frozenset[str] = frozenset(
    name.lower()
    for name in (
        # Nintendo Wii U meta artwork / audio / video
        "bootHero16x9.png",
        "bootSound.btsnd",
        "bootMovie.h264",
        "bootLogoTex.tga",
        "iconTex.tga",
        "bootTvTex.tga",
        "bootDrcTex.tga",
        # Switch ExeFS / NSO / NPDM binaries
        "main",
        "sdk",
        "rtld",
        "main.npdm",
        *(f"subsdk{i}" for i in range(10)),
        # Generated game-code RPLs (contain recompiled Nintendo game code)
        "acnh_hot_0.rpl",
        "acnh_sdk_0.rpl",
        # Keys / console dumps / tickets / generated asset paks
        "otp.bin",
        "seeprom.bin",
        "prod.keys",
        "title.keys",
        "console.keys",
        "dev.keys",
        "common.key",
        "title.tik",
        "title.tmd",
        "title.cert",
        "romfs_index.bin",
        "wiiu_bars_ima.bin",
        "wiiu_shaders.pak",
        "wiiu_shader_cb1.bin",
        # OS / Python build junk
        ".DS_Store",
    )
)

FORBIDDEN_GLOB_PATTERNS: tuple[str, ...] = (
    "*.nsp",
    "*.nsz",
    "*.xci",
    "*.xcz",
    "*.nca",
    "*.pak",
    "*.szs",
    "*.bntx",
    "*.bfres",
    "*.bars",
    "*.bfsar",
    "*.bwav",
    "*.bnsh",
    "*.webm",
    "*.h264",
    "*.btsnd",
    "*.tik",
    "*.tmd",
    "*.h3",
    "acnh_main_*.rpl",
    "acnh_hot_*.rpl",
    "acnh_sdk_*.rpl",
    "._*",
    "*.pyc",
    "*.pyo",
)

ALLOWED_RPX_RPL_NAMES: frozenset[str] = frozenset({
    "acnh.rpx",
    "acnh_rt.rpl",
})

# Nintendo/game container magic bytes that must NEVER appear at byte 0 of any staged file.
FORBIDDEN_FILE_MAGICS: tuple[tuple[bytes, str], ...] = (
    (b"NSO0", "Switch NSO executable"),
    (b"Yaz0", "Nintendo Yaz0 archive"),
    (b"SARC", "Nintendo SARC archive"),
    (b"BNTX", "Nintendo BNTX texture container"),
    (b"FRES", "Nintendo BFRES resource archive"),
    (b"BARS", "Nintendo BARS audio archive"),
    (b"FSAR", "Nintendo BFSAR audio archive"),
    (b"WSPK", "ACNH compiled shader pak"),
    (b"WCB1", "ACNH shader CB1 constant sidecar"),
    (b"BIMA", "ACNH BARS IMA-ADPCM sidecar"),
    (b"WRFX", "ACNH fast RomFS container"),
)

# Extensions scanned as UTF-8 text for personal developer paths / identifiers.
TEXT_AUDIT_EXTENSIONS: frozenset[str] = frozenset({
    ".py",
    ".json",
    ".xml",
    ".h",
    ".hpp",
    ".c",
    ".txt",
    ".def",
    ".ld",
    ".md",
    ".specs",
    ".cfg",
    ".ini",
    ".sh",
    ".bat",
    ".ps1",
    ".yaml",
    ".yml",
    ".toml",
})

# Explicit developer markers (constructed cleanly so this script stays self-audit-safe).
_PERSONAL_USER = "nikita" + "syzdykov"
_PERSONAL_DISK = "Kraken" + " Disk"
_DECRYPTED_NCA_IDS = (
    "bd68bf29c8500e9c" + "88ca844e1a6f77e8",
    "82bbd13afe5b2329" + "0442cd374c463ac0",
)

STRICT_PERSONAL_TEXT_PATTERNS: tuple[tuple[re.Pattern[str], str], ...] = (
    (re.compile(re.escape(f"/Users/{_PERSONAL_USER}"), re.IGNORECASE), "personal macOS home path"),
    (re.compile(re.escape(_PERSONAL_USER), re.IGNORECASE), "personal developer username"),
    (re.compile(re.escape(_PERSONAL_DISK), re.IGNORECASE), "personal external volume name"),
    *(
        (re.compile(re.escape(nca_id), re.IGNORECASE), "decrypted game NCA folder hash")
        for nca_id in _DECRYPTED_NCA_IDS
    ),
)

# Generic user-home path patterns enforced everywhere EXCEPT upstream bundled python/ stdlib/site-packages
# (e.g. Python's venv Activate.ps1 doc comments contain placeholder paths like C:\Users\...).
GENERIC_USER_PATH_PATTERNS: tuple[tuple[re.Pattern[str], str], ...] = (
    (re.compile(r"/Users/[A-Za-z0-9._-]+/"), "macOS /Users/<user>/ path"),
    (re.compile(r"[A-Za-z]:[\\/]Users[\\/][A-Za-z0-9._-]+[\\/]"), "Windows Users/<user>/ path"),
)

PERSONAL_TEXT_PATTERNS: tuple[tuple[re.Pattern[str], str], ...] = (
    STRICT_PERSONAL_TEXT_PATTERNS + GENERIC_USER_PATH_PATTERNS
)

# Raw byte needles scanned even in compiled binaries.
PERSONAL_BINARY_NEEDLES: tuple[bytes, ...] = (
    _PERSONAL_USER.encode("utf-8"),
    _PERSONAL_DISK.encode("utf-8"),
    *(nca_id.encode("utf-8") for nca_id in _DECRYPTED_NCA_IDS),
)

HEX_ADDR_LINE_RE = re.compile(r"^\s*0[xX][0-9a-fA-F]{4,16}\s*(?:#.*)?$")
SHADER_VARIANT_LINE_RE = re.compile(r"^[GC](?:\s+[a-zA-Z]+=[0-9a-fA-F,:/]*)+$")
PERSONAL_STRING_RE = re.compile(
    r"(?:/Users/[A-Za-z0-9._-]+/|[A-Za-z]:[\\/]Users[\\/][A-Za-z0-9._-]+[\\/]|"
    + re.escape(_PERSONAL_USER)
    + r"|"
    + re.escape(_PERSONAL_DISK)
    + r"|"
    + "|".join(re.escape(nid) for nid in _DECRYPTED_NCA_IDS)
    + r")",
    re.IGNORECASE,
)


class CleanRoomAuditError(RuntimeError):
    """Raised when one or more clean-room audit checks fail."""


@dataclass
class AuditFinding:
    severity: str  # "ERROR" | "WARN"
    rel_path: str
    rule: str
    detail: str


@dataclass
class AuditReport:
    target: str
    files_scanned: int = 0
    bytes_scanned: int = 0
    findings: list[AuditFinding] = field(default_factory=list)

    @property
    def errors(self) -> list[AuditFinding]:
        return [f for f in self.findings if f.severity == "ERROR"]

    @property
    def passed(self) -> bool:
        return len(self.errors) == 0


# ---------------------------------------------------------------------------
# Generic Helpers
# ---------------------------------------------------------------------------


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def detect_host_os_arch() -> tuple[str, str]:
    plat = sys.platform.lower()
    if plat == "darwin":
        os_tag = "macos"
    elif plat.startswith("win"):
        os_tag = "windows"
    else:
        os_tag = "linux"

    mach = platform.machine().lower()
    if mach in ("arm64", "aarch64"):
        arch_tag = "arm64"
    elif mach in ("x86_64", "amd64", "x64"):
        arch_tag = "x64"
    else:
        arch_tag = mach
    return os_tag, arch_tag


def exe_name(base: str, target_os: str) -> str:
    if target_os == "windows" and not base.lower().endswith(".exe"):
        return f"{base}.exe"
    return base


def format_mib(num_bytes: int) -> str:
    return f"{num_bytes / (1024.0 * 1024.0):.2f} MiB"


def ensure_executable(path: Path) -> None:
    if sys.platform != "win32" and path.is_file() and not path.is_symlink():
        mode = path.stat().st_mode
        path.chmod(mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def copy_file_clean(src: Path, dst: Path, executable: bool = False) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    if executable:
        ensure_executable(dst)


def build_file_manifest_map(root: Path, exclude_names: set[str] | None = None) -> dict[str, dict[str, object]]:
    """Build deterministic POSIX-path SHA-256 / size table for all staged entries."""
    exclude_names = exclude_names or set()
    entries: dict[str, dict[str, object]] = {}
    all_paths = sorted(root.rglob("*"), key=lambda p: p.relative_to(root).as_posix())
    for p in all_paths:
        rel = p.relative_to(root).as_posix()
        if rel in exclude_names:
            continue
        if p.is_symlink():
            entries[rel] = {
                "symlinkTarget": os.readlink(p),
            }
        elif p.is_file():
            entries[rel] = {
                "sizeBytes": p.stat().st_size,
                "sha256": sha256_file(p),
            }
    return entries


# ---------------------------------------------------------------------------
# AST-Safe Personal Path Sanitizer for Staged Python Scripts
# ---------------------------------------------------------------------------


def _map_personal_path_to_clean_default(raw_val: str) -> str:
    """Convert a personal developer path string literal into a clean relative default."""
    norm = raw_val.replace("\\", "/")

    # Decrypted Switch RomFS / ExeFS directories
    m_dec = re.search(r"/game/decrypted/[0-9a-fA-F]{16,64}/(0|1)(/.*)?$", norm)
    if m_dec:
        part = m_dec.group(1)
        rest = (m_dec.group(2) or "").lstrip("/")
        base = "work/exefs" if part == "0" else "work/romfs"
        return f"{base}/{rest}" if rest else base

    if "/game/decrypted" in norm:
        return "work/romfs"

    # Bundled CafeGLSL compiler path
    if "cafeglsl" in norm.lower() and norm.lower().endswith("glslcompiler"):
        return "bin/glslcompiler"
    if "cafeglsl" in norm.lower() and norm.lower().endswith("glslcompiler.exe"):
        return "bin/glslcompiler.exe"

    # Repo-relative acnh-wiiu paths
    m_repo = re.search(r"/acnh-wiiu/(.+)$", norm)
    if m_repo:
        return m_repo.group(1).lstrip("/")

    # nx-main/games/acnh/<file> -> data/<file>
    m_nx = re.search(r"/nx-main/games/acnh/(.+)$", norm)
    if m_nx:
        return f"data/{m_nx.group(1).lstrip('/')}"

    # Generic fallback placeholder
    tail = Path(norm).name
    return f"work/{tail}" if tail else "work/input"


def sanitize_python_source(source: str, filename: str) -> tuple[str, list[tuple[str, str]]]:
    """Sanitize personal path string literals in Python source using AST exact spans.

    Handles both single-line and implicitly concatenated multi-line string literals
    (e.g. DEFAULT_ROMFS = Path("..." "...")) without disturbing formatting or comments.
    Returns (sanitized_source, list_of_(old_value, new_value)_replacements).
    """
    tree = ast.parse(source, filename=filename)
    lines = source.splitlines(keepends=True)

    # Precompute UTF-8 byte offsets of each 1-indexed line start so ast col_offset
    # (which is in UTF-8 bytes!) maps accurately even when files contain Unicode.
    src_bytes = source.encode("utf-8")
    line_byte_starts: list[int] = [0]
    offset = 0
    for ln in lines:
        offset += len(ln.encode("utf-8"))
        line_byte_starts.append(offset)

    replacements: list[tuple[int, int, str, str, str]] = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.Constant) or not isinstance(node.value, str):
            continue
        if not PERSONAL_STRING_RE.search(node.value):
            continue
        if node.lineno is None or node.end_lineno is None or node.col_offset is None or node.end_col_offset is None:
            continue
        start_b = line_byte_starts[node.lineno - 1] + node.col_offset
        end_b = line_byte_starts[node.end_lineno - 1] + node.end_col_offset
        clean_val = _map_personal_path_to_clean_default(node.value)
        replacement_literal = json.dumps(clean_val)
        replacements.append((start_b, end_b, node.value, clean_val, replacement_literal))

    if not replacements:
        return source, []

    # Sort descending by start offset so non-overlapping splices stay exact.
    replacements.sort(key=lambda item: item[0], reverse=True)
    out = bytearray(src_bytes)
    applied: list[tuple[str, str]] = []
    last_start = len(out) + 1
    for start_b, end_b, old_val, new_val, lit in replacements:
        if end_b > last_start:
            continue
        out[start_b:end_b] = lit.encode("utf-8")
        last_start = start_b
        applied.append((old_val, new_val))

    sanitized = out.decode("utf-8")
    # Guarantee the sanitized file compiles cleanly as Python!
    compile(sanitized, filename, "exec")
    applied.reverse()
    return sanitized, applied


# ---------------------------------------------------------------------------
# Validation Helpers (XML, Def, Address Lists, RPX/RPL)
# ---------------------------------------------------------------------------


def validate_address_list_file(path: Path) -> int:
    """Validate that an address list file contains ONLY hex addresses & comments."""
    raw = path.read_bytes()
    if b"\x00" in raw:
        raise CleanRoomAuditError(f"Address list contains NUL bytes (binary content): {path}")
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as exc:
        raise CleanRoomAuditError(f"Address list is not pure ASCII: {path} ({exc})") from exc

    addr_count = 0
    for lineno, line in enumerate(text.splitlines(), 1):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            if PERSONAL_STRING_RE.search(line):
                raise CleanRoomAuditError(f"Address list contains personal path at {path}:{lineno}")
            continue
        if not HEX_ADDR_LINE_RE.match(line):
            raise CleanRoomAuditError(
                f"Invalid non-hex line in address list {path}:{lineno}: {line[:80]!r}"
            )
        addr_count += 1

    if addr_count == 0:
        raise CleanRoomAuditError(f"Address list is empty (0 addresses): {path}")
    return addr_count


def _validate_shader_variants_bytes(raw: bytes, label: str) -> int:
    """Validate clean-room shader_variants.txt raw bytes and return variant count."""
    if b"\x00" in raw:
        raise CleanRoomAuditError(f"Shader variants file contains NUL bytes (binary content): {label}")
    try:
        text = raw.decode("ascii")
    except UnicodeDecodeError as exc:
        raise CleanRoomAuditError(f"Shader variants file is not pure ASCII: {label} ({exc})") from exc

    variant_count = 0
    for lineno, line in enumerate(text.splitlines(), 1):
        if PERSONAL_STRING_RE.search(line):
            raise CleanRoomAuditError(f"Shader variants file contains personal string at {label}:{lineno}")
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not SHADER_VARIANT_LINE_RE.match(stripped):
            raise CleanRoomAuditError(
                f"Invalid shader variant line in {label}:{lineno}: {line[:80]!r}"
            )
        variant_count += 1

    if variant_count < MIN_SHADER_VARIANTS_COUNT:
        raise CleanRoomAuditError(
            f"Shader variants file has too few entries ({variant_count} < {MIN_SHADER_VARIANTS_COUNT}): {label}"
        )
    return variant_count


def validate_shader_variants_file(path: Path) -> int:
    """Validate that shader_variants.txt is pure ASCII, clean-room, and strictly matches variant syntax."""
    if not path.is_file():
        raise FileNotFoundError(f"Shader variants file not found: {path}")
    return _validate_shader_variants_bytes(path.read_bytes(), str(path))


def validate_template_xmls(templates_dir: Path) -> str:
    """Verify templates/{app.xml, cos.xml, meta.xml} are valid XML with expected Title ID."""
    found_title_id = ""
    for xml_name in ALLOWED_TEMPLATE_XMLS:
        xml_path = templates_dir / xml_name
        if not xml_path.is_file():
            raise FileNotFoundError(f"Missing required template XML: {xml_path}")
        try:
            tree = ET.parse(xml_path)
        except ET.ParseError as exc:
            raise ValueError(f"Invalid XML in {xml_path}: {exc}") from exc
        root = tree.getroot()
        tid_el = root.find("title_id")
        if xml_name in ("app.xml", "meta.xml"):
            if tid_el is None or not (tid_el.text or "").strip():
                raise ValueError(f"Missing <title_id> in {xml_path}")
            tid = tid_el.text.strip().upper()
            if tid != EXPECTED_TITLE_ID:
                raise ValueError(f"Unexpected <title_id> in {xml_path}: {tid} != {EXPECTED_TITLE_ID}")
            found_title_id = tid
    return found_title_id or EXPECTED_TITLE_ID


def validate_rt_def(def_path: Path) -> int:
    text = def_path.read_text(encoding="utf-8")
    lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
    if not lines or lines[0] != ":NAME acnh_rt":
        raise ValueError(f"Invalid acnh_rt.def header in {def_path}: expected ':NAME acnh_rt'")
    if ":TEXT" not in lines:
        raise ValueError(f"Invalid acnh_rt.def in {def_path}: missing ':TEXT' section")
    exports = [ln for ln in lines if not ln.startswith(":")]
    if len(exports) < 50:
        raise ValueError(f"Unexpectedly few exports ({len(exports)}) in {def_path}")
    return len(exports)


def validate_rpx_or_rpl(path: Path, label: str) -> None:
    if not path.is_file():
        raise FileNotFoundError(f"Missing required {label}: {path}")
    raw = path.read_bytes()
    if len(raw) < 1024 or raw[:4] != b"\x7fELF":
        raise ValueError(f"Invalid Cafe OS ELF/RPX/RPL binary for {label}: {path} ({len(raw)} bytes)")


# ---------------------------------------------------------------------------
# Version Comparison Helpers
# ---------------------------------------------------------------------------


def _parse_version_tuple(ver_str: str) -> tuple[int, ...]:
    parts = [int(x) for x in re.findall(r"\d+", ver_str)]
    return tuple(parts) if parts else (0,)


def _version_gt(a: tuple[int, ...], b: tuple[int, ...]) -> bool:
    n = max(len(a), len(b))
    pa = a + (0,) * (n - len(a))
    pb = b + (0,) * (n - len(b))
    return pa > pb


def _format_version_tuple(v: tuple[int, ...] | None) -> str:
    if not v:
        return "none"
    return ".".join(str(x) for x in v)


# ---------------------------------------------------------------------------
# macOS Mach-O Dynamic Library Relocator, Audit & minos Verification Gate
# ---------------------------------------------------------------------------

_MACHO_THIN_MAGICS: frozenset[bytes] = frozenset({
    b"\xfe\xed\xfa\xce",  # MH_MAGIC
    b"\xce\xfa\xed\xfe",  # MH_CIGAM
    b"\xfe\xed\xfa\xcf",  # MH_MAGIC_64
    b"\xcf\xfa\xed\xfe",  # MH_CIGAM_64
})

_MACHO_FAT_MAGICS_BE: frozenset[bytes] = frozenset({
    b"\xca\xfe\xba\xbe",  # FAT_MAGIC
    b"\xca\xfe\xba\xbf",  # FAT_MAGIC_64
})

_MACHO_FAT_MAGICS_LE: frozenset[bytes] = frozenset({
    b"\xbe\xba\xfe\xca",  # FAT_CIGAM
    b"\xbf\xba\xfe\xca",  # FAT_CIGAM_64
})

_MACOS_FORBIDDEN_PREFIXES: tuple[str, ...] = (
    "/opt/homebrew/",
    "/usr/local/",
    "/Users/",
)

_MACOS_DYLIB_LOAD_CMDS: frozenset[str] = frozenset({
    "LC_LOAD_DYLIB",
    "LC_LOAD_WEAK_DYLIB",
    "LC_REEXPORT_DYLIB",
    "LC_LAZY_LOAD_DYLIB",
})


def _is_macho_bytes(hdr: bytes) -> bool:
    if len(hdr) < 4:
        return False
    magic = hdr[:4]
    if magic in _MACHO_THIN_MAGICS:
        return True
    if len(hdr) >= 8:
        if magic in _MACHO_FAT_MAGICS_BE:
            # Distinguish universal Mach-O (small nfat_arch) from Java .class (version >= 45)
            nfat = struct.unpack_from(">I", hdr, 4)[0]
            return 1 <= nfat <= 16
        if magic in _MACHO_FAT_MAGICS_LE:
            nfat = struct.unpack_from("<I", hdr, 4)[0]
            return 1 <= nfat <= 16
    return False


def _is_macho_file(path: Path) -> bool:
    if not path.is_file() or path.is_symlink():
        return False
    try:
        with path.open("rb") as f:
            hdr = f.read(8)
    except OSError:
        return False
    return _is_macho_bytes(hdr)


def _decode_macho_packed_version(packed: int) -> tuple[int, ...]:
    major = (packed >> 16) & 0xFFFF
    minor = (packed >> 8) & 0xFF
    patch = packed & 0xFF
    return (major, minor, patch) if patch else (major, minor)


def _macos_parse_macho_bytes(data: bytes) -> dict[str, object]:
    """Pure-Python Mach-O load-command parser (thin 32/64-bit & fat/universal).

    Extracts install_id, dylib deps, LC_RPATHs, and LC_BUILD_VERSION/LC_VERSION_MIN_MACOSX minos
    identically across macOS, Linux, and Windows hosts without external tools.
    """
    install_id: str | None = None
    deps: list[str] = []
    rpaths: list[str] = []
    minos_versions: list[tuple[int, ...]] = []

    def _parse_slice(buf: bytes) -> None:
        nonlocal install_id
        n = len(buf)
        if n < 28:
            return
        magic = buf[:4]
        if magic == b"\xcf\xfa\xed\xfe":  # MH_MAGIC_64 (LE)
            endian, hdr_sz = "<", 32
        elif magic == b"\xfe\xed\xfa\xcf":  # MH_CIGAM_64 (BE)
            endian, hdr_sz = ">", 32
        elif magic == b"\xce\xfa\xed\xfe":  # MH_MAGIC (LE)
            endian, hdr_sz = "<", 28
        elif magic == b"\xfe\xed\xfa\xce":  # MH_CIGAM (BE)
            endian, hdr_sz = ">", 28
        else:
            return
        if n < hdr_sz:
            return

        ncmds, sizeofcmds = struct.unpack_from(f"{endian}II", buf, 16)
        off = hdr_sz
        end_cmds = min(n, hdr_sz + sizeofcmds)
        for _ in range(ncmds):
            if off + 8 > end_cmds:
                break
            cmd, cmdsize = struct.unpack_from(f"{endian}II", buf, off)
            if cmdsize < 8 or off + cmdsize > end_cmds:
                break

            if cmd in (0x0C, 0x0D, 0x80000018, 0x8000001F, 0x20):
                # LC_LOAD_DYLIB, LC_ID_DYLIB, LC_LOAD_WEAK_DYLIB, LC_REEXPORT_DYLIB, LC_LAZY_LOAD_DYLIB
                if cmdsize >= 24:
                    str_off = struct.unpack_from(f"{endian}I", buf, off + 8)[0]
                    if str_off < cmdsize:
                        raw_s = buf[off + str_off : off + cmdsize]
                        nul = raw_s.find(b"\x00")
                        name = (raw_s[:nul] if nul >= 0 else raw_s).decode("utf-8", errors="replace")
                        if name:
                            if cmd == 0x0D:
                                install_id = name
                            else:
                                deps.append(name)
            elif cmd == 0x8000001C:  # LC_RPATH
                if cmdsize >= 12:
                    str_off = struct.unpack_from(f"{endian}I", buf, off + 8)[0]
                    if str_off < cmdsize:
                        raw_s = buf[off + str_off : off + cmdsize]
                        nul = raw_s.find(b"\x00")
                        rp = (raw_s[:nul] if nul >= 0 else raw_s).decode("utf-8", errors="replace")
                        if rp:
                            rpaths.append(rp)
            elif cmd == 0x32:  # LC_BUILD_VERSION
                if cmdsize >= 20:
                    _platform, minos, _sdk = struct.unpack_from(f"{endian}III", buf, off + 8)
                    if minos:
                        minos_versions.append(_decode_macho_packed_version(minos))
            elif cmd == 0x24:  # LC_VERSION_MIN_MACOSX
                if cmdsize >= 16:
                    ver, _sdk = struct.unpack_from(f"{endian}II", buf, off + 8)
                    if ver:
                        minos_versions.append(_decode_macho_packed_version(ver))

            off += cmdsize

    if len(data) < 8:
        return {"install_id": None, "deps": [], "rpaths": [], "minos_versions": []}

    magic = data[:4]
    if magic in _MACHO_THIN_MAGICS:
        _parse_slice(data)
    elif magic in _MACHO_FAT_MAGICS_BE or magic in _MACHO_FAT_MAGICS_LE:
        endian = ">" if magic in _MACHO_FAT_MAGICS_BE else "<"
        is_fat64 = magic in (b"\xca\xfe\xba\xbf", b"\xbf\xba\xfe\xca")
        nfat = struct.unpack_from(f"{endian}I", data, 4)[0]
        entry_sz = 32 if is_fat64 else 20
        for i in range(min(nfat, 16)):
            eoff = 8 + i * entry_sz
            if eoff + entry_sz > len(data):
                break
            if is_fat64:
                _ct, _cst, s_off, s_sz, _al, _res = struct.unpack_from(f"{endian}IIQQII", data, eoff)
            else:
                _ct, _cst, s_off, s_sz, _al = struct.unpack_from(f"{endian}IIIII", data, eoff)
            if 0 < s_off < len(data) and s_sz > 0 and s_off + s_sz <= len(data):
                _parse_slice(data[s_off : s_off + s_sz])

    return {
        "install_id": install_id,
        "deps": deps,
        "rpaths": rpaths,
        "minos_versions": minos_versions,
    }


def _macos_parse_otool_l(path: Path) -> dict[str, object]:
    """Parse `otool -l` load commands for install ID, dylib deps, LC_RPATHs, and minos."""
    r = subprocess.run(["otool", "-l", str(path)], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"otool -l failed on {path}: {r.stderr.strip()}")

    install_id: str | None = None
    deps: list[str] = []
    rpaths: list[str] = []
    minos_versions: list[tuple[int, ...]] = []

    cur_cmd = ""
    for raw_line in r.stdout.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m_cmd = re.match(r"^cmd\s+(LC_\w+)$", line)
        if m_cmd:
            cur_cmd = m_cmd.group(1)
            continue

        if cur_cmd == "LC_ID_DYLIB":
            m_name = re.match(r"^name\s+(.+?)\s+\(offset\s+\d+\)$", line)
            if m_name:
                install_id = m_name.group(1)
        elif cur_cmd in _MACOS_DYLIB_LOAD_CMDS:
            m_name = re.match(r"^name\s+(.+?)\s+\(offset\s+\d+\)$", line)
            if m_name:
                deps.append(m_name.group(1))
        elif cur_cmd == "LC_RPATH":
            m_path = re.match(r"^path\s+(.+?)\s+\(offset\s+\d+\)$", line)
            if m_path:
                rpaths.append(m_path.group(1))
        elif cur_cmd == "LC_BUILD_VERSION":
            m_minos = re.match(r"^minos\s+([0-9]+(?:\.[0-9]+)*)$", line)
            if m_minos:
                minos_versions.append(_parse_version_tuple(m_minos.group(1)))
        elif cur_cmd == "LC_VERSION_MIN_MACOSX":
            m_ver = re.match(r"^version\s+([0-9]+(?:\.[0-9]+)*)$", line)
            if m_ver:
                minos_versions.append(_parse_version_tuple(m_ver.group(1)))

    return {
        "install_id": install_id,
        "deps": deps,
        "rpaths": rpaths,
        "minos_versions": minos_versions,
    }


def _macos_expand_token_path(
    raw_path: str,
    *,
    loader_dirs: list[Path],
    exec_dirs: list[Path],
) -> list[Path]:
    """Expand @loader_path / @executable_path prefixes into candidate host filesystem paths."""
    out: list[Path] = []
    if raw_path == "@loader_path" or raw_path.startswith("@loader_path/"):
        tail = raw_path[len("@loader_path"):].lstrip("/")
        for d in loader_dirs:
            out.append((d / tail) if tail else d)
    elif raw_path == "@executable_path" or raw_path.startswith("@executable_path/"):
        tail = raw_path[len("@executable_path"):].lstrip("/")
        for d in exec_dirs:
            out.append((d / tail) if tail else d)
    else:
        out.append(Path(raw_path))
    return out


def _macos_resolve_rpath_dep(
    dep: str,
    *,
    cur_staged: Path,
    cur_orig_dir: Path | None,
    bin_dir: Path,
    rpaths: list[str],
    extra_search_dirs: list[Path],
) -> Path | None:
    """Resolve an @rpath/, @loader_path/, or @executable_path/ dependency to a real file."""
    loader_dirs = [cur_staged.parent]
    if cur_orig_dir is not None and cur_orig_dir not in loader_dirs:
        loader_dirs.append(cur_orig_dir)
    exec_dirs = [bin_dir]
    if cur_orig_dir is not None and cur_orig_dir not in exec_dirs:
        exec_dirs.append(cur_orig_dir)

    candidates: list[Path] = []
    if dep.startswith("@rpath/"):
        rel = dep[len("@rpath/"):]
        for rp in rpaths:
            for base in _macos_expand_token_path(rp, loader_dirs=loader_dirs, exec_dirs=exec_dirs):
                candidates.append(base / rel)
        for fallback_dir in [
            bin_dir,
            *(loader_dirs),
            *(d.parent / "lib" for d in loader_dirs),
            *extra_search_dirs,
            Path("/opt/homebrew/lib"),
            Path("/usr/local/lib"),
        ]:
            candidates.append(fallback_dir / rel)
            candidates.append(fallback_dir / Path(rel).name)
    elif dep.startswith(("@loader_path/", "@executable_path/")):
        candidates.extend(_macos_expand_token_path(dep, loader_dirs=loader_dirs, exec_dirs=exec_dirs))
    else:
        candidates.append(Path(dep))

    seen: set[Path] = set()
    for cand in candidates:
        try:
            key = cand.resolve() if cand.exists() else cand
        except OSError:
            key = cand
        if key in seen:
            continue
        seen.add(key)
        if cand.is_file():
            return cand
    return None


def _macos_codesign_and_verify(target: Path) -> None:
    if not shutil.which("codesign"):
        raise FileNotFoundError("macOS `codesign` is required to re-sign relocated Mach-O binaries")
    subprocess.run(
        ["codesign", "-f", "-s", "-", str(target)],
        check=True,
        capture_output=True,
        text=True,
    )
    subprocess.run(
        ["codesign", "--verify", "--strict", str(target)],
        check=True,
        capture_output=True,
        text=True,
    )


def bundle_macos_non_system_dylibs(
    bin_path: Path,
    bin_dir: Path,
    orig_search_dirs: list[Path] | None = None,
    verbose: bool = True,
) -> list[Path]:
    """On macOS, copy any non-system dylib dependencies (including @rpath/ deps resolved via
    LC_RPATH) next to bin_path, delete all non-relative LC_RPATH entries, rewrite IDs and deps
    to @loader_path/<dylib>, enforce ad-hoc codesign + strict verification, and verify zero
    unrelocated /opt/homebrew/, /usr/local/, /Users/, or @rpath/ references remain.
    """
    if sys.platform != "darwin" or not _is_macho_file(bin_path):
        return []
    if not shutil.which("otool") or not shutil.which("install_name_tool"):
        raise FileNotFoundError("macOS otool / install_name_tool are required to relocate dylibs")

    extra_dirs = [d for d in (orig_search_dirs or []) if d and d.is_dir()]
    orig_dir_map: dict[Path, Path | None] = {
        bin_path: extra_dirs[0] if extra_dirs else bin_path.parent,
    }

    bundled: list[Path] = []
    modified: set[Path] = set()
    visited: set[Path] = set()
    queue: list[Path] = [bin_path]

    while queue:
        cur = queue.pop(0)
        if cur in visited:
            continue
        visited.add(cur)

        info = _macos_parse_otool_l(cur)
        install_id = info["install_id"]  # type: ignore[assignment]
        deps: list[str] = list(info["deps"])  # type: ignore[arg-type]
        rpaths: list[str] = list(info["rpaths"])  # type: ignore[arg-type]
        cur_orig_dir = orig_dir_map.get(cur)

        changes: list[tuple[str, str]] = []
        seen_change_deps: set[str] = set()

        for dep in deps:
            if not dep or dep in seen_change_deps:
                continue
            if dep.startswith(("/usr/lib/", "/System/Library/")):
                continue

            if dep.startswith("@loader_path/"):
                rel = dep[len("@loader_path/"):]
                local_target = cur.parent / rel
                if local_target.is_file():
                    if local_target.resolve().parent == bin_dir.resolve() and local_target not in visited:
                        queue.append(local_target)
                    continue
                resolved = _macos_resolve_rpath_dep(
                    dep,
                    cur_staged=cur,
                    cur_orig_dir=cur_orig_dir,
                    bin_dir=bin_dir,
                    rpaths=rpaths,
                    extra_search_dirs=extra_dirs,
                )
            elif dep.startswith("@executable_path/"):
                rel = dep[len("@executable_path/"):]
                local_target = bin_dir / rel
                if local_target.is_file():
                    # Standardize to @loader_path/<name> when colocated in bin_dir
                    if cur.parent.resolve() == bin_dir.resolve() and "/" not in rel:
                        changes.append((dep, f"@loader_path/{rel}"))
                        seen_change_deps.add(dep)
                    if local_target not in visited:
                        queue.append(local_target)
                    continue
                resolved = _macos_resolve_rpath_dep(
                    dep,
                    cur_staged=cur,
                    cur_orig_dir=cur_orig_dir,
                    bin_dir=bin_dir,
                    rpaths=rpaths,
                    extra_search_dirs=extra_dirs,
                )
            elif dep.startswith("@rpath/"):
                resolved = _macos_resolve_rpath_dep(
                    dep,
                    cur_staged=cur,
                    cur_orig_dir=cur_orig_dir,
                    bin_dir=bin_dir,
                    rpaths=rpaths,
                    extra_search_dirs=extra_dirs,
                )
            else:
                resolved = Path(dep) if Path(dep).is_file() else None

            if resolved is None or not resolved.is_file():
                raise FileNotFoundError(
                    f"Missing non-system macOS dylib dependency '{dep}' required by {cur} "
                    f"(LC_RPATH={rpaths}; install it before building the macOS kit)"
                )

            dst_name = Path(dep).name
            dst_dylib = bin_dir / dst_name
            if not dst_dylib.exists():
                shutil.copy2(resolved, dst_dylib)
                dst_dylib.chmod(0o755)
                rc_id = subprocess.run(
                    ["install_name_tool", "-id", f"@loader_path/{dst_name}", str(dst_dylib)],
                    capture_output=True,
                    text=True,
                )
                if rc_id.returncode != 0:
                    raise RuntimeError(f"install_name_tool -id failed on {dst_dylib}: {rc_id.stderr.strip()}")
                bundled.append(dst_dylib)
                modified.add(dst_dylib)
                orig_dir_map[dst_dylib] = resolved.resolve().parent
                queue.append(dst_dylib)

            new_ref = f"@loader_path/{dst_name}"
            if dep != new_ref:
                changes.append((dep, new_ref))
                seen_change_deps.add(dep)

        # Delete ALL non-relative LC_RPATH entries (keep only @loader_path / @executable_path)
        rpaths_to_delete = [
            rp for rp in rpaths if not rp.startswith(("@loader_path", "@executable_path"))
        ]

        # Ensure bundled dylibs have a clean @loader_path/<name> install ID
        need_id_fix = (
            cur != bin_path
            and install_id is not None
            and install_id != f"@loader_path/{cur.name}"
        )

        if changes or rpaths_to_delete or need_id_fix:
            cur.chmod(cur.stat().st_mode | stat.S_IWUSR)
            cmd = ["install_name_tool"]
            if need_id_fix:
                cmd += ["-id", f"@loader_path/{cur.name}"]
            for old_dep, new_dep in changes:
                cmd += ["-change", old_dep, new_dep]
            for rp in rpaths_to_delete:
                cmd += ["-delete_rpath", rp]
            cmd.append(str(cur))
            rc = subprocess.run(cmd, capture_output=True, text=True)
            if rc.returncode != 0:
                raise RuntimeError(f"install_name_tool failed on {cur}: {rc.stderr.strip()}")
            modified.add(cur)
            if verbose and cur == bin_path:
                parts_msg: list[str] = []
                if changes:
                    names = ", ".join(Path(new_d).name for _, new_d in changes)
                    parts_msg.append(f"dylib(s) [{names}] -> @loader_path/")
                if rpaths_to_delete:
                    parts_msg.append(f"deleted {len(rpaths_to_delete)} non-relative LC_RPATH(s)")
                print(f"  [relocate] {bin_path.name}: {'; '.join(parts_msg)}")

    # Strictly re-sign AND verify every modified Mach-O
    for target in sorted(modified):
        _macos_codesign_and_verify(target)

    # Strict post-relocation verification gate on bin_path + all bundled dylibs
    for target in [bin_path, *bundled]:
        vinfo = _macos_parse_otool_l(target)
        for dep in vinfo["deps"]:  # type: ignore[attr-defined]
            if not dep:
                continue
            if dep.startswith(_MACOS_FORBIDDEN_PREFIXES) or dep.startswith("@rpath/") or not dep.startswith(
                ("/usr/lib/", "/System/Library/", "@loader_path/", "@executable_path/")
            ):
                raise RuntimeError(
                    f"Unrelocated non-system macOS dylib reference '{dep}' remains in {target}"
                )
            if dep.startswith("@loader_path/"):
                expected = target.parent / dep[len("@loader_path/"):]
                if not expected.is_file():
                    raise RuntimeError(f"Broken @loader_path dylib '{dep}' in {target} (missing {expected})")
        for rp in vinfo["rpaths"]:  # type: ignore[attr-defined]
            if not rp.startswith(("@loader_path", "@executable_path")):
                raise RuntimeError(f"Non-relative LC_RPATH '{rp}' remains in {target}")
    return bundled


def _macos_verify_codesign(target: Path, codesign_bin: str) -> tuple[bool, str]:
    r = subprocess.run(
        [codesign_bin, "--verify", "--strict", str(target)],
        capture_output=True,
        text=True,
    )
    if r.returncode == 0:
        return True, ""
    detail = (r.stderr or r.stdout or f"exit {r.returncode}").strip().splitlines()[0]
    return False, detail


def audit_macos_macho_tree(
    kit_stage_dir: Path,
    *,
    max_minos_str: str = DEFAULT_MACOS_MAX_MINOS,
    verbose: bool = True,
) -> dict[str, object]:
    """Read-only macOS Mach-O dylib/rpath audit + LC_BUILD_VERSION/LC_VERSION_MIN_MACOSX minos gate
    + strict `codesign --verify --strict` gate on bin/ across bin/, devkitpro/, AND python/.
    """
    if sys.platform != "darwin":
        return {}
    if not shutil.which("otool"):
        raise FileNotFoundError("macOS `otool` is required for Mach-O audit & minos verification")
    codesign_bin = shutil.which("codesign")
    if not codesign_bin:
        raise FileNotFoundError("macOS `codesign` is required for bin/ signature verification")

    max_allowed = _parse_version_tuple(max_minos_str)
    area_stats: dict[str, dict[str, object]] = {}
    dylib_errors: list[str] = []
    minos_errors: list[str] = []
    codesign_errors: list[str] = []
    python_minos_warnings: list[str] = []

    for area in ("bin", "devkitpro", "python"):
        root = kit_stage_dir / area
        count = 0
        max_ver: tuple[int, ...] | None = None
        max_file = ""

        if root.is_dir():
            for p in sorted(root.rglob("*")):
                if not _is_macho_file(p):
                    continue
                count += 1
                rel = p.relative_to(kit_stage_dir).as_posix()
                info = _macos_parse_otool_l(p)
                install_id: str | None = info["install_id"]  # type: ignore[assignment]
                deps: list[str] = list(info["deps"])  # type: ignore[arg-type]
                rpaths: list[str] = list(info["rpaths"])  # type: ignore[arg-type]
                minos_list: list[tuple[int, ...]] = list(info["minos_versions"])  # type: ignore[arg-type]

                if area == "bin":
                    cs_ok, cs_err = _macos_verify_codesign(p, codesign_bin)
                    if not cs_ok:
                        codesign_errors.append(f"{rel}: codesign --verify --strict failed ({cs_err})")

                if install_id and install_id.startswith(_MACOS_FORBIDDEN_PREFIXES):
                    dylib_errors.append(f"{rel}: forbidden LC_ID_DYLIB '{install_id}'")

                for dep in deps:
                    if dep.startswith(_MACOS_FORBIDDEN_PREFIXES):
                        dylib_errors.append(f"{rel}: forbidden dylib dep '{dep}'")
                    elif area in ("bin", "devkitpro"):
                        if not dep.startswith(("/usr/lib/", "/System/Library/", "@loader_path/", "@executable_path/")):
                            dylib_errors.append(f"{rel}: unrelocated dylib dep '{dep}'")
                    else:
                        if not dep.startswith(
                            ("/usr/lib/", "/System/Library/", "@loader_path/", "@executable_path/", "@rpath/")
                        ):
                            dylib_errors.append(f"{rel}: unrelocated python dylib dep '{dep}'")

                for rp in rpaths:
                    if rp.startswith(_MACOS_FORBIDDEN_PREFIXES):
                        dylib_errors.append(f"{rel}: forbidden LC_RPATH '{rp}'")
                    elif area in ("bin", "devkitpro") and not rp.startswith(("@loader_path", "@executable_path")):
                        dylib_errors.append(f"{rel}: non-relative LC_RPATH '{rp}'")

                for mv in minos_list:
                    if max_ver is None or _version_gt(mv, max_ver):
                        max_ver = mv
                        max_file = rel
                    if _version_gt(mv, max_allowed):
                        msg = f"{rel}: minos {_format_version_tuple(mv)} > {max_minos_str}"
                        if area in ("bin", "devkitpro"):
                            minos_errors.append(msg)
                        else:
                            python_minos_warnings.append(msg)

        area_stats[area] = {
            "machoCount": count,
            "maxMinos": _format_version_tuple(max_ver),
            "maxMinosFile": max_file,
        }

    if verbose:
        summary_parts = []
        for area in ("bin", "devkitpro", "python"):
            st = area_stats[area]
            detail = f"{st['machoCount']} files, max minos {st['maxMinos']}"
            if st["maxMinosFile"]:
                detail += f" ({st['maxMinosFile']})"
            summary_parts.append(f"{area}/: {detail}")
        print("  [macos-macho] " + " | ".join(summary_parts))
        if python_minos_warnings:
            print(
                f"  [macos-macho] WARN: {len(python_minos_warnings)} Mach-O file(s) under python/ "
                f"exceed minos {max_minos_str} (first: {python_minos_warnings[0]})"
            )

    all_errors: list[str] = []
    if dylib_errors:
        all_errors.append(
            f"macOS Mach-O dylib/LC_RPATH audit failed ({len(dylib_errors)} issue(s)):\n  "
            + "\n  ".join(dylib_errors[:30])
        )
    if minos_errors:
        all_errors.append(
            f"macOS Mach-O minos gate failed (max allowed {max_minos_str} for bin/ & devkitpro/, "
            f"{len(minos_errors)} violation(s)):\n  "
            + "\n  ".join(minos_errors[:30])
        )
    if codesign_errors:
        all_errors.append(
            f"macOS Mach-O codesign --verify --strict gate failed on bin/ ({len(codesign_errors)} violation(s)):\n  "
            + "\n  ".join(codesign_errors[:30])
        )
    if all_errors:
        raise RuntimeError("\n".join(all_errors))

    return area_stats


# ---------------------------------------------------------------------------
# Windows PE Pure-Python Import Directory Parser, Bundler & Verification Gate
# ---------------------------------------------------------------------------

WINDOWS_SYSTEM_DLLS: frozenset[str] = frozenset({
    "advapi32.dll",
    "avrt.dll",
    "bcrypt.dll",
    "bcryptprimitives.dll",
    "cabinet.dll",
    "cfgmgr32.dll",
    "comctl32.dll",
    "comdlg32.dll",
    "crypt32.dll",
    "cryptbase.dll",
    "d2d1.dll",
    "dbghelp.dll",
    "dnsapi.dll",
    "dwmapi.dll",
    "dwrite.dll",
    "gdi32.dll",
    "imagehlp.dll",
    "imm32.dll",
    "iphlpapi.dll",
    "kernel32.dll",
    "kernelbase.dll",
    "mpr.dll",
    "mscms.dll",
    "msimg32.dll",
    "msvcrt.dll",
    "mswsock.dll",
    "ncrypt.dll",
    "netapi32.dll",
    "normaliz.dll",
    "ntdll.dll",
    "ole32.dll",
    "oleacc.dll",
    "oleaut32.dll",
    "opengl32.dll",
    "pdh.dll",
    "powrprof.dll",
    "profapi.dll",
    "propsys.dll",
    "psapi.dll",
    "rpcrt4.dll",
    "secur32.dll",
    "setupapi.dll",
    "shcore.dll",
    "shell32.dll",
    "shlwapi.dll",
    "ucrtbase.dll",
    "urlmon.dll",
    "user32.dll",
    "userenv.dll",
    "usp10.dll",
    "uxtheme.dll",
    "version.dll",
    "windowscodecs.dll",
    "winhttp.dll",
    "wininet.dll",
    "winmm.dll",
    "winspool.drv",
    "wintrust.dll",
    "wldap32.dll",
    "ws2_32.dll",
    "wsock32.dll",
    "wtsapi32.dll",
})

WINDOWS_MSVC_CRT_DLLS: tuple[str, ...] = (
    "vcruntime140.dll",
    "vcruntime140_1.dll",
    "msvcp140.dll",
)

WINDOWS_MSVC_CRT_SET: frozenset[str] = frozenset({
    "vcruntime140.dll",
    "vcruntime140_1.dll",
    "msvcp140.dll",
    "msvcp140_1.dll",
    "msvcp140_2.dll",
    "concrt140.dll",
})

WINDOWS_PE_SUFFIXES: frozenset[str] = frozenset({".exe", ".dll", ".pyd"})


def _is_windows_system_dll(dll_name: str) -> bool:
    low = dll_name.lower()
    if low in WINDOWS_SYSTEM_DLLS:
        return True
    return low.startswith(("api-ms-win-", "ext-ms-win-"))


def _pe_imported_dlls_from_bytes(data: bytes, label: str = "<memory>") -> list[str]:
    """Parse PE32 / PE32+ Import Directory Table from raw bytes in pure Python.

    Works identically on Windows, macOS, and Linux.
    """
    n = len(data)
    if n < 0x40 or data[:2] != b"MZ":
        raise ValueError(f"Not a valid PE/MZ binary: {label}")

    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset + 24 > n or data[pe_offset : pe_offset + 4] != b"PE\x00\x00":
        raise ValueError(f"Invalid PE signature in {label}")

    _machine, num_sections, _ts, _sym, _nsym, opt_hdr_size, _chars = struct.unpack_from(
        "<HHIIIHH", data, pe_offset + 4
    )
    opt_offset = pe_offset + 24
    sec_offset = opt_offset + opt_hdr_size
    if opt_offset + 2 > n or sec_offset > n:
        raise ValueError(f"Truncated PE optional header in {label}")

    opt_magic = struct.unpack_from("<H", data, opt_offset)[0]
    if opt_magic == 0x10B:  # PE32
        rva_count_off = opt_offset + 92
        dd_offset = opt_offset + 96
    elif opt_magic == 0x20B:  # PE32+
        rva_count_off = opt_offset + 108
        dd_offset = opt_offset + 112
    else:
        raise ValueError(f"Unsupported PE optional header magic 0x{opt_magic:04x} in {label}")

    if rva_count_off + 4 > n:
        return []
    num_rva_and_sizes = struct.unpack_from("<I", data, rva_count_off)[0]
    if num_rva_and_sizes < 2 or dd_offset + 16 > n:
        return []

    # Data Directory index 1 = Import Table
    import_rva, _import_size = struct.unpack_from("<II", data, dd_offset + 8)
    if import_rva == 0:
        return []

    sections: list[tuple[int, int, int, int]] = []
    for i in range(num_sections):
        s_off = sec_offset + i * 40
        if s_off + 40 > n:
            break
        virt_size, virt_addr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, s_off + 8)
        sections.append((virt_addr, max(virt_size, raw_size), raw_size, raw_ptr))

    def rva_to_offset(rva: int) -> int | None:
        for virt_addr, span, raw_size, raw_ptr in sections:
            if virt_addr <= rva < virt_addr + span:
                delta = rva - virt_addr
                if delta < raw_size and raw_ptr + delta < n:
                    return raw_ptr + delta
                return None
        first_va = min((s[0] for s in sections), default=n)
        if rva < first_va and rva < n:
            return rva
        return None

    desc_off = rva_to_offset(import_rva)
    if desc_off is None:
        return []

    dlls: list[str] = []
    seen_low: set[str] = set()
    while desc_off + 20 <= n:
        orig_first_thunk, time_date_stamp, forwarder_chain, name_rva, first_thunk = struct.unpack_from(
            "<IIIII", data, desc_off
        )
        if (orig_first_thunk | time_date_stamp | forwarder_chain | name_rva | first_thunk) == 0:
            break
        if name_rva != 0:
            name_off = rva_to_offset(name_rva)
            if name_off is not None:
                nul_idx = data.find(b"\x00", name_off)
                if nul_idx > name_off:
                    dll_name = data[name_off:nul_idx].decode("ascii", errors="replace").strip()
                    if dll_name and dll_name.lower() not in seen_low:
                        seen_low.add(dll_name.lower())
                        dlls.append(dll_name)
        desc_off += 20

    return dlls


def _pe_imported_dlls_pure_python(pe_path: Path) -> list[str]:
    """Parse PE32 / PE32+ Import Directory Table in pure Python (no objdump/llvm-objdump needed).

    Works identically on Windows, macOS, and Linux.
    """
    return _pe_imported_dlls_from_bytes(pe_path.read_bytes(), str(pe_path))


def _pe_imported_dlls(pe_path: Path, objdump_bin: Path | None = None) -> list[str]:
    del objdump_bin  # Pure-Python PE parser replaces objdump/llvm-objdump
    return _pe_imported_dlls_pure_python(pe_path)


def copy_windows_sibling_dlls(src_dir: Path, dst_dir: Path) -> list[Path]:
    """Copy any sibling *.dll files from src_dir into dst_dir."""
    copied: list[Path] = []
    if not src_dir.is_dir():
        return copied
    for dll in sorted(src_dir.iterdir()):
        if dll.is_file() and not dll.is_symlink() and dll.suffix.lower() == ".dll":
            dst = dst_dir / dll.name
            if not dst.exists():
                copy_file_clean(dll, dst)
                copied.append(dst)
    return copied


def _discover_msvc_crt_dirs() -> list[Path]:
    """Discover MSVC x64 CRT redist directories (plus host Python & System32 fallback) on Windows."""
    dirs: list[Path] = []
    if sys.platform != "win32":
        return dirs

    vs_roots = (
        Path("C:/Program Files/Microsoft Visual Studio"),
        Path("C:/Program Files (x86)/Microsoft Visual Studio"),
    )
    vs_candidates: list[Path] = []
    for vs_root in vs_roots:
        if not vs_root.is_dir():
            continue
        for pat in (
            "*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT",
            "*/*/VC/Redist/MSVC/*/onecore/x64/Microsoft.VC*.CRT",
        ):
            for match in vs_root.glob(pat):
                if match.is_dir():
                    vs_candidates.append(match)
    # Prefer newest Visual Studio / MSVC redist version first
    for d in sorted(vs_candidates, reverse=True):
        if d not in dirs:
            dirs.append(d)

    host_py_dir = Path(sys.executable).resolve().parent
    if host_py_dir.is_dir() and host_py_dir not in dirs:
        dirs.append(host_py_dir)

    sys32 = Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32"
    if sys32.is_dir() and sys32 not in dirs:
        dirs.append(sys32)
    return dirs


def _select_windows_dll_search_dirs(
    pe_imports: list[str],
    extra_search_dirs: list[Path],
    msvc_dirs: list[Path],
    python_dir: Path | None,
) -> list[Path]:
    """Order Windows DLL search directories matching the PE binary's CRT flavor."""
    imp_low = {d.lower() for d in pe_imports}
    uses_ucrt = "ucrtbase.dll" in imp_low or any(d.startswith("api-ms-win-crt-") for d in imp_low)
    uses_msvcrt = "msvcrt.dll" in imp_low and not uses_ucrt

    ucrt_bin = Path("C:/msys64/ucrt64/bin")
    mingw_bin = Path("C:/msys64/mingw64/bin")
    msys_usr_bin = Path("C:/msys64/usr/bin")

    if uses_ucrt:
        msys_ordered = [ucrt_bin, mingw_bin, msys_usr_bin]
    elif uses_msvcrt:
        msys_ordered = [mingw_bin, ucrt_bin, msys_usr_bin]
    else:
        msys_ordered = [mingw_bin, ucrt_bin, msys_usr_bin]

    candidates: list[Path] = []
    for d in [
        *extra_search_dirs,
        *( [python_dir] if python_dir is not None else [] ),
        *msys_ordered,
        *msvc_dirs,
    ]:
        if d and d.is_dir() and d not in candidates:
            candidates.append(d)
    return candidates


def _windows_pe_allowed_dll_dirs(pe: Path, kit_stage_dir: Path) -> list[Path]:
    """Return directories searched at runtime when Windows loads `pe` inside the kit."""
    allowed: list[Path] = [pe.parent]
    py_root = kit_stage_dir / "python"
    try:
        rel_to_py = pe.relative_to(py_root)
    except ValueError:
        return allowed

    # Under python/: python.exe dir and python/DLLs are always on the interpreter's DLL path
    for d in (py_root, py_root / "DLLs"):
        if d.is_dir() and d not in allowed:
            allowed.append(d)

    # Under python/Lib/site-packages/<pkg>/...: include delvewheel/package-local .libs / lib dirs
    parts = rel_to_py.parts
    if len(parts) >= 3 and parts[0].lower() == "lib" and parts[1].lower() == "site-packages":
        sp_root = py_root / parts[0] / parts[1]
        pkg_name = parts[2]
        pkg_dir = sp_root / pkg_name
        for extra in (
            pkg_dir / ".libs",
            pkg_dir / "lib",
            pkg_dir / "libs",
            sp_root / f"{pkg_name}.libs",
            sp_root / f"{pkg_name.lower()}.libs",
        ):
            if extra.is_dir() and extra not in allowed:
                allowed.append(extra)
    return allowed


def _find_dll_in_dirs(dll_name: str, search_dirs: list[Path]) -> Path | None:
    target_low = dll_name.lower()
    for sdir in search_dirs:
        if not sdir.is_dir():
            continue
        direct = sdir / dll_name
        if direct.is_file():
            return direct
        try:
            for cand in sdir.iterdir():
                if cand.is_file() and cand.name.lower() == target_low:
                    return cand
        except OSError:
            continue
    return None


def verify_windows_pe_dll_imports(kit_stage_dir: Path, verbose: bool = True) -> None:
    """Strictly verify (read-only, pure-Python PE parser) that every .exe/.dll/.pyd under
    bin/, devkitpro/, AND python/ has all non-system DLLs bundled.
    """
    pe_roots = [
        d for d in (kit_stage_dir / "bin", kit_stage_dir / "devkitpro", kit_stage_dir / "python")
        if d.is_dir()
    ]
    if not pe_roots:
        return

    dir_file_cache: dict[Path, set[str]] = {}

    def names_in_dir(d: Path) -> set[str]:
        cached = dir_file_cache.get(d)
        if cached is None:
            cached = {p.name.lower() for p in d.iterdir() if p.is_file()}
            dir_file_cache[d] = cached
        return cached

    missing: list[str] = []
    checked = 0
    for root in pe_roots:
        for pe in sorted(root.rglob("*")):
            if not (pe.is_file() and not pe.is_symlink() and pe.suffix.lower() in WINDOWS_PE_SUFFIXES):
                continue
            checked += 1
            allowed_dirs = _windows_pe_allowed_dll_dirs(pe, kit_stage_dir)
            available_dlls: set[str] = set()
            for ad in allowed_dirs:
                available_dlls.update(names_in_dir(ad))
            for dll_name in _pe_imported_dlls_pure_python(pe):
                if _is_windows_system_dll(dll_name):
                    continue
                if dll_name.lower() not in available_dlls:
                    rel = pe.relative_to(kit_stage_dir).as_posix()
                    missing.append(f"{rel} -> missing {dll_name}")

    if missing:
        detail = "\n  ".join(missing[:40])
        raise RuntimeError(
            f"Windows DLL import verification failed ({len(missing)} unresolved non-system DLLs):\n  {detail}"
        )
    if verbose:
        print(
            f"  [windows-dll] verified {checked} PE (.exe/.dll/.pyd) file(s) across "
            "bin/, devkitpro/, python/ via pure-Python PE parser: 0 missing DLLs"
        )


def bundle_and_verify_windows_pe_dlls(
    kit_stage_dir: Path,
    extra_search_dirs: list[Path],
    verbose: bool = True,
) -> None:
    """Resolve non-system Windows PE DLL imports across bin/, devkitpro/, AND python/
    (including .pyd extensions and MSVC CRT redist DLLs), matching CRT flavor, and fail if
    any unresolved non-system DLL remains.
    """
    pe_roots = [
        d for d in (kit_stage_dir / "bin", kit_stage_dir / "devkitpro", kit_stage_dir / "python")
        if d.is_dir()
    ]
    if not pe_roots:
        return

    resolved_extra: list[Path] = []
    for d in extra_search_dirs:
        if d and d.is_dir() and d not in resolved_extra:
            resolved_extra.append(d)

    # Include staged devkitPPC libexec dir in search paths automatically
    staged_libexec_base = kit_stage_dir / "devkitpro" / "devkitPPC" / "libexec" / "gcc" / "powerpc-eabi"
    if staged_libexec_base.is_dir():
        for ver_dir in sorted(staged_libexec_base.iterdir()):
            if ver_dir.is_dir() and ver_dir not in resolved_extra:
                resolved_extra.append(ver_dir)

    msvc_dirs = _discover_msvc_crt_dirs()
    py_root = kit_stage_dir / "python" if (kit_stage_dir / "python").is_dir() else None
    copied_count = 0

    # 1. Proactively ensure vcruntime140.dll, vcruntime140_1.dll, msvcp140.dll sit next to python.exe
    if py_root is not None and (py_root / "python.exe").is_file():
        crt_search = _select_windows_dll_search_dirs(["ucrtbase.dll"], resolved_extra, msvc_dirs, py_root)
        existing_py = {p.name.lower() for p in py_root.iterdir() if p.is_file()}
        for crt_name in WINDOWS_MSVC_CRT_DLLS:
            if crt_name in existing_py:
                continue
            found_crt = _find_dll_in_dirs(crt_name, crt_search)
            if found_crt is not None:
                copy_file_clean(found_crt, py_root / found_crt.name)
                existing_py.add(found_crt.name.lower())
                copied_count += 1

    # 2. Transitively copy any missing non-system DLL next to each staged PE (.exe/.dll/.pyd)
    seen_pe: set[Path] = set()
    queue: list[Path] = []
    for root in pe_roots:
        for p in sorted(root.rglob("*")):
            if p.is_file() and not p.is_symlink() and p.suffix.lower() in WINDOWS_PE_SUFFIXES:
                queue.append(p)

    while queue:
        pe = queue.pop(0)
        if pe in seen_pe:
            continue
        seen_pe.add(pe)

        imports = _pe_imported_dlls_pure_python(pe)
        allowed_dirs = _windows_pe_allowed_dll_dirs(pe, kit_stage_dir)
        available: set[str] = set()
        for ad in allowed_dirs:
            available.update(p.name.lower() for p in ad.iterdir() if p.is_file())

        is_under_python = py_root is not None and (pe == py_root or py_root in pe.parents)
        search_dirs = _select_windows_dll_search_dirs(imports, resolved_extra, msvc_dirs, py_root)

        for dll_name in imports:
            if _is_windows_system_dll(dll_name):
                continue
            if dll_name.lower() in available:
                continue
            found_src = _find_dll_in_dirs(dll_name, search_dirs)
            if found_src is not None:
                # Place MSVC CRT DLLs needed by python/ extensions next to python.exe;
                # place bin/ & devkitpro/ DLLs directly next to the importing PE.
                if is_under_python and py_root is not None and dll_name.lower() in WINDOWS_MSVC_CRT_SET:
                    dst_dir = py_root
                else:
                    dst_dir = pe.parent
                dst_dll = dst_dir / found_src.name
                if not dst_dll.exists():
                    copy_file_clean(found_src, dst_dll)
                    copied_count += 1
                    queue.append(dst_dll)
                available.add(found_src.name.lower())

    if verbose and copied_count > 0:
        print(f"  [windows-dll] bundled {copied_count} non-system/CRT DLL(s) via pure-Python PE parser")

    # 3. Strict read-only verification gate across bin/, devkitpro/, AND python/
    verify_windows_pe_dll_imports(kit_stage_dir, verbose=verbose)


# ---------------------------------------------------------------------------
# Linux ELF Shared-Library Relocator & GLIBC Version Gate
# ---------------------------------------------------------------------------

LINUX_BASE_SOS: frozenset[str] = frozenset({
    "libc.so.6",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "ld-linux-x86-64.so.2",
    "ld-linux-aarch64.so.1",
    "libgcc_s.so.1",
})

_ELF_HOST_MACHINES: frozenset[int] = frozenset({
    62,   # EM_X86_64
    183,  # EM_AARCH64
})


def _is_host_elf_bytes(hdr: bytes) -> bool:
    """Return True if raw ELF header bytes are an x86_64/aarch64 executable or shared object."""
    if len(hdr) < 20 or hdr[:4] != b"\x7fELF":
        return False
    ei_data = hdr[5]
    endian = "<" if ei_data == 1 else ">" if ei_data == 2 else ""
    if not endian:
        return False
    e_type, e_machine = struct.unpack_from(f"{endian}HH", hdr, 16)
    return e_type in (2, 3) and e_machine in _ELF_HOST_MACHINES


def _is_host_elf_file(path: Path) -> bool:
    """Return True for x86_64/aarch64 ELF executables and shared objects (excludes PPC Cafe OS ELFs)."""
    if not path.is_file() or path.is_symlink():
        return False
    try:
        with path.open("rb") as f:
            hdr = f.read(20)
    except OSError:
        return False
    return _is_host_elf_bytes(hdr)


def _linux_elf_needed_and_rpath(elf_path: Path, readelf_bin: str) -> tuple[bool, list[str], list[str]]:
    """Parse `readelf -d` -> (is_dynamic, needed_sonames, rpaths)."""
    r = subprocess.run([readelf_bin, "-d", str(elf_path)], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"readelf -d failed on {elf_path}: {r.stderr.strip()}")
    if "There is no dynamic section in this file" in r.stdout or not r.stdout.strip():
        return False, [], []

    needed: list[str] = []
    rpaths: list[str] = []
    for line in r.stdout.splitlines():
        m_need = re.search(r"\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]", line)
        if m_need:
            needed.append(m_need.group(1))
            continue
        m_rp = re.search(r"\((?:RPATH|RUNPATH)\)\s+Library (?:rpath|runpath):\s+\[([^\]]*)\]", line)
        if m_rp:
            for item in m_rp.group(1).split(":"):
                if item:
                    rpaths.append(item)
    return True, needed, rpaths


def _linux_elf_max_glibc(elf_path: Path, readelf_bin: str) -> tuple[tuple[int, ...] | None, list[str]]:
    """Return (max_glibc_version_tuple_or_None, sample_symbols) via `readelf -Ws` + `readelf -V`."""
    max_ver: tuple[int, ...] | None = None
    max_syms: list[str] = []

    r_ws = subprocess.run([readelf_bin, "-Ws", "--wide", str(elf_path)], capture_output=True, text=True)
    if r_ws.returncode == 0:
        for line in r_ws.stdout.splitlines():
            for m in re.finditer(r"(\S+)@+GLIBC_(\d+(?:\.\d+)+)", line):
                sym = m.group(1)
                ver = _parse_version_tuple(m.group(2))
                if max_ver is None or _version_gt(ver, max_ver):
                    max_ver = ver
                    max_syms = [f"{sym}@GLIBC_{m.group(2)}"]
                elif ver == max_ver and len(max_syms) < 5:
                    tag = f"{sym}@GLIBC_{m.group(2)}"
                    if tag not in max_syms:
                        max_syms.append(tag)

    r_v = subprocess.run([readelf_bin, "-V", str(elf_path)], capture_output=True, text=True)
    if r_v.returncode == 0:
        for m in re.finditer(r"Name:\s*GLIBC_(\d+(?:\.\d+)+)", r_v.stdout):
            ver = _parse_version_tuple(m.group(1))
            if max_ver is None or _version_gt(ver, max_ver):
                max_ver = ver
                max_syms = [f"GLIBC_{m.group(1)}"]

    return max_ver, max_syms


def _linux_resolve_so(
    soname: str,
    elf_path: Path,
    extra_search_dirs: list[Path],
) -> Path | None:
    """Resolve a Linux shared library soname via extra_search_dirs, ldd, and standard system dirs."""
    search_dirs = [
        *extra_search_dirs,
        elf_path.parent,
        Path("/usr/lib/x86_64-linux-gnu"),
        Path("/lib/x86_64-linux-gnu"),
        Path("/usr/lib/aarch64-linux-gnu"),
        Path("/lib/aarch64-linux-gnu"),
        Path("/usr/lib64"),
        Path("/usr/lib"),
    ]
    for sdir in search_dirs:
        if not sdir.is_dir():
            continue
        cand = sdir / soname
        if cand.is_file():
            return cand.resolve()

    ldd_bin = shutil.which("ldd")
    if ldd_bin:
        env = os.environ.copy()
        ld_paths = [str(d) for d in [elf_path.parent, *extra_search_dirs] if d.is_dir()]
        if env.get("LD_LIBRARY_PATH"):
            ld_paths.append(env["LD_LIBRARY_PATH"])
        if ld_paths:
            env["LD_LIBRARY_PATH"] = ":".join(ld_paths)
        r = subprocess.run([ldd_bin, str(elf_path)], capture_output=True, text=True, env=env)
        for line in r.stdout.splitlines():
            m = re.match(r"^\s*(\S+)\s*=>\s*(\S+)\s+\(0x", line)
            if m and m.group(1) == soname:
                p = Path(m.group(2))
                if p.is_file():
                    return p.resolve()
    return None


def bundle_and_verify_linux_elf_deps(
    kit_stage_dir: Path,
    extra_search_dirs: list[Path],
    *,
    max_glibc_str: str = DEFAULT_LINUX_MAX_GLIBC,
    verbose: bool = True,
) -> dict[str, object]:
    """On Linux, bundle non-base .so dependencies for bin/ & devkitpro/, patch RPATH to '$ORIGIN'
    via patchelf, and verify all host ELFs in bin/ & devkitpro/ are STATIC or <= max GLIBC.
    """
    readelf_bin = shutil.which("readelf")
    patchelf_bin = shutil.which("patchelf")
    if not readelf_bin:
        if sys.platform.startswith("linux"):
            raise FileNotFoundError("Linux ELF verification gate requires `readelf` (binutils)")
        return {}
    if sys.platform.startswith("linux") and not patchelf_bin:
        raise FileNotFoundError("Linux ELF relocation gate requires `patchelf` (`apt-get install -y patchelf`)")

    elf_roots = [d for d in (kit_stage_dir / "bin", kit_stage_dir / "devkitpro") if d.is_dir()]
    if not elf_roots:
        return {}

    search_dirs = [d.resolve() for d in extra_search_dirs if d and d.is_dir()]
    copied_count = 0
    patched_count = 0

    seen_elf: set[Path] = set()
    queue: list[Path] = []
    for root in elf_roots:
        for p in sorted(root.rglob("*")):
            if _is_host_elf_file(p):
                queue.append(p)

    while queue:
        elf = queue.pop(0)
        if elf in seen_elf:
            continue
        seen_elf.add(elf)

        is_dyn, needed, rpaths = _linux_elf_needed_and_rpath(elf, readelf_bin)
        if not is_dyn:
            continue

        non_base_needed = [so for so in needed if so not in LINUX_BASE_SOS]
        for soname in non_base_needed:
            dst_so = elf.parent / soname
            if not dst_so.exists():
                found_so = _linux_resolve_so(soname, elf, search_dirs)
                if found_so is None:
                    raise FileNotFoundError(
                        f"Missing non-base Linux shared library '{soname}' required by {elf} "
                        f"(pass --linux-lib-dir if located in a container/custom prefix)"
                    )
                shutil.copy2(found_so, dst_so)
                dst_so.chmod(0o755)
                copied_count += 1
            if dst_so not in seen_elf:
                queue.append(dst_so)

        has_non_origin_rpath = any(rp != "$ORIGIN" and not rp.startswith("$ORIGIN/") for rp in rpaths)
        needs_origin = bool(non_base_needed) and ("$ORIGIN" not in rpaths)
        if patchelf_bin and (needs_origin or has_non_origin_rpath):
            elf.chmod(elf.stat().st_mode | stat.S_IWUSR)
            if non_base_needed:
                subprocess.run([patchelf_bin, "--set-rpath", "$ORIGIN", str(elf)], check=True, capture_output=True, text=True)
            else:
                subprocess.run([patchelf_bin, "--remove-rpath", str(elf)], check=True, capture_output=True, text=True)
            patched_count += 1

    # Strict read-only verification pass across bin/ & devkitpro/
    max_allowed = _parse_version_tuple(max_glibc_str)
    dep_errors: list[str] = []
    glibc_errors: list[str] = []
    static_count = 0
    dynamic_count = 0
    overall_max_glibc: tuple[int, ...] | None = None
    overall_max_file = ""

    for root in elf_roots:
        for elf in sorted(root.rglob("*")):
            if not _is_host_elf_file(elf):
                continue
            rel = elf.relative_to(kit_stage_dir).as_posix()
            is_dyn, needed, rpaths = _linux_elf_needed_and_rpath(elf, readelf_bin)
            max_ver, max_syms = _linux_elf_max_glibc(elf, readelf_bin)

            if (not is_dyn or (not needed and not rpaths)) and max_ver is None:
                static_count += 1
                continue

            dynamic_count += 1
            for soname in needed:
                if soname in LINUX_BASE_SOS:
                    continue
                if not (elf.parent / soname).is_file():
                    dep_errors.append(f"{rel}: missing bundled non-base library {soname}")
                elif "$ORIGIN" not in rpaths:
                    dep_errors.append(f"{rel}: bundles {soname} but lacks '$ORIGIN' RPATH/RUNPATH (got {rpaths})")

            for rp in rpaths:
                if rp != "$ORIGIN" and not rp.startswith("$ORIGIN/"):
                    dep_errors.append(f"{rel}: unsafe absolute/non-$ORIGIN RPATH '{rp}'")

            if max_ver is not None:
                if overall_max_glibc is None or _version_gt(max_ver, overall_max_glibc):
                    overall_max_glibc = max_ver
                    overall_max_file = rel
                if _version_gt(max_ver, max_allowed):
                    sym_note = f" ({', '.join(max_syms[:3])})" if max_syms else ""
                    glibc_errors.append(
                        f"{rel}: GLIBC_{_format_version_tuple(max_ver)} > {max_glibc_str}{sym_note}"
                    )

    if verbose:
        max_desc = (
            f"GLIBC_{_format_version_tuple(overall_max_glibc)} ({overall_max_file})"
            if overall_max_glibc is not None
            else "STATIC"
        )
        print(
            f"  [linux-elf] verified {static_count + dynamic_count} ELF(s) "
            f"(static={static_count}, dynamic={dynamic_count}, bundled_so={copied_count}, "
            f"patchelf={patched_count}, max={max_desc})"
        )

    errors: list[str] = []
    if dep_errors:
        errors.append(
            f"Linux ELF dependency/RPATH verification failed ({len(dep_errors)} issue(s)):\n  "
            + "\n  ".join(dep_errors[:30])
        )
    if glibc_errors:
        errors.append(
            f"Linux ELF GLIBC compatibility gate failed (max allowed GLIBC_{max_glibc_str}, "
            f"{len(glibc_errors)} violation(s)):\n  "
            + "\n  ".join(glibc_errors[:30])
        )
    if errors:
        raise RuntimeError("\n".join(errors))

    return {
        "staticCount": static_count,
        "dynamicCount": dynamic_count,
        "bundledSoCount": copied_count,
        "maxGlibc": _format_version_tuple(overall_max_glibc) if overall_max_glibc else "STATIC",
        "maxGlibcFile": overall_max_file,
    }


# ---------------------------------------------------------------------------
# Bundled Standalone Python Scrubber & Isolated Smoke-Import Verification
# ---------------------------------------------------------------------------

PYTHON_SCRUB_BIN_GLOBS: tuple[str, ...] = (
    "pip",
    "pip3",
    "pip3.*",
    "pip*",
    "f2py",
    "f2py3*",
    "numpy-config",
    "cstool",
    "wheel",
    "wheel*",
    "pydoc*",
    "idle*",
    "2to3*",
)

PYTHON_SCRUB_STDLIB_DIRS: tuple[str, ...] = (
    "ensurepip",
    "idlelib",
    "tkinter",
    "turtledemo",
    "test",
)


def scrub_staged_python(py_dst: Path, target_os: str, verbose: bool = True) -> dict[str, int]:
    """Strip non-relocatable CLI wrappers, bloat stdlib packages, pip, direct_url.json,
    and __pycache__ from staged python/, and rewrite Unix shebangs in python/bin/.
    """
    removed_dirs = 0
    removed_files = 0
    rewritten_shebangs = 0

    def rm_tree(p: Path) -> None:
        nonlocal removed_dirs
        if p.is_symlink():
            p.unlink()
            removed_dirs += 1
        elif p.is_dir():
            shutil.rmtree(p)
            removed_dirs += 1

    def rm_file(p: Path) -> None:
        nonlocal removed_files
        if p.is_symlink() or p.is_file():
            p.unlink()
            removed_files += 1

    # 1. Strip Windows Scripts/ wrapper directory (contains hard-coded build paths)
    rm_tree(py_dst / "Scripts")

    # 2. Strip Unix CLI wrapper bloat from python/bin/
    bin_dir = py_dst / "bin"
    if bin_dir.is_dir():
        for entry in list(bin_dir.iterdir()):
            name_low = entry.name.lower()
            if any(fnmatch.fnmatch(name_low, pat.lower()) for pat in PYTHON_SCRUB_BIN_GLOBS):
                if entry.is_dir() and not entry.is_symlink():
                    rm_tree(entry)
                else:
                    rm_file(entry)

    # 3. Strip bloat stdlib dirs (ensurepip, idlelib, tkinter, turtledemo, test), pip, & _tkinter
    stdlib_roots: list[Path] = []
    if (py_dst / "Lib").is_dir():
        stdlib_roots.append(py_dst / "Lib")
    if (py_dst / "lib").is_dir():
        for sub in sorted((py_dst / "lib").glob("python3*")):
            if sub.is_dir() and not sub.is_symlink():
                stdlib_roots.append(sub)

    for stdlib in stdlib_roots:
        for dname in PYTHON_SCRUB_STDLIB_DIRS:
            rm_tree(stdlib / dname)
        sp = stdlib / "site-packages"
        if sp.is_dir():
            for pip_entry in list(sp.iterdir()):
                low = pip_entry.name.lower()
                if low == "pip" or low.startswith("pip-") and low.endswith(".dist-info"):
                    if pip_entry.is_dir() and not pip_entry.is_symlink():
                        rm_tree(pip_entry)
                    else:
                        rm_file(pip_entry)
        lib_dynload = stdlib / "lib-dynload"
        if lib_dynload.is_dir():
            for tk_so in list(lib_dynload.glob("_tkinter*")):
                rm_file(tk_so)

    dlls_dir = py_dst / "DLLs"
    if dlls_dir.is_dir():
        for tk_pyd in list(dlls_dir.glob("_tkinter*")):
            rm_file(tk_pyd)
    if (py_dst / "tcl").is_dir():
        rm_tree(py_dst / "tcl")

    # 4. Strip *.dist-info/direct_url.json, __pycache__, *.pyc, *.pyo, macOS junk anywhere under python/
    for p in sorted(py_dst.rglob("*"), reverse=True):
        if p.is_symlink():
            continue
        if p.is_dir() and p.name == "__pycache__":
            rm_tree(p)
        elif p.is_file():
            if p.name in (".DS_Store", "direct_url.json") and (
                p.name == ".DS_Store" or p.parent.name.endswith(".dist-info")
            ):
                rm_file(p)
            elif p.suffix.lower() in (".pyc", ".pyo") or p.name.startswith("._"):
                rm_file(p)

    # 5. Rewrite any remaining Unix script shebangs in python/bin/ to #!/usr/bin/env python3
    if target_os != "windows" and bin_dir.is_dir():
        for entry in sorted(bin_dir.iterdir()):
            if not entry.is_file() or entry.is_symlink():
                continue
            try:
                raw = entry.read_bytes()
            except OSError:
                continue
            if not raw.startswith(b"#!"):
                continue
            nl = raw.find(b"\n")
            first_line = raw[:nl] if nl >= 0 else raw
            rest = raw[nl + 1 :] if nl >= 0 else b""
            # Rewrite absolute / python-referencing shebangs (leave #!/bin/sh intact)
            if first_line == b"#!/usr/bin/env python3":
                continue
            if b"python" in first_line.lower() or (
                first_line.startswith(b"#!/")
                and not first_line.startswith((b"#!/bin/sh", b"#!/usr/bin/env "))
            ):
                entry.write_bytes(b"#!/usr/bin/env python3\n" + rest)
                ensure_executable(entry)
                rewritten_shebangs += 1

    if verbose:
        print(
            f"  [python-scrub] removed {removed_dirs} dir(s), {removed_files} file(s); "
            f"rewrote {rewritten_shebangs} Unix shebang(s)"
        )
    return {
        "removedDirs": removed_dirs,
        "removedFiles": removed_files,
        "rewrittenShebangs": rewritten_shebangs,
    }


def smoke_test_staged_python(py_dst: Path, target_os: str, verbose: bool = True) -> None:
    """Run mandatory isolated smoke-import check on staged python/ when host OS == target OS."""
    if target_os == "windows":
        py_bin = py_dst / "python.exe"
    else:
        py_bin = py_dst / "bin" / "python3"
        if not py_bin.is_file():
            py_bin = py_dst / "bin" / "python"

    if not py_bin.is_file():
        raise FileNotFoundError(f"Staged standalone Python executable not found: {py_bin}")

    env = os.environ.copy()
    for var in (
        "PYTHONPATH",
        "PYTHONHOME",
        "VIRTUAL_ENV",
        "CONDA_PREFIX",
        "CONDA_DEFAULT_ENV",
        "PYTHONSTARTUP",
        "PYTHONUSERBASE",
        "PIP_CONFIG_FILE",
    ):
        env.pop(var, None)
    env["PYTHONNOUSERSITE"] = "1"
    env["PYTHONDONTWRITEBYTECODE"] = "1"

    smoke_code = (
        "import sys, unicorn, etcpak, lz4.block, numpy, PIL.Image, zstandard; "
        "assert sys.version_info >= (3, 10), f'Python >= 3.10 required, got {sys.version_info}'; "
        "print('SMOKE OK:', sys.version.split()[0])"
    )
    r = subprocess.run(
        [str(py_bin), "-s", "-c", smoke_code],
        env=env,
        capture_output=True,
        text=True,
    )
    if r.returncode != 0:
        raise RuntimeError(
            f"Staged standalone Python smoke-import check FAILED (exit {r.returncode})!\n"
            f"  python: {py_bin}\n"
            f"  stdout: {r.stdout.strip()}\n"
            f"  stderr: {r.stderr.strip()}"
        )

    # Ensure zero bytecode caches were created by the smoke check
    for p in sorted(py_dst.rglob("*"), reverse=True):
        if p.is_symlink():
            continue
        if p.is_dir() and p.name == "__pycache__":
            shutil.rmtree(p)
        elif p.is_file() and p.suffix.lower() in (".pyc", ".pyo"):
            p.unlink()

    if verbose:
        print(f"  [python-smoke] isolated import check passed: {r.stdout.strip()}")


# ---------------------------------------------------------------------------
# Minimal Relocatable devkitPPC Subsetter
# ---------------------------------------------------------------------------


def find_gcc_version_dir(devkitppc_dir: Path) -> str:
    base = devkitppc_dir / "libexec" / "gcc" / "powerpc-eabi"
    if not base.is_dir():
        raise FileNotFoundError(f"Missing devkitPPC libexec directory: {base}")
    versions = sorted(p.name for p in base.iterdir() if p.is_dir() and not p.name.startswith("."))
    if not versions:
        raise FileNotFoundError(f"No GCC version directory found under {base}")
    return versions[-1]


def collect_minimal_devkitpro_plan(
    devkitpro_dir: Path,
    target_os: str,
    use_symlinks: bool,
) -> tuple[list[tuple[Path, str, bool]], list[tuple[str, str]]]:
    """Compute the exact minimal relocatable subset of devkitPro needed by rpl_pack.py.

    Returns:
      - files_to_copy: list of (src_path, rel_dst_posix, is_executable)
      - symlinks_to_create: list of (rel_dst_posix, link_target)
    """
    ppc = devkitpro_dir / "devkitPPC"
    gcc_ver = find_gcc_version_dir(ppc)
    files: list[tuple[Path, str, bool]] = []
    symlinks: list[tuple[str, str]] = []

    def add_file(src: Path, rel_dst: str, executable: bool = False) -> None:
        if not src.is_file():
            raise FileNotFoundError(f"Missing required devkitPro file: {src}")
        files.append((src, rel_dst, executable))

    def add_tree(src_dir: Path, rel_prefix: str, exclude_top_dirs: set[str] | None = None) -> None:
        if not src_dir.is_dir():
            raise FileNotFoundError(f"Missing required devkitPro directory: {src_dir}")
        exclude_top_dirs = exclude_top_dirs or set()
        for p in sorted(src_dir.rglob("*")):
            rel_sub = p.relative_to(src_dir)
            if rel_sub.parts and rel_sub.parts[0] in exclude_top_dirs:
                continue
            if p.name == ".DS_Store" or p.name.startswith("._"):
                continue
            if p.is_file() and not p.is_symlink():
                rel_dst = f"{rel_prefix}/{rel_sub.as_posix()}"
                files.append((p, rel_dst, False))

    # 1. devkitPro Wii U RPL tools (elf2rpl, rplexportgen, rplimportgen, readrpl) + sibling DLLs on Windows
    tools_bin_src = devkitpro_dir / "tools" / "bin"
    for tool in DEVKITPRO_TOOLS_BIN:
        name = exe_name(tool, target_os)
        add_file(tools_bin_src / name, f"tools/bin/{name}", executable=True)
    if target_os == "windows" and tools_bin_src.is_dir():
        for dll in sorted(tools_bin_src.glob("*.dll")):
            if dll.is_file() and not dll.is_symlink():
                add_file(dll, f"tools/bin/{dll.name}")

    # 2. WUT linker script (wut/share/wut.ld)
    add_file(devkitpro_dir / "wut" / "share" / "wut.ld", "wut/share/wut.ld")

    # 3. devkitPPC frontend / binutils + sibling DLLs on Windows
    ppc_bin_src = ppc / "bin"
    for tool in DEVKITPPC_BIN_TOOLS:
        name = exe_name(tool, target_os)
        add_file(ppc_bin_src / name, f"devkitPPC/bin/{name}", executable=True)
    if target_os == "windows" and ppc_bin_src.is_dir():
        for dll in sorted(ppc_bin_src.glob("*.dll")):
            if dll.is_file() and not dll.is_symlink():
                add_file(dll, f"devkitPPC/bin/{dll.name}")

    # 4. Internal powerpc-eabi/bin/{as, ld} searched by gcc/collect2
    for short, full in (("as", "powerpc-eabi-as"), ("ld", "powerpc-eabi-ld")):
        short_exe = exe_name(short, target_os)
        full_exe = exe_name(full, target_os)
        rel_dst = f"devkitPPC/powerpc-eabi/bin/{short_exe}"
        if use_symlinks and target_os != "windows":
            symlinks.append((rel_dst, f"../../bin/{full_exe}"))
        else:
            add_file(ppc_bin_src / full_exe, rel_dst, executable=True)
    if target_os == "windows" and ppc_bin_src.is_dir():
        for dll in sorted(ppc_bin_src.glob("*.dll")):
            if dll.is_file() and not dll.is_symlink():
                add_file(dll, f"devkitPPC/powerpc-eabi/bin/{dll.name}")

    # 5. GCC C compiler core (cc1, collect2) + linker plugin (liblto_plugin.{so,dll,dylib}) + Windows DLLs
    libexec_src = ppc / "libexec" / "gcc" / "powerpc-eabi" / gcc_ver
    libexec_rel = f"devkitPPC/libexec/gcc/powerpc-eabi/{gcc_ver}"
    for tool in DEVKITPPC_LIBEXEC_TOOLS:
        name = exe_name(tool, target_os)
        add_file(libexec_src / name, f"{libexec_rel}/{name}", executable=True)

    lto_plugins = sorted(
        p for p in libexec_src.glob("liblto_plugin.*")
        if p.is_file() and p.suffix not in (".la", ".a")
    )
    if not lto_plugins:
        raise FileNotFoundError(
            f"Missing GCC linker plugin liblto_plugin.* in {libexec_src} (required by -fuse-linker-plugin)"
        )
    added_libexec_names: set[str] = set()
    for plugin in lto_plugins:
        add_file(plugin, f"{libexec_rel}/{plugin.name}", executable=True)
        added_libexec_names.add(plugin.name.lower())
    if target_os == "windows":
        for dll_dir in (libexec_src, ppc_bin_src):
            if dll_dir.is_dir():
                for dll in sorted(dll_dir.glob("*.dll")):
                    if dll.is_file() and not dll.is_symlink() and dll.name.lower() not in added_libexec_names:
                        add_file(dll, f"{libexec_rel}/{dll.name}")
                        added_libexec_names.add(dll.name.lower())

    # 6. GCC target library + compiler-private C headers (libgcc.a, include/, include-fixed/)
    libgcc_src = ppc / "lib" / "gcc" / "powerpc-eabi" / gcc_ver
    libgcc_rel = f"devkitPPC/lib/gcc/powerpc-eabi/{gcc_ver}"
    add_file(libgcc_src / "libgcc.a", f"{libgcc_rel}/libgcc.a")
    add_tree(libgcc_src / "include", f"{libgcc_rel}/include")
    if (libgcc_src / "include-fixed").is_dir():
        add_tree(libgcc_src / "include-fixed", f"{libgcc_rel}/include-fixed")

    # 7. Newlib C/math/sysbase static libraries (libc.a, libm.a, libsysbase.a)
    for lib_name in DEVKITPPC_TARGET_LIBS:
        add_file(ppc / "powerpc-eabi" / "lib" / lib_name, f"devkitPPC/powerpc-eabi/lib/{lib_name}")

    # 8. Newlib C headers (explicitly excluding 15+ MiB C++ STL headers in include/c++/)
    add_tree(
        ppc / "powerpc-eabi" / "include",
        "devkitPPC/powerpc-eabi/include",
        exclude_top_dirs={"c++"},
    )

    # 9. Open-source license notices (compact ~136 KiB, if present)
    licenses_dir = devkitpro_dir / "licenses"
    if licenses_dir.is_dir():
        for lic_pkg in ("devkitPPC", "wut", "wut-tools", "newlib", "gcc", "binutils"):
            p = licenses_dir / lic_pkg
            if p.is_dir():
                add_tree(p, f"licenses/{lic_pkg}")
            elif p.is_file():
                add_file(p, f"licenses/{lic_pkg}")

    return files, symlinks


def stage_minimal_devkitpro(
    devkitpro_dir: Path,
    dst_root: Path,
    target_os: str,
    use_symlinks: bool,
) -> tuple[int, int]:
    """Copy minimal relocatable devkitPPC + WUT tools subset into dst_root.

    Returns (file_count, total_uncompressed_bytes).
    """
    files, symlinks = collect_minimal_devkitpro_plan(devkitpro_dir, target_os, use_symlinks)
    total_bytes = 0
    for src, rel_dst, is_exec in files:
        dst = dst_root / rel_dst
        copy_file_clean(src, dst, executable=is_exec)
        total_bytes += src.stat().st_size

    for rel_dst, link_target in symlinks:
        dst = dst_root / rel_dst
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists() or dst.is_symlink():
            dst.unlink()
        os.symlink(link_target, dst)

    return len(files) + len(symlinks), total_bytes


def print_devkitpro_estimate(devkitpro_dir: Path, target_os: str, use_symlinks: bool) -> None:
    files, symlinks = collect_minimal_devkitpro_plan(devkitpro_dir, target_os, use_symlinks)
    by_group: dict[str, int] = {}
    total_bytes = 0
    for src, rel_dst, _ in files:
        sz = src.stat().st_size
        total_bytes += sz
        parts = rel_dst.split("/")
        group = "/".join(parts[:2]) if len(parts) >= 2 else parts[0]
        by_group[group] = by_group.get(group, 0) + sz

    print(f"Minimal relocatable devkitPro subset from: {devkitpro_dir}")
    print(f"  Target OS: {target_os} | symlinks={use_symlinks} | files={len(files)} | symlinks={len(symlinks)}")
    for grp, sz in sorted(by_group.items(), key=lambda kv: kv[1], reverse=True):
        print(f"    {sz / 1048576.0:6.2f} MiB  {grp}")
    print(f"  TOTAL uncompressed: {total_bytes:,} B ({format_mib(total_bytes)})")


# ---------------------------------------------------------------------------
# Clean-Room Security Audit Engine
# ---------------------------------------------------------------------------


def _check_forbidden_filename(rel_posix: str, report: AuditReport) -> None:
    base = Path(rel_posix).name
    base_lower = base.lower()

    if base_lower in FORBIDDEN_EXACT_NAMES:
        report.findings.append(
            AuditFinding("ERROR", rel_posix, "forbidden-filename", f"Forbidden Nintendo/secret filename: {base}")
        )
        return

    for pat in FORBIDDEN_GLOB_PATTERNS:
        if fnmatch.fnmatch(base_lower, pat.lower()):
            report.findings.append(
                AuditFinding("ERROR", rel_posix, "forbidden-glob", f"Filename matches forbidden pattern {pat!r}: {base}")
            )
            return

    if base_lower.endswith((".rpx", ".rpl")) and base_lower not in ALLOWED_RPX_RPL_NAMES:
        report.findings.append(
            AuditFinding(
                "ERROR",
                rel_posix,
                "unauthorized-rpl",
                f"Only {sorted(ALLOWED_RPX_RPL_NAMES)} are permitted; found {base}",
            )
        )

    # Templates directory must contain ONLY app.xml, cos.xml, meta.xml
    # Strictly scoped to top-level templates/ or runtime_pack/templates/ (not upstream python/ packages)
    parts = Path(rel_posix).parts
    tpl_rel = ""
    if parts and parts[0] == "templates" and len(parts) > 1:
        tpl_rel = "/".join(parts[1:])
    elif len(parts) > 2 and parts[:2] == ("runtime_pack", "templates"):
        tpl_rel = "/".join(parts[2:])
    if tpl_rel and tpl_rel not in ALLOWED_TEMPLATE_XMLS:
        report.findings.append(
            AuditFinding(
                "ERROR",
                rel_posix,
                "unauthorized-template",
                f"Only {list(ALLOWED_TEMPLATE_XMLS)} are allowed in templates/; found {tpl_rel}",
            )
        )


def _audit_file_content(rel_posix: str, data: bytes, report: AuditReport) -> None:
    # 1. Forbidden Nintendo container magics at byte offset 0
    for magic, desc in FORBIDDEN_FILE_MAGICS:
        if data.startswith(magic):
            report.findings.append(
                AuditFinding("ERROR", rel_posix, "forbidden-magic", f"Starts with {desc} magic {magic!r}")
            )

    # 2. Address list strict hex-only check & clean-room shader_variants.txt check under data/
    parts = Path(rel_posix).parts
    if len(parts) >= 2 and parts[-2] == "data" and parts[-1] in KIT_DATA_ADDR_FILES:
        if b"\x00" in data:
            report.findings.append(AuditFinding("ERROR", rel_posix, "addr-list-binary", "NUL byte in address list"))
        else:
            try:
                text = data.decode("ascii")
            except UnicodeDecodeError:
                report.findings.append(AuditFinding("ERROR", rel_posix, "addr-list-non-ascii", "Non-ASCII address list"))
                text = ""
            for lineno, line in enumerate(text.splitlines(), 1):
                st = line.strip()
                if st and not st.startswith("#") and not HEX_ADDR_LINE_RE.match(line):
                    report.findings.append(
                        AuditFinding(
                            "ERROR",
                            rel_posix,
                            "addr-list-invalid-line",
                            f"Line {lineno} is not a hex address/comment: {line[:60]!r}",
                        )
                    )
                    break
    elif len(parts) >= 2 and parts[-2] == "data" and parts[-1] == KIT_SHADER_VARIANTS_FILE:
        try:
            _validate_shader_variants_bytes(data, rel_posix)
        except CleanRoomAuditError as exc:
            report.findings.append(AuditFinding("ERROR", rel_posix, "shader-variants-invalid", str(exc)))

    # 3. Text files: strict personal path / identifier scan
    # Always enforce STRICT_PERSONAL_TEXT_PATTERNS everywhere; skip generic /Users/<u/> and
    # C:\Users\<u/> regexes ONLY for upstream bundled python/ stdlib/site-packages.
    ext = Path(rel_posix).suffix.lower()
    if ext in TEXT_AUDIT_EXTENSIONS:
        text = data.decode("utf-8", errors="replace")
        is_bundled_python = bool(parts and parts[0] == "python")
        patterns = STRICT_PERSONAL_TEXT_PATTERNS if is_bundled_python else PERSONAL_TEXT_PATTERNS
        for pat, desc in patterns:
            m = pat.search(text)
            if m:
                lineno = text.count("\n", 0, m.start()) + 1
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        rel_posix,
                        "personal-path",
                        f"Line {lineno}: matched {desc} ({m.group(0)!r})",
                    )
                )
    else:
        # 4. Binary files: scan for explicit personal markers (username, disk name, NCA hashes)
        low = data.lower()
        for needle in PERSONAL_BINARY_NEEDLES:
            if needle.lower() in low:
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        rel_posix,
                        "personal-binary-string",
                        f"Binary contains forbidden personal marker ({needle.decode('utf-8', 'replace')!r})",
                    )
                )


def _audit_kit_structure_and_bins(
    kit_info_bytes: bytes,
    all_file_sizes: dict[str, int],
    bin_files: dict[str, bytes],
    report: AuditReport,
    *,
    bin_disk_paths: dict[str, Path] | None = None,
    macos_max_minos: str = DEFAULT_MACOS_MAX_MINOS,
    linux_max_glibc: str = DEFAULT_LINUX_MAX_GLIBC,
) -> None:
    """Validate Builder Kit structural requirements (data/shader_variants.txt, includes.ffmpeg)
    and native portability of all binaries under bin/ (macOS minos/dylibs, Linux GLIBC/RPATH/static,
    Windows PE DLL imports).
    """
    try:
        kit_info = json.loads(kit_info_bytes.decode("utf-8"))
        if not isinstance(kit_info, dict):
            raise ValueError("kit_info.json root is not a JSON object")
    except Exception as exc:
        report.findings.append(
            AuditFinding("ERROR", "kit_info.json", "invalid-kit-info", f"Malformed kit_info.json: {exc}")
        )
        return

    target_os = str(kit_info.get("os", "")).strip().lower()
    includes = kit_info.get("includes") if isinstance(kit_info.get("includes"), dict) else {}

    # 1. Require clean-room data/shader_variants.txt in every Builder Kit
    sv_rel = f"data/{KIT_SHADER_VARIANTS_FILE}"
    if all_file_sizes.get(sv_rel, 0) <= 0:
        report.findings.append(
            AuditFinding(
                "ERROR",
                sv_rel,
                "missing-shader-variants",
                f"Builder kit is missing required clean-room {sv_rel}",
            )
        )

    # 2. When includes.ffmpeg == true, require bin/ffmpeg(.exe) and bin/ffprobe(.exe)
    if includes.get("ffmpeg") is True:
        for tool_name in ("ffmpeg", "ffprobe"):
            ff_rel = f"bin/{exe_name(tool_name, target_os)}"
            ff_data = bin_files.get(ff_rel)
            if not ff_data:
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        ff_rel,
                        "missing-ffmpeg",
                        f"kit_info.json sets includes.ffmpeg=true, but {ff_rel} is missing or empty",
                    )
                )
                continue
            if target_os == "macos" and not _is_macho_bytes(ff_data):
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        ff_rel,
                        "invalid-ffmpeg-binary",
                        f"{ff_rel} is not a valid macOS Mach-O binary",
                    )
                )
            elif target_os == "linux" and not _is_host_elf_bytes(ff_data):
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        ff_rel,
                        "invalid-ffmpeg-binary",
                        f"{ff_rel} is not a valid Linux x86_64/aarch64 ELF binary",
                    )
                )
            elif target_os == "windows" and ff_data[:2] != b"MZ":
                report.findings.append(
                    AuditFinding(
                        "ERROR",
                        ff_rel,
                        "invalid-ffmpeg-binary",
                        f"{ff_rel} is not a valid Windows PE executable",
                    )
                )

    # 3. Native portability checks across all staged binaries in bin/
    bin_names_exact = {Path(rel).name for rel in bin_files}
    bin_names_lower = {name.lower() for name in bin_names_exact}

    if target_os == "macos":
        max_minos_tuple = _parse_version_tuple(macos_max_minos)
        codesign_bin = shutil.which("codesign") if sys.platform == "darwin" else None
        macho_items = [(rel, data) for rel, data in sorted(bin_files.items()) if _is_macho_bytes(data)]
        with tempfile.TemporaryDirectory(prefix="acnh_audit_macho_") as cs_td:
            cs_td_p = Path(cs_td)
            for idx, (rel, data) in enumerate(macho_items):
                disk_p = bin_disk_paths.get(rel) if bin_disk_paths else None
                if sys.platform == "darwin" and shutil.which("otool") and disk_p is not None and disk_p.is_file():
                    info = _macos_parse_otool_l(disk_p)
                else:
                    info = _macos_parse_macho_bytes(data)

                if codesign_bin:
                    if disk_p is not None and disk_p.is_file():
                        cs_target = disk_p
                    else:
                        cs_target = cs_td_p / f"bin_{idx}_{Path(rel).name}"
                        cs_target.write_bytes(data)
                    cs_ok, cs_err = _macos_verify_codesign(cs_target, codesign_bin)
                    if not cs_ok:
                        report.findings.append(
                            AuditFinding(
                                "ERROR",
                                rel,
                                "macos-codesign",
                                f"codesign --verify --strict failed: {cs_err}",
                            )
                        )

                install_id: str | None = info["install_id"]  # type: ignore[assignment]
                deps: list[str] = list(info["deps"])  # type: ignore[arg-type]
                rpaths: list[str] = list(info["rpaths"])  # type: ignore[arg-type]
                minos_list: list[tuple[int, ...]] = list(info["minos_versions"])  # type: ignore[arg-type]

                if install_id and install_id.startswith(_MACOS_FORBIDDEN_PREFIXES):
                    report.findings.append(
                        AuditFinding("ERROR", rel, "macos-dylib", f"Forbidden LC_ID_DYLIB '{install_id}'")
                    )
                for dep in deps:
                    if dep.startswith(_MACOS_FORBIDDEN_PREFIXES):
                        report.findings.append(
                            AuditFinding("ERROR", rel, "macos-dylib", f"Forbidden non-portable dylib dep '{dep}'")
                        )
                    elif not dep.startswith(("/usr/lib/", "/System/Library/", "@loader_path/", "@executable_path/")):
                        report.findings.append(
                            AuditFinding("ERROR", rel, "macos-dylib", f"Unrelocated dylib dep '{dep}'")
                        )
                    elif dep.startswith(("@loader_path/", "@executable_path/")):
                        dep_rel = dep.split("/", 1)[1]
                        if Path(dep_rel).name not in bin_names_exact:
                            report.findings.append(
                                AuditFinding(
                                    "ERROR",
                                    rel,
                                    "macos-missing-dylib",
                                    f"Relative dylib dep '{dep}' not bundled in bin/",
                                )
                            )
                for rp in rpaths:
                    if rp.startswith(_MACOS_FORBIDDEN_PREFIXES) or not rp.startswith(("@loader_path", "@executable_path")):
                        report.findings.append(
                            AuditFinding("ERROR", rel, "macos-rpath", f"Non-portable LC_RPATH '{rp}'")
                        )
                for mv in minos_list:
                    if _version_gt(mv, max_minos_tuple):
                        report.findings.append(
                            AuditFinding(
                                "ERROR",
                                rel,
                                "macos-minos",
                                f"Mach-O minos {_format_version_tuple(mv)} > {macos_max_minos}",
                            )
                        )

    elif target_os == "windows":
        for rel, data in sorted(bin_files.items()):
            if Path(rel).suffix.lower() not in WINDOWS_PE_SUFFIXES:
                continue
            try:
                imports = _pe_imported_dlls_from_bytes(data, rel)
            except ValueError as exc:
                report.findings.append(AuditFinding("ERROR", rel, "windows-invalid-pe", str(exc)))
                continue
            for dll_name in imports:
                if _is_windows_system_dll(dll_name):
                    continue
                if dll_name.lower() not in bin_names_lower:
                    report.findings.append(
                        AuditFinding(
                            "ERROR",
                            rel,
                            "windows-missing-dll",
                            f"Unresolved non-system Windows DLL import: {dll_name}",
                        )
                    )

    elif target_os == "linux":
        readelf_bin = shutil.which("readelf")
        if readelf_bin:
            max_glibc_tuple = _parse_version_tuple(linux_max_glibc)
            elf_items = [(rel, data) for rel, data in sorted(bin_files.items()) if _is_host_elf_bytes(data)]
            if elf_items:
                with tempfile.TemporaryDirectory(prefix="acnh_audit_elf_") as td:
                    td_p = Path(td)
                    for idx, (rel, data) in enumerate(elf_items):
                        disk_p = bin_disk_paths.get(rel) if bin_disk_paths else None
                        if disk_p is not None and disk_p.is_file():
                            elf_p = disk_p
                        else:
                            elf_p = td_p / f"bin_{idx}_{Path(rel).name}"
                            elf_p.write_bytes(data)
                        is_dyn, needed, rpaths = _linux_elf_needed_and_rpath(elf_p, readelf_bin)
                        max_ver, max_syms = _linux_elf_max_glibc(elf_p, readelf_bin)
                        if (not is_dyn or (not needed and not rpaths)) and max_ver is None:
                            continue
                        for soname in needed:
                            if soname in LINUX_BASE_SOS:
                                continue
                            if soname not in bin_names_exact:
                                report.findings.append(
                                    AuditFinding(
                                        "ERROR",
                                        rel,
                                        "linux-missing-so",
                                        f"Missing bundled non-base Linux shared library: {soname}",
                                    )
                                )
                            elif "$ORIGIN" not in rpaths:
                                report.findings.append(
                                    AuditFinding(
                                        "ERROR",
                                        rel,
                                        "linux-rpath",
                                        f"Links {soname} without '$ORIGIN' RPATH/RUNPATH (got {rpaths})",
                                    )
                                )
                        for rp in rpaths:
                            if rp != "$ORIGIN" and not rp.startswith("$ORIGIN/"):
                                report.findings.append(
                                    AuditFinding(
                                        "ERROR",
                                        rel,
                                        "linux-rpath",
                                        f"Non-portable Linux ELF RPATH/RUNPATH '{rp}'",
                                    )
                                )
                        if max_ver is not None and _version_gt(max_ver, max_glibc_tuple):
                            sym_note = f" ({', '.join(max_syms[:3])})" if max_syms else ""
                            report.findings.append(
                                AuditFinding(
                                    "ERROR",
                                    rel,
                                    "linux-glibc",
                                    f"ELF requires GLIBC_{_format_version_tuple(max_ver)} > {linux_max_glibc}{sym_note}",
                                )
                            )


def audit_directory(
    root: Path,
    allow_internal_symlinks: bool = True,
    *,
    macos_max_minos: str = DEFAULT_MACOS_MAX_MINOS,
    linux_max_glibc: str = DEFAULT_LINUX_MAX_GLIBC,
) -> AuditReport:
    """Audit every file and symlink inside a staged directory tree."""
    root_resolved = root.resolve()
    report = AuditReport(target=str(root))
    kit_info_bytes: bytes | None = None
    all_file_sizes: dict[str, int] = {}
    bin_files: dict[str, bytes] = {}
    bin_disk_paths: dict[str, Path] = {}

    for p in sorted(root.rglob("*"), key=lambda x: x.relative_to(root).as_posix()):
        rel = p.relative_to(root).as_posix()
        if p.is_symlink():
            if not allow_internal_symlinks:
                report.findings.append(
                    AuditFinding("ERROR", rel, "symlink-disallowed", f"Symlink not permitted in runtime pack: {os.readlink(p)}")
                )
                continue
            target = os.readlink(p)
            if os.path.isabs(target):
                report.findings.append(
                    AuditFinding("ERROR", rel, "absolute-symlink", f"Absolute symlink forbidden: {target}")
                )
                continue
            resolved_target = (p.parent / target).resolve()
            try:
                resolved_target.relative_to(root_resolved)
            except ValueError:
                report.findings.append(
                    AuditFinding("ERROR", rel, "escaping-symlink", f"Symlink escapes kit root: {target}")
                )
            _check_forbidden_filename(rel, report)
            continue

        if not p.is_file():
            continue

        report.files_scanned += 1
        data = p.read_bytes()
        report.bytes_scanned += len(data)
        all_file_sizes[rel] = len(data)
        if rel == "kit_info.json":
            kit_info_bytes = data
        elif rel.startswith("bin/"):
            bin_files[rel] = data
            bin_disk_paths[rel] = p
        _check_forbidden_filename(rel, report)
        _audit_file_content(rel, data, report)

    if kit_info_bytes is not None:
        _audit_kit_structure_and_bins(
            kit_info_bytes,
            all_file_sizes,
            bin_files,
            report,
            bin_disk_paths=bin_disk_paths,
            macos_max_minos=macos_max_minos,
            linux_max_glibc=linux_max_glibc,
        )

    return report


def audit_archive(
    archive_path: Path,
    *,
    macos_max_minos: str = DEFAULT_MACOS_MAX_MINOS,
    linux_max_glibc: str = DEFAULT_LINUX_MAX_GLIBC,
) -> AuditReport:
    """Audit a finalized .zip or .tar.gz/.tgz release archive without leaving temp files."""
    report = AuditReport(target=str(archive_path))
    lower = archive_path.name.lower()
    kit_info_bytes: bytes | None = None
    all_file_sizes: dict[str, int] = {}
    bin_files: dict[str, bytes] = {}

    if lower.endswith(".zip"):
        with zipfile.ZipFile(archive_path, "r") as zf:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                rel = info.filename.replace("\\", "/").lstrip("./")
                report.files_scanned += 1
                data = zf.read(info.filename)
                report.bytes_scanned += len(data)
                all_file_sizes[rel] = len(data)
                if rel == "kit_info.json":
                    kit_info_bytes = data
                elif rel.startswith("bin/"):
                    bin_files[rel] = data
                _check_forbidden_filename(rel, report)
                _audit_file_content(rel, data, report)
    elif lower.endswith((".tar.gz", ".tgz", ".tar")):
        with tarfile.open(archive_path, "r:*") as tf:
            for member in tf.getmembers():
                rel = member.name.replace("\\", "/").lstrip("./")
                # Audit tar header metadata so personal usernames never leak!
                for hdr_field, hdr_val in (("uname", member.uname), ("gname", member.gname)):
                    if hdr_val and _PERSONAL_USER.lower() in hdr_val.lower():
                        report.findings.append(
                            AuditFinding(
                                "ERROR",
                                rel,
                                "tar-personal-metadata",
                                f"Tar header {hdr_field} contains personal username ({hdr_val!r})",
                            )
                        )
                if member.islnk():
                    report.findings.append(
                        AuditFinding(
                            "ERROR",
                            rel,
                            "tar-hardlink",
                            f"Tar hardlink is forbidden (breaks portable extraction): {rel} -> {member.linkname}",
                        )
                    )
                    continue
                if member.issym():
                    if os.path.isabs(member.linkname):
                        report.findings.append(
                            AuditFinding("ERROR", rel, "absolute-symlink", f"Absolute symlink in tar: {member.linkname}")
                        )
                    _check_forbidden_filename(rel, report)
                    continue
                if not member.isfile():
                    continue
                report.files_scanned += 1
                fobj = tf.extractfile(member)
                if fobj is None:
                    continue
                data = fobj.read()
                report.bytes_scanned += len(data)
                all_file_sizes[rel] = len(data)
                if rel == "kit_info.json":
                    kit_info_bytes = data
                elif rel.startswith("bin/"):
                    bin_files[rel] = data
                _check_forbidden_filename(rel, report)
                _audit_file_content(rel, data, report)
    else:
        raise ValueError(f"Unsupported archive format for --audit: {archive_path}")

    if kit_info_bytes is not None:
        _audit_kit_structure_and_bins(
            kit_info_bytes,
            all_file_sizes,
            bin_files,
            report,
            macos_max_minos=macos_max_minos,
            linux_max_glibc=linux_max_glibc,
        )

    return report


def enforce_audit(report: AuditReport, label: str) -> None:
    if report.passed:
        print(
            f"[AUDIT PASS] {label}: {report.files_scanned} files scanned "
            f"({format_mib(report.bytes_scanned)}), 0 violations"
        )
        return

    print(f"[AUDIT FAIL] {label}: {len(report.errors)} violation(s) found!", file=sys.stderr)
    for finding in report.errors[:50]:
        print(f"  - [{finding.rule}] {finding.rel_path}: {finding.detail}", file=sys.stderr)
    if len(report.errors) > 50:
        print(f"  ... and {len(report.errors) - 50} more violation(s)", file=sys.stderr)
    raise CleanRoomAuditError(f"Clean-room audit failed for {label} ({len(report.errors)} violation(s))")


# ---------------------------------------------------------------------------
# Deterministic Clean Archive Writers
# ---------------------------------------------------------------------------


def write_clean_zip(stage_dir: Path, out_zip: Path) -> None:
    out_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp_zip = out_zip.with_suffix(out_zip.suffix + ".tmp")
    if tmp_zip.exists():
        tmp_zip.unlink()

    all_files = sorted(
        (p for p in stage_dir.rglob("*") if p.is_file() and not p.is_symlink()),
        key=lambda p: p.relative_to(stage_dir).as_posix(),
    )
    with zipfile.ZipFile(tmp_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for p in all_files:
            rel = p.relative_to(stage_dir).as_posix()
            st = p.stat()
            zi = zipfile.ZipInfo(filename=rel, date_time=(2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            # Preserve POSIX file permissions (important for executables in bin/ and devkitpro/).
            zi.external_attr = (stat.S_IMODE(st.st_mode) & 0xFFFF) << 16
            zf.writestr(zi, p.read_bytes())

    tmp_zip.replace(out_zip)


def write_clean_tar_gz(stage_dir: Path, out_tgz: Path) -> None:
    out_tgz.parent.mkdir(parents=True, exist_ok=True)
    tmp_tgz = out_tgz.with_suffix(out_tgz.suffix + ".tmp")
    if tmp_tgz.exists():
        tmp_tgz.unlink()

    def _clean_tarinfo(ti: tarfile.TarInfo) -> tarfile.TarInfo:
        # Scrub local UID/GID/username so developer identity never leaks into tar headers.
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        return ti

    all_entries = sorted(
        stage_dir.rglob("*"),
        key=lambda p: p.relative_to(stage_dir).as_posix(),
    )
    with tarfile.open(tmp_tgz, "w:gz", compresslevel=6) as tf:
        for p in all_entries:
            if p.is_dir() and not p.is_symlink():
                continue
            rel = p.relative_to(stage_dir).as_posix()
            # Never emit tar hardlinks (LNKTYPE) even if source files share an inode.
            tf.inodes.clear()
            tf.add(p, arcname=rel, recursive=False, filter=_clean_tarinfo)

    tmp_tgz.replace(out_tgz)


# ---------------------------------------------------------------------------
# Artifact Builders (A: Runtime Pack, B: Builder Kit, C: Release Manifest)
# ---------------------------------------------------------------------------


def resolve_default_rpx(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    candidates = [
        PROJECT_ROOT / "build" / "acnh_nolog.rpx",
        PROJECT_ROOT / "build" / "archive" / "w10_3_safe_nolog" / "code" / "acnh.rpx",
        PROJECT_ROOT / "build" / "acnh.rpx",
    ]
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    raise FileNotFoundError(
        "Could not locate acnh.rpx (tried build/acnh_nolog.rpx, "
        "build/archive/w10_3_safe_nolog/code/acnh.rpx, build/acnh.rpx). Pass --rpx."
    )


def resolve_default_rt_rpl(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    candidates = [
        PROJECT_ROOT / "build" / "acnh_rt.rpl",
        PROJECT_ROOT / "build" / "archive" / "w10_3_safe_nolog" / "code" / "acnh_rt.rpl",
    ]
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    raise FileNotFoundError("Could not locate acnh_rt.rpl. Pass --rt-rpl.")


def resolve_default_rt_def(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    build_def = PROJECT_ROOT / "build" / "acnh_rt.def"
    repo_def = PROJECT_ROOT / "tools" / "recomp" / "acnh_rt.def"
    if build_def.is_file() and repo_def.is_file():
        if build_def.read_bytes() != repo_def.read_bytes():
            print(
                f"[WARN] {build_def} differs from {repo_def}; using {build_def} (run sync if unintended)",
                file=sys.stderr,
            )
        return build_def.resolve()
    for cand in (build_def, repo_def):
        if cand.is_file():
            return cand.resolve()
    raise FileNotFoundError("Could not locate acnh_rt.def. Pass --rt-def.")


def resolve_addr_list(name: str, explicit: Path | None) -> Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"Address list not found: {explicit}")
        return explicit.resolve()
    for cand in (PROJECT_ROOT / "data" / name, PROJECT_ROOT / "build" / name):
        if cand.is_file():
            return cand.resolve()
    raise FileNotFoundError(f"Could not locate {name} in data/ or build/.")


def resolve_shader_variants(explicit: Path | None) -> Path:
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"Shader variants file not found: {explicit}")
        return explicit.resolve()
    candidates = (
        PROJECT_ROOT / "data" / KIT_SHADER_VARIANTS_FILE,
        PROJECT_ROOT.parent / "nx-main" / "games" / "acnh" / KIT_SHADER_VARIANTS_FILE,
    )
    for cand in candidates:
        if cand.is_file():
            return cand.resolve()
    tried = ", ".join(str(c) for c in candidates)
    raise FileNotFoundError(
        f"Could not locate required {KIT_SHADER_VARIANTS_FILE} (checked: {tried}). Pass --shader-variants."
    )


def resolve_ffmpeg_binary(
    tool_name: str,
    target_os: str,
    explicit: Path | None,
    bin_dir: Path | None,
) -> Path:
    binary_name = exe_name(tool_name, target_os)
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"Explicit --{tool_name} binary not found: {explicit}")
        return explicit.resolve()
    if bin_dir is not None:
        cand = bin_dir / binary_name
        if cand.is_file():
            return cand.resolve()

    host_os, _ = detect_host_os_arch()
    if target_os == host_os:
        found = shutil.which(binary_name) or shutil.which(tool_name)
        if found and Path(found).is_file():
            return Path(found).resolve()
        if target_os == "macos":
            for fallback in (Path(f"/opt/homebrew/bin/{tool_name}"), Path(f"/usr/local/bin/{tool_name}")):
                if fallback.is_file():
                    return fallback.resolve()

    raise FileNotFoundError(
        f"Could not locate required {binary_name!r} for {target_os} kit "
        f"(pass --{tool_name} <path>, place {binary_name} in --bin-dir, "
        f"or pass --allow-no-ffmpeg for local dev dry-runs)."
    )


def resolve_host_helper(
    name: str,
    target_os: str,
    target_arch: str,
    explicit: Path | None,
    bin_dir: Path | None,
    fallbacks: list[Path],
) -> Path:
    binary_name = exe_name(name, target_os)
    if explicit is not None:
        if not explicit.is_file():
            raise FileNotFoundError(f"Helper binary --{name.replace('_', '-')} not found: {explicit}")
        return explicit.resolve()
    if bin_dir is not None:
        cand = bin_dir / binary_name
        if cand.is_file():
            return cand.resolve()

    if name == "glslcompiler":
        cache_dir = PROJECT_ROOT / "tools" / "cache"
        if cache_dir.is_dir():
            plat_tag = f"{target_os}-{target_arch}"
            preferred = sorted(cache_dir.glob(f"cafeglsl-*{plat_tag}*/bin/{binary_name}"))
            generic = sorted(cache_dir.glob(f"cafeglsl-*/bin/{binary_name}"))
            for cand in preferred + generic:
                if cand.is_file():
                    return cand.resolve()

    for cand in fallbacks:
        if cand.is_file():
            return cand.resolve()

    raise FileNotFoundError(
        f"Could not locate compiled host helper {binary_name!r}. "
        f"Build it first or pass --{name.replace('_', '-')} / --bin-dir."
    )


def stage_runtime_pack(
    stage_dir: Path,
    *,
    version: str,
    rpx_path: Path,
    rt_rpl_path: Path,
    rt_def_path: Path,
    include_dir: Path,
    templates_dir: Path,
    created_at: str,
) -> dict[str, object]:
    """Stage Artifact A (ACNH_WiiU_Runtime_<version>) into stage_dir."""
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)

    validate_rpx_or_rpl(rpx_path, "acnh.rpx")
    validate_rpx_or_rpl(rt_rpl_path, "acnh_rt.rpl")
    export_count = validate_rt_def(rt_def_path)
    title_id = validate_template_xmls(templates_dir)

    copy_file_clean(rpx_path, stage_dir / "acnh.rpx")
    copy_file_clean(rt_rpl_path, stage_dir / "acnh_rt.rpl")
    copy_file_clean(rt_def_path, stage_dir / "acnh_rt.def")

    # Templates: ONLY app.xml, cos.xml, meta.xml (explicitly exclude PNG/TGA/BTSND/H264!)
    for xml_name in ALLOWED_TEMPLATE_XMLS:
        copy_file_clean(templates_dir / xml_name, stage_dir / "templates" / xml_name)

    # Clean runtime C headers (runtime/include/**/*.h)
    if not include_dir.is_dir():
        raise FileNotFoundError(f"Runtime include directory not found: {include_dir}")
    copied_headers: set[str] = set()
    for hdr in sorted(include_dir.rglob("*.h")):
        if not hdr.is_file() or hdr.is_symlink():
            continue
        rel = hdr.relative_to(include_dir).as_posix()
        copy_file_clean(hdr, stage_dir / "include" / rel)
        copied_headers.add(rel)

    missing_hdrs = [h for h in REQUIRED_RUNTIME_HEADERS if h not in copied_headers]
    if missing_hdrs:
        raise FileNotFoundError(f"Missing required runtime headers in {include_dir}: {missing_hdrs}")

    # Build runtime_manifest.json with SHA-256 of every staged file.
    files_map = build_file_manifest_map(stage_dir, exclude_names={"runtime_manifest.json"})
    manifest = {
        "schemaVersion": MANIFEST_SCHEMA_VERSION,
        "version": version,
        "titleId": title_id,
        "productCode": EXPECTED_PRODUCT_CODE,
        "createdAt": created_at,
        "rtExportsCount": export_count,
        "files": files_map,
    }
    (stage_dir / "runtime_manifest.json").write_text(
        json.dumps(manifest, indent=2, sort_keys=False) + "\n",
        encoding="utf-8",
    )
    return manifest


def stage_builder_kit(
    kit_stage_dir: Path,
    runtime_stage_dir: Path,
    *,
    kit_version: str,
    runtime_version: str,
    target_os: str,
    target_arch: str,
    use_symlinks: bool,
    created_at: str,
    sanitize_paths: bool,
    allow_missing_pipeline: bool,
    hot_addrs_path: Path,
    sdk_addrs_path: Path,
    helper_paths: dict[str, Path],
    include_ffmpeg: bool = True,
    ffmpeg_path: Path | None = None,
    ffprobe_path: Path | None = None,
    include_devkitpro: bool = False,
    devkitpro_dir: Path = Path("/opt/devkitpro"),
    python_standalone_dir: Path | None = None,
    pip_wheels_dir: Path | None = None,
    shader_variants_path: Path | None = None,
    bin_dir: Path | None = None,
    macos_max_minos: str = DEFAULT_MACOS_MAX_MINOS,
    linux_max_glibc: str = DEFAULT_LINUX_MAX_GLIBC,
    linux_lib_dirs: list[Path] | None = None,
) -> tuple[dict[str, object], dict[str, list[tuple[str, str]]]]:
    """Stage Artifact B (acnh-builder-kit-<os>-<arch>) into kit_stage_dir."""
    if kit_stage_dir.exists():
        shutil.rmtree(kit_stage_dir)
    kit_stage_dir.mkdir(parents=True, exist_ok=True)

    sanitized_log: dict[str, list[tuple[str, str]]] = {}

    # 1. Stage tool scripts & data definitions
    tool_files = list(KIT_TOOL_FILES)
    pipeline_src = PROJECT_ROOT / KIT_PIPELINE_FILE
    if pipeline_src.is_file():
        tool_files.append(KIT_PIPELINE_FILE)
    elif allow_missing_pipeline:
        print(
            f"[WARN] {KIT_PIPELINE_FILE} not found; continuing due to --allow-missing-pipeline",
            file=sys.stderr,
        )
    else:
        raise FileNotFoundError(
            f"Required pipeline script missing: {pipeline_src} "
            f"(create it or pass --allow-missing-pipeline for partial dry-runs)"
        )

    for rel in tool_files:
        src = PROJECT_ROOT / rel
        if not src.is_file():
            raise FileNotFoundError(f"Missing required kit tool file: {src}")
        dst = kit_stage_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if src.suffix == ".py" and sanitize_paths:
            original = src.read_text(encoding="utf-8")
            cleaned, changes = sanitize_python_source(original, rel)
            dst.write_text(cleaned, encoding="utf-8")
            shutil.copymode(src, dst)
            if changes:
                sanitized_log[rel] = changes
        else:
            copy_file_clean(src, dst)

    # Ensure kit's tools/recomp/acnh_rt.def matches the runtime pack's acnh_rt.def
    copy_file_clean(runtime_stage_dir / "acnh_rt.def", kit_stage_dir / "tools/recomp/acnh_rt.def")

    # 2. Stage validated clean-room address lists & shader_variants.txt under data/
    for dst_name, src_path in (
        ("hot_main_addrs.txt", hot_addrs_path),
        ("sdk_reachable_addrs.txt", sdk_addrs_path),
    ):
        count = validate_address_list_file(src_path)
        copy_file_clean(src_path, kit_stage_dir / "data" / dst_name)
        print(f"  [data] {dst_name}: validated {count:,} hex addresses")

    resolved_variants = shader_variants_path if shader_variants_path is not None else resolve_shader_variants(None)
    variants_count = validate_shader_variants_file(resolved_variants)
    copy_file_clean(resolved_variants, kit_stage_dir / "data" / KIT_SHADER_VARIANTS_FILE)
    print(f"  [data] {KIT_SHADER_VARIANTS_FILE}: validated {variants_count:,} shader variants")

    # 3. Embed byte-identical copy of Artifact A under runtime_pack/
    shutil.copytree(runtime_stage_dir, kit_stage_dir / "runtime_pack", symlinks=False)

    # 4. Stage compiled host helper binaries under bin/
    bin_stage = kit_stage_dir / "bin"
    bin_stage.mkdir(parents=True, exist_ok=True)
    win_dll_search_dirs: list[Path] = []
    linux_so_search_dirs: list[Path] = [d.resolve() for d in (linux_lib_dirs or []) if d]
    for helper_name, src_bin in helper_paths.items():
        dst_bin = bin_stage / exe_name(helper_name, target_os)
        copy_file_clean(src_bin, dst_bin, executable=True)
        if target_os == "macos":
            bundle_macos_non_system_dylibs(
                dst_bin,
                bin_stage,
                orig_search_dirs=[src_bin.parent, src_bin.parent.parent / "lib"],
            )
        elif target_os == "windows":
            win_dll_search_dirs.append(src_bin.parent)
            copied_dlls = copy_windows_sibling_dlls(src_bin.parent, bin_stage)
            if copied_dlls:
                names = ", ".join(p.name for p in copied_dlls)
                print(f"  [bin] copied sibling Windows DLL(s) from {src_bin.parent.name}: [{names}]")
        elif target_os == "linux":
            linux_so_search_dirs.extend([src_bin.parent, src_bin.parent.parent / "lib"])

    ffmpeg_bundled = False
    if include_ffmpeg:
        for tool_name, explicit_p in (("ffmpeg", ffmpeg_path), ("ffprobe", ffprobe_path)):
            ff_src = resolve_ffmpeg_binary(tool_name, target_os, explicit_p, bin_dir)
            dst_ff = bin_stage / exe_name(tool_name, target_os)
            copy_file_clean(ff_src, dst_ff, executable=True)
            print(f"  [bin] {tool_name}: {ff_src} ({ff_src.stat().st_size:,} B)")
            if target_os == "macos":
                bundle_macos_non_system_dylibs(
                    dst_ff,
                    bin_stage,
                    orig_search_dirs=[ff_src.parent, ff_src.parent.parent / "lib"],
                )
            elif target_os == "windows":
                win_dll_search_dirs.append(ff_src.parent)
                copy_windows_sibling_dlls(ff_src.parent, bin_stage)
            elif target_os == "linux":
                linux_so_search_dirs.extend([ff_src.parent, ff_src.parent.parent / "lib"])
        ffmpeg_bundled = True

    # 5. Optional minimal relocatable devkitPro subset under devkitpro/
    devkitpro_stats: dict[str, object] | None = None
    if include_devkitpro:
        gcc_ver = find_gcc_version_dir(devkitpro_dir / "devkitPPC")
        dkp_files, dkp_bytes = stage_minimal_devkitpro(
            devkitpro_dir=devkitpro_dir,
            dst_root=kit_stage_dir / "devkitpro",
            target_os=target_os,
            use_symlinks=use_symlinks,
        )
        devkitpro_stats = {
            "entries": dkp_files,
            "uncompressedBytes": dkp_bytes,
            "gccVersion": gcc_ver,
        }
        print(
            f"  [devkitpro] staged minimal relocatable subset: "
            f"{dkp_files} entries ({format_mib(dkp_bytes)} uncompressed)"
        )
        if target_os == "windows":
            win_dll_search_dirs.extend([
                devkitpro_dir / "tools" / "bin",
                devkitpro_dir / "devkitPPC" / "bin",
                devkitpro_dir / "devkitPPC" / "libexec" / "gcc" / "powerpc-eabi" / gcc_ver,
            ])
        elif target_os == "linux":
            linux_so_search_dirs.extend([
                devkitpro_dir / "tools" / "bin",
                devkitpro_dir / "tools" / "lib",
                devkitpro_dir / "devkitPPC" / "bin",
                devkitpro_dir / "devkitPPC" / "lib",
                devkitpro_dir / "devkitPPC" / "libexec" / "gcc" / "powerpc-eabi" / gcc_ver,
            ])

    # 6. Relocatable python-build-standalone + optional pip wheels under python/
    python_bundled = False
    py_dst = kit_stage_dir / "python"
    if python_standalone_dir is not None:
        if not python_standalone_dir.is_dir():
            raise FileNotFoundError(f"--python-standalone directory not found: {python_standalone_dir}")
        shutil.copytree(
            python_standalone_dir,
            py_dst,
            symlinks=use_symlinks,
            ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "*.pyo", ".DS_Store", "._*"),
        )
        scrub_staged_python(py_dst, target_os=target_os)
        python_bundled = True
        print(f"  [python] staged standalone Python from {python_standalone_dir}")

    if pip_wheels_dir is not None:
        if not pip_wheels_dir.is_dir():
            raise FileNotFoundError(f"--pip-wheels directory not found: {pip_wheels_dir}")
        wheels_dst = kit_stage_dir / "python" / "wheels"
        wheels_dst.mkdir(parents=True, exist_ok=True)
        whl_count = 0
        for whl in sorted(pip_wheels_dir.glob("*.whl")):
            copy_file_clean(whl, wheels_dst / whl.name)
            whl_count += 1
        if whl_count == 0:
            raise FileNotFoundError(f"No .whl files found in --pip-wheels directory: {pip_wheels_dir}")
        python_bundled = True
        print(f"  [python] staged {whl_count} pip wheel(s) into python/wheels/")

    # 7. Platform-specific native binary relocation & verification gates across bin/, devkitpro/, python/
    if target_os == "macos":
        if py_dst.is_dir() and platform.system() == "Darwin":
            stripped_rpaths = 0
            for mp in sorted(py_dst.rglob("*")):
                if not _is_macho_file(mp):
                    continue
                info = _macos_parse_otool_l(mp)
                bad_rps = [rp for rp in info["rpaths"] if rp.startswith(_MACOS_FORBIDDEN_PREFIXES)]
                if not bad_rps:
                    continue
                mp.chmod(mp.stat().st_mode | 0o200)
                for rp in bad_rps:
                    subprocess.run(
                        ["install_name_tool", "-delete_rpath", rp, str(mp)],
                        check=True,
                        capture_output=True,
                        text=True,
                    )
                    stripped_rpaths += 1
                subprocess.run(
                    ["codesign", "-f", "-s", "-", str(mp)],
                    check=True,
                    capture_output=True,
                    text=True,
                )
                subprocess.run(
                    ["codesign", "--verify", "--strict", str(mp)],
                    check=True,
                    capture_output=True,
                    text=True,
                )
            if stripped_rpaths:
                print(f"  [python-scrub] stripped {stripped_rpaths} forbidden macOS LC_RPATH(s) from wheels")
        audit_macos_macho_tree(kit_stage_dir, max_minos_str=macos_max_minos)
    elif target_os == "windows":
        bundle_and_verify_windows_pe_dlls(kit_stage_dir, win_dll_search_dirs)
    elif target_os == "linux":
        bundle_and_verify_linux_elf_deps(kit_stage_dir, linux_so_search_dirs, max_glibc_str=linux_max_glibc)

    # 8. Mandatory isolated smoke-import test for staged standalone Python when host OS == target OS
    host_os, _host_arch = detect_host_os_arch()
    if python_standalone_dir is not None and host_os == target_os:
        smoke_test_staged_python(py_dst, target_os=target_os)

    # 9. Write kit_info.json
    files_map = build_file_manifest_map(kit_stage_dir, exclude_names={"kit_info.json"})
    kit_info: dict[str, object] = {
        "schemaVersion": MANIFEST_SCHEMA_VERSION,
        "kitVersion": kit_version,
        "kit_version": kit_version,
        "runtimeVersion": runtime_version,
        "titleId": EXPECTED_TITLE_ID,
        "productCode": EXPECTED_PRODUCT_CODE,
        "os": target_os,
        "arch": target_arch,
        "pipelineScript": "tools/packaging/acnh_build_pipeline.py",
        "createdAt": created_at,
        "includes": {
            "devkitpro": include_devkitpro,
            "python": python_bundled,
            "ffmpeg": ffmpeg_bundled,
        },
        "files": files_map,
    }
    if devkitpro_stats is not None:
        kit_info["devkitpro"] = devkitpro_stats

    (kit_stage_dir / "kit_info.json").write_text(
        json.dumps(kit_info, indent=2, sort_keys=False) + "\n",
        encoding="utf-8",
    )
    return kit_info, sanitized_log


def build_release_manifest(
    *,
    kit_version: str,
    runtime_version: str,
    created_at: str,
    mirror_base_url: str,
    runtime_zip_path: Path,
    built_platform_key: str | None,
    built_kit_path: Path | None,
    built_kit_format: str | None,
    built_kit_includes: dict[str, bool] | None,
    merge_manifest_path: Path | None,
) -> dict[str, object]:
    """Build Artifact C (acnh-builder-kit-manifest.json)."""
    base_url = mirror_base_url.rstrip("/")

    def make_url(fname: str) -> str:
        return f"{base_url}/{fname}" if base_url else ""

    existing_kits: dict[str, dict[str, object]] = {}
    if merge_manifest_path is not None and merge_manifest_path.is_file():
        prev = json.loads(merge_manifest_path.read_text(encoding="utf-8"))
        if isinstance(prev.get("kits"), dict):
            existing_kits = prev["kits"]

    kits_map: dict[str, dict[str, object]] = {}
    for os_tag, arch_tag, default_fmt in STANDARD_PLATFORMS:
        pkey = f"{os_tag}-{arch_tag}"
        if pkey in existing_kits and isinstance(existing_kits[pkey], dict):
            kits_map[pkey] = dict(existing_kits[pkey])
        else:
            default_fname = f"acnh-builder-kit-{pkey}.{default_fmt}"
            entry: dict[str, object] = {
                "available": False,
                "os": os_tag,
                "arch": arch_tag,
                "format": default_fmt,
                "fileName": default_fname,
                "sizeBytes": 0,
                "sha256": "",
                "includes": {
                    "devkitpro": False,
                    "python": False,
                    "ffmpeg": False,
                },
            }
            if base_url:
                entry["url"] = make_url(default_fname)
            kits_map[pkey] = entry

    if built_platform_key and built_kit_path is not None and built_kit_format is not None:
        os_tag, _, arch_tag = built_platform_key.partition("-")
        kit_entry: dict[str, object] = {
            "available": True,
            "os": os_tag,
            "arch": arch_tag,
            "format": built_kit_format,
            "fileName": built_kit_path.name,
            "sizeBytes": built_kit_path.stat().st_size,
            "sha256": sha256_file(built_kit_path),
            "includes": built_kit_includes or {"devkitpro": False, "python": False, "ffmpeg": False},
        }
        if base_url:
            kit_entry["url"] = make_url(built_kit_path.name)
        kits_map[built_platform_key] = kit_entry

    runtime_entry: dict[str, object] = {
        "fileName": runtime_zip_path.name,
        "sizeBytes": runtime_zip_path.stat().st_size,
        "sha256": sha256_file(runtime_zip_path),
    }
    if base_url:
        runtime_entry["url"] = make_url(runtime_zip_path.name)

    return {
        "schemaVersion": MANIFEST_SCHEMA_VERSION,
        "kitVersion": kit_version,
        "runtimeVersion": runtime_version,
        "titleId": EXPECTED_TITLE_ID,
        "productCode": EXPECTED_PRODUCT_CODE,
        "createdAt": created_at,
        "runtimePack": runtime_entry,
        "kits": kits_map,
    }


# ---------------------------------------------------------------------------
# CLI Entrypoint
# ---------------------------------------------------------------------------


def build_arg_parser() -> argparse.ArgumentParser:
    host_os, host_arch = detect_host_os_arch()
    ap = argparse.ArgumentParser(
        prog="build_acnh_kit.py",
        description=(
            "Build and clean-room-audit ACNH Wii U Runtime Pack (Artifact A), "
            "Builder Kit (Artifact B), and Release Manifest (Artifact C)."
        ),
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )

    # Versioning & output
    ap.add_argument("--version", default=DEFAULT_KIT_VERSION, help="Release version for kitVersion (and runtimeVersion if unset)")
    ap.add_argument("--runtime-version", help="Override runtimeVersion independently of --version")
    ap.add_argument(
        "--versioned-archive",
        action="store_true",
        help="Include kitVersion in Artifact B filename (acnh-builder-kit-<version>-<os>-<arch>.<ext>)",
    )
    ap.add_argument(
        "--out-dir",
        type=Path,
        default=PROJECT_ROOT / "build" / "release",
        help="Destination directory for release artifacts",
    )
    ap.add_argument("--os", dest="target_os", default=host_os, choices=("macos", "windows", "linux"), help="Target OS tag")
    ap.add_argument("--arch", dest="target_arch", default=host_arch, help="Target architecture tag (e.g. arm64, x64)")
    ap.add_argument(
        "--archive-format",
        default="auto",
        choices=("auto", "tar.gz", "zip"),
        help="Archive format for Artifact B ('auto': zip on windows, tar.gz on macos/linux)",
    )

    # Artifact A inputs
    grp_rt = ap.add_argument_group("Artifact A (Runtime Pack) inputs")
    grp_rt.add_argument("--rpx", type=Path, help="Path to acnh.rpx (default: build/acnh_nolog.rpx)")
    grp_rt.add_argument("--rt-rpl", type=Path, help="Path to acnh_rt.rpl (default: build/acnh_rt.rpl)")
    grp_rt.add_argument("--rt-def", type=Path, help="Path to acnh_rt.def (default: build/acnh_rt.def or tools/recomp/acnh_rt.def)")
    grp_rt.add_argument(
        "--include-dir",
        type=Path,
        default=PROJECT_ROOT / "runtime" / "include",
        help="Directory containing clean-room C runtime headers",
    )
    grp_rt.add_argument(
        "--templates-dir",
        type=Path,
        default=PROJECT_ROOT / "tools" / "packaging" / "templates",
        help="Directory containing app.xml, cos.xml, meta.xml (non-XML assets are excluded)",
    )

    # Artifact B inputs & optional bundles
    grp_kit = ap.add_argument_group("Artifact B (Builder Kit) inputs & optional bundles")
    grp_kit.add_argument("--runtime-only", action="store_true", help="Build only Artifact A + Artifact C manifest")
    grp_kit.add_argument("--bin-dir", type=Path, help="Directory with prebuilt host helper binaries")
    grp_kit.add_argument("--texdecode-cli", type=Path, help="Override path to texdecode_cli binary")
    grp_kit.add_argument("--bars-ima-baker", type=Path, help="Override path to bars_ima_baker binary")
    grp_kit.add_argument("--maxwell-cli", type=Path, help="Override path to maxwell_cli binary")
    grp_kit.add_argument("--glslcompiler", type=Path, help="Override path to CafeGLSL glslcompiler binary")
    grp_kit.add_argument("--hot-addrs", type=Path, help="Override path to hot_main_addrs.txt")
    grp_kit.add_argument("--sdk-addrs", type=Path, help="Override path to sdk_reachable_addrs.txt")
    grp_kit.add_argument(
        "--shader-variants",
        type=Path,
        help="Override path to clean-room shader_variants.txt (default: data/shader_variants.txt)",
    )
    grp_kit.add_argument(
        "--include-ffmpeg",
        action="store_true",
        default=True,
        help="Bundle ffmpeg and ffprobe into bin/ (enabled by default for 100%% parity; use --allow-no-ffmpeg to opt out)",
    )
    grp_kit.add_argument(
        "--allow-no-ffmpeg",
        action="store_true",
        help="Explicitly permit building a dev/partial Artifact B kit without bundled ffmpeg/ffprobe",
    )
    grp_kit.add_argument("--ffmpeg", type=Path, help="Explicit path to ffmpeg binary (checked before --bin-dir / PATH)")
    grp_kit.add_argument("--ffprobe", type=Path, help="Explicit path to ffprobe binary (checked before --bin-dir / PATH)")
    grp_kit.add_argument(
        "--include-devkitpro",
        action="store_true",
        help="Bundle minimal relocatable subset of devkitPPC + WUT tools into devkitpro/",
    )
    grp_kit.add_argument(
        "--devkitpro-dir",
        type=Path,
        default=Path(os.environ.get("DEVKITPRO", "/opt/devkitpro")),
        help="Source devkitPro installation root (for --include-devkitpro)",
    )
    grp_kit.add_argument(
        "--python-standalone",
        type=Path,
        help="Directory containing relocatable python-build-standalone to bundle into python/ (REQUIRED unless --allow-no-python)",
    )
    grp_kit.add_argument(
        "--allow-no-python",
        action="store_true",
        help="Explicitly permit building a dev/partial Artifact B kit without --python-standalone",
    )
    grp_kit.add_argument(
        "--pip-wheels",
        type=Path,
        help="Directory of .whl files to bundle into python/wheels/",
    )
    grp_kit.add_argument(
        "--macos-max-minos",
        default=DEFAULT_MACOS_MAX_MINOS,
        help="Maximum allowed macOS LC_BUILD_VERSION/LC_VERSION_MIN_MACOSX minos for bin/ and devkitpro/",
    )
    grp_kit.add_argument(
        "--linux-max-glibc",
        default=DEFAULT_LINUX_MAX_GLIBC,
        help="Maximum allowed Linux GLIBC symbol version for bin/ and devkitpro/",
    )
    grp_kit.add_argument(
        "--linux-lib-dir",
        type=Path,
        action="append",
        default=[],
        help="Extra directory to search for non-base Linux .so dependencies (repeatable)",
    )
    grp_kit.add_argument(
        "--no-sanitize-paths",
        action="store_true",
        help="Disable automatic sanitization of personal DEFAULT_* paths in staged .py files",
    )
    grp_kit.add_argument(
        "--allow-missing-pipeline",
        action="store_true",
        help="Allow staging Artifact B if tools/packaging/acnh_build_pipeline.py does not exist yet",
    )

    # Artifact C manifest
    grp_man = ap.add_argument_group("Artifact C (Release Manifest)")
    grp_man.add_argument(
        "--mirror-base-url",
        default=DEFAULT_MIRROR_BASE_URL,
        help="Base mirror URL for download links (pass '' to omit url fields)",
    )
    grp_man.add_argument(
        "--merge-manifest",
        type=Path,
        help="Existing acnh-builder-kit-manifest.json whose other platform kit entries will be preserved",
    )

    # Audit & diagnostics
    grp_aud = ap.add_argument_group("Clean-Room Security Audit & diagnostics")
    grp_aud.add_argument(
        "--audit",
        nargs="?",
        const="__AUTO__",
        default=None,
        metavar="PATH",
        help=(
            "Run standalone clean-room audit on a directory, .zip, or .tar.gz and exit; "
            "during builds, the audit always runs automatically before finalizing archives"
        ),
    )
    grp_aud.add_argument(
        "--print-devkitpro-estimate",
        action="store_true",
        help="Print minimal relocatable devkitPPC subset breakdown & size estimate and exit",
    )
    grp_aud.add_argument(
        "--keep-staging",
        action="store_true",
        help="Preserve staging directories under <out-dir>/_staging for manual inspection",
    )
    grp_aud.add_argument("--json-report", type=Path, help="Write build & audit summary report JSON to this path")

    return ap


def main(argv: list[str] | None = None) -> int:
    ap = build_arg_parser()
    args = ap.parse_args(argv)

    # Mode 1: Standalone devkitPro minimal subset estimate
    if args.print_devkitpro_estimate:
        fmt = ("zip" if args.target_os == "windows" else "tar.gz") if args.archive_format == "auto" else args.archive_format
        print_devkitpro_estimate(
            devkitpro_dir=args.devkitpro_dir,
            target_os=args.target_os,
            use_symlinks=(fmt == "tar.gz" and args.target_os != "windows"),
        )
        return 0

    # Mode 2: Standalone clean-room audit on an existing directory or archive
    if args.audit is not None and args.audit != "__AUTO__":
        target = Path(args.audit).resolve()
        if not target.exists():
            print(f"ERROR: Audit target does not exist: {target}", file=sys.stderr)
            return 2
        if target.is_dir():
            report = audit_directory(
                target,
                allow_internal_symlinks=True,
                macos_max_minos=args.macos_max_minos,
                linux_max_glibc=args.linux_max_glibc,
            )
        else:
            report = audit_archive(
                target,
                macos_max_minos=args.macos_max_minos,
                linux_max_glibc=args.linux_max_glibc,
            )
        try:
            enforce_audit(report, target.name)
        except CleanRoomAuditError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1
        return 0

    # Mode 3: Full clean-room build (Artifact A, optional Artifact B, Artifact C)
    if not args.runtime_only and args.python_standalone is None and not args.allow_no_python:
        print(
            "ERROR: Bundled standalone Python is mandatory for release kits. "
            "Pass --python-standalone <dir> (or pass --allow-no-python for dev/partial builds).",
            file=sys.stderr,
        )
        return 2

    kit_version: str = args.version
    runtime_version: str = args.runtime_version or args.version
    target_os: str = args.target_os
    target_arch: str = args.target_arch
    platform_key = f"{target_os}-{target_arch}"
    archive_fmt = ("zip" if target_os == "windows" else "tar.gz") if args.archive_format == "auto" else args.archive_format
    use_symlinks = (archive_fmt == "tar.gz" and target_os != "windows")
    created_at = utc_now_iso()

    out_dir: Path = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    rpx_path = resolve_default_rpx(args.rpx)
    rt_rpl_path = resolve_default_rt_rpl(args.rt_rpl)
    rt_def_path = resolve_default_rt_def(args.rt_def)

    if args.keep_staging:
        staging_root = out_dir / "_staging"
        if staging_root.exists():
            shutil.rmtree(staging_root)
        staging_root.mkdir(parents=True, exist_ok=True)
        temp_ctx = None
    else:
        temp_ctx = tempfile.TemporaryDirectory(prefix="acnh_kit_stage_")
        staging_root = Path(temp_ctx.name)

    try:
        # ---- Artifact A: Runtime Pack ----
        print(f"=== Staging Artifact A: ACNH_WiiU_Runtime_{runtime_version}.zip ===")
        print(f"  acnh.rpx:    {rpx_path} ({format_mib(rpx_path.stat().st_size)})")
        print(f"  acnh_rt.rpl: {rt_rpl_path} ({rt_rpl_path.stat().st_size:,} B)")
        print(f"  acnh_rt.def: {rt_def_path}")

        runtime_stage = staging_root / "runtime_pack"
        stage_runtime_pack(
            runtime_stage,
            version=runtime_version,
            rpx_path=rpx_path,
            rt_rpl_path=rt_rpl_path,
            rt_def_path=rt_def_path,
            include_dir=args.include_dir.resolve(),
            templates_dir=args.templates_dir.resolve(),
            created_at=created_at,
        )

        # Mandatory clean-room audit BEFORE archiving Artifact A
        rt_audit = audit_directory(runtime_stage, allow_internal_symlinks=False)
        enforce_audit(rt_audit, f"Artifact A staging ({runtime_stage.name})")

        runtime_zip = out_dir / f"ACNH_WiiU_Runtime_{runtime_version}.zip"
        write_clean_zip(runtime_stage, runtime_zip)
        # Re-audit the finalized zip as defense-in-depth
        rt_zip_audit = audit_archive(runtime_zip)
        enforce_audit(rt_zip_audit, runtime_zip.name)
        print(
            f"  Built {runtime_zip.name}: {runtime_zip.stat().st_size:,} B "
            f"({format_mib(runtime_zip.stat().st_size)}), sha256={sha256_file(runtime_zip)}"
        )

        # ---- Artifact B: Builder Kit ----
        kit_archive_path: Path | None = None
        kit_includes: dict[str, bool] | None = None
        sanitized_log: dict[str, list[tuple[str, str]]] = {}

        if not args.runtime_only:
            if args.versioned_archive:
                kit_archive_name = f"acnh-builder-kit-{kit_version}-{platform_key}.{archive_fmt}"
            else:
                kit_archive_name = f"acnh-builder-kit-{platform_key}.{archive_fmt}"
            print(f"\n=== Staging Artifact B: {kit_archive_name} ===")

            hot_addrs = resolve_addr_list("hot_main_addrs.txt", args.hot_addrs)
            sdk_addrs = resolve_addr_list("sdk_reachable_addrs.txt", args.sdk_addrs)
            shader_variants = resolve_shader_variants(args.shader_variants)
            include_ffmpeg = bool(args.include_ffmpeg and not args.allow_no_ffmpeg)

            bin_dir = args.bin_dir.resolve() if args.bin_dir else None
            helper_paths = {
                "texdecode_cli": resolve_host_helper(
                    "texdecode_cli",
                    target_os,
                    target_arch,
                    args.texdecode_cli,
                    bin_dir,
                    [
                        PROJECT_ROOT / "tools" / "assets" / exe_name("texdecode_cli", target_os),
                        PROJECT_ROOT / "build" / exe_name("texdecode_cli", target_os),
                    ],
                ),
                "bars_ima_baker": resolve_host_helper(
                    "bars_ima_baker",
                    target_os,
                    target_arch,
                    args.bars_ima_baker,
                    bin_dir,
                    [
                        PROJECT_ROOT / "build" / exe_name("bars_ima_baker", target_os),
                        PROJECT_ROOT / "tools" / "assets" / exe_name("bars_ima_baker", target_os),
                    ],
                ),
                "maxwell_cli": resolve_host_helper(
                    "maxwell_cli",
                    target_os,
                    target_arch,
                    args.maxwell_cli,
                    bin_dir,
                    [
                        PROJECT_ROOT / "build" / "shaders" / exe_name("maxwell_cli", target_os),
                        PROJECT_ROOT / "tools" / "shaders" / exe_name("maxwell_cli", target_os),
                    ],
                ),
                "glslcompiler": resolve_host_helper(
                    "glslcompiler",
                    target_os,
                    target_arch,
                    args.glslcompiler,
                    bin_dir,
                    [],
                ),
            }
            for hname, hpath in helper_paths.items():
                print(f"  [bin] {hname}: {hpath} ({hpath.stat().st_size:,} B)")

            kit_stage = staging_root / f"acnh-builder-kit-{platform_key}"
            kit_info, sanitized_log = stage_builder_kit(
                kit_stage,
                runtime_stage,
                kit_version=kit_version,
                runtime_version=runtime_version,
                target_os=target_os,
                target_arch=target_arch,
                use_symlinks=use_symlinks,
                created_at=created_at,
                sanitize_paths=not args.no_sanitize_paths,
                allow_missing_pipeline=args.allow_missing_pipeline,
                hot_addrs_path=hot_addrs,
                sdk_addrs_path=sdk_addrs,
                helper_paths=helper_paths,
                include_ffmpeg=include_ffmpeg,
                ffmpeg_path=args.ffmpeg,
                ffprobe_path=args.ffprobe,
                include_devkitpro=args.include_devkitpro,
                devkitpro_dir=args.devkitpro_dir.resolve(),
                python_standalone_dir=args.python_standalone.resolve() if args.python_standalone else None,
                pip_wheels_dir=args.pip_wheels.resolve() if args.pip_wheels else None,
                shader_variants_path=shader_variants,
                bin_dir=bin_dir,
                macos_max_minos=args.macos_max_minos,
                linux_max_glibc=args.linux_max_glibc,
                linux_lib_dirs=args.linux_lib_dir,
            )

            if sanitized_log:
                total_san = sum(len(v) for v in sanitized_log.values())
                print(f"  [sanitize] rewrote {total_san} personal default path(s) across {len(sanitized_log)} .py file(s):")
                for rel, pairs in sorted(sanitized_log.items()):
                    print(f"    - {rel}: {len(pairs)} replacement(s)")

            # Mandatory clean-room audit BEFORE archiving Artifact B
            kit_audit = audit_directory(
                kit_stage,
                allow_internal_symlinks=use_symlinks,
                macos_max_minos=args.macos_max_minos,
                linux_max_glibc=args.linux_max_glibc,
            )
            enforce_audit(kit_audit, f"Artifact B staging ({kit_stage.name})")

            kit_archive_path = out_dir / kit_archive_name
            if archive_fmt == "zip":
                write_clean_zip(kit_stage, kit_archive_path)
            else:
                write_clean_tar_gz(kit_stage, kit_archive_path)

            # Re-audit the finalized archive (including tar metadata headers!)
            kit_arc_audit = audit_archive(
                kit_archive_path,
                macos_max_minos=args.macos_max_minos,
                linux_max_glibc=args.linux_max_glibc,
            )
            enforce_audit(kit_arc_audit, kit_archive_path.name)

            kit_includes = dict(kit_info["includes"])  # type: ignore[arg-type]
            print(
                f"  Built {kit_archive_path.name}: {kit_archive_path.stat().st_size:,} B "
                f"({format_mib(kit_archive_path.stat().st_size)}), sha256={sha256_file(kit_archive_path)}"
            )

        # ---- Artifact C: Release Manifest ----
        print("\n=== Writing Artifact C: acnh-builder-kit-manifest.json ===")
        manifest_path = out_dir / "acnh-builder-kit-manifest.json"
        merge_src = args.merge_manifest.resolve() if args.merge_manifest else None
        manifest_obj = build_release_manifest(
            kit_version=kit_version,
            runtime_version=runtime_version,
            created_at=created_at,
            mirror_base_url=args.mirror_base_url,
            runtime_zip_path=runtime_zip,
            built_platform_key=platform_key if kit_archive_path else None,
            built_kit_path=kit_archive_path,
            built_kit_format=archive_fmt if kit_archive_path else None,
            built_kit_includes=kit_includes,
            merge_manifest_path=merge_src,
        )
        manifest_text = json.dumps(manifest_obj, indent=2, sort_keys=False) + "\n"
        # Audit manifest JSON text itself before writing
        for pat, desc in PERSONAL_TEXT_PATTERNS:
            if pat.search(manifest_text):
                raise CleanRoomAuditError(f"Release manifest contains {desc}!")
        manifest_path.write_text(manifest_text, encoding="utf-8")
        print(f"  Wrote {manifest_path} ({manifest_path.stat().st_size:,} B)")

        if args.json_report:
            report_payload = {
                "createdAt": created_at,
                "kitVersion": kit_version,
                "runtimeVersion": runtime_version,
                "runtimePack": manifest_obj["runtimePack"],
                "kit": manifest_obj["kits"].get(platform_key) if kit_archive_path else None,
                "sanitizedFiles": {k: len(v) for k, v in sanitized_log.items()},
                "auditPassed": True,
            }
            args.json_report.parent.mkdir(parents=True, exist_ok=True)
            args.json_report.write_text(json.dumps(report_payload, indent=2) + "\n", encoding="utf-8")

        return 0
    except CleanRoomAuditError as exc:
        print(f"\nFATAL: {exc}", file=sys.stderr)
        return 1
    finally:
        if temp_ctx is not None:
            temp_ctx.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())
