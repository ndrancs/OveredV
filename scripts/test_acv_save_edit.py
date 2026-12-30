#!/usr/bin/env python3
"""Unit tests for scripts/acv_save_edit.py (zero external dependencies)."""

from __future__ import annotations

import datetime
import hashlib
import json
import os
import pathlib
import struct
import sys
import tempfile
import unittest

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

import acv_save_edit as se


def make_synthetic_gprog() -> bytes:
    """Build a minimal structurally valid 0x38510 GPROG.DAT fixture."""
    buf = bytearray(se.GPROG_SIZE)

    # Fill all 160 mission slots as empty (0xFFFF, rank 0xFF)
    for i in range(se.MISSION_SLOTS):
        off = se.MISSION_OFF + i * se.MISSION_STRIDE
        struct.pack_into(">H", buf, off, se.MISSION_EMPTY_ID)
        buf[off + 2] = se.MISSION_RANK_UNCLEARED

    # Slot 0: cleared Order 4000 with rank 0x06
    off0 = se.MISSION_OFF
    struct.pack_into(">H", buf, off0, 4000)
    buf[off0 + 2] = 0x06
    buf[off0 + 0x0F] = 0x02
    buf[off0 + 0x10] = 0x01

    # Slot 1: attempted (uncleared) Order 4001
    off1 = se.MISSION_OFF + se.MISSION_STRIDE
    struct.pack_into(">H", buf, off1, 4001)
    buf[off1 + 2] = se.MISSION_RANK_UNCLEARED

    # Emblems: 3 entries (1 owned, 2 locked)
    struct.pack_into(">I", buf, se.EMBLEM_COUNT_OFF, 3)
    struct.pack_into(">HBB", buf, se.EMBLEM_ENTRIES_OFF + 0, 1, 1, 0)
    struct.pack_into(">HBB", buf, se.EMBLEM_ENTRIES_OFF + 4, 2, 2, 0)
    struct.pack_into(">HBB", buf, se.EMBLEM_ENTRIES_OFF + 8, 3, 2, 0)

    # Workshop: 2 themes (1 equipped=4, 1 locked=2) + 2 props (both locked=2)
    struct.pack_into(">II", buf, se.WORKSHOP_C1_OFF, 2, 2)
    struct.pack_into(">HBB", buf, se.WORKSHOP_T1_OFF + 0, 1, 4, 0)
    struct.pack_into(">HBB", buf, se.WORKSHOP_T1_OFF + 4, 2, 2, 0)
    struct.pack_into(">HBB", buf, se.WORKSHOP_T2_OFF + 0, 0, 2, 0)
    struct.pack_into(">HBB", buf, se.WORKSHOP_T2_OFF + 4, 1, 2, 0)

    # WORG container header
    buf[se.WORG_OFF : se.WORG_OFF + 4] = se.WORG_MAGIC
    struct.pack_into(">II", buf, se.WORG_OFF + 4, se.WORG_VERSION, 0)

    # Greeting & Pilot Name
    buf[se.GREETING_OFF : se.GREETING_OFF + se.GREETING_BYTES] = (
        se._encode_utf16be_fixed("Hello", se.GREETING_BYTES, "Greeting", True)
    )
    buf[se.PILOT_NAME_OFF : se.PILOT_NAME_OFF + se.PILOT_NAME_BYTES] = (
        se._encode_utf16be_fixed("Raven", se.PILOT_NAME_BYTES, "Pilot name", False)
    )

    # Money, Playtime, Garage capacity
    struct.pack_into(">I", buf, se.MONEY_OFF, 50_000)
    struct.pack_into(">f", buf, se.PLAYTIME_OFF, 123.5)
    struct.pack_into(">I", buf, se.GARAGE_CAPACITY_OFF, 800)

    # Team Lv 2 (EXP 410, floor 400, next 600)
    struct.pack_into(">I", buf, se.TEAM_TOTAL_EXP_OFF, 410)
    struct.pack_into(">I", buf, se.TEAM_CUR_EXP_OFF, 410)
    struct.pack_into(">I", buf, se.TEAM_LEVEL_OFF, 2)
    struct.pack_into(">I", buf, se.TEAM_FLOOR_EXP_OFF, 400)
    struct.pack_into(">I", buf, se.TEAM_NEXT_EXP_OFF, 600)

    # Timestamp
    buf[se.TIMESTAMP_OFF : se.TIMESTAMP_OFF + 8] = se.encode_timestamp(
        datetime.datetime(2026, 12, 3, 8, 0, 17, 635_000)
    )
    return bytes(buf)


