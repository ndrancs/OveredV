#!/usr/bin/env python3
"""Armored Core V (BLUS30516) GPROG.DAT save editor & profile helper.

Zero-dependency stdlib CLI for inspecting, validating, editing, and safely
cloning isolated save profiles for ACV recomp testing and multiplayer prep
(skip singleplayer grinding by unlocking Shop/Team Level, Au, parts, missions,
emblems, and workshop items on an isolated profile).

All offsets are verified against EBOOT.elf (BLUS30516 v01.03) and live
cellSaveDataAutoLoad2 / cellSaveDataAutoSave2 round-trips:
  - File size:  0x38510 (230,672 bytes), big-endian, no inner checksum
  - 0x01710:    Mission records (160 x 0x28 B; u16 mission_id, u8 rank, +0x0F/+0x10 clear flags)
  - 0x03410:    Emblem pieces table (u32 count <= 2048, count x (u16 id, u8 state, u8 pad))
  - 0x05414:    Workshop customization tables (u32 c1 <= 32 @ 0x541C, u32 c2 <= 2048 @ 0x549C)
  - 0x07500:    WORG tuned weapons container ("WORG", ver 0x9000, u32 count <= 999, stride 0x58)
  - 0x1D04C:    Pilot greeting (UTF-16BE, max 31 BMP chars + NUL)
  - 0x1D170:    Equipped AC part IDs (12 x u16)
  - 0x27728:    Pilot name (UTF-16BE, 64 B, max 31 BMP chars + NUL)
  - 0x27768:    Money / Cash in Au (u32)
  - 0x27770:    Playtime in seconds (IEEE-754 f32)
  - 0x27778:    Garage owned parts inventory (u32 count <= 1500, entries @ 0x27780 stride 0x10:
                u8 category, u8 flags [0x80=seen, 0x40=owned], u16 part_id, u32 0, u64 uid;
                u32 max_capacity @ 0x2D54C, default 800)
  - 0x38398:    Offline Team EXP & Level block (total_exp @ +0x00, cur_exp @ +0x0C,
                team_lv @ +0x14, lv_floor_exp @ +0x1C, next_lv_exp @ +0x24;
                Team Level 50 unlocks all 338 parts in offlineshoplineup.bin)
  - 0x38508:    Packed local save timestamp (2 x u32: date + time)
"""

from __future__ import annotations

import argparse
import datetime
import errno
import json
import math
import os
import pathlib
import re
import shutil
import struct
import sys
import tempfile
import zlib
from typing import Dict, List, Optional, Sequence, Tuple

GPROG_SIZE = 0x38510  # 230,672 bytes

# Mission table (0x01710..0x03010)
MISSION_OFF = 0x01710
MISSION_STRIDE = 0x28
MISSION_SLOTS = 160
MISSION_EMPTY_ID = 0xFFFF
MISSION_RANK_UNCLEARED = 0xFF
MISSION_RANK_CLEARED_NORANK = 0x06

# Emblem pieces table (0x03410..0x05414)
EMBLEM_COUNT_OFF = 0x03410
EMBLEM_ENTRIES_OFF = 0x03414
EMBLEM_MAX_ENTRIES = 2048

# Workshop themes & props tables (0x05414..0x074A0)
WORKSHOP_C1_OFF = 0x05414
WORKSHOP_C2_OFF = 0x05418
WORKSHOP_T1_OFF = 0x0541C
WORKSHOP_T1_MAX = 32
WORKSHOP_T2_OFF = 0x0549C
WORKSHOP_T2_MAX = 2048

# WORG tuned weapons container (0x07500..0x1CCD0)
WORG_OFF = 0x07500
WORG_MAGIC = b"WORG"
WORG_VERSION = 0x00009000
WORG_COUNT_OFF = 0x07508
WORG_ENTRIES_OFF = 0x07510
WORG_STRIDE = 0x58
WORG_MAX_ENTRIES = 999

# Pilot greeting, equipped AC, pilot name, money, playtime
GREETING_OFF = 0x1D04C
GREETING_BYTES = 64  # max 31 UTF-16BE BMP chars + NUL
EQUIPPED_AC_OFF = 0x1D170
PILOT_NAME_OFF = 0x27728
PILOT_NAME_BYTES = 64  # max 31 UTF-16BE BMP chars + NUL
MONEY_OFF = 0x27768
MONEY_MAX = 999_999_999
PLAYTIME_OFF = 0x27770

# Garage owned parts inventory (0x27778..0x2D550)
GARAGE_COUNT_OFF = 0x27778
GARAGE_ENTRIES_OFF = 0x27780
GARAGE_STRIDE = 0x10
GARAGE_MAX_ARRAY = 1500  # 0x5DC0 / 0x10
GARAGE_CAPACITY_OFF = 0x2D54C
GARAGE_FLAG_SEEN = 0x80
GARAGE_FLAG_OWNED = 0x40
GARAGE_FLAG_OWNED_SEEN = GARAGE_FLAG_SEEN | GARAGE_FLAG_OWNED

# Offline Team Level & EXP block (0x38398..0x383C0)
TEAM_TOTAL_EXP_OFF = 0x38398
TEAM_CUR_EXP_OFF = 0x383A4
TEAM_LEVEL_OFF = 0x383AC
TEAM_FLOOR_EXP_OFF = 0x383B4
TEAM_NEXT_EXP_OFF = 0x383BC
TEAM_LEVEL_MIN = 1
TEAM_LEVEL_MAX = 999
TEAM_LEVEL_STANDALONE_MAX = 121  # Closed-form formula matches offlineexp2teamlv.bin 0..121 exactly
TEAM_LEVEL_ALL_SHOP = 50

# Save timestamp (0x38508..0x38510)
TIMESTAMP_OFF = 0x38508

# GPROG.DAT[0x27780] part category names (verified from EBOOT.elf @ 0x01D134A0)
CATEGORY_NAMES: Dict[int, str] = {
    0: "Head",
    1: "Core",
    2: "Arms",
    3: "Legs",
    4: "FCS",
    5: "Generator",
    6: "Booster",
    9: "Recon Unit",
    10: "Arm Unit",
    12: "Overed Weapon",
    14: "Shoulder Unit",
}

# Mapping from offlineshoplineup.bin / acvparts.bin category indices to
# GPROG.DAT[0x27780] category codes (inverse of func_00442C6C table @ 0x01D134A0)
SHOP_TO_GPROG_CATEGORY: Dict[int, int] = {
    0: 0,
    1: 1,
    2: 2,
    3: 3,
    4: 4,
    5: 5,
    6: 6,
    10: 10,
    11: 12,
    12: 14,
    13: 9,
}

RESERVED_PROFILE_NAMES = frozenset({
    "default", "con", "prn", "aux", "nul",
    *(f"com{i}" for i in range(1, 10)),
    *(f"lpt{i}" for i in range(1, 10)),
})

PROFILE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,31}$")

# Per-category record strides in acvparts.bin (header 0x34 + sum(counts[i] * strides[i]) == file size)
ACVPARTS_HEADER_SIZE = 0x34
ACVPARTS_STRIDES: Tuple[int, ...] = (
    0x144,  # 0: Head
    0x144,  # 1: Core
    0x148,  # 2: Arms
    0x174,  # 3: Legs
    0x148,  # 4: FCS
    0x144,  # 5: Generator
    0x150,  # 6: Booster
    0,      # 7: unused
    0,      # 8: unused
    0,      # 9: unused
    0x1A0,  # 10: Arm Unit
    0x1AC,  # 11: Overed Weapon
    0x1C4,  # 12: Shoulder Unit
    0x134,  # 13: Recon Unit
)
# Non-playable / event / tutorial mission IDs excluded from --unlock-all-missions
EXCLUDED_ORDER_MISSION_IDS = frozenset({4006, 4023, 4048})


def load_overed_weapons(param_dir: pathlib.Path) -> List[Tuple[int, int]]:
    """Load playable player Overed Weapons (gprog_cat=12, pid % 10 == 0, pid < 9000) from acvparts.bin."""
    p = param_dir / "acvparts.bin"
    if not p.is_file():
        raise SaveError(f"Missing acvparts.bin in {param_dir}")
    data = p.read_bytes()
    if len(data) < ACVPARTS_HEADER_SIZE:
        raise SaveError(f"acvparts.bin too small: {p}")
    counts = struct.unpack_from(">14H", data, 4)
    expected_size = ACVPARTS_HEADER_SIZE + sum(c * s for c, s in zip(counts, ACVPARTS_STRIDES))
    if expected_size != len(data):
        raise SaveError(
            f"Unexpected acvparts.bin layout ({len(data)} B != expected {expected_size} B): {p}"
        )
    off = ACVPARTS_HEADER_SIZE + sum(counts[c] * ACVPARTS_STRIDES[c] for c in range(11))
    stride = ACVPARTS_STRIDES[11]
    gprog_cat = SHOP_TO_GPROG_CATEGORY[11]
    out: List[Tuple[int, int]] = []
    seen = set()
    for i in range(counts[11]):
        pid = struct.unpack_from(">H", data, off + i * stride)[0]
        if pid != 0 and pid < 9000 and (pid % 10) == 0 and pid not in seen:
            seen.add(pid)
            out.append((gprog_cat, pid))
    out.sort()
    return out


class SaveError(ValueError):
    """Raised when a GPROG.DAT file, edit parameter, or profile path is invalid."""


def validate_profile_name(name: str) -> None:
    """Enforce the exact profile naming rules used by port/acv_config.cpp."""
    if not name or len(name) > 32:
        raise SaveError("Profile name must be 1-32 characters")
    if not PROFILE_NAME_RE.match(name):
        raise SaveError(
            "Profile name must start with a letter or digit and use only "
            "ASCII letters, digits, '_' or '-'"
        )
    if name.lower() in RESERVED_PROFILE_NAMES:
        raise SaveError(f"Reserved profile name: {name!r}")


