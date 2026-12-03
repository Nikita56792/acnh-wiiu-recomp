#!/usr/bin/env python3
"""Isolated portable Cemu 2.6 automated test harness for acnh-wiiu.

Features:
  - Clones the decrypted Wii U title via APFS copy-on-write (`cp -cR`) into `<output>/title`
    so concurrent rebuilds never mutate a live Cemu run.
  - Supports isolated portable Cemu profile (`--cemu-data` or auto-staged inside `<output>/cemu-isolated`)
    with bounded logging (disables spammy GX2/CoreinitFile flags while keeping OSReport & crash dumps).
  - Watches Cemu `log.txt` in real time for fatal errors (`OSPanic`, `Error: signal`,
    `PPC stack trace`, `Unrecoverable error`, `SIGSEGV`) and liveness/milestone markers.
  - Captures TV + DRC (GamePad) screenshots via macOS CoreGraphics/screencapture for the owned PID.
  - Collects `sdcard/acnh_wiiu.log` + `cemu.log` + structured `result.json` into `<output>/`.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

FATAL_PATTERNS = (
    "OSPanic",
    "Error: signal",
    "PPC stack trace",
    "Unrecoverable error",
    "SIGSEGV",
    "SIGABRT",
    "Crashlog for Cemu",
    "FATAL:",
)

DEFAULT_SETTINGS_XML = """<?xml version="1.0" encoding="UTF-8"?>
<content>
    <logflag>131072</logflag>
    <advanced_ppc_logging>false</advanced_ppc_logging>
    <mlc_path></mlc_path>
    <permanent_storage>true</permanent_storage>
    <language>0</language>
    <use_discord_presence>false</use_discord_presence>
    <check_update>false</check_update>
    <receive_untested_updates>false</receive_untested_updates>
    <vk_warning>false</vk_warning>
    <gp_download>false</gp_download>
    <macos_disclaimer>true</macos_disclaimer>
    <fullscreen>false</fullscreen>
    <disable_screensaver>false</disable_screensaver>
    <play_boot_sound>false</play_boot_sound>
    <console_language>1</console_language>
    <Graphic>
        <api>1</api>
        <VSync>0</VSync>
        <GX2DrawdoneSync>true</GX2DrawdoneSync>
        <AsyncCompile>false</AsyncCompile>
        <vkAccurateBarriers>true</vkAccurateBarriers>
        <Overlay>
            <Position>1</Position>
            <TextColor>4294967295</TextColor>
            <TextScale>100</TextScale>
            <FPS>true</FPS>
            <DrawCalls>true</DrawCalls>
            <CPUUsage>true</CPUUsage>
            <RAMUsage>true</RAMUsage>
            <VRAMUsage>true</VRAMUsage>
        </Overlay>
    </Graphic>
    <Audio>
        <TVVolume>0</TVVolume>
        <PadVolume>0</PadVolume>
    </Audio>
    <open_pad>true</open_pad>
