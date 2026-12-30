#!/usr/bin/env python3
"""Clean-room unit tests for scripts/dev/x360_parity.py (zero copyrighted bytes)."""
from __future__ import annotations

import hashlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR / "dev"))
import x360_parity as xp  # noqa: E402


def _make_dcx_dflt(payload: bytes) -> bytes:
    comp = zlib.compress(payload)
    # 76-byte standard DCX DFLT header:
    # 0x00: "DCX\0", unk(4)=0x10000, dcs_off=0x18, dcp_off=0x24, unk=0x24, unk=0x2C
    # 0x18: "DCS\0", uncomp_sz, comp_sz
    # 0x24: "DCP\0", "DFLT", hdr_sz=0x20, level=0x09000000, 16 zero bytes
    # 0x44: "DCA\0", dca_sz=8
    # 0x4C: payload
    hdr = struct.pack(
        ">4sIIIII4sII4s4sII16s4sI",
        b"DCX\0", 0x00010000, 0x18, 0x24, 0x24, 0x2C,
        b"DCS\0", len(payload), len(comp),
        b"DCP\0", b"DFLT", 0x20, 0x09000000, b"\x00" * 16,
        b"DCA\0", 8,
    )
    return hdr + comp


def _make_dcx_edge(payload: bytes) -> bytes:
    cobj = zlib.compressobj(6, zlib.DEFLATED, -15)
    raw_deflate = cobj.compress(payload) + cobj.flush()
    # DCA contains 8B "DCA\0"+size followed by 36B EgdT header + 1*16B row = 52B -> total DCA size = 60
    egdt = struct.pack(
        ">4sIIIIIIII16s",
        b"EgdT", 0x00010100, 36, 16, 0x10000, len(payload), len(raw_deflate), 1, 0x00100000,
        struct.pack(">IIII", 0, 0, len(raw_deflate), 1),
    )
    dca = struct.pack(">4sI", b"DCA\0", 8 + len(egdt)) + egdt
    hdr = struct.pack(
        ">4sIIIII4sII4s4sII16s",
        b"DCX\0", 0x00010000, 0x18, 0x24, 0x24, 0x2C,
        b"DCS\0", len(payload), len(raw_deflate),
        b"DCP\0", b"EDGE", 0x20, 0x09000000, b"\x00" * 16,
    )
    return hdr + dca + raw_deflate


def _make_bnd3(entries: list[tuple[int, str, bytes]]) -> bytes:
    # Big-endian BND3, format=0x2E (id + name + uncompressed_size), big_endian=1, bit_big_endian=1
    count = len(entries)
    rec_table_start = 32
    rec_stride = 24  # flags(1)+pad(3)+size(4)+off(4)+id(4)+name_off(4)+uncomp_sz(4)
    names_start = rec_table_start + count * rec_stride
    name_blobs = []
    name_offs = []
    cur_noff = names_start
    for _ident, nm, _blob in entries:
        enc = nm.encode("ascii") + b"\0"
        name_offs.append(cur_noff)
        name_blobs.append(enc)
        cur_noff += len(enc)
    headers_end = (cur_noff + 15) & ~15
    pad_hdr = b"\x00" * (headers_end - cur_noff)

    recs = bytearray()
    payloads = bytearray()
    cur_doff = headers_end
    for idx, (ident, _nm, blob) in enumerate(entries):
        recs.extend(struct.pack(">B3xIIiII", 0x02, len(blob), cur_doff, ident, name_offs[idx], len(blob)))
        payloads.extend(blob)
        cur_doff += len(blob)

    top = struct.pack(">4s8sBBBBI", b"BND3", b"JP100\0\0\0", 0x2E, 1, 1, 0, count)
    top += struct.pack(">III", headers_end, 0, 0)
    return top + bytes(recs) + b"".join(name_blobs) + pad_hdr + bytes(payloads)