def _encode_utf16be_fixed(text: str, byte_len: int, field_name: str, allow_empty: bool) -> bytes:
    if "\x00" in text:
        raise SaveError(f"{field_name} cannot contain NUL characters")
    if not allow_empty and not text:
        raise SaveError(f"{field_name} cannot be empty")
    for ch in text:
        cp = ord(ch)
        if cp > 0xFFFF or (0xD800 <= cp <= 0xDFFF):
            raise SaveError(
                f"{field_name} contains unsupported UTF-16 code point U+{cp:04X} "
                "(only non-surrogate BMP characters are supported)"
            )
    max_chars = (byte_len // 2) - 1
    if len(text) > max_chars:
        raise SaveError(f"{field_name} too long ({len(text)} > {max_chars} chars)")
    try:
        encoded = text.encode("utf-16-be")
    except UnicodeEncodeError as exc:
        raise SaveError(f"{field_name} failed UTF-16BE encoding: {exc}") from exc
    return encoded + b"\x00" * (byte_len - len(encoded))


def _decode_utf16be_fixed(buf: bytes, off: int, byte_len: int) -> str:
    raw = buf[off : off + byte_len]
    # Find first 2-byte NUL terminator aligned to 2 bytes
    end = byte_len
    for i in range(0, byte_len, 2):
        if raw[i] == 0 and raw[i + 1] == 0:
            end = i
            break
    return raw[:end].decode("utf-16-be", errors="replace")


def decode_timestamp(buf: bytes) -> Dict[str, int]:
    d0, d1 = struct.unpack_from(">II", buf, TIMESTAMP_OFF)
    return {
        "year": (d0 >> 18) & 0x3FFF,
        "month": (d0 >> 14) & 0xF,
        "day": (d0 >> 9) & 0x1F,
        "hour": (d1 >> 27) & 0x1F,
        "minute": (d1 >> 21) & 0x3F,
        "second": (d1 >> 15) & 0x3F,
        "ms": (d1 >> 5) & 0x3FF,
        "raw0": d0,
        "raw1": d1,
    }


def encode_timestamp(dt: Optional[datetime.datetime] = None) -> bytes:
    if dt is None:
        dt = datetime.datetime.now()
    ms = min(dt.microsecond // 1000, 999)
    d0 = ((dt.year & 0x3FFF) << 18) | ((dt.month & 0xF) << 14) | ((dt.day & 0x1F) << 9)
    d1 = (
        ((dt.hour & 0x1F) << 27)
        | ((dt.minute & 0x3F) << 21)
        | ((dt.second & 0x3F) << 15)
        | ((ms & 0x3FF) << 5)
    )
    return struct.pack(">II", d0, d1)


def exp_for_team_level_standalone(level: int) -> int:
    """Exact closed-form EXP floor for levels 0..121 (matches offlineexp2teamlv.bin)."""
    if level < 0 or level > TEAM_LEVEL_STANDALONE_MAX + 1:
        raise SaveError(
            f"Team level {level} exceeds standalone curve limit ({TEAM_LEVEL_STANDALONE_MAX}); "
            "pass --param-dir or --bdvd to read offlineexp2teamlv.bin for higher levels"
        )
    exp = 0
    for k in range(level):
        if k < 15:
            exp += 200
        elif k < 30:
            exp += 400
        elif k < 39:
            exp += 800
        elif k < 45:
            exp += 1500
        elif k < 50:
            exp += 2000
        else:
            exp += 3000 + (k - 50) * 100
    return exp


def _parse_param_rows(
    path: pathlib.Path,
    min_row_size: int = 1,
) -> Tuple[bytes, List[Tuple[int, int, int]], int]:
    data = path.read_bytes()
    if len(data) < 0x30:
        raise SaveError(f"PARAM file too small: {path}")
    _, _, _, _, nrows = struct.unpack_from(">IHHHH", data, 0)
    row_table_end = 0x30 + nrows * 12
    if row_table_end > len(data):
        raise SaveError(f"Corrupt PARAM row table: {path}")
    rows: List[Tuple[int, int, int]] = []
    for i in range(nrows):
        rid, roff, noff = struct.unpack_from(">III", data, 0x30 + i * 12)
        if roff < row_table_end or roff + min_row_size > len(data):
            raise SaveError(
                f"Corrupt PARAM row {i} (id={rid}) offset 0x{roff:X} "
                f"(valid payload range 0x{row_table_end:X}..0x{len(data):X}, "
                f"need {min_row_size} B): {path}"
            )
        rows.append((rid, roff, noff))
    stride = (rows[1][1] - rows[0][1]) if nrows > 1 else 0
    return data, rows, stride


def load_team_level_exp_table(param_dir: Optional[pathlib.Path]) -> Optional[Dict[int, int]]:
    if param_dir is None:
        return None
    p = param_dir / "offlineexp2teamlv.bin"
    if not p.is_file():
        return None
    data, rows, _ = _parse_param_rows(p, min_row_size=4)
    table: Dict[int, int] = {}
    for rid, roff, _ in rows:
        table[rid] = struct.unpack_from(">I", data, roff)[0]
    return table


def exp_for_team_level(level: int, exp_table: Optional[Dict[int, int]] = None) -> Tuple[int, int]:
    """Return (floor_exp, next_level_exp) for a target Offline Team Level (1..999)."""
    if level < TEAM_LEVEL_MIN or level > TEAM_LEVEL_MAX:
        raise SaveError(f"Team level must be {TEAM_LEVEL_MIN}..{TEAM_LEVEL_MAX} (got {level})")
    if exp_table is not None:
        if level not in exp_table or (level + 1) not in exp_table:
            raise SaveError(f"offlineexp2teamlv.bin missing entries for level {level}/{level + 1}")
        return exp_table[level], exp_table[level + 1]
    return (
        exp_for_team_level_standalone(level),
        exp_for_team_level_standalone(level + 1),
    )


def load_shop_lineup(param_dir: pathlib.Path) -> List[Tuple[int, int]]:
    """Load unique (gprog_category, part_id) entries from the user's offlineshoplineup.bin."""
    p = param_dir / "offlineshoplineup.bin"
    if not p.is_file():
        raise SaveError(f"Missing offlineshoplineup.bin in {param_dir}")
    data, rows, _ = _parse_param_rows(p, min_row_size=8)
    seen = set()
    parts: List[Tuple[int, int]] = []
    for _, roff, _ in rows:
        _lv, shop_cat, _pad, pid, _tail = struct.unpack_from(">HBBHH", data, roff)
        gprog_cat = SHOP_TO_GPROG_CATEGORY.get(shop_cat)
        if gprog_cat is None or pid == 0:
            continue
        # Double-shoulder Arms use legacy xx5 IDs in offlineshoplineup.bin (e.g. 115..525)
        # while acvparts.bin & GPROG.DAT store them as 5000 + (pid - 5) (5110..5520).
        if shop_cat == 2 and (pid % 10) == 5 and pid < 5000:
            pid = 5000 + (pid - 5)
        key = (gprog_cat, pid)
        if key not in seen:
            seen.add(key)
            parts.append(key)
    parts.sort()
    return parts


def load_playable_missions(param_dir: pathlib.Path) -> List[int]:
    """Load playable Story (0..10 excl deleted 4) + Order (2000..4047) mission IDs."""
    p = param_dir / "missionmenudataparam.bin"
    if not p.is_file():
        raise SaveError(f"Missing missionmenudataparam.bin in {param_dir}")
    data, rows, _ = _parse_param_rows(p, min_row_size=8)
    mission_ids: List[int] = []
    for rid, roff, _ in rows:
        mtype, _area, _f2, req = data[roff : roff + 4]
        u4 = struct.unpack_from(">I", data, roff + 4)[0]
        if u4 == 0xFFFFFFFF:
            continue
        # Story missions: type 0, id < 11 (skip ChapterEX id=11 with req=255)
        if mtype == 0 and rid < 11 and req != 255:
            mission_ids.append(rid)
        # Order & Arena Order missions: id 2000..2799 (type 2, req != 255)
        # and id 4000..4047 (type 2 or 5, excluding tutorial/event)
        elif 2000 <= rid < 2800 and mtype == 2 and req != 255:
            mission_ids.append(rid)
        elif 4000 <= rid <= 4047 and rid not in EXCLUDED_ORDER_MISSION_IDS:
            if rid == 4000 or req != 255:
                mission_ids.append(rid)
    return sorted(set(mission_ids))


def discover_param_dir(
    param_dir_arg: Optional[str] = None,
    bdvd_arg: Optional[str] = None,
) -> Optional[pathlib.Path]:
    """Locate the user's PS3_GAME/USRDIR/param directory without hardcoding game data."""
    candidates: List[pathlib.Path] = []
    if param_dir_arg:
        candidates.append(pathlib.Path(param_dir_arg))
    if bdvd_arg:
        bp = pathlib.Path(bdvd_arg)
        candidates.extend([bp / "PS3_GAME/USRDIR/param", bp / "USRDIR/param", bp / "param", bp])
    vfs_env = os.environ.get("PS3_VFS_ROOT")
    if vfs_env:
        vp = pathlib.Path(vfs_env)
        candidates.extend([vp / "PS3_GAME/USRDIR/param", vp / "USRDIR/param"])

    # Check local gamedata/acv_paths.env, standard local folders, and sibling run.sh (best-effort)
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    candidates.extend([
        repo_root / "gamedata/PS3_GAME/USRDIR/param",
        repo_root / "game/PS3_GAME/USRDIR/param",
    ])
    for env_file in (repo_root / "gamedata/acv_paths.env", repo_root / "run.sh"):
        if env_file.is_file():
            try:
                txt = env_file.read_text(errors="replace")
                rpcs3_m = re.search(r'^(?:export\s+)?RPCS3(?:_DIR)?="([^"]+)"', txt, re.MULTILINE)
                vfs_m = re.search(r'^(?:export\s+)?PS3_VFS_ROOT="([^"]+)"', txt, re.MULTILINE)
                if vfs_m:
                    raw_vfs = vfs_m.group(1)
                    if rpcs3_m:
                        raw_vfs = raw_vfs.replace("$RPCS3_DIR", rpcs3_m.group(1)).replace("$RPCS3", rpcs3_m.group(1))
                    candidates.append(pathlib.Path(raw_vfs) / "PS3_GAME/USRDIR/param")
                elif rpcs3_m:
                    rp = pathlib.Path(rpcs3_m.group(1))
                    candidates.append(rp / "games/Armored Core V/PS3_GAME/USRDIR/param")
                    candidates.append(rp / "games/BLUS30516/PS3_GAME/USRDIR/param")
            except OSError:
                pass
    home = pathlib.Path.home()
    for base in (home / ".config/rpcs3/games", home / ".var/app/net.rpcs3.RPCS3/config/rpcs3/games"):
        candidates.append(base / "Armored Core V/PS3_GAME/USRDIR/param")
        candidates.append(base / "BLUS30516/PS3_GAME/USRDIR/param")

    for c in candidates:
        if c.is_dir() and (c / "offlineshoplineup.bin").is_file():
            return c.resolve()
    return None


def verify_gprog(buf: bytes) -> List[str]:
    """Validate GPROG.DAT structural integrity; returns a list of error strings (empty = valid)."""
    errors: List[str] = []
    if len(buf) != GPROG_SIZE:
        errors.append(f"Invalid size: {len(buf)} bytes (expected {GPROG_SIZE} / 0x{GPROG_SIZE:X})")
        return errors

    magic = buf[WORG_OFF : WORG_OFF + 4]
    if magic != WORG_MAGIC:
        errors.append(f"Invalid WORG magic at 0x{WORG_OFF:X}: {magic!r} (expected {WORG_MAGIC!r})")
    ver, worg_cnt = struct.unpack_from(">II", buf, WORG_OFF + 4)
    if ver != WORG_VERSION:
        errors.append(f"Unexpected WORG version at 0x{WORG_OFF + 4:X}: 0x{ver:08X} (expected 0x{WORG_VERSION:08X})")
    if worg_cnt > WORG_MAX_ENTRIES:
        errors.append(f"WORG count out of range: {worg_cnt} > {WORG_MAX_ENTRIES}")

    ecnt = struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0]
    if ecnt > EMBLEM_MAX_ENTRIES:
        errors.append(f"Emblem count out of range: {ecnt} > {EMBLEM_MAX_ENTRIES}")

    c1, c2 = struct.unpack_from(">II", buf, WORKSHOP_C1_OFF)
    if c1 > WORKSHOP_T1_MAX:
        errors.append(f"Workshop theme count out of range: {c1} > {WORKSHOP_T1_MAX}")
    if c2 > WORKSHOP_T2_MAX:
        errors.append(f"Workshop prop count out of range: {c2} > {WORKSHOP_T2_MAX}")

    gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
    gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
    if gcnt > GARAGE_MAX_ARRAY:
        errors.append(f"Garage part count exceeds buffer: {gcnt} > {GARAGE_MAX_ARRAY}")
    if gcap > 0 and gcnt > gcap:
        errors.append(f"Garage part count exceeds capacity: {gcnt} > {gcap}")

    # Verify UTF-16BE NUL termination and valid UTF-16BE content for pilot name & greeting
    for label, off, blen in (
        ("Pilot name", PILOT_NAME_OFF, PILOT_NAME_BYTES),
        ("Greeting", GREETING_OFF, GREETING_BYTES),
    ):
        chunk = buf[off : off + blen]
        nul_pos = None
        for i in range(0, blen, 2):
            if chunk[i] == 0 and chunk[i + 1] == 0:
                nul_pos = i
                break
        if nul_pos is None:
            errors.append(f"{label} at 0x{off:X} is missing UTF-16BE NUL terminator")
        else:
            try:
                decoded = chunk[:nul_pos].decode("utf-16-be", errors="strict")
                if any(ord(ch) > 0xFFFF for ch in decoded):
                    errors.append(f"{label} at 0x{off:X} contains non-BMP surrogate pair")
            except UnicodeDecodeError as exc:
                errors.append(f"{label} at 0x{off:X} contains invalid UTF-16BE: {exc}")

    money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
    if money > MONEY_MAX:
        errors.append(f"Money exceeds maximum: {money} > {MONEY_MAX}")

    playtime_s = struct.unpack_from(">f", buf, PLAYTIME_OFF)[0]
    if not math.isfinite(playtime_s) or playtime_s < 0.0:
        errors.append(f"Invalid playtime float at 0x{PLAYTIME_OFF:X}: {playtime_s!r}")

    team_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
    if team_lv > TEAM_LEVEL_MAX:
        errors.append(f"Offline Team Level out of range: {team_lv} > {TEAM_LEVEL_MAX}")

    ts = decode_timestamp(buf)
    if ts["year"] != 0:
        if not (1 <= ts["month"] <= 12 and 1 <= ts["day"] <= 31 and ts["hour"] <= 23 and ts["minute"] <= 59 and ts["second"] <= 59):
            errors.append(
                f"Invalid packed save timestamp: "
                f"{ts['year']:04d}-{ts['month']:02d}-{ts['day']:02d} "
                f"{ts['hour']:02d}:{ts['minute']:02d}:{ts['second']:02d}.{ts['ms']:03d}"
            )
    return errors


def inspect_gprog(buf: bytes) -> Dict[str, object]:
    errors = verify_gprog(buf)
    if len(buf) != GPROG_SIZE:
        return {"valid": False, "size": len(buf), "errors": errors}

    ts = decode_timestamp(buf)
    money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
    playtime_s = struct.unpack_from(">f", buf, PLAYTIME_OFF)[0]
    total_exp = struct.unpack_from(">I", buf, TEAM_TOTAL_EXP_OFF)[0]
    cur_exp = struct.unpack_from(">I", buf, TEAM_CUR_EXP_OFF)[0]
    team_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
    lv_floor = struct.unpack_from(">I", buf, TEAM_FLOOR_EXP_OFF)[0]
    lv_next = struct.unpack_from(">I", buf, TEAM_NEXT_EXP_OFF)[0]

    # Garage inventory breakdown
    gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
    gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
    by_cat: Dict[str, int] = {}
    owned_cnt = 0
    for i in range(min(gcnt, GARAGE_MAX_ARRAY)):
        off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
        cat, flags, _pid = struct.unpack_from(">BBH", buf, off)
        if flags & GARAGE_FLAG_OWNED:
            owned_cnt += 1
        cname = CATEGORY_NAMES.get(cat, f"Cat{cat}")
        by_cat[cname] = by_cat.get(cname, 0) + 1

    worg_cnt = struct.unpack_from(">I", buf, WORG_COUNT_OFF)[0]

    # Missions summary
    missions_total = 0
    missions_cleared = 0
    story_cleared = 0
    order_cleared = 0
    for i in range(MISSION_SLOTS):
        off = MISSION_OFF + i * MISSION_STRIDE
        mid = struct.unpack_from(">H", buf, off)[0]
        if mid == MISSION_EMPTY_ID:
            continue
        missions_total += 1
        cleared = (buf[off + 0x10] != 0) or (buf[off + 0x0F] == 2)
        if cleared:
            missions_cleared += 1
            if mid < 100:
                story_cleared += 1
            else:
                order_cleared += 1

    # Emblems summary
    ecnt = min(struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0], EMBLEM_MAX_ENTRIES)
    emblem_owned = sum(
        1 for i in range(ecnt) if buf[EMBLEM_ENTRIES_OFF + i * 4 + 2] == 1
    )

    # Workshop summary
    c1 = min(struct.unpack_from(">I", buf, WORKSHOP_C1_OFF)[0], WORKSHOP_T1_MAX)
    c2 = min(struct.unpack_from(">I", buf, WORKSHOP_C2_OFF)[0], WORKSHOP_T2_MAX)
    ws_themes_owned = sum(
        1 for i in range(c1) if buf[WORKSHOP_T1_OFF + i * 4 + 2] in (1, 4)
    )
    ws_props_owned = sum(
        1 for i in range(c2) if buf[WORKSHOP_T2_OFF + i * 4 + 2] in (1, 4)
    )

    equipped = list(struct.unpack_from(">12H", buf, EQUIPPED_AC_OFF))

    return {
        "valid": len(errors) == 0,
        "errors": errors,
        "size": len(buf),
        "timestamp": (
            f"{ts['year']:04d}-{ts['month']:02d}-{ts['day']:02d} "
            f"{ts['hour']:02d}:{ts['minute']:02d}:{ts['second']:02d}.{ts['ms']:03d}"
        ),
        "pilot_name": _decode_utf16be_fixed(buf, PILOT_NAME_OFF, PILOT_NAME_BYTES),
        "greeting": _decode_utf16be_fixed(buf, GREETING_OFF, GREETING_BYTES),
        "money_au": money,
        "playtime_seconds": round(playtime_s, 1) if math.isfinite(playtime_s) else None,
        "team_level": team_lv,
        "team_exp_total": total_exp,
        "team_exp_current": cur_exp,
        "team_exp_floor": lv_floor,
        "team_exp_next": lv_next,
        "all_shop_parts_unlocked": team_lv >= TEAM_LEVEL_ALL_SHOP,
        "garage_entries": gcnt,
        "garage_owned": owned_cnt,
        "garage_capacity": gcap,
        "garage_by_category": by_cat,
        "worg_tuned_weapons": worg_cnt,
        "equipped_part_ids": equipped,
        "missions_recorded": missions_total,
        "missions_cleared": missions_cleared,
        "story_cleared": story_cleared,
        "order_cleared": order_cleared,
        "emblems_owned": emblem_owned,
        "emblems_total": ecnt,
        "workshop_themes_owned": ws_themes_owned,
        "workshop_themes_total": c1,
        "workshop_props_owned": ws_props_owned,
        "workshop_props_total": c2,
    }


