#!/usr/bin/env python3
"""Clean-room, cross-platform, checkpoint/resume-capable build orchestrator for
Animal Crossing: New Horizons Wii U (Title ID 0005000021AC0001 / WUP-P-ACNH).

Turns a user's decrypted Switch v1.0.0 ExeFS + RomFS dump and a clean-room build kit
(containing ONLY clean-room tools, prebuilt runtime binaries, and XML schemas -- ZERO
copyrighted Nintendo assets) into a complete, verified Wii U title tree
(`code/`, `content/`, `meta/`) ready for Cemu or a WUP installer packer.

Build stages (all checkpointed atomically in `<work-dir>/checkpoint.json`):
  Stage 0 (verify_inputs)  : SHA-256 verification of Switch v1.0.0 main & sdk + RomFS + kit
  Stage 1 (lift_code)      : ARM64 -> portable C lifting for main (hot_0 + main_p0..8) & sdk
  Stage 2 (compile_rpls)   : Per-RPL devkitPPC compilation of all 11 game RPLs with per-RPL resume
  Stage 3 (build_shaders)  : Maxwell extraction, CB1 packing, Latte GX2 compilation & R600 audit
  Stage 4 (convert_romfs)  : RomFS texture transcode, movie, ucode strip, RAM opt, mip0 drop, WRFX v2 repack
  Stage 5 (stage_title)    : Stage code/content/meta, clean-room TGA/BTSND/H264 art, cos.xml sizing & verify

Supports `--runtime-only` (<5s runtime swap using cached work-dir outputs),
`--json-progress` (NDJSON live progress for Rust/Tauri UI), and `--verify-only`.
"""
from __future__ import annotations

import argparse
import ctypes
from datetime import datetime, timezone
import hashlib
import importlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
import zlib

_SUBPROCESS_FLAGS = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
_TMPDIR_KWARGS: dict = {"ignore_cleanup_errors": True} if sys.version_info >= (3, 10) else {}
REQUIRED_PYTHON_MODULES: tuple[str, ...] = (
    "unicorn",
    "lz4.block",
    "zstandard",
    "etcpak",
    "numpy",
    "PIL.Image",
)

# ---------------------------------------------------------------------------
# Frozen ACNH v1.0.0 & Wii U Cafe OS Constants
# ---------------------------------------------------------------------------
PIPELINE_VERSION = "w10.4"
CHECKPOINT_SCHEMA_VERSION = 1

EXPECTED_MAIN_SHA256 = "f8d248109ff72999b4600ae3749f8c7397fb960f7ad3ab8dee3018ae9e14e900"
EXPECTED_SDK_SHA256 = "31ce67e8701584ba812dceeae9b590d7a6ad642bcb5aa74d2fe3ea5c5474250d"

TITLE_ID = "0005000021AC0001"
PRODUCT_CODE = "WUP-P-ACNH"
CANONICAL_RPX_NAME = "acnh.rpx"
CANONICAL_RT_RPL_NAME = "acnh_rt.rpl"

# All 11 lifted game RPLs (exact W.10.3 split layout)
GAME_RPL_SPECS: list[tuple[str, str, str]] = [
    ("acnh_hot_0", "hot_0", "main/hot_0"),
    *[
        (f"acnh_main_{i}", f"main_p{i}", f"main/main_p{i}")
        for i in range(9)
    ],
    ("acnh_sdk_0", "sdk", "sdk"),
]
REQUIRED_GAME_RPLS: tuple[str, ...] = tuple(f"{name}.rpl" for name, _, _ in GAME_RPL_SPECS)

# Cafe OS ELF32 / RPL FileInfo constants (matching stage_title.py)
SHT_NOBITS = 0x00000008
SHT_RPL_FILEINFO = 0x80000004
SHF_ALLOC = 0x00000002
SHF_RPL_ZLIB = 0x08000000
CAFE_DATAMEM_LO = 0x10000000
CAFE_LOADMEM_LO = 0xC0000000
CAFE_CODE_ALIGN = 0x00010000
MIN_MAX_CODESIZE = 0x09400000  # 148 MiB floor
MAX_MAX_CODESIZE = 0x0E000000  # 224 MiB cap

# Wii U Error 157-9999, shader integrity & 32-bit fseek guards
MAX_STAGED_FILES = 256
MIN_SHADER_COUNT = 7000
LIMIT_32BIT_PAK_BYTES = 2047 * 1024 * 1024
META_ART_VERSION = 3
BOOT_MOVIE_MAX_BYTES = 81_920  # 80 KiB (0x14000) Cafe OS bootMovie.h264 hard ceiling
BOOT_MOVIE_TARGET_MAX_BYTES = 78_000  # Safe encode target below retail (80,696 B) and 80 KiB cap

TGA_FOOTER = b"\x00" * 8 + b"TRUEVISION-XFILE.\x00"
TGA_SPECS: dict[str, tuple[int, int, int]] = {
    "iconTex.tga": (128, 128, 32),
    "bootTvTex.tga": (1280, 720, 24),
    "bootDrcTex.tga": (854, 480, 24),
    "bootLogoTex.tga": (170, 42, 32),
}
REQUIRED_META_BINARIES: tuple[str, ...] = (
    "iconTex.tga",
    "bootTvTex.tga",
    "bootDrcTex.tga",
    "bootLogoTex.tga",
    "bootSound.btsnd",
    "bootMovie.h264",
)


# ---------------------------------------------------------------------------
# Cross-Platform System Utilities
# ---------------------------------------------------------------------------
class PipelineError(RuntimeError):
    """Structured pipeline failure carrying the failing stage name."""

    def __init__(self, stage: str, message: str):
        super().__init__(message)
        self.stage = stage


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def align_up(val: int, align: int) -> int:
    return ((val + align - 1) // align) * align if val > 0 else 0


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def retry_win_io(fn, *args, retries: int = 8, base_delay: float = 0.05):
    """Retry transient Windows AV / Explorer file-locking OSErrors with linear backoff."""
    for attempt in range(retries):
        try:
            return fn(*args)
        except OSError:
            if sys.platform != "win32" or attempt + 1 >= retries:
                raise
            time.sleep(base_delay * (attempt + 1))


def _unlink_with_retry(path: Path) -> None:
    try:
        if not path.exists() and not path.is_symlink():
            return
        try:
            retry_win_io(path.unlink)
        except PermissionError:
            try:
                os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
            except OSError:
                pass
            retry_win_io(path.unlink)
    except FileNotFoundError:
        pass


def _atomic_write_bytes(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink():
        _unlink_with_retry(path)
    tmp = path.with_name(f"{path.name}.{os.getpid()}.tmp")
    try:
        tmp.write_bytes(data)
        retry_win_io(os.replace, tmp, path)
    except Exception:
        _unlink_with_retry(tmp)
        raise


def _atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_symlink():
        _unlink_with_retry(path)
    tmp = path.with_name(f"{path.name}.{os.getpid()}.tmp")
    try:
        with tmp.open("w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        retry_win_io(os.replace, tmp, path)
    except Exception:
        _unlink_with_retry(tmp)
        raise


def _resolve_win_short_path(path: Path) -> Path:
    """Resolve Windows 8.3 short path via GetShortPathNameW when a path is long or non-ASCII."""
    if sys.platform != "win32":
        return path
    s = str(path)
    if s.isascii() and len(s) <= 160:
        return path
    if not path.exists():
        return path
    try:
        get_short = ctypes.windll.kernel32.GetShortPathNameW
        get_short.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint]
        get_short.restype = ctypes.c_uint
        needed = get_short(s, None, 0)
        if needed > 0:
            buf = ctypes.create_unicode_buffer(needed + 1)
            got = get_short(s, buf, needed + 1)
            if 0 < got < needed + 1 and buf.value:
                cand = Path(buf.value)
                if cand.exists():
                    return cand
    except Exception:
        pass
    return path


def detect_total_ram_gb() -> float:
    """Detect physical system RAM in GiB across macOS, Linux, and Windows using stdlib only."""
    try:
        if sys.platform == "win32":
            class MEMORYSTATUSEX(ctypes.Structure):
                _fields_ = [
                    ("dwLength", ctypes.c_ulong),
                    ("dwMemoryLoad", ctypes.c_ulong),
                    ("ullTotalPhys", ctypes.c_ulonglong),
                    ("ullAvailPhys", ctypes.c_ulonglong),
                    ("ullTotalPageFile", ctypes.c_ulonglong),
                    ("ullAvailPageFile", ctypes.c_ulonglong),
                    ("ullTotalVirtual", ctypes.c_ulonglong),
                    ("ullAvailVirtual", ctypes.c_ulonglong),
                    ("ullAvailExtendedVirtual", ctypes.c_ulonglong),
                ]

            stat_mem = MEMORYSTATUSEX()
            stat_mem.dwLength = ctypes.sizeof(MEMORYSTATUSEX)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(stat_mem)):
                return stat_mem.ullTotalPhys / float(1024 ** 3)
        elif sys.platform == "darwin":
            for sysctl_cmd in ("sysctl", "/usr/sbin/sysctl"):
                try:
                    proc = subprocess.run(
                        [sysctl_cmd, "-n", "hw.memsize"],
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        errors="replace",
                        stdin=subprocess.DEVNULL,
                        timeout=5,
                        creationflags=_SUBPROCESS_FLAGS,
                    )
                    if proc.returncode == 0 and proc.stdout.strip().isdigit():
                        return int(proc.stdout.strip()) / float(1024 ** 3)
                except OSError:
                    continue
        else:
            meminfo = Path("/proc/meminfo")
            if meminfo.is_file():
                for line in meminfo.read_text(encoding="utf-8", errors="replace").splitlines():
                    if line.startswith("MemTotal:"):
                        parts = line.split()
                        if len(parts) >= 2 and parts[1].isdigit():
                            return int(parts[1]) / float(1024 ** 2)
            if hasattr(os, "sysconf"):
                pages = os.sysconf("SC_PHYS_PAGES")
                page_sz = os.sysconf("SC_PAGE_SIZE")
                if pages > 0 and page_sz > 0:
                    return (pages * page_sz) / float(1024 ** 3)
    except Exception:
        pass
    return 8.0


def detect_available_ram_gb() -> float:
    """Detect currently available/reclaimable physical RAM in GiB across Windows, macOS, and Linux."""
    try:
        if sys.platform == "win32":
            class MEMORYSTATUSEX(ctypes.Structure):
                _fields_ = [
                    ("dwLength", ctypes.c_ulong),
                    ("dwMemoryLoad", ctypes.c_ulong),
                    ("ullTotalPhys", ctypes.c_ulonglong),
                    ("ullAvailPhys", ctypes.c_ulonglong),
                    ("ullTotalPageFile", ctypes.c_ulonglong),
                    ("ullAvailPageFile", ctypes.c_ulonglong),
                    ("ullTotalVirtual", ctypes.c_ulonglong),
                    ("ullAvailVirtual", ctypes.c_ulonglong),
                    ("ullAvailExtendedVirtual", ctypes.c_ulonglong),
                ]

            stat_mem = MEMORYSTATUSEX()
            stat_mem.dwLength = ctypes.sizeof(MEMORYSTATUSEX)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(stat_mem)):
                avail = stat_mem.ullAvailPhys / float(1024 ** 3)
                if avail > 0.0:
                    return avail
        elif sys.platform == "darwin":
            for vm_cmd in ("vm_stat", "/usr/bin/vm_stat"):
                try:
                    proc = subprocess.run(
                        [vm_cmd],
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        errors="replace",
                        stdin=subprocess.DEVNULL,
                        timeout=5,
                        creationflags=_SUBPROCESS_FLAGS,
                    )
                    if proc.returncode == 0 and proc.stdout:
                        m_ps = re.search(r"page size of (\d+) bytes", proc.stdout)
                        page_sz = int(m_ps.group(1)) if m_ps else 4096
                        pages_avail = 0
                        for label in ("Pages free", "Pages inactive", "Pages speculative", "Pages purgeable"):
                            m = re.search(rf"^{re.escape(label)}:\s+(\d+)\.", proc.stdout, re.M)
                            if m:
                                pages_avail += int(m.group(1))
                        if pages_avail > 0:
                            return (pages_avail * page_sz) / float(1024 ** 3)
                except OSError:
                    continue
        else:
            meminfo = Path("/proc/meminfo")
            if meminfo.is_file():
                vals: dict[str, int] = {}
                for line in meminfo.read_text(encoding="utf-8", errors="replace").splitlines():
                    parts = line.split()
                    if len(parts) >= 2 and parts[1].isdigit():
                        vals[parts[0].rstrip(":")] = int(parts[1])
                if "MemAvailable" in vals:
                    return vals["MemAvailable"] / float(1024 ** 2)
                fallback_kb = vals.get("MemFree", 0) + vals.get("Buffers", 0) + vals.get("Cached", 0)
                if fallback_kb > 0:
                    return fallback_kb / float(1024 ** 2)
    except Exception:
        pass
    return detect_total_ram_gb() * 0.75


