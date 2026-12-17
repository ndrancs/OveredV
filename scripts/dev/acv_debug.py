#!/usr/bin/env python3
"""Clean-room FromSoftware Debug Menu & Telemetry Harness for OveredV (BLUS30516 v01.03).

Wraps OveredV with:
  - Direct scene booting via retail AppSceneContext::CreateScene (AppViewer,
    SortieDebugSettingScene, AcTestScene, MapViewer, MovieSelectScene, etc.)
  - Offline-only live g_DebugSetting flag injection (hard-locked off online)
  - Optional viewer:/MapList.ini & viewer:/missionlist.ini synthesis into a
    disposable /app_home/ directory (zero disc modifications!)
  - Live command-file control (flag, clear_flags, pause, step, fps60, dump)
  - JSONL telemetry recording & summary (scene, FPS, AcMoveCtrl/KickMove, CamDesc)
  - Mandatory process-group kill timer (os.killpg) and disposable save isolation
"""
from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from typing import Dict, List, Optional, Tuple

SCENES: List[Tuple[str, str, str]] = [
    ("ACVGameScene",            "title",      "Normal retail title & game flow"),
    ("AppViewer",               "viewer",     "FromSoft root dev launcher (Menu/Mission/Arena/Title)"),
    ("AcTestScene",             "actest",     "Direct AC Test combat (skips title/menus)"),
    ("SortieDebugSettingScene", "debug",      "FromSoft live DbMenu (For PG/Graphics/QA/SPU/AC)"),
    ("ParamEditScene",          "param",      "Live .dbp parameter editor"),
    ("DbMenuViewer",            "dbmenu",     "Debug menu viewer"),
    ("MapViewer",               "map",        "Direct MapViewer (Story 00 default, no briefing toggle)"),
    ("MovieSelectScene",        "movies",     "Direct .pam FMV cutscene selector (21 disc movies)"),
    ("SfxViewerMenuScene",      "sfx",        "Particle / SFX viewer"),
    ("ModelViewerMenuScene",    "models",     "3D model viewer"),
    ("DbSoundTestScene",        "sound",      "FMOD BGM / SE / voice sound test"),
    ("MenuResourceViewer",      "drb",        ".drb UI layout resource viewer"),
    ("DbBriefingViewer",        "briefing",   "Mission briefing viewer"),
    ("DbDebriefingViewer",      "debriefing", "Mission debriefing viewer"),
    ("PaintScene",              "paint",      "Direct Workshop Paint scene"),
    ("AssembleScene",           "assemble",   "Direct Workshop Assembly scene"),
    ("ShopScene",               "shop",       "Direct Shop scene"),
    ("GarageSelectScene",       "garage",     "Direct Garage Select scene"),
    ("IntroMovieScene",         "intro",      "Direct opening FMV scene"),
    ("EndingMovie1Scene",       "ending1",    "Direct ending 1 FMV scene"),
]

FLAGS: List[Tuple[str, str, str]] = [
    ("inf_en",          "0x01D12BCC", "Infinite EN"),
    ("inf_ammo",        "0x01D12BD0", "Infinite Ammo"),
    ("no_hud",          "0x01D12BD4", "Hide HUD / Photo Mode"),
    ("debug_ai",        "0x01D12BE0", "Character AI debug flag"),
    ("no_mission_fail", "0x01D12BF0", "Disable mission win/fail"),
    ("no_knockback",    "0x01D12BFC", "Player no-knockback / no-stagger"),
    ("pacifist",        "0x01D12C20", "Enemies never attack"),
    ("no_rumble",       "0x01D12C44", "Disable controller vibration"),
    ("force_slowdown",  "0x01D12DAC", "Forced frame-drop test"),
    ("slowdown_fps",    "0x01D12DB0", "Forced frame-drop target FPS (e.g. slowdown_fps=15)"),
    ("no_ingame_movie", "0x01D12E74", "Disable in-game movies (writes 0)"),
    ("no_hi_model",     "0x01D12E7C", "Disable hi-res AC models"),
    ("lod_all_on",      "0x01D12F08", "Force all AC LOD ON"),
    ("lod_all_off",     "0x01D12F0C", "Force all AC LOD OFF"),
    ("wallkick_enemy",  "0x01D12F64", "Wall-kick off enemies"),
    ("show_rating",     "0x01D1301C", "Show user rating overlay"),
]