def apply_edits(
    raw: bytes,
    *,
    money: Optional[int] = None,
    team_level: Optional[int] = None,
    pilot_name: Optional[str] = None,
    greeting: Optional[str] = None,
    own_parts: Optional[Sequence[Tuple[int, int]]] = None,
    unlock_missions: Optional[Sequence[int]] = None,
    unlock_emblems: bool = False,
    unlock_workshop: bool = False,
    exp_table: Optional[Dict[int, int]] = None,
    update_timestamp: bool = True,
    now: Optional[datetime.datetime] = None,
) -> Tuple[bytes, List[str]]:
    """Return (edited_bytes, change_summary_lines). Input buffer is never mutated."""
    errs = verify_gprog(raw)
    if errs:
        raise SaveError("Refusing to edit invalid GPROG.DAT: " + "; ".join(errs))

    buf = bytearray(raw)
    changes: List[str] = []

    if money is not None:
        if money < 0 or money > MONEY_MAX:
            raise SaveError(f"Money must be 0..{MONEY_MAX} (got {money})")
        old_money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
        struct.pack_into(">I", buf, MONEY_OFF, money)
        changes.append(f"Money: {old_money:,} Au -> {money:,} Au")

    if team_level is not None:
        floor_exp, next_exp = exp_for_team_level(team_level, exp_table)
        old_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
        struct.pack_into(">I", buf, TEAM_TOTAL_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_CUR_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_LEVEL_OFF, team_level)
        struct.pack_into(">I", buf, TEAM_FLOOR_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_NEXT_EXP_OFF, next_exp)
        shop_note = " (all 338 shop parts unlocked)" if team_level >= TEAM_LEVEL_ALL_SHOP else ""
        changes.append(
            f"Offline Team Level: {old_lv} -> {team_level} "
            f"(EXP {floor_exp:,}, next {next_exp:,}){shop_note}"
        )

    if pilot_name is not None:
        old_name = _decode_utf16be_fixed(buf, PILOT_NAME_OFF, PILOT_NAME_BYTES)
        encoded = _encode_utf16be_fixed(pilot_name, PILOT_NAME_BYTES, "Pilot name", allow_empty=False)
        buf[PILOT_NAME_OFF : PILOT_NAME_OFF + PILOT_NAME_BYTES] = encoded
        changes.append(f"Pilot name: {old_name!r} -> {pilot_name!r}")

    if greeting is not None:
        old_greet = _decode_utf16be_fixed(buf, GREETING_OFF, GREETING_BYTES)
        encoded = _encode_utf16be_fixed(greeting, GREETING_BYTES, "Greeting", allow_empty=True)
        buf[GREETING_OFF : GREETING_OFF + GREETING_BYTES] = encoded
        changes.append(f"Greeting: {old_greet!r} -> {greeting!r}")

    if own_parts is not None:
        gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
        gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
        limit = min(gcap if gcap > 0 else GARAGE_MAX_ARRAY, GARAGE_MAX_ARRAY)

        # Read existing entries, preserving tuned weapons (uid != 0) verbatim
        existing: List[Tuple[int, int, int, int, int]] = []
        untuned_idx: Dict[Tuple[int, int], int] = {}
        for i in range(gcnt):
            off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
            cat, flags, pid, u4, uid = struct.unpack_from(">BBHIQ", buf, off)
            existing.append((cat, flags, pid, u4, uid))
            if uid == 0:
                untuned_idx[(cat, pid)] = len(existing) - 1

        added = 0
        upgraded = 0
        skipped_cap = 0
        for cat, pid in own_parts:
            if not (0 <= cat <= 255 and 1 <= pid <= 65535):
                raise SaveError(f"Invalid part tuple (category={cat}, part_id={pid})")
            key = (cat, pid)
            if key in untuned_idx:
                idx = untuned_idx[key]
                c0, fl0, p0, u40, uid0 = existing[idx]
                if not (fl0 & GARAGE_FLAG_OWNED):
                    existing[idx] = (c0, fl0 | GARAGE_FLAG_OWNED_SEEN, p0, u40, uid0)
                    upgraded += 1
            else:
                if len(existing) >= limit:
                    skipped_cap += 1
                    continue
                untuned_idx[key] = len(existing)
                existing.append((cat, GARAGE_FLAG_OWNED_SEEN, pid, 0, 0))
                added += 1

        # Sort canonically by (cat, part_id, uid)
        existing.sort(key=lambda r: (r[0], r[2], r[4]))

        # Write back entries and zero any unused tail slots
        struct.pack_into(">I", buf, GARAGE_COUNT_OFF, len(existing))
        struct.pack_into(">I", buf, GARAGE_COUNT_OFF + 4, 0)
        for i, (cat, flags, pid, u4, uid) in enumerate(existing):
            off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
            struct.pack_into(">BBHIQ", buf, off, cat, flags, pid, u4, uid)
        tail_start = GARAGE_ENTRIES_OFF + len(existing) * GARAGE_STRIDE
        tail_end = GARAGE_ENTRIES_OFF + GARAGE_MAX_ARRAY * GARAGE_STRIDE
        buf[tail_start:tail_end] = b"\x00" * (tail_end - tail_start)
        cap_note = f", {skipped_cap} skipped at cap {limit}" if skipped_cap else ""
        changes.append(
            f"Garage parts: {gcnt} -> {len(existing)} (+{added} added, {upgraded} marked owned{cap_note})"
        )

    if unlock_missions is not None:
        # Map existing mission_id -> slot index
        existing_m: Dict[int, int] = {}
        empty_slots: List[int] = []
        for i in range(MISSION_SLOTS):
            off = MISSION_OFF + i * MISSION_STRIDE
            mid = struct.unpack_from(">H", buf, off)[0]
            if mid == MISSION_EMPTY_ID:
                empty_slots.append(i)
            else:
                existing_m[mid] = i

        added_m = 0
        cleared_m = 0
        for mid in unlock_missions:
            if not (0 <= mid < MISSION_EMPTY_ID):
                raise SaveError(f"Invalid mission ID: {mid}")
            if mid in existing_m:
                slot = existing_m[mid]
                off = MISSION_OFF + slot * MISSION_STRIDE
                already_cleared = (buf[off + 0x10] != 0) or (buf[off + 0x0F] == 2)
                if not already_cleared:
                    if buf[off + 0x02] == MISSION_RANK_UNCLEARED:
                        buf[off + 0x02] = MISSION_RANK_CLEARED_NORANK
                    buf[off + 0x0F] = 0x02
                    buf[off + 0x10] = 0x01
                    cleared_m += 1
            else:
                if not empty_slots:
                    raise SaveError(f"Mission table full ({MISSION_SLOTS} slots); cannot add mission {mid}")
                slot = empty_slots.pop(0)
                off = MISSION_OFF + slot * MISSION_STRIDE
                buf[off : off + MISSION_STRIDE] = b"\x00" * MISSION_STRIDE
                struct.pack_into(">H", buf, off, mid)
                buf[off + 0x02] = MISSION_RANK_CLEARED_NORANK
                buf[off + 0x0F] = 0x02
                buf[off + 0x10] = 0x01
                existing_m[mid] = slot
                added_m += 1
        changes.append(
            f"Missions: +{added_m} added, {cleared_m} uncleared marked cleared "
            f"(total recorded: {len(existing_m)}/{MISSION_SLOTS})"
        )

    if unlock_emblems:
        ecnt = struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0]
        flipped = 0
        for i in range(ecnt):
            off = EMBLEM_ENTRIES_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                flipped += 1
        changes.append(f"Emblem pieces: unlocked {flipped} locked pieces ({ecnt} total)")

    if unlock_workshop:
        c1, c2 = struct.unpack_from(">II", buf, WORKSHOP_C1_OFF)
        f1 = 0
        for i in range(c1):
            off = WORKSHOP_T1_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                f1 += 1
        f2 = 0
        for i in range(c2):
            off = WORKSHOP_T2_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                f2 += 1
        changes.append(f"Workshop customizations: unlocked {f1} themes + {f2} props")

    if update_timestamp and changes:
        buf[TIMESTAMP_OFF : TIMESTAMP_OFF + 8] = encode_timestamp(now)

    post_errs = verify_gprog(bytes(buf))
    if post_errs:
        raise SaveError("Internal error: edited GPROG.DAT failed verification: " + "; ".join(post_errs))
    return bytes(buf), changes