def _make_bhf3_bdf3(entries: list[tuple[int, str, bytes]]) -> tuple[bytes, bytes]:
    count = len(entries)
    rec_stride = 24
    names_start = 32 + count * rec_stride
    name_blobs = []
    name_offs = []
    cur_noff = names_start
    for _ident, nm, _blob in entries:
        enc = nm.encode("ascii") + b"\0"
        name_offs.append(cur_noff)
        name_blobs.append(enc)
        cur_noff += len(enc)
    bdf = bytearray(b"BDF311G21X35\0\0\0\0")
    recs = bytearray()
    for idx, (ident, _nm, raw) in enumerate(entries):
        comp = zlib.compress(raw)
        off = len(bdf)
        bdf.extend(comp)
        recs.extend(struct.pack(">B3xIIiII", 0x01, len(comp), off, ident, name_offs[idx], len(raw)))
    top = struct.pack(">4s8sBBBBI12x", b"BHF3", b"11G21X35", 0x2E, 1, 1, 0, count)
    return top + bytes(recs) + b"".join(name_blobs), bytes(bdf)


def _make_bhd5_bdt(virtual_files: list[tuple[str, bytes]], bucket_count: int = 4) -> tuple[bytes, bytes]:
    buckets: list[list[tuple[int, int, int]]] = [[] for _ in range(bucket_count)]
    bdt = bytearray()
    for vpath, blob in virtual_files:
        ph = xp.bhd5_path_hash(vpath)
        off = len(bdt)
        bdt.extend(blob)
        if len(bdt) % 16:
            bdt.extend(b"\x00" * (16 - (len(bdt) % 16)))
        buckets[ph % bucket_count].append((ph, len(blob), off))

    buckets_off = 24
    recs_off = buckets_off + bucket_count * 8
    btable = bytearray()
    rtable = bytearray()
    for b in buckets:
        if not b:
            btable.extend(struct.pack(">II", 0, 0))
        else:
            btable.extend(struct.pack(">II", len(b), recs_off + len(rtable)))
            for ph, sz, off in b:
                rtable.extend(struct.pack(">IIQ", ph, sz, off))
    total_sz = 24 + len(btable) + len(rtable)
    hdr = struct.pack(">4sB3xIIII", b"BHD5", 0x00, 1, total_sz, bucket_count, buckets_off)
    return hdr + bytes(btable) + bytes(rtable), bytes(bdt)


def _make_flver2(ps3_edge: bool) -> bytes:
    # Minimal big-endian FLVER2 with 1 mesh, 1 faceset, 1 or 3 VBs, 1 layout
    vb_cnt = 3 if ps3_edge else 1
    vidx_bits = 8 if ps3_edge else 16
    fs_flags = 0x40000000 if ps3_edge else 0x00000000
    strip = 0 if ps3_edge else 1
    stride = 12 if ps3_edge else 32
    lay_members = 1 if ps3_edge else 5
    data_off = 0x80 + 48 + 32 + vb_cnt * 32 + 16 + lay_members * 20

    hdr = bytearray(0x80)
    hdr[0:6] = b"FLVER\0"
    hdr[6:8] = b"B\0"
    struct.pack_into(">IIIIIIII", hdr, 8, 0x20009, data_off, 64, 0, 0, 0, 1, vb_cnt)
    hdr[0x48] = vidx_bits
    struct.pack_into(">III", hdr, 0x50, 1, 1, 0)

    mesh = bytearray(48)
    fs = struct.pack(">IBBHIIIIII", fs_flags, strip, 1, 0, 12, 0, 24, 0, 0, 0)
    vbs = b"".join(struct.pack(">IIIIIIII", 0, 0, stride, 8, 0, 0, stride * 8, 32) for _ in range(vb_cnt))
    lay_hdr = struct.pack(">IIII", lay_members, 0, 0, data_off - lay_members * 20)
    mems = b"".join(struct.pack(">IIIII", 0, i * 4, 2, i, 0) for i in range(lay_members))
    body = b"\x00\x01\x02\xff\xff" + b"\x00" * 59
    return bytes(hdr) + bytes(mesh) + fs + vbs + lay_hdr + mems + body