def resolve_scene_name(raw: str) -> str:
    low = raw.strip().lower()
    for canonical, alias, _ in SCENES:
        if low == canonical.lower() or low == alias.lower():
            return canonical
    return raw.strip()


def generate_viewer_inis(usrdir: pathlib.Path, out_app_home: pathlib.Path) -> Tuple[int, int]:
    """Generate clean-room missions.ini and map.ini from mounted USRDIR/mission & model/map."""
    out_app_home.mkdir(parents=True, exist_ok=True)
    mission_dir = usrdir / "mission"
    map_dir = usrdir / "model" / "map"

    mission_lines = ["[MISSION]"]
    mission_count = 0
    if mission_dir.is_dir():
        for xml in sorted(mission_dir.glob("*.xml")):
            stem = xml.stem
            m = re.search(r"(\d{4})$", stem)
            if m:
                mid = int(m.group(1))
                mission_lines.append(f"{stem} = {mid}")
                mission_count += 1
    (out_app_home / "missions.ini").write_text("\r\n".join(mission_lines) + "\r\n", encoding="utf-8")

    map_lines = ["[MAP]"]
    map_count = 0
    if map_dir.is_dir():
        for d in sorted(map_dir.iterdir()):
            if d.is_dir() and re.match(r"^m\d+", d.name, re.IGNORECASE):
                map_lines.append(f"{d.name} = {d.name}")
                map_count += 1
    (out_app_home / "map.ini").write_text("\r\n".join(map_lines) + "\r\n", encoding="utf-8")
    return mission_count, map_count


def summarize_telemetry_jsonl(path: pathlib.Path) -> Dict[str, object]:
    """Parse a JSONL telemetry file emitted by ACV_TELEMETRY_LOG and return aggregate stats."""
    rows = []
    for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
        raw = raw.strip()
        if not raw:
            continue
        rows.append(json.loads(raw))
    if not rows:
        return {"samples": 0}
    fps_vals = [float(r["fps"]) for r in rows if float(r.get("fps", 0.0)) > 0.1]
    scenes = []
    for r in rows:
        sc = r.get("scene", "Unknown")
        if not scenes or scenes[-1] != sc:
            scenes.append(sc)
    kick_frames = max(int(r.get("move", {}).get("kick_frames", 0)) for r in rows)
    kick_max_vy = max(float(r.get("move", {}).get("kick_max_vy", 0.0)) for r in rows)
    col_max = max(float(r.get("move", {}).get("col_vclose", 0.0)) for r in rows)
    return {
        "samples": len(rows),
        "scenes": scenes,
        "fps_avg": round(sum(fps_vals) / len(fps_vals), 2) if fps_vals else 0.0,
        "fps_min": round(min(fps_vals), 2) if fps_vals else 0.0,
        "fps_max": round(max(fps_vals), 2) if fps_vals else 0.0,
        "kick_frames": kick_frames,
        "kick_max_vy": round(kick_max_vy, 3),
        "max_col_vclose": round(col_max, 2),
        "last_flags_mask": rows[-1].get("flags_mask", "0x0"),
    }


def write_live_command(cmd_file: pathlib.Path, commands: List[str]) -> None:
    """Atomically write live commands to ACV_DEV_CMD_FILE."""
    tmp = cmd_file.with_suffix(cmd_file.suffix + ".tmp")
    tmp.write_text("\n".join(commands) + "\n", encoding="utf-8")
    os.replace(tmp, cmd_file)