def atomic_write_bytes(target: pathlib.Path, data: bytes) -> None:
    """Write data atomically to target via same-directory temp file + fsync + os.replace."""
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.tmp.", dir=str(target.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink()
        except OSError:
            pass
        raise


def atomic_write_backup(target: pathlib.Path, data: bytes) -> pathlib.Path:
    """Atomically create a non-clobbering backup (<file>.bak or <file>.bak.<timestamp>[.<n>])."""
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.bak.tmp.", dir=str(target.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())

        stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        candidates = [
            target.with_name(target.name + ".bak"),
            target.with_name(f"{target.name}.bak.{stamp}"),
        ]
        idx = 1
        while True:
            if candidates:
                cand = candidates.pop(0)
            else:
                cand = target.with_name(f"{target.name}.bak.{stamp}.{idx}")
                idx += 1
            try:
                os.link(tmp_path, cand)
                return cand
            except FileExistsError:
                continue
            except OSError as exc:
                if exc.errno not in (errno.EPERM, errno.EOPNOTSUPP, errno.EXDEV, errno.EMLINK):
                    raise
                # Filesystem does not support hard links (e.g. FAT/exFAT): use atomic O_CREAT|O_EXCL
                try:
                    excl_fd = os.open(str(cand), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                except FileExistsError:
                    continue
                with os.fdopen(excl_fd, "wb") as bf:
                    bf.write(data)
                    bf.flush()
                    os.fsync(bf.fileno())
                return cand
    finally:
        try:
            tmp_path.unlink()
        except OSError:
            pass


def _is_strictly_inside(child: pathlib.Path, parent: pathlib.Path) -> bool:
    try:
        c = child.resolve()
        p = parent.resolve()
        return c != p and p in c.parents
    except OSError:
        return False


def _copy_profile_tree_no_symlinks(src: pathlib.Path, dst: pathlib.Path) -> int:
    """Copy a save profile directory strictly inside dst, refusing symlinks."""
    if not src.is_dir() or src.is_symlink():
        raise SaveError(f"Source profile directory is missing or is a symlink: {src}")
    dst.mkdir(parents=True, exist_ok=False)
    copied = 0
    for root, dirs, files in os.walk(src, followlinks=False):
        root_p = pathlib.Path(root)
        # Do not descend into symlinked subdirectories
        safe_dirs = []
        for d in dirs:
            dp = root_p / d
            if dp.is_symlink():
                continue
            safe_dirs.append(d)
            rel_d = dp.relative_to(src)
            out_d = dst / rel_d
            if not _is_strictly_inside(out_d, dst):
                raise SaveError(f"Refusing to create directory outside target profile: {out_d}")
            out_d.mkdir(parents=True, exist_ok=True)
        dirs[:] = safe_dirs

        for fn in files:
            fp = root_p / fn
            if fp.is_symlink() or not fp.is_file():
                continue
            rel_f = fp.relative_to(src)
            out_f = dst / rel_f
            if not _is_strictly_inside(out_f, dst):
                raise SaveError(f"Refusing to copy file outside target profile: {out_f}")
            out_f.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(fp, out_f)
            copied += 1
    return copied


def find_gprog_in_profile(profile_dir: pathlib.Path) -> pathlib.Path:
    matches = [
        p for p in sorted(profile_dir.rglob("GPROG.DAT"))
        if p.is_file() and not p.is_symlink()
    ]
    if not matches:
        raise SaveError(f"No GPROG.DAT found under {profile_dir}")
    if len(matches) > 1:
        raise SaveError(f"Multiple GPROG.DAT files found under {profile_dir}: {[str(m) for m in matches]}")
    return matches[0]


def _resolve_edit_inputs(args: argparse.Namespace) -> Tuple[dict, List[str]]:
    """Translate CLI edit flags + --mp-ready preset into kwargs for apply_edits()."""
    warnings: List[str] = []
    param_dir = discover_param_dir(args.param_dir, args.bdvd)

    money = args.money
    team_level = args.team_level
    unlock_emblems = bool(args.unlock_emblems)
    unlock_workshop = bool(args.unlock_workshop)
    want_own_parts = bool(args.own_all_parts)
    want_overed = bool(args.own_overed_weapons)
    want_unlock_missions = bool(args.unlock_all_missions)

    if args.mp_ready:
        if money is None:
            money = 99_999_999
        if team_level is None:
            team_level = TEAM_LEVEL_ALL_SHOP
        unlock_emblems = True
        unlock_workshop = True
        if param_dir is not None:
            want_own_parts = True
            if (param_dir / "acvparts.bin").is_file():
                want_overed = True
            want_unlock_missions = True
        else:
            if not want_own_parts and not want_overed and not want_unlock_missions:
                warnings.append(
                    "BDVD param/ directory not found: skipped --own-all-parts, --own-overed-weapons, and "
                    "--unlock-all-missions (Team Level 50 + 99,999,999 Au still unlock "
                    "all 338 Shop parts in-game; pass --bdvd <PS3_GAME_parent> or "
                    "--param-dir <USRDIR/param> to also pre-own all parts and unlock all missions)."
                )

    own_parts: Optional[List[Tuple[int, int]]] = None
    if want_own_parts or want_overed:
        if param_dir is None:
            raise SaveError(
                "--own-all-parts / --own-overed-weapons require your game's param/ directory; "
                "pass --param-dir <USRDIR/param> or --bdvd <PS3_GAME_parent> or set PS3_VFS_ROOT"
            )
        combined: List[Tuple[int, int]] = []
        if want_own_parts:
            combined.extend(load_shop_lineup(param_dir))
        if want_overed:
            combined.extend(load_overed_weapons(param_dir))
        own_parts = sorted(set(combined))

    unlock_missions: Optional[List[int]] = None
    if want_unlock_missions:
        if param_dir is None:
            raise SaveError(
                "--unlock-all-missions requires your game's param/missionmenudataparam.bin; "
                "pass --param-dir <USRDIR/param> or --bdvd <PS3_GAME_parent> or set PS3_VFS_ROOT"
            )
        unlock_missions = load_playable_missions(param_dir)

    exp_table = load_team_level_exp_table(param_dir)

    kwargs = {
        "money": money,
        "team_level": team_level,
        "pilot_name": args.pilot_name,
        "greeting": args.greeting,
        "own_parts": own_parts,
        "unlock_missions": unlock_missions,
        "unlock_emblems": unlock_emblems,
        "unlock_workshop": unlock_workshop,
        "exp_table": exp_table,
        "update_timestamp": not args.keep_timestamp,
    }
    return kwargs, warnings


def _add_edit_flags(p: argparse.ArgumentParser) -> None:
    p.add_argument("--mp-ready", action="store_true",
                   help="Multiplayer preset: 99,999,999 Au, Team Lv 50 (all 338 shop parts unlocked), "
                        "all emblems & workshop items, plus all owned shop parts & unlocked missions when param/ is found")
    p.add_argument("--money", type=int, default=None, help=f"Set Cash in Au (0..{MONEY_MAX})")
    p.add_argument("--team-level", type=int, default=None,
                   help=f"Set Offline Team Level ({TEAM_LEVEL_MIN}..{TEAM_LEVEL_MAX}; 50 unlocks all 338 Shop parts)")
    p.add_argument("--pilot-name", type=str, default=None, help="Set Pilot Name (1-31 chars)")
    p.add_argument("--greeting", type=str, default=None, help="Set Pilot Greeting (0-31 chars)")
    p.add_argument("--own-all-parts", action="store_true",
                   help="Add all 338 parts from offlineshoplineup.bin directly into Garage inventory")
    p.add_argument("--own-overed-weapons", action="store_true",
                   help="Add the 5 playable Overed Weapons from acvparts.bin directly into Garage inventory")
    p.add_argument("--unlock-all-missions", action="store_true",
                   help="Unlock all playable Story & Order missions from missionmenudataparam.bin")
    p.add_argument("--unlock-emblems", action="store_true", help="Unlock all emblem pieces")
    p.add_argument("--unlock-workshop", action="store_true", help="Unlock all workshop themes & props")
    p.add_argument("--param-dir", type=str, default=None, help="Path to PS3_GAME/USRDIR/param directory")
    p.add_argument("--bdvd", type=str, default=None, help="Path to disc root containing PS3_GAME/USRDIR/param")
    p.add_argument("--keep-timestamp", action="store_true", help="Do not update the packed save timestamp")


def _format_playtime(seconds: Optional[float]) -> str:
    if seconds is None or not math.isfinite(seconds) or seconds < 0.0:
        return f"invalid ({seconds!r})"
    total = int(seconds)
    h, rem = divmod(total, 3600)
    m, s = divmod(rem, 60)
    return f"{h}h {m:02d}m {s:02d}s ({seconds:.1f}s)"


def cmd_inspect(args: argparse.Namespace) -> int:
    path = pathlib.Path(args.file)
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 1
    info = inspect_gprog(path.read_bytes())
    if args.json:
        print(json.dumps(info, indent=2))
        return 0 if info["valid"] else 1

    print(f"File       : {path} ({info['size']:,} bytes)")
    print(f"Status     : {'VALID' if info['valid'] else 'INVALID'}")
    if info["errors"]:
        for e in info["errors"]:
            print(f"  ERROR: {e}")
        if info["size"] != GPROG_SIZE:
            return 1
    print(f"Saved At   : {info['timestamp']}")
    print(f"Pilot Name : {info['pilot_name']}")
    print(f"Greeting   : {info['greeting']}")
    print(f"Money      : {info['money_au']:,} Au")
    print(f"Playtime   : {_format_playtime(info['playtime_seconds'])}")
    shop_str = "ALL 338 shop parts unlocked" if info["all_shop_parts_unlocked"] else f"unlocks full shop at Lv {TEAM_LEVEL_ALL_SHOP}"
    print(f"Team Level : {info['team_level']} (EXP {info['team_exp_current']:,}, next {info['team_exp_next']:,}; {shop_str})")
    print(f"Garage     : {info['garage_owned']} owned / {info['garage_entries']} entries (cap {info['garage_capacity']}); WORG tuned weapons: {info['worg_tuned_weapons']}")
    if info["garage_by_category"]:
        parts_str = ", ".join(f"{k}={v}" for k, v in sorted(info["garage_by_category"].items()))
        print(f"  By Cat   : {parts_str}")
    print(f"Missions   : {info['missions_cleared']} cleared ({info['story_cleared']} Story, {info['order_cleared']} Order) / {info['missions_recorded']} recorded")
    print(f"Emblems    : {info['emblems_owned']}/{info['emblems_total']} owned")
    print(f"Workshop   : {info['workshop_themes_owned']}/{info['workshop_themes_total']} themes, {info['workshop_props_owned']}/{info['workshop_props_total']} props")
    return 0 if info["valid"] else 1


def cmd_verify(args: argparse.Namespace) -> int:
    path = pathlib.Path(args.file)
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 1
    errs = verify_gprog(path.read_bytes())
    if errs:
        print(f"INVALID: {path}", file=sys.stderr)
        for e in errs:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"OK: {path} ({GPROG_SIZE:,} bytes)")
    return 0