def build_synthetic_param(rows: list[tuple[int, bytes]]) -> bytes:
    """Build a minimal FromSoft PARAM big-endian binary table."""
    nrows = len(rows)
    data_off = 0x30 + nrows * 12
    hdr = struct.pack(">IHHHH", data_off, data_off, 0, 0, nrows) + b"\x00" * (0x30 - 12)
    table = bytearray()
    payload = bytearray()
    for rid, rbytes in rows:
        roff = data_off + len(payload)
        table += struct.pack(">III", rid, roff, 0)
        payload += rbytes
    return hdr + bytes(table) + bytes(payload)


class TestAcvSaveEdit(unittest.TestCase):
    def test_verify_and_inspect_valid_fixture(self) -> None:
        raw = make_synthetic_gprog()
        self.assertEqual(se.verify_gprog(raw), [])
        info = se.inspect_gprog(raw)
        self.assertTrue(info["valid"])
        self.assertEqual(info["pilot_name"], "Raven")
        self.assertEqual(info["greeting"], "Hello")
        self.assertEqual(info["money_au"], 50_000)
        self.assertEqual(info["team_level"], 2)
        self.assertEqual(info["missions_cleared"], 1)
        self.assertEqual(info["missions_recorded"], 2)
        self.assertEqual(info["emblems_owned"], 1)
        self.assertEqual(info["emblems_total"], 3)
        self.assertEqual(info["workshop_themes_owned"], 1)
        self.assertEqual(info["workshop_props_owned"], 0)
        self.assertEqual(info["timestamp"], "2026-12-03 08:00:17.635")

    def test_verify_detects_corruption(self) -> None:
        self.assertTrue(se.verify_gprog(b"short"))

        raw = bytearray(make_synthetic_gprog())
        raw[se.WORG_OFF : se.WORG_OFF + 4] = b"NOPE"
        errs = se.verify_gprog(bytes(raw))
        self.assertTrue(any("WORG magic" in e for e in errs))

        raw = bytearray(make_synthetic_gprog())
        struct.pack_into(">I", raw, se.GARAGE_COUNT_OFF, 801)
        errs = se.verify_gprog(bytes(raw))
        self.assertTrue(any("capacity" in e for e in errs))

        raw = bytearray(make_synthetic_gprog())
        raw[se.PILOT_NAME_OFF : se.PILOT_NAME_OFF + se.PILOT_NAME_BYTES] = b"\x00A" * 32
        errs = se.verify_gprog(bytes(raw))
        self.assertTrue(any("NUL terminator" in e for e in errs))

    def test_timestamp_roundtrip(self) -> None:
        dt = datetime.datetime(2026, 12, 3, 23, 59, 58, 987_000)
        raw = bytearray(make_synthetic_gprog())
        raw[se.TIMESTAMP_OFF : se.TIMESTAMP_OFF + 8] = se.encode_timestamp(dt)
        ts = se.decode_timestamp(bytes(raw))
        self.assertEqual(
            (ts["year"], ts["month"], ts["day"], ts["hour"], ts["minute"], ts["second"], ts["ms"]),
            (2026, 12, 3, 23, 59, 58, 987),
        )

    def test_team_level_exp_curve(self) -> None:
        self.assertEqual(se.exp_for_team_level(1), (200, 400))
        self.assertEqual(se.exp_for_team_level(2), (400, 600))
        self.assertEqual(se.exp_for_team_level(50), (35_200, 38_200))
        self.assertEqual(se.exp_for_team_level(100), (307_700, 315_700))
        with self.assertRaises(se.SaveError):
            se.exp_for_team_level(122)
        # With external table, > 121 succeeds
        fake_tbl = {150: 800_000, 151: 815_000}
        self.assertEqual(se.exp_for_team_level(150, fake_tbl), (800_000, 815_000))

    def test_apply_edits_full_and_idempotent(self) -> None:
        raw = bytearray(make_synthetic_gprog())
        # Pre-seed 1 tuned weapon (uid=10001) + 1 seen-only untuned part (flags=0x80)
        struct.pack_into(">I", raw, se.GARAGE_COUNT_OFF, 2)
        struct.pack_into(">BBHIQ", raw, se.GARAGE_ENTRIES_OFF + 0, 10, 0xC0, 1610, 0, 10001)
        struct.pack_into(">BBHIQ", raw, se.GARAGE_ENTRIES_OFF + 16, 0, 0x80, 120, 0, 0)

        fixed_now = datetime.datetime(2026, 12, 3, 10, 15, 30, 500_000)
        edited, changes = se.apply_edits(
            bytes(raw),
            money=99_999_999,
            team_level=50,
            pilot_name="NineBall",
            greeting="Target verified.",
            own_parts=[(0, 120), (0, 220), (9, 110), (10, 1610), (14, 310)],
            unlock_missions=[0, 1, 4000, 4001, 4003],
            unlock_emblems=True,
            unlock_workshop=True,
            now=fixed_now,
        )
        self.assertEqual(se.verify_gprog(edited), [])
        self.assertTrue(len(changes) >= 7)

        info = se.inspect_gprog(edited)
        self.assertEqual(info["money_au"], 99_999_999)
        self.assertEqual(info["team_level"], 50)
        self.assertEqual(info["team_exp_current"], 35_200)
        self.assertEqual(info["team_exp_next"], 38_200)
        self.assertTrue(info["all_shop_parts_unlocked"])
        self.assertEqual(info["pilot_name"], "NineBall")
        self.assertEqual(info["greeting"], "Target verified.")
        self.assertEqual(info["timestamp"], "2026-12-03 10:15:30.500")

        # 6 garage entries: (0,120,0), (0,220,0), (9,110,0), (10,1610,0), (10,1610,10001), (14,310,0)
        self.assertEqual(info["garage_entries"], 6)
        self.assertEqual(info["garage_owned"], 6)
        entries = [
            struct.unpack_from(">BBHIQ", edited, se.GARAGE_ENTRIES_OFF + i * 16)
            for i in range(6)
        ]
        self.assertEqual(
            [(c, fl, p, uid) for c, fl, p, _, uid in entries],
            [
                (0, 0xC0, 120, 0),
                (0, 0xC0, 220, 0),
                (9, 0xC0, 110, 0),
                (10, 0xC0, 1610, 0),
                (10, 0xC0, 1610, 10001),
                (14, 0xC0, 310, 0),
            ],
        )

        # Missions: 5 recorded, all 5 cleared (2 Story + 3 Order)
        self.assertEqual(info["missions_recorded"], 5)
        self.assertEqual(info["missions_cleared"], 5)
        self.assertEqual(info["story_cleared"], 2)
        self.assertEqual(info["order_cleared"], 3)

        # Emblems & Workshop: all owned, equipped theme state=4 preserved!
        self.assertEqual(info["emblems_owned"], 3)
        self.assertEqual(info["workshop_themes_owned"], 2)
        self.assertEqual(info["workshop_props_owned"], 2)
        self.assertEqual(edited[se.WORKSHOP_T1_OFF + 2], 4)
        self.assertEqual(edited[se.WORKSHOP_T1_OFF + 6], 1)

        # Idempotent second pass produces identical bytes with same timestamp
        edited2, _ = se.apply_edits(
            edited,
            money=99_999_999,
            team_level=50,
            pilot_name="NineBall",
            greeting="Target verified.",
            own_parts=[(0, 120), (0, 220), (9, 110), (10, 1610), (14, 310)],
            unlock_missions=[0, 1, 4000, 4001, 4003],
            unlock_emblems=True,
            unlock_workshop=True,
            now=fixed_now,
        )
        self.assertEqual(edited, edited2)

    def test_string_and_bounds_validation(self) -> None:
        raw = make_synthetic_gprog()
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, money=-1)
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, money=se.MONEY_MAX + 1)
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, pilot_name="")
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, pilot_name="A" * 32)
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, pilot_name="Bad\x00Name")
        with self.assertRaises(se.SaveError):
            se.apply_edits(raw, pilot_name="Emoji\U0001F680")
        # Empty greeting IS allowed
        edited, _ = se.apply_edits(raw, greeting="")
        self.assertEqual(se.inspect_gprog(edited)["greeting"], "")

    def test_param_parsers(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pdir = pathlib.Path(td)
            shop_bin = build_synthetic_param([
                (0, struct.pack(">HBBHH", 0, 0, 0, 120, 0)),    # Head -> cat 0
                (1, struct.pack(">HBBHH", 0, 2, 0, 225, 0)),    # Double-shoulder Arm 225 -> (2, 5220)
                (2, struct.pack(">HBBHH", 50, 10, 0, 1610, 0)), # Arm Unit -> cat 10
                (3, struct.pack(">HBBHH", 50, 10, 0, 1610, 0)), # duplicate
                (4, struct.pack(">HBBHH", 0, 12, 0, 310, 0)),   # Shoulder Unit -> GPROG cat 14
                (5, struct.pack(">HBBHH", 0, 13, 0, 110, 0)),   # Recon Unit -> GPROG cat 9
            ])
            (pdir / "offlineshoplineup.bin").write_bytes(shop_bin)
            self.assertEqual(
                se.load_shop_lineup(pdir),
                [(0, 120), (2, 5220), (9, 110), (10, 1610), (14, 310)],
            )

            def mrow(mtype: int, area: int, f2: int, req: int, u4: int) -> bytes:
                return struct.pack(">BBBBI", mtype, area, f2, req, u4) + b"\x00" * (0x60 - 8)

            miss_bin = build_synthetic_param([
                (0, mrow(0, 7, 0, 0, 107)),          # Story 00 -> keep
                (4, mrow(0, 0, 0, 255, 0xFFFFFFFF)), # Deleted Ch04 -> skip
                (11, mrow(0, 0, 0, 255, 107)),       # ChapterEX -> skip
                (2000, mrow(2, 6, 0, 5, 106)),       # Arena Order -> keep
                (4000, mrow(5, 5, 0, 255, 105)),     # Order 01 -> keep
                (4006, mrow(5, 0, 0, 255, 100)),     # Tutorial -> skip
                (4048, mrow(5, 0, 0, 255, 105)),     # Famitsu event -> skip
                (4001, mrow(5, 7, 0, 1, 107)),       # Order 02 -> keep
            ])
            (pdir / "missionmenudataparam.bin").write_bytes(miss_bin)
            self.assertEqual(se.load_playable_missions(pdir), [0, 2000, 4000, 4001])

            exp_bin = build_synthetic_param([
                (150, struct.pack(">I", 750_000)),
                (151, struct.pack(">I", 765_000)),
            ])
            (pdir / "offlineexp2teamlv.bin").write_bytes(exp_bin)
            tbl = se.load_team_level_exp_table(pdir)
            self.assertEqual(se.exp_for_team_level(150, tbl), (750_000, 765_000))

            # Synthetic acvparts.bin with 1 Head + 3 Overed Weapons (110 playable, 113 boss, 9120 boss)
            counts = [0] * 14
            counts[0] = 1
            counts[11] = 3
            ab = bytearray(se.ACVPARTS_HEADER_SIZE)
            struct.pack_into(">14H", ab, 4, *counts)
            ab += bytearray(se.ACVPARTS_STRIDES[0])  # 1 Head
            for ow_pid in (110, 113, 9120):
                rec = bytearray(se.ACVPARTS_STRIDES[11])
                struct.pack_into(">HH", rec, 0, ow_pid, ow_pid)
                ab += rec
            (pdir / "acvparts.bin").write_bytes(bytes(ab))
            self.assertEqual(se.load_overed_weapons(pdir), [(12, 110)])

    def test_profile_name_validation(self) -> None:
        for ok in ("MP_Ready", "test-1", "a", "A" * 32):
            se.validate_profile_name(ok)
        for bad in ("", "default", "DEFAULT", "con", "COM1", "lpt9", "../escape", "a/b", "-lead", "bad space", "A" * 33):
            with self.assertRaises(se.SaveError, msg=f"should reject {bad!r}"):
                se.validate_profile_name(bad)

    def test_cli_edit_backup_and_clone_profile_isolation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            gd = root / "gamedata"
            save_slot = gd / "savedata/BLUS30516GAMEDAT0C8"
            save_slot.mkdir(parents=True)
            gprog = save_slot / "GPROG.DAT"
            raw = make_synthetic_gprog()
            gprog.write_bytes(raw)
            (save_slot / "PARAM.SFO").write_bytes(b"PSF\x00test")
            # Put a symlink inside savedata to confirm clone skips symlinks safely
            secret = root / "outside.txt"
            secret.write_text("do-not-copy")
            os.symlink(secret, save_slot / "link.txt")

            orig_hash = hashlib.sha256(gprog.read_bytes()).hexdigest()

            # Synthetic param dir for full --mp-ready test
            pdir = root / "param"
            pdir.mkdir()
            (pdir / "offlineshoplineup.bin").write_bytes(build_synthetic_param([
                (0, struct.pack(">HBBHH", 0, 0, 0, 120, 0)),
                (1, struct.pack(">HBBHH", 50, 10, 0, 1610, 0)),
            ]))
            (pdir / "missionmenudataparam.bin").write_bytes(build_synthetic_param([
                (0, struct.pack(">BBBBI", 0, 7, 0, 0, 107) + b"\x00" * 88),
                (4000, struct.pack(">BBBBI", 5, 5, 0, 255, 105) + b"\x00" * 88),
            ]))

            # 1) clone-profile --mp-ready
            rc = se.main([
                "clone-profile",
                "--name", "MP_Test",
                "--gamedata", str(gd),
                "--param-dir", str(pdir),
                "--mp-ready",
            ])
            self.assertEqual(rc, 0)
            # Default save MUST remain byte-for-byte untouched!
            self.assertEqual(hashlib.sha256(gprog.read_bytes()).hexdigest(), orig_hash)

            cloned_dir = gd / "profiles/MP_Test/BLUS30516GAMEDAT0C8"
            cloned_gprog = cloned_dir / "GPROG.DAT"
            self.assertTrue(cloned_gprog.is_file())
            self.assertTrue((cloned_dir / "PARAM.SFO").is_file())
            self.assertFalse((cloned_dir / "link.txt").exists())

            info = se.inspect_gprog(cloned_gprog.read_bytes())
            self.assertTrue(info["valid"])
            self.assertEqual(info["money_au"], 99_999_999)
            self.assertEqual(info["team_level"], 50)
            self.assertEqual(info["garage_owned"], 2)
            self.assertEqual(info["missions_cleared"], 2)

            # 2) Refuses overwrite without --force
            rc_dup = se.main([
                "clone-profile", "--name", "MP_Test", "--gamedata", str(gd), "--money", "1234",
            ])
            self.assertEqual(rc_dup, 1)

            # 3) edit --in-place creates non-clobbering .bak backups
            rc_ed1 = se.main(["edit", str(cloned_gprog), "--in-place", "--money", "12345"])
            self.assertEqual(rc_ed1, 0)
            bak1 = cloned_dir / "GPROG.DAT.bak"
            self.assertTrue(bak1.is_file())
            self.assertEqual(se.inspect_gprog(bak1.read_bytes())["money_au"], 99_999_999)
            self.assertEqual(se.inspect_gprog(cloned_gprog.read_bytes())["money_au"], 12345)

            rc_ed2 = se.main(["edit", str(cloned_gprog), "--in-place", "--money", "67890"])
            self.assertEqual(rc_ed2, 0)
            # Original .bak preserved; second timestamped .bak.* created!
            self.assertEqual(se.inspect_gprog(bak1.read_bytes())["money_au"], 99_999_999)
            baks = sorted(cloned_dir.glob("GPROG.DAT.bak*"))
            self.assertEqual(len(baks), 2)

            # 4) inspect --json & verify
            rc_ver = se.main(["verify", str(cloned_gprog)])
            self.assertEqual(rc_ver, 0)

    def test_codex_audit_regressions(self) -> None:
        # 1) Unpaired UTF-16BE surrogate rejected in both verify and encode
        raw = bytearray(make_synthetic_gprog())
        raw[se.PILOT_NAME_OFF : se.PILOT_NAME_OFF + 4] = b"\xd8\x00\x00\x00"
        errs = se.verify_gprog(bytes(raw))
        self.assertTrue(any("invalid UTF-16BE" in e for e in errs))
        with self.assertRaises(se.SaveError):
            se.apply_edits(make_synthetic_gprog(), pilot_name="Bad\ud800Name")

        # 2) Non-finite playtime (NaN / Inf) rejected by verify and handled safely by inspect/CLI
        raw_nan = bytearray(make_synthetic_gprog())
        struct.pack_into(">f", raw_nan, se.PLAYTIME_OFF, float("nan"))
        errs_nan = se.verify_gprog(bytes(raw_nan))
        self.assertTrue(any("playtime" in e for e in errs_nan))
        info_nan = se.inspect_gprog(bytes(raw_nan))
        self.assertIsNone(info_nan["playtime_seconds"])
        self.assertIn("invalid", se._format_playtime(info_nan["playtime_seconds"]))

        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            nan_path = root / "nan.dat"
            nan_path.write_bytes(bytes(raw_nan))
            # CLI inspect returns 1 (invalid) cleanly without crashing on int(NaN)
            self.assertEqual(se.main(["inspect", str(nan_path)]), 1)

            # 3) Malformed PARAM row offsets (header overlap & out-of-bounds) raise SaveError
            pdir = root / "bad_param"
            pdir.mkdir()
            # Row 0 points into header (offset 0x00) with no payload bytes
            bad_shop = struct.pack(">IHHHH", 0x3C, 0x3C, 0, 0, 1) + b"\x00" * (0x30 - 12)
            bad_shop += struct.pack(">III", 0, 0x00, 0)
            (pdir / "offlineshoplineup.bin").write_bytes(bad_shop)
            with self.assertRaises(se.SaveError):
                se.load_shop_lineup(pdir)

            # Row 0 points past EOF
            bad_shop2 = struct.pack(">IHHHH", 0x3C, 0x3C, 0, 0, 1) + b"\x00" * (0x30 - 12)
            bad_shop2 += struct.pack(">III", 0, 0x3C, 0) + b"\x00" * 4  # only 4B < 8B needed
            (pdir / "offlineshoplineup.bin").write_bytes(bad_shop2)
            with self.assertRaises(se.SaveError):
                se.load_shop_lineup(pdir)

            # 4) clone-profile --force preserves existing profile on invalid edit & rejects self-clone
            gd = root / "gd"
            slot = gd / "savedata/BLUS30516GAMEDAT0C8"
            slot.mkdir(parents=True)
            (slot / "GPROG.DAT").write_bytes(make_synthetic_gprog())
            self.assertEqual(
                se.main(["clone-profile", "--name", "KeepMe", "--gamedata", str(gd), "--money", "77777"]),
                0,
            )
            keep_gp = gd / "profiles/KeepMe/BLUS30516GAMEDAT0C8/GPROG.DAT"
            keep_hash = hashlib.sha256(keep_gp.read_bytes()).hexdigest()

            # Invalid edit option with --force MUST NOT delete KeepMe!
            self.assertEqual(
                se.main(["clone-profile", "--name", "KeepMe", "--gamedata", str(gd), "--force", "--money", "-5"]),
                1,
            )
            self.assertTrue(keep_gp.is_file())
            self.assertEqual(hashlib.sha256(keep_gp.read_bytes()).hexdigest(), keep_hash)

            # Self-clone (--from KeepMe --name KeepMe --force) MUST fail without deleting KeepMe!
            self.assertEqual(
                se.main(["clone-profile", "--from", "KeepMe", "--name", "KeepMe", "--gamedata", str(gd), "--force", "--money", "999"]),
                1,
            )
            self.assertTrue(keep_gp.is_file())
            self.assertEqual(hashlib.sha256(keep_gp.read_bytes()).hexdigest(), keep_hash)

            # Valid --force replacement succeeds atomically
            self.assertEqual(
                se.main(["clone-profile", "--name", "KeepMe", "--gamedata", str(gd), "--force", "--money", "88888"]),
                0,
            )
            self.assertEqual(se.inspect_gprog(keep_gp.read_bytes())["money_au"], 88888)

            # 5) Symlinked profiles root is rejected
            gd2 = root / "gd2"
            (gd2 / "savedata/BLUS30516GAMEDAT0C8").mkdir(parents=True)
            (gd2 / "savedata/BLUS30516GAMEDAT0C8/GPROG.DAT").write_bytes(make_synthetic_gprog())
            os.symlink(gd2 / "savedata", gd2 / "profiles")
            self.assertEqual(
                se.main(["clone-profile", "--name", "BadLink", "--gamedata", str(gd2), "--money", "100"]),
                1,
            )

            # 6) OSError (e.g. writing output into a path that is an existing directory) returns 1 cleanly
            out_is_dir = root / "dir_target"
            out_is_dir.mkdir()
            self.assertEqual(
                se.main(["edit", str(keep_gp), "--out", str(out_is_dir), "--money", "100"]),
                1,
            )

    def test_workshop_share_codes_and_unac_chips_fuzz(self) -> None:
        """Verify OVAC1, OVAC2, OVEM1, OVUN1, and OVUC1 round-trips, CLI commands & binary fuzzing (#58)."""
        import random

        rng = random.Random(58058)
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)

            # 1) ACV profile with tuned WORG weapon + custom 128-layer emblem (OVAC1 + OVEM1)
            acv_prof = root / "acv_src/BLUS30516GAMEDAT0C8"
            acv_prof.mkdir(parents=True)
            gp = bytearray(make_synthetic_gprog())
            gp[0x1D098 : 0x1D098 + 8] = "Vanguard".encode("utf-16-be")[:8]
            struct.pack_into(">I", gp, se.WORG_COUNT_OFF, 1)
            wrec = bytearray(se.SHARE_WORG_BYTES)
            wrec[0] = 10
            wrec[1] = 0xC0
            struct.pack_into(">H", wrec, 2, 1610)
            struct.pack_into(">Q", wrec, 8, 777)
            for k in range(16, se.SHARE_WORG_BYTES):
                wrec[k] = k ^ 0x5A
            gp[se.WORG_ENTRIES_OFF : se.WORG_ENTRIES_OFF + se.SHARE_WORG_BYTES] = wrec
            struct.pack_into(">H", gp, se.ACV_DESIGN_OFF + 2 * 11, 1610)
            struct.pack_into(">Q", gp, se.ACV_DESIGN_OFF + 0x80, 777)
            # Populate 2 layers in equipped emblem
            struct.pack_into(">H", gp, se.ACV_EMBLEM_OFF + 0xC + 6, 42)
            struct.pack_into(">H", gp, se.ACV_EMBLEM_OFF + 0xC + 14 + 6, 99)
            (acv_prof / "GPROG.DAT").write_bytes(bytes(gp))

            ovac1 = se.export_share_code(acv_prof.parent, "ac")
            self.assertTrue(ovac1.startswith("OVAC1-"))
            info_ac1 = se.inspect_share_code(ovac1)
            self.assertEqual(info_ac1["ac_name"], "Vang")
            self.assertEqual(info_ac1["tuned_weapons"], 1)
            self.assertEqual(info_ac1["equipped_emblem_layers"], 2)

            ovem1 = se.export_share_code(acv_prof.parent, "emblem")
            self.assertTrue(ovem1.startswith("OVEM1-"))
            self.assertEqual(se.inspect_share_code(ovem1)["active_layers"], 2)

            acv_dst = root / "acv_dst/BLUS30516GAMEDAT0C8"
            acv_dst.mkdir(parents=True)
            (acv_dst / "GPROG.DAT").write_bytes(make_synthetic_gprog())
            code_file = root / "ovac1.txt"
            self.assertEqual(
                se.main(["export-code", str(acv_prof.parent), "--kind", "ac", "--out", str(code_file)]),
                0,
            )
            self.assertEqual(
                se.main(["import-code", str(acv_dst.parent), "--code-file", str(code_file)]),
                0,
            )
            self.assertTrue((acv_dst / "GPROG.DAT.bak").is_file())
            self.assertEqual(se.export_share_code(acv_dst.parent, "ac"), ovac1)

            # PAINT.DAT 64-slot 128-layer emblem library round-trip
            paint = bytearray(se.PAINT_DAT_SIZE)
            struct.pack_into(">H", paint, 0, 0x190)
            paint_path = root / "PAINT.DAT"
            paint_path.write_bytes(bytes(paint))
            self.assertEqual(
                se.main(["import-code", str(paint_path), "--code", ovem1, "--slot", "12"]),
                0,
            )
            self.assertEqual(se.export_share_code(paint_path, "emblem", slot=12), ovem1)

            # 2) Verdict Day profile: DESIGN.DAT (OVAC2) + AI000..AI008.DAT (OVUN1 & OVUC1)
            vd_src = root / "vd_src/BLUS31194GAME20C8"
            vd_src.mkdir(parents=True)
            vd_gp = bytearray(se.ACVD_GPROG_SIZE)
            struct.pack_into(">I", vd_gp, 0x0018, 250_000)
            (vd_src / "GPROG.DAT").write_bytes(bytes(vd_gp))

            vd_des = bytearray(se.ACVD_DESIGN_SIZE)
            vd_des[0x08 : 0x08 + 16] = "ReaperVD".encode("utf-16-be")
            struct.pack_into(">Q", vd_des, 0x00C8, 0x00E323126FC71F5D)
            struct.pack_into(">4H", vd_des, 0x00E0, 6050, 6010, 7110, 6110)
            (vd_src / "DESIGN.DAT").write_bytes(bytes(vd_des))

            unac0 = bytearray(se.SHARE_UNAC_BYTES)
            unac0[0x0018 : 0x0018 + 10] = "Scout".encode("utf-16-be")
            unac0[0x0050 : 0x0050 + 14] = "UNAC-01".encode("utf-16-be")
            struct.pack_into(">Q", unac0, 0x0110, 0x00E323126FC742A5)
            struct.pack_into(">4H", unac0, 0x0128, 220, 120, 6010, 130)
            struct.pack_into(">I", unac0, se.SHARE_UNAC_CHIPS_OFF, 3)
            unac0[se.SHARE_UNAC_CHIPS_OFF + 0x10 : se.SHARE_UNAC_CHIPS_OFF + 0x10 + 20] = (
                "Aggressive".encode("utf-16-be")
            )
            for off in range(se.SHARE_UNAC_CHIPS_OFF + 0x50, se.SHARE_UNAC_BYTES, 19):
                unac0[off] = rng.randrange(1, 256)
            (vd_src / "AI003.DAT").write_bytes(bytes(unac0))

            unac_target = bytearray(se.SHARE_UNAC_BYTES)
            unac_target[0x0050 : 0x0050 + 12] = "BaseAC".encode("utf-16-be")
            struct.pack_into(">4H", unac_target, 0x0128, 111, 211, 311, 111)
            struct.pack_into(">I", unac_target, se.SHARE_UNAC_CHIPS_OFF, 1)
            (vd_src / "AI004.DAT").write_bytes(bytes(unac_target))

            ovac2 = se.export_share_code(vd_src.parent, "ac")
            ovun1 = se.export_share_code(vd_src.parent, "unac", slot=3)
            ovuc1 = se.export_share_code(vd_src.parent, "unac-chips", slot=3)
            self.assertTrue(ovac2.startswith("OVAC2-"))
            self.assertTrue(ovun1.startswith("OVUN1-"))
            self.assertTrue(ovuc1.startswith("OVUC1-"))

            self.assertEqual(se.inspect_share_code(ovun1)["ai_chip_set_name"], "Aggressive")
            self.assertEqual(se.inspect_share_code(ovuc1)["ai_chip_set_name"], "Aggressive")
            self.assertEqual(se.main(["inspect-code", "--code", ovuc1, "--json"]), 0)

            # Graft OVUC1 AI chips onto slot 4: preserves BaseAC frame [0..0xA6E0), replaces chips!
            self.assertEqual(
                se.main(["import-code", str(vd_src.parent), "--code", ovuc1, "--slot", "4"]),
                0,
            )
            ai4_after_chips = (vd_src / "AI004.DAT").read_bytes()
            self.assertEqual(ai4_after_chips[: se.SHARE_UNAC_CHIPS_OFF], bytes(unac_target[: se.SHARE_UNAC_CHIPS_OFF]))
            self.assertEqual(ai4_after_chips[se.SHARE_UNAC_CHIPS_OFF :], bytes(unac0[se.SHARE_UNAC_CHIPS_OFF :]))

            # Graft OVAC2 AC schematic directly onto AI004.DAT: replaces AC frame, preserves Aggressive AI chips!
            self.assertEqual(
                se.main(["import-code", str(vd_src / "AI004.DAT"), "--code", ovac2]),
                0,
            )
            ai4_after_ac = (vd_src / "AI004.DAT").read_bytes()
            self.assertEqual(struct.unpack_from(">4H", ai4_after_ac, 0x0128), (6050, 6010, 7110, 6110))
            self.assertEqual(ai4_after_ac[se.SHARE_UNAC_CHIPS_OFF :], bytes(unac0[se.SHARE_UNAC_CHIPS_OFF :]))

            # Cross-title protection: OVAC1 rejected by ACVD DESIGN.DAT & AI004.DAT; OVAC2 rejected by ACV
            with self.assertRaises(se.SaveError):
                se.import_share_code(vd_src.parent, ovac1)
            with self.assertRaises(se.SaveError):
                se.import_share_code(vd_src / "AI004.DAT", ovac1)
            with self.assertRaises(se.SaveError):
                se.import_share_code(acv_dst.parent, ovac2)

            # 3) Deterministic binary fuzzing against valid & malformed OVUN1 / OVUC1 payloads
            for idx in range(60):
                chips = bytearray(se.SHARE_UNAC_CHIPS_BYTES)
                struct.pack_into(">I", chips, 0, 1 + (idx % 4))
                chips[0x10 : 0x10 + 12] = f"Chip{idx:02d}".encode("utf-16-be")
                for off in range(0x50, se.SHARE_UNAC_CHIPS_BYTES, 7 if (idx & 1) else 31):
                    chips[off] = rng.randrange(0, 256)
                ccode = se.encode_unac_chips_share_code(bytes(chips))
                self.assertEqual(se.decode_unac_chips_share_code(ccode), bytes(chips))

                # Corrupt random character in base64 body -> must raise SaveError
                body = list(ccode)
                pos = rng.randrange(6, len(body))
                body[pos] = "A" if body[pos] != "A" else "B"
                with self.assertRaises(se.SaveError):
                    se.decode_unac_chips_share_code("".join(body))


if __name__ == "__main__":
    unittest.main(verbosity=2)