def _make_tpf(platform: int, tex_name: str = "test_tex") -> bytes:
    enc_name = tex_name.encode("ascii") + b"\0"
    payload = bytes.fromhex("29251903aaaaaaaa") if platform == 1 else bytes.fromhex("25290319aaaaaaaa")
    if platform == 1:
        name_off = 16 + 28
        data_off = (name_off + len(enc_name) + 15) & ~15
        pad = b"\x00" * (data_off - (name_off + len(enc_name)))
        top = struct.pack(">4sIIBBBB", b"TPF\0", len(payload), 1, 1, 3, 2, 0)
        entry = struct.pack(">IIBBBBHHIII", data_off, len(payload), 0, 0, 1, 0, 128, 64, 0, name_off, 0)
        return top + entry + enc_name + pad + payload
    name_off = 16 + 32
    data_off = (name_off + len(enc_name) + 15) & ~15
    pad = b"\x00" * (data_off - (name_off + len(enc_name)))
    top = struct.pack(">4sIIBBBB", b"TPF\0", len(payload), 1, 2, 3, 2, 0)
    entry = struct.pack(">IIBBBBHHIIII", data_off, len(payload), 0, 0, 1, 0, 128, 64, 0, 0, name_off, 0)
    return top + entry + enc_name + pad + payload


def _make_fsb4(xma2: bool) -> bytes:
    smode = 0x01002020 if xma2 else 0x10002240
    shdr_sz = 112 if xma2 else 80
    top = struct.pack("<4siiiiI24s", b"FSB4", 1, shdr_sz, 64, 0x40000, 0x40, b"\x00" * 24)
    name = b"voice00.wav".ljust(30, b"\0")
    shdr = struct.pack("<H30sIIIIIIHhHH", shdr_sz, name, 48000, 1024, 0, 47999, smode, 48000, 255, 0, 128, 1)
    shdr += b"\x00" * (shdr_sz - len(shdr))
    return top + shdr + b"\x00" * 64