def cmd_edit(args: argparse.Namespace) -> int:
    src = pathlib.Path(args.file)
    if not src.is_file():
        print(f"ERROR: file not found: {src}", file=sys.stderr)
        return 1
    if bool(args.in_place) == bool(args.out):
        print("ERROR: specify exactly one of --in-place or --out <path>", file=sys.stderr)
        return 2

    kwargs, warnings = _resolve_edit_inputs(args)
    for w in warnings:
        print(f"WARNING: {w}", file=sys.stderr)

    raw = src.read_bytes()
    edited, changes = apply_edits(raw, **kwargs)
    if not changes:
        print("No edit options specified; nothing changed.")
        return 0

    dst = src if args.in_place else pathlib.Path(args.out)
    if args.in_place and not args.no_backup:
        bak = atomic_write_backup(src, raw)
        print(f"Backup     : {bak}")

    atomic_write_bytes(dst, edited)
    print(f"Wrote      : {dst} ({len(edited):,} bytes)")
    for line in changes:
        print(f"  - {line}")
    return 0


def _paths_overlap(a: pathlib.Path, b: pathlib.Path) -> bool:
    ra = a.resolve()
    rb = b.resolve()
    return ra == rb or ra in rb.parents or rb in ra.parents


# ==============================================================================
# Clean-Room Workshop Share-Code Suite (#58)
# Wire-compatible with port/acv_share_codes.{h,cpp}:
#   - OVEM1-: 128-layer emblem (0x70C bytes; PAINT.DAT / GPROG.DAT / DESIGN.DAT)
#   - OVAC1-: Armored Core V AC schematic + normalized WORG weapon tuning
#   - OVAC2-: Verdict Day AC schematic (DESIGN.DAT or UNAC frame graft)
#   - OVUN1-: Verdict Day full UNAC slot (AI000..AI008.DAT, 0xD338 bytes)
#   - OVUC1-: Verdict Day standalone UNAC AI behavior chips (0x2C58 bytes)
# ==============================================================================

SHARE_EMBLEM_BYTES = 0x70C
SHARE_DESIGN_BYTES = 0x65A8
SHARE_WORG_BYTES = 0x58
SHARE_UNAC_BYTES = 0xD338
SHARE_UNAC_CHIPS_OFF = 0xA6E0
SHARE_UNAC_CHIPS_BYTES = 0x2C58
ACVD_GPROG_SIZE = 0x16B38
ACVD_DESIGN_SIZE = 0xA698
PAINT_DAT_SIZE = 0x1C618

ACV_NAMES_OFF = 0x1D098
ACV_DESIGN_OFF = 0x1D170
ACV_EMBLEM_OFF = ACV_DESIGN_OFF + 0x5E98
ACV_SEC_NAMES_OFF = 0x2D550
ACV_SEC_DESIGN_OFF = 0x2D628
ACV_SEC_EMBLEM_OFF = ACV_SEC_DESIGN_OFF + 0x5E98

ACVD_NAMES_OFF = 0x0008
ACVD_DESIGN_OFF = 0x00E0
ACVD_EMBLEM_OFF = ACVD_DESIGN_OFF + 0x5E98
ACVD_UNAC_EMBED_SHIFT = 0x0048
ACVD_UNAC_NAMES_OFF = ACVD_UNAC_EMBED_SHIFT + ACVD_NAMES_OFF
ACVD_UNAC_DESIGN_OFF = ACVD_UNAC_EMBED_SHIFT + ACVD_DESIGN_OFF
ACVD_UNAC_SLOT_COUNT = 9

SHARE_BUILD_BASE = 192 + SHARE_DESIGN_BYTES + 1
SHARE_BUILD_MAX = SHARE_BUILD_BASE + 4 * (1 + SHARE_WORG_BYTES)
SHARE_WEAPON_PARTS: Tuple[int, ...] = (11, 10, 16, 15)
_B64_ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
_B64_MAP = {ch: idx for idx, ch in enumerate(_B64_ALPHABET)}
_CELL_RTC_MAX = 0x0400000000000000


def _share_b64_encode(data: bytes) -> str:
    out: List[str] = []
    acc = 0
    bits = 0
    for c in data:
        acc = (acc << 8) | c
        bits += 8
        while bits >= 6:
            bits -= 6
            out.append(_B64_ALPHABET[(acc >> bits) & 63])
    if bits:
        out.append(_B64_ALPHABET[(acc << (6 - bits)) & 63])
    return "".join(out)