def capture_window_screenshot(out_png: pathlib.Path) -> bool:
    for args in (
        ["spectacle", "-b", "-n", "-a", "-o", str(out_png)],
        ["spectacle", "-b", "-n", "-f", "-o", str(out_png)],
    ):
        if shutil.which(args[0]) is None:
            continue
        try:
            subprocess.run(args, timeout=6, check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if out_png.exists() and out_png.stat().st_size > 1000:
                return True
        except Exception:
            pass
    return False


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="OveredV FromSoftware Debug Menu & Telemetry Harness")
    ap.add_argument("--list-scenes", action="store_true", help="List known retail ACV debug/test scenes")
    ap.add_argument("--list-flags", action="store_true", help="List verified live g_DebugSetting flags")
    ap.add_argument("--scene", default="", help="Initial scene name or alias (e.g. debug, viewer, actest, map, movies)")
    ap.add_argument("--flags", default="", help="Comma-separated g_DebugSetting flags (offline only)")
    ap.add_argument("--menu-debug", action="store_true", help="Enable Scr_IsMenuDebug=1 (offline only)")
    ap.add_argument("--fps", type=int, choices=[30, 60], default=None, help="Force 30 or 60 FPS cap")
    ap.add_argument("--telemetry", type=pathlib.Path, default=None, help="Write JSONL telemetry to PATH")
    ap.add_argument("--telemetry-ms", type=int, default=200, help="Telemetry sampling interval in ms (default 200)")
    ap.add_argument("--cmd-file", type=pathlib.Path, default=None, help="Live command file path (ACV_DEV_CMD_FILE)")
    ap.add_argument("--send", nargs="+", default=None, help="Write command(s) to --cmd-file and exit (e.g. --send 'flag inf_en 1')")
    ap.add_argument("--summarize", type=pathlib.Path, default=None, help="Summarize an existing JSONL telemetry log and exit")
    ap.add_argument("--viewer-ini", action="store_true", help="Generate /app_home/{map,missions}.ini and redirect viewer:/*.ini")
    ap.add_argument("--timeout", type=float, default=30.0, help="Process-group kill timeout in seconds (0=interactive)")
    ap.add_argument("--screenshot", type=pathlib.Path, default=None, help="Capture active window PNG before timeout")
    ap.add_argument("--shot-delay", type=float, default=12.0, help="Seconds after launch to capture --screenshot")
    ap.add_argument("--seed-save", type=pathlib.Path, default=None, help="Copy save folder into disposable temp savedata")
    ap.add_argument("--vfs-root", type=pathlib.Path, default=None, help="Override PS3_VFS_ROOT")
    ap.add_argument("--log", type=pathlib.Path, default=None, help="Write stdout/stderr log to PATH")
    args = ap.parse_args(argv)

    if args.list_scenes:
        print(f"{'SCENE':<26} {'ALIAS':<12} DESCRIPTION")
        for sc, alias, desc in SCENES:
            print(f"{sc:<26} {alias:<12} {desc}")
        return 0
    if args.list_flags:
        print(f"{'FLAG':<18} {'GUEST VA':<12} DESCRIPTION")
        for name, va, desc in FLAGS:
            print(f"{name:<18} {va:<12} {desc}")
        return 0
    if args.summarize is not None:
        print(json.dumps(summarize_telemetry_jsonl(args.summarize), indent=2))
        return 0
    if args.send is not None:
        if args.cmd_file is None:
            ap.error("--send requires --cmd-file")
        write_live_command(args.cmd_file, args.send)
        print(f"Sent {len(args.send)} command(s) to {args.cmd_file}")
        return 0

    repo_root = pathlib.Path(__file__).resolve().parents[2]
    run_sh = repo_root / "run.sh"
    if not run_sh.exists():
        print(f"ERROR: run.sh not found at {run_sh}", file=sys.stderr)
        return 2

    tmp_dir = pathlib.Path(tempfile.mkdtemp(prefix="overedv_debug_"))
    try:
        save_dir = tmp_dir / "savedata"
        if args.seed_save and args.seed_save.is_dir():
            shutil.copytree(args.seed_save, save_dir)
        else:
            save_dir.mkdir(parents=True)

        env = os.environ.copy()
        # Isolate BOTH savedata and gamedata root (acv_launcher.ini) in tmp_dir
        # so debug runs NEVER touch real user saves or connect to live servers.
        env["PS3_SAVEDATA_ROOT"] = str(save_dir)
        env["ACV_DEFAULT_SAVEDATA_ROOT"] = str(save_dir)
        env.setdefault("OVEREDV_DATA_DIR", str(tmp_dir))
        env["ACV_SKIP_MENU"] = "1"
        env["ACV_OSK_OVERLAY"] = "0"
        env["RSX_BORDERLESS"] = "0"
        env["RSX_WINDOW_MODE"] = "0"

        if args.vfs_root is not None:
            env["PS3_VFS_ROOT"] = str(args.vfs_root)
        if args.scene:
            env["ACV_INIT_SCENE"] = resolve_scene_name(args.scene)
        if args.flags:
            env["ACV_DEBUG_FLAGS"] = args.flags
        if args.menu_debug:
            env["ACV_MENU_DEBUG"] = "1"
        if args.fps is not None:
            fps_v = "1" if args.fps == 60 else "0"
            env["ACV_60FPS"] = fps_v
            env["ACV_SP_60FPS"] = fps_v
        if args.telemetry is not None:
            args.telemetry.parent.mkdir(parents=True, exist_ok=True)
            env["ACV_TELEMETRY_LOG"] = str(args.telemetry)
            env["ACV_TELEMETRY_MS"] = str(max(16, args.telemetry_ms))
        if args.cmd_file is not None:
            args.cmd_file.parent.mkdir(parents=True, exist_ok=True)
            env["ACV_DEV_CMD_FILE"] = str(args.cmd_file)
        if args.viewer_ini:
            env["ACV_DEV_VIEWER_INI"] = "1"
            vfs = pathlib.Path(env["PS3_VFS_ROOT"]) if env.get("PS3_VFS_ROOT") else None
            if vfs and (vfs / "PS3_GAME" / "USRDIR").is_dir():
                mc, mapc = generate_viewer_inis(vfs / "PS3_GAME" / "USRDIR", repo_root / "gamedata" / "app_home")
                print(f"[acv_debug] generated app_home/missions.ini ({mc}) & map.ini ({mapc})")

        log_fp = open(args.log, "wb") if args.log else None
        try:
            proc = subprocess.Popen(
                [str(run_sh)],
                cwd=str(repo_root),
                env=env,
                stdout=log_fp if log_fp else None,
                stderr=subprocess.STDOUT if log_fp else None,
                start_new_session=True,
            )
            pgid = proc.pid
            t0 = time.monotonic()
            shot_taken = False
            try:
                while True:
                    if proc.poll() is not None:
                        break
                    elapsed = time.monotonic() - t0
                    if args.screenshot and not shot_taken and elapsed >= args.shot_delay:
                        args.screenshot.parent.mkdir(parents=True, exist_ok=True)
                        ok = capture_window_screenshot(args.screenshot)
                        print(f"[acv_debug] screenshot -> {args.screenshot} ({'ok' if ok else 'failed'})")
                        shot_taken = True
                    if args.timeout > 0 and elapsed >= args.timeout:
                        break
                    time.sleep(0.25)
            finally:
                if proc.poll() is None:
                    try:
                        os.killpg(pgid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                    try:
                        proc.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        try:
                            os.killpg(pgid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                        proc.wait(timeout=2.0)
        finally:
            if log_fp:
                log_fp.close()

        if args.telemetry and args.telemetry.exists():
            print("[acv_debug] telemetry summary:")
            print(json.dumps(summarize_telemetry_jsonl(args.telemetry), indent=2))
        return 0
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