</content>
"""


def _is_cemu_running_for_binary(binary: Path) -> bool:
    proc = subprocess.run(["ps", "-axo", "pid=,command="], capture_output=True, text=True, check=True)
    b_str = str(binary.resolve())
    for line in proc.stdout.splitlines():
        parts = line.strip().split(None, 1)
        if len(parts) == 2 and (parts[1] == b_str or parts[1].startswith(b_str + " ")):
            return True
    return False


@contextmanager
def quiet_cemu_logging(settings_path: Path):
    if not settings_path.is_file():
        yield
        return
    original = settings_path.read_text(encoding="utf-8", errors="replace")
    m = re.search(r"(<logflag>)(\d+)(</logflag>)", original)
    if not m:
        yield
        return
    old = int(m.group(2))
    # Clear verbose CoreinitFile (0), GX2 (1), TextureReadback (29) flags
    quiet = old & ~((1 << 0) | (1 << 1) | (1 << 29))
    settings_path.write_text(original[: m.start(2)] + str(quiet) + original[m.end(2) :], encoding="utf-8")
    try:
        yield
    finally:
        cur = settings_path.read_text(encoding="utf-8", errors="replace")
        m2 = re.search(r"(<logflag>)(\d+)(</logflag>)", cur)
        if m2 and int(m2.group(2)) == quiet:
            settings_path.write_text(cur[: m2.start(2)] + str(old) + cur[m2.end(2) :], encoding="utf-8")


def prepare_isolated_cemu(src_app: Path, out_dir: Path) -> tuple[Path, Path]:
    """Create a portable Cemu copy via APFS CoW so tests never touch user Cemu state or parallel sessions."""
    iso_root = out_dir / "cemu-isolated"
    iso_app = iso_root / "Cemu.app"
    portable = iso_root / "portable"
    iso_root.mkdir(parents=True, exist_ok=True)
    if not iso_app.exists():
        subprocess.run(["cp", "-cR", str(src_app), str(iso_app)], check=True)
    portable.mkdir(parents=True, exist_ok=True)
    (portable / "sdcard").mkdir(parents=True, exist_ok=True)
    settings = portable / "settings.xml"
    if not settings.exists():
        settings.write_text(DEFAULT_SETTINGS_XML, encoding="utf-8")
    return iso_app / "Contents/MacOS/Cemu", portable


def capture_cemu_windows(pid: int, out_dir: Path, prefix: str = "") -> list[str]:
    """Capture TV and DRC (GamePad) windows owned by `pid` using Swift CoreGraphics + screencapture."""
    captured: list[str] = []
    swift_src = (
        "import CoreGraphics; import Foundation; "
        "let targetPid = Int(ProcessInfo.processInfo.environment[\"TARGET_PID\"] ?? \"-1\") ?? -1; "
        "var found: [(Int, Int, String)] = []; "
        "for w in (CGWindowListCopyWindowInfo(.optionOnScreenOnly, kCGNullWindowID) as? [[String: Any]] ?? []) { "
        "if (w[\"kCGWindowOwnerPID\"] as? Int) == targetPid, (w[\"kCGWindowLayer\"] as? Int) == 0, "
        "let id = w[\"kCGWindowNumber\"] as? Int, let b = w[\"kCGWindowBounds\"] as? [String: Any], "
        "let width = b[\"Width\"] as? Int, let height = b[\"Height\"] as? Int, width >= 200, height >= 150 { "
        "let name = (w[\"kCGWindowName\"] as? String) ?? \"\"; found.append((width * height, id, name)) } }; "
        "found.sort { $0.0 > $1.0 }; "
        "for item in found { print(\"\\(item.1)\\t\\(item.2)\") }"
    )
    wins: list[tuple[int, str]] = []
    try:
        env = dict(**__import__("os").environ, TARGET_PID=str(pid))
        proc = subprocess.run(["swift", "-e", swift_src], capture_output=True, text=True, timeout=15, env=env)
        if proc.returncode == 0:
            for line in proc.stdout.splitlines():
                parts = line.split("\t", 1)
                if parts and parts[0].isdigit():
                    wins.append((int(parts[0]), parts[1] if len(parts) > 1 else ""))
    except Exception:
        pass
    if not wins:
        return captured

    tv_done = False
    drc_done = False
    for wid, title in wins:
        title_low = title.lower()
        if "gamepad" in title_low or "drc" in title_low or "pad" in title_low:
            fname = f"{prefix}drc.png" if not drc_done else f"{prefix}win_{wid}.png"
            drc_done = True
        elif not tv_done:
            fname = f"{prefix}tv.png"
            tv_done = True
        elif not drc_done:
            fname = f"{prefix}drc.png"
            drc_done = True
        else:
            fname = f"{prefix}win_{wid}.png"
        dst = out_dir / fname
        rc = subprocess.run(["screencapture", "-x", "-l", str(wid), str(dst)], capture_output=True).returncode
        if rc == 0 and dst.is_file() and dst.stat().st_size > 0:
            captured.append(str(dst))
    return captured


def clone_title_snapshot(rpx: Path, out_dir: Path) -> Path:
    """Clone title root (parent of code/) via APFS CoW and ensure cos.xml argstr matches rpx.name."""
    title_src = rpx.resolve().parent.parent
    snapshot = out_dir / "title"
    if snapshot.exists():
        raise RuntimeError(f"Snapshot directory already exists: {snapshot} (choose a fresh --output)")
    subprocess.run(["cp", "-cR", str(title_src), str(snapshot)], check=True)
    cloned_rpx = snapshot / "code" / rpx.name
    cos_path = snapshot / "code/cos.xml"
    if cos_path.is_file():
        tree = ET.parse(cos_path)
        argstr = tree.getroot().find("argstr")
        if argstr is not None and argstr.text != rpx.name:
            argstr.text = rpx.name
            tree.write(cos_path, encoding="utf-8", xml_declaration=True)
    return cloned_rpx


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--rpx", type=Path, default=None, help="Path to title/code/acnh_wiiu.rpx")
    ap.add_argument("--output", type=Path, required=True, help="Output directory for logs, screenshots, and snapshot")
    default_cemu = Path("/Applications/Cemu.app")
    ap.add_argument("--cemu-app", type=Path, default=default_cemu, help="Path to Cemu.app bundle")
    ap.add_argument("--cemu-data", type=Path, default=None, help="Existing portable/ dir beside Cemu.app (omit to auto-isolate)")
    ap.add_argument("--cemu-root", type=Path, default=None, help="Persistent isolated Cemu root (reuses Cemu.app + portable shaderCache across runs)")
    ap.add_argument("--timeout", type=float, default=60.0, help="Max run duration in seconds")
    ap.add_argument("--hold-after-marker", type=float, default=8.0, help="Seconds to stay alive after --marker is seen")
    ap.add_argument("--shot-at", default="", help="Comma-separated seconds after marker to capture intermediate TV+DRC screenshots")
    ap.add_argument("--marker", default="[ACNH]", help="Log marker indicating successful boot/frame progress")
    ap.add_argument("--require-log", action="append", default=[],
                    help="Additional gameplay milestone that must appear in the log (repeatable; rendering alone is insufficient)")
    ap.add_argument("--seed-save", type=Path, default=None, help="Directory to seed into <output>/mlc/usr/save/00050000/21ac0001/user/common/acnh/save_3")
    ap.add_argument("--no-snapshot", action="store_true", help="Run directly against --rpx instead of APFS CoW clone")
    ap.add_argument("--gdb", action="store_true", help="Enable Cemu GDB stub (--enable-gdbstub)")
    ap.add_argument("--dry-run", action="store_true", help="Validate Cemu binary, XML parsing, and harness config without launching")
    args = ap.parse_args()

    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    if args.dry_run:
        cemu_bin = args.cemu_app / "Contents/MacOS/Cemu"
        info = {
            "dry_run": True,
            "cemu_app": str(args.cemu_app),
            "cemu_binary_exists": cemu_bin.is_file(),
            "fatal_patterns": list(FATAL_PATTERNS),
            "marker": args.marker,
            "output": str(out_dir),
        }
        (out_dir / "dry_run.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
        print(f"[cemu-test] DRY-RUN PASS: cemu_binary_exists={info['cemu_binary_exists']} ({cemu_bin})")
        return

    if args.rpx is None or not args.rpx.is_file():
        sys.exit(f"Missing --rpx file: {args.rpx}")

    if args.cemu_data is not None:
        cemu_bin = args.cemu_app / "Contents/MacOS/Cemu"
        portable_dir = args.cemu_data.resolve()
    elif args.cemu_root is not None:
        cemu_bin, portable_dir = prepare_isolated_cemu(args.cemu_app.resolve(), args.cemu_root.resolve())
    else:
        cemu_bin, portable_dir = prepare_isolated_cemu(args.cemu_app.resolve(), out_dir)

    if not cemu_bin.is_file():
        sys.exit(f"Cemu binary not found: {cemu_bin}")
    if _is_cemu_running_for_binary(cemu_bin):
        sys.exit(f"Isolated Cemu binary already running: {cemu_bin}")

    launch_rpx = args.rpx.resolve() if args.no_snapshot else clone_title_snapshot(args.rpx, out_dir)
    mlc_dir = out_dir / "mlc"
    mlc_dir.mkdir(parents=True, exist_ok=True)
    save_common = mlc_dir / "usr/save/00050000/21ac0001/user/common"
    save_common.mkdir(parents=True, exist_ok=True)
    if args.seed_save is not None:
        seed_src = args.seed_save.resolve()
        if not seed_src.is_dir():
            sys.exit(f"Missing --seed-save dir: {seed_src}")
        dst_save = save_common / "acnh/save_3"
        dst_save.parent.mkdir(parents=True, exist_ok=True)
        if dst_save.exists():
            shutil.rmtree(dst_save)
        shutil.copytree(seed_src, dst_save)
        print(f"[cemu-test] Seeded save_3 from {seed_src} -> {dst_save}", flush=True)
    log_path = portable_dir / "log.txt"
    sd_log_src = portable_dir / "sdcard/acnh_wiiu.log"
    if sd_log_src.exists():
        sd_log_src.unlink()

    prev_mtime = log_path.stat().st_mtime_ns if log_path.exists() else None
    prev_hdr = log_path.open("rb").readline() if log_path.exists() else None

    result = {
        "rpx": str(launch_rpx),
        "cemu": str(cemu_bin),
        "marker": args.marker,
        "marker_seen": False,
        "required_log_markers": {marker: False for marker in args.require_log},
        "fatal_error": None,
        "screenshots": [],
        "sd_log": None,
        "passed": False,
    }

    with quiet_cemu_logging(portable_dir / "settings.xml"):
        cmd = [str(cemu_bin), "-NSAppSleepDisabled", "YES", "-g", str(launch_rpx), "-m", str(mlc_dir)]
        if args.gdb:
            cmd.append("--enable-gdbstub")
        with (out_dir / "stdout.log").open("w", encoding="utf-8") as stdout_f:
            proc = subprocess.Popen(cmd, stdout=stdout_f, stderr=subprocess.STDOUT)
        print(f"[cemu-test] Launched isolated Cemu PID {proc.pid} -> {launch_rpx.name}", flush=True)

        offset = 0
        active_hdr = None
        buf = ""
        marker_at = None
        shot_schedule = [float(x) for x in args.shot_at.split(",") if x.strip()] if args.shot_at else []
        shot_done: set[int] = set()
        t_start = time.monotonic()
        deadline = t_start + args.timeout

        try:
            while time.monotonic() < deadline:
                if log_path.exists() and log_path.stat().st_mtime_ns != prev_mtime:
                    with log_path.open("rb") as f:
                        hdr = f.readline()
                        if hdr == prev_hdr:
                            time.sleep(0.2)
                            continue
                        if hdr != active_hdr or log_path.stat().st_size < offset:
                            active_hdr = hdr
                            offset = 0
                            buf = ""
                            marker_at = None
                        f.seek(offset)
                        chunk = f.read()
                        offset = f.tell()
                    new_txt = chunk.decode("utf-8", errors="replace")
                    buf = (buf + new_txt)[-524288:]

                    for marker in result["required_log_markers"]:
                        if marker in buf:
                            result["required_log_markers"][marker] = True

                    for pat in FATAL_PATTERNS:
                        if pat in buf:
                            result["fatal_error"] = pat
                            break
                    if result["fatal_error"]:
                        print(f"[cemu-test] FATAL detected in Cemu log: {result['fatal_error']}", flush=True)
                        time.sleep(1.5)
                        break

                    if args.marker and args.marker in buf and marker_at is None:
                        marker_at = time.monotonic()
                        result["marker_seen"] = True
                        print(f"[cemu-test] Marker '{args.marker}' reached at +{marker_at - t_start:.1f}s", flush=True)

                    if marker_at is not None:
                        since_m = time.monotonic() - marker_at
                        for idx, sec in enumerate(shot_schedule):
                            if idx not in shot_done and since_m >= sec:
                                shot_done.add(idx)
                                shots = capture_cemu_windows(proc.pid, out_dir, prefix=f"t{int(sec)}s_")
                                result["screenshots"].extend(shots)
                                print(f"[cemu-test] Captured +{since_m:.1f}s shots: {len(shots)}", flush=True)
                        if since_m >= args.hold_after_marker:
                            result["screenshots"].extend(capture_cemu_windows(proc.pid, out_dir, prefix="final_"))
                            result["passed"] = (proc.poll() is None and result["fatal_error"] is None
                                                and all(result["required_log_markers"].values()))
                            break

                if proc.poll() is not None:
                    break
                time.sleep(0.2)

            if not result["screenshots"] and not result["fatal_error"] and proc.poll() is None:
                result["screenshots"] = capture_cemu_windows(proc.pid, out_dir)
        finally:
            if log_path.exists():
                shutil.copy2(log_path, out_dir / "cemu.log")
            if sd_log_src.exists():
                dst_sd = out_dir / "acnh_wiiu.log"
                shutil.copy2(sd_log_src, dst_sd)
                result["sd_log"] = str(dst_sd)
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=3)

    result["elapsed_sec"] = round(time.monotonic() - t_start, 2)
    result["exit_code"] = proc.returncode
    result["missing_log_markers"] = [marker for marker, seen in result["required_log_markers"].items() if not seen]
    (out_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(
        f"[cemu-test] {'PASS' if result['passed'] else 'FAIL'} "
        f"(marker_seen={result['marker_seen']}, fatal={result['fatal_error']}, "
        f"screenshots={len(result['screenshots'])}, sd_log={bool(result['sd_log'])})",
        flush=True,
    )
    if result["missing_log_markers"]:
        print(f"[cemu-test] Missing gameplay milestones: {result['missing_log_markers']}", flush=True)
    if not result["passed"]:
        sys.exit(1)


if __name__ == "__main__":
    main()