def _share_b64_decode(text: str, maximum: int) -> bytes:
    if len(text) > ((maximum + 2) // 3) * 4 or (len(text) % 4) == 1:
        raise SaveError("Invalid base64 length")
    out = bytearray()
    acc = 0
    bits = 0
    for ch in text:
        val = _B64_MAP.get(ch)
        if val is None:
            raise SaveError("Invalid unpadded base64url")
        acc = (acc << 6) | val
        bits += 6
        if bits >= 8:
            bits -= 8
            out.append((acc >> bits) & 0xFF)
            if len(out) > maximum:
                raise SaveError("Envelope too large")
    if bits and (acc & ((1 << bits) - 1)) != 0:
        raise SaveError("Noncanonical base64 padding bits")
    return bytes(out)


def _share_rle_encode(payload: bytes) -> bytes:
    out = bytearray()
    n_total = len(payload)
    i = 0

    def run_len(at: int) -> int:
        n = 1
        b0 = payload[at]
        while at + n < n_total and n < 130 and payload[at + n] == b0:
            n += 1
        return n

    while i < n_total:
        n = run_len(i)
        if n >= 3:
            out.append(128 + n - 3)
            out.append(payload[i])
            i += n
        else:
            start = i
            i += n
            while i < n_total and (i - start) < 128:
                n = run_len(i)
                if n >= 3:
                    break
                i += min(n, 128 - (i - start))
            out.append(i - start - 1)
            out.extend(payload[start:i])
    return bytes(out)


def encode_share_envelope(magic: str, payload: bytes, ver: int = 1) -> str:
    if len(magic) != 4:
        raise SaveError(f"Share-code magic must be 4 ASCII chars: {magic!r}")
    packed = _share_rle_encode(payload)
    compressed = len(packed) < len(payload)
    stored = packed if compressed else payload
    hdr = (
        magic.encode("ascii")
        + bytes([ver & 0xFF, 1 if compressed else 0])
        + struct.pack("<HII", 1, len(payload), len(stored))
    )
    crc = zlib.crc32(payload, zlib.crc32(hdr)) & 0xFFFFFFFF
    body = hdr + stored + struct.pack("<I", crc)
    return f"{magic}{ver}-{_share_b64_encode(body)}"


def decode_share_envelope(
    code: str,
    magic: str,
    minimum: int,
    maximum: int,
    ver: int = 1,
) -> Tuple[bytes, Dict[str, object]]:
    prefix = f"{magic}{ver}-"
    if not code.startswith(prefix):
        raise SaveError("Invalid share-code prefix")
    if len(code) > len(prefix) + ((maximum + 22) // 3) * 4:
        raise SaveError("Share code exceeds size limit")
    b = _share_b64_decode(code[len(prefix) :], maximum + 20)
    if len(b) < 20:
        raise SaveError("Truncated envelope")
    schema, decoded_len, stored_len = struct.unpack_from("<HII", b, 6)
    if b[:4] != magic.encode("ascii") or b[4] != ver or schema != 1:
        raise SaveError("Invalid magic/version/schema")
    if decoded_len < minimum or decoded_len > maximum or stored_len != len(b) - 20:
        raise SaveError("Invalid payload length")
    codec = b[5]
    if codec == 0:
        if stored_len != decoded_len:
            raise SaveError("Raw length mismatch")
        payload = b[16:-4]
    elif codec == 1:
        out = bytearray()
        at = 16
        stop = 16 + stored_len
        while at < stop:
            token = b[at]
            at += 1
            n = (token + 1) if token < 128 else ((token & 127) + 3)
            if n > decoded_len - len(out):
                raise SaveError("RLE expands beyond declared length")
            if token < 128:
                if n > stop - at:
                    raise SaveError("Truncated RLE literals")
                out.extend(b[at : at + n])
                at += n
            else:
                if at >= stop:
                    raise SaveError("Truncated RLE repeat")
                out.extend(bytes([b[at]]) * n)
                at += 1
        if len(out) != decoded_len:
            raise SaveError("RLE length mismatch")
        payload = bytes(out)
    else:
        raise SaveError("Unsupported share-code codec")
    expected_crc = struct.unpack_from("<I", b, len(b) - 4)[0]
    actual_crc = zlib.crc32(payload, zlib.crc32(b[:16])) & 0xFFFFFFFF
    if actual_crc != expected_crc:
        raise SaveError("Share-code CRC32 mismatch")
    meta = {
        "magic": magic,
        "version": ver,
        "compressed": codec == 1,
        "decoded_bytes": decoded_len,
        "stored_bytes": stored_len,
        "crc32": f"0x{expected_crc:08x}",
    }
    return payload, meta


def _check_utf16be_units(buf: bytes, off: int, units: int) -> bool:
    if off + 2 * units > len(buf):
        return False
    i = 0
    while i < units:
        v = struct.unpack_from(">H", buf, off + 2 * i)[0]
        if v == 0:
            return True
        if 0xD800 <= v <= 0xDBFF:
            i += 1
            if i >= units:
                return False
            v2 = struct.unpack_from(">H", buf, off + 2 * i)[0]
            if not (0xDC00 <= v2 <= 0xDFFF):
                return False
        elif 0xDC00 <= v <= 0xDFFF:
            return False
        i += 1
    return False


def _emblem_layer_count(emblem: bytes) -> int:
    return sum(
        1
        for i in range(128)
        if struct.unpack_from(">H", emblem, 0xC + 14 * i + 6)[0] != 0
    )


def clean_share_emblem(raw: bytes) -> bytes:
    if len(raw) != SHARE_EMBLEM_BYTES:
        raise SaveError(f"Invalid emblem byte length: {len(raw)}")
    p = bytearray(raw)
    p[0xA] = 0
    if _emblem_layer_count(p) == 0:
        p[0:8] = b"\x00" * 8
        p[0x8] = 0
        return bytes(p)
    if p[0x8] in (0, 2):
        p[0x8] = 1
    layers = bytes(p[0xC:])
    h1 = zlib.crc32(layers, 0x4F56454D) & 0xFFFFFFFF
    h2 = zlib.crc32(layers, 0x31454D42) & 0xFFFFFFFF
    local_id = ((h1 << 32) | h2 | 1) & 0xFFFFFFFFFFFFFFFF
    struct.pack_into(">Q", p, 0, local_id)
    return bytes(p)


def _clean_design_emblems(design: bytearray) -> None:
    for i in range(10):
        off = 0x3F8 + i * 0x710
        design[off : off + SHARE_EMBLEM_BYTES] = clean_share_emblem(
            bytes(design[off : off + SHARE_EMBLEM_BYTES])
        )
    design[0x5E98 : 0x5E98 + SHARE_EMBLEM_BYTES] = clean_share_emblem(
        bytes(design[0x5E98 : 0x5E98 + SHARE_EMBLEM_BYTES])
    )


def _validate_ac_build_tuple(
    names: bytes,
    design: bytes,
    tuning: Sequence[Tuple[int, bytes]],
) -> None:
    if len(names) != 192 or len(design) != SHARE_DESIGN_BYTES:
        raise SaveError("Invalid AC build buffer dimensions")
    if not (_check_utf16be_units(names, 0, 48) and _check_utf16be_units(names, 96, 48)):
        raise SaveError("Invalid AC UTF-16BE names")
    if len(tuning) > 4:
        raise SaveError("Too many tuning records")
    positions = set()
    records: Dict[int, bytes] = {}
    for pos, rec in tuning:
        if pos < 0 or pos >= 4 or pos in positions or len(rec) != SHARE_WORG_BYTES:
            raise SaveError("Duplicate/invalid UID position")
        positions.add(pos)
        uid = struct.unpack_from(">Q", rec, 8)[0]
        design_uid = struct.unpack_from(">Q", design, 0x80 + 8 * pos)[0]
        if uid == 0 or uid != design_uid:
            raise SaveError("Tuning UID mismatch")
        if uid in records and records[uid] != rec:
            raise SaveError("Conflicting tuning records")
        records[uid] = rec
        part_id = struct.unpack_from(">H", rec, 2)[0]
        design_part = struct.unpack_from(">H", design, 2 * SHARE_WEAPON_PARTS[pos])[0]
        if rec[0] != 10 or part_id == 0 or part_id != design_part:
            raise SaveError("Tuning category/part mismatch")
    for i in range(4):
        has_uid = struct.unpack_from(">Q", design, 0x80 + 8 * i)[0] != 0
        if has_uid != (i in positions):
            raise SaveError("Missing/orphan tuning record")


def _serialize_ac_build(
    names: bytes,
    design: bytes,
    tuning: Sequence[Tuple[int, bytes]],
) -> bytes:
    _validate_ac_build_tuple(names, design, tuning)
    d_clean = bytearray(design)
    _clean_design_emblems(d_clean)
    out = bytearray(names)
    out.extend(d_clean)
    out.append(len(tuning))
    for pos, rec in tuning:
        out.append(pos)
        out.extend(rec)
    return bytes(out)


def _parse_ac_build_payload(payload: bytes) -> Tuple[bytes, bytes, List[Tuple[int, bytes]]]:
    if len(payload) < SHARE_BUILD_BASE:
        raise SaveError("Truncated build")
    count = payload[SHARE_BUILD_BASE - 1]
    if count > 4 or len(payload) != SHARE_BUILD_BASE + count * (1 + SHARE_WORG_BYTES):
        raise SaveError("Invalid tuning payload length")
    names = payload[:192]
    design = bytearray(payload[192 : 192 + SHARE_DESIGN_BYTES])
    at = SHARE_BUILD_BASE
    tuning: List[Tuple[int, bytes]] = []
    for _ in range(count):
        pos = payload[at]
        at += 1
        rec = payload[at : at + SHARE_WORG_BYTES]
        at += SHARE_WORG_BYTES
        tuning.append((pos, rec))
    _validate_ac_build_tuple(names, bytes(design), tuning)
    _clean_design_emblems(design)
    return names, bytes(design), tuning


def check_acvd_gprog_bytes(buf: bytes) -> None:
    if len(buf) != ACVD_GPROG_SIZE:
        raise SaveError("Invalid Verdict Day GPROG size")
    if not any(buf):
        raise SaveError("Empty Verdict Day GPROG.DAT")
    if buf[0x0003] > 2:
        raise SaveError("Invalid Verdict Day save mode")
    m0, m1 = struct.unpack_from(">II", buf, 0x0014)
    if m0 > MONEY_MAX or m1 > MONEY_MAX:
        raise SaveError("Invalid Verdict Day money")
    ic0 = struct.unpack_from(">I", buf, 0x0950)[0]
    ic1 = struct.unpack_from(">I", buf, 0xC4EC)[0]
    if ic0 > 3000 or ic1 > 3000:
        raise SaveError("Invalid Verdict Day inventory count")
    u0 = struct.unpack_from(">I", buf, 0x122B0)[0]
    u1, u2 = struct.unpack_from(">II", buf, 0x142B4)
    if u0 > 2048 or u1 > 32 or u2 > 2048:
        raise SaveError("Invalid Verdict Day unlock counts")


def check_acvd_design_bytes(buf: bytes) -> None:
    if len(buf) != ACVD_DESIGN_SIZE:
        raise SaveError("Invalid Verdict Day DESIGN.DAT size")
    if not (_check_utf16be_units(buf, 0x0008, 48) and _check_utf16be_units(buf, 0x0068, 48)):
        raise SaveError("Invalid Verdict Day AC UTF-16BE names")
    if struct.unpack_from(">Q", buf, 0x00C8)[0] >= _CELL_RTC_MAX:
        raise SaveError("Invalid Verdict Day DESIGN.DAT timestamp")


def check_acvd_unac_chips_bytes(buf: bytes) -> None:
    if len(buf) != SHARE_UNAC_CHIPS_BYTES:
        raise SaveError("Invalid Verdict Day UNAC AI chip block size")
    if not any(buf):
        raise SaveError("Empty Verdict Day UNAC AI chip block")
    if struct.unpack_from(">I", buf, 0)[0] > 0xFFFF:
        raise SaveError("Invalid Verdict Day UNAC AI header")
    if not _check_utf16be_units(buf, 0x0010, 32):
        raise SaveError("Invalid Verdict Day UNAC AI chip-set UTF-16BE name")


def check_acvd_unac_bytes(buf: bytes) -> None:
    if len(buf) != SHARE_UNAC_BYTES:
        raise SaveError("Invalid Verdict Day UNAC (AI00x.DAT) size")
    if not any(buf):
        raise SaveError("Empty Verdict Day UNAC file")
    if not _check_utf16be_units(buf, 0x0018, 24):
        raise SaveError("Invalid Verdict Day UNAC category UTF-16BE string")
    if not (_check_utf16be_units(buf, 0x0050, 48) and _check_utf16be_units(buf, 0x00B0, 48)):
        raise SaveError("Invalid Verdict Day UNAC AC/pilot UTF-16BE names")
    if struct.unpack_from(">Q", buf, 0x0110)[0] >= _CELL_RTC_MAX:
        raise SaveError("Invalid Verdict Day UNAC timestamp")
    if struct.unpack_from(">I", buf, SHARE_UNAC_CHIPS_OFF)[0] > 0xFFFF:
        raise SaveError("Invalid Verdict Day UNAC AI header")
    if not _check_utf16be_units(buf, SHARE_UNAC_CHIPS_OFF + 0x10, 32):
        raise SaveError("Invalid Verdict Day UNAC AI chip-set UTF-16BE name")


def check_paint_dat_bytes(buf: bytes) -> None:
    if len(buf) != PAINT_DAT_SIZE or struct.unpack_from(">H", buf, 0)[0] != 0x190:
        raise SaveError("Invalid PAINT.DAT size/header")


def encode_emblem_share_code(emblem: bytes) -> str:
    return encode_share_envelope("OVEM", clean_share_emblem(emblem), 1)


def decode_emblem_share_code(code: str) -> bytes:
    payload, _ = decode_share_envelope(code, "OVEM", SHARE_EMBLEM_BYTES, SHARE_EMBLEM_BYTES, 1)
    return clean_share_emblem(payload)


def encode_unac_share_code(unac: bytes) -> str:
    check_acvd_unac_bytes(unac)
    return encode_share_envelope("OVUN", unac, 1)


def decode_unac_share_code(code: str) -> bytes:
    payload, _ = decode_share_envelope(code, "OVUN", SHARE_UNAC_BYTES, SHARE_UNAC_BYTES, 1)
    check_acvd_unac_bytes(payload)
    return payload


def encode_unac_chips_share_code(chips: bytes) -> str:
    check_acvd_unac_chips_bytes(chips)
    return encode_share_envelope("OVUC", chips, 1)


def decode_unac_chips_share_code(code: str) -> bytes:
    payload, _ = decode_share_envelope(
        code, "OVUC", SHARE_UNAC_CHIPS_BYTES, SHARE_UNAC_CHIPS_BYTES, 1
    )
    check_acvd_unac_chips_bytes(payload)
    return payload


def extract_unac_chips_bytes(unac: bytes) -> bytes:
    check_acvd_unac_bytes(unac)
    chips = unac[SHARE_UNAC_CHIPS_OFF:]
    check_acvd_unac_chips_bytes(chips)
    return chips


def apply_unac_chips_bytes(unac: bytes, chips: bytes) -> bytes:
    check_acvd_unac_bytes(unac)
    check_acvd_unac_chips_bytes(chips)
    work = bytearray(unac)
    work[SHARE_UNAC_CHIPS_OFF:] = chips
    out = bytes(work)
    check_acvd_unac_bytes(out)
    return out


def export_ac_build_bytes(container: bytes) -> str:
    if len(container) == ACVD_DESIGN_SIZE:
        check_acvd_design_bytes(container)
        names = container[ACVD_NAMES_OFF : ACVD_NAMES_OFF + 192]
        design = bytearray(container[ACVD_DESIGN_OFF : ACVD_DESIGN_OFF + SHARE_DESIGN_BYTES])
        design[0x78 : 0x78 + 40] = b"\x00" * 40
        _clean_design_emblems(design)
        return encode_share_envelope("OVAC", _serialize_ac_build(names, bytes(design), []), 2)
    if len(container) == SHARE_UNAC_BYTES:
        check_acvd_unac_bytes(container)
        names = container[ACVD_UNAC_NAMES_OFF : ACVD_UNAC_NAMES_OFF + 192]
        design = bytearray(container[ACVD_UNAC_DESIGN_OFF : ACVD_UNAC_DESIGN_OFF + SHARE_DESIGN_BYTES])
        design[0x78 : 0x78 + 40] = b"\x00" * 40
        _clean_design_emblems(design)
        return encode_share_envelope("OVAC", _serialize_ac_build(names, bytes(design), []), 2)
    if len(container) != GPROG_SIZE:
        raise SaveError("Not an ACV GPROG.DAT or Verdict Day DESIGN.DAT")
    errs = verify_gprog(container)
    if errs:
        raise SaveError("; ".join(errs))
    names = container[ACV_NAMES_OFF : ACV_NAMES_OFF + 192]
    design = bytearray(container[ACV_DESIGN_OFF : ACV_DESIGN_OFF + SHARE_DESIGN_BYTES])
    worg_cnt = struct.unpack_from(">I", container, WORG_COUNT_OFF)[0]
    normalized: Dict[int, int] = {}
    tuning: List[Tuple[int, bytes]] = []
    for i in range(4):
        uid = struct.unpack_from(">Q", container, ACV_DESIGN_OFF + 0x80 + 8 * i)[0]
        if uid == 0:
            continue
        found: Optional[bytes] = None
        for j in range(worg_cnt):
            rec_off = WORG_ENTRIES_OFF + j * SHARE_WORG_BYTES
            rec = container[rec_off : rec_off + SHARE_WORG_BYTES]
            if struct.unpack_from(">Q", rec, 8)[0] == uid:
                if found is not None:
                    raise SaveError("Duplicate source WORG UID")
                found = rec
        if found is None:
            raise SaveError("Equipped weapon UID missing from WORG")
        norm_uid = normalized.setdefault(uid, len(normalized) + 1)
        rec_ba = bytearray(found)
        struct.pack_into(">Q", rec_ba, 8, norm_uid)
        struct.pack_into(">Q", design, 0x80 + 8 * i, norm_uid)
        tuning.append((i, bytes(rec_ba)))
    _clean_design_emblems(design)
    return encode_share_envelope("OVAC", _serialize_ac_build(names, bytes(design), tuning), 1)


def import_ac_build_bytes(container: bytes, code: str) -> bytes:
    is_acvd = len(container) in (ACVD_DESIGN_SIZE, SHARE_UNAC_BYTES)
    if not is_acvd and code.startswith("OVAC2-"):
        raise SaveError("Verdict Day OVAC2 share codes cannot be imported into Armored Core V")
    ver = 2 if (is_acvd and code.startswith("OVAC2-")) else 1
    payload, _ = decode_share_envelope(code, "OVAC", SHARE_BUILD_BASE, SHARE_BUILD_MAX, ver)
    names, design_in, tuning = _parse_ac_build_payload(payload)
    if len(container) == ACVD_DESIGN_SIZE:
        check_acvd_design_bytes(container)
        if tuning:
            raise SaveError("Legacy ACV WORG weapon tuning records cannot be imported into Verdict Day DESIGN.DAT")
        work = bytearray(container)
        design = bytearray(design_in)
        design[0x78 : 0x78 + 40] = b"\x00" * 40
        work[ACVD_NAMES_OFF : ACVD_NAMES_OFF + 192] = names
        work[ACVD_DESIGN_OFF : ACVD_DESIGN_OFF + SHARE_DESIGN_BYTES] = design
        out = bytes(work)
        check_acvd_design_bytes(out)
        return out
    if len(container) == SHARE_UNAC_BYTES:
        check_acvd_unac_bytes(container)
        if tuning:
            raise SaveError("Legacy ACV WORG weapon tuning records cannot be imported into Verdict Day UNACs")
        work = bytearray(container)
        design = bytearray(design_in)
        design[0x78 : 0x78 + 40] = b"\x00" * 40
        work[ACVD_UNAC_NAMES_OFF : ACVD_UNAC_NAMES_OFF + 192] = names
        work[ACVD_UNAC_DESIGN_OFF : ACVD_UNAC_DESIGN_OFF + SHARE_DESIGN_BYTES] = design
        out = bytes(work)
        check_acvd_unac_bytes(out)
        return out
    if len(container) != GPROG_SIZE:
        raise SaveError("Not an ACV GPROG.DAT")
    errs = verify_gprog(container)
    if errs:
        raise SaveError("; ".join(errs))
    work = bytearray(container)
    design = bytearray(design_in)
    wc = struct.unpack_from(">I", container, WORG_COUNT_OFF)[0]
    ic = struct.unpack_from(">I", container, GARAGE_COUNT_OFF)[0]
    cap = struct.unpack_from(">I", container, GARAGE_CAPACITY_OFF)[0]
    cap = min(cap if cap else 1500, 1500)
    used = set()
    for i in range(wc):
        used.add(struct.unpack_from(">Q", container, WORG_ENTRIES_OFF + i * SHARE_WORG_BYTES + 8)[0])
    for i in range(ic):
        used.add(struct.unpack_from(">Q", container, GARAGE_ENTRIES_OFF + i * 16 + 8)[0])
    for i in range(4):
        used.add(struct.unpack_from(">Q", container, ACV_DESIGN_OFF + 0x80 + i * 8)[0])
    remap: Dict[int, int] = {}
    parts: Dict[int, int] = {}
    next_uid = 1
    for pos, rec in tuning:
        donor = struct.unpack_from(">Q", rec, 8)[0]
        part = struct.unpack_from(">H", design_in, 2 * SHARE_WEAPON_PARTS[pos])[0]
        if donor not in remap:
            if wc >= WORG_MAX_ENTRIES or ic >= cap:
                raise SaveError("Target tuning/inventory capacity exhausted")
            while next_uid in used:
                next_uid += 1
            uid = next_uid
            used.add(uid)
            remap[donor] = uid
            parts[donor] = part
            rec_ba = bytearray(rec)
            struct.pack_into(">Q", rec_ba, 8, uid)
            w_off = WORG_ENTRIES_OFF + wc * SHARE_WORG_BYTES
            work[w_off : w_off + SHARE_WORG_BYTES] = rec_ba
            wc += 1
            inv = bytearray(rec[:16])
            inv[1] |= 0xC0
            struct.pack_into(">Q", inv, 8, uid)
            i_off = GARAGE_ENTRIES_OFF + ic * 16
            work[i_off : i_off + 16] = inv
            ic += 1
        else:
            uid = remap[donor]
            if parts[donor] != part:
                raise SaveError("One tuned UID refers to different parts")
        struct.pack_into(">Q", design, 0x80 + 8 * pos, uid)
    inv_rows = [
        bytes(work[GARAGE_ENTRIES_OFF + i * 16 : GARAGE_ENTRIES_OFF + (i + 1) * 16])
        for i in range(ic)
    ]
    inv_rows.sort(
        key=lambda row: (
            row[0],
            struct.unpack_from(">H", row, 2)[0],
            struct.unpack_from(">Q", row, 8)[0],
        )
    )
    for i, row in enumerate(inv_rows):
        work[GARAGE_ENTRIES_OFF + i * 16 : GARAGE_ENTRIES_OFF + (i + 1) * 16] = row
    struct.pack_into(">I", work, WORG_COUNT_OFF, wc)
    struct.pack_into(">I", work, GARAGE_COUNT_OFF, ic)
    work[ACV_NAMES_OFF : ACV_NAMES_OFF + 192] = names
    work[ACV_DESIGN_OFF : ACV_DESIGN_OFF + SHARE_DESIGN_BYTES] = design
    work[ACV_SEC_NAMES_OFF : ACV_SEC_NAMES_OFF + 192] = names
    work[ACV_SEC_DESIGN_OFF : ACV_SEC_DESIGN_OFF + SHARE_DESIGN_BYTES] = design
    out = bytes(work)
    post_errs = verify_gprog(out)
    if post_errs:
        raise SaveError("; ".join(post_errs))
    return out


def _find_profile_gprog_clean(profile_dir: pathlib.Path) -> pathlib.Path:
    matches: List[pathlib.Path] = []
    for root, dirs, files in os.walk(profile_dir, followlinks=False):
        root_p = pathlib.Path(root)
        keep_dirs = []
        for d in dirs:
            lo = d.lower()
            if lo == "world_backups" or ".bak" in lo or ".tmp" in lo:
                continue
            if (root_p / d).is_symlink():
                raise SaveError(f"Symlink in profile: {root_p / d}")
            keep_dirs.append(d)
        dirs[:] = keep_dirs
        for fn in files:
            fp = root_p / fn
            lo = fn.lower()
            if ".bak" in lo or ".tmp" in lo:
                continue
            if fp.is_symlink():
                raise SaveError(f"Symlink in profile: {fp}")
            if lo == "gprog.dat":
                matches.append(fp)
    if not matches:
        raise SaveError(f"GPROG.DAT not found in profile: {profile_dir}")
    if len(matches) > 1:
        raise SaveError(f"Multiple GPROG.DAT files in profile: {profile_dir}")
    return matches[0]


def _resolve_workshop_file(target: pathlib.Path, kind: str, slot: int) -> Tuple[pathlib.Path, bool]:
    """Return (resolved_file_path, is_paint_dat)."""
    if target.is_symlink():
        raise SaveError(f"Refusing symlink target: {target}")
    if target.is_file():
        return target, (target.name.lower() == "paint.dat" or target.stat().st_size == PAINT_DAT_SIZE)
    if not target.is_dir():
        raise SaveError(f"Target not found: {target}")
    gprog = _find_profile_gprog_clean(target)
    gsz = gprog.stat().st_size
    if kind in ("unac", "unac-chips"):
        if slot < 0 or slot >= ACVD_UNAC_SLOT_COUNT:
            raise SaveError("UNAC slot out of range (expected 0..8)")
        if gsz != ACVD_GPROG_SIZE:
            raise SaveError("UNAC share codes require a Verdict Day save profile")
        unac = gprog.parent / f"AI{slot:03d}.DAT"
        if not unac.is_file() or unac.is_symlink():
            raise SaveError(f"AI{slot:03d}.DAT not found alongside Verdict Day GPROG.DAT")
        return unac, False
    if gsz == ACVD_GPROG_SIZE:
        check_acvd_gprog_bytes(gprog.read_bytes())
        design = gprog.parent / "DESIGN.DAT"
        if not design.is_file() or design.is_symlink():
            raise SaveError("DESIGN.DAT not found alongside Verdict Day GPROG.DAT")
        return design, False
    return gprog, False


def export_share_code(target: pathlib.Path, kind: str, slot: int = 0) -> str:
    file_path, is_paint = _resolve_workshop_file(target, kind, slot)
    raw = file_path.read_bytes()
    if kind == "ac":
        return export_ac_build_bytes(raw)
    if kind == "emblem":
        if is_paint:
            check_paint_dat_bytes(raw)
            if slot < 0 or slot >= 64:
                raise SaveError("Emblem slot must be 0..63")
            off = 0x218 + slot * 0x710
            return encode_emblem_share_code(raw[off : off + SHARE_EMBLEM_BYTES])
        if len(raw) == ACVD_DESIGN_SIZE:
            check_acvd_design_bytes(raw)
            return encode_emblem_share_code(raw[ACVD_EMBLEM_OFF : ACVD_EMBLEM_OFF + SHARE_EMBLEM_BYTES])
        if len(raw) == GPROG_SIZE:
            errs = verify_gprog(raw)
            if errs:
                raise SaveError("; ".join(errs))
            return encode_emblem_share_code(raw[ACV_EMBLEM_OFF : ACV_EMBLEM_OFF + SHARE_EMBLEM_BYTES])
        raise SaveError(f"Unsupported emblem container size: {len(raw)}")
    if kind == "unac":
        return encode_unac_share_code(raw)
    if kind == "unac-chips":
        return encode_unac_chips_share_code(extract_unac_chips_bytes(raw))
    raise SaveError(f"Unknown share-code kind: {kind!r}")


def import_share_code(
    target: pathlib.Path,
    code: str,
    slot: int = 0,
    backup: bool = True,
) -> Tuple[pathlib.Path, Optional[pathlib.Path], str]:
    clean_code = code.strip()
    if clean_code.startswith("OVEM1-"):
        emblem = decode_emblem_share_code(clean_code)
        file_path, is_paint = _resolve_workshop_file(target, "emblem", slot)
        original = file_path.read_bytes()
        work = bytearray(original)
        if is_paint:
            check_paint_dat_bytes(original)
            if slot < 0 or slot >= 64:
                raise SaveError("Emblem slot must be 0..63")
            off = 0x218 + slot * 0x710
            work[off : off + SHARE_EMBLEM_BYTES] = emblem
            summary = f"Imported OVEM1 128-layer emblem into PAINT.DAT slot {slot}"
        elif len(original) == ACVD_DESIGN_SIZE:
            check_acvd_design_bytes(original)
            work[ACVD_EMBLEM_OFF : ACVD_EMBLEM_OFF + SHARE_EMBLEM_BYTES] = emblem
            check_acvd_design_bytes(bytes(work))
            summary = "Imported OVEM1 equipped emblem into Verdict Day DESIGN.DAT"
        elif len(original) == GPROG_SIZE:
            errs = verify_gprog(original)
            if errs:
                raise SaveError("; ".join(errs))
            work[ACV_EMBLEM_OFF : ACV_EMBLEM_OFF + SHARE_EMBLEM_BYTES] = emblem
            work[ACV_SEC_EMBLEM_OFF : ACV_SEC_EMBLEM_OFF + SHARE_EMBLEM_BYTES] = emblem
            post = verify_gprog(bytes(work))
            if post:
                raise SaveError("; ".join(post))
            summary = "Imported OVEM1 equipped emblem into Armored Core V GPROG.DAT"
        else:
            raise SaveError(f"Unsupported emblem destination size: {len(original)}")
        modified = bytes(work)
    elif clean_code.startswith(("OVAC1-", "OVAC2-")):
        file_path, _ = _resolve_workshop_file(target, "ac", slot)
        original = file_path.read_bytes()
        modified = import_ac_build_bytes(original, clean_code)
        tag = "OVAC2" if clean_code.startswith("OVAC2-") else "OVAC1"
        summary = f"Imported {tag} AC schematic into {file_path.name}"
    elif clean_code.startswith("OVUN1-"):
        decoded_unac = decode_unac_share_code(clean_code)
        file_path, _ = _resolve_workshop_file(target, "unac", slot)
        original = file_path.read_bytes()
        modified = decoded_unac
        summary = f"Imported OVUN1 full UNAC build into {file_path.name}"
    elif clean_code.startswith("OVUC1-"):
        chips = decode_unac_chips_share_code(clean_code)
        file_path, _ = _resolve_workshop_file(target, "unac-chips", slot)
        original = file_path.read_bytes()
        modified = apply_unac_chips_bytes(original, chips)
        summary = f"Imported OVUC1 UNAC AI behavior chips into {file_path.name}"
    else:
        raise SaveError("Unrecognized share-code prefix (expected OVAC1-, OVAC2-, OVEM1-, OVUN1-, or OVUC1-)")

    bak_path = atomic_write_backup(file_path, original) if backup else None
    atomic_write_bytes(file_path, modified)
    return file_path, bak_path, summary


def inspect_share_code(code: str) -> Dict[str, object]:
    clean_code = code.strip()
    if clean_code.startswith("OVEM1-"):
        payload, meta = decode_share_envelope(clean_code, "OVEM", SHARE_EMBLEM_BYTES, SHARE_EMBLEM_BYTES, 1)
        em = clean_share_emblem(payload)
        return {
            **meta,
            "kind": "emblem",
            "prefix": "OVEM1",
            "active_layers": _emblem_layer_count(em),
        }
    if clean_code.startswith(("OVAC1-", "OVAC2-")):
        ver = 2 if clean_code.startswith("OVAC2-") else 1
        payload, meta = decode_share_envelope(clean_code, "OVAC", SHARE_BUILD_BASE, SHARE_BUILD_MAX, ver)
        names, design, tuning = _parse_ac_build_payload(payload)
        if ver == 2 and tuning:
            raise SaveError("Verdict Day OVAC2 share codes cannot carry ACV WORG tuning records")
        return {
            **meta,
            "kind": "ac_build",
            "prefix": f"OVAC{ver}",
            "title": "acvd" if ver == 2 else "acv",
            "ac_name": _decode_utf16be_fixed(names, 0, 96),
            "sub_name": _decode_utf16be_fixed(names, 96, 96),
            "part_ids": list(struct.unpack_from(">12H", design, 0)),
            "tuned_weapons": len(tuning),
            "equipped_emblem_layers": _emblem_layer_count(design[0x5E98 : 0x5E98 + SHARE_EMBLEM_BYTES]),
        }
    if clean_code.startswith("OVUN1-"):
        payload, meta = decode_share_envelope(clean_code, "OVUN", SHARE_UNAC_BYTES, SHARE_UNAC_BYTES, 1)
        check_acvd_unac_bytes(payload)
        return {
            **meta,
            "kind": "unac",
            "prefix": "OVUN1",
            "title": "acvd",
            "category_name": _decode_utf16be_fixed(payload, 0x0018, 48),
            "unac_name": _decode_utf16be_fixed(payload, ACVD_UNAC_NAMES_OFF, 96),
            "sub_name": _decode_utf16be_fixed(payload, ACVD_UNAC_NAMES_OFF + 96, 96),
            "ai_chip_set_name": _decode_utf16be_fixed(payload, SHARE_UNAC_CHIPS_OFF + 0x10, 64),
            "ai_schema_version": struct.unpack_from(">I", payload, SHARE_UNAC_CHIPS_OFF)[0],
            "part_ids": list(struct.unpack_from(">12H", payload, ACVD_UNAC_DESIGN_OFF)),
        }
    if clean_code.startswith("OVUC1-"):
        payload, meta = decode_share_envelope(
            clean_code, "OVUC", SHARE_UNAC_CHIPS_BYTES, SHARE_UNAC_CHIPS_BYTES, 1
        )
        check_acvd_unac_chips_bytes(payload)
        return {
            **meta,
            "kind": "unac_chips",
            "prefix": "OVUC1",
            "title": "acvd",
            "ai_chip_set_name": _decode_utf16be_fixed(payload, 0x0010, 64),
            "ai_schema_version": struct.unpack_from(">I", payload, 0)[0],
        }
    raise SaveError("Unrecognized share-code prefix (expected OVAC1-, OVAC2-, OVEM1-, OVUN1-, or OVUC1-)")


def _read_code_arg(args: argparse.Namespace) -> str:
    if args.code is not None:
        return args.code.strip()
    p = pathlib.Path(args.code_file)
    if not p.is_file():
        raise SaveError(f"Code file not found: {p}")
    return p.read_text(encoding="utf-8").strip()


def cmd_export_code(args: argparse.Namespace) -> int:
    code = export_share_code(pathlib.Path(args.target), args.kind, args.slot)
    if args.out:
        out_p = pathlib.Path(args.out)
        atomic_write_bytes(out_p, (code + "\n").encode("ascii"))
        print(f"Wrote      : {out_p} ({len(code)} chars)")
    else:
        print(code)
    return 0


def cmd_import_code(args: argparse.Namespace) -> int:
    code = _read_code_arg(args)
    dst, bak, summary = import_share_code(
        pathlib.Path(args.target),
        code,
        slot=args.slot,
        backup=not args.no_backup,
    )
    if bak is not None:
        print(f"Backup     : {bak}")
    print(f"Wrote      : {dst}")
    print(f"  - {summary}")
    return 0


def cmd_inspect_code(args: argparse.Namespace) -> int:
    code = _read_code_arg(args)
    info = inspect_share_code(code)
    if args.json:
        print(json.dumps(info, indent=2))
    else:
        for k, v in info.items():
            print(f"{k:22s}: {v}")
    return 0


def cmd_clone_profile(args: argparse.Namespace) -> int:
    validate_profile_name(args.name)
    if args.from_profile != "default":
        validate_profile_name(args.from_profile)

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    gamedata = pathlib.Path(args.gamedata) if args.gamedata else (repo_root / "gamedata")
    default_save = gamedata / "savedata"
    profiles_root = gamedata / "profiles"

    if profiles_root.is_symlink():
        raise SaveError(f"Refusing to use symlinked profiles directory: {profiles_root}")

    src_dir = default_save if args.from_profile == "default" else (profiles_root / args.from_profile)
    if args.from_profile != "default" and not _is_strictly_inside(src_dir, profiles_root):
        raise SaveError(f"Source profile escapes profiles root: {src_dir}")
    if not src_dir.is_dir() or src_dir.is_symlink():
        raise SaveError(f"Source profile not found: {src_dir}")

    profiles_root.mkdir(parents=True, exist_ok=True)
    dst_dir = profiles_root / args.name
    if not _is_strictly_inside(dst_dir, profiles_root):
        raise SaveError(f"Target profile escapes profiles root: {dst_dir}")
    if _paths_overlap(src_dir, dst_dir):
        raise SaveError(f"Refusing to clone profile onto itself or an overlapping path: {src_dir} -> {dst_dir}")
    if default_save.exists() and _paths_overlap(default_save, dst_dir):
        raise SaveError(f"Refusing to write into default savedata path: {dst_dir}")

    dst_exists = dst_dir.exists() or dst_dir.is_symlink()
    if dst_exists:
        if not args.force:
            raise SaveError(f"Target profile already exists: {dst_dir} (pass --force to replace)")
        if dst_dir.is_symlink() or not dst_dir.is_dir():
            raise SaveError(f"Refusing to replace non-directory or symlink: {dst_dir}")

    # Resolve/validate all edit flags BEFORE modifying any existing profile directory!
    kwargs, warnings = _resolve_edit_inputs(args)
    for w in warnings:
        print(f"WARNING: {w}", file=sys.stderr)

    # Stage full clone + verified edits in a temp sibling before replacing dst_dir!
    stage_dir = pathlib.Path(tempfile.mkdtemp(prefix=f".clone_{args.name}_", dir=str(profiles_root)))
    old_dir: Optional[pathlib.Path] = None
    try:
        shutil.rmtree(stage_dir)
        copied = _copy_profile_tree_no_symlinks(src_dir, stage_dir)
        gprog_path = find_gprog_in_profile(stage_dir)
        raw = gprog_path.read_bytes()
        edited, changes = apply_edits(raw, **kwargs)
        if changes:
            atomic_write_bytes(gprog_path, edited)

        if dst_exists:
            old_dir = pathlib.Path(tempfile.mkdtemp(prefix=f".old_{args.name}_", dir=str(profiles_root)))
            shutil.rmtree(old_dir)
            dst_dir.rename(old_dir)
            try:
                stage_dir.rename(dst_dir)
            except BaseException:
                # Roll back original profile if publish fails
                if old_dir.exists() and not dst_dir.exists():
                    old_dir.rename(dst_dir)
                raise
            shutil.rmtree(old_dir, ignore_errors=True)
            old_dir = None
        else:
            stage_dir.rename(dst_dir)
    except BaseException:
        if stage_dir.exists():
            shutil.rmtree(stage_dir, ignore_errors=True)
        raise

    print(f"Cloned     : {src_dir} -> {dst_dir} ({copied} files)")
    print(f"Save file  : {find_gprog_in_profile(dst_dir)}")
    if changes:
        for line in changes:
            print(f"  - {line}")
    else:
        print("  - (exact clone; no edits applied)")
    print(f"Launcher   : Open Save Profiles tab and select '{args.name}' (default save untouched).")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="OveredV clean-room save editor & Workshop share-code CLI (ACV & Verdict Day)"
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Display a summary of a GPROG.DAT save file")
    p_ins.add_argument("file", help="Path to GPROG.DAT")
    p_ins.add_argument("--json", action="store_true", help="Output machine-readable JSON")
    p_ins.set_defaults(func=cmd_inspect)

    p_ver = sub.add_parser("verify", help="Verify GPROG.DAT structure and invariants")
    p_ver.add_argument("file", help="Path to GPROG.DAT")
    p_ver.set_defaults(func=cmd_verify)

    p_ed = sub.add_parser("edit", help="Edit a GPROG.DAT save file")
    p_ed.add_argument("file", help="Input GPROG.DAT path")
    p_ed.add_argument("--out", type=str, default=None, help="Output path (leaves input untouched)")
    p_ed.add_argument("--in-place", action="store_true", help="Edit in place (writes automatic .bak backup)")
    p_ed.add_argument("--no-backup", action="store_true", help="Skip .bak backup when using --in-place")
    _add_edit_flags(p_ed)
    p_ed.set_defaults(func=cmd_edit)

    p_cl = sub.add_parser(
        "clone-profile",
        help="Clone a save profile into gamedata/profiles/<name>/ and apply edits (leaves default save untouched)",
    )
    p_cl.add_argument("--name", required=True, help="New profile name (1-32 ASCII letters, digits, '_' or '-')")
    p_cl.add_argument("--from", dest="from_profile", default="default",
                      help="Source profile ('default' or existing name under gamedata/profiles/)")
    p_cl.add_argument("--gamedata", type=str, default=None, help="Path to gamedata/ root (default: <repo>/gamedata)")
    p_cl.add_argument("--force", action="store_true", help="Replace existing target profile")
    _add_edit_flags(p_cl)
    p_cl.set_defaults(func=cmd_clone_profile)

    p_ex = sub.add_parser(
        "export-code",
        help="Export an OVAC1/OVAC2 schematic, OVEM1 128-layer emblem, OVUN1 UNAC, or OVUC1 UNAC AI chip share code",
    )
    p_ex.add_argument("target", help="Path to profile directory or save file (GPROG.DAT, DESIGN.DAT, PAINT.DAT, AI00x.DAT)")
    p_ex.add_argument(
        "--kind",
        choices=("ac", "emblem", "unac", "unac-chips"),
        required=True,
        help="Share-code payload type to export",
    )
    p_ex.add_argument("--slot", type=int, default=0, help="PAINT.DAT emblem slot (0..63) or UNAC slot (0..8)")
    p_ex.add_argument("--out", type=str, default=None, help="Write share code to file instead of stdout")
    p_ex.set_defaults(func=cmd_export_code)

    p_im = sub.add_parser(
        "import-code",
        help="Import an OVAC1/OVAC2, OVEM1, OVUN1, or OVUC1 share code into a profile or save file (with automatic .bak)",
    )
    p_im.add_argument("target", help="Path to profile directory or save file (GPROG.DAT, DESIGN.DAT, PAINT.DAT, AI00x.DAT)")
    p_im_grp = p_im.add_mutually_exclusive_group(required=True)
    p_im_grp.add_argument("--code", type=str, default=None, help="Share code string (OVAC1-..., OVAC2-..., OVEM1-..., OVUN1-..., OVUC1-...)")
    p_im_grp.add_argument("--code-file", type=str, default=None, help="Path to text file containing a share code")
    p_im.add_argument("--slot", type=int, default=0, help="PAINT.DAT emblem slot (0..63) or UNAC slot (0..8)")
    p_im.add_argument("--no-backup", action="store_true", help="Skip creating .bak backup before writing")
    p_im.set_defaults(func=cmd_import_code)

    p_ic = sub.add_parser(
        "inspect-code",
        help="Validate and inspect any OVAC1/OVAC2/OVEM1/OVUN1/OVUC1 Workshop share code",
    )
    p_ic_grp = p_ic.add_mutually_exclusive_group(required=True)
    p_ic_grp.add_argument("--code", type=str, default=None, help="Share code string")
    p_ic_grp.add_argument("--code-file", type=str, default=None, help="Path to text file containing a share code")
    p_ic.add_argument("--json", action="store_true", help="Output machine-readable JSON")
    p_ic.set_defaults(func=cmd_inspect_code)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (SaveError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