def _make_ppc_pe_and_encrypted_xex(kek: bytes, session_key: bytes) -> tuple[bytes, bytes]:
    # Build a valid 0x1000-byte MZ/PE32 PowerPC (0x01F2) image with 1 section (.text) and a zero-hole
    pe = bytearray(0x1000)
    pe[0:2] = b"MZ"
    struct.pack_into("<I", pe, 0x3C, 0x80)
    pe[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", pe, 0x84, 0x01F2, 1, 0x50000000, 0, 0, 0xE0, 0x0102)
    sec_off = 0x80 + 24 + 0xE0
    pe[sec_off : sec_off + 8] = b".text\0\0\0"
    struct.pack_into("<IIII", pe, sec_off + 8, 0x600, 0x1000, 0x200, 0x400)
    struct.pack_into("<I", pe, sec_off + 36, 0x60000020)
    # Put non-zero PowerPC blr (0x4E800020) instructions at 0x400..0x600, leave 0x600..0x1000 zero
    pe[0x400:0x600] = b"\x4e\x80\x00\x20" * (0x200 // 4)

    # Compress via XEX2 Basic Compression: block 0 = (0x600 data, 0xA00 zero)
    raw_stream = bytes(pe[:0x600])  # multiple of 16 bytes (1536 B)
    enc_stream = xp.aes128_cbc_encrypt(raw_stream, session_key, b"\x00" * 16)
    enc_session_key = xp.aes128_encrypt_block(session_key, xp._aes128_expand_key(kek))

    # Build XEX2 header (pe_offset = 0x400, security_offset = 0x80)
    xex = bytearray(0x400)
    opts = [
        (0x000003FF, 0x220),  # FileFormatInfo
        (0x00010100, 0x82001000),  # EntryPoint
        (0x00010201, 0x82000000),  # ImageBase
        (0x000103FF, 0x260),  # ImportLibraries
        (0x000183FF, 0x2A0),  # OrigPEName
        (0x00040006, 0x2C0),  # ExecutionInfo
    ]
    struct.pack_into(">4sIIIII", xex, 0, b"XEX2", 1, 0x400, 0, 0x80, len(opts))
    for i, (k, v) in enumerate(opts):
        struct.pack_into(">II", xex, 24 + i * 8, k, v)

    # SecurityInfo at 0x80
    struct.pack_into(">II", xex, 0x80, 0x180, len(pe))
    struct.pack_into(">I", xex, 0x80 + 0x110, 0x82000000)
    xex[0x80 + 0x150 : 0x80 + 0x160] = enc_session_key

    # FileFormatInfo at 0x220: size=16, enc_type=1, comp_type=1, block0=(0x600, 0xA00)
    struct.pack_into(">IHHII", xex, 0x220, 16, 1, 1, 0x600, 0xA00)

    # ImportLibraries at 0x260
    str_tbl = b"xam.xex\0xboxkrnl.exe\0\0\0\0"
    struct.pack_into(">III", xex, 0x260, 12 + len(str_tbl), len(str_tbl), 2)
    xex[0x26C : 0x26C + len(str_tbl)] = str_tbl

    # OrigPEName at 0x2A0
    nm = b"ACV_SYNTH.exe\0"
    struct.pack_into(">I", xex, 0x2A0, 4 + len(nm))
    xex[0x2A4 : 0x2A4 + len(nm)] = nm

    # ExecutionInfo at 0x2C0
    struct.pack_into(">IIIIBBBBI", xex, 0x2C0, 0x12345678, 1, 1, 0x4E4D084F, 0, 0, 1, 1, 0)

    return bytes(pe), bytes(xex) + enc_stream


def _build_xdvdfs_iso(files: dict[str, bytes], partition_offset: int = 0) -> bytes:
    """Build a minimal synthetic XDVDFS image (with optional nested directory) at `partition_offset`."""
    # Group into root entries and 1-level subdirectories
    root_items: list[tuple[str, bool, bytes | dict[str, bytes]]] = []
    subdirs: dict[str, dict[str, bytes]] = {}
    for path, data in sorted(files.items()):
        parts = path.strip("/").split("/")
        if len(parts) == 1:
            root_items.append((parts[0], False, data))
        elif len(parts) == 2:
            subdirs.setdefault(parts[0], {})[parts[1]] = data
        else:
            raise ValueError("synthetic XDVDFS builder supports up to 1 subdirectory level")
    for dname, dfiles in sorted(subdirs.items()):
        root_items.append((dname, True, dfiles))

    next_sec = 34
    sector_blobs: dict[int, bytes] = {}

    def pack_dir_records(recs: list[tuple[str, int, int, int]]) -> bytes:
        # Chain records linearly via right_subtree_dword_offset
        out = bytearray()
        offsets = []
        cur = 0
        for name, _sec, _sz, _attr in recs:
            offsets.append(cur)
            rec_len = (14 + len(name) + 3) & ~3
            cur += rec_len
        for idx, (name, sec, sz, attr) in enumerate(recs):
            right_dw = (offsets[idx + 1] // 4) if (idx + 1 < len(recs)) else 0
            raw_nm = name.encode("ascii")
            node = struct.pack("<HHIIBB", 0, right_dw, sec, sz, attr, len(raw_nm)) + raw_nm
            while len(node) % 4:
                node += b"\xff"
            out.extend(node)
        if len(out) % 2048:
            out.extend(b"\xff" * (2048 - (len(out) % 2048)))
        return bytes(out)

    root_recs: list[tuple[str, int, int, int]] = []
    for name, is_dir, payload in root_items:
        if not is_dir:
            assert isinstance(payload, bytes)
            fsec = next_sec
            secs = max(1, (len(payload) + 2047) // 2048)
            sector_blobs[fsec] = payload.ljust(secs * 2048, b"\x00")
            next_sec += secs
            root_recs.append((name, fsec, len(payload), 0x80))
        else:
            assert isinstance(payload, dict)
            sub_recs: list[tuple[str, int, int, int]] = []
            for sname, sdata in sorted(payload.items()):
                fsec = next_sec
                secs = max(1, (len(sdata) + 2047) // 2048)
                sector_blobs[fsec] = sdata.ljust(secs * 2048, b"\x00")
                next_sec += secs
                sub_recs.append((sname, fsec, len(sdata), 0x80))
            sub_dir_blob = pack_dir_records(sub_recs)
            dsec = next_sec
            dsecs = len(sub_dir_blob) // 2048
            sector_blobs[dsec] = sub_dir_blob
            next_sec += dsecs
            root_recs.append((name, dsec, len(sub_dir_blob), 0x10))

    root_dir_blob = pack_dir_records(root_recs)
    root_sec = 33
    # Shift if root_dir_blob > 1 sector (here always 1 sector)
    assert len(root_dir_blob) == 2048
    sector_blobs[root_sec] = root_dir_blob

    vol = bytearray(2048)
    vol[0:20] = xp.XDVDFS_MAGIC
    struct.pack_into("<IIQ", vol, 20, root_sec, len(root_dir_blob), 0)
    vol[2028:2048] = xp.XDVDFS_MAGIC
    sector_blobs[32] = bytes(vol)

    img = bytearray(partition_offset + next_sec * 2048)
    for sec, blob in sector_blobs.items():
        off = partition_offset + sec * 2048
        img[off : off + len(blob)] = blob
    return bytes(img)


class TestX360Parity(unittest.TestCase):
    def test_aes128_fips197_nist_vector_and_cbc_roundtrip(self) -> None:
        # FIPS-197 Appendix C.1 official AES-128 test vector
        key = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
        pt = bytes.fromhex("00112233445566778899aabbccddeeff")
        expected_ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")
        rks = xp._aes128_expand_key(key)
        ct = xp.aes128_encrypt_block(pt, rks)
        self.assertEqual(ct, expected_ct)
        self.assertEqual(xp.aes128_decrypt_block(ct, rks), pt)

        multi = bytes(range(256)) * 4
        cbc_ct = xp.aes128_cbc_encrypt(multi, key)
        self.assertEqual(xp.aes128_cbc_decrypt(cbc_ct, key), multi)

    def test_xex2_inspect_and_encrypted_basic_unpack(self) -> None:
        kek = bytes.fromhex("101112131415161718191a1b1c1d1e1f")
        sess = bytes.fromhex("202122232425262728292a2b2c2d2e2f")
        orig_pe, xex_blob = _make_ppc_pe_and_encrypted_xex(kek, sess)

        hdr = xp.parse_xex2_header(xex_blob)
        self.assertEqual(hdr["original_pe_name"], "ACV_SYNTH.exe")
        self.assertEqual(hdr["encryption_type"], 1)
        self.assertEqual(hdr["compression_type"], 1)
        self.assertEqual(hdr["import_libraries"], ["xam.xex", "xboxkrnl.exe"])
        self.assertEqual(hdr["execution_info"]["title_id"], "0x4E4D084F")
        self.assertEqual(hdr["execution_info"]["title_code"], "NM-2127")

        # Missing key must fail cleanly with actionable message
        with self.assertRaises(xp.FormatError):
            xp.unpack_xex2_basefile(xex_blob, key_hex=None)

        unpacked, meta = xp.unpack_xex2_basefile(xex_blob, key_hex=kek.hex())
        self.assertEqual(unpacked, orig_pe)
        self.assertTrue(meta["pe"]["is_powerpc_be"])
        self.assertEqual(meta["pe"]["machine"], "0x01F2")
        self.assertEqual(meta["pe"]["sections"][0]["name"], ".text")

    def test_dcx_dflt_vs_edge_and_tpf_flver_fsb_parity(self) -> None:
        sample = b"OveredV synthetic asset payload " * 64
        self.assertEqual(xp.decompress_dcx(_make_dcx_dflt(sample)), sample)
        self.assertEqual(xp.decompress_dcx(_make_dcx_edge(sample)), sample)

        x_tpf = xp.parse_tpf_summary(_make_tpf(1, "hud_icon"))
        p_tpf = xp.parse_tpf_summary(_make_tpf(2, "hud_icon"))
        self.assertEqual(x_tpf["endian"], ">")
        self.assertEqual(x_tpf["platform_name"], "Xbox360-Xenos")
        self.assertEqual(x_tpf["first_texture"]["entry_header_size"], 28)
        self.assertEqual(x_tpf["first_texture"]["width"], 128)
        self.assertEqual(p_tpf["platform_name"], "PS3-RSX")
        self.assertEqual(p_tpf["first_texture"]["entry_header_size"], 32)

        x_flv = xp.parse_flver2_summary(_make_flver2(ps3_edge=False))
        p_flv = xp.parse_flver2_summary(_make_flver2(ps3_edge=True))
        self.assertFalse(x_flv["uses_ps3_edge_geom"])
        self.assertTrue(x_flv["uses_triangle_strip"])
        self.assertEqual(x_flv["vertex_index_bits"], 16)
        self.assertTrue(p_flv["uses_ps3_edge_geom"])
        self.assertEqual(p_flv["vertex_index_bits"], 8)

        x_fsb = xp.parse_fsb4_summary(_make_fsb4(xma2=True))
        p_fsb = xp.parse_fsb4_summary(_make_fsb4(xma2=False))
        self.assertEqual(x_fsb["first_sample"]["codec"], "XMA2")
        self.assertEqual(p_fsb["first_sample"]["codec"], "MP3")

    def test_end_to_end_iso_bhd5_bhf3_extract_and_compare(self) -> None:
        kek = bytes.fromhex("101112131415161718191a1b1c1d1e1f")
        sess = bytes.fromhex("202122232425262728292a2b2c2d2e2f")
        _pe, xex_blob = _make_ppc_pe_and_encrypted_xex(kek, sess)

        param_bytes = b"\x00\x00\x01\xd0PARAM_BIG_ENDIAN_SHARED"
        x_part_bnd = _make_dcx_dflt(_make_bnd3([(1, "am0010.flv", _make_flver2(ps3_edge=False))]))
        p_part_bnd = _make_dcx_edge(_make_bnd3([(1, "am0010.flv", _make_flver2(ps3_edge=True))]))
        x_tpf_dcx = _make_dcx_dflt(_make_tpf(1, "auth00"))
        p_tpf_dcx = _make_dcx_edge(_make_tpf(2, "auth00"))

        bhd5, bdt5 = _make_bhd5_bdt([
            ("param/aaparam.bin", param_bytes),
            ("image/auth00.tpf.dcx", x_tpf_dcx),
            ("model/ac/parts/am0010_m.bnd.dcx", x_part_bnd),
            ("sound/voice.fsb", _make_fsb4(xma2=True)),
        ])
        bhf3, bdf3 = _make_bhf3_bdf3([
            (0, "acctrlparamcalc.lc", b"\x1bLuaP\x01\x04\x04\x04\x06\x08\x09\x09\x08"),
        ])

        # Use XGD3 partition offset (0x02080000 = 34 MB) in memory/tempdir to verify non-zero XGD partition probing!
        iso_bytes = _build_xdvdfs_iso(
            {
                "default.xex": xex_blob,
                "bind/dvdbnd5.bhd": bhd5,
                "bind/dvdbnd.bdt": bdt5,
                "bind/script.bhd": bhf3,
                "bind/script.bdt": bdf3,
                "movie/opening.wmv": xp.ASF_WMV_MAGIC + b"\x00" * 32,
            },
            partition_offset=0x02080000,
        )

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            iso_path = root / "synth_acv_x360.iso"
            iso_path.write_bytes(iso_bytes)

            ps3_dir = root / "PS3_USRDIR"
            (ps3_dir / "param").mkdir(parents=True)
            (ps3_dir / "image").mkdir(parents=True)
            (ps3_dir / "model/ac/parts").mkdir(parents=True)
            (ps3_dir / "sound").mkdir(parents=True)
            (ps3_dir / "movie").mkdir(parents=True)
            (ps3_dir / "param/aaparam.bin").write_bytes(param_bytes)
            (ps3_dir / "image/auth00.tpf.dcx").write_bytes(p_tpf_dcx)
            (ps3_dir / "model/ac/parts/am0010_m.bnd.dcx").write_bytes(p_part_bnd)
            (ps3_dir / "sound/voice.fsb").write_bytes(_make_fsb4(xma2=False))
            (ps3_dir / "movie/opening.pam").write_bytes(b"PAMF0041" + b"\x00" * 24)

            # 1. Verify XDVDFS detection & extraction
            ext_iso_dir = root / "ext_iso"
            self.assertEqual(xp.main(["extract-iso", str(iso_path), "-o", str(ext_iso_dir)]), 0)
            self.assertTrue((ext_iso_dir / "bind/dvdbnd5.bhd").is_file())

            # 2. Verify BHD5 extraction with virtual-path resolution + --unwrap-dcx
            ext_bhd_dir = root / "ext_bhd"
            self.assertEqual(
                xp.main([
                    "extract-bhd",
                    str(ext_iso_dir / "bind/dvdbnd5.bhd"),
                    "--bdt", str(ext_iso_dir / "bind/dvdbnd.bdt"),
                    "--ps3-root", str(ps3_dir),
                    "--unwrap-dcx",
                    "-o", str(ext_bhd_dir),
                ]),
                0,
            )
            self.assertEqual((ext_bhd_dir / "param/aaparam.bin").read_bytes(), param_bytes)
            self.assertTrue((ext_bhd_dir / "image/auth00.tpf").is_file())

            # 3. Verify BHF3/BDF3 script extraction
            ext_scr_dir = root / "ext_scr"
            self.assertEqual(
                xp.main([
                    "extract-bhd",
                    str(ext_iso_dir / "bind/script.bhd"),
                    "--bdt", str(ext_iso_dir / "bind/script.bdt"),
                    "-o", str(ext_scr_dir),
                ]),
                0,
            )
            self.assertTrue((ext_scr_dir / "acctrlparamcalc.lc").read_bytes().startswith(b"\x1bLuaP"))

            # 4. Verify compare report across ISO vs PS3 USRDIR
            report = xp.compare_x360_vs_ps3(iso_path, ps3_dir)
            self.assertEqual(report["x360_container"]["partition_kind"], "xgd3")
            self.assertEqual(report["dvdbnd5"]["matched_ps3_paths"], 4)
            self.assertEqual(report["dcx_methods"]["x360"], {"DFLT": 2})
            self.assertEqual(report["dcx_methods"]["ps3"], {"EDGE": 2})
            self.assertEqual(report["tpf_comparison"]["x360"]["platform"], 1)
            self.assertEqual(report["tpf_comparison"]["ps3"]["platform"], 2)
            self.assertFalse(report["flver_comparison"]["x360"]["uses_ps3_edge_geom"])
            self.assertTrue(report["flver_comparison"]["ps3"]["uses_ps3_edge_geom"])
            self.assertTrue(report["param_byte_identical"]["sha256_equal"])
            self.assertEqual(report["fsb_comparison"]["x360"]["first_sample"]["codec"], "XMA2")
            self.assertEqual(report["fsb_comparison"]["ps3"]["first_sample"]["codec"], "MP3")

            # 5. Path traversal guard check
            with self.assertRaises(xp.FormatError):
                xp.safe_output_path(ext_bhd_dir, "../../etc/passwd")
            with self.assertRaises(xp.FormatError):
                xp.safe_output_path(ext_bhd_dir, "C:\\Windows\\system.ini")


if __name__ == "__main__":
    unittest.main()
