#!/usr/bin/env python3
"""Unit tests for scripts/overedv_builder.py (PARAM.SFO parsing, wrong-region
detection, env file quoting, constructor stripping, and scan edge cases)."""
import ast
import hashlib
import json
import os
import re
import struct
import sys
import tempfile
import time
import unittest
from unittest import mock
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import overedv_builder as ob  # noqa: E402


def make_param_sfo(fields: dict[str, str]) -> bytes:
    keys_buf = bytearray()
    vals_buf = bytearray()
    entries = []
    for k, v in fields.items():
        k_off = len(keys_buf)
        keys_buf.extend(k.encode("utf-8") + b"\x00")
        v_off = len(vals_buf)
        vb = v.encode("utf-8") + b"\x00"
        vals_buf.extend(vb)
        entries.append((k_off, 0x0204, len(vb), len(vb), v_off))
    key_off = 20 + len(entries) * 16
    data_off = key_off + len(keys_buf)
    hdr = struct.pack("<4sIIII", b"\x00PSF", 0x00000101, key_off, data_off, len(entries))
    tbl = b"".join(struct.pack("<HHIII", *e) for e in entries)
    return hdr + tbl + bytes(keys_buf) + bytes(vals_buf)


def _build_joliet_iso(sfo_bytes: bytes, eboot_bytes: bytes, movie_parts: list[bytes]) -> bytes:
    def _dir_rec(name_bytes: bytes, lba: int, length: int, flags: int) -> bytes:
        rec_len = 33 + len(name_bytes) + (0 if (len(name_bytes) % 2 == 1) else 1)
        rec = bytearray(rec_len)
        rec[0] = rec_len
        struct.pack_into("<I", rec, 2, lba)
        struct.pack_into(">I", rec, 6, lba)
        struct.pack_into("<I", rec, 10, length)
        struct.pack_into(">I", rec, 14, length)
        rec[25] = flags
        rec[32] = len(name_bytes)
        rec[33:33 + len(name_bytes)] = name_bytes
        return bytes(rec)

    sectors: dict[int, bytes] = {}

    def pad_sec(b: bytes) -> bytes:
        rem = len(b) % 2048
        return b if rem == 0 else b + b"\x00" * (2048 - rem)

    def jname(s: str) -> bytes:
        return s.encode("utf-16-be")

    sfo_lba = 22
    sectors[sfo_lba] = pad_sec(sfo_bytes)
    eb_lba = sfo_lba + max(1, len(sectors[sfo_lba]) // 2048)
    sectors[eb_lba] = pad_sec(eboot_bytes)
    cur_lba = eb_lba + max(1, len(sectors[eb_lba]) // 2048)

    mv_recs = []
    for idx, part in enumerate(movie_parts):
        p_lba = cur_lba
        sectors[p_lba] = pad_sec(part)
        cur_lba += max(1, len(sectors[p_lba]) // 2048)
        fl = 0x80 if idx < len(movie_parts) - 1 else 0x00
        mv_recs.append(_dir_rec(jname("acv_opening.pam;1"), p_lba, len(part), fl))

    usrdir_data = (
        _dir_rec(b"\x00", 21, 2048, 0x02)
        + _dir_rec(b"\x01", 20, 2048, 0x02)
        + _dir_rec(jname("EBOOT.BIN;1"), eb_lba, len(eboot_bytes), 0x00)
        + b"".join(mv_recs)
    )
    sectors[21] = pad_sec(usrdir_data)

    ps3_game_data = (
        _dir_rec(b"\x00", 20, 2048, 0x02)
        + _dir_rec(b"\x01", 19, 2048, 0x02)
        + _dir_rec(jname("PARAM.SFO;1"), sfo_lba, len(sfo_bytes), 0x00)
        + _dir_rec(jname("USRDIR"), 21, len(sectors[21]), 0x02)
    )
    sectors[20] = pad_sec(ps3_game_data)

    root_data = (
        _dir_rec(b"\x00", 19, 2048, 0x02)
        + _dir_rec(b"\x01", 19, 2048, 0x02)
        + _dir_rec(jname("PS3_GAME"), 20, len(sectors[20]), 0x02)
    )
    sectors[19] = pad_sec(root_data)

    def make_vd(vtype: int, esc: bytes = b"") -> bytes:
        vd = bytearray(2048)
        vd[0] = vtype
        vd[1:6] = b"CD001"
        vd[6] = 1
        if esc:
            vd[88:88 + len(esc)] = esc
        struct.pack_into("<H", vd, 128, 2048)
        struct.pack_into(">H", vd, 130, 2048)
        rrec = _dir_rec(b"\x00", 19, len(sectors[19]), 0x02)
        vd[156:156 + len(rrec)] = rrec
        return bytes(vd)

    sectors[16] = make_vd(1)
    sectors[17] = make_vd(2, b"%/E")
    term = bytearray(2048)
    term[0] = 255
    term[1:6] = b"CD001"
    sectors[18] = bytes(term)

    total_secs = cur_lba + 2
    img = bytearray(total_secs * 2048)
    for lba, blob in sectors.items():
        img[lba * 2048:lba * 2048 + len(blob)] = blob
    return bytes(img)


class TestOveredvBuilder(unittest.TestCase):
    def test_param_sfo_and_region_validation(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            us = root / "us" / "PS3_GAME"
            us.mkdir(parents=True)
            (us / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLUS30516",
                "TITLE": "ARMORED CORE V",
            }))
            ok, tid, msg = ob.validate_disc_dir(root / "us")
            self.assertTrue(ok)
            self.assertEqual(tid, "BLUS30516")
            self.assertIn("ARMORED CORE V", msg)
            # Also accepts passing PS3_GAME directly
            ok2, tid2, _ = ob.validate_disc_dir(us)
            self.assertTrue(ok2)
            self.assertEqual(tid2, "BLUS30516")

            eu = root / "eu" / "PS3_GAME"
            eu.mkdir(parents=True)
            (eu / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLES01440",
                "TITLE": "ARMORED CORE V",
            }))
            ok_eu, tid_eu, msg_eu = ob.validate_disc_dir(root / "eu")
            self.assertFalse(ok_eu)
            self.assertEqual(tid_eu, "BLES01440")
            self.assertIn("Europe", msg_eu)

    def test_env_file_roundtrip_with_spaces_and_quotes(self):
        with tempfile.TemporaryDirectory() as td:
            env_p = Path(td) / "gamedata" / "acv_paths.env"
            src = {
                "PS3_VFS_ROOT": "/tmp/Player's Games/Armored Core V",
                "ACV_EBOOT": "/tmp/work/EBOOT.elf",
            }
            ob.write_env_file(env_p, src)
            parsed = ob.parse_env_file(env_p)
            self.assertEqual(parsed, src)

    def test_firmware_prx_validation_and_multi_fw_support(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            fw_bad = root / "fw_bad"
            fw_bad.mkdir()
            # Valid ELF magic but truncated / wrong e_type+e_machine -> rejected
            (fw_bad / "libsre.prx").write_bytes(b"\x7fELF" + b"\x00" * 64)
            (fw_bad / "libspurs_jq.prx").write_bytes(b"\x7fELF" + b"\x00" * 64)
            info_bad = ob.scan_environment(root / "data1", ROOT, firmware_dir=str(fw_bad))
            self.assertFalse(info_bad["firmware"]["ok"])
            self.assertIn("invalid", info_bad["firmware"]["message"].lower())

            # Build structurally valid 64-bit BE PPC64 PS3 PRX (PT_LOAD + PT_SCE_PPURELA)
            def _make_prx(
                fill: bytes,
                *,
                e_type: int = 0xFFA4,
                phnum: int = 2,
                include_rela: bool = True,
                load_filesz: int = 0x2000,
                load_memsz: int = 0x2200,
                load_vaddr: int = 0,
            ) -> bytes:
                buf = bytearray(16384)
                buf[:4] = b"\x7fELF"
                buf[4] = 2  # ELFCLASS64
                buf[5] = 2  # ELFDATA2MSB
                struct.pack_into(">HH", buf, 16, e_type, 0x0015)  # ET_SCE_PRX, EM_PPC64
                struct.pack_into(">Q", buf, 0x20, 0x40)  # e_phoff
                struct.pack_into(">HH", buf, 0x36, 0x38, phnum)  # e_phentsize, e_phnum
                if phnum >= 1:
                    struct.pack_into(
                        ">IIQQQQQQ", buf, 0x40,
                        1, 5, 0x100, load_vaddr, 0x200, load_filesz, load_memsz, 0x1000,
                    )
                if phnum >= 2 and include_rela:
                    struct.pack_into(
                        ">IIQQQQQQ", buf, 0x40 + 0x38,
                        0x700000A4, 0, 0x2100, 0, 0, 24 * 4, 0, 4,
                    )
                buf[0x200:0x200 + len(fill)] = fill
                return bytes(buf)

            df = root / "dev_flash"
            ext = df / "sys" / "external"
            ext.mkdir(parents=True)
            vsh = df / "vsh" / "etc"
            vsh.mkdir(parents=True)
            (vsh / "version.txt").write_text("release:04.9200:\nbuild:50780:\n", encoding="utf-8")
            (ext / "libsre.prx").write_bytes(_make_prx(b"FW492_LIBSRE"))
            (ext / "libspurs_jq.prx").write_bytes(_make_prx(b"FW492_JQ"))

            self.assertEqual(ob.detect_ps3_fw_version(df), "4.92")
            info_ok = ob.scan_environment(root / "data2", ROOT, firmware_dir=str(df))
            self.assertTrue(info_ok["firmware"]["ok"])
            self.assertEqual(info_ok["firmware"]["status"], "decrypted")
            self.assertIn("4.92", info_ok["firmware"]["message"])

            # Structural rejection cases: ET_EXEC, missing phdrs, missing PPURELA, OOB filesz, excessive memsz
            bad_cases = {
                "exec.elf": _make_prx(b"X", e_type=2),
                "no_phdr.prx": _make_prx(b"X", phnum=0),
                "no_rela.prx": _make_prx(b"X", phnum=1, include_rela=False),
                "oob_filesz.prx": _make_prx(b"X", load_filesz=0x8000, load_memsz=0x8000),
                "huge_memsz.prx": _make_prx(b"X", load_vaddr=0x100000, load_memsz=0x200000),
            }
            for fname, blob in bad_cases.items():
                p = root / fname
                p.write_bytes(blob)
                self.assertFalse(ob.is_ps3_prx_elf(p), f"{fname} should have been rejected")

    def test_prx_exports_and_dynamic_jq_pm_extraction(self):
        from unittest import mock
        import build_spu_jobs

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            em = ob.Emitter(json_mode=False)

            # 1. validate_lifted_prx_exports accepts complete libsre & libspurs_jq and enforces library ownership
            sre_map = {f"0x{n:08X}": "0x30001000" for n in ob.REQUIRED_LIBSRE_NIDS}
            for i in range(25):
                sre_map[f"0x1000{i:04X}"] = "0x30002000"
            sre_json = root / "libsre_exports.json"
            sre_json.write_text(json.dumps({"exports": {"cellSpurs": sre_map}}), encoding="utf-8")
            ob.validate_lifted_prx_exports("libsre", sre_json)

            jq_map = {f"0x{n:08X}": "0x30201000" for n in ob.REQUIRED_LIBSPURS_JQ_NIDS}
            for i in range(25):
                jq_map[f"0x2000{i:04X}"] = "0x30202000"
            jq_json = root / "libspurs_jq_exports.json"
            jq_json.write_text(json.dumps({"exports": {"cellSpursJq": jq_map}}), encoding="utf-8")
            ob.validate_lifted_prx_exports("libspurs_jq", jq_json)

            # Swapped modules must fail
            with self.assertRaises(RuntimeError):
                ob.validate_lifted_prx_exports("libsre", jq_json)
            with self.assertRaises(RuntimeError):
                ob.validate_lifted_prx_exports("libspurs_jq", sre_json)

            # Required NIDs placed under an unrelated library (while cellSpurs/cellSpursJq only have dummy entries) must fail
            wrong_lib_sre = root / "wrong_lib_sre.json"
            wrong_lib_sre.write_text(json.dumps({
                "exports": {
                    "cellSpurs": {f"0x1000{i:04X}": "0x30002000" for i in range(25)},
                    "unrelated": {f"0x{n:08X}": "0x30001000" for n in ob.REQUIRED_LIBSRE_NIDS},
                }
            }), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                ob.validate_lifted_prx_exports("libsre", wrong_lib_sre)

            wrong_lib_jq = root / "wrong_lib_jq.json"
            wrong_lib_jq.write_text(json.dumps({
                "exports": {
                    "cellSpursJq": {f"0x2000{i:04X}": "0x30202000" for i in range(25)},
                    "unrelated": {f"0x{n:08X}": "0x30201000" for n in ob.REQUIRED_LIBSPURS_JQ_NIDS},
                }
            }), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                ob.validate_lifted_prx_exports("libspurs_jq", wrong_lib_jq)

            # Removing a single required NID must fail
            missing_one = dict(sre_map)
            del missing_one[f"0x{next(iter(ob.REQUIRED_LIBSRE_NIDS)):08X}"]
            missing_one_p = root / "missing_one.json"
            missing_one_p.write_text(json.dumps({"exports": {"cellSpurs": missing_one}}), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                ob.validate_lifted_prx_exports("libsre", missing_one_p)

            # 2. Dynamic bridge base computation
            self.assertEqual(ob.compute_prx_bridge_bases(205632, 65536), (0x30040000, 0x30220000))
            self.assertEqual(ob.compute_prx_bridge_bases(0x51000, 0x25000), (0x30060000, 0x30230000))
            with self.assertRaises(RuntimeError):
                ob.compute_prx_bridge_bases(0x200000, 65536)
            with self.assertRaises(RuntimeError):
                ob.compute_prx_bridge_bases(205632, 0x200000)

            # 3. extract_jq_pm_from_image Pass 1 (exact), Pass 2 (relocated), second-half change, Pass 3 (descriptor), and corrupt reject
            pm_payload = b"\x43\x63\xde\x02" + bytes((i * 37) & 0xFF for i in range(31484))
            pm_fnv = ob._spu_fnv1a64(pm_payload[:16384])
            pm_sha = hashlib.sha256(pm_payload).hexdigest()
            table = {
                "jobs": {
                    "jq_pm": {
                        "source_offset": 4096,
                        "size": 31488,
                        "fp_bytes": 16384,
                        "fnv": f"0x{pm_fnv:016X}",
                        "sha256": pm_sha,
                    }
                }
            }

            # Pass 1: exact offset + exact full SHA-256
            img1 = bytearray(48 * 1024)
            img1[4096:4096 + 31488] = pm_payload
            out1, exact1 = ob.extract_jq_pm_from_image(bytes(img1), table, em)
            self.assertTrue(exact1)
            self.assertEqual(out1, pm_payload)

            # Pass 2: relocated to different 128-byte aligned offset (8192) + exact full SHA-256
            img2 = bytearray(48 * 1024)
            img2[8192:8192 + 31488] = pm_payload
            out2, exact2 = ob.extract_jq_pm_from_image(bytes(img2), table, em)
            self.assertTrue(exact2)
            self.assertEqual(out2, pm_payload)

            # Regression: same 16 KiB prefix FNV, but tail past 0x4000 changed and enlarged -> MUST use descriptor & exact=False
            base = 0x30200000
            img_tail = bytearray(64 * 1024)
            mod_tail_pm = bytearray(pm_payload + b"\xAB" * 256)  # 31744 bytes
            mod_tail_pm[0x4600] ^= 0xFF
            img_tail[4096:4096 + len(mod_tail_pm)] = mod_tail_pm
            img_tail[0xE000:0xE007] = b"_sreJQ\x00"
            img_tail[0xE020:0xE029] = b"JobQueue\x00"
            struct.pack_into(
                ">IIIII",
                img_tail,
                0xE100,
                base + 0xE000,
                base + 0xE040,
                len(mod_tail_pm),
                base + 4096,
                base + 0xE020,
            )
            out_tail, exact_tail = ob.extract_jq_pm_from_image(bytes(img_tail), table, em, base=base)
            self.assertFalse(exact_tail)
            self.assertEqual(out_tail, bytes(mod_tail_pm))

            # Pass 3: modified jq_pm prefix located via Sony _sreJQ/JobQueue descriptor (even with decoy strings)
            img3 = bytearray(64 * 1024)
            mod_pm = bytes((i * 19 + 7) & 0xFF for i in range(31376))  # 0x7A90 unaligned -> padded to 31488
            pm_off = 0x3000
            img3[pm_off:pm_off + len(mod_pm)] = mod_pm
            # Place decoy strings before real strings to verify multi-occurrence scanning
            img3[0x100:0x107] = b"_sreJQ\x00"
            img3[0x120:0x129] = b"JobQueue\x00"
            sre_str_off = 0xE000
            jq_str_off = 0xE020
            img3[sre_str_off:sre_str_off + 7] = b"_sreJQ\x00"
            img3[jq_str_off:jq_str_off + 9] = b"JobQueue\x00"
            desc_off = 0xE100
            struct.pack_into(
                ">IIIII",
                img3,
                desc_off,
                base + sre_str_off,
                base + 0xE040,
                len(mod_pm),
                base + pm_off,
                base + jq_str_off,
            )
            out3, exact3 = ob.extract_jq_pm_from_image(bytes(img3), table, em, base=base)
            self.assertFalse(exact3)
            self.assertEqual(len(out3), 31488)
            self.assertEqual(out3[:len(mod_pm)], mod_pm)

            # Corrupt image with neither FNV nor descriptor must raise RuntimeError
            with self.assertRaises(RuntimeError):
                ob.extract_jq_pm_from_image(b"\x00" * 65536, table, em)

            # 4. build_spu_jobs.py: absent extra_funcs injects 0x5000,0x5838; explicit "" suppresses it
            for mode, meta_entry, expect_flag in (
                ("ref", {"base": "0xA00", "entry": "0xA00", "fp_bytes": 16384}, True),
                ("alt", {"base": "0xA00", "entry": "0xA00", "fp_bytes": 16384, "extra_funcs": ""}, False),
            ):
                jdir = root / f"jobs_{mode}"
                ldir = root / f"lifted_{mode}"
                jdir.mkdir()
                ldir.mkdir()
                (jdir / "jq_pm.bin").write_bytes(b"\x00" * 256)
                (jdir / "jobs.json").write_text(
                    json.dumps({"jq_pm": meta_entry, "_jq_overlays": [], "_fmod_overlays": []}),
                    encoding="utf-8",
                )
                seen_cmds: list[list[str]] = []

                def _fake_spu_run(cmd, **_kw):
                    seen_cmds.append(list(cmd))
                    return mock.Mock(returncode=0, stdout="functions: 1\n", stderr="")

                fake_wrap_mod = mock.Mock(wrap=lambda raw, base=0, entry=0: b"\x7fELF" + raw)
                with mock.patch.dict(sys.modules, {"wrap_spu_elf": fake_wrap_mod}), \
                     mock.patch.object(build_spu_jobs.subprocess, "run", side_effect=_fake_spu_run):
                    rc = build_spu_jobs.main([
                        "--jobs", str(jdir),
                        "--lifted", str(ldir),
                        "--ps3recomp", str(root),
                        "--eboot", str(root / "no_eboot.elf"),
                    ])
                self.assertEqual(rc, 0)
                self.assertEqual(len(seen_cmds), 1)
                if expect_flag:
                    self.assertIn("--extra-funcs", seen_cmds[0])
                    self.assertIn("0x5000,0x5838", seen_cmds[0])
                else:
                    self.assertNotIn("--extra-funcs", seen_cmds[0])

    def test_data_dir_lock_prevents_concurrent_builders(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            with ob.DataDirLock(d):
                with self.assertRaises(RuntimeError):
                    with ob.DataDirLock(d):
                        pass

    def test_download_and_extract_tool_integrity_and_zipslip(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            z_ok = root / "tool.zip"
            with zipfile.ZipFile(z_ok, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("bin/clang.exe", b"fake-clang")
                zf.writestr("lib/clang/22/include/stdint.h", b"/* h */")
            ok_bytes = z_ok.read_bytes()
            ok_sha = hashlib.sha256(ok_bytes).hexdigest()
            em = ob.Emitter(json_mode=False)

            dst = root / "out" / "llvm"
            ob.download_and_extract_tool(
                {"url": z_ok.as_uri(), "size": len(ok_bytes), "sha256": ok_sha},
                dst,
                em,
                label_prefix="Test LLVM",
            )
            self.assertEqual((dst / "bin" / "clang.exe").read_bytes(), b"fake-clang")
            self.assertEqual((dst / ".toolchain.stamp").read_text(encoding="utf-8").strip(), ok_sha)

            # Wrong SHA-256 must be rejected before extraction
            with self.assertRaises(RuntimeError):
                ob.download_and_extract_tool(
                    {"url": z_ok.as_uri(), "size": len(ok_bytes), "sha256": "0" * 64},
                    root / "out" / "bad_sha",
                    em,
                )

            # Zip-slip traversal entry must be rejected
            z_bad = root / "evil.zip"
            with zipfile.ZipFile(z_bad, "w") as zf:
                zf.writestr("../escape.txt", b"nope")
            bad_bytes = z_bad.read_bytes()
            with self.assertRaises(RuntimeError):
                ob.download_and_extract_tool(
                    {"url": z_bad.as_uri(), "size": len(bad_bytes), "sha256": hashlib.sha256(bad_bytes).hexdigest()},
                    root / "out" / "evil",
                    em,
                )

    def test_strip_constructor(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "in.c"
            dst = Path(td) / "out.c"
            src.write_text(
                "void acv_spu_register_all(void) {}\n"
                "__attribute__((constructor)) static void auto_reg(void) { acv_spu_register_all(); }\n",
                encoding="utf-8",
            )
            ob._strip_constructor(src, dst)
            text = dst.read_text(encoding="utf-8")
            self.assertNotIn("constructor", text.split("/*")[0])
            self.assertIn("void acv_spu_register_all", text)

    def test_scan_reports_wrong_region_and_missing_inputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            eu = root / "eu_disc" / "PS3_GAME"
            eu.mkdir(parents=True)
            (eu / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLES01440",
                "TITLE": "ARMORED CORE V",
            }))
            info = ob.scan_environment(root / "data", ROOT, vfs_root=str(root / "eu_disc"))
            self.assertFalse(info["disc"]["ok"])
            self.assertIn("BLES01440", info["disc"]["message"])
            self.assertFalse(info["can_build"])

    def test_pack_llvm_rejects_escaping_symlinks(self):
        import tarfile
        import pack_llvm

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for label, target in (("abs", "/etc/hostname"), ("rel", "../../../etc/passwd")):
                tar_p = root / f"bad_{label}.tar.xz"
                with tarfile.open(tar_p, "w:xz") as tf:
                    ti = tarfile.TarInfo("llvm-22.1.8/bin/clang")
                    ti.type = tarfile.SYMTYPE
                    ti.linkname = target
                    tf.addfile(ti)
                stage = root / f"stage_{label}"
                stage.mkdir()
                with self.assertRaises(RuntimeError):
                    pack_llvm.extract_linux(tar_p, 22, stage, [])

    def test_ps3_iso_joliet_multi_extent_and_encrypted_rejection(self):
        import ps3_iso

        def _dir_rec(name_bytes: bytes, lba: int, length: int, flags: int) -> bytes:
            rec_len = 33 + len(name_bytes) + (0 if (len(name_bytes) % 2 == 1) else 1)
            rec = bytearray(rec_len)
            rec[0] = rec_len
            struct.pack_into("<I", rec, 2, lba)
            struct.pack_into(">I", rec, 6, lba)
            struct.pack_into("<I", rec, 10, length)
            struct.pack_into(">I", rec, 14, length)
            rec[25] = flags
            rec[32] = len(name_bytes)
            rec[33:33 + len(name_bytes)] = name_bytes
            return bytes(rec)

        def _build_joliet_iso(sfo_bytes: bytes, eboot_bytes: bytes, movie_parts: list[bytes]) -> bytes:
            # Sectors:
            # 0..15: blank
            # 16: PVD, 17: Joliet SVD, 18: Terminator
            # 19: root dir, 20: PS3_GAME dir, 21: USRDIR dir
            # 22: PARAM.SFO, 23: EBOOT.BIN, 24..: movie extents
            sectors: dict[int, bytes] = {}
            def pad_sec(b: bytes) -> bytes:
                rem = len(b) % 2048
                return b if rem == 0 else b + b"\x00" * (2048 - rem)

            def jname(s: str) -> bytes:
                return s.encode("utf-16-be")

            sfo_lba = 22
            sectors[sfo_lba] = pad_sec(sfo_bytes)
            eb_lba = sfo_lba + max(1, len(sectors[sfo_lba]) // 2048)
            sectors[eb_lba] = pad_sec(eboot_bytes)
            cur_lba = eb_lba + max(1, len(sectors[eb_lba]) // 2048)

            mv_recs = []
            for idx, part in enumerate(movie_parts):
                p_lba = cur_lba
                sectors[p_lba] = pad_sec(part)
                cur_lba += max(1, len(sectors[p_lba]) // 2048)
                fl = 0x80 if idx < len(movie_parts) - 1 else 0x00
                mv_recs.append(_dir_rec(jname("acv_opening.pam;1"), p_lba, len(part), fl))

            usrdir_data = (
                _dir_rec(b"\x00", 21, 2048, 0x02)
                + _dir_rec(b"\x01", 20, 2048, 0x02)
                + _dir_rec(jname("EBOOT.BIN;1"), eb_lba, len(eboot_bytes), 0x00)
                + b"".join(mv_recs)
            )
            sectors[21] = pad_sec(usrdir_data)

            ps3_game_data = (
                _dir_rec(b"\x00", 20, 2048, 0x02)
                + _dir_rec(b"\x01", 19, 2048, 0x02)
                + _dir_rec(jname("PARAM.SFO;1"), sfo_lba, len(sfo_bytes), 0x00)
                + _dir_rec(jname("USRDIR"), 21, len(sectors[21]), 0x02)
            )
            sectors[20] = pad_sec(ps3_game_data)

            root_data = (
                _dir_rec(b"\x00", 19, 2048, 0x02)
                + _dir_rec(b"\x01", 19, 2048, 0x02)
                + _dir_rec(jname("PS3_GAME"), 20, len(sectors[20]), 0x02)
            )
            sectors[19] = pad_sec(root_data)

            def make_vd(vtype: int, esc: bytes = b"") -> bytes:
                vd = bytearray(2048)
                vd[0] = vtype
                vd[1:6] = b"CD001"
                vd[6] = 1
                if esc:
                    vd[88:88 + len(esc)] = esc
                struct.pack_into("<H", vd, 128, 2048)
                struct.pack_into(">H", vd, 130, 2048)
                rrec = _dir_rec(b"\x00", 19, len(sectors[19]), 0x02)
                vd[156:156 + len(rrec)] = rrec
                return bytes(vd)

            sectors[16] = make_vd(1)
            sectors[17] = make_vd(2, b"%/E")
            term = bytearray(2048)
            term[0] = 255
            term[1:6] = b"CD001"
            sectors[18] = bytes(term)

            total_secs = cur_lba + 2
            img = bytearray(total_secs * 2048)
            for lba, blob in sectors.items():
                img[lba * 2048:lba * 2048 + len(blob)] = blob
            return bytes(img)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            sfo = make_param_sfo({"TITLE_ID": "BLUS30516", "TITLE": "ARMORED CORE V"})
            eboot = b"SCE\x00" + b"\x11" * 200
            part1 = b"A" * 2048
            part2 = b"B" * 123
            iso_ok = root / "Armored Core V.dec.iso"
            iso_ok.write_bytes(_build_joliet_iso(sfo, eboot, [part1, part2]))

            info = ps3_iso.inspect_ps3_iso(iso_ok)
            self.assertTrue(info["ok"], info)
            self.assertEqual(info["title_id"], "BLUS30516")
            self.assertTrue(info["joliet"])

            out_vfs = root / "extracted"
            ps3_iso.extract_ps3_game_from_iso(iso_ok, out_vfs)
            self.assertEqual((out_vfs / "PS3_GAME" / "PARAM.SFO").read_bytes(), sfo)
            self.assertEqual((out_vfs / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").read_bytes(), eboot)
            self.assertEqual((out_vfs / "PS3_GAME" / "USRDIR" / "acv_opening.pam").read_bytes(), part1 + part2)

            # Second call hits sentinel cache immediately
            calls = []
            ps3_iso.extract_ps3_game_from_iso(iso_ok, out_vfs, progress_cb=lambda d, t, m: calls.append(m))
            self.assertEqual(calls, ["Extracted ISO cache up to date"])

            # Encrypted EBOOT sector must be rejected
            iso_enc = root / "encrypted.iso"
            iso_enc.write_bytes(_build_joliet_iso(sfo, b"\xDE\xAD\xBE\xEF" * 16, [b"x"]))
            enc_info = ps3_iso.inspect_ps3_iso(iso_enc)
            self.assertFalse(enc_info["ok"])
            self.assertTrue(enc_info["encrypted"])

            # Wrong region ISO must be rejected with region ID
            sfo_eu = make_param_sfo({"TITLE_ID": "BLES01440", "TITLE": "ARMORED CORE V"})
            iso_eu = root / "eu.dec.iso"
            iso_eu.write_bytes(_build_joliet_iso(sfo_eu, eboot, [b"x"]))
            eu_info = ps3_iso.inspect_ps3_iso(iso_eu)
            self.assertFalse(eu_info["ok"])
            self.assertIn("BLES01440", eu_info["message"])

            # scan_environment integrates decrypted ISO directly and auto-downloads Update 01.03
            scan = ob.scan_environment(root / "data", ROOT, vfs_root=str(iso_ok))
            self.assertTrue(scan["disc"]["ok"])
            self.assertEqual(scan["disc"]["kind"], "iso")
            self.assertTrue(scan["eboot"]["ok"])
            self.assertIn(scan["eboot"]["status"], ("auto_download", "decrypted", "encrypted"))

    def test_fast_native_aes_matches_fips197(self):
        fn = ob._make_fast_aes128_ecb()
        if fn is not None:
            k = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
            pt = bytes.fromhex("00112233445566778899aabbccddeeff")
            ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")
            self.assertEqual(fn(k, pt * 4), ct * 4)

    def test_codex_pkg_truncation_and_iso_unterminated_extent_rejected(self):
        import hashlib
        import ps3_iso

        # 1. Truncated debug PKG must be rejected without touching existing destination files
        ps3recomp_dir = ROOT / "ps3recomp"
        if (ps3recomp_dir / "tools" / "pkg_extract.py").is_file():
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                # Build a debug PKG declaring 1 item ("USRDIR/bind/patch.bnd") of 32 bytes
                # inside a 160-byte data_size, while actual file ends 16 bytes early.
                name = b"USRDIR/bind/patch.bnd"
                entry = struct.pack(">IIQQII", 0x20, len(name), 0x40, 32, 0, 0)
                plain = entry + name.ljust(0x20, b"\x00") + b"X" * 16
                hdr = bytearray(0xA0)
                hdr[:4] = b"\x7fPKG"
                struct.pack_into(">H", hdr, 4, 0)       # rev=0 -> debug SHA-1 keystream
                struct.pack_into(">I", hdr, 0x14, 1)    # item_count=1
                struct.pack_into(">Q", hdr, 0x20, 0xA0) # data_off
                struct.pack_into(">Q", hdr, 0x28, 0x60) # data_size=96 (declared > actual 80)
                ks = b"".join(hashlib.sha1(b"\x00" * 56 + i.to_bytes(8, "big")).digest()[:16] for i in range(6))
                enc = bytes(a ^ b for a, b in zip(plain, ks))
                pkg = root / "trunc.pkg"
                pkg.write_bytes(bytes(hdr) + enc)

                dst = root / "BLUS30516"
                (dst / "USRDIR").mkdir(parents=True)
                keep = dst / "USRDIR" / "keep.txt"
                keep.write_text("intact", encoding="utf-8")
                em = ob.Emitter(json_mode=False)
                with self.assertRaises(RuntimeError):
                    ob.extract_ps3_pkg_fast(pkg, dst, ps3recomp_dir, em)
                self.assertEqual(keep.read_text(encoding="utf-8"), "intact")

        # 2. Unterminated ISO multi-extent chain must raise ValueError
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            def _dir_rec(name_bytes: bytes, lba: int, length: int, flags: int) -> bytes:
                rec_len = 33 + len(name_bytes) + (0 if (len(name_bytes) % 2 == 1) else 1)
                rec = bytearray(rec_len)
                rec[0] = rec_len
                struct.pack_into("<I", rec, 2, lba)
                struct.pack_into("<I", rec, 10, length)
                rec[25] = flags
                rec[32] = len(name_bytes)
                rec[33:33 + len(name_bytes)] = name_bytes
                return bytes(rec)

            img = bytearray(22 * 2048)
            vd = bytearray(2048)
            vd[0] = 1
            vd[1:6] = b"CD001"
            vd[6] = 1
            struct.pack_into("<H", vd, 128, 2048)
            rrec = _dir_rec(b"\x00", 19, 2048, 0x02)
            vd[156:156 + len(rrec)] = rrec
            img[16 * 2048:17 * 2048] = vd
            # Root dir has one file with continuation bit (0x80) and no final extent
            d = _dir_rec(b"\x00", 19, 2048, 0x02) + _dir_rec(b"CUT.BIN;1", 20, 2048, 0x80)
            img[19 * 2048:19 * 2048 + len(d)] = d
            iso_bad = root / "bad_extent.iso"
            iso_bad.write_bytes(bytes(img))
            with ps3_iso.Ps3IsoReader(iso_bad) as rd:
                with self.assertRaises(ValueError):
                    rd.find_entry("CUT.BIN")

    def test_steam_deck_ram_cap_build_log_and_rpcs3_fallbacks(self) -> None:
        import os
        from unittest import mock

        # 1. RAM-aware job cap keeps Steam Deck (~11-12 GB available) at 3-4 workers
        with mock.patch.object(ob, "available_memory_mb", return_value=11000), mock.patch.object(os, "cpu_count", return_value=8):
            self.assertEqual(ob.recommended_jobs(0), 3)
        with mock.patch.object(ob, "available_memory_mb", return_value=12000), mock.patch.object(os, "cpu_count", return_value=8):
            self.assertEqual(ob.recommended_jobs(0), 4)
        with mock.patch.object(ob, "available_memory_mb", return_value=60000), mock.patch.object(os, "cpu_count", return_value=16):
            self.assertEqual(ob.recommended_jobs(0), 16)

        # 2. clean_host_env(strip_appimage=True) restores LD_LIBRARY_PATH & strips AppImage vars on POSIX
        if os.name != "nt":
            with mock.patch.dict(os.environ, {
                "LD_LIBRARY_PATH": "/tmp/.mount_Overed/usr/lib:/orig/lib",
                "OVEREDV_HAS_ORIG_LD_LIBRARY_PATH": "1",
                "OVEREDV_ORIG_LD_LIBRARY_PATH": "/orig/lib",
                "APPIMAGE": "/opt/overedv/OveredV-x86_64.AppImage",
                "APPDIR": "/tmp/.mount_Overed",
                "ARGV0": "./OveredV-x86_64.AppImage",
            }, clear=False):
                env = ob.clean_host_env(strip_appimage=True)
                self.assertEqual(env.get("LD_LIBRARY_PATH"), "/orig/lib")
                self.assertNotIn("APPIMAGE", env)
                self.assertNotIn("APPDIR", env)
                self.assertNotIn("ARGV0", env)

        # 3. Emitter writes persistent build.log and attaches log_path to error JSON
        with tempfile.TemporaryDirectory() as td:
            lp = Path(td) / "setup" / "build.log"
            em = ob.Emitter(json_mode=True, log_path=lp)
            buf = []
            with mock.patch("sys.stdout.write", side_effect=buf.append):
                em.emit("step", index=0, total=7, name="Preparing", detail="Test")
                em.emit("log", line="steam deck log check")
                em.emit("error", message="Failed step", detail="detail line 2")
            em.close()
            err_obj = json.loads(buf[-1])
            self.assertEqual(err_obj["type"], "error")
            self.assertEqual(err_obj["log_path"], str(lp))
            txt = lp.read_text(encoding="utf-8")
            self.assertIn("steam deck log check", txt)
            self.assertIn("ERROR: Failed step", txt)
            self.assertIn("detail line 2", txt)

        # 4. decrypt_with_rpcs3 falls back across sequential FUSE -> temporary-location -> offscreen -> single-file
        #    even when DISPLAY/WAYLAND_DISPLAY are unset (e.g. Windows or headless fallback)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            f1 = root / "EBOOT.BIN"
            f2 = root / "libsre.sprx"
            f1.write_bytes(b"SCE\x00" + b"\x00" * 32)
            f2.write_bytes(b"SCE\x00" + b"\x00" * 32)
            calls = []

            def fake_run(cmd, env=None, **_kw):
                e = dict(env or {})
                calls.append((list(cmd), e))
                if e.get("APPIMAGE_EXTRACT_AND_RUN") != "1":
                    return mock.Mock(returncode=127, stdout="", stderr="dlopen(): error loading libfuse.so.2")
                if "--allow-any-location" not in cmd:
                    return mock.Mock(returncode=1, stdout="", stderr="RPCS3 should never be run from a temporary location!")
                if e.get("QT_QPA_PLATFORM") == "offscreen":
                    return mock.Mock(returncode=1, stdout="", stderr='qt.qpa.plugin: Could not find "offscreen"')
                # Simulate older RPCS3 that only decrypts the LAST --decrypt arg per invocation
                last_arg = None
                for i, a in enumerate(cmd):
                    if a == "--decrypt" and i + 1 < len(cmd):
                        last_arg = Path(cmd[i + 1])
                if last_arg is not None:
                    if last_arg.name == "EBOOT.BIN":
                        (last_arg.parent / "EBOOT.elf").write_bytes(b"\x7fELF\x02\x02\x01\x00")
                    elif last_arg.name == "libsre.sprx":
                        (last_arg.parent / "libsre.prx").write_bytes(b"\x7fELF\x02\x02\x01\x00")
                return mock.Mock(returncode=0, stdout="", stderr="")

            clean_env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
            with mock.patch.dict(os.environ, clean_env, clear=True), \
                 mock.patch.object(ob, "_is_windows", return_value=False), \
                 mock.patch.object(ob.subprocess, "run", side_effect=fake_run):
                em = ob.Emitter(json_mode=False)
                res = ob.decrypt_with_rpcs3("rpcs3.AppImage", [f1, f2], root / "unlock", em)
                self.assertIn(f1, res)
                self.assertIn(f2, res)
                self.assertTrue(res[f1].is_file())
                self.assertTrue(res[f2].is_file())
                self.assertEqual(res[f1].name, "EBOOT.elf")
                self.assertEqual(res[f2].name, "libsre.prx")
                self.assertGreaterEqual(len(calls), 5)

    def test_curl_fallback_on_urllib_tls_failure(self) -> None:
        from unittest import mock
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            z_ok = root / "tool.zip"
            with zipfile.ZipFile(z_ok, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("bin/clang-cl.exe", b"fake-clang-cl")
            ok_bytes = z_ok.read_bytes()
            ok_sha = hashlib.sha256(ok_bytes).hexdigest()
            em = ob.Emitter(json_mode=False)

            curl_calls: list[str] = []

            def fake_curl(url, dl_tmp, exp_size, _em, _lbl, _scale, _timeout):
                curl_calls.append(url)
                dl_tmp.write_bytes(ok_bytes)
                return len(ok_bytes), ok_sha

            dst = root / "out" / "llvm"
            with mock.patch.object(ob.urllib.request, "urlopen",
                                   side_effect=ob.urllib.error.URLError("SSL: CERTIFICATE_VERIFY_FAILED")), \
                 mock.patch.object(ob, "_find_system_curl", return_value="curl.exe"), \
                 mock.patch.object(ob, "_download_with_curl", side_effect=fake_curl), \
                 mock.patch.object(ob.time, "sleep", return_value=None):
                ob.download_and_extract_tool(
                    {"url": "https://example.invalid/llvm.zip", "size": len(ok_bytes), "sha256": ok_sha},
                    dst,
                    em,
                    label_prefix="Test Win LLVM",
                )
            self.assertEqual(curl_calls, ["https://example.invalid/llvm.zip"])
            self.assertEqual((dst / "bin" / "clang-cl.exe").read_bytes(), b"fake-clang-cl")

            # Integrity check must still reject wrong SHA-256 even after curl fallback
            with mock.patch.object(ob.urllib.request, "urlopen",
                                   side_effect=ob.urllib.error.URLError("SSL: CERTIFICATE_VERIFY_FAILED")), \
                 mock.patch.object(ob, "_find_system_curl", return_value="curl.exe"), \
                 mock.patch.object(ob, "_download_with_curl", side_effect=fake_curl), \
                 mock.patch.object(ob.time, "sleep", return_value=None):
                with self.assertRaises(RuntimeError):
                    ob.download_and_extract_tool(
                        {"url": "https://example.invalid/llvm.zip", "size": len(ok_bytes), "sha256": "f" * 64},
                        root / "out" / "llvm_bad",
                        em,
                        label_prefix="Test Win LLVM",
                    )

    def test_extract_fmod_msmp3_and_spu_schema_upgrade(self) -> None:
        em = ob.Emitter(json_mode=False)

        def _make_spu_elf(payload0: bytes, payload1: bytes, *, v0: int = 0x80, v1: int = 0x10000,
                          memsz1: int = 0x3E0, entry: int = 0x74A0, machine: int = 23,
                          ei_class: int = 1, ei_data: int = 2) -> bytes:
            ehdr_sz = 52
            phoff = ehdr_sz
            phent = 32
            phnum = 2
            off0 = 0x100
            off1 = off0 + ((len(payload0) + 0x7F) & ~0x7F)
            buf = bytearray(off1 + len(payload1) + 0x400)
            buf[0:4] = b"\x7fELF"
            buf[4] = ei_class
            buf[5] = ei_data
            buf[6] = 1
            struct.pack_into(">HHIIIIIHHHHHH", buf, 16,
                             2, machine, 1, entry, phoff, 0, 0, ehdr_sz, phent, phnum, 0, 0, 0)
            struct.pack_into(">IIIIIIII", buf, phoff,
                             1, off0, v0, v0, len(payload0), len(payload0), 5, 0x80)
            struct.pack_into(">IIIIIIII", buf, phoff + phent,
                             1, off1, v1, v1, len(payload1), memsz1, 6, 0x80)
            buf[off0 : off0 + len(payload0)] = payload0
            buf[off1 : off1 + len(payload1)] = payload1
            return bytes(buf)

        # 1. Exact reference path (matches spu_table.json fnv & sha256)
        raw0 = bytes((i * 17 + 3) & 0xFF for i in range(0xFF10))
        raw1 = bytes((i * 29 + 7) & 0xFF for i in range(0x10))
        pic_exact = _make_spu_elf(raw0, raw1)
        exact_slice = pic_exact[0x100 : 0x100 + 66432]
        table = {
            "jobs": {
                "fmod_msmp3": {
                    "base": "0x19AF0",
                    "entry": "0x20F10",
                    "code_end": "0x248B0",
                    "overlay_sig": True,
                    "size": 66432,
                    "fnv": f"0x{ob._spu_fnv1a64(exact_slice):016X}",
                    "sha256": hashlib.sha256(exact_slice).hexdigest(),
                }
            }
        }
        res_exact = ob.extract_fmod_msmp3_from_flash(pic_exact, table, em)
        self.assertIsNotNone(res_exact)
        out_b, meta, is_exact = res_exact
        self.assertTrue(is_exact)
        self.assertEqual(out_b, exact_slice)
        self.assertEqual(meta["base"], "0x19AF0")
        self.assertEqual(meta["entry"], "0x20F10")
        self.assertEqual(meta["code_end"], "0x248B0")
        self.assertTrue(meta["overlay_sig"])

        # 2. Modified firmware fallback (PT_LOAD assembly, entry rebased, no hardcoded code_end)
        mod0 = bytes((i * 13 + 5) & 0xFF for i in range(0x4000))
        mod1 = b"\xDE\xAD\xBE\xEF" * 4
        pic_mod = _make_spu_elf(mod0, mod1, v0=0x100, v1=0x4200, memsz1=0x120, entry=0x1104)
        res_mod = ob.extract_fmod_msmp3_from_flash(pic_mod, table, em)
        self.assertIsNotNone(res_mod)
        out_m, meta_m, is_exact_m = res_mod
        self.assertFalse(is_exact_m)
        self.assertEqual(len(out_m) % 128, 0)
        self.assertEqual(out_m[:len(mod0)], mod0)
        self.assertEqual(out_m[0x4200 - 0x100 : 0x4200 - 0x100 + len(mod1)], mod1)
        self.assertEqual(meta_m["entry"], f"0x{0x19AF0 + (0x1104 - 0x100):X}")
        self.assertNotIn("code_end", meta_m)
        self.assertTrue(meta_m["overlay_sig"])

        # 3. Invalid / non-SPU / truncated / hole / BSS / non-exec entry inputs safely return None
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(b"not an elf", table, em))
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(_make_spu_elf(mod0, mod1, machine=21), table, em))
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(_make_spu_elf(mod0, mod1, ei_data=1), table, em))
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(pic_mod[:40], table, em))
        # Entry inside hole between PT_LOAD segments (0x4100..0x41FF)
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(
            _make_spu_elf(mod0, mod1, v0=0x100, v1=0x4200, memsz1=0x120, entry=0x4180), table, em))
        # Entry inside RW- data/BSS segment (non-executable)
        self.assertIsNone(ob.extract_fmod_msmp3_from_flash(
            _make_spu_elf(mod0, mod1, v0=0x100, v1=0x4200, memsz1=0x120, entry=0x4240), table, em))

        # 4. spu_schema upgrade detection + flashMP3.pic discovery + content-based fingerprint
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data_dir = root / "data"
            data_dir.mkdir()
            mod_name = "overedv_game.dll" if os.name == "nt" else "overedv_game.so"
            (data_dir / mod_name).write_bytes(b"fake-mod")
            dev_ext = root / "dev_flash" / "sys" / "external"
            dev_ext.mkdir(parents=True)
            (dev_ext / "flashMP3.pic").write_bytes(pic_mod)

            # Old v0.1.4-alpha manifest (no spu_schema) -> must report already_built=False
            (data_dir / "build_manifest.json").write_text(
                json.dumps({"version": ob.OVEREDV_MANIFEST_VERSION, "abi": ob.OVEREDV_SPLIT_ABI}),
                encoding="utf-8",
            )
            with mock.patch.object(ob, "find_rpcs3_dirs", return_value=[]):
                info_old = ob.scan_environment(data_dir, ROOT, firmware_dir=str(root / "dev_flash"))
            self.assertFalse(info_old["already_built"])
            self.assertEqual(info_old["firmware"]["flash_mp3_pic"], str((dev_ext / "flashMP3.pic").resolve()))

            # Stale previous spu_schema (e.g. v0.5.0-beta schema 4 -> schema 5) -> already_built=False
            (data_dir / "build_manifest.json").write_text(
                json.dumps({
                    "version": ob.OVEREDV_MANIFEST_VERSION,
                    "abi": ob.OVEREDV_SPLIT_ABI,
                    "spu_schema": ob.OVEREDV_SPU_SCHEMA - 1,
                }),
                encoding="utf-8",
            )
            with mock.patch.object(ob, "find_rpcs3_dirs", return_value=[]):
                info_stale = ob.scan_environment(data_dir, ROOT, firmware_dir=str(root / "dev_flash"))
            self.assertFalse(info_stale["already_built"])

            # Updated manifest with current spu_schema -> already_built=True
            (data_dir / "build_manifest.json").write_text(
                json.dumps({
                    "version": ob.OVEREDV_MANIFEST_VERSION,
                    "abi": ob.OVEREDV_SPLIT_ABI,
                    "spu_schema": ob.OVEREDV_SPU_SCHEMA,
                }),
                encoding="utf-8",
            )
            with mock.patch.object(ob, "find_rpcs3_dirs", return_value=[]):
                info_new = ob.scan_environment(data_dir, ROOT, firmware_dir=str(root / "dev_flash"))
            self.assertTrue(info_new["already_built"])

            # Content-based toolkit fingerprint must survive mtime changes (AppImage rebuilds)
            fake_src = root / "src"
            fake_sdk = root / "sdk"
            (fake_src / "port").mkdir(parents=True)
            (fake_sdk / "include").mkdir(parents=True)
            hdr = fake_sdk / "include" / "demo.h"
            hdr.write_text("/* v1 */\n", encoding="utf-8")
            fp1 = ob.compute_toolkit_fingerprint(fake_src, fake_sdk, mode="compile")
            os.utime(hdr, (time.time() + 120, time.time() + 120))
            fp2 = ob.compute_toolkit_fingerprint(fake_src, fake_sdk, mode="compile")
            self.assertEqual(fp1, fp2)
            hdr.write_text("/* v2 */\n", encoding="utf-8")
            fp3 = ob.compute_toolkit_fingerprint(fake_src, fake_sdk, mode="compile")
            self.assertNotEqual(fp1, fp3)

    def test_release_bundles_stage_all_builder_port_sources(self) -> None:
        builder_src = (ROOT / "scripts" / "overedv_builder.py").read_text(encoding="utf-8")
        appimage_sh = (ROOT / "scripts" / "build_appimage.sh").read_text(encoding="utf-8")
        release_yml = (ROOT / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8")
        port_files = set(re.findall(r'src_root\s*/\s*"port"\s*/\s*"([^"]+)"', builder_src))
        script_files = set()
        for spec in ob.TITLE_SPECS.values():
            for key in ("spu_hooks_src", "edge_hooks_src", "ppu_hooks_src"):
                rel = spec.get(key)
                if rel:
                    port_files.add(Path(rel).name)
            script_files.add(Path(spec["spu_table_rel"]).name)
        self.assertIn("acv_ppu_hooks.c", port_files)
        self.assertIn("acvd_spu_hooks.c", port_files)
        self.assertIn("acvd_edge_hooks.c", port_files)
        self.assertIn("acvd_ppu_hooks.c", port_files)
        self.assertIn("acvd_spu_table.json", script_files)
        for fn in sorted(port_files):
            self.assertIn(fn, appimage_sh, f"{fn} missing from scripts/build_appimage.sh staging list")
            self.assertIn(fn, release_yml, f"{fn} missing from .github/workflows/release.yml staging list")
        for fn in sorted(script_files):
            self.assertIn(fn, appimage_sh, f"{fn} missing from scripts/build_appimage.sh staging list")
            self.assertIn(fn, release_yml, f"{fn} missing from .github/workflows/release.yml staging list")

    def test_windows_subprocesses_never_inherit_invalid_stdin(self) -> None:
        # Regression guard for Issue #11 ([WinError 6] The handle is invalid):
        # Every subprocess call in builder scripts must pass stdin=subprocess.DEVNULL,
        # and Win32 CreateProcessW setup launchers must never pass INVALID_HANDLE_VALUE
        # or forward an unchecked STD_INPUT_HANDLE into si.hStdInput.
        for rel in ("scripts/overedv_builder.py", "scripts/build_spu_jobs.py"):
            src = (ROOT / rel).read_text(encoding="utf-8")
            tree = ast.parse(src, filename=rel)
            checked = 0
            for node in ast.walk(tree):
                if not isinstance(node, ast.Call):
                    continue
                fn = node.func
                if (
                    isinstance(fn, ast.Attribute)
                    and isinstance(fn.value, ast.Name)
                    and fn.value.id == "subprocess"
                    and fn.attr in ("Popen", "run", "check_output", "call", "check_call")
                ):
                    checked += 1
                    stdin_kw = next((kw for kw in node.keywords if kw.arg == "stdin"), None)
                    self.assertIsNotNone(
                        stdin_kw,
                        f"{rel}:{node.lineno}: subprocess.{fn.attr}() missing stdin=subprocess.DEVNULL",
                    )
                    val = stdin_kw.value
                    self.assertTrue(
                        isinstance(val, ast.Attribute)
                        and isinstance(val.value, ast.Name)
                        and val.value.id == "subprocess"
                        and val.attr == "DEVNULL",
                        f"{rel}:{node.lineno}: subprocess.{fn.attr}() must pass stdin=subprocess.DEVNULL",
                    )
            self.assertGreater(checked, 0, f"Expected subprocess calls in {rel}")

        for rel in ("port/overedv_setup_gui.cpp", "port/acv_setup_engine.h"):
            cpp = (ROOT / rel).read_text(encoding="utf-8")
            self.assertNotIn("hStdInput = INVALID_HANDLE_VALUE", cpp, f"{rel} sets invalid Win32 hStdInput")
            self.assertNotIn(
                "hStdInput = GetStdHandle(STD_INPUT_HANDLE)",
                cpp,
                f"{rel} forwards unchecked STD_INPUT_HANDLE into child CreateProcessW",
            )

    def test_disk_space_preflight_blocks_low_space_and_allows_sufficient_space(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            dd = Path(td) / "data"
            dd.mkdir()
            info_fresh = {
                "disc": {"ok": True, "kind": "dir", "path": str(dd)},
                "eboot": {"status": "auto_download"},
                "compiler": {"status": "auto_download"},
                "already_built": False,
            }
            req = ob.estimate_required_build_bytes(dd, info_fresh)
            self.assertGreater(req, 2 * (1024 ** 3))

            # Low disk space must fail cleanly with actionable CHANGE FOLDER hint
            fake_low = mock.Mock(total=10 * 1024**3, used=9 * 1024**3, free=256 * 1024**2)
            with mock.patch.object(ob.shutil, "disk_usage", return_value=fake_low):
                ok, free_b, req_b, msg = ob.check_disk_space_preflight(dd, info_fresh)
                self.assertFalse(ok)
                self.assertEqual(free_b, 256 * 1024**2)
                self.assertEqual(req_b, req)
                self.assertIn("CHANGE FOLDER", msg)

            # Sufficient free space must pass
            fake_ok = mock.Mock(total=100 * 1024**3, used=20 * 1024**3, free=20 * 1024**3)
            with mock.patch.object(ob.shutil, "disk_usage", return_value=fake_ok):
                ok, free_b, req_b, msg = ob.check_disk_space_preflight(dd, info_fresh)
                self.assertTrue(ok)
                self.assertEqual(free_b, 20 * 1024**3)
                self.assertIn("free", msg)

    def test_os_agnostic_compiler_env_and_windows_rpcs3_hardening(self) -> None:
        from unittest import mock

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # 1. compiler_subprocess_env scrubs host compiler pollution, redirects TMP,
            #    and only prepends non-system <prefix>/lib containing libxml2.so*
            fake_tool = root / "llvm" / "bin" / "clang"
            fake_tool.parent.mkdir(parents=True)
            fake_tool.write_text("", encoding="utf-8")
            fake_lib = root / "llvm" / "lib"
            fake_lib.mkdir(parents=True)
            (fake_lib / "libxml2.so.2").write_bytes(b"")
            tmp_dir = root / "work" / "tmp"

            polluted = {
                "CL": "/DFOO",
                "_CL_": "/DBAR",
                "LINK": "/OPT:REF",
                "_LINK_": "/DEBUG",
                "INCLUDE": "/bad/inc",
                "LIB": "/bad/lib",
                "CPATH": "/bad/cpath",
                "C_INCLUDE_PATH": "/bad/c",
                "CPLUS_INCLUDE_PATH": "/bad/cxx",
                "TMPDIR": "/small/tmp",
            }
            with mock.patch.dict(os.environ, polluted, clear=False):
                env = ob.compiler_subprocess_env(str(fake_tool), tmp_dir=tmp_dir)
                for bad_k in ("CL", "_CL_", "LINK", "_LINK_", "INCLUDE", "LIB",
                              "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"):
                    self.assertNotIn(bad_k, env)
                self.assertEqual(env["LC_NUMERIC"], "C")
                self.assertEqual(env["TMPDIR"], str(tmp_dir))
                self.assertEqual(env["TEMP"], str(tmp_dir))
                self.assertEqual(env["TMP"], str(tmp_dir))
                if os.name != "nt":
                    self.assertTrue(env.get("LD_LIBRARY_PATH", "").startswith(str(fake_lib)))

            # System /usr/bin/clang must NOT prepend /usr/lib to LD_LIBRARY_PATH
            if os.name != "nt":
                sys_env = ob.compiler_subprocess_env("/usr/bin/clang", tmp_dir=tmp_dir)
                self.assertFalse(sys_env.get("LD_LIBRARY_PATH", "").startswith("/usr/lib"))

            # 2. find_rpcs3_binary finds portable Windows rpcs3.exe directly inside rd
            portable_rd = root / "RPCS3_Portable"
            portable_rd.mkdir()
            (portable_rd / "rpcs3.exe").write_bytes(b"MZ")
            with mock.patch.object(ob, "_is_windows", return_value=True), \
                 mock.patch.object(ob.shutil, "which", return_value=None):
                found = ob.find_rpcs3_binary([portable_rd])
                self.assertEqual(found, str(portable_rd / "rpcs3.exe"))

            # 3. Windows decrypt_with_rpcs3 avoids QT_QPA_PLATFORM=offscreen and --no-gui,
            #    ensures trailing backslash on RPCS3_CONFIG_DIR, uses relative cwd args, and cleans up.
            f1 = root / "EBOOT.BIN"
            f1.write_bytes(b"SCE\x00" + b"\x00" * 32)
            win_calls: list[tuple[list[str], dict[str, str], str | None]] = []

            def fake_win_run(cmd, env=None, cwd=None, **_kw):
                e = dict(env or {})
                win_calls.append((list(cmd), e, str(cwd) if cwd else None))
                # Write decrypted EBOOT.elf beside relative filename inside cwd
                if cwd:
                    (Path(cwd) / "EBOOT.elf").write_bytes(b"\x7fELF\x02\x02\x01\x00")
                return mock.Mock(returncode=0, stdout="", stderr="")

            work_unlock = root / "unlock"
            with mock.patch.object(ob, "_is_windows", return_value=True), \
                 mock.patch.object(ob.subprocess, "run", side_effect=fake_win_run):
                em = ob.Emitter(json_mode=False)
                res = ob.decrypt_with_rpcs3(str(portable_rd / "rpcs3.exe"), [f1], work_unlock, em)
                self.assertIn(f1, res)
                self.assertTrue(res[f1].is_file())
                self.assertEqual(res[f1].name, "EBOOT.elf")
                self.assertEqual(len(win_calls), 1)
                cmd, env_used, cwd_used = win_calls[0]
                self.assertNotIn("--no-gui", cmd)
                self.assertNotIn("QT_QPA_PLATFORM", env_used)
                self.assertTrue(env_used["RPCS3_CONFIG_DIR"].endswith("\\"))
                self.assertIsNotNone(cwd_used)
                self.assertIn("EBOOT.BIN", cmd)
                # Ensure per-PID staging dirs were cleaned up in finally
                leftovers = [p.name for p in work_unlock.iterdir() if p.name.startswith(("in_", "rpcs3_cfg_"))]
                self.assertEqual(leftovers, [])

    def test_acvd_title_spec_and_multi_title_scan_isolation(self) -> None:
        # Verify ACVD title spec, SPU manifest, and isolated <data_dir>/acvd/ layout
        acv_spec = ob.get_title_spec("acv")
        acvd_spec = ob.get_title_spec("acvd")
        self.assertEqual(acv_spec["title_id"], "BLUS30516")
        self.assertEqual(acvd_spec["title_id"], "BLUS31194")
        self.assertEqual(acvd_spec["update_ver"], "01.02")
        self.assertEqual(acvd_spec["module_stem"], "overedvd_game")
        self.assertEqual(acvd_spec["data_subdir"], "acvd")
        self.assertEqual(ob.get_title_spec("vd")["key"], "acvd")
        self.assertEqual(ob.get_title_spec("BLUS31194")["key"], "acvd")

        acvd_table = ob.load_spu_table(ROOT, title="acvd")
        self.assertEqual(acvd_table["title"]["title_id"], "BLUS31194")
        self.assertEqual(acvd_table["title"]["version"], "01.02")
        self.assertGreaterEqual(len(acvd_table["overlays"]), 30)
        self.assertEqual(acvd_table["jc_jobs"][0]["name"], "jc_01B89580")

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data_dir = root / "data"
            acvd_dir = ob.title_work_root(data_dir, "acvd")
            self.assertEqual(acvd_dir, data_dir / "acvd")

            # Create minimal valid PARAM.SFO for BLUS31194 (accepted by acvd, rejected by acv)
            def write_sfo(dst: Path, title_id: str, title_name: str) -> None:
                dst.parent.mkdir(parents=True, exist_ok=True)
                keys = b"TITLE\x00TITLE_ID\x00"
                # 4-byte aligned
                keys_padded = keys + b"\x00" * ((4 - len(keys) % 4) % 4)
                val_title = title_name.encode("utf-8") + b"\x00"
                val_tid = title_id.encode("utf-8") + b"\x00"
                val_title_p = val_title + b"\x00" * ((4 - len(val_title) % 4) % 4)
                val_tid_p = val_tid + b"\x00" * ((4 - len(val_tid) % 4) % 4)
                key_tbl_off = 20 + 2 * 16
                data_tbl_off = key_tbl_off + len(keys_padded)
                hdr = struct.pack("<4sIIII", b"\x00PSF", 0x00000101, key_tbl_off, data_tbl_off, 2)
                e0 = struct.pack("<HHIII", 0, 0x0204, len(val_title), len(val_title_p), 0)
                e1 = struct.pack("<HHIII", 6, 0x0204, len(val_tid), len(val_tid_p), len(val_title_p))
                dst.write_bytes(hdr + e0 + e1 + keys_padded + val_title_p + val_tid_p)

            vd_disc = root / "vd_disc"
            write_sfo(vd_disc / "PS3_GAME" / "PARAM.SFO", "BLUS31194", "Armored Core: Verdict Day")
            ok_vd, tid_vd, _ = ob.validate_disc_dir(vd_disc, title="acvd")
            self.assertTrue(ok_vd)
            self.assertEqual(tid_vd, "BLUS31194")
            ok_acv, tid_acv, msg_acv = ob.validate_disc_dir(vd_disc, title="acv")
            self.assertFalse(ok_acv)
            self.assertEqual(tid_acv, "BLUS31194")
            self.assertIn("BLUS30516", msg_acv)

            # Shared firmware placed under root ACV <data_dir>/work/firmware must be auto-found by ACVD scan
            fw_dir = data_dir / "work" / "firmware"
            fw_dir.mkdir(parents=True)
            def _make_valid_prx(tag: bytes) -> bytes:
                buf = bytearray(16384)
                buf[:4] = b"\x7fELF"
                buf[4] = 2  # ELFCLASS64
                buf[5] = 2  # ELFDATA2MSB
                struct.pack_into(">HH", buf, 16, 0xFFA4, 0x0015)  # ET_SCE_PRX, EM_PPC64
                struct.pack_into(">Q", buf, 0x20, 0x40)           # e_phoff
                struct.pack_into(">HH", buf, 0x36, 0x38, 2)       # e_phentsize, e_phnum
                struct.pack_into(">IIQQQQQQ", buf, 0x40, 1, 5, 0x100, 0, 0x200, 0x2000, 0x2200, 0x1000)
                struct.pack_into(">IIQQQQQQ", buf, 0x40 + 0x38, 0x700000A4, 0, 0x2100, 0, 0, 24 * 4, 0, 4)
                buf[0x200:0x200 + len(tag)] = tag
                return bytes(buf)
            (fw_dir / "libsre.prx").write_bytes(_make_valid_prx(b"SHARED_LIBSRE"))
            (fw_dir / "libspurs_jq.prx").write_bytes(_make_valid_prx(b"SHARED_JQ"))

            # Build manifest in <data_dir>/acvd/ must mark ACVD built without affecting ACV
            acvd_dir.mkdir(parents=True, exist_ok=True)
            mod_name = "overedvd_game.dll" if os.name == "nt" else "overedvd_game.so"
            (acvd_dir / mod_name).write_bytes(b"\x7fELF")
            (acvd_dir / "build_manifest.json").write_text(
                json.dumps({
                    "version": ob.OVEREDV_MANIFEST_VERSION,
                    "abi": ob.OVEREDV_SPLIT_ABI,
                    "spu_schema": ob.OVEREDV_SPU_SCHEMA,
                    "title": "acvd",
                    "title_id": "BLUS31194",
                }),
                encoding="utf-8",
            )
            with mock.patch.object(ob, "find_rpcs3_dirs", return_value=[]):
                vd_info = ob.scan_environment(data_dir, ROOT, vfs_root=str(vd_disc), title="acvd")
                acv_info = ob.scan_environment(data_dir, ROOT, title="acv")
            self.assertEqual(vd_info["title"], "acvd")
            self.assertEqual(vd_info["title_id"], "BLUS31194")
            self.assertTrue(vd_info["disc"]["ok"])
            self.assertTrue(vd_info["firmware"]["ok"])
            self.assertEqual(vd_info["firmware"]["status"], "decrypted")
            self.assertEqual(Path(vd_info["firmware"]["libsre_prx"]).parent, fw_dir.resolve())
            self.assertTrue(vd_info["already_built"])
            self.assertTrue(str(vd_info["game_module"]).endswith(mod_name))
            self.assertEqual(vd_info["eboot"]["status"], "auto_download")
            self.assertFalse(acv_info["already_built"])

    def test_stage_dlc_dir_and_rifkeys_shadows_edats_without_mutating_src(self):
        import rap2rifkey

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            dlc_src = root / "rpcs3_dlc" / "BLUS31194_DLC"
            (dlc_src / "USRDIR" / "license").mkdir(parents=True)
            (dlc_src / "USRDIR" / "sound").mkdir(parents=True)
            (dlc_src / "USRDIR" / "sound" / "big.fsb").write_bytes(b"SOUND")

            # Construct minimal synthetic NPD v4 license-2 EDAT header (no real keys/assets)
            cid = b"UP0700-BLUS31194_00-TESTCONTENT00001"
            hdr = bytearray(0x60)
            hdr[0:4] = b"NPD\x00"
            hdr[4:8] = (4).to_bytes(4, "big")
            hdr[8:12] = (2).to_bytes(4, "big")
            hdr[0x10:0x10 + len(cid)] = cid
            edat_src = dlc_src / "USRDIR" / "license" / "test_pack.bin.edat"
            edat_src.write_bytes(bytes(hdr))

            exdata = root / "exdata"
            exdata.mkdir()
            synthetic_rap = bytes(range(16))
            rap_file = exdata / (cid.decode("ascii") + ".rap")
            rap_file.write_bytes(synthetic_rap)

            dlc_dst = root / "staged" / "BLUS31194_DLC"
            dlc_dst.parent.mkdir(parents=True)
            if os.name != "nt":
                # Simulate existing legacy top-level symlink to RPCS3 DLC dir
                os.symlink(dlc_src, dlc_dst)

            derived = ob.stage_dlc_dir_and_rifkeys(dlc_src, dlc_dst, exdata, [rap_file])
            self.assertEqual(derived, 1)

            # Original RPCS3 source directory must remain untouched (no .rifkey written there)
            self.assertFalse(Path(str(edat_src) + ".rifkey").exists())

            # Staged directory must contain the derived 16-byte .rifkey matching rap2rifkey
            rif_dst = dlc_dst / "USRDIR" / "license" / "test_pack.bin.edat.rifkey"
            self.assertTrue(rif_dst.is_file())
            self.assertEqual(rif_dst.read_bytes(), rap2rifkey.rap_to_rif(synthetic_rap))
            self.assertTrue((dlc_dst / "USRDIR" / "sound" / "big.fsb").is_file())

            # Second run must be idempotent (0 newly derived)
            self.assertEqual(ob.stage_dlc_dir_and_rifkeys(dlc_src, dlc_dst, exdata, [rap_file]), 0)

    def test_browse_rpcs3_appimage_picker_and_home_discovery(self) -> None:
        # 1. Inline Hub Browse RPCS3 must open a file picker (pick_file=true) with
        #    Qt kdialog filter syntax so .AppImage executables are selectable.
        menu_src = (ROOT / "port" / "acv_menu.cpp").read_text(encoding="utf-8")
        idx = menu_src.find("action_id == ACT_SETUP_BROWSE_RPCS3")
        self.assertGreater(idx, 0)
        snippet = menu_src[idx:idx + 500]
        self.assertIn("pick_os_path_native(hwnd, true,", snippet)
        self.assertIn("*.AppImage", snippet)
        self.assertIn(";;All Files (*)", snippet)

        # 2. Passing an explicit RPCS3 .AppImage to scan_system() must keep that binary
        #    and also search its sibling <AppImage>.home/.config/rpcs3 for dev_flash/saves.
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data_dir = root / "data"
            data_dir.mkdir()
            app_dir = root / "emulators"
            app_dir.mkdir()
            appimage = app_dir / "rpcs3-v0.0.43-linux64.AppImage"
            appimage.write_bytes(b"#!/bin/sh\n")
            if os.name != "nt":
                appimage.chmod(0o755)
            portable_cfg = Path(str(appimage) + ".home") / ".config" / "rpcs3"
            (portable_cfg / "dev_flash" / "sys" / "external").mkdir(parents=True)

            info = ob.scan_environment(
                data_dir,
                ROOT,
                rpcs3_bin=str(appimage),
                title="acvd",
            )
            self.assertEqual(info["rpcs3"]["binary"], str(appimage))
            self.assertIn(str(portable_cfg.resolve()), [str(Path(d).resolve()) for d in info["rpcs3"]["dirs"]])

            # 3. Existing ACV installs whose acv_paths.env only saved PS3_DEV_FLASH
            #    (no RPCS3_DIR) must still auto-discover the RPCS3 root and sibling AppImage
            #    when scanning ACVD without --rpcs3.
            (data_dir / "gamedata").mkdir(parents=True, exist_ok=True)
            ob.write_env_file(
                data_dir / "gamedata" / "acv_paths.env",
                {"PS3_DEV_FLASH": str(portable_cfg / "dev_flash")},
            )
            rpcs3_dirs_auto = ob.find_rpcs3_dirs([data_dir / "acvd", data_dir])
            self.assertIn(str(portable_cfg.resolve()), [str(Path(d).resolve()) for d in rpcs3_dirs_auto])
            if os.name == "nt":
                win_exe = app_dir / "rpcs3.exe"
                win_exe.write_bytes(b"MZ")
                self.assertEqual(ob.find_rpcs3_binary(rpcs3_dirs_auto), str(win_exe))
            else:
                self.assertEqual(ob.find_rpcs3_binary(rpcs3_dirs_auto), str(appimage))

    def test_lift_stamps_unlinked_before_mutation_and_spu_schema_6(self) -> None:
        # Regression test for Issue #21 / #30 poisoned .lift_spu.stamp cache bug:
        #   1. OVEREDV_SPU_SCHEMA must be >= 6 so v0.9.5/v0.9.6 installs whose
        #      .lift_spu.stamp matched v0.9.4 after an interrupted Step-3 relift
        #      are forced to cleanly relift SPU images and overlays.
        #   2. Every lift step (PPU, PRX, SPU) in cmd_build must unlink its
        #      .lift_*.stamp BEFORE mutating any lifted files so an interrupted
        #      build can never leave mutated files behind a valid old stamp.
        self.assertGreaterEqual(ob.OVEREDV_SPU_SCHEMA, 6)
        builder_src = (ROOT / "scripts" / "overedv_builder.py").read_text(encoding="utf-8")
        self.assertRegex(
            builder_src,
            r"ppu_stamp\.unlink\(missing_ok=True\)\s+for stale in recomp_dir\.glob",
        )
        self.assertRegex(
            builder_src,
            r"prx_stamp\.unlink\(missing_ok=True\)\s+for idx_m,",
        )
        self.assertRegex(
            builder_src,
            r"spu_stamp\.unlink\(missing_ok=True\)\s+_run_logged\(\s*\[\s*sys\.executable,\s*\"-B\",\s*str\(tools\s*/\s*\"extract_spu_images\.py\"\)",
        )
        for ov_table in ("spu_table.json", "acvd_spu_table.json"):
            tbl = json.loads((ROOT / "scripts" / ov_table).read_text(encoding="utf-8"))
            edge_ovs = [o for o in tbl.get("overlays", []) if o.get("name") == "jq_edgegeom"]
            self.assertEqual(len(edge_ovs), 1)
            nh = edge_ovs[0].get("native_hooks", {})
            nb = edge_ovs[0].get("native_blocks", {})
            self.assertEqual(nb.get("0x0128-0x012C"), "acv_hook_edge_job_end_{slot}")
            self.assertEqual(nh.get("0x1F28"), "acv_hook_edge_alloc_gate_{slot}")
            self.assertEqual(nh.get("0x2008"), "acv_hook_edge_alloc_done_{slot}")

    def test_issue70_pup_flash_mp3_pic_stages_dev_flash_without_rpcs3(self) -> None:
        # Regression test for Issue #70B: when firmware comes from Sony PS3UPDAT.PUP
        # (info["firmware"]["dev_flash"] == "" while flash_mp3_pic_dst exists in
        # work/firmware/flashMP3.pic), cmd_build must still stage
        # <title_dir>/gamedata/dev_flash/sys/external/flashMP3.pic and write PS3_DEV_FLASH.
        builder_src = (ROOT / "scripts" / "overedv_builder.py").read_text(encoding="utf-8")
        self.assertIn("if flash_mp3_pic_dst.is_file():", builder_src)
        self.assertIn('if "PS3_DEV_FLASH" not in env_kv:', builder_src)

    def test_issue63_multi_sku_disc_and_update_fingerprinting(self) -> None:
        import ps3_iso

        # 1. All 12 regional & PSN SKUs exist in SKU_CATALOG and match port/overed_sku.h
        self.assertEqual(len(ob.SKU_CATALOG), 12)
        sku_header = (ROOT / "port" / "overed_sku.h").read_text(encoding="utf-8")
        for serial, meta in ob.SKU_CATALOG.items():
            self.assertIn(f'"{serial}"', sku_header)
            self.assertEqual(ob.get_title_spec(serial)["key"], meta["title_key"])

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data_dir = root / "data"

            # 2. Valid US BLUS30516 v01.00 & BLUS31194 v01.00 disc folders report region + APP_VER
            acv_us = root / "acv_us"
            (acv_us / "PS3_GAME" / "USRDIR").mkdir(parents=True)
            (acv_us / "PS3_GAME" / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLUS30516",
                "TITLE": "ARMORED CORE V",
                "APP_VER": "01.00",
                "CATEGORY": "DG",
            }))
            (acv_us / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").write_bytes(b"SCE\x00" + b"\xAA" * 64)
            fp_us = ob.fingerprint_disc_dir(acv_us, title="acv")
            self.assertTrue(fp_us["ok"])
            self.assertEqual(fp_us["title_id"], "BLUS30516")
            self.assertEqual(fp_us["region"], "US")
            self.assertEqual(fp_us["app_ver"], "01.00")
            self.assertIn("US v01.00", str(fp_us["message"]))

            # 3. Regional SKUs (JP BLJM60378, Asia BLAS50448, JP ACVD BLJM61014, PSN NPUB31245)
            for serial, title_key, exp_region, exp_roadmap in (
                ("BLJM60378", "acv",  "Japan",          "#64"),
                ("BLAS50448", "acv",  "Asia",           "#65"),
                ("BLJM61014", "acvd", "Japan",          "#64"),
                ("BLAS50618", "acvd", "Asia",           "#65"),
                ("NPUB31245", "acvd", "US PSN Digital", "#65"),
            ):
                reg_dir = root / f"disc_{serial}"
                (reg_dir / "PS3_GAME").mkdir(parents=True)
                (reg_dir / "PS3_GAME" / "PARAM.SFO").write_bytes(make_param_sfo({
                    "TITLE_ID": serial,
                    "TITLE": "ARMORED CORE",
                    "APP_VER": "01.00",
                }))
                ok_r, tid_r, msg_r = ob.validate_disc_dir(reg_dir, title=title_key)
                self.assertFalse(ok_r)
                self.assertEqual(tid_r, serial)
                self.assertIn(exp_region, msg_r)
                self.assertIn(exp_roadmap, msg_r)

            # 4. Cross-title mixup on folder & ISO (e.g. Verdict Day BLUS31194 on ACV tab & vice versa)
            sfo_vd = make_param_sfo({"TITLE_ID": "BLUS31194", "TITLE": "Armored Core: Verdict Day", "APP_VER": "01.00"})
            iso_vd = root / "vd.dec.iso"
            iso_vd.write_bytes(_build_joliet_iso(sfo_vd, b"SCE\x00" + b"\x22" * 64, [b"x"]))
            vd_iso_ok = ps3_iso.inspect_ps3_iso(iso_vd, expected_title_id="BLUS31194")
            self.assertTrue(vd_iso_ok["ok"], vd_iso_ok)
            vd_on_acv = ps3_iso.inspect_ps3_iso(iso_vd, expected_title_id="BLUS30516")
            self.assertFalse(vd_on_acv["ok"])
            self.assertIn("Armored Core: Verdict Day", vd_on_acv["message"])
            self.assertIn("Overed Hub", vd_on_acv["message"])

            # 5. Mistakenly pointing Card 1 (Disc Folder) at a CATEGORY=GD patch directory
            patch_as_disc = root / "patch_only"
            (patch_as_disc / "USRDIR" / "bind").mkdir(parents=True)
            (patch_as_disc / "USRDIR" / "bind" / "patch.bnd").write_bytes(b"BND3")
            (patch_as_disc / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLUS30516",
                "TITLE": "ARMORED CORE V",
                "APP_VER": "01.03",
                "CATEGORY": "GD",
            }))
            ok_gd, _, msg_gd = ob.validate_disc_dir(patch_as_disc, title="acv")
            self.assertFalse(ok_gd)
            self.assertIn("CATEGORY=GD", msg_gd)

            # 6. Rejecting unpatched v01.00 disc EBOOT, outdated v01.01 update, modded v01.02 EBOOT,
            #    and cross-title / outdated .pkg files on Card 2 (--eboot)
            with mock.patch.object(ob, "find_rpcs3_dirs", return_value=[]):
                # 6a. Unpatched v01.00 retail disc EBOOT
                sc_unpatched = ob.scan_environment(
                    data_dir, ROOT,
                    vfs_root=str(acv_us),
                    eboot_path=str(acv_us / "PS3_GAME" / "USRDIR" / "EBOOT.BIN"),
                    title="acv",
                )
                self.assertFalse(sc_unpatched["eboot"]["ok"])
                self.assertEqual(sc_unpatched["eboot"]["status"], "mismatch")
                self.assertIn("Unpatched retail disc EBOOT", sc_unpatched["eboot"]["message"])

                # 6b. Outdated BLUS30516 v01.01 update folder
                upd_0101 = root / "game_0101"
                (upd_0101 / "USRDIR" / "bind").mkdir(parents=True)
                (upd_0101 / "USRDIR" / "bind" / "patch.bnd").write_bytes(b"BND3")
                (upd_0101 / "USRDIR" / "EBOOT.BIN").write_bytes(b"SCE\x00" + b"\x33" * 64)
                (upd_0101 / "PARAM.SFO").write_bytes(make_param_sfo({
                    "TITLE_ID": "BLUS30516",
                    "TITLE": "ARMORED CORE V",
                    "APP_VER": "01.01",
                    "CATEGORY": "GD",
                }))
                sc_outdated = ob.scan_environment(
                    data_dir, ROOT, vfs_root=str(acv_us), eboot_path=str(upd_0101), title="acv"
                )
                self.assertFalse(sc_outdated["eboot"]["ok"])
                self.assertEqual(sc_outdated["eboot"]["detected_version"], "01.01")
                self.assertIn("Outdated update EBOOT", sc_outdated["eboot"]["message"])

                # 6c. Modded BLUS31194 v01.02 EBOOT (matching SFO version, wrong SHA-256)
                mod_0102 = root / "vd_mod_0102"
                (mod_0102 / "USRDIR" / "bind").mkdir(parents=True)
                (mod_0102 / "USRDIR" / "bind" / "patch.bnd").write_bytes(b"BND3")
                (mod_0102 / "USRDIR" / "EBOOT.BIN").write_bytes(b"SCE\x00" + b"\x44" * 64)
                (mod_0102 / "PARAM.SFO").write_bytes(make_param_sfo({
                    "TITLE_ID": "BLUS31194",
                    "TITLE": "Armored Core: Verdict Day",
                    "APP_VER": "01.02",
                    "CATEGORY": "GD",
                }))
                sc_modded = ob.scan_environment(
                    data_dir, ROOT, eboot_path=str(mod_0102), title="acvd"
                )
                self.assertFalse(sc_modded["eboot"]["ok"])
                self.assertIn("Modified or non-retail BLUS31194 v01.02 EBOOT", sc_modded["eboot"]["message"])

                # 6d. Cross-title PKG & outdated PKG Content-ID rejection
                def make_pkg_stub(dst: Path, cid: str) -> Path:
                    hdr = bytearray(0xA0)
                    hdr[:4] = b"\x7fPKG"
                    cid_b = cid.encode("ascii")[:0x2F]
                    hdr[0x30:0x30 + len(cid_b)] = cid_b
                    dst.write_bytes(bytes(hdr))
                    return dst

                wrong_title_pkg = make_pkg_stub(
                    root / "UP0700-BLUS31194_00-ACVDDGPATCH00102-A0102-V0100-PE.pkg",
                    "UP0700-BLUS31194_00-ACVDDGPATCH00102",
                )
                sc_xpkg = ob.scan_environment(
                    data_dir, ROOT, vfs_root=str(acv_us), eboot_path=str(wrong_title_pkg), title="acv"
                )
                self.assertFalse(sc_xpkg["eboot"]["ok"])
                self.assertEqual(sc_xpkg["eboot"]["detected_sku"], "BLUS31194")
                self.assertIn("Cross-title update PKG", sc_xpkg["eboot"]["message"])

                old_ver_pkg = make_pkg_stub(
                    root / "UP0700-BLUS30516_00-ACVPATCH00000101-A0101-V0100-PE.pkg",
                    "UP0700-BLUS30516_00-ACVPATCH00000101",
                )
                sc_opkg = ob.scan_environment(
                    data_dir, ROOT, vfs_root=str(acv_us), eboot_path=str(old_ver_pkg), title="acv"
                )
                self.assertFalse(sc_opkg["eboot"]["ok"])
                self.assertEqual(sc_opkg["eboot"]["detected_version"], "01.01")
                self.assertIn("Wrong update PKG version", sc_opkg["eboot"]["message"])

    def test_no_undefined_python_symbols_and_compile_freestanding_table(self) -> None:
        import builtins
        import subprocess
        import symtable
        from unittest import mock

        # 1. Static symtable scan across all repo Python tools so NameError bugs
        #    like undefined `table` in compile_freestanding_game_module can never ship.
        builtin_names = set(dir(builtins)) | {
            "__file__", "__name__", "__doc__", "__package__", "__spec__",
            "__annotations__", "__conditional_annotations__",
        }

        def check_st(st, outer_names):
            local_defs = {
                s.get_name()
                for s in st.get_symbols()
                if s.is_imported() or s.is_assigned() or s.is_parameter() or s.is_namespace()
            }
            visible = outer_names | local_defs
            child_outer = outer_names if st.get_type() == "class" else visible
            bad = []
            for s in st.get_symbols():
                nm = s.get_name()
                if s.is_referenced() and not (s.is_local() or s.is_parameter() or s.is_free()):
                    if nm not in visible and nm not in builtin_names:
                        bad.append((st.get_lineno(), st.get_name(), nm))
            for child in st.get_children():
                bad.extend(check_st(child, child_outer))
            return bad

        py_files = sorted((ROOT / "scripts").rglob("*.py"))
        if (ROOT / "ps3recomp" / "tools").is_dir():
            py_files.extend(sorted((ROOT / "ps3recomp" / "tools").glob("*.py")))
        for pf in py_files:
            src = pf.read_text(encoding="utf-8")
            st = symtable.symtable(src, str(pf), "exec")
            top_defs = {
                s.get_name()
                for s in st.get_symbols()
                if s.is_imported() or s.is_assigned() or s.is_namespace()
            }
            undef = check_st(st, top_defs)
            self.assertEqual(undef, [], f"Undefined Python symbol(s) in {pf}: {undef}")

        # 2. Directly exercise compile_freestanding_game_module task assembly for both ACV & ACVD
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data_dir = root / "data"
            fake_ps3 = root / "ps3recomp"
            (fake_ps3 / "include" / "ps3emu" / "game_libc").mkdir(parents=True)
            (fake_ps3 / "include" / "ps3emu" / "game_freestanding.h").write_text("/* stub */\n", encoding="utf-8")
            (fake_ps3 / "runtime" / "ppu").mkdir(parents=True)
            (fake_ps3 / "runtime" / "spu").mkdir(parents=True)
            (fake_ps3 / "runtime" / "prx").mkdir(parents=True)
            (fake_ps3 / "runtime" / "ppu" / "game_module.c").write_text("int gm;\n", encoding="utf-8")
            (fake_ps3 / "runtime" / "ppu" / "game_libc.c").write_text("int gl;\n", encoding="utf-8")
            (fake_ps3 / "runtime" / "ppu" / "game_libc_kernel32.def").write_text("LIBRARY kernel32\n", encoding="utf-8")

            for title_key, exp_edge_ea in (("acv", "0x01A25580u"), ("acvd", "0x01B8CC00u")):
                tdir = ob.title_work_root(data_dir, title_key)
                (tdir / "work" / "recomp").mkdir(parents=True, exist_ok=True)
                (tdir / "work" / "recomp" / "ppu_recomp_000.cpp").write_text("int p;\n", encoding="utf-8")
                for mod in ("libsre", "libspurs_jq"):
                    (tdir / "work" / mod / "lifted").mkdir(parents=True, exist_ok=True)
                    (tdir / "work" / mod / "lifted" / "ppu_recomp_000.cpp").write_text("int m;\n", encoding="utf-8")
                (tdir / "work" / "gen").mkdir(parents=True, exist_ok=True)
                (tdir / "work" / "gen" / "prx_glue.c").write_text("int g;\n", encoding="utf-8")
                (tdir / "work" / "spu-lifted" / "spu_0000").mkdir(parents=True, exist_ok=True)
                (tdir / "work" / "spu-lifted" / "spu_0000" / "spu_recomp.c").write_text("int s;\n", encoding="utf-8")
                (tdir / "work" / "spu-lifted" / "spu_workloads.c").write_text("int sw;\n", encoding="utf-8")
                (tdir / "work" / "spu-lifted" / "jobmods_register.c").write_text("int jm;\n", encoding="utf-8")

                seen_cmds: list[list[str]] = []

                def fake_run(cmd, **_kwargs):
                    seen_cmds.append(list(cmd))
                    for idx, tok in enumerate(cmd):
                        if tok == "-o" and idx + 1 < len(cmd):
                            Path(cmd[idx + 1]).write_bytes(b"OBJ")
                        elif tok.startswith("/Fo") and len(tok) > 3:
                            Path(tok[3:]).write_bytes(b"OBJ")
                        elif tok.lower().startswith("/out:") and len(tok) > 5:
                            Path(tok[5:]).write_bytes(b"DLL")
                    return subprocess.CompletedProcess(cmd, 0, "", "")

                def fake_link(cmd, *_args, **_kwargs):
                    seen_cmds.append(list(cmd))
                    for idx, tok in enumerate(cmd):
                        if tok == "-o" and idx + 1 < len(cmd):
                            Path(cmd[idx + 1]).write_bytes(b"SO")
                        elif tok.lower().startswith("/out:") and len(tok) > 5:
                            Path(tok[5:]).write_bytes(b"DLL")

                em = ob.Emitter(json_mode=False)
                with mock.patch.object(subprocess, "run", side_effect=fake_run), mock.patch.object(
                    ob, "_run_logged", side_effect=fake_link
                ):
                    out_mod = ob.compile_freestanding_game_module(
                        data_dir, ROOT, fake_ps3, "clang", "ld.lld", 2, em,
                        step_index=4, total_steps=7, title=title_key,
                    )
                self.assertTrue(out_mod.is_file())
                flat = "\n".join(" ".join(c) for c in seen_cmds)
                self.assertIn(f"-DOVERED_SKU_EDGEGEOM_EA={exp_edge_ea}", flat)


if __name__ == "__main__":
    unittest.main()