def default_adaptive_jobs() -> int:
    """RAM-safe adaptive concurrency: min(cpu_count, max(2, int(total_ram_gb // 2)))."""
    cpu_cnt = os.cpu_count() or 4
    ram_gb = detect_total_ram_gb()
    jobs = max(1, min(cpu_cnt, max(2, int(ram_gb // 2))))
    if sys.platform == "win32":
        jobs = min(jobs, 60)
    return jobs


def compute_stage_worker_counts(jobs: int) -> tuple[int, int, int, float]:
    """Compute per-stage RAM-capped worker counts (gcc_jobs, shader_jobs, romfs_jobs, usable_gb)."""
    usable_gb = max(1.0, detect_available_ram_gb())
    gcc_jobs = max(1, min(jobs, int(usable_gb // 1.5)))
    shader_jobs = max(1, min(jobs, int(usable_gb // 0.6)))
    romfs_jobs = max(1, min(jobs, int(usable_gb // 0.75)))
    if sys.platform == "win32":
        gcc_jobs = min(gcc_jobs, 60)
        shader_jobs = min(shader_jobs, 60)
        romfs_jobs = min(romfs_jobs, 60)
    return gcc_jobs, shader_jobs, romfs_jobs, usable_gb


def exe_candidates(name: str) -> tuple[str, ...]:
    if sys.platform == "win32":
        if name.lower().endswith(".exe"):
            return (name,)
        return (f"{name}.exe", name)
    return (name,)


def find_executable_in_dirs(
    name: str,
    dirs: list[Path],
    allow_system_path: bool = True,
) -> Path | None:
    """Locate a binary across prioritized directories, then optionally system PATH."""
    names = exe_candidates(name)
    for d in dirs:
        if not d or not d.is_dir():
            continue
        for cand_name in names:
            p = d / cand_name
            if p.is_file():
                return p.resolve()
    if allow_system_path:
        for cand_name in names:
            found = shutil.which(cand_name)
            if found and Path(found).is_file():
                return Path(found).resolve()
        if sys.platform == "darwin":
            for fallback_dir in (Path("/opt/homebrew/bin"), Path("/usr/local/bin")):
                for cand_name in names:
                    p = fallback_dir / cand_name
                    if p.is_file():
                        return p.resolve()
    return None


def stage_file(src: Path, dst: Path) -> None:
    """Stage a single file via CoW clone or hardlink on same FS, falling back to atomic copy2.

    Always produces a real regular file (NEVER a symlink, which Wii U / NUSPacker forbids).
    """
    src_res = src.resolve()
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists() and not dst.is_symlink():
        try:
            if os.path.samefile(src_res, dst):
                return
        except OSError:
            pass
    if dst.exists() or dst.is_symlink():
        _unlink_with_retry(dst)

    # 1. Copy-on-Write clone (APFS on macOS, Btrfs/XFS on Linux)
    if sys.platform == "darwin":
        rc = subprocess.run(
            ["cp", "-c", str(src_res), str(dst)],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            creationflags=_SUBPROCESS_FLAGS,
        )
        if rc.returncode == 0 and dst.is_file() and not dst.is_symlink():
            return
    elif sys.platform.startswith("linux"):
        rc = subprocess.run(
            ["cp", "--reflink=always", str(src_res), str(dst)],
            capture_output=True,
            stdin=subprocess.DEVNULL,
            creationflags=_SUBPROCESS_FLAGS,
        )
        if rc.returncode == 0 and dst.is_file() and not dst.is_symlink():
            return

    # 2. Hardlink (instant & zero extra bytes on same filesystem across POSIX & Windows NTFS)
    try:
        os.link(src_res, dst)
        return
    except OSError:
        pass

    # 3. Full copy fallback (cross-filesystem / FAT32 / exFAT) -- atomic via .tmp + replace
    tmp = dst.with_name(f"{dst.name}.{os.getpid()}.tmp")
    try:
        shutil.copy2(src_res, tmp)
        retry_win_io(os.replace, tmp, dst)
    except Exception:
        _unlink_with_retry(tmp)
        raise


def safe_rmtree(path: Path) -> None:
    if not path.exists() and not path.is_symlink():
        return
    if path.is_symlink() or path.is_file():
        _unlink_with_retry(path)
        return

    def _clear_ro_and_retry(func, p, _exc):
        try:
            os.chmod(p, stat.S_IWRITE | stat.S_IREAD | (stat.S_IEXEC if os.path.isdir(p) else 0))
        except OSError:
            pass
        retry_win_io(func, p)

    def _do_rmtree():
        if not path.exists() and not path.is_symlink():
            return
        if sys.version_info >= (3, 12):
            shutil.rmtree(path, onexc=_clear_ro_and_retry)
        else:
            shutil.rmtree(path, onerror=_clear_ro_and_retry)

    retry_win_io(_do_rmtree)


# ---------------------------------------------------------------------------
# Progress Reporter (Human + NDJSON for Rust/Tauri UI)
# ---------------------------------------------------------------------------
class ProgressReporter:
    def __init__(self, json_mode: bool, log_dir: Path | None = None):
        self.json_mode = json_mode
        self.log_dir = log_dir
        if self.log_dir is not None:
            self.log_dir.mkdir(parents=True, exist_ok=True)

    def progress(self, stage: str, percent: int, current: int, total: int, detail: str) -> None:
        pct = max(0, min(100, int(percent)))
        if self.json_mode:
            payload = {
                "event": "progress",
                "stage": stage,
                "percent": pct,
                "current": int(current),
                "total": int(total),
                "detail": detail,
            }
            sys.stdout.write(json.dumps(payload, ensure_ascii=False) + "\n")
            sys.stdout.flush()
        else:
            sys.stdout.write(f"[{stage:14s} | {pct:3d}%] ({current}/{total}) {detail}\n")
            sys.stdout.flush()

    def info(self, stage: str, msg: str) -> None:
        if self.json_mode:
            sys.stderr.write(f"[{stage}] {msg}\n")
            sys.stderr.flush()
        else:
            sys.stdout.write(f"  [{stage}] {msg}\n")
            sys.stdout.flush()

    def warn(self, stage: str, msg: str) -> None:
        sys.stderr.write(f"WARNING [{stage}]: {msg}\n")
        sys.stderr.flush()

    def error(self, stage: str, detail: str) -> None:
        if self.json_mode:
            payload = {
                "event": "error",
                "stage": stage,
                "detail": detail,
            }
            sys.stdout.write(json.dumps(payload, ensure_ascii=False) + "\n")
            sys.stdout.flush()
        sys.stderr.write(f"ERROR [{stage}]: {detail}\n")
        sys.stderr.flush()

    def complete(self, out_title_dir: Path, summary: dict) -> None:
        if self.json_mode:
            payload = {
                "event": "complete",
                "stage": "complete",
                "percent": 100,
                "out_title_dir": str(out_title_dir),
                "summary": summary,
            }
            sys.stdout.write(json.dumps(payload, ensure_ascii=False) + "\n")
            sys.stdout.flush()
        else:
            sys.stdout.write(f"\nDONE: ACNH Wii U title ready at {out_title_dir}\n")
            sys.stdout.flush()


# ---------------------------------------------------------------------------
# Atomic Checkpoint Manager
# ---------------------------------------------------------------------------
class CheckpointStore:
    def __init__(self, path: Path):
        self.path = path
        self.data: dict = self._load()

    def _load(self) -> dict:
        if self.path.is_file():
            try:
                loaded = json.loads(self.path.read_text(encoding="utf-8"))
                if isinstance(loaded, dict) and loaded.get("schema_version") == CHECKPOINT_SCHEMA_VERSION:
                    loaded.setdefault("stages", {})
                    return loaded
            except Exception:
                pass
        return {
            "schema_version": CHECKPOINT_SCHEMA_VERSION,
            "pipeline_version": PIPELINE_VERSION,
            "created_at": utc_now_iso(),
            "updated_at": utc_now_iso(),
            "stages": {},
        }

    def stage_state(self, stage: str) -> dict:
        return self.data["stages"].setdefault(stage, {})

    def is_stage_done(self, stage: str) -> bool:
        return self.data["stages"].get(stage, {}).get("status") == "done"

    def mark_stage_in_progress(self, stage: str, **extra) -> None:
        st = self.stage_state(stage)
        st["status"] = "in_progress"
        st.setdefault("started_at", utc_now_iso())
        st.update(extra)
        self.save()

    def mark_stage_done(self, stage: str, **extra) -> None:
        st = self.stage_state(stage)
        st["status"] = "done"
        st["completed_at"] = utc_now_iso()
        st.update(extra)
        self.save()

    def save(self) -> None:
        self.data["updated_at"] = utc_now_iso()
        self.path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.path.with_suffix(".json.tmp")
        content = json.dumps(self.data, indent=2, sort_keys=True) + "\n"
        with tmp.open("w", encoding="utf-8", newline="\n") as f:
            f.write(content)
            f.flush()
            try:
                os.fsync(f.fileno())
            except OSError:
                pass
        retry_win_io(os.replace, tmp, self.path)


# ---------------------------------------------------------------------------
# Kit Layout Resolver (Clean-Room Kit + Dev Repo Fallbacks)
# ---------------------------------------------------------------------------
class KitLayout:
    """Resolves every tool, binary, data file, runtime pack, template, and devkitPro path."""

    def __init__(self, kit_dir: Path, runtime_dir: Path | None = None):
        self.kit_dir = kit_dir.resolve()
        self.tools_dir = self.kit_dir / "tools"
        self.data_dir = self.kit_dir / "data"
        self.bin_dir = self.kit_dir / "bin"
        self.runtime_dir = (
            runtime_dir.resolve() if runtime_dir is not None else (self.kit_dir / "runtime_pack").resolve()
        )
        self.devkitpro_dir = self._resolve_devkitpro()

    def _resolve_devkitpro(self) -> Path | None:
        candidates: list[Path] = [self.kit_dir / "devkitpro"]
        env_dkp = os.environ.get("DEVKITPRO")
        if env_dkp:
            candidates.append(Path(env_dkp))
        if sys.platform == "win32":
            candidates.extend([Path("C:/devkitPro"), Path("C:/opt/devkitpro")])
        else:
            candidates.append(Path("/opt/devkitpro"))
        for cand in candidates:
            if cand.is_dir() and ((cand / "devkitPPC").is_dir() or (cand / "tools").is_dir()):
                return cand.resolve()
        return None

    def _first_file(self, candidates: list[Path], label: str) -> Path:
        for c in candidates:
            if c.is_file():
                return c.resolve()
        tried = ", ".join(str(c) for c in candidates)
        raise FileNotFoundError(f"Missing required {label} (checked: {tried})")

    def _first_dir(self, candidates: list[Path], label: str) -> Path:
        for c in candidates:
            if c.is_dir():
                return c.resolve()
        tried = ", ".join(str(c) for c in candidates)
        raise FileNotFoundError(f"Missing required {label} directory (checked: {tried})")

    @property
    def acnh_rpx(self) -> Path:
        return self._first_file(
            [
                self.runtime_dir / CANONICAL_RPX_NAME,
                self.kit_dir / "runtime_pack" / CANONICAL_RPX_NAME,
                self.kit_dir / "build" / CANONICAL_RPX_NAME,
            ],
            "acnh.rpx",
        )

    @property
    def acnh_rt_rpl(self) -> Path:
        return self._first_file(
            [
                self.runtime_dir / CANONICAL_RT_RPL_NAME,
                self.kit_dir / "runtime_pack" / CANONICAL_RT_RPL_NAME,
                self.kit_dir / "build" / CANONICAL_RT_RPL_NAME,
            ],
            "acnh_rt.rpl",
        )

    @property
    def acnh_rt_def(self) -> Path:
        return self._first_file(
            [
                self.runtime_dir / "acnh_rt.def",
                self.kit_dir / "runtime_pack" / "acnh_rt.def",
                self.kit_dir / "build" / "acnh_rt.def",
                self.tools_dir / "recomp" / "acnh_rt.def",
            ],
            "acnh_rt.def",
        )

    @property
    def include_dir(self) -> Path:
        return self._first_dir(
            [
                self.runtime_dir / "include",
                self.kit_dir / "runtime_pack" / "include",
                self.kit_dir / "runtime" / "include",
            ],
            "runtime include",
        )

    @property
    def rt_h(self) -> Path:
        p = self.include_dir / "rt.h"
        if not p.is_file():
            raise FileNotFoundError(f"Missing rt.h in {self.include_dir}")
        return p

    @property
    def templates_dir(self) -> Path:
        return self._first_dir(
            [
                self.runtime_dir / "templates",
                self.kit_dir / "runtime_pack" / "templates",
                self.tools_dir / "packaging" / "templates",
            ],
            "XML templates",
        )

    def template_xml(self, filename: str) -> Path:
        return self._first_file(
            [
                self.runtime_dir / "templates" / filename,
                self.kit_dir / "runtime_pack" / "templates" / filename,
                self.tools_dir / "packaging" / "templates" / filename,
            ],
            f"template {filename}",
        )

    @property
    def hot_main_addrs(self) -> Path:
        return self._first_file(
            [
                self.data_dir / "hot_main_addrs.txt",
                self.kit_dir / "build" / "hot_main_addrs.txt",
            ],
            "hot_main_addrs.txt",
        )

    @property
    def sdk_reachable_addrs(self) -> Path:
        return self._first_file(
            [
                self.data_dir / "sdk_reachable_addrs.txt",
                self.kit_dir / "build" / "sdk_reachable_addrs.txt",
            ],
            "sdk_reachable_addrs.txt",
        )

    @property
    def hle_symbols(self) -> Path:
        return self._first_file(
            [
                self.tools_dir / "recomp" / "hle_symbols_wiiu.txt",
                self.data_dir / "hle_symbols_wiiu.txt",
            ],
            "hle_symbols_wiiu.txt",
        )

    @property
    def shader_variants(self) -> Path:
        return self._first_file(
            [
                self.data_dir / "shader_variants.txt",
            ],
            "shader_variants.txt",
        )

    def tool_script(self, rel_path: str) -> Path:
        p = self.tools_dir / rel_path
        if not p.is_file():
            raise FileNotFoundError(f"Missing kit tool script: {p}")
        return p.resolve()

    def native_bin(self, name: str, extra_dirs: list[Path] | None = None, required: bool = True) -> Path | None:
        search_dirs = [self.bin_dir]
        if extra_dirs:
            search_dirs.extend(extra_dirs)
        found = find_executable_in_dirs(name, search_dirs, allow_system_path=not required)
        if found is None and required:
            tried = ", ".join(str(d) for d in search_dirs)
            raise FileNotFoundError(f"Missing native helper binary '{name}' (checked: {tried})")
        return found

    def ffmpeg_bin(self) -> Path | None:
        """Locate ffmpeg, checking kit's bin/ directory FIRST before system PATH."""
        return find_executable_in_dirs("ffmpeg", [self.bin_dir], allow_system_path=True)

    def ffprobe_bin(self) -> Path | None:
        """Locate ffprobe, checking kit's bin/ directory FIRST before system PATH."""
        return find_executable_in_dirs("ffprobe", [self.bin_dir], allow_system_path=True)

    def base_env(self, include_devkitpro: bool = False) -> dict[str, str]:
        env = os.environ.copy()
        for pollute_key in ("PYTHONPATH", "PYTHONHOME", "VIRTUAL_ENV", "CONDA_PREFIX", "PYTHONUSERBASE"):
            env.pop(pollute_key, None)
        env["PYTHONNOUSERSITE"] = "1"
        env["PYTHONUNBUFFERED"] = "1"
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        env["PYTHONUTF8"] = "1"
        env["PYTHONIOENCODING"] = "utf-8"
        prepend: list[str] = []
        if self.bin_dir.is_dir():
            prepend.append(str(self.bin_dir))
        if include_devkitpro and self.devkitpro_dir is not None:
            dkp = self.devkitpro_dir
            env["DEVKITPRO"] = str(dkp)
            env["DEVKITPPC"] = str(dkp / "devkitPPC")
            for sub in (dkp / "tools" / "bin", dkp / "devkitPPC" / "bin"):
                if sub.is_dir():
                    prepend.append(str(sub))
        if prepend:
            old_path = env.get("PATH", "")
            env["PATH"] = os.pathsep.join(prepend + ([old_path] if old_path else []))
        return env


def run_step_cmd(
    cmd: list[str],
    stage: str,
    desc: str,
    env: dict[str, str],
    reporter: ProgressReporter,
    log_path: Path | None = None,
    cwd: Path | None = None,
    capture_stdout: bool = False,
) -> subprocess.CompletedProcess[str]:
    """Execute a child command with UTF-8 encoding and clean log capture."""
    proc = subprocess.run(
        cmd,
        env=env,
        cwd=str(cwd) if cwd else None,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        creationflags=_SUBPROCESS_FLAGS,
    )
    if log_path is not None:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        with log_path.open("a", encoding="utf-8", newline="\n") as lf:
            lf.write(f"\n=== [{utc_now_iso()}] {desc} ===\n")
            lf.write("CMD: " + " ".join(cmd) + "\n")
            lf.write(f"EXIT: {proc.returncode}\n")
            if proc.stdout:
                lf.write("--- STDOUT ---\n" + proc.stdout + "\n")
            if proc.stderr:
                lf.write("--- STDERR ---\n" + proc.stderr + "\n")

    if proc.returncode != 0:
        tail_err = (proc.stderr or proc.stdout or "").strip().splitlines()[-15:]
        tail_msg = "\n".join(tail_err)
        log_hint = f" (see {log_path})" if log_path else ""
        raise PipelineError(
            stage,
            f"{desc} failed with exit code {proc.returncode}{log_hint}\n{tail_msg}",
        )
    if not capture_stdout and not reporter.json_mode and proc.stdout:
        for line in proc.stdout.strip().splitlines()[-3:]:
            reporter.info(stage, line)
    return proc


# ---------------------------------------------------------------------------
# Cafe OS RPX / RPL SHT_RPL_FILEINFO Sizing (from stage_title.py)
# ---------------------------------------------------------------------------
def rpl_fileinfo_sizes(path: Path) -> tuple[int, int, int]:
    """Return (text_plus_tramp_bytes, load_bytes, data_bytes) for a Cafe OS RPX/RPL.

    Reads SHT_RPL_FILEINFO directly (big-endian ELF32, decompressing SHF_RPL_ZLIB when set).
    Falls back to summing SHF_ALLOC ELF sections partitioned by Cafe OS address space.
    """
    raw = path.read_bytes()
    if len(raw) < 52 or raw[:4] != b"\x7fELF":
        est = path.stat().st_size * 3
        return est, 0, 0

    e_shoff = struct.unpack_from(">I", raw, 32)[0]
    e_shentsize, e_shnum = struct.unpack_from(">HH", raw, 46)
    sec_text = 0
    sec_load = 0
    sec_data = 0
    fi_sizes: tuple[int, int, int] | None = None

    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if off + 24 > len(raw):
            break
        sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from(">IIIII", raw, off + 4)
        is_zlib = bool(sh_flags & SHF_RPL_ZLIB)
        if sh_type == SHT_RPL_FILEINFO:
            if is_zlib:
                fi_raw = zlib.decompress(raw[sh_offset + 4 : sh_offset + sh_size])
            else:
                fi_raw = raw[sh_offset : sh_offset + sh_size]
            if len(fi_raw) >= 40:
                vals = struct.unpack_from(">IIIIIIIIII", fi_raw, 0)
                fi_text = vals[1] + vals[9]  # textSize + trampAddition
                fi_data = vals[3]            # dataSize
                fi_load = vals[5]            # loadSize
                fi_sizes = (fi_text, fi_load, fi_data)
        if sh_flags & SHF_ALLOC:
            uncomp = struct.unpack_from(">I", raw, sh_offset)[0] if is_zlib else sh_size
            if CAFE_DATAMEM_LO <= sh_addr < CAFE_LOADMEM_LO:
                sec_data += uncomp
            elif sh_addr >= CAFE_LOADMEM_LO:
                sec_load += uncomp
            elif sh_type != SHT_NOBITS:
                sec_text += uncomp

    if fi_sizes is not None:
        return fi_sizes
    return sec_text, sec_load, sec_data


def compute_max_codesize(code_bins: list[Path]) -> tuple[int, dict]:
    """Compute exact Cafe OS `cos.xml` `max_codesize` from SHT_RPL_FILEINFO across all RPX/RPLs.

    Excludes datamem (.rodata/.data/.bss at 0x10000000) which Cafe OS allocates in MEM2.
    Enforces floor 0x09400000 (148 MiB) and cap 0x0E000000 (224 MiB).
    """
    total_text = 0
    total_load = 0
    total_data = 0
    total_code_aligned = 0
    modules = []
    for b in code_bins:
        text_sz, load_sz, data_sz = rpl_fileinfo_sizes(b)
        total_text += text_sz
        total_load += load_sz
        total_data += data_sz
        total_code_aligned += align_up(text_sz, CAFE_CODE_ALIGN) + align_up(load_sz, CAFE_CODE_ALIGN)
        modules.append(
            {
                "name": b.name,
                "disk_bytes": b.stat().st_size,
                "text_bytes": text_sz,
                "load_bytes": load_sz,
                "data_bytes": data_sz,
            }
        )

    needed = ((total_code_aligned + 0x00100000 + 0x000FFFFF) // 0x00100000) * 0x00100000
    max_codesize = max(MIN_MAX_CODESIZE, min(MAX_MAX_CODESIZE, needed))
    stats = {
        "total_text": total_text,
        "total_load": total_load,
        "total_data": total_data,
        "total_code_aligned": total_code_aligned,
        "needed": needed,
        "max_codesize": max_codesize,
        "modules": modules,
    }
    return max_codesize, stats


# ---------------------------------------------------------------------------
# 100% Clean-Room Wii U Meta Asset Generators (ZERO Nintendo Template Files!)
# ---------------------------------------------------------------------------
def _load_clean_font(size: int):
    """Cross-platform sans-serif font discovery with clean PIL built-in fallback."""
    from PIL import ImageFont

    candidates: list[str] = []
    if sys.platform == "darwin":
        candidates.extend(
            [
                "/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf",
                "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
                "/System/Library/Fonts/Helvetica.ttc",
            ]
        )
    elif sys.platform == "win32":
        windir = os.environ.get("WINDIR", "C:/Windows")
        candidates.extend(
            [
                f"{windir}/Fonts/arialbd.ttf",
                f"{windir}/Fonts/segoeuib.ttf",
                f"{windir}/Fonts/arial.ttf",
            ]
        )
    else:
        candidates.extend(
            [
                "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
                "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
            ]
        )

    for font_path in candidates:
        if Path(font_path).is_file():
            try:
                return ImageFont.truetype(font_path, size)
            except Exception:
                continue
    return ImageFont.load_default()


def write_wiiu_tga(img, out_path: Path, alpha: bool) -> None:
    """Write an uncompressed bottom-left-origin TGA 2.0 matching Nintendo Wii U Cafe OS spec."""
    w, h = img.size
    if alpha:
        rgba = img.convert("RGBA")
        px = rgba.tobytes()
        row_bytes = w * 4
        raw = bytearray(w * h * 4)
        for y in range(h):
            src_off = (h - 1 - y) * row_bytes
            dst_off = y * row_bytes
            for x in range(0, row_bytes, 4):
                raw[dst_off + x + 0] = px[src_off + x + 2]  # B
                raw[dst_off + x + 1] = px[src_off + x + 1]  # G
                raw[dst_off + x + 2] = px[src_off + x + 0]  # R
                raw[dst_off + x + 3] = px[src_off + x + 3]  # A
        bpp, desc = 32, 0x08
    else:
        rgb = img.convert("RGB")
        px = rgb.tobytes()
        row_bytes = w * 3
        raw = bytearray(w * h * 3)
        for y in range(h):
            src_off = (h - 1 - y) * row_bytes
            dst_off = y * row_bytes
            for x in range(0, row_bytes, 3):
                raw[dst_off + x + 0] = px[src_off + x + 2]  # B
                raw[dst_off + x + 1] = px[src_off + x + 1]  # G
                raw[dst_off + x + 2] = px[src_off + x + 0]  # R
        bpp, desc = 24, 0x00

    header = struct.pack(
        "<BBBHHBHHHHBB",
        0, 0, 2,
        0, 0, 0,
        0, 0,
        w, h,
        bpp, desc,
    )
    _atomic_write_bytes(out_path, header + bytes(raw) + TGA_FOOTER)


def _write_pure_python_wiiu_tga(
    out_path: Path,
    width: int,
    height: int,
    alpha: bool,
    kind: str = "banner",
) -> None:
    """Zero-dependency pure-Python TGA 2.0 fallback if PIL/Pillow fails during Stage 5."""
    bpp = 32 if alpha else 24
    desc = 0x08 if alpha else 0x00
    stride = 4 if alpha else 3
    raw = bytearray(width * height * stride)
    horizon_y = int(height * 0.64)
    shore_y = int(height * 0.84)

    for y_tga in range(height):
        # TGA is bottom-left origin; y_top == 0 is top of image
        y_top = height - 1 - y_tga
        row_off = y_tga * width * stride
        if kind == "logo":
            in_y = 2 <= y_top <= height - 3
            border_y = y_top in (2, 3, height - 4, height - 3)
            for x in range(width):
                off = row_off + x * stride
                in_x = 2 <= x <= width - 3
                if not (in_x and in_y):
                    raw[off : off + 4] = b"\x00\x00\x00\x00"
                elif border_y or x in (2, 3, width - 4, width - 3):
                    raw[off : off + 4] = bytes((236, 252, 255, 255))
                else:
                    raw[off : off + 4] = bytes((118, 186, 92, 235))
        else:
            if y_top < horizon_y:
                t = y_top / float(max(1, horizon_y - 1))
                r = int(96 + (208 - 96) * t)
                g = int(174 + (242 - 174) * t)
                b = int(248 + (252 - 248) * t)
            elif y_top < shore_y:
                t = (y_top - horizon_y) / float(max(1, shore_y - horizon_y - 1))
                r = int(76 + (152 - 76) * t)
                g = int(184 + (234 - 184) * t)
                b = int(236 + (240 - 236) * t)
            else:
                t = (y_top - shore_y) / float(max(1, height - shore_y - 1))
                r = int(246 + (238 - 246) * t)
                g = int(232 + (214 - 232) * t)
                b = int(180 + (152 - 180) * t)
            if alpha:
                row_bytes = bytes((b, g, r, 255)) * width
            else:
                row_bytes = bytes((b, g, r)) * width
            raw[row_off : row_off + width * stride] = row_bytes

    header = struct.pack(
        "<BBBHHBHHHHBB",
        0, 0, 2,
        0, 0, 0,
        0, 0,
        width, height,
        bpp, desc,
    )
    _atomic_write_bytes(out_path, header + bytes(raw) + TGA_FOOTER)


def _make_rounded_mask(size: tuple[int, int], radius: int):
    from PIL import Image, ImageDraw

    mask = Image.new("L", size, 0)
    draw = ImageDraw.Draw(mask)
    draw.rounded_rectangle([0, 0, size[0] - 1, size[1] - 1], radius=radius, fill=255)
    return mask


def _build_procedural_island_icon(size: int = 256):
    """100% clean-room procedural island/leaf fallback icon when --control-icon is omitted."""
    from PIL import Image, ImageDraw

    img = Image.new("RGBA", (size, size), (120, 206, 214, 255))
    draw = ImageDraw.Draw(img)
    for y in range(size):
        t = y / float(max(1, size - 1))
        r = int(112 + (236 - 112) * t)
        g = int(206 + (246 - 206) * t)
        b = int(214 + (208 - 214) * t)
        draw.line([(0, y), (size - 1, y)], fill=(r, g, b, 255))

    # Ocean horizon band and sandy island arc
    draw.rectangle([0, int(size * 0.56), size, size], fill=(90, 192, 206, 255))
    draw.ellipse(
        [int(size * 0.08), int(size * 0.48), int(size * 0.92), int(size * 0.98)],
        fill=(248, 232, 178, 255),
    )
    draw.ellipse(
        [int(size * 0.16), int(size * 0.52), int(size * 0.84), int(size * 0.92)],
        fill=(110, 196, 114, 255),
    )

    # Stylized clean-room leaf emblem centered in upper half
    draw.ellipse(
        [int(size * 0.28), int(size * 0.16), int(size * 0.72), int(size * 0.58)],
        fill=(76, 178, 96, 255),
        outline=(255, 252, 236, 255),
        width=max(3, size // 42),
    )
    draw.line(
        [(int(size * 0.50), int(size * 0.22)), (int(size * 0.50), int(size * 0.64))],
        fill=(255, 252, 236, 255),
        width=max(3, size // 48),
    )
    return img


def _parse_sarc_entries(raw: bytes) -> list[tuple[str, bytes]]:
    """Minimal pure-Python SARC reader (for reading user's own Switch RomFS Layout archives)."""
    if len(raw) < 0x20 or raw[:4] != b"SARC":
        return []
    hdr_sz, bom, _fsz, data_off = struct.unpack_from("<HHII", raw, 4)
    if bom != 0xFEFF or hdr_sz < 0x14 or hdr_sz + 12 > len(raw):
        return []
    sfat_off = hdr_sz
    if raw[sfat_off : sfat_off + 4] != b"SFAT":
        return []
    sfat_hdr, node_cnt, _hkey = struct.unpack_from("<HHI", raw, sfat_off + 4)
    sfnt_off = sfat_off + sfat_hdr + node_cnt * 16
    if sfnt_off + 8 > len(raw) or raw[sfnt_off : sfnt_off + 4] != b"SFNT":
        return []
    sfnt_hdr = struct.unpack_from("<H", raw, sfnt_off + 4)[0]
    names_base = sfnt_off + sfnt_hdr
    entries: list[tuple[str, bytes]] = []
    for i in range(node_cnt):
        _nh, flags_off, ds, de = struct.unpack_from("<IIII", raw, sfat_off + sfat_hdr + i * 16)
        noff = (flags_off & 0xFFFFFF) * 4
        if names_base + noff >= len(raw):
            continue
        end = raw.find(b"\x00", names_base + noff)
        if end < 0:
            continue
        nm = raw[names_base + noff : end].decode("utf-8", errors="replace")
        abs_s = data_off + ds
        abs_e = data_off + de
        if 0 <= abs_s <= abs_e <= len(raw):
            entries.append((nm, raw[abs_s:abs_e]))
    return entries


def _decode_bntx_textures_from_zs(
    zs_path: Path,
    wanted_names: set[str],
    texdecode_bin: Path,
) -> dict[str, object]:
    """Decode named BNTX textures from a Zstd-compressed Switch Layout .zs archive via texdecode_cli."""
    try:
        from PIL import Image
        import zstandard

        if not zs_path.is_file() or not texdecode_bin.is_file():
            return {}

        raw = zstandard.ZstdDecompressor().decompress(zs_path.read_bytes(), max_output_size=32 * 1024 * 1024)

        # Unwrap outer SARC -> optional nested .arc SARC -> __Combined.bntx
        bntx_blobs: list[bytes] = []
        for _nm, blob in _parse_sarc_entries(raw):
            if blob[:4] == b"BNTX":
                bntx_blobs.append(blob)
            elif blob[:4] == b"SARC":
                for _nm2, blob2 in _parse_sarc_entries(blob):
                    if blob2[:4] == b"BNTX":
                        bntx_blobs.append(blob2)

        decoded: dict[str, object] = {}
        with tempfile.TemporaryDirectory(prefix="acnh-title-crest-", **_TMPDIR_KWARGS) as td:
            td_p = Path(td)
            for bntx in bntx_blobs:
                if len(bntx) < 0x50 or bntx[:8] != b"BNTX\x00\x00\x00\x00" or bntx[0x20:0x24] != b"NX  ":
                    continue
                tex_cnt, info_ptrs_off, data_blk_off = struct.unpack_from("<IQQ", bntx, 0x24)
                if tex_cnt == 0 or tex_cnt > 1024 or data_blk_off > len(bntx):
                    continue
                for idx in range(tex_cnt):
                    boff = struct.unpack_from("<Q", bntx, info_ptrs_off + idx * 8)[0]
                    if boff + 0x78 > data_blk_off or bntx[boff : boff + 4] != b"BRTI":
                        continue
                    _flags, _dim, tile_mode, _swz, _mip_cnt, _samples, fmt, _acc = struct.unpack_from(
                        "<BBHHHIII", bntx, boff + 0x10
                    )
                    w, h, _d, _arr_len, bh_log2 = struct.unpack_from("<IIIII", bntx, boff + 0x24)
                    img_sz = struct.unpack_from("<I", bntx, boff + 0x50)[0]
                    name_off, _parent_off, ptrs_off = struct.unpack_from("<QQQ", bntx, boff + 0x60)
                    if not (0 < name_off + 2 < data_blk_off):
                        continue
                    nlen = struct.unpack_from("<H", bntx, name_off)[0]
                    tname = bntx[name_off + 2 : name_off + 2 + nlen].decode("utf-8", errors="replace")
                    if tname not in wanted_names:
                        continue
                    data_off = struct.unpack_from("<Q", bntx, ptrs_off)[0]
                    if data_off + img_sz > len(bntx):
                        continue
                    in_p = td_p / f"in_{idx}.bin"
                    out_p = td_p / f"out_{idx}.rgba"
                    in_p.write_bytes(bntx[data_off : data_off + img_sz])
                    proc = subprocess.run(
                        [
                            str(texdecode_bin),
                            "--fmt", hex(fmt),
                            "--width", str(w),
                            "--height", str(h),
                            "--tile-mode", str(tile_mode),
                            "--bh-log2", str(bh_log2),
                            "--in", str(in_p),
                            "--out", str(out_p),
                        ],
                        stdin=subprocess.DEVNULL,
                        capture_output=True,
                        timeout=30,
                        creationflags=_SUBPROCESS_FLAGS,
                    )
                    if proc.returncode == 0 and out_p.is_file() and out_p.stat().st_size == w * h * 4:
                        decoded[tname] = Image.frombytes("RGBA", (w, h), out_p.read_bytes())
        return decoded
    except Exception:
        return {}


def _safe_alpha_composite(dst, src, x: int, y: int) -> None:
    """Alpha-composite src onto dst at (x, y), clamping negative/out-of-bounds coordinates safely."""
    dw, dh = dst.size
    sw, sh = src.size
    if sw <= 0 or sh <= 0 or x >= dw or y >= dh or x + sw <= 0 or y + sh <= 0:
        return
    sx = max(0, -x)
    sy = max(0, -y)
    dx = max(0, x)
    dy = max(0, y)
    dst.alpha_composite(src, dest=(dx, dy), source=(sx, sy))


def _extract_acnh_title_crest(romfs_dir: Path | None, texdecode_bin: Path | None):
    """Extract the official transparent ACNH title crest from the user's own Switch v1.0.0 RomFS."""
    try:
        from PIL import Image, ImageFilter

        if romfs_dir is None or texdecode_bin is None or not texdecode_bin.is_file():
            return None

        # 1. Preferred HD crest from Layout/LTitleUSEU.Nin_NX_NVN.zs (774x496 plaque + 322x188 ticket)
        ltitle = romfs_dir / "Layout" / "LTitleUSEU.Nin_NX_NVN.zs"
        if ltitle.is_file():
            texs = _decode_bntx_textures_from_zs(
                ltitle,
                {"TitleLogoUSEUBaseShdw_00^w", "TitleLogoUSEUObj_00^w"},
                texdecode_bin,
            )
            base = texs.get("TitleLogoUSEUBaseShdw_00^w")
            ticket = texs.get("TitleLogoUSEUObj_00^w")
            if base is not None and ticket is not None:
                cw = max(816, base.width, 482 + ticket.width)
                ch = max(526, 30 + base.height, 8 + ticket.height)
                crest = Image.new("RGBA", (cw, ch), (0, 0, 0, 0))
                _safe_alpha_composite(crest, base, 0, 30)
                t_sh = Image.new("RGBA", ticket.size, (0, 0, 0, 0))
                t_sh.putalpha(ticket.getchannel("A").point(lambda a: int(a * 0.40)))
                t_sh = t_sh.filter(ImageFilter.GaussianBlur(radius=6))
                _safe_alpha_composite(crest, t_sh, 482, 8)
                _safe_alpha_composite(crest, ticket, 480, 2)
                bbox = crest.getbbox()
                return crest.crop(bbox) if bbox else crest
            if base is not None:
                bbox = base.getbbox()
                return base.crop(bbox) if bbox else base

        # 2. Fallback pre-assembled title logo from Layout/MovieTitleLogo.Nin_NX_NVN.zs (348x232)
        mlogo = romfs_dir / "Layout" / "MovieTitleLogo.Nin_NX_NVN.zs"
        if mlogo.is_file():
            texs = _decode_bntx_textures_from_zs(mlogo, {"MovieTitleLogo_US_EU^w"}, texdecode_bin)
            logo = texs.get("MovieTitleLogo_US_EU^w")
            if logo is not None:
                bbox = logo.getbbox()
                return logo.crop(bbox) if bbox else logo

        return None
    except Exception:
        return None


def _extract_opening_beach_frame(
    opening_movie: Path | None,
    ffmpeg_bin: Path | None,
    *,
    require: bool = False,
):
    """Extract the clean full-bleed 1920x1080 tropical beach & sky frame at t=58.0s from OpeningMovie.webm."""
    if not opening_movie or not opening_movie.is_file():
        return None
    if not ffmpeg_bin:
        if require:
            raise PipelineError(
                "stage_title",
                f"Missing required ffmpeg binary to extract beach splash frame from {opening_movie}",
            )
        return None
    try:
        from PIL import Image

        with tempfile.TemporaryDirectory(prefix="acnh-splash-frame-", **_TMPDIR_KWARGS) as td:
            frame_p = Path(td) / "beach_t58.png"
            proc = subprocess.run(
                [
                    str(ffmpeg_bin), "-y", "-hide_banner", "-loglevel", "error",
                    "-ss", "58.0",
                    "-i", str(opening_movie),
                    "-frames:v", "1",
                    str(frame_p),
                ],
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=30,
                creationflags=_SUBPROCESS_FLAGS,
            )
            if proc.returncode == 0 and frame_p.is_file() and frame_p.stat().st_size > 10000:
                with Image.open(frame_p) as im:
                    return im.convert("RGBA").copy()
            if require:
                err_tail = (proc.stderr or proc.stdout or "").strip()
                sz = frame_p.stat().st_size if frame_p.is_file() else 0
                raise PipelineError(
                    "stage_title",
                    f"ffmpeg failed to extract beach splash frame at t=58.0s from {opening_movie} "
                    f"(exit={proc.returncode}, output_bytes={sz}): {err_tail}",
                )
    except PipelineError:
        raise
    except Exception as exc:
        if require:
            raise PipelineError(
                "stage_title",
                f"Failed to extract beach splash frame from {opening_movie}: {exc}",
            ) from exc
        return None
    return None


def _composite_title_crest(canvas, crest, target_w: int, target_h: int):
    """Composite the transparent official ACNH title crest cleanly into the upper-middle sky."""
    from PIL import Image, ImageFilter

    resampling = getattr(Image, "Resampling", Image)
    if crest.width <= 0 or crest.height <= 0 or target_w <= 0 or target_h <= 0:
        return canvas.copy()

    crest_h = max(1, int(round(target_h * 0.54)))
    scale = crest_h / float(max(1, crest.height))
    crest_w = max(1, int(round(crest.width * scale)))
    max_w = max(1, int(round(target_w * 0.68)))
    if crest_w > max_w:
        scale = max_w / float(max(1, crest.width))
        crest_w = max_w
        crest_h = max(1, int(round(crest.height * scale)))
    crest_w = max(1, min(crest_w, target_w))
    crest_h = max(1, min(crest_h, target_h))

    crest_s = crest.resize((crest_w, crest_h), resampling.LANCZOS)
    cx = max(0, (target_w - crest_w) // 2)
    cy = max(0, min(target_h - crest_h, int(round(target_h * 0.09))))

    # Soft sky-tinted ambient shadow so the wooden plaque separates naturally from bright clouds
    sh_pad = max(18, target_h // 20)
    sh = Image.new("RGBA", (crest_w + sh_pad * 2, crest_h + sh_pad * 2), (0, 0, 0, 0))
    sh_alpha = crest_s.getchannel("A").point(lambda a: int(a * 0.34))
    sh_sil = Image.new("RGBA", crest_s.size, (18, 48, 72, 255))
    sh_sil.putalpha(sh_alpha)
    sh.paste(sh_sil, (sh_pad, sh_pad + max(3, target_h // 120)))
    sh = sh.filter(ImageFilter.GaussianBlur(radius=max(8, target_h // 52)))

    out = canvas.copy()
    _safe_alpha_composite(out, sh, cx - sh_pad, cy - sh_pad)
    _safe_alpha_composite(out, crest_s, cx, cy)
    return out


def _apply_subtle_vignette(canvas):
    """Apply a gentle edge vignette (<=8% corner darkening) for clean cinematic framing."""
    from PIL import Image

    resampling = getattr(Image, "Resampling", Image)
    w, h = canvas.size
    vw, vh = 160, 90
    alpha_bytes = bytearray(vw * vh)
    cx = (vw - 1) * 0.5
    cy = (vh - 1) * 0.5
    for y in range(vh):
        dy = (y - cy) / max(1.0, cy)
        dy2 = dy * dy
        row_off = y * vw
        for x in range(vw):
            dx = (x - cx) / max(1.0, cx)
            r2 = dx * dx + dy2
            # Smoothly darken outer corners only (r2 > 0.75) up to alpha ~22/255 (~8.5%)
            t = max(0.0, min(1.0, (r2 - 0.72) / 1.28))
            alpha_bytes[row_off + x] = int(round(22.0 * (t * t)))
    vig_a = Image.frombytes("L", (vw, vh), bytes(alpha_bytes)).resize((w, h), resampling.BILINEAR)
    vig = Image.new("RGBA", (w, h), (16, 44, 58, 255))
    vig.putalpha(vig_a)
    return Image.alpha_composite(canvas, vig)


def _build_cleanroom_banner(
    icon_src,
    target_w: int,
    target_h: int,
    *,
    beach_frame=None,
    title_crest=None,
    has_control_icon: bool = False,
):
    """Authentic full-bleed 16:9 TV (1280x720) / DRC (854x480) boot splash from user's own Switch dump.

    Priority 1: Full-bleed 1920x1080 tropical beach & sky scene extracted from OpeningMovie.webm
                (t=58.0s) with the official transparent ACNH title crest composited in the sky.
    Priority 2: Full-bleed 16:9 edge-to-edge composition from the user's Control NCA art
                (horizon-aligned blurred ambient island backdrop seamlessly edge-feathered into
                the centered full-height key art, with subtle vignette -- ZERO white box or pill).
    Priority 3: Clean-room tropical sky/ocean/beach horizon (with official title crest if decoded).
    """
    from PIL import Image, ImageDraw, ImageFilter

    resampling = getattr(Image, "Resampling", Image)

    # Priority 1: Authentic 16:9 ACNH beach & sky frame from user's OpeningMovie.webm
    if beach_frame is not None:
        canvas = beach_frame.resize((target_w, target_h), resampling.LANCZOS).convert("RGBA")
        if title_crest is not None:
            try:
                canvas = _composite_title_crest(canvas, title_crest, target_w, target_h)
            except Exception:
                pass
        return _apply_subtle_vignette(canvas)

    # Priority 2: Full-bleed edge-to-edge composition from user's Control NCA icon (no white card/pill)
    if has_control_icon and icon_src is not None:
        # Horizon-aligned blurred ambient backdrop so sky, ocean & grass align across the full width
        bg = icon_src.resize((target_w, target_h), resampling.LANCZOS).convert("RGBA")
        bg = bg.filter(ImageFilter.GaussianBlur(radius=max(18, target_w // 28)))

        # Full-height centered key art with smooth cosine horizontal edge feathering
        art_sz = max(1, min(target_w, target_h))
        art = icon_src.resize((art_sz, art_sz), resampling.LANCZOS).convert("RGBA")
        feather = max(1, min(art_sz // 2, max(24, int(round(art_sz * 0.14)))))
        mask_row = bytearray(art_sz)
        for x in range(art_sz):
            if x < feather:
                t = x / float(feather)
                mask_row[x] = int(round(255.0 * (0.5 - 0.5 * math.cos(math.pi * t))))
            elif x >= art_sz - feather:
                t = (art_sz - 1 - x) / float(feather)
                mask_row[x] = int(round(255.0 * (0.5 - 0.5 * math.cos(math.pi * t))))
            else:
                mask_row[x] = 255
        mask = Image.frombytes("L", (art_sz, 1), bytes(mask_row)).resize(
            (art_sz, art_sz), resampling.NEAREST
        )
        art.putalpha(mask)
        _safe_alpha_composite(bg, art, (target_w - art_sz) // 2, (target_h - art_sz) // 2)
        return _apply_subtle_vignette(bg)

    # Priority 3: Clean-room full-bleed tropical sky/ocean/beach horizon (no ugly cards or pills)
    canvas = Image.new("RGBA", (target_w, target_h), (124, 206, 232, 255))
    draw = ImageDraw.Draw(canvas)
    horizon_y = int(target_h * 0.64)
    shore_y = int(target_h * 0.84)
    for y in range(horizon_y):
        t = y / float(max(1, horizon_y - 1))
        r = int(96 + (208 - 96) * t)
        g = int(174 + (242 - 174) * t)
        b = int(248 + (252 - 248) * t)
        draw.line([(0, y), (target_w - 1, y)], fill=(r, g, b, 255))
    for y in range(horizon_y, shore_y):
        t = (y - horizon_y) / float(max(1, shore_y - horizon_y - 1))
        r = int(76 + (152 - 76) * t)
        g = int(184 + (234 - 184) * t)
        b = int(236 + (240 - 236) * t)
        draw.line([(0, y), (target_w - 1, y)], fill=(r, g, b, 255))
    for y in range(shore_y, target_h):
        t = (y - shore_y) / float(max(1, target_h - shore_y - 1))
        r = int(246 + (238 - 246) * t)
        g = int(232 + (214 - 232) * t)
        b = int(180 + (152 - 180) * t)
        draw.line([(0, y), (target_w - 1, y)], fill=(r, g, b, 255))
    if title_crest is not None:
        try:
            canvas = _composite_title_crest(canvas, title_crest, target_w, target_h)
        except Exception:
            pass
    return _apply_subtle_vignette(canvas)


def _build_cleanroom_boot_logo():
    """100% clean-room 170x42 RGBA Wii U corner logo (bootLogoTex.tga)."""
    from PIL import Image, ImageDraw

    w, h = 170, 42
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    draw.rounded_rectangle(
        [2, 2, w - 3, h - 3],
        radius=12,
        fill=(92, 186, 118, 235),
        outline=(255, 252, 236, 255),
        width=2,
    )
    font = _load_clean_font(16)
    text = "ACNH  Wii U"
    bbox = draw.textbbox((0, 0), text, font=font)
    tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
    draw.text(((w - tw) // 2, (h - th) // 2 - bbox[1] // 2), text, fill=(255, 253, 240, 255), font=font)
    return img


def _extract_btsnd_pcm_from_bwav(bwav_path: Path) -> bytes | None:
    """Pure-Python 48 kHz stereo s16be extractor for Switch RomFS BGM_Title.bwav (no ffmpeg needed).

    BWAV layout (little-endian, BOM 0xFEFF):
      +0x00: b"BWAV", +0x04: bom (0xFEFF), +0x0E: channels (uint16, 2 for stereo)
      Channel i entry at 0x10 + i * 0x4C:
        +0x00: codec (uint16; 0 = raw PCM16 LE)
        +0x04: sample_rate (uint32; 48000)
        +0x08: num_samples (uint32)
        +0x30: nonprefetch_data_offset (uint32)
    Returns 15.0s (720,000 frames) of interleaved 48 kHz stereo big-endian PCM16 with
    smooth 0.3s fade-in, 1.2s fade-out, and 0.85 gain (skipping leading silence > 0.1s).
    """
    try:
        if not bwav_path.is_file():
            return None
        data = bwav_path.read_bytes()
        if len(data) < 0x5C or data[:4] != b"BWAV":
            return None
        bom = struct.unpack_from("<H", data, 4)[0]
        if bom != 0xFEFF:
            return None
        ch_cnt = struct.unpack_from("<H", data, 0x0E)[0]
        if ch_cnt < 1 or len(data) < 0x10 + ch_cnt * 0x4C:
            return None

        ch_infos: list[tuple[int, int, int, int]] = []
        for c in range(min(ch_cnt, 2)):
            base = 0x10 + c * 0x4C
            codec = struct.unpack_from("<H", data, base + 0x00)[0]
            sr = struct.unpack_from("<I", data, base + 0x04)[0]
            nsamp = struct.unpack_from("<I", data, base + 0x08)[0]
            data_off = struct.unpack_from("<I", data, base + 0x30)[0]
            if codec != 0 or sr != 48000 or nsamp == 0 or data_off + nsamp * 2 > len(data):
                return None
            ch_infos.append((codec, sr, nsamp, data_off))

        nsamp = min(info[2] for info in ch_infos)
        if nsamp < 48000:
            return None
        off_l = ch_infos[0][3]
        off_r = ch_infos[1][3] if len(ch_infos) >= 2 else off_l

        sr = 48000
        max_frames = sr * 15  # 15.0s = 720,000 stereo frames
        fade_in_n = int(sr * 0.3)   # 0.3s = 14,400 frames
        fade_out_n = int(sr * 1.2)  # 1.2s = 57,600 frames
        gain = 0.85

        try:
            import numpy as np

            left_all = np.frombuffer(data, dtype="<i2", count=nsamp, offset=off_l)
            right_all = np.frombuffer(data, dtype="<i2", count=nsamp, offset=off_r)

            # Skip leading silence if > 0.1s (4,800 frames)
            probe_n = min(nsamp, sr * 10)
            nz = np.flatnonzero((np.abs(left_all[:probe_n].astype(np.int32)) > 64) | (np.abs(right_all[:probe_n].astype(np.int32)) > 64))
            if nz.size == 0:
                return None
            first_nz = int(nz[0])
            start = max(0, first_nz - 240) if first_nz > int(sr * 0.1) else 0

            n_frames = min(max_frames, nsamp - start)
            if n_frames <= 0:
                return None

            l_f = left_all[start : start + n_frames].astype(np.float32) * gain
            r_f = right_all[start : start + n_frames].astype(np.float32) * gain

            fi = min(fade_in_n, n_frames)
            if fi > 0:
                ramp_in = np.linspace(0.0, 1.0, fi, dtype=np.float32)
                l_f[:fi] *= ramp_in
                r_f[:fi] *= ramp_in

            fo = min(fade_out_n, n_frames)
            if fo > 0:
                ramp_out = np.linspace(1.0, 0.0, fo, dtype=np.float32)
                l_f[n_frames - fo :] *= ramp_out
                r_f[n_frames - fo :] *= ramp_out

            stereo = np.empty((n_frames, 2), dtype=">i2")
            stereo[:, 0] = np.clip(np.rint(l_f), -32768.0, 32767.0).astype(">i2")
            stereo[:, 1] = np.clip(np.rint(r_f), -32768.0, 32767.0).astype(">i2")
            pcm = stereo.tobytes()
            return pcm if any(pcm) else None
        except ImportError:
            import array

            left_arr = array.array("h")
            left_arr.frombytes(data[off_l : off_l + nsamp * 2])
            right_arr = array.array("h")
            right_arr.frombytes(data[off_r : off_r + nsamp * 2])
            if sys.byteorder != "little":
                left_arr.byteswap()
                right_arr.byteswap()

            first_nz = -1
            probe_n = min(nsamp, sr * 10)
            for i in range(probe_n):
                if abs(left_arr[i]) > 64 or abs(right_arr[i]) > 64:
                    first_nz = i
                    break
            if first_nz < 0:
                return None
            start = max(0, first_nz - 240) if first_nz > int(sr * 0.1) else 0
            n_frames = min(max_frames, nsamp - start)
            if n_frames <= 0:
                return None

            fi = min(fade_in_n, n_frames)
            fo = min(fade_out_n, n_frames)
            fo_start = n_frames - fo
            out_arr = array.array("h", [0]) * (n_frames * 2)
            for i in range(n_frames):
                env = gain
                if i < fi:
                    env *= i / float(fi)
                if i >= fo_start and fo > 0:
                    env *= (n_frames - 1 - i) / float(fo)
                lv = int(round(left_arr[start + i] * env))
                rv = int(round(right_arr[start + i] * env))
                out_arr[i * 2] = -32768 if lv < -32768 else (32767 if lv > 32767 else lv)
                out_arr[i * 2 + 1] = -32768 if rv < -32768 else (32767 if rv > 32767 else rv)
            if sys.byteorder != "big":
                out_arr.byteswap()
            pcm = out_arr.tobytes()
            return pcm if any(pcm) else None
    except Exception:
        return None


def build_cleanroom_boot_sound(
    out_path: Path,
    opening_movie: Path | None,
    ffmpeg_bin: Path | None,
    romfs_dir: Path | None = None,
) -> None:
    """Generate authentic Wii U bootSound.btsnd (48 kHz stereo s16be PCM + 8-byte header (2, 0)).

    Priority 1: Pure-Python extraction of official 48 kHz stereo ACNH Main Theme from user's
                <romfs_dir>/Sound/Resource/Stream/BGM_Title.bwav (no ffmpeg required!).
    Priority 2: OpeningMovie.webm audio via ffmpeg (if BGM_Title.bwav absent).
    Priority 3: Clean-room procedural 3-second island chord chime fallback.
    """
    # Priority 1: Direct pure-Python PCM16 read from user's BGM_Title.bwav
    if romfs_dir is not None:
        try:
            bgm_bwav = romfs_dir / "Sound" / "Resource" / "Stream" / "BGM_Title.bwav"
            pcm = _extract_btsnd_pcm_from_bwav(bgm_bwav)
            if pcm is not None and len(pcm) > 10000:
                _atomic_write_bytes(out_path, struct.pack(">II", 2, 0) + pcm)
                return
        except Exception:
            pass

    # Priority 2: OpeningMovie.webm via ffmpeg
    if ffmpeg_bin and opening_movie and opening_movie.is_file():
        try:
            with tempfile.TemporaryDirectory(prefix="acnh-btsnd-", **_TMPDIR_KWARGS) as td:
                pcm_p = Path(td) / "boot.pcm"
                proc = subprocess.run(
                    [
                        str(ffmpeg_bin), "-y", "-hide_banner", "-loglevel", "error",
                        "-i", str(opening_movie),
                        "-ss", "1.0", "-t", "15.0",
                        "-af", "afade=t=in:st=0:d=0.4,afade=t=out:st=13.5:d=1.5,volume=0.85",
                        "-ar", "48000", "-ac", "2", "-f", "s16be", str(pcm_p),
                    ],
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    timeout=60,
                    creationflags=_SUBPROCESS_FLAGS,
                )
                if proc.returncode == 0 and pcm_p.is_file() and pcm_p.stat().st_size > 10000:
                    pcm = pcm_p.read_bytes()
                    rem = len(pcm) % 4
                    if rem:
                        pcm = pcm[:-rem]
                    if len(pcm) > 0 and any(pcm):
                        _atomic_write_bytes(out_path, struct.pack(">II", 2, 0) + pcm)
                        return
        except Exception:
            pass

    # Priority 3: 100% clean-room procedural 3-second gentle island chord chime (48 kHz stereo s16be)
    sr = 48000
    n_frames = sr * 3
    notes = (523.25, 659.25, 783.99, 1046.50)  # C5 E5 G5 C6
    buf = bytearray(n_frames * 4)
    two_pi = 2.0 * math.pi
    inv_sr = 1.0 / float(sr)
    for i in range(n_frames):
        t = i * inv_sr
        env = min(1.0, t / 0.15) * max(0.0, 1.0 - t / 3.0)
        v = (
            math.sin(two_pi * notes[0] * t)
            + math.sin(two_pi * notes[1] * t)
            + math.sin(two_pi * notes[2] * t)
            + math.sin(two_pi * notes[3] * t)
        ) * (0.18 * env)
        s = max(-32767, min(32767, int(v * 32767.0)))
        struct.pack_into(">hh", buf, i * 4, s, s)
    _atomic_write_bytes(out_path, struct.pack(">II", 2, 0) + bytes(buf))


class _H264BitWriter:
    """Minimal ITU-T H.264 Exp-Golomb RBSP bit writer for clean-room fallback bootMovie.h264."""

    def __init__(self) -> None:
        self._buf = bytearray()
        self._cur = 0
        self._bits = 0

    def write_bit(self, bit: int) -> None:
        self._cur = (self._cur << 1) | (bit & 1)
        self._bits += 1
        if self._bits == 8:
            self._buf.append(self._cur)
            self._cur = 0
            self._bits = 0

    def write_bits(self, val: int, nbits: int) -> None:
        for shift in range(nbits - 1, -1, -1):
            self.write_bit((val >> shift) & 1)

    def write_ue(self, val: int) -> None:
        code_num = val + 1
        n = code_num.bit_length() - 1
        for _ in range(n):
            self.write_bit(0)
        self.write_bits(code_num, n + 1)

    def write_se(self, val: int) -> None:
        code_num = (2 * val - 1) if val > 0 else (-2 * val)
        self.write_ue(code_num)

    def byte_align_zero(self) -> None:
        while self._bits != 0:
            self.write_bit(0)

    def write_bytes(self, raw: bytes) -> None:
        self.byte_align_zero()
        self._buf.extend(raw)

    def finish_rbsp(self) -> bytes:
        self.write_bit(1)
        self.byte_align_zero()
        return bytes(self._buf)


def _h264_annexb_nal(nal_header: int, rbsp: bytes) -> bytes:
    """Wrap an RBSP with standard H.264 Annex-B 4-byte start code & emulation prevention bytes."""
    epb = bytearray()
    zero_run = 0
    for b in rbsp:
        if zero_run >= 2 and b <= 3:
            epb.append(0x03)
            zero_run = 0
        epb.append(b)
        zero_run = (zero_run + 1) if b == 0 else 0
    return b"\x00\x00\x00\x01" + bytes([nal_header]) + bytes(epb)


def _parse_h264_annexb_nals(data: bytes) -> list[tuple[int, int, bytes]]:
    """Parse an H.264 Annex-B byte stream into [(start_code_offset, start_code_len, nal_bytes), ...]."""
    nals: list[tuple[int, int, bytes]] = []
    n = len(data)
    starts: list[tuple[int, int]] = []
    pos = 0
    while pos < n:
        idx = data.find(b"\x00\x00\x01", pos)
        if idx < 0:
            break
        if idx > 0 and data[idx - 1] == 0:
            # Ensure we do not overlap with the previous start code
            if not starts or idx - 1 >= starts[-1][0] + starts[-1][1]:
                starts.append((idx - 1, 4))
            else:
                starts.append((idx, 3))
        else:
            starts.append((idx, 3))
        pos = idx + 3

    for k, (sc_off, sc_len) in enumerate(starts):
        nal_start = sc_off + sc_len
        nal_end = starts[k + 1][0] if (k + 1) < len(starts) else n
        nals.append((sc_off, sc_len, data[nal_start:nal_end]))
    return nals


def _normalize_h264_annexb(data: bytes) -> bytes:
    """Strip AUD (9) and SEI (6) NAL units and normalize all remaining NAL start codes to 4-byte 00 00 00 01."""
    out = bytearray()
    for _sc_off, _sc_len, nal in _parse_h264_annexb_nals(data):
        if not nal:
            continue
        nal_type = nal[0] & 0x1F
        if nal_type in (6, 9):  # Strip SEI (x264 options text) and AUD (Cafe OS rejects leading AUD)
            continue
        out.extend(b"\x00\x00\x00\x01")
        out.extend(nal)
    return bytes(out)


def _h264_rbsp_from_nal(nal: bytes) -> bytes:
    """Remove H.264 emulation prevention bytes (00 00 03 -> 00 00) from NAL payload (after header byte)."""
    payload = nal[1:]
    out = bytearray()
    i = 0
    n = len(payload)
    while i < n:
        if i + 2 < n and payload[i] == 0 and payload[i + 1] == 0 and payload[i + 2] == 3:
            out.extend((0, 0))
            i += 3
        else:
            out.append(payload[i])
            i += 1
    return bytes(out)


class _H264BitReader:
    """Minimal ITU-T H.264 Exp-Golomb RBSP bit reader for strict Cafe OS SPS validation."""

    def __init__(self, rbsp: bytes) -> None:
        self._buf = rbsp
        self._bit_pos = 0
        self._total_bits = len(rbsp) * 8

    def read_bits(self, nbits: int) -> int:
        if self._bit_pos + nbits > self._total_bits:
            raise ValueError("Unexpected end of H.264 SPS RBSP")
        val = 0
        for _ in range(nbits):
            b = (self._buf[self._bit_pos >> 3] >> (7 - (self._bit_pos & 7))) & 1
            val = (val << 1) | b
            self._bit_pos += 1
        return val

    def read_ue(self) -> int:
        zeros = 0
        while self.read_bits(1) == 0:
            zeros += 1
            if zeros > 31:
                raise ValueError("Invalid Exp-Golomb code in H.264 SPS")
        return ((1 << zeros) - 1) + (self.read_bits(zeros) if zeros else 0)

    def read_se(self) -> int:
        v = self.read_ue()
        return (v + 1) // 2 if (v & 1) else -(v // 2)


def _parse_h264_sps_info(sps_nal: bytes) -> dict[str, int]:
    """Decode key Cafe OS invariants from an H.264 SPS NAL unit."""
    br = _H264BitReader(_h264_rbsp_from_nal(sps_nal))
    profile_idc = br.read_bits(8)
    _constraints = br.read_bits(8)
    level_idc = br.read_bits(8)
    _sps_id = br.read_ue()

    chroma_format_idc = 1
    if profile_idc in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
        chroma_format_idc = br.read_ue()
        if chroma_format_idc == 3:
            _sep_colour = br.read_bits(1)
        _bd_luma = br.read_ue()
        _bd_chroma = br.read_ue()
        _qpprime = br.read_bits(1)
        if br.read_bits(1):  # seq_scaling_matrix_present_flag
            cnt = 12 if chroma_format_idc == 3 else 8
            for idx in range(cnt):
                if br.read_bits(1):
                    sz = 16 if idx < 6 else 64
                    last_scale = 8
                    next_scale = 8
                    for _ in range(sz):
                        if next_scale != 0:
                            delta = br.read_se()
                            next_scale = (last_scale + delta + 256) % 256
                        last_scale = last_scale if next_scale == 0 else next_scale

    _log2_max_frame_num_m4 = br.read_ue()
    poc_type = br.read_ue()
    if poc_type == 0:
        _log2_max_poc_lsb_m4 = br.read_ue()
    elif poc_type == 1:
        _delta_always_zero = br.read_bits(1)
        _off_non_ref = br.read_se()
        _off_top_bot = br.read_se()
        cycle_len = br.read_ue()
        for _ in range(cycle_len):
            _ = br.read_se()

    max_num_ref_frames = br.read_ue()
    _gaps = br.read_bits(1)
    pic_w_mbs = br.read_ue() + 1
    pic_h_map_units = br.read_ue() + 1
    frame_mbs_only = br.read_bits(1)
    if not frame_mbs_only:
        _mb_aff = br.read_bits(1)
    _direct_8x8 = br.read_bits(1)
    crop_left = crop_right = crop_top = crop_bottom = 0
    if br.read_bits(1):  # frame_cropping_flag
        crop_left = br.read_ue()
        crop_right = br.read_ue()
        crop_top = br.read_ue()
        crop_bottom = br.read_ue()

    sub_w = 2 if chroma_format_idc in (1, 2) else 1
    sub_h = 2 if chroma_format_idc == 1 else 1
    width = pic_w_mbs * 16 - (crop_left + crop_right) * sub_w
    height = (2 - frame_mbs_only) * pic_h_map_units * 16 - (crop_top + crop_bottom) * sub_h * (2 - frame_mbs_only)

    ar_present = 0
    ar_idc = 0
    sar_w = 1
    sar_h = 1
    if br.read_bits(1):  # vui_parameters_present_flag
        ar_present = br.read_bits(1)
        if ar_present:
            ar_idc = br.read_bits(8)
            if ar_idc == 255:
                sar_w = br.read_bits(16)
                sar_h = br.read_bits(16)

    return {
        "profile_idc": profile_idc,
        "level_idc": level_idc,
        "poc_type": poc_type,
        "max_num_ref_frames": max_num_ref_frames,
        "width": width,
        "height": height,
        "ar_present": ar_present,
        "ar_idc": ar_idc,
        "sar_w": sar_w,
        "sar_h": sar_h,
    }


def _validate_boot_movie_h264_bytes(data: bytes, stage: str = "verify", label: str = "bootMovie.h264") -> dict[str, int]:
    """Fail-closed Wii U Cafe OS H.264 Annex-B validator for meta/bootMovie.h264."""
    sz = len(data)
    _require(
        0 < sz <= BOOT_MOVIE_MAX_BYTES,
        stage,
        f"{label} size {sz:,} B outside valid Wii U Cafe OS range (1..{BOOT_MOVIE_MAX_BYTES:,} B / 80 KiB)",
    )
    _require(
        data.startswith(b"\x00\x00\x00\x01\x67"),
        stage,
        f"{label} must start at offset 0 with 4-byte start code + SPS (00 00 00 01 67), got {data[:8].hex()}",
    )

    nals = _parse_h264_annexb_nals(data)
    _require(len(nals) >= 3, stage, f"{label} has too few H.264 Annex-B NAL units ({len(nals)})")
    _require(nals[0][0] == 0 and nals[0][1] == 4, stage, f"{label} first NAL must start at byte 0 with 4-byte start code")

    sps_nals: list[bytes] = []
    pps_count = 0
    idr_count = 0
    vcl_count = 0
    bad_vcl_sc = 0
    aud_count = 0

    for _sc_off, sc_len, nal in nals:
        _require(len(nal) > 0, stage, f"{label} contains empty NAL unit")
        nal_type = nal[0] & 0x1F
        if nal_type == 9:
            aud_count += 1
        elif nal_type == 7:
            sps_nals.append(nal)
        elif nal_type == 8:
            pps_count += 1
        elif nal_type == 5:
            idr_count += 1
            vcl_count += 1
            if sc_len != 4:
                bad_vcl_sc += 1
        elif nal_type in (1, 2, 3, 4):
            vcl_count += 1
            if sc_len != 4:
                bad_vcl_sc += 1

    _require(aud_count == 0, stage, f"{label} contains forbidden AUD NAL unit(s) (count={aud_count}; Cafe OS requires 0)")
    _require(len(sps_nals) == 1, stage, f"{label} must have exactly 1 SPS NAL (single-GOP), found {len(sps_nals)}")
    _require(pps_count == 1, stage, f"{label} must have exactly 1 PPS NAL (single-GOP), found {pps_count}")
    _require(idr_count == 1, stage, f"{label} must have exactly 1 IDR NAL (single-GOP), found {idr_count}")
    _require(
        bad_vcl_sc == 0,
        stage,
        f"{label} has {bad_vcl_sc} VCL frame NAL(s) using 3-byte 00 00 01 start code instead of 4-byte 00 00 00 01",
    )

    try:
        sps_info = _parse_h264_sps_info(sps_nals[0])
    except Exception as exc:
        raise PipelineError(stage, f"{label} failed SPS RBSP decode: {exc}") from exc

    _require(
        sps_info["width"] == 256 and sps_info["height"] == 128,
        stage,
        f"{label} SPS resolution must be 256x128, got {sps_info['width']}x{sps_info['height']}",
    )
    _require(
        sps_info["level_idc"] <= 20,
        stage,
        f"{label} SPS level_idc must be <= 20 (Level 2.0), got {sps_info['level_idc']}",
    )
    _require(
        sps_info["poc_type"] == 0,
        stage,
        f"{label} SPS pic_order_cnt_type must be 0, got {sps_info['poc_type']}",
    )
    if sps_info["ar_present"]:
        _require(
            sps_info["ar_idc"] == 1 or (sps_info["ar_idc"] == 255 and sps_info["sar_w"] == sps_info["sar_h"]),
            stage,
            f"{label} SPS has non-square SAR (ar_idc={sps_info['ar_idc']}, sar={sps_info['sar_w']}:{sps_info['sar_h']}); expected 1:1 or omitted",
        )

    sps_info["size_bytes"] = sz
    sps_info["vcl_frames"] = vcl_count
    return sps_info


def synthesize_minimal_h264_annexb() -> bytes:
    """Generate a 100% clean-room Cafe OS H.264 High@L2.0 Annex-B single-frame IDR (256x128, poc_type=0, 0 AUD)."""
    # 1. SPS: High Profile (100), constraints=0x00, Level 2.0 (20), 256x128 (16x8 MBs), poc_type=0, 30000/1001 fps
    sps = _H264BitWriter()
    sps.write_bits(100, 8)    # profile_idc = High
    sps.write_bits(0x00, 8)   # constraint_set flags = 0
    sps.write_bits(20, 8)     # level_idc = 2.0
    sps.write_ue(0)           # seq_parameter_set_id
    sps.write_ue(1)           # chroma_format_idc = 1 (4:2:0)
    sps.write_ue(0)           # bit_depth_luma_minus8 = 0
    sps.write_ue(0)           # bit_depth_chroma_minus8 = 0
    sps.write_bit(0)          # qpprime_y_zero_transform_bypass_flag = 0
    sps.write_bit(0)          # seq_scaling_matrix_present_flag = 0
    sps.write_ue(0)           # log2_max_frame_num_minus4 (4-bit frame_num)
    sps.write_ue(0)           # pic_order_cnt_type = 0
    sps.write_ue(2)           # log2_max_pic_order_cnt_lsb_minus4 (6-bit pic_order_cnt_lsb)
    sps.write_ue(1)           # max_num_ref_frames = 1
    sps.write_bit(0)          # gaps_in_frame_num_value_allowed_flag
    sps.write_ue(15)          # pic_width_in_mbs_minus1 (16 MBs = 256 px)
    sps.write_ue(7)           # pic_height_in_map_units_minus1 (8 MBs = 128 px)
    sps.write_bit(1)          # frame_mbs_only_flag
    sps.write_bit(1)          # direct_8x8_inference_flag
    sps.write_bit(0)          # frame_cropping_flag
    sps.write_bit(1)          # vui_parameters_present_flag = 1
    sps.write_bit(0)          # aspect_ratio_info_present_flag = 0 (square SAR)
    sps.write_bit(0)          # overscan_info_present_flag = 0
    sps.write_bit(0)          # video_signal_type_present_flag = 0
    sps.write_bit(0)          # chroma_loc_info_present_flag = 0
    sps.write_bit(1)          # timing_info_present_flag = 1
    sps.write_bits(1001, 32)  # num_units_in_tick
    sps.write_bits(60000, 32) # time_scale (30000/1001 fps = 29.97)
    sps.write_bit(0)          # fixed_frame_rate_flag = 0
    sps.write_bit(0)          # nal_hrd_parameters_present_flag = 0
    sps.write_bit(0)          # vcl_hrd_parameters_present_flag = 0
    sps.write_bit(0)          # pic_struct_present_flag = 0
    sps.write_bit(0)          # bitstream_restriction_flag = 0
    sps_nal = _h264_annexb_nal(0x67, sps.finish_rbsp())

    # 2. PPS (CAVLC, single slice group)
    pps = _H264BitWriter()
    pps.write_ue(0)           # pic_parameter_set_id
    pps.write_ue(0)           # seq_parameter_set_id
    pps.write_bit(0)          # entropy_coding_mode_flag (CAVLC)
    pps.write_bit(0)          # bottom_field_pic_order_in_frame_present_flag
    pps.write_ue(0)           # num_slice_groups_minus1
    pps.write_ue(0)           # num_ref_idx_l0_default_active_minus1
    pps.write_ue(0)           # num_ref_idx_l1_default_active_minus1
    pps.write_bit(0)          # weighted_pred_flag
    pps.write_bits(0, 2)      # weighted_bipred_idc
    pps.write_se(0)           # pic_init_qp_minus26
    pps.write_se(0)           # pic_init_qs_minus26
    pps.write_se(0)           # chroma_qp_index_offset
    pps.write_bit(0)          # deblocking_filter_control_present_flag
    pps.write_bit(0)          # constrained_intra_pred_flag
    pps.write_bit(0)          # redundant_pic_cnt_present_flag
    pps_nal = _h264_annexb_nal(0x68, pps.finish_rbsp())

    # 3. IDR Slice: 16x8 I_PCM macroblocks (~49.4 KiB <= 80 KiB) painted with bright island sky/ocean/beach bands
    idr = _H264BitWriter()
    idr.write_ue(0)           # first_mb_in_slice
    idr.write_ue(7)           # slice_type = 7 (All-I)
    idr.write_ue(0)           # pic_parameter_set_id
    idr.write_bits(0, 4)      # frame_num (4 bits)
    idr.write_ue(0)           # idr_pic_id
    idr.write_bits(0, 6)      # pic_order_cnt_lsb (6 bits for poc_type=0, log2_max_poc_lsb_minus4=2)
    idr.write_bit(0)          # no_output_of_prior_pics_flag
    idr.write_bit(0)          # long_term_reference_flag
    idr.write_se(0)           # slice_qp_delta
    row_ycbcr = (
        (0xB8, 0xA8, 0x6A),
        (0xC2, 0xA4, 0x6E),
        (0xCC, 0x9E, 0x72),
        (0xD6, 0x98, 0x76),
        (0xDF, 0x92, 0x7A),
        (0xB4, 0x9A, 0x60),
        (0xC0, 0x94, 0x64),
        (0xDF, 0x6E, 0x8A),
    )
    for yv, cb, cr in row_ycbcr:
        mb_pcm = bytes([yv]) * 256 + bytes([cb]) * 64 + bytes([cr]) * 64
        for _mb_x in range(16):
            idr.write_ue(25)  # mb_type = 25 (I_PCM)
            idr.write_bytes(mb_pcm)
    idr_nal = _h264_annexb_nal(0x65, idr.finish_rbsp())

    return sps_nal + pps_nal + idr_nal


def _is_valid_h264_annexb(path: Path, min_bytes: int, max_bytes: int | None = None) -> bool:
    if not path.is_file():
        return False
    sz = path.stat().st_size
    if sz <= min_bytes:
        return False
    if max_bytes is not None and sz > max_bytes:
        return False
    try:
        _validate_boot_movie_h264_bytes(path.read_bytes(), stage="stage_title", label=path.name)
        return True
    except PipelineError:
        return False


def build_cleanroom_boot_movie(
    out_path: Path,
    opening_movie: Path | None,
    ffmpeg_bin: Path | None,
    *,
    require_opening: bool = False,
) -> None:
    """Generate Cafe OS-compliant bootMovie.h264 (256x128@29.97fps High@L2.0, single-GOP, 0 AUD/SEI, <=78 KiB)."""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_mov = out_path.with_name(f"{out_path.name}.{os.getpid()}.tmp")
    x264_params = (
        "aud=0:annexb=1:scenecut=0:keyint=150:min-keyint=150:"
        "bframes=3:b-pyramid=normal:ref=3:8x8dct=1:threads=1"
    )
    bitrate_ladder = ("220k", "180k", "140k", "100k", "70k")

    if opening_movie and opening_movie.is_file():
        if not ffmpeg_bin:
            if require_opening:
                raise PipelineError(
                    "stage_title",
                    f"Missing required ffmpeg binary to build bootMovie.h264 from {opening_movie}",
                )
        else:
            last_err = ""
            last_sz = 0
            try:
                # Seek to bright tropical beach & sky clip (t=58.0s, matches bootTvTex/bootDrcTex, 0 black frames),
                # automatically falling back to t=0 if a shorter source video is supplied.
                for seek_sec in ("58.0", None):
                    seek_empty = False
                    for bitrate in bitrate_ladder:
                        _unlink_with_retry(tmp_mov)
                        cmd = [
                            str(ffmpeg_bin), "-y", "-hide_banner", "-loglevel", "error",
                        ]
                        if seek_sec is not None:
                            cmd.extend(["-ss", seek_sec])
                        cmd.extend([
                            "-i", str(opening_movie),
                            "-t", "2.2", "-an",
                            "-vf", "scale=256:128:force_original_aspect_ratio=increase,crop=256:128,setsar=1,format=yuv420p",
                            "-r", "30000/1001",
                            "-c:v", "libx264", "-profile:v", "high", "-level:v", "2.0",
                            "-pix_fmt", "yuv420p",
                            "-b:v", bitrate, "-maxrate", bitrate, "-bufsize", bitrate,
                            "-x264-params", x264_params,
                            "-f", "h264",
                            str(tmp_mov),
                        ])
                        proc = subprocess.run(
                            cmd,
                            stdin=subprocess.DEVNULL,
                            capture_output=True,
                            text=True,
                            encoding="utf-8",
                            errors="replace",
                            timeout=60,
                            creationflags=_SUBPROCESS_FLAGS,
                        )
                        if proc.returncode != 0 or not tmp_mov.is_file() or tmp_mov.stat().st_size == 0:
                            last_err = (proc.stderr or proc.stdout or "").strip()
                            last_sz = tmp_mov.stat().st_size if tmp_mov.is_file() else 0
                            seek_empty = True
                            break

                        norm = _normalize_h264_annexb(tmp_mov.read_bytes())
                        last_sz = len(norm)
                        if last_sz <= 1000:
                            seek_empty = True
                            break
                        if last_sz <= BOOT_MOVIE_TARGET_MAX_BYTES:
                            info = _validate_boot_movie_h264_bytes(norm, stage="stage_title", label="bootMovie.h264")
                            if info.get("vcl_frames", 0) >= 2 or seek_sec is None:
                                _atomic_write_bytes(out_path, norm)
                                return
                            seek_empty = True
                            break
                    if not seek_empty:
                        # Seek produced frames, just exceeded size even at lowest bitrate
                        break

                if require_opening:
                    raise PipelineError(
                        "stage_title",
                        f"ffmpeg failed to encode Cafe OS-compliant 256x128 High@L2.0 bootMovie.h264 from {opening_movie} "
                        f"(last_bytes={last_sz}, target_max={BOOT_MOVIE_TARGET_MAX_BYTES}, max_bytes={BOOT_MOVIE_MAX_BYTES}): {last_err}",
                    )
            except PipelineError:
                raise
            except Exception as exc:
                if require_opening:
                    raise PipelineError(
                        "stage_title",
                        f"Failed to encode bootMovie.h264 from {opening_movie}: {exc}",
                    ) from exc
            finally:
                _unlink_with_retry(tmp_mov)

    if ffmpeg_bin:
        try:
            for bitrate in bitrate_ladder:
                _unlink_with_retry(tmp_mov)
                proc = subprocess.run(
                    [
                        str(ffmpeg_bin), "-y", "-hide_banner", "-loglevel", "error",
                        "-f", "lavfi", "-i", "color=c=#7cd0da:s=256x128:r=30000/1001:d=2.2",
                        "-t", "2.2",
                        "-vf", "setsar=1,format=yuv420p",
                        "-r", "30000/1001",
                        "-c:v", "libx264", "-profile:v", "high", "-level:v", "2.0",
                        "-pix_fmt", "yuv420p",
                        "-b:v", bitrate, "-maxrate", bitrate, "-bufsize", bitrate,
                        "-x264-params", x264_params,
                        "-f", "h264",
                        str(tmp_mov),
                    ],
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    timeout=60,
                    creationflags=_SUBPROCESS_FLAGS,
                )
                if proc.returncode == 0 and tmp_mov.is_file() and tmp_mov.stat().st_size > 200:
                    norm = _normalize_h264_annexb(tmp_mov.read_bytes())
                    if 200 < len(norm) <= BOOT_MOVIE_TARGET_MAX_BYTES:
                        _validate_boot_movie_h264_bytes(norm, stage="stage_title", label="bootMovie.h264")
                        _atomic_write_bytes(out_path, norm)
                        return
        except Exception:
            pass
        finally:
            _unlink_with_retry(tmp_mov)

    # Pure-Python clean-room Annex-B H.264 IDR fallback (used only when OpeningMovie.webm is absent)
    fallback = synthesize_minimal_h264_annexb()
    _validate_boot_movie_h264_bytes(fallback, stage="stage_title", label="bootMovie.h264")
    _atomic_write_bytes(out_path, fallback)


generate_boot_movie = build_cleanroom_boot_movie


def generate_cleanroom_meta_binaries(
    meta_cache_dir: Path,
    control_icon: Path | None,
    opening_movie: Path | None,
    ffmpeg_bin: Path | None,
    romfs_dir: Path | None = None,
    texdecode_bin: Path | None = None,
    reporter: ProgressReporter | None = None,
) -> dict[str, bool]:
    """Generate all 6 clean-room Wii U meta binaries (requiring ffmpeg when OpeningMovie.webm exists)."""
    meta_cache_dir.mkdir(parents=True, exist_ok=True)
    has_opening_movie = bool(opening_movie is not None and opening_movie.is_file())

    def _warn(msg: str) -> None:
        if reporter is not None:
            reporter.warn("stage_title", msg)

    if has_opening_movie:
        if ffmpeg_bin is None:
            raise PipelineError(
                "stage_title",
                f"Missing required ffmpeg binary for meta beach splash & bootMovie.h264 "
                f"(OpeningMovie.webm exists at {opening_movie})",
            )
        _verify_posix_executable(ffmpeg_bin, "stage_title", "ffmpeg")

    icon_src = None
    has_control_icon = False
    try:
        from PIL import Image

        resampling = getattr(Image, "Resampling", Image)
        if control_icon is not None and control_icon.is_file():
            try:
                with Image.open(control_icon) as im:
                    icon_src = im.convert("RGBA").copy()
                has_control_icon = True
            except Exception as exc:
                _warn(f"Failed to load control icon {control_icon}, using procedural fallback: {exc}")
                icon_src = None
                has_control_icon = False
        if icon_src is None:
            try:
                icon_src = _build_procedural_island_icon(256)
            except Exception as exc:
                _warn(f"Procedural PIL icon failed, will use pure-Python TGA fallback: {exc}")
                icon_src = None
    except Exception as exc:
        _warn(f"PIL unavailable for meta art, using pure-Python TGA 2.0 fallback: {exc}")
        resampling = None

    beach_frame = None
    if has_opening_movie:
        beach_frame = _extract_opening_beach_frame(opening_movie, ffmpeg_bin, require=True)
    else:
        try:
            beach_frame = _extract_opening_beach_frame(opening_movie, ffmpeg_bin, require=False)
        except Exception as exc:
            _warn(f"OpeningMovie splash frame extraction failed, continuing with fallback: {exc}")

    title_crest = None
    try:
        title_crest = _extract_acnh_title_crest(romfs_dir, texdecode_bin)
    except Exception as exc:
        _warn(f"ACNH title crest extraction failed, continuing with fallback: {exc}")

    # 1. iconTex.tga (128x128 32bpp RGBA)
    try:
        if icon_src is None or resampling is None:
            raise RuntimeError("PIL icon_src unavailable")
        icon_128 = icon_src.resize((128, 128), resampling.LANCZOS)
        write_wiiu_tga(icon_128, meta_cache_dir / "iconTex.tga", alpha=True)
    except Exception as exc:
        _warn(f"PIL iconTex.tga failed ({exc}); writing pure-Python TGA 2.0 fallback")
        _write_pure_python_wiiu_tga(meta_cache_dir / "iconTex.tga", 128, 128, alpha=True, kind="icon")

    # 2. bootTvTex.tga (1280x720 24bpp RGB)
    try:
        if resampling is None:
            raise RuntimeError("PIL unavailable")
        write_wiiu_tga(
            _build_cleanroom_banner(
                icon_src,
                1280,
                720,
                beach_frame=beach_frame,
                title_crest=title_crest,
                has_control_icon=has_control_icon,
            ),
            meta_cache_dir / "bootTvTex.tga",
            alpha=False,
        )
    except Exception as exc:
        _warn(f"PIL bootTvTex.tga failed ({exc}); writing pure-Python TGA 2.0 fallback")
        _write_pure_python_wiiu_tga(meta_cache_dir / "bootTvTex.tga", 1280, 720, alpha=False, kind="banner")

    # 3. bootDrcTex.tga (854x480 24bpp RGB)
    try:
        if resampling is None:
            raise RuntimeError("PIL unavailable")
        write_wiiu_tga(
            _build_cleanroom_banner(
                icon_src,
                854,
                480,
                beach_frame=beach_frame,
                title_crest=title_crest,
                has_control_icon=has_control_icon,
            ),
            meta_cache_dir / "bootDrcTex.tga",
            alpha=False,
        )
    except Exception as exc:
        _warn(f"PIL bootDrcTex.tga failed ({exc}); writing pure-Python TGA 2.0 fallback")
        _write_pure_python_wiiu_tga(meta_cache_dir / "bootDrcTex.tga", 854, 480, alpha=False, kind="banner")

    # 4. bootLogoTex.tga (170x42 32bpp RGBA)
    try:
        if resampling is None:
            raise RuntimeError("PIL unavailable")
        write_wiiu_tga(_build_cleanroom_boot_logo(), meta_cache_dir / "bootLogoTex.tga", alpha=True)
    except Exception as exc:
        _warn(f"PIL bootLogoTex.tga failed ({exc}); writing pure-Python TGA 2.0 fallback")
        _write_pure_python_wiiu_tga(meta_cache_dir / "bootLogoTex.tga", 170, 42, alpha=True, kind="logo")

    # 5. bootSound.btsnd (fault-isolated internally with procedural chime fallback)
    try:
        build_cleanroom_boot_sound(
            meta_cache_dir / "bootSound.btsnd",
            opening_movie,
            ffmpeg_bin,
            romfs_dir=romfs_dir,
        )
    except Exception as exc:
        _warn(f"bootSound.btsnd generation failed ({exc}); writing procedural chime fallback")
        build_cleanroom_boot_sound(meta_cache_dir / "bootSound.btsnd", None, None, romfs_dir=None)

    # 6. bootMovie.h264 (REQUIRED via ffmpeg when OpeningMovie.webm exists; safe fallback only if absent)
    if has_opening_movie:
        build_cleanroom_boot_movie(
            meta_cache_dir / "bootMovie.h264",
            opening_movie,
            ffmpeg_bin,
            require_opening=True,
        )
    else:
        try:
            build_cleanroom_boot_movie(
                meta_cache_dir / "bootMovie.h264",
                opening_movie,
                ffmpeg_bin,
                require_opening=False,
            )
        except Exception as exc:
            _warn(f"bootMovie.h264 generation failed ({exc}); writing pure-Python Annex-B IDR fallback")
            _atomic_write_bytes(meta_cache_dir / "bootMovie.h264", synthesize_minimal_h264_annexb())

    return {
        "ffmpeg_present": bool(ffmpeg_bin is not None),
        "beach_frame_used": bool(beach_frame is not None),
        "boot_movie_from_opening": has_opening_movie,
        "boot_movie_256x128": True,
    }


# ---------------------------------------------------------------------------
# Strict Title Verification (--verify-only & End-of-Stage-5 Gate)
# ---------------------------------------------------------------------------
def _require(cond: bool, stage: str, msg: str) -> None:
    if not cond:
        raise PipelineError(stage, msg)


def validate_meta_binaries(meta_dir: Path, stage: str = "verify") -> None:
    """Verify all 6 Wii U meta binaries strictly (TGA 2.0 geometry/bpp/footer, BTSND, H.264)."""
    for name, (w, h, bpp) in TGA_SPECS.items():
        p = meta_dir / name
        _require(p.is_file() and not p.is_symlink(), stage, f"Missing meta TGA: {p}")
        data = p.read_bytes()
        _require(len(data) >= 44 and data[0:3] == bytes([0, 0, 2]), stage, f"{name}: must be uncompressed true-color TGA")
        _require(struct.unpack_from("<HHB", data, 12) == (w, h, bpp), stage, f"{name}: bad geometry/bpp (expected {w}x{h} {bpp}bpp)")
        _require(data[17] == (8 if bpp == 32 else 0), stage, f"{name}: bad TGA descriptor byte 0x{data[17]:02x}")
        expected_len = 18 + w * h * (bpp // 8) + 26
        _require(len(data) == expected_len, stage, f"{name}: bad byte length {len(data)} != {expected_len}")
        _require(data[-18:] == b"TRUEVISION-XFILE.\x00", stage, f"{name}: missing TGA 2.0 footer")

    snd_p = meta_dir / "bootSound.btsnd"
    _require(snd_p.is_file() and not snd_p.is_symlink(), stage, f"Missing {snd_p}")
    sound = snd_p.read_bytes()
    _require(len(sound) > 8, stage, "Truncated bootSound.btsnd")
    btsnd_ver, loop_point = struct.unpack_from(">II", sound, 0)
    frames, rem = divmod(len(sound) - 8, 4)
    _require(rem == 0 and 0 < frames <= 1920000 and any(sound[8:]), stage, "Invalid or silent bootSound.btsnd")
    _require(
        btsnd_ver == 2 and loop_point < frames,
        stage,
        f"Invalid BTSND header (ver={btsnd_ver}, loop_point={loop_point}, frames={frames})",
    )

    mov_p = meta_dir / "bootMovie.h264"
    _require(mov_p.is_file() and not mov_p.is_symlink(), stage, "Missing bootMovie.h264")
    _validate_boot_movie_h264_bytes(mov_p.read_bytes(), stage=stage, label="bootMovie.h264")


def verify_staged_title(
    title_dir: Path,
    reporter: ProgressReporter,
    check_exefs_hashes: bool = True,
    pct_start: int = 0,
    pct_end: int = 100,
) -> dict:
    """Strictly verify a staged Wii U title tree (code/, content/, meta/) for Cemu & real Wii U."""
    stage = "verify"

    def _pct(frac: float) -> int:
        return int(round(pct_start + (pct_end - pct_start) * frac))

    title_dir = title_dir.resolve()
    _require(title_dir.is_dir(), stage, f"Title directory does not exist: {title_dir}")

    code_dir = title_dir / "code"
    content_dir = title_dir / "content"
    meta_dir = title_dir / "meta"
    for d in (code_dir, content_dir, meta_dir):
        _require(d.is_dir(), stage, f"Missing required title subdirectory: {d}")

    # 1. Verify code/ binaries & cos.xml max_codesize
    reporter.progress(stage, _pct(0.25), 1, 4, "Verifying code/ RPX, 11 game RPLs, app.xml & cos.xml")
    _require(not (code_dir / "acnh_wiiu.rpx").exists(), stage, "Stale duplicate code/acnh_wiiu.rpx present")
    required_code_bins = [CANONICAL_RPX_NAME, CANONICAL_RT_RPL_NAME, *REQUIRED_GAME_RPLS]
    staged_bins: list[Path] = []
    for name in required_code_bins:
        p = code_dir / name
        _require(p.is_file() and not p.is_symlink() and p.stat().st_size > 0, stage, f"Missing or empty code binary: {p}")
        _require(p.read_bytes()[:4] == b"\x7fELF", stage, f"Invalid Cafe OS ELF/RPL magic in {p}")
        staged_bins.append(p)

    computed_mcs, code_stats = compute_max_codesize(staged_bins)

    app_xml_p = code_dir / "app.xml"
    cos_xml_p = code_dir / "cos.xml"
    meta_xml_p = meta_dir / "meta.xml"
    for xp in (app_xml_p, cos_xml_p, meta_xml_p):
        _require(xp.is_file() and not xp.is_symlink() and xp.stat().st_size > 0, stage, f"Missing XML: {xp}")

    app = ET.parse(app_xml_p).getroot()
    cos = ET.parse(cos_xml_p).getroot()
    meta = ET.parse(meta_xml_p).getroot()

    tid = (app.findtext("title_id") or "").strip().upper()
    _require(tid == TITLE_ID, stage, f"app.xml title_id expected {TITLE_ID}, got {tid!r}")
    _require((meta.findtext("title_id") or "").strip().upper() == TITLE_ID, stage, "meta.xml title_id mismatch")
    _require((meta.findtext("product_code") or "").strip() == PRODUCT_CODE, stage, "meta.xml product_code mismatch")
    _require(
        int((app.findtext("title_version") or "0").strip(), 16) == int((meta.findtext("title_version") or "-1").strip()),
        stage,
        "app.xml and meta.xml title_version mismatch",
    )
    _require((app.findtext("group_id") or "").strip() == (meta.findtext("group_id") or "").strip(), stage, "group_id mismatch")
    os_mask = (app.findtext("os_mask") or "").strip()
    _require(len(os_mask) == 64 and re.fullmatch(r"[0-9A-Fa-f]{64}", os_mask) is not None, stage, "Invalid app.xml os_mask")

    argstr = (cos.findtext("argstr") or "").strip()
    _require(argstr == CANONICAL_RPX_NAME, stage, f"cos.xml argstr expected {CANONICAL_RPX_NAME!r}, got {argstr!r}")
    mcs = int((cos.findtext("max_codesize") or "0").strip(), 16)
    _require(
        MIN_MAX_CODESIZE <= mcs <= MAX_MAX_CODESIZE,
        stage,
        f"cos.xml max_codesize 0x{mcs:08X} outside [0x{MIN_MAX_CODESIZE:08X}, 0x{MAX_MAX_CODESIZE:08X}]",
    )
    _require(
        mcs >= computed_mcs,
        stage,
        f"cos.xml max_codesize 0x{mcs:08X} < required SHT_RPL_FILEINFO footprint 0x{computed_mcs:08X}",
    )
    fs_perms = [p for p in cos.findall("permissions/*") if (p.findtext("group") or "").strip() == "11"]
    _require(
        bool(fs_perms) and int((fs_perms[0].findtext("mask") or "0").strip(), 16) == 0x30BB3001,
        stage,
        "cos.xml FS group 11 permission mask must be 0x30BB3001",
    )
    _require(
        int((cos.findtext("default_stack1_size") or "0").strip(), 16) >= 0x00020000,
        stage,
        "cos.xml default_stack1_size < 0x00020000",
    )
    for k in (0, 1, 2):
        _require(
            int((cos.findtext(f"exception_stack{k}_size") or "0").strip(), 16) >= 0x00004000,
            stage,
            f"cos.xml exception_stack{k}_size < 0x00004000",
        )

    _require(int((meta.findtext("common_save_size") or "0").strip(), 16) >= 0x04000000, stage, "common_save_size < 0x04000000")
    _require((meta.findtext("ext_dev_urcc") or "").strip() == "1", stage, "meta.xml ext_dev_urcc must be 1")
    _require((meta.findtext("ext_dev_classic") or "").strip() == "1", stage, "meta.xml ext_dev_classic must be 1")
    _require((meta.findtext("drc_use") or "").strip() == "1", stage, "meta.xml drc_use must be 1")

    # 2. Verify content/ (ExeFS, WRFX v2 paks, BIMA sidecar, shaders)
    reporter.progress(stage, _pct(0.55), 2, 4, "Verifying content/ ExeFS, WRFX v2 paks, BIMA & shaders")
    _require(not (content_dir / "romfs").exists(), stage, "Legacy loose content/romfs/ directory must not exist")

    exefs_dir = content_dir / "exefs"
    for nm in ("main", "sdk", "main.npdm"):
        ep = exefs_dir / nm
        _require(ep.is_file() and not ep.is_symlink() and ep.stat().st_size > 0, stage, f"Missing or empty ExeFS file: {ep}")
    if check_exefs_hashes:
        main_sha = sha256_file(exefs_dir / "main")
        sdk_sha = sha256_file(exefs_dir / "sdk")
        _require(
            main_sha == EXPECTED_MAIN_SHA256,
            stage,
            f"content/exefs/main SHA-256 mismatch: {main_sha} != {EXPECTED_MAIN_SHA256}",
        )
        _require(
            sdk_sha == EXPECTED_SDK_SHA256,
            stage,
            f"content/exefs/sdk SHA-256 mismatch: {sdk_sha} != {EXPECTED_SDK_SHA256}",
        )

    idx_p = content_dir / "romfs_index.bin"
    _require(idx_p.is_file() and idx_p.stat().st_size >= 48 + 0x200, stage, "Missing or truncated content/romfs_index.bin")
    with idx_p.open("rb") as f:
        wrfx_hdr = f.read(48)
    w_magic, w_ver, w_nfiles, _w_toff, w_tsz, w_totsz, w_npaks, _w_pad = struct.unpack_from(">4sIIQQQIQ", wrfx_hdr, 0)
    _require(w_magic == b"WRFX" and w_ver == 2 and w_nfiles > 0 and 1 <= w_npaks < 16, stage, f"Invalid WRFX v2 header: {w_magic!r} v{w_ver} npaks={w_npaks}")
    expected_idx_len = 48 + 0x200 + w_tsz + w_nfiles * 24
    _require(
        idx_p.stat().st_size == expected_idx_len,
        stage,
        f"content/romfs_index.bin size mismatch: got {idx_p.stat().st_size}, expected {expected_idx_len}",
    )

    total_pak_bytes = 0
    for pid in range(w_npaks):
        pp = content_dir / f"romfs_{pid}.pak"
        _require(pp.is_file() and not pp.is_symlink(), stage, f"Missing RomFS container: {pp}")
        psz = pp.stat().st_size
        _require(0 < psz < LIMIT_32BIT_PAK_BYTES, stage, f"{pp.name} invalid size {psz} (must be 0 < sz < 2047 MiB)")
        total_pak_bytes += psz

    bima_p = content_dir / "wiiu_bars_ima.bin"
    _require(bima_p.is_file() and bima_p.stat().st_size >= 32, stage, "Missing or truncated content/wiiu_bars_ima.bin")
    b_magic, b_ver, b_cnt, b_nfiles, b_tsz, b_totsz = struct.unpack_from(">4sIIIQQ", bima_p.read_bytes()[:32], 0)
    _require(
        b_magic == b"BIMA" and b_ver == 1 and b_nfiles == w_nfiles and b_tsz == w_tsz and b_totsz == w_totsz,
        stage,
        "wiiu_bars_ima.bin header does not match romfs_index.bin",
    )
    expected_bima_len = 32 + b_cnt * 24
    _require(
        bima_p.stat().st_size == expected_bima_len,
        stage,
        f"content/wiiu_bars_ima.bin size mismatch: got {bima_p.stat().st_size}, expected {expected_bima_len}",
    )

    sh_pak = content_dir / "wiiu_shaders.pak"
    _require(sh_pak.is_file() and sh_pak.stat().st_size >= 32, stage, "Missing or truncated content/wiiu_shaders.pak")
    with sh_pak.open("rb") as f:
        sh_hdr = f.read(32)
    sh_magic, _sh_ver, sh_cnt = struct.unpack_from(">4sII", sh_hdr, 0)
    _require(
        sh_magic == b"WSPK" and sh_cnt >= MIN_SHADER_COUNT,
        stage,
        f"Invalid or incomplete wiiu_shaders.pak header: {sh_magic!r} count={sh_cnt} (minimum {MIN_SHADER_COUNT})",
    )

    cb1_p = content_dir / "wiiu_shader_cb1.bin"
    _require(cb1_p.is_file() and cb1_p.stat().st_size >= 16, stage, "Missing or truncated content/wiiu_shader_cb1.bin")
    with cb1_p.open("rb") as f:
        cb1_hdr = f.read(16)
    cb1_magic, _cb1_ver, cb1_cnt = struct.unpack_from(">4sII", cb1_hdr, 0)
    _require(cb1_magic == b"WCB1" and cb1_cnt > 0, stage, f"Invalid wiiu_shader_cb1.bin header: {cb1_magic!r} count={cb1_cnt}")

    # 3. Verify meta/ artwork, sound, movie
    reporter.progress(stage, _pct(0.80), 3, 4, "Verifying meta/ TGA 2.0 artwork, bootSound.btsnd & bootMovie.h264")
    validate_meta_binaries(meta_dir, stage=stage)

    # 4. Error 157-9999 hygiene: zero symlinks, zero macOS junk, <= 256 total files, all non-empty
    reporter.progress(stage, _pct(0.95), 4, 4, "Checking Error 157-9999 hygiene (symlinks, sidecars, file count)")
    file_count = 0
    total_bytes = 0
    for p in title_dir.rglob("*"):
        _require(not p.is_symlink(), stage, f"Symlink forbidden in Wii U title tree: {p}")
        if p.is_file():
            _require(
                p.name != ".DS_Store" and not p.name.startswith("._"),
                stage,
                f"macOS metadata sidecar forbidden in title tree: {p}",
            )
            sz = p.stat().st_size
            _require(sz > 0, stage, f"Empty (0-byte) file forbidden in title tree: {p}")
            file_count += 1
            total_bytes += sz

    _require(
        file_count <= MAX_STAGED_FILES,
        stage,
        f"Error 157-9999 guard: staged file count {file_count} > {MAX_STAGED_FILES}",
    )

    summary = {
        "title_id": TITLE_ID,
        "product_code": PRODUCT_CODE,
        "file_count": file_count,
        "total_bytes": total_bytes,
        "code_modules": len(staged_bins),
        "max_codesize_hex": f"{mcs:08X}",
        "romfs_files": w_nfiles,
        "romfs_paks": w_npaks,
        "romfs_pak_bytes": total_pak_bytes,
        "shader_entries": sh_cnt,
        "cb1_entries": cb1_cnt,
    }
    reporter.progress(
        stage,
        _pct(1.0),
        4,
        4,
        f"Verified PASS: {file_count} files ({total_bytes / (1024 ** 3):.2f} GiB), "
        f"max_codesize=0x{mcs:08X}, {sh_cnt} shaders, {w_npaks} RomFS paks",
    )
    return summary


# ---------------------------------------------------------------------------
# Stage 0: Verify Inputs
# ---------------------------------------------------------------------------
def _compute_kit_identity(kit: KitLayout) -> tuple[str, str]:
    """Return (kit_version, kit_sha256) from kit_info.json or a deterministic tool hash."""
    kit_info_p = kit.kit_dir / "kit_info.json"
    if kit_info_p.is_file():
        kit_ver = PIPELINE_VERSION
        try:
            info = json.loads(kit_info_p.read_text(encoding="utf-8"))
            if isinstance(info, dict):
                raw_ver = info.get("kitVersion") or info.get("kit_version")
                if isinstance(raw_ver, str):
                    raw_ver = raw_ver.strip()
                if raw_ver:
                    kit_ver = str(raw_ver)
        except Exception:
            pass
        return kit_ver, sha256_file(kit_info_p)

    h = hashlib.sha256()
    h.update(f"pipeline:{PIPELINE_VERSION}\n".encode("utf-8"))
    for rel in (
        "packaging/acnh_build_pipeline.py",
        "recomp/gen.py",
        "recomp/lifter.py",
        "recomp/simd_c.py",
        "recomp/rpl_pack.py",
        "shaders/extract_and_audit.py",
        "shaders/pack_cb1.py",
        "shaders/maxwell_to_latte.py",
        "assets/convert_romfs.py",
        "assets/downscale_wiiu_textures.py",
        "assets/build_romfs_index.py",
        "assets/repack_fast_romfs.py",
    ):
        p = kit.tools_dir / rel
        if p.is_file():
            h.update(f"{rel}:{sha256_file(p)}\n".encode("utf-8"))
    return PIPELINE_VERSION, h.hexdigest()


def _compute_stage1_tool_fingerprint(kit: KitLayout) -> str:
    """Compute a deterministic SHA-256 fingerprint over all Stage 1 lifting scripts and inputs."""
    h = hashlib.sha256()
    for rel in (
        "recomp/gen.py",
        "recomp/lifter.py",
        "recomp/simd_c.py",
        "recomp/analyze.py",
        "recomp/nso.py",
    ):
        p = kit.tools_dir / rel
        if p.is_file():
            h.update(f"tool:{rel}:{sha256_file(p)}\n".encode("utf-8"))
    for label, p in (
        ("rt_h", kit.rt_h),
        ("hot_main_addrs", kit.hot_main_addrs),
        ("sdk_reachable_addrs", kit.sdk_reachable_addrs),
        ("hle_symbols", kit.hle_symbols),
    ):
        h.update(f"data:{label}:{sha256_file(p)}\n".encode("utf-8"))
    return h.hexdigest()


def _verify_posix_executable(path: Path, stage: str, label: str) -> None:
    if sys.platform != "win32" and not os.access(path, os.X_OK):
        raise PipelineError(
            stage,
            f"Required executable {label} lacks +x permission: {path}",
        )


def stage_0_verify_inputs(
    kit: KitLayout,
    exefs_dir: Path,
    romfs_dir: Path,
    work_dir: Path,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
    shader_variants: Path | None = None,
    allow_empty_variants: bool = False,
) -> None:
    stage = "verify_inputs"
    reporter.progress(stage, 0, 0, 4, "Verifying Python modules, Switch v1.0.0 ExeFS, RomFS, and build kit")

    # Preflight 1: Upfront validate all 6 required Python modules
    missing_mods: list[str] = []
    for mod_name in REQUIRED_PYTHON_MODULES:
        try:
            importlib.import_module(mod_name)
        except Exception as exc:
            missing_mods.append(f"{mod_name} ({type(exc).__name__}: {exc})")
    if missing_mods:
        raise PipelineError(
            stage,
            "Missing or broken required Python module(s): " + "; ".join(missing_mods),
        )

    main_p = exefs_dir / "main"
    sdk_p = exefs_dir / "sdk"
    npdm_p = exefs_dir / "main.npdm"
    rstb_p = romfs_dir / "System" / "Resource" / "ResourceSizeTable.srsizetable"

    _require(main_p.is_file(), stage, f"Missing Switch ExeFS main: {main_p}")
    _require(sdk_p.is_file(), stage, f"Missing Switch ExeFS sdk: {sdk_p}")
    _require(npdm_p.is_file() and npdm_p.stat().st_size > 0, stage, f"Missing or empty ExeFS main.npdm: {npdm_p}")
    _require(rstb_p.is_file() and rstb_p.stat().st_size > 0, stage, f"Missing Switch RomFS RSTB: {rstb_p}")

    # Preflight 2: Cache (main_size, main_mtime_ns, sdk_size, sdk_mtime_ns) to skip redundant SHA-256 on retries
    main_st = main_p.stat()
    sdk_st = sdk_p.stat()
    prev_s0 = ckpt.stage_state(stage)
    if (
        ckpt.is_stage_done(stage)
        and prev_s0.get("main_sha256") == EXPECTED_MAIN_SHA256
        and prev_s0.get("sdk_sha256") == EXPECTED_SDK_SHA256
        and prev_s0.get("main_size") == main_st.st_size
        and prev_s0.get("main_mtime_ns") == main_st.st_mtime_ns
        and prev_s0.get("sdk_size") == sdk_st.st_size
        and prev_s0.get("sdk_mtime_ns") == sdk_st.st_mtime_ns
    ):
        main_sha = EXPECTED_MAIN_SHA256
        sdk_sha = EXPECTED_SDK_SHA256
        reporter.progress(stage, 1, 2, 4, "ExeFS main & sdk unchanged since last verification (SHA-256 cached)")
    else:
        reporter.progress(stage, 1, 1, 4, "Computing SHA-256 of exefs/main")
        main_sha = sha256_file(main_p)
        _require(
            main_sha == EXPECTED_MAIN_SHA256,
            stage,
            f"exefs/main SHA-256 mismatch (ACNH Switch v1.0.0 required): got {main_sha}, expected {EXPECTED_MAIN_SHA256}",
        )

        reporter.progress(stage, 1, 2, 4, "Computing SHA-256 of exefs/sdk")
        sdk_sha = sha256_file(sdk_p)
        _require(
            sdk_sha == EXPECTED_SDK_SHA256,
            stage,
            f"exefs/sdk SHA-256 mismatch (ACNH Switch v1.0.0 required): got {sdk_sha}, expected {EXPECTED_SDK_SHA256}",
        )

    reporter.progress(stage, 2, 3, 4, "Checking clean-room kit tools, runtime pack & devkitPro")
    try:
        _ = kit.acnh_rpx
        _ = kit.acnh_rt_rpl
        _ = kit.acnh_rt_def
        _ = kit.rt_h
        for xml_name in ("app.xml", "cos.xml", "meta.xml"):
            _ = kit.template_xml(xml_name)
        _ = kit.hot_main_addrs
        _ = kit.sdk_reachable_addrs
        _ = kit.hle_symbols
        if shader_variants is not None:
            _require(
                shader_variants.is_file() and shader_variants.stat().st_size > 0,
                stage,
                f"Missing or empty --shader-variants manifest: {shader_variants}",
            )
        elif not allow_empty_variants:
            kit_variants = kit.data_dir / "shader_variants.txt"
            _require(
                kit_variants.is_file() and kit_variants.stat().st_size > 0,
                stage,
                f"Missing required shader variants manifest: {kit_variants}. "
                "Provide a full v1.5.0+ builder kit containing data/shader_variants.txt, "
                "pass --shader-variants <path>, or pass --allow-empty-variants for dev/partial builds.",
            )
        for rel_script in (
            "recomp/gen.py",
            "recomp/rpl_pack.py",
            "shaders/extract_and_audit.py",
            "shaders/pack_cb1.py",
            "shaders/maxwell_to_latte.py",
            "shaders/r600_audit.py",
            "assets/convert_romfs.py",
            "assets/convert_movie.py",
            "assets/strip_maxwell_ucode.py",
            "assets/optimize_romfs_ram.py",
            "assets/downscale_wiiu_textures.py",
            "assets/build_romfs_index.py",
            "assets/repack_fast_romfs.py",
        ):
            _ = kit.tool_script(rel_script)
        texdecode_p = kit.native_bin("texdecode_cli", extra_dirs=[kit.tools_dir / "assets"], required=True)
        bars_baker_p = kit.native_bin("bars_ima_baker", extra_dirs=[kit.kit_dir / "build"], required=True)
        maxwell_cli_p = kit.native_bin("maxwell_cli", extra_dirs=[kit.kit_dir / "build" / "shaders"], required=True)
        glslcompiler_p = kit.native_bin("glslcompiler", required=True)
    except FileNotFoundError as exc:
        raise PipelineError(stage, str(exc)) from exc

    for label, bin_p in (
        ("texdecode_cli", texdecode_p),
        ("bars_ima_baker", bars_baker_p),
        ("maxwell_cli", maxwell_cli_p),
        ("glslcompiler", glslcompiler_p),
    ):
        assert bin_p is not None
        _verify_posix_executable(bin_p, stage, label)

    if (romfs_dir / "Movie" / "OpeningMovie.webm").is_file():
        ffmpeg_p = kit.ffmpeg_bin()
        ffprobe_p = kit.ffprobe_bin()
        if ffmpeg_p is None or ffprobe_p is None:
            missing_ff = [n for n, p in (("ffmpeg", ffmpeg_p), ("ffprobe", ffprobe_p)) if p is None]
            raise PipelineError(
                stage,
                f"Missing required movie transcoding binary(ies): {', '.join(missing_ff)} "
                f"(checked {kit.bin_dir} and system PATH; required because RomFS contains Movie/OpeningMovie.webm)",
            )
        _verify_posix_executable(ffmpeg_p, stage, "ffmpeg")
        _verify_posix_executable(ffprobe_p, stage, "ffprobe")

    if kit.devkitpro_dir is None:
        raise PipelineError(
            stage,
            "devkitPro/devkitPPC not found (checked <kit-dir>/devkitpro, DEVKITPRO env, /opt/devkitpro)",
        )
    dkp_bins = [kit.devkitpro_dir / "devkitPPC" / "bin", kit.devkitpro_dir / "tools" / "bin"]
    for req_tool in ("powerpc-eabi-gcc", "powerpc-eabi-size", "powerpc-eabi-objdump", "rplexportgen", "rplimportgen", "elf2rpl", "readrpl"):
        tool_p = find_executable_in_dirs(req_tool, dkp_bins, allow_system_path=False)
        if tool_p is None:
            raise PipelineError(stage, f"Missing devkitPro tool '{req_tool}' in {kit.devkitpro_dir}")
        _verify_posix_executable(tool_p, stage, req_tool)
    if not (kit.devkitpro_dir / "wut" / "share" / "wut.ld").is_file():
        raise PipelineError(stage, f"Missing WUT linker script: {kit.devkitpro_dir / 'wut/share/wut.ld'}")

    # Auto-invalidate stale stage checkpoints when kit_version or kit_sha256 changes
    kit_version, kit_sha256 = _compute_kit_identity(kit)
    prev_kit_ver = ckpt.data.get("kit_version")
    prev_kit_sha = ckpt.data.get("kit_sha256")
    if (prev_kit_ver and prev_kit_ver != kit_version) or (prev_kit_sha and prev_kit_sha != kit_sha256):
        reporter.warn(
            stage,
            f"Build kit updated (version {prev_kit_ver} -> {kit_version}, "
            f"sha {str(prev_kit_sha)[:12]} -> {kit_sha256[:12]}) -- invalidating stale build checkpoints",
        )
        for stale_stage in ("lift_code", "compile_rpls", "build_shaders", "convert_romfs", "stage_title"):
            ckpt.data["stages"].pop(stale_stage, None)
        _unlink_with_retry(work_dir / "romfs_wiiu" / ".mip0_dropped")
        try:
            safe_rmtree(work_dir / "scratch" / "romfs_backups")
        except OSError:
            pass
    ckpt.data["kit_version"] = kit_version
    ckpt.data["kit_sha256"] = kit_sha256

    # Cache verified ExeFS via hardlink/CoW into work_dir/exefs for fast --runtime-only rebuilds
    exefs_cache = work_dir / "exefs"
    for nm in ("main", "sdk", "main.npdm"):
        stage_file(exefs_dir / nm, exefs_cache / nm)

    ckpt.data["exefs_hashes"] = {"main": main_sha, "sdk": sdk_sha}
    ckpt.mark_stage_done(
        stage,
        main_sha256=main_sha,
        sdk_sha256=sdk_sha,
        main_size=main_st.st_size,
        main_mtime_ns=main_st.st_mtime_ns,
        sdk_size=sdk_st.st_size,
        sdk_mtime_ns=sdk_st.st_mtime_ns,
    )
    reporter.progress(stage, 2, 4, 4, "Inputs verified (ACNH Switch v1.0.0 SHA-256 OK)")


# ---------------------------------------------------------------------------
# Stage 1: Lift Code (ARM64 -> Portable C)
# ---------------------------------------------------------------------------
def _read_rt_base_hex(rt_h: Path, define_name: str) -> str:
    """Read MAIN_BASE / SDK_BASE hex constant from kit's include/rt.h (fallback: 'auto')."""
    try:
        txt = rt_h.read_text(encoding="utf-8", errors="replace")
        m = re.search(rf"^#define\s+{define_name}\s+(0x[0-9a-fA-F]+)", txt, re.M)
        if m:
            return m.group(1)
    except Exception:
        pass
    return "auto"


def _main_lifted_valid(main_out: Path) -> bool:
    if not (main_out / "main_rpl_manifest.json").is_file():
        return False
    hot_dir = main_out / "hot_0"
    if not hot_dir.is_dir() or not (hot_dir / "hot_0_table.c").is_file():
        return False
    for i in range(9):
        pdir = main_out / f"main_p{i}"
        if not pdir.is_dir() or not (pdir / f"main_p{i}_table.c").is_file():
            return False
    return True


def _sdk_lifted_valid(sdk_out: Path) -> bool:
    return (sdk_out / "sdk_rpl_manifest.json").is_file() and (sdk_out / "sdk_table.c").is_file()


def _lifted_sources_valid(gen_dir: Path) -> bool:
    if not _main_lifted_valid(gen_dir / "main"):
        return False
    if not _sdk_lifted_valid(gen_dir / "sdk"):
        return False
    for _, _, rel_sub in GAME_RPL_SPECS:
        if not (gen_dir / rel_sub).is_dir():
            return False
    return True


def stage_1_lift_code(
    kit: KitLayout,
    exefs_dir: Path,
    work_dir: Path,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
) -> None:
    stage = "lift_code"
    gen_dir = work_dir / "gen"

    st = ckpt.stage_state(stage)
    tool_fp = _compute_stage1_tool_fingerprint(kit)
    prev_fp = st.get("tool_fingerprint")
    if prev_fp and prev_fp != tool_fp:
        reporter.warn(
            stage,
            f"Stage 1 recomp tools/inputs changed ({prev_fp[:12]} -> {tool_fp[:12]}) -- "
            "invalidating cached lifted C sources and compiled RPLs",
        )
        st.clear()
        compile_st = ckpt.stage_state("compile_rpls")
        compile_st["status"] = "in_progress"
        compile_st["completed_rpls"] = {}
        ckpt.save()

    # If Stage 2 is already completely done and ABI-compatible (and Stage 1 tools unchanged), skip Stage 1
    if (
        prev_fp == tool_fp
        and ckpt.is_stage_done("compile_rpls")
        and _all_rpls_valid(
            work_dir / "rpls",
            ckpt,
            expected_rt_def_sha=sha256_file(kit.acnh_rt_def),
        )
    ):
        reporter.progress(stage, 10, 2, 2, "Skipping lift_code (all 11 RPLs already compiled & cached)")
        return

    if prev_fp == tool_fp and ckpt.is_stage_done(stage) and _lifted_sources_valid(gen_dir):
        reporter.progress(stage, 10, 2, 2, "Resuming: lifted C sources already cached")
        return

    ckpt.mark_stage_in_progress(stage, tool_fingerprint=tool_fp)
    gen_py = kit.tool_script("recomp/gen.py")
    rt_h = kit.rt_h
    env = kit.base_env(include_devkitpro=False)
    env["ACNH_RT_H"] = str(rt_h)
    log_path = work_dir / "logs" / "stage1_lift_code.log"

    main_out = gen_dir / "main"
    sdk_out = gen_dir / "sdk"

    # 1/2: Lift main (hot_0 + main_p0..8)
    if not (st.get("main_done") and _main_lifted_valid(main_out)):
        reporter.progress(stage, 3, 0, 2, "Lifting Switch main NSO -> hot_0 + main_p0..8")
        main_base = _read_rt_base_hex(rt_h, "MAIN_BASE")
        cmd_main = [
            sys.executable, str(gen_py),
            "main", str(exefs_dir / "main"), main_base, str(main_out),
            "--rpl-split", "9",
            "--inline-addrs", str(kit.hot_main_addrs),
            "--hot-rpl",
            "--hot-max-insns", "150",
            "--hot-protect-top", "50",
        ]
        run_step_cmd(cmd_main, stage, "gen.py main", env, reporter, log_path=log_path)
        _require(_main_lifted_valid(main_out), stage, "main lifted dirs (hot_0 + main_p0..8) incomplete after gen.py")
        st["main_done"] = True
        ckpt.save()
    reporter.progress(stage, 6, 1, 2, "Lifted main NSO (10 parts: hot_0 + main_p0..8)")

    # 2/2: Lift sdk (reachable subset + HLE list)
    if not (st.get("sdk_done") and _sdk_lifted_valid(sdk_out)):
        reporter.progress(stage, 7, 1, 2, "Lifting Switch sdk NSO -> sdk_0")
        sdk_base = _read_rt_base_hex(rt_h, "SDK_BASE")
        cmd_sdk = [
            sys.executable, str(gen_py),
            "sdk", str(exefs_dir / "sdk"), sdk_base, str(sdk_out),
            "--only-addrs", str(kit.sdk_reachable_addrs),
            "--hle", str(kit.hle_symbols),
        ]
        run_step_cmd(cmd_sdk, stage, "gen.py sdk", env, reporter, log_path=log_path)
        _require(_sdk_lifted_valid(sdk_out), stage, "sdk lifted output incomplete after gen.py")
        st["sdk_done"] = True
        ckpt.save()

    _require(_lifted_sources_valid(gen_dir), stage, "Lifted C output validation failed after gen.py")
    ckpt.mark_stage_done(stage, main_done=True, sdk_done=True, tool_fingerprint=tool_fp)
    reporter.progress(stage, 10, 2, 2, "Lifted main + sdk C sources complete")


# ---------------------------------------------------------------------------
# Stage 2: Compile All 11 Game RPLs (Per-RPL Checkpointed!)
# ---------------------------------------------------------------------------
def _rpl_matches_checkpoint(rpls_dir: Path, rpl_name: str, rec: dict | None) -> bool:
    if not isinstance(rec, dict):
        return False
    p = rpls_dir / f"{rpl_name}.rpl"
    if not p.is_file():
        return False
    if p.stat().st_size != rec.get("size") or p.stat().st_size == 0:
        return False
    if p.read_bytes()[:4] != b"\x7fELF":
        return False
    return sha256_file(p) == rec.get("sha256")


def _all_rpls_valid(rpls_dir: Path, ckpt: CheckpointStore | None = None, expected_rt_def_sha: str | None = None) -> bool:
    if not rpls_dir.is_dir():
        return False
    st = ckpt.data.get("stages", {}).get("compile_rpls", {}) if ckpt is not None else {}
    if expected_rt_def_sha and st.get("rt_def_sha256") and st.get("rt_def_sha256") != expected_rt_def_sha:
        return False
    completed = st.get("completed_rpls", {})
    for rpl_name, _, _ in GAME_RPL_SPECS:
        p = rpls_dir / f"{rpl_name}.rpl"
        if not p.is_file() or p.stat().st_size == 0 or p.read_bytes()[:4] != b"\x7fELF":
            return False
        if ckpt is not None and rpl_name in completed:
            if p.stat().st_size != completed[rpl_name].get("size"):
                return False
    return True


def stage_2_compile_rpls(
    kit: KitLayout,
    work_dir: Path,
    jobs: int,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
) -> None:
    stage = "compile_rpls"
    rpls_dir = work_dir / "rpls"
    rpls_dir.mkdir(parents=True, exist_ok=True)
    rpl_obj_root = work_dir / "rpl_obj"
    gen_dir = work_dir / "gen"

    rt_def = kit.acnh_rt_def
    rt_def_sha = sha256_file(rt_def)
    st = ckpt.stage_state(stage)

    # Invalidate cached RPLs if acnh_rt.def ABI changed
    if st.get("rt_def_sha256") and st.get("rt_def_sha256") != rt_def_sha:
        reporter.warn(stage, "acnh_rt.def changed since last run -- invalidating cached RPLs")
        st["completed_rpls"] = {}
        st["status"] = "in_progress"
    st["rt_def_sha256"] = rt_def_sha
    completed: dict = st.setdefault("completed_rpls", {})

    total = len(GAME_RPL_SPECS)
    if ckpt.is_stage_done(stage) and _all_rpls_valid(rpls_dir, ckpt, expected_rt_def_sha=rt_def_sha):
        reporter.progress(stage, 45, total, total, "Resuming: all 11 game RPLs already compiled & cached")
        return

    ckpt.mark_stage_in_progress(stage)
    rpl_pack_py = kit.tool_script("recomp/rpl_pack.py")
    include_dir = kit.include_dir
    _require(kit.devkitpro_dir is not None, stage, "devkitPro directory unavailable for rpl_pack.py")
    assert kit.devkitpro_dir is not None
    env = kit.base_env(include_devkitpro=True)
    log_path = work_dir / "logs" / "stage2_compile_rpls.log"

    for idx, (rpl_name, part, rel_sub) in enumerate(GAME_RPL_SPECS, start=1):
        pct_start = 10 + int(((idx - 1) / total) * 35)
        pct_end = 10 + int((idx / total) * 35)

        if _rpl_matches_checkpoint(rpls_dir, rpl_name, completed.get(rpl_name)):
            reporter.progress(stage, pct_end, idx, total, f"Cached {rpl_name}.rpl ({idx}/{total})")
            continue

        src_dir = gen_dir / rel_sub
        _require(src_dir.is_dir(), stage, f"Missing lifted C directory for {rpl_name}: {src_dir}")
        out_rpl = rpls_dir / f"{rpl_name}.rpl"
        obj_dir = rpl_obj_root / rpl_name

        reporter.progress(stage, pct_start, idx, total, f"Compiling {rpl_name}.rpl ({idx}/{total}, -j {jobs})")
        cmd = [
            sys.executable, str(rpl_pack_py),
            "--part", part,
            "--rpl-name", rpl_name,
            "--src-dir", str(src_dir),
            "--out-dir", str(obj_dir),
            "--rpl-out", str(out_rpl),
            "--include", str(include_dir),
            "--rt-import-def", str(rt_def),
            "--devkitpro", str(kit.devkitpro_dir),
            "--wut-root", str(kit.devkitpro_dir / "wut"),
            "--clean-intermediates",
            "-j", str(jobs),
        ]
        run_step_cmd(cmd, stage, f"rpl_pack.py {rpl_name}", env, reporter, log_path=log_path)

        _require(
            out_rpl.is_file() and out_rpl.stat().st_size > 0 and out_rpl.read_bytes()[:4] == b"\x7fELF",
            stage,
            f"Compiled RPL missing or invalid: {out_rpl}",
        )
        completed[rpl_name] = {
            "size": out_rpl.stat().st_size,
            "sha256": sha256_file(out_rpl),
            "completed_at": utc_now_iso(),
        }
        ckpt.save()
        try:
            safe_rmtree(obj_dir)
        except OSError as exc:
            reporter.warn(stage, f"Non-fatal cleanup error removing {obj_dir}: {exc}")
        reporter.progress(
            stage,
            pct_end,
            idx,
            total,
            f"Built {rpl_name}.rpl ({out_rpl.stat().st_size / 1048576:.2f} MiB)",
        )

    ckpt.mark_stage_done(stage)
    try:
        safe_rmtree(rpl_obj_root)
    except OSError as exc:
        reporter.warn(stage, f"Non-fatal cleanup error removing {rpl_obj_root}: {exc}")
    reporter.progress(stage, 45, total, total, "All 11 game RPLs compiled and verified")


# ---------------------------------------------------------------------------
# Stage 3: Build Shaders (Maxwell -> Latte GX2 + R600 Audit)
# ---------------------------------------------------------------------------
def _shaders_valid(shaders_dir: Path) -> bool:
    pak = shaders_dir / "wiiu_shaders.pak"
    cb1 = shaders_dir / "wiiu_shader_cb1.bin"
    if not (pak.is_file() and cb1.is_file()):
        return False
    if pak.stat().st_size < 32 or cb1.stat().st_size < 16:
        return False
    with pak.open("rb") as f:
        sh_hdr = f.read(16)
    with cb1.open("rb") as f:
        cb1_hdr = f.read(16)
    sh_magic, _sh_ver, sh_cnt = struct.unpack_from(">4sII", sh_hdr, 0)
    cb1_magic, _cb1_ver, cb1_cnt = struct.unpack_from(">4sII", cb1_hdr, 0)
    return sh_magic == b"WSPK" and sh_cnt >= MIN_SHADER_COUNT and cb1_magic == b"WCB1" and cb1_cnt > 0


def stage_3_build_shaders(
    kit: KitLayout,
    exefs_dir: Path,
    romfs_dir: Path,
    work_dir: Path,
    jobs: int,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
    shader_variants: Path | None = None,
    allow_empty_variants: bool = False,
) -> None:
    stage = "build_shaders"
    shaders_dir = work_dir / "shaders"
    shaders_dir.mkdir(parents=True, exist_ok=True)

    kit_variants = kit.data_dir / "shader_variants.txt"
    if shader_variants is not None:
        _require(
            shader_variants.is_file() and shader_variants.stat().st_size > 0,
            stage,
            f"Missing or empty --shader-variants manifest: {shader_variants}",
        )
        variants_path = shader_variants
        variants_source = f"cli:{shader_variants.name}"
    elif kit_variants.is_file():
        _require(
            kit_variants.stat().st_size > 0,
            stage,
            f"Kit shader variants manifest is empty (0 bytes): {kit_variants}",
        )
        variants_path = kit_variants
        variants_source = "kit:data/shader_variants.txt"
    elif allow_empty_variants:
        variants_path = shaders_dir / "empty_variants.txt"
        _atomic_write_text(variants_path, "")
        variants_source = "empty(--allow-empty-variants)"
        reporter.warn(
            stage,
            f"Missing {kit_variants}; proceeding with empty shader_variants manifest due to --allow-empty-variants",
        )
    else:
        raise PipelineError(
            stage,
            f"Missing required shader variants manifest: {kit_variants}. "
            "Provide a full v1.5.0+ builder kit containing data/shader_variants.txt, "
            "pass --shader-variants <path>, or pass --allow-empty-variants for dev/partial builds.",
        )

    empty_sha256 = hashlib.sha256(b"").hexdigest()
    variants_sha256 = sha256_file(variants_path)
    st = ckpt.stage_state(stage)
    prev_variants_sha = st.get("variants_sha256") or empty_sha256

    if ckpt.is_stage_done(stage) and _shaders_valid(shaders_dir) and prev_variants_sha == variants_sha256:
        reporter.progress(stage, 62, 4, 4, "Resuming: wiiu_shaders.pak & wiiu_shader_cb1.bin already cached")
        return

    if prev_variants_sha != variants_sha256:
        reporter.warn(stage, f"Shader variants manifest changed ({variants_source}) -- rebuilding Stage 3 shaders")
        st["substeps"] = {}
    subs: dict = st.setdefault("substeps", {})
    st["variants_source"] = variants_source
    st["variants_sha256"] = variants_sha256
    ckpt.mark_stage_in_progress(stage)

    env = kit.base_env(include_devkitpro=False)
    log_path = work_dir / "logs" / "stage3_build_shaders.log"

    maxwell_cli_src = kit.native_bin("maxwell_cli", extra_dirs=[kit.kit_dir / "build" / "shaders"], required=True)
    glslcompiler = kit.native_bin("glslcompiler", required=True)
    assert maxwell_cli_src is not None and glslcompiler is not None

    def _blobs_non_empty() -> bool:
        blobs_dir = shaders_dir / "blobs"
        return blobs_dir.is_dir() and any(blobs_dir.iterdir())

    # 3.1 extract_and_audit.py
    if not (subs.get("extract_and_audit") and (shaders_dir / "extracted_index.jsonl").is_file() and _blobs_non_empty()):
        reporter.progress(stage, 46, 1, 4, f"Extracting Maxwell shaders from RomFS + ExeFS ({variants_source})")
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("shaders/extract_and_audit.py")),
                "--romfs", str(romfs_dir),
                "--exefs", str(exefs_dir),
                "--variants", str(variants_path),
                "--cli", str(maxwell_cli_src),
                "--out", str(shaders_dir),
            ],
            stage,
            "extract_and_audit.py",
            env,
            reporter,
            log_path=log_path,
        )
        _require(_blobs_non_empty(), stage, f"extract_and_audit.py left empty blobs/ directory in {shaders_dir}")
        subs["extract_and_audit"] = True
        ckpt.save()
    reporter.progress(stage, 49, 1, 4, "Maxwell shaders extracted")

    # 3.2 pack_cb1.py
    cb1_out = shaders_dir / "wiiu_shader_cb1.bin"
    if not (subs.get("pack_cb1") and cb1_out.is_file() and cb1_out.read_bytes()[:4] == b"WCB1"):
        reporter.progress(stage, 49, 2, 4, "Packing Maxwell CB1 constant sidecar (WCB1)")
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("shaders/pack_cb1.py")),
                "--build-dir", str(shaders_dir),
                "--out", str(cb1_out),
                "--mirror", str(cb1_out),
            ],
            stage,
            "pack_cb1.py",
            env,
            reporter,
            log_path=log_path,
        )
        subs["pack_cb1"] = True
        ckpt.save()
    reporter.progress(stage, 50, 2, 4, "Packed wiiu_shader_cb1.bin")

    # 3.3 maxwell_to_latte.py (checkpointed ONLY after r600_audit.py passes!)
    pak_out = shaders_dir / "wiiu_shaders.pak"
    if not (subs.get("maxwell_to_latte") and subs.get("r600_audit") and pak_out.is_file() and pak_out.read_bytes()[:4] == b"WSPK"):
        reporter.progress(stage, 51, 3, 4, f"Compiling Maxwell -> Latte GX2 shaders ({jobs} workers)")
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("shaders/maxwell_to_latte.py")),
                "--compiler", str(glslcompiler),
                "--variants", str(variants_path),
                "--romfs", str(romfs_dir),
                "--build-dir", str(shaders_dir),
                "--cli", str(maxwell_cli_src),
                "--extra-bnsh-scope", "all",
                "--workers", str(jobs),
            ],
            stage,
            "maxwell_to_latte.py",
            env,
            reporter,
            log_path=log_path,
        )
    reporter.progress(stage, 60, 3, 4, "Compiled wiiu_shaders.pak")

    # 3.4 r600_audit.py (MUST report 0 errors!)
    reporter.progress(stage, 60, 4, 4, "Running Latte R600 hardware audit on wiiu_shaders.pak")
    proc = run_step_cmd(
        [
            sys.executable, str(kit.tool_script("shaders/r600_audit.py")),
            str(pak_out),
        ],
        stage,
        "r600_audit.py",
        env,
        reporter,
        log_path=log_path,
        capture_stdout=True,
    )
    try:
        audit_rep = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        raise PipelineError(stage, f"r600_audit.py returned non-JSON output: {exc}") from exc
    _atomic_write_text(shaders_dir / "r600_audit.json", json.dumps(audit_rep, indent=2) + "\n")
    sh_total = int(audit_rep.get("total", 0))
    _require(
        audit_rep.get("ok") is True and int(audit_rep.get("errors", -1)) == 0,
        stage,
        f"r600_audit.py failed: ok={audit_rep.get('ok')} errors={audit_rep.get('errors')}",
    )
    _require(
        sh_total >= MIN_SHADER_COUNT,
        stage,
        f"Compiled shader count {sh_total} < minimum required {MIN_SHADER_COUNT}",
    )
    subs["maxwell_to_latte"] = True
    subs["r600_audit"] = True

    ckpt.mark_stage_done(
        stage,
        pak_sha256=sha256_file(pak_out),
        cb1_sha256=sha256_file(cb1_out),
        shader_entries=audit_rep.get("total", 0),
        variants_source=variants_source,
        variants_sha256=variants_sha256,
    )

    # Clean intermediate shader extraction/GLSL caches now that wiiu_shaders.pak is verified
    for tmp_sub in ("tmp_exefs", "tmp_zs", "raw_glsl", "latte_gsh", "blobs", "compute_glsl"):
        try:
            safe_rmtree(shaders_dir / tmp_sub)
        except OSError as exc:
            reporter.warn(stage, f"Non-fatal cleanup error removing {shaders_dir / tmp_sub}: {exc}")

    reporter.progress(
        stage,
        62,
        4,
        4,
        f"Shaders audited PASS: {audit_rep.get('total', 0)} pairs, 0 errors",
    )


# ---------------------------------------------------------------------------
# Stage 4: Convert RomFS -> Optimized WRFX v2 .pak Containers
# ---------------------------------------------------------------------------
def _romfs_pak_valid(romfs_pak_dir: Path) -> bool:
    idx_p = romfs_pak_dir / "romfs_index.bin"
    bima_p = romfs_pak_dir / "wiiu_bars_ima.bin"
    if not (idx_p.is_file() and bima_p.is_file()):
        return False
    idx_sz = idx_p.stat().st_size
    bima_sz = bima_p.stat().st_size
    if idx_sz < 48 + 0x200 or bima_sz < 32:
        return False
    with idx_p.open("rb") as f:
        hdr = f.read(48)
    magic, ver, nfiles, _toff, tsz, totsz, npaks, _pad = struct.unpack_from(">4sIIQQQIQ", hdr, 0)
    if magic != b"WRFX" or ver != 2 or nfiles == 0 or not (1 <= npaks < 16):
        return False
    if idx_sz != 48 + 0x200 + tsz + nfiles * 24:
        return False
    b_magic, b_ver, bcnt, bn, btsz, btotsz = struct.unpack_from(">4sIIIQQ", bima_p.read_bytes()[:32], 0)
    if b_magic != b"BIMA" or b_ver != 1 or bn != nfiles or btsz != tsz or btotsz != totsz:
        return False
    if bima_sz != 32 + bcnt * 24:
        return False
    for pid in range(npaks):
        pp = romfs_pak_dir / f"romfs_{pid}.pak"
        if not pp.is_file() or not (0 < pp.stat().st_size < LIMIT_32BIT_PAK_BYTES):
            return False
    return True


def _wlz4_uncompressed_size(path: Path) -> int:
    raw = path.read_bytes()[:8]
    if len(raw) == 8 and raw[:4] == b"WLZ4":
        return struct.unpack_from(">I", raw, 4)[0]
    return path.stat().st_size


def stage_4_convert_romfs(
    kit: KitLayout,
    romfs_dir: Path,
    work_dir: Path,
    jobs: int,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
) -> None:
    stage = "convert_romfs"
    romfs_pak_dir = work_dir / "romfs_pak"
    romfs_wiiu_dir = work_dir / "romfs_wiiu"
    romfs_pak_raw_dir = work_dir / "romfs_pak_raw"
    scratch_dir = work_dir / "scratch"
    opening_webm = romfs_dir / "Movie" / "OpeningMovie.webm"

    st = ckpt.stage_state(stage)
    if (
        ckpt.is_stage_done(stage)
        and _romfs_pak_valid(romfs_pak_dir)
        and (not opening_webm.is_file() or st.get("movie_transcoded") is True)
    ):
        reporter.progress(stage, 95, 7, 7, "Resuming: repacked WRFX v2 romfs_pak/ already cached")
        return

    subs: dict = st.setdefault("substeps", {})
    ckpt.mark_stage_in_progress(stage)
    scratch_dir.mkdir(parents=True, exist_ok=True)

    # Invalidate older pre-1.5.0 checkpoints that skipped OpeningMovie.webm transcoding
    if opening_webm.is_file() and st.get("movie_transcoded") is not True and subs.get("convert_movie"):
        reporter.warn(
            stage,
            "Previous Stage 4 checkpoint lacked OpeningMovie transcode -- re-running Stage 4 with ffmpeg",
        )
        if romfs_wiiu_dir.is_dir():
            subs["convert_movie"] = False
            subs["build_romfs_index"] = False
            subs["repack_fast_romfs"] = False
        else:
            subs.clear()
        ckpt.save()

    # If resuming mid-Stage-4 and romfs_wiiu was removed before build_romfs_index finished, reset early substeps
    if not subs.get("build_romfs_index") and subs.get("convert_romfs") and not romfs_wiiu_dir.is_dir():
        subs.clear()
        ckpt.save()
    if subs.get("build_romfs_index") and not _romfs_pak_valid(romfs_pak_raw_dir):
        subs["build_romfs_index"] = False
        if not romfs_wiiu_dir.is_dir():
            subs.clear()
        ckpt.save()

    env = kit.base_env(include_devkitpro=False)
    texdecode_bin = kit.native_bin("texdecode_cli", extra_dirs=[kit.tools_dir / "assets"], required=True)
    bars_baker_bin = kit.native_bin("bars_ima_baker", extra_dirs=[kit.kit_dir / "build"], required=True)
    assert texdecode_bin is not None and bars_baker_bin is not None
    env["ACNH_TEXDECODE_BIN"] = str(texdecode_bin)
    env["TEXDECODE_BIN"] = str(texdecode_bin)

    log_path = work_dir / "logs" / "stage4_convert_romfs.log"

    # 4.1 convert_romfs.py --max-dim 512 --texdecode <texdecode_bin>
    if not subs.get("convert_romfs"):
        try:
            safe_rmtree(scratch_dir / "romfs_backups")
        except OSError:
            pass
        reporter.progress(stage, 63, 1, 7, f"Converting Switch RomFS textures & WLZ4 ({jobs} workers)")
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/convert_romfs.py")),
                "--romfs", str(romfs_dir),
                "--out", str(romfs_wiiu_dir),
                "--max-dim", "512",
                "--workers", str(jobs),
                "--texdecode", str(texdecode_bin),
                "--report", str(work_dir / "convert_romfs_report.json"),
            ],
            stage,
            "convert_romfs.py",
            env,
            reporter,
            log_path=log_path,
        )
        subs["convert_romfs"] = True
        ckpt.save()
    reporter.progress(stage, 80, 1, 7, "Converted RomFS textures & WLZ4 archives")

    # 4.2 convert_movie.py (REQUIRED whenever OpeningMovie.webm exists for 100% parity)
    movie_dir = romfs_wiiu_dir / "Movie"
    movie_outputs = (
        movie_dir / "OpeningMovie.h264",
        movie_dir / "OpeningMovie.s16be.pcm",
        movie_dir / "OpeningMovie.json",
    )
    movie_outputs_ok = all(p.is_file() and p.stat().st_size > 0 for p in movie_outputs)
    need_convert_movie = not subs.get("convert_movie")
    if opening_webm.is_file():
        if st.get("movie_transcoded") is not True:
            need_convert_movie = True
        elif not subs.get("build_romfs_index") and not movie_outputs_ok:
            need_convert_movie = True

    if need_convert_movie:
        if opening_webm.is_file():
            ffmpeg_bin = kit.ffmpeg_bin()
            ffprobe_bin = kit.ffprobe_bin()
            if ffmpeg_bin is None or ffprobe_bin is None:
                missing_ff = [n for n, p in (("ffmpeg", ffmpeg_bin), ("ffprobe", ffprobe_bin)) if p is None]
                raise PipelineError(
                    stage,
                    f"Missing required movie transcoding tool(s): {', '.join(missing_ff)} "
                    f"(checked {kit.bin_dir} and system PATH). "
                    "OpeningMovie.webm is present in RomFS, so ffmpeg and ffprobe are required "
                    "to produce OpeningMovie.h264, OpeningMovie.s16be.pcm, and OpeningMovie.json.",
                )
            _verify_posix_executable(ffmpeg_bin, stage, "ffmpeg")
            _verify_posix_executable(ffprobe_bin, stage, "ffprobe")

            reporter.progress(stage, 80, 2, 7, "Transcoding OpeningMovie.webm -> Wii U H.264 + s16be PCM")
            movie_env = env.copy()
            movie_bins: list[str] = []
            for d in (str(ffmpeg_bin.parent), str(ffprobe_bin.parent)):
                if d not in movie_bins:
                    movie_bins.append(d)
            old_path = movie_env.get("PATH", "")
            movie_env["PATH"] = os.pathsep.join(movie_bins + ([old_path] if old_path else []))
            run_step_cmd(
                [
                    sys.executable, str(kit.tool_script("assets/convert_movie.py")),
                    "--input", str(opening_webm),
                    "--out-dir", str(movie_dir),
                    "--ffmpeg", str(ffmpeg_bin),
                    "--ffprobe", str(ffprobe_bin),
                ],
                stage,
                "convert_movie.py",
                movie_env,
                reporter,
                log_path=log_path,
            )
            for out_p in movie_outputs:
                _require(
                    out_p.is_file() and out_p.stat().st_size > 0,
                    stage,
                    f"convert_movie.py completed but required movie output is missing or empty: {out_p}",
                )
            st["movie_transcoded"] = True
        else:
            reporter.warn(
                stage,
                f"OpeningMovie.webm not present in {romfs_dir / 'Movie'}; skipping movie transcode",
            )
            st["movie_transcoded"] = False
        subs["convert_movie"] = True
        ckpt.save()
    reporter.progress(stage, 82, 2, 7, "Opening movie step complete")

    # 4.3 strip_maxwell_ucode.py (ensuring BOTH Park_UBER_All and Park_Static are stripped!)
    if not subs.get("strip_maxwell_ucode"):
        reporter.progress(stage, 82, 3, 7, "Stripping unused Maxwell microcode (Park_UBER_All + Park_Static)")
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/strip_maxwell_ucode.py")),
                "--orig-romfs", str(romfs_dir),
                "--wiiu-romfs", str(romfs_wiiu_dir),
                "--title-romfs", "",
                "--no-index",
            ],
            stage,
            "strip_maxwell_ucode.py",
            env,
            reporter,
            log_path=log_path,
        )
        # Verify BOTH Park_UBER_All and Park_Static were actually stripped!
        uber_p = romfs_wiiu_dir / "Shader" / "Park_UBER_All.Nin_NX_NVN.szs"
        static_p = romfs_wiiu_dir / "Effect" / "Park_Static.Nin_NX_NVN.szs"
        _require(uber_p.is_file(), stage, f"Missing stripped shader archive: {uber_p}")
        _require(static_p.is_file(), stage, f"Missing stripped effect archive: {static_p}")
        uber_usz = _wlz4_uncompressed_size(uber_p)
        static_usz = _wlz4_uncompressed_size(static_p)
        _require(
            uber_usz < 25 * 1024 * 1024,
            stage,
            f"Park_UBER_All was NOT stripped (uncompressed={uber_usz / 1048576:.2f} MiB >= 25 MiB)",
        )
        _require(
            static_usz <= 28 * 1024 * 1024,
            stage,
            f"Park_Static was NOT stripped (uncompressed={static_usz / 1048576:.2f} MiB > 28 MiB)",
        )
        subs["strip_maxwell_ucode"] = True
        ckpt.save()
    reporter.progress(stage, 84, 3, 7, "Stripped Maxwell microcode from Park_UBER_All & Park_Static")

    # 4.4 optimize_romfs_ram.py (--no-index, no scratch sync/index shims)
    if not subs.get("optimize_romfs_ram"):
        reporter.progress(stage, 84, 4, 7, "Applying RomFS RAM optimizations (BAHS/VFXB ucode + CJK font stubs)")
        opt_bkp_dir = scratch_dir / "romfs_backups"
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/optimize_romfs_ram.py")),
                "--wiiu-romfs", str(romfs_wiiu_dir),
                "--title-romfs", "",
                "--backup-dir", str(opt_bkp_dir),
                "--no-index",
            ],
            stage,
            "optimize_romfs_ram.py",
            env,
            reporter,
            log_path=log_path,
        )
        subs["optimize_romfs_ram"] = True
        ckpt.save()
    reporter.progress(stage, 86, 4, 7, "RomFS RAM optimizations complete")

    # 4.5 downscale_wiiu_textures.py --min-dim 256 --dirs Model Effect
    if not subs.get("downscale_wiiu_textures"):
        reporter.progress(stage, 86, 5, 7, f"Halving >=256px Model/Effect textures & syncing exact RSTB ({jobs} workers)")
        no_title_romfs = scratch_dir / "nonexistent_title_romfs"
        safe_rmtree(no_title_romfs)
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/downscale_wiiu_textures.py")),
                "--orig-romfs", str(romfs_dir),
                "--wiiu-romfs", str(romfs_wiiu_dir),
                "--title-romfs", str(no_title_romfs),
                "--min-dim", "256",
                "--dirs", "Model", "Effect",
                "--workers", str(jobs),
            ],
            stage,
            "downscale_wiiu_textures.py",
            env,
            reporter,
            log_path=log_path,
        )
        subs["downscale_wiiu_textures"] = True
        ckpt.save()
    # Remove .mip0_dropped marker before indexing so no dotfile enters romfs_*.pak!
    _unlink_with_retry(romfs_wiiu_dir / ".mip0_dropped")
    reporter.progress(stage, 89, 5, 7, "Downscaled Model/Effect mip-0 & synced RSTB")

    # 4.6 build_romfs_index.py --pack-dir
    if not subs.get("build_romfs_index"):
        reporter.progress(stage, 89, 6, 7, "Building WRFX v2 index & raw romfs_*.pak containers")
        romfs_pak_raw_dir.mkdir(parents=True, exist_ok=True)
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/build_romfs_index.py")),
                "--romfs", str(romfs_wiiu_dir),
                "--out", str(romfs_pak_raw_dir / "romfs_index.bin"),
                "--pack-dir", str(romfs_pak_raw_dir),
                "--max-pak-mb", "1600",
            ],
            stage,
            "build_romfs_index.py",
            env,
            reporter,
            log_path=log_path,
        )
        _require(_romfs_pak_valid(romfs_pak_raw_dir), stage, "build_romfs_index.py produced invalid WRFX v2 pack")
        subs["build_romfs_index"] = True
        ckpt.save()
    reporter.progress(stage, 92, 6, 7, "Built raw WRFX v2 romfs_pak_raw/")

    # 4.7 repack_fast_romfs.py --max-pak-mb 1600 --align 64
    if not subs.get("repack_fast_romfs"):
        reporter.progress(stage, 92, 7, 7, f"Baking .bars IMA-ADPCM & repacking boot-ordered 64B-aligned paks ({jobs} workers)")
        romfs_pak_dir.mkdir(parents=True, exist_ok=True)
        run_step_cmd(
            [
                sys.executable, str(kit.tool_script("assets/repack_fast_romfs.py")),
                "--src-dir", str(romfs_pak_raw_dir),
                "--dst-dir", str(romfs_pak_dir),
                "--baker", str(bars_baker_bin),
                "--max-pak-mb", "1600",
                "--align", "64",
                "--workers", str(jobs),
            ],
            stage,
            "repack_fast_romfs.py",
            env,
            reporter,
            log_path=log_path,
        )
        _require(_romfs_pak_valid(romfs_pak_dir), stage, "repack_fast_romfs.py produced invalid WRFX v2 pack")
        subs["repack_fast_romfs"] = True
        ckpt.save()

    # Read final pak count & mark Stage 4 complete BEFORE cleaning intermediates
    with (romfs_pak_dir / "romfs_index.bin").open("rb") as f:
        _, _, w_nfiles, _, _, _, w_npaks, _ = struct.unpack_from(">4sIIQQQIQ", f.read(48), 0)
    ckpt.mark_stage_done(
        stage,
        nfiles=w_nfiles,
        npaks=w_npaks,
        movie_transcoded=bool(st.get("movie_transcoded")),
    )

    # Clean up ~7 GB of intermediates (romfs_wiiu/, romfs_pak_raw/, scratch/)
    reporter.progress(stage, 94, 7, 7, "Cleaning intermediate romfs_wiiu/ & romfs_pak_raw/ (~7 GB reclaimed)")
    for tmp_dir in (romfs_wiiu_dir, romfs_pak_raw_dir, scratch_dir):
        try:
            safe_rmtree(tmp_dir)
        except OSError as exc:
            reporter.warn(stage, f"Non-fatal cleanup error removing {tmp_dir}: {exc}")

    reporter.progress(stage, 95, 7, 7, f"RomFS repacked complete ({w_nfiles:,} files in {w_npaks} paks)")


# ---------------------------------------------------------------------------
# Stage 5: Stage Wii U Title Tree (Full & --runtime-only)
# ---------------------------------------------------------------------------
def _cached_meta_valid(meta_cache_dir: Path) -> bool:
    if not meta_cache_dir.is_dir():
        return False
    try:
        validate_meta_binaries(meta_cache_dir, stage="stage_title")
        return True
    except PipelineError:
        return False


def stage_5_stage_title(
    kit: KitLayout,
    exefs_dir: Path | None,
    romfs_dir: Path | None,
    control_icon: Path | None,
    work_dir: Path,
    out_title_dir: Path,
    ckpt: CheckpointStore,
    reporter: ProgressReporter,
    runtime_only: bool = False,
) -> dict:
    stage = "stage_title"
    pct_base = 10 if runtime_only else 95

    rpls_dir = work_dir / "rpls"
    shaders_dir = work_dir / "shaders"
    romfs_pak_dir = work_dir / "romfs_pak"
    meta_cache_dir = work_dir / "meta"
    exefs_cache_dir = work_dir / "exefs"

    # Validate cached inputs exist AND cached game RPLs match current acnh_rt.def ABI!
    rt_def_sha = sha256_file(kit.acnh_rt_def)
    compile_st = ckpt.data.get("stages", {}).get("compile_rpls", {})
    cached_rt_def_sha = compile_st.get("rt_def_sha256")
    if cached_rt_def_sha and cached_rt_def_sha != rt_def_sha:
        raise PipelineError(
            stage,
            "Cached game RPLs are ABI-incompatible with the current runtime pack "
            f"(acnh_rt.def SHA-256 mismatch: cached {cached_rt_def_sha[:12]} != current {rt_def_sha[:12]}). "
            "Run a full build (without --runtime-only) so Stage 2 recompiles the 11 game RPLs.",
        )
    _require(
        _all_rpls_valid(rpls_dir, ckpt, expected_rt_def_sha=rt_def_sha),
        stage,
        f"Missing, incomplete, or ABI-incompatible cached game RPLs in {rpls_dir}",
    )
    _require(_shaders_valid(shaders_dir), stage, f"Missing or invalid cached shaders in {shaders_dir}")
    _require(_romfs_pak_valid(romfs_pak_dir), stage, f"Missing or invalid cached romfs_pak in {romfs_pak_dir}")

    out_title_dir = out_title_dir.resolve()
    existing_out_meta = out_title_dir / "meta"
    st = ckpt.stage_state(stage)
    texdecode_bin = kit.native_bin("texdecode_cli", extra_dirs=[kit.tools_dir / "assets"], required=False)

    def _safe_control_icon_sha(icon_p: Path | None) -> tuple[Path | None, str]:
        if icon_p is None:
            return None, "procedural"
        try:
            if icon_p.is_file():
                return icon_p, sha256_file(icon_p)
        except Exception as exc:
            reporter.warn(stage, f"Could not read control icon {icon_p} ({exc}); falling back to procedural art")
        return None, "procedural"

    opening_webm = (romfs_dir / "Movie" / "OpeningMovie.webm") if romfs_dir else None
    has_opening_webm = bool(opening_webm is not None and opening_webm.is_file())
    ffmpeg_bin = kit.ffmpeg_bin()
    ffmpeg_present = ffmpeg_bin is not None

    if runtime_only:
        reporter.progress(stage, 15, 1, 4, "Validating cached work-dir rpls/, shaders/, romfs_pak/ & meta/")
        if control_icon is not None:
            eff_icon, icon_sha = _safe_control_icon_sha(control_icon)
            need_meta = (
                not _cached_meta_valid(meta_cache_dir)
                or st.get("control_icon_sha256") != icon_sha
                or st.get("meta_art_version") != META_ART_VERSION
                or st.get("boot_movie_256x128") is not True
                or (romfs_dir is not None and st.get("boot_movie_from_opening") != bool(has_opening_webm))
                or (
                    has_opening_webm
                    and (st.get("ffmpeg_present") != ffmpeg_present or st.get("beach_frame_used") is not True)
                )
            )
            if need_meta:
                reporter.progress(stage, 20, 1, 4, "Regenerating clean-room Wii U meta artwork with updated icon")
                meta_info = generate_cleanroom_meta_binaries(
                    meta_cache_dir=meta_cache_dir,
                    control_icon=eff_icon,
                    opening_movie=opening_webm,
                    ffmpeg_bin=ffmpeg_bin,
                    romfs_dir=romfs_dir,
                    texdecode_bin=texdecode_bin,
                    reporter=reporter,
                )
                validate_meta_binaries(meta_cache_dir, stage=stage)
                st["control_icon_sha256"] = icon_sha
                st["meta_art_version"] = META_ART_VERSION
                st["ffmpeg_present"] = meta_info["ffmpeg_present"]
                st["beach_frame_used"] = meta_info["beach_frame_used"]
                st["boot_movie_from_opening"] = meta_info["boot_movie_from_opening"]
                st["boot_movie_256x128"] = True
                st["meta_cached"] = True
                ckpt.save()
        else:
            needs_opening_upgrade = (
                st.get("meta_art_version") != META_ART_VERSION
                or st.get("boot_movie_256x128") is not True
                or (
                    has_opening_webm
                    and (
                        st.get("boot_movie_from_opening") != bool(has_opening_webm)
                        or (
                            st.get("control_icon_sha256") in (None, "procedural")
                            and (st.get("ffmpeg_present") != ffmpeg_present or st.get("beach_frame_used") is not True)
                        )
                    )
                )
            )
            if not _cached_meta_valid(meta_cache_dir) or needs_opening_upgrade:
                if not needs_opening_upgrade and _cached_meta_valid(existing_out_meta):
                    reporter.info(stage, f"Restoring verified meta/ cache from {existing_out_meta}")
                    meta_cache_dir.mkdir(parents=True, exist_ok=True)
                    for name in REQUIRED_META_BINARIES:
                        stage_file(existing_out_meta / name, meta_cache_dir / name)
                else:
                    reporter.progress(stage, 20, 1, 4, "Regenerating clean-room Wii U meta binaries")
                    meta_info = generate_cleanroom_meta_binaries(
                        meta_cache_dir=meta_cache_dir,
                        control_icon=None,
                        opening_movie=opening_webm,
                        ffmpeg_bin=ffmpeg_bin,
                        romfs_dir=romfs_dir,
                        texdecode_bin=texdecode_bin,
                        reporter=reporter,
                    )
                    validate_meta_binaries(meta_cache_dir, stage=stage)
                    st["control_icon_sha256"] = "procedural"
                    st["meta_art_version"] = META_ART_VERSION
                    st["ffmpeg_present"] = meta_info["ffmpeg_present"]
                    st["beach_frame_used"] = meta_info["beach_frame_used"]
                    st["boot_movie_from_opening"] = meta_info["boot_movie_from_opening"]
                    st["boot_movie_256x128"] = True
                    st["meta_cached"] = True
                    ckpt.save()
    else:
        eff_icon, icon_sha = _safe_control_icon_sha(control_icon)
        need_meta = (
            not _cached_meta_valid(meta_cache_dir)
            or st.get("control_icon_sha256") != icon_sha
            or st.get("meta_art_version") != META_ART_VERSION
            or st.get("ffmpeg_present") != ffmpeg_present
            or st.get("boot_movie_256x128") is not True
            or st.get("boot_movie_from_opening") != bool(has_opening_webm)
            or (has_opening_webm and st.get("beach_frame_used") is not True)
        )
        if need_meta:
            reporter.progress(stage, pct_base, 1, 4, "Generating authentic clean-room Wii U meta artwork, bootSound & bootMovie")
            meta_info = generate_cleanroom_meta_binaries(
                meta_cache_dir=meta_cache_dir,
                control_icon=eff_icon,
                opening_movie=opening_webm,
                ffmpeg_bin=ffmpeg_bin,
                romfs_dir=romfs_dir,
                texdecode_bin=texdecode_bin,
                reporter=reporter,
            )
            validate_meta_binaries(meta_cache_dir, stage=stage)
            st["control_icon_sha256"] = icon_sha
            st["meta_art_version"] = META_ART_VERSION
            st["ffmpeg_present"] = meta_info["ffmpeg_present"]
            st["beach_frame_used"] = meta_info["beach_frame_used"]
            st["boot_movie_from_opening"] = meta_info["boot_movie_from_opening"]
            st["boot_movie_256x128"] = True
            st["meta_cached"] = True
            ckpt.save()

    code_dir = out_title_dir / "code"
    content_dir = out_title_dir / "content"
    meta_dir = out_title_dir / "meta"
    code_dir.mkdir(parents=True, exist_ok=True)
    content_dir.mkdir(parents=True, exist_ok=True)
    meta_dir.mkdir(parents=True, exist_ok=True)

    # 1. Stage code/: acnh.rpx, acnh_rt.rpl, 11 game RPLs, app.xml, cos.xml
    reporter.progress(stage, 40 if runtime_only else 96, 2, 4, "Staging code/ binaries & computing cos.xml max_codesize")
    for stale in (
        code_dir / "acnh_wiiu.rpx",
        *code_dir.glob("acnh_hot_*.rpl"),
        *code_dir.glob("acnh_main_*.rpl"),
        *code_dir.glob("acnh_sdk_*.rpl"),
    ):
        _unlink_with_retry(stale)

    rpx_dst = code_dir / CANONICAL_RPX_NAME
    rt_rpl_dst = code_dir / CANONICAL_RT_RPL_NAME
    stage_file(kit.acnh_rpx, rpx_dst)
    stage_file(kit.acnh_rt_rpl, rt_rpl_dst)

    staged_bins = [rpx_dst, rt_rpl_dst]
    for rpl_fname in REQUIRED_GAME_RPLS:
        dst = code_dir / rpl_fname
        stage_file(rpls_dir / rpl_fname, dst)
        staged_bins.append(dst)

    max_codesize, _code_stats = compute_max_codesize(staged_bins)

    # Parameterize app.xml and cos.xml from clean-room XML templates
    app_xml_txt = kit.template_xml("app.xml").read_text(encoding="utf-8")
    _atomic_write_text(code_dir / "app.xml", app_xml_txt)

    cos_xml_txt = kit.template_xml("cos.xml").read_text(encoding="utf-8")
    cos_xml_txt = re.sub(
        r"(<argstr[^>]*>)[^<]*(</argstr>)",
        rf"\g<1>{CANONICAL_RPX_NAME}\g<2>",
        cos_xml_txt,
    )
    cos_xml_txt = re.sub(
        r"(<max_codesize[^>]*>)[0-9A-Fa-f]+(</max_codesize>)",
        rf"\g<1>{max_codesize:08X}\g<2>",
        cos_xml_txt,
    )
    cos_xml_txt = re.sub(
        r"(<default_stack1_size[^>]*>)[0-9A-Fa-f]+(</default_stack1_size>)",
        r"\g<1>00020000\g<2>",
        cos_xml_txt,
    )
    for k in (0, 1, 2):
        cos_xml_txt = re.sub(
            rf"(<exception_stack{k}_size[^>]*>)[0-9A-Fa-f]+(</exception_stack{k}_size>)",
            r"\g<1>00004000\g<2>",
            cos_xml_txt,
        )
    _atomic_write_text(code_dir / "cos.xml", cos_xml_txt)

    # 2. Stage content/: exefs/, romfs_*.pak, romfs_index.bin, wiiu_bars_ima.bin, shaders
    reporter.progress(stage, 70 if runtime_only else 98, 3, 4, "Staging content/ (hardlinks/CoW) & meta/")
    loose_romfs = content_dir / "romfs"
    if loose_romfs.exists() or loose_romfs.is_symlink():
        safe_rmtree(loose_romfs)

    # Resolve ExeFS source (explicit --exefs-dir > cached work_dir/exefs > already-staged out_title_dir/content/exefs)
    exefs_dst = content_dir / "exefs"
    exefs_dst.mkdir(parents=True, exist_ok=True)
    exefs_src: Path | None = None
    for cand in (exefs_dir, exefs_cache_dir, exefs_dst):
        if cand is not None and all((cand / nm).is_file() for nm in ("main", "sdk", "main.npdm")):
            exefs_src = cand
            break
    _require(
        exefs_src is not None,
        stage,
        "Missing ExeFS files (main, sdk, main.npdm); provide --exefs-dir",
    )
    assert exefs_src is not None
    if exefs_src.resolve() != exefs_dst.resolve():
        for nm in ("main", "sdk", "main.npdm"):
            stage_file(exefs_src / nm, exefs_dst / nm)

    # Stage WRFX v2 paks + index + BIMA sidecar
    for old_pak in content_dir.glob("romfs_*.pak"):
        _unlink_with_retry(old_pak)
    stage_file(romfs_pak_dir / "romfs_index.bin", content_dir / "romfs_index.bin")
    stage_file(romfs_pak_dir / "wiiu_bars_ima.bin", content_dir / "wiiu_bars_ima.bin")
    for pak_f in sorted(romfs_pak_dir.glob("romfs_*.pak")):
        stage_file(pak_f, content_dir / pak_f.name)

    # Stage Latte shaders + CB1 sidecar
    stage_file(shaders_dir / "wiiu_shaders.pak", content_dir / "wiiu_shaders.pak")
    stage_file(shaders_dir / "wiiu_shader_cb1.bin", content_dir / "wiiu_shader_cb1.bin")

    # 3. Stage meta/: meta.xml + 6 clean-room meta binaries
    meta_xml_txt = kit.template_xml("meta.xml").read_text(encoding="utf-8")
    _atomic_write_text(meta_dir / "meta.xml", meta_xml_txt)
    for name in REQUIRED_META_BINARIES:
        stage_file(meta_cache_dir / name, meta_dir / name)

    # 4. Enforce Error 157-9999 hygiene: strip .DS_Store / ._*
    for junk in list(out_title_dir.rglob(".DS_Store")) + list(out_title_dir.rglob("._*")):
        _unlink_with_retry(junk)

    # 5. Final strict verification (monotonic progress range; always verify ExeFS SHA-256!)
    summary = verify_staged_title(
        out_title_dir,
        reporter,
        check_exefs_hashes=True,
        pct_start=75 if runtime_only else 98,
        pct_end=100,
    )
    ckpt.mark_stage_done(stage, max_codesize=f"{max_codesize:08X}", out_title_dir=str(out_title_dir))
    return summary


def _validate_runtime_only_cache(
    kit: KitLayout,
    work_dir: Path,
    out_title_dir: Path,
    ckpt: CheckpointStore,
    *,
    shader_variants: Path | None = None,
    allow_empty_variants: bool = False,
) -> None:
    """Strictly verify cached build outputs & checkpoint.json before --runtime-only refresh.

    Rejects stale pre-1.5.2 caches (e.g. from Kit 1.4.1/1.5.0/1.5.1) lacking the current kit's
    shader_variants.txt build, OpeningMovie transcode, or Cafe OS-compliant 256x128 High@L2.0
    bootMovie.h264 (<= 80 KiB, 0 AUD, single-GOP, 4-byte VCL start codes).
    """
    reasons: list[str] = []
    stages = ckpt.data.get("stages", {}) if isinstance(ckpt.data, dict) else {}

    if not ckpt.path.is_file():
        reasons.append(f"missing {ckpt.path}")

    # 1. Cached shaders must be valid AND built with the current kit's data/shader_variants.txt
    if not _shaders_valid(work_dir / "shaders"):
        reasons.append(f"missing or invalid cached shaders in {work_dir / 'shaders'}")

    variants_path = shader_variants if shader_variants is not None else (kit.data_dir / "shader_variants.txt")
    if variants_path.is_file() and variants_path.stat().st_size > 0:
        expected_variants_sha = sha256_file(variants_path)
        sh_st = stages.get("build_shaders", {}) if isinstance(stages, dict) else {}
        cached_variants_sha = sh_st.get("variants_sha256") if isinstance(sh_st, dict) else None
        if cached_variants_sha != expected_variants_sha:
            reasons.append(
                "cached shaders are stale "
                f"(build_shaders.variants_sha256={str(cached_variants_sha or 'missing')[:12]} "
                f"!= current kit {expected_variants_sha[:12]})"
            )
    elif not allow_empty_variants:
        reasons.append(f"current kit is missing required shader variants manifest ({variants_path})")

    # 2. Cached RomFS must be valid AND include the transcoded OpeningMovie
    if not _romfs_pak_valid(work_dir / "romfs_pak"):
        reasons.append(f"missing or invalid cached romfs_pak in {work_dir / 'romfs_pak'}")

    romfs_st = stages.get("convert_romfs", {}) if isinstance(stages, dict) else {}
    if not isinstance(romfs_st, dict) or romfs_st.get("movie_transcoded") is not True:
        reasons.append(
            "cached RomFS lacks transcoded OpeningMovie "
            f"(convert_romfs.movie_transcoded={romfs_st.get('movie_transcoded') if isinstance(romfs_st, dict) else None!r})"
        )

    # 3. Cached meta/ must be verified Cafe OS-compliant 256x128 High@L2.0 bootMovie.h264 (<= 80 KiB, META_ART_VERSION)
    title_st = stages.get("stage_title", {}) if isinstance(stages, dict) else {}
    if not isinstance(title_st, dict) or title_st.get("meta_art_version") != META_ART_VERSION:
        reasons.append(
            f"cached meta art is stale (stage_title.meta_art_version="
            f"{title_st.get('meta_art_version') if isinstance(title_st, dict) else None!r} != {META_ART_VERSION})"
        )
    if not isinstance(title_st, dict) or title_st.get("boot_movie_256x128") is not True:
        reasons.append(
            "cached meta bootMovie.h264 is not verified 256x128 Level 2.0 "
            f"(stage_title.boot_movie_256x128={title_st.get('boot_movie_256x128') if isinstance(title_st, dict) else None!r})"
        )

    work_bm = work_dir / "meta" / "bootMovie.h264"
    out_bm = out_title_dir / "meta" / "bootMovie.h264"
    bm_check = work_bm if work_bm.is_file() else (out_bm if out_bm.is_file() else None)
    if bm_check is not None:
        try:
            _validate_boot_movie_h264_bytes(bm_check.read_bytes(), stage="runtime_only", label=str(bm_check))
        except PipelineError as exc:
            reasons.append(str(exc))

    if reasons:
        raise PipelineError(
            "runtime_only",
            "Refusing --runtime-only refresh against a stale or incomplete build cache: "
            + "; ".join(reasons)
            + ". Run a full rebuild (without --runtime-only) to apply the Kit 1.5.2 "
            "shaders, OpeningMovie transcode, and Cafe OS-compliant 256x128 High@L2.0 bootMovie.h264 fixes.",
        )


# ---------------------------------------------------------------------------
# CLI Entry Point
# ---------------------------------------------------------------------------
def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="acnh_build_pipeline.py",
        description=(
            "Clean-room, cross-platform, checkpoint/resume-capable build pipeline orchestrator "
            "for Animal Crossing: New Horizons Wii U."
        ),
    )
    ap.add_argument(
        "--kit-dir",
        type=Path,
        default=None,
        help="Root of clean-room kit (tools/, runtime_pack/, data/, bin/, optional devkitpro/)",
    )
    ap.add_argument(
        "--runtime-dir",
        type=Path,
        default=None,
        help="Optional override for runtime_pack/ (swaps acnh.rpx + acnh_rt.rpl + templates for fast updates)",
    )
    ap.add_argument(
        "--exefs-dir",
        type=Path,
        default=None,
        help="Directory containing decrypted Switch v1.0.0 ExeFS (main, sdk, main.npdm)",
    )
    ap.add_argument(
        "--romfs-dir",
        type=Path,
        default=None,
        help="Directory containing decrypted Switch v1.0.0 RomFS tree",
    )
    ap.add_argument(
        "--control-icon",
        type=Path,
        default=None,
        help="Optional Switch Control NCA icon_*.dat JPEG for clean-room Wii U icon/banner generation",
    )
    ap.add_argument(
        "--shader-variants",
        type=Path,
        default=None,
        help=(
            "Override path to clean-room shader_variants.txt hash/state manifest; "
            "defaults to required <kit-dir>/data/shader_variants.txt"
        ),
    )
    ap.add_argument(
        "--allow-empty-variants",
        action="store_true",
        help=(
            "Explicitly permit falling back to an empty shader_variants manifest if "
            "<kit-dir>/data/shader_variants.txt is missing (dev/partial builds only)"
        ),
    )
    ap.add_argument(
        "--work-dir",
        type=Path,
        default=None,
        help="ASCII-safe persistent build cache (checkpoints, cached rpls/, shaders/, romfs_pak/, meta/)",
    )
    ap.add_argument(
        "--out-title-dir",
        type=Path,
        required=True,
        help="Output Wii U title directory (code/, content/, meta/) ready for Cemu or WUP packer",
    )
    ap.add_argument(
        "--jobs",
        type=int,
        default=None,
        help=(
            "Parallel worker count (default: RAM-safe adaptive concurrency = "
            "min(cpu_count, max(2, int(total_ram_gb // 2))))"
        ),
    )
    ap.add_argument(
        "--runtime-only",
        action="store_true",
        help="Fast (<5s) runtime refresh using verified cached work-dir rpls/, shaders/, romfs_pak/ & meta/",
    )
    ap.add_argument(
        "--json-progress",
        action="store_true",
        help="Emit newline-delimited JSON progress objects flushed immediately to stdout",
    )
    ap.add_argument(
        "--verify-only",
        action="store_true",
        help="Only validate an already staged --out-title-dir",
    )
    return ap


def main(argv: list[str] | None = None) -> int:
    for _stream in (sys.stdout, sys.stderr):
        if _stream is not None and hasattr(_stream, "reconfigure"):
            try:
                _stream.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
            except Exception:
                pass

    ap = build_arg_parser()
    args = ap.parse_args(argv)

    t0 = time.monotonic()
    log_dir = (args.work_dir.resolve() / "logs") if args.work_dir is not None else None
    reporter = ProgressReporter(json_mode=args.json_progress, log_dir=log_dir)

    try:
        # Mode 1: --verify-only
        if args.verify_only:
            summary = verify_staged_title(args.out_title_dir, reporter, check_exefs_hashes=True)
            summary["elapsed_sec"] = round(time.monotonic() - t0, 2)
            reporter.complete(args.out_title_dir.resolve(), summary)
            return 0

        # Validate required arguments for build / runtime-only modes
        if args.kit_dir is None:
            raise PipelineError("init", "--kit-dir is required unless --verify-only is specified")
        if args.work_dir is None:
            raise PipelineError("init", "--work-dir is required unless --verify-only is specified")

        work_dir = args.work_dir.resolve()
        work_dir.mkdir(parents=True, exist_ok=True)
        work_dir = _resolve_win_short_path(work_dir)
        kit_dir = _resolve_win_short_path(args.kit_dir.resolve())
        runtime_dir = _resolve_win_short_path(args.runtime_dir.resolve()) if args.runtime_dir else None
        out_title_dir = args.out_title_dir.resolve()
        if sys.platform == "win32":
            if out_title_dir.exists():
                out_title_dir = _resolve_win_short_path(out_title_dir)
            for lbl, p in (("--work-dir", work_dir), ("--kit-dir", kit_dir), ("--out-title-dir", out_title_dir)):
                ps = str(p)
                if len(ps) > 180:
                    reporter.warn(
                        "init",
                        f"{lbl} path is {len(ps)} chars on Windows (may exceed MAX_PATH in child tools): {ps}",
                    )
                if not ps.isascii():
                    reporter.warn(
                        "init",
                        f"{lbl} contains non-ASCII characters on Windows (8.3 short path unavailable): {ps}",
                    )
        elif not str(work_dir).isascii():
            reporter.warn("init", f"--work-dir contains non-ASCII characters: {work_dir}")
        if "," in str(work_dir):
            raise PipelineError("init", f"--work-dir path must not contain commas (breaks ld scripts): {work_dir}")

        kit = KitLayout(kit_dir, runtime_dir=runtime_dir)
        ckpt = CheckpointStore(work_dir / "checkpoint.json")

        # Mode 2: --runtime-only (<5s runtime refresh)
        if args.runtime_only:
            exefs_opt = _resolve_win_short_path(args.exefs_dir.resolve()) if args.exefs_dir else None
            romfs_opt = _resolve_win_short_path(args.romfs_dir.resolve()) if args.romfs_dir else None
            icon_opt = _resolve_win_short_path(args.control_icon.resolve()) if args.control_icon else None
            shader_variants_opt = _resolve_win_short_path(args.shader_variants.resolve()) if args.shader_variants else None
            _validate_runtime_only_cache(
                kit=kit,
                work_dir=work_dir,
                out_title_dir=out_title_dir,
                ckpt=ckpt,
                shader_variants=shader_variants_opt,
                allow_empty_variants=args.allow_empty_variants,
            )
            summary = stage_5_stage_title(
                kit=kit,
                exefs_dir=exefs_opt,
                romfs_dir=romfs_opt,
                control_icon=icon_opt,
                work_dir=work_dir,
                out_title_dir=out_title_dir,
                ckpt=ckpt,
                reporter=reporter,
                runtime_only=True,
            )
            summary["mode"] = "runtime-only"
            summary["elapsed_sec"] = round(time.monotonic() - t0, 2)
            reporter.complete(out_title_dir.resolve(), summary)
            return 0

        # Mode 3: Full 6-stage build pipeline with checkpoint/resume
        if args.exefs_dir is None:
            raise PipelineError("init", "--exefs-dir is required for full build")
        if args.romfs_dir is None:
            raise PipelineError("init", "--romfs-dir is required for full build")

        exefs_dir = _resolve_win_short_path(args.exefs_dir.resolve())
        romfs_dir = _resolve_win_short_path(args.romfs_dir.resolve())
        control_icon = _resolve_win_short_path(args.control_icon.resolve()) if args.control_icon else None
        shader_variants = _resolve_win_short_path(args.shader_variants.resolve()) if args.shader_variants else None
        jobs = max(1, args.jobs) if args.jobs is not None else default_adaptive_jobs()
        if sys.platform == "win32":
            jobs = min(jobs, 60)
        gcc_jobs, shader_jobs, romfs_jobs, usable_gb = compute_stage_worker_counts(jobs)

        reporter.info(
            "init",
            f"Pipeline {PIPELINE_VERSION} | jobs={jobs} (gcc={gcc_jobs}, shaders={shader_jobs}, romfs={romfs_jobs}; "
            f"RAM avail={usable_gb:.1f}/{detect_total_ram_gb():.1f} GiB, CPUs={os.cpu_count()})",
        )

        stage_0_verify_inputs(
            kit,
            exefs_dir,
            romfs_dir,
            work_dir,
            ckpt,
            reporter,
            shader_variants=shader_variants,
            allow_empty_variants=args.allow_empty_variants,
        )
        stage_1_lift_code(kit, exefs_dir, work_dir, ckpt, reporter)
        stage_2_compile_rpls(kit, work_dir, gcc_jobs, ckpt, reporter)
        stage_3_build_shaders(
            kit,
            exefs_dir,
            romfs_dir,
            work_dir,
            shader_jobs,
            ckpt,
            reporter,
            shader_variants=shader_variants,
            allow_empty_variants=args.allow_empty_variants,
        )
        stage_4_convert_romfs(kit, romfs_dir, work_dir, romfs_jobs, ckpt, reporter)
        summary = stage_5_stage_title(
            kit=kit,
            exefs_dir=exefs_dir,
            romfs_dir=romfs_dir,
            control_icon=control_icon,
            work_dir=work_dir,
            out_title_dir=out_title_dir,
            ckpt=ckpt,
            reporter=reporter,
            runtime_only=False,
        )
        summary["mode"] = "full"
        summary["jobs"] = jobs
        summary["stage_jobs"] = {"gcc": gcc_jobs, "shaders": shader_jobs, "romfs": romfs_jobs}
        summary["elapsed_sec"] = round(time.monotonic() - t0, 2)
        reporter.complete(out_title_dir.resolve(), summary)
        return 0

    except PipelineError as exc:
        reporter.error(exc.stage, str(exc))
        return 1
    except KeyboardInterrupt:
        reporter.error("interrupted", "Build interrupted by user (progress saved in checkpoint.json)")
        return 130
    except Exception as exc:
        reporter.error("unexpected", f"{type(exc).__name__}: {exc}")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
