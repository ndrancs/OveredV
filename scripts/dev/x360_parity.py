#!/usr/bin/env python3
"""Clean-room Xbox 360 XGD/XDVDFS, XEX2, BHD5/BHF3 unpacker & PS3 parity auditor.

Zero external dependencies (Python 3 standard library only) and zero embedded
console keys or copyrighted game data.

Subcommands:
  inspect-iso  <xbox360.iso> [--json]
  extract-iso  <xbox360.iso> -o <out_dir> [--glob <pattern>]
  inspect-xex  <default.xex> [--json]
  unpack-xex   <default.xex> -o <out.pe> [--key-hex <32hex>]
  inspect-bhd  <archive.bhd> [--bdt <archive.bdt>] [--ps3-root <usrdir>] [--json]
  extract-bhd  <archive.bhd> --bdt <archive.bdt> -o <out_dir> [--ps3-root <usrdir>] [--limit <n>]
  compare      --x360 <iso_or_dir> --ps3 <ps3_usrdir> [--sample <n>] [--json]
"""
from __future__ import annotations

import argparse
import fnmatch
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from typing import BinaryIO, Dict, Iterable, List, Optional, Sequence, Tuple
import zlib


XDVDFS_MAGIC = b"MICROSOFT*XBOX*MEDIA"
XDVDFS_SECTOR_SIZE = 2048
XDVDFS_VOL_SECTOR = 32

# Standard Xbox / Xbox 360 disc image game-partition byte offsets:
#   0x00000000 : Raw extracted XDVDFS partition image
#   0x02080000 : XGD3 dual-layer game partition
#   0x0FD90000 : Redump dual-layer XGD2 game partition (e.g. ACV USA 7,838,695,424 B)
#   0x0FDA0000 : Trimmed / CloneCD XGD2 game partition
#   0x18300000 : Original Xbox XGD1 game partition
XGD_PARTITION_CANDIDATES: Tuple[Tuple[int, str], ...] = (
    (0x00000000, "raw-xdvdfs"),
    (0x02080000, "xgd3"),
    (0x0FD90000, "xgd2-redump"),
    (0x0FDA0000, "xgd2-trimmed"),
    (0x18300000, "xgd1"),
)

ASF_WMV_MAGIC = bytes.fromhex("3026b2758e66cf11a6d900aa0062ce6c")
PAMF_MAGIC = b"PAMF"
XENOS_XVU_MAGIC = bytes.fromhex("102a1101")
XENOS_XPU_MAGIC = bytes.fromhex("102a1100")
RSX_CG_MAGIC = bytes.fromhex("ff0f0011")


class FormatError(ValueError):
    """Raised when an archive, container, or executable violates format bounds."""


def _take(data: bytes, offset: int, size: int) -> bytes:
    if offset < 0 or size < 0 or offset + size > len(data):
        raise FormatError(f"out-of-bounds slice: offset=0x{offset:X} size=0x{size:X} len=0x{len(data):X}")
    return data[offset : offset + size]


def _u16(data: bytes, offset: int, endian: str = ">") -> int:
    return struct.unpack(endian + "H", _take(data, offset, 2))[0]


def _u32(data: bytes, offset: int, endian: str = ">") -> int:
    return struct.unpack(endian + "I", _take(data, offset, 4))[0]


def _u64(data: bytes, offset: int, endian: str = ">") -> int:
    return struct.unpack(endian + "Q", _take(data, offset, 8))[0]


def _cstring(data: bytes, offset: int, encoding: str = "shift_jis") -> str:
    _take(data, offset, 1)
    end = data.find(b"\0", offset)
    if end < 0:
        raise FormatError(f"unterminated string at 0x{offset:X}")
    return data[offset:end].decode(encoding, errors="replace")


def safe_output_path(root: Path, rel_name: str) -> Path:
    """Resolve a virtual archive path inside `root`, rejecting traversal or drive prefixes."""
    cleaned = rel_name.replace("\\", "/").lstrip("/")
    parts = [p for p in cleaned.split("/") if p not in ("", ".")]
    if not parts or any(p == ".." or ":" in p for p in parts):
        raise FormatError(f"unsafe output path: {rel_name!r}")
    root_resolved = root.resolve()
    target = root_resolved.joinpath(*parts)
    if target == root_resolved or not target.resolve().is_relative_to(root_resolved):
        raise FormatError(f"unsafe output path escaping root: {rel_name!r}")
    return target


# ============================================================================
# 1. Clean-Room FIPS-197 AES-128 (ECB & CBC) for User-Keyed XEX2 Unpacking
# ============================================================================

_AES_SBOX = (
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
)
_AES_INV_SBOX = tuple(_AES_SBOX.index(i) for i in range(256))
_AES_RCON = (0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36)


def _gf_mul(a: int, b: int) -> int:
    p = 0
    for _ in range(8):
        if b & 1:
            p ^= a
        hi = a & 0x80
        a = (a << 1) & 0xFF
        if hi:
            a ^= 0x1B
        b >>= 1
    return p


_GF9 = tuple(_gf_mul(i, 9) for i in range(256))
_GF11 = tuple(_gf_mul(i, 11) for i in range(256))
_GF13 = tuple(_gf_mul(i, 13) for i in range(256))
_GF14 = tuple(_gf_mul(i, 14) for i in range(256))
_GF2 = tuple(_gf_mul(i, 2) for i in range(256))
_GF3 = tuple(_gf_mul(i, 3) for i in range(256))


def _aes128_expand_key(key: bytes) -> List[Tuple[int, ...]]:
    if len(key) != 16:
        raise ValueError("AES-128 key must be 16 bytes")
    w = [list(key[i : i + 4]) for i in range(0, 16, 4)]
    for i in range(4, 44):
        temp = list(w[i - 1])
        if i % 4 == 0:
            temp = [_AES_SBOX[temp[1]] ^ _AES_RCON[i // 4], _AES_SBOX[temp[2]], _AES_SBOX[temp[3]], _AES_SBOX[temp[0]]]
        w.append([w[i - 4][j] ^ temp[j] for j in range(4)])
    return [tuple(w[4 * r][j] for w_col in w[4 * r : 4 * r + 4] for j in ()) if False else
            tuple(b for col in w[4 * r : 4 * r + 4] for b in col) for r in range(11)]


def aes128_encrypt_block(block: bytes, round_keys: Sequence[Sequence[int]]) -> bytes:
    s = [block[i] ^ round_keys[0][i] for i in range(16)]
    for r in range(1, 10):
        s = [
            _AES_SBOX[s[0]],  _AES_SBOX[s[5]],  _AES_SBOX[s[10]], _AES_SBOX[s[15]],
            _AES_SBOX[s[4]],  _AES_SBOX[s[9]],  _AES_SBOX[s[14]], _AES_SBOX[s[3]],
            _AES_SBOX[s[8]],  _AES_SBOX[s[13]], _AES_SBOX[s[2]],  _AES_SBOX[s[7]],
            _AES_SBOX[s[12]], _AES_SBOX[s[1]],  _AES_SBOX[s[6]],  _AES_SBOX[s[11]],
        ]
        rk = round_keys[r]
        ns = [0] * 16
        for c in range(0, 16, 4):
            a0, a1, a2, a3 = s[c], s[c + 1], s[c + 2], s[c + 3]
            ns[c]     = (_GF2[a0] ^ _GF3[a1] ^ a2 ^ a3) ^ rk[c]
            ns[c + 1] = (a0 ^ _GF2[a1] ^ _GF3[a2] ^ a3) ^ rk[c + 1]
            ns[c + 2] = (a0 ^ a1 ^ _GF2[a2] ^ _GF3[a3]) ^ rk[c + 2]
            ns[c + 3] = (_GF3[a0] ^ a1 ^ a2 ^ _GF2[a3]) ^ rk[c + 3]
        s = ns
    rk = round_keys[10]
    return bytes([
        _AES_SBOX[s[0]]  ^ rk[0],  _AES_SBOX[s[5]]  ^ rk[1],  _AES_SBOX[s[10]] ^ rk[2],  _AES_SBOX[s[15]] ^ rk[3],
        _AES_SBOX[s[4]]  ^ rk[4],  _AES_SBOX[s[9]]  ^ rk[5],  _AES_SBOX[s[14]] ^ rk[6],  _AES_SBOX[s[3]]  ^ rk[7],
        _AES_SBOX[s[8]]  ^ rk[8],  _AES_SBOX[s[13]] ^ rk[9],  _AES_SBOX[s[2]]  ^ rk[10], _AES_SBOX[s[7]]  ^ rk[11],
        _AES_SBOX[s[12]] ^ rk[12], _AES_SBOX[s[1]]  ^ rk[13], _AES_SBOX[s[6]]  ^ rk[14], _AES_SBOX[s[11]] ^ rk[15],
    ])


def aes128_decrypt_block(block: bytes, round_keys: Sequence[Sequence[int]]) -> bytes:
    rk10 = round_keys[10]
    s = [block[i] ^ rk10[i] for i in range(16)]
    for r in range(9, 0, -1):
        s = [
            _AES_INV_SBOX[s[0]],  _AES_INV_SBOX[s[13]], _AES_INV_SBOX[s[10]], _AES_INV_SBOX[s[7]],
            _AES_INV_SBOX[s[4]],  _AES_INV_SBOX[s[1]],  _AES_INV_SBOX[s[14]], _AES_INV_SBOX[s[11]],
            _AES_INV_SBOX[s[8]],  _AES_INV_SBOX[s[5]],  _AES_INV_SBOX[s[2]],  _AES_INV_SBOX[s[15]],
            _AES_INV_SBOX[s[12]], _AES_INV_SBOX[s[9]],  _AES_INV_SBOX[s[6]],  _AES_INV_SBOX[s[3]],
        ]
        rk = round_keys[r]
        s = [s[i] ^ rk[i] for i in range(16)]
        ns = [0] * 16
        for c in range(0, 16, 4):
            a0, a1, a2, a3 = s[c], s[c + 1], s[c + 2], s[c + 3]
            ns[c]     = _GF14[a0] ^ _GF11[a1] ^ _GF13[a2] ^ _GF9[a3]
            ns[c + 1] = _GF9[a0]  ^ _GF14[a1] ^ _GF11[a2] ^ _GF13[a3]
            ns[c + 2] = _GF13[a0] ^ _GF9[a1]  ^ _GF14[a2] ^ _GF11[a3]
            ns[c + 3] = _GF11[a0] ^ _GF13[a1] ^ _GF9[a2]  ^ _GF14[a3]
        s = ns
    rk0 = round_keys[0]
    return bytes([
        _AES_INV_SBOX[s[0]]  ^ rk0[0],  _AES_INV_SBOX[s[13]] ^ rk0[1],  _AES_INV_SBOX[s[10]] ^ rk0[2],  _AES_INV_SBOX[s[7]]  ^ rk0[3],
        _AES_INV_SBOX[s[4]]  ^ rk0[4],  _AES_INV_SBOX[s[1]]  ^ rk0[5],  _AES_INV_SBOX[s[14]] ^ rk0[6],  _AES_INV_SBOX[s[11]] ^ rk0[7],
        _AES_INV_SBOX[s[8]]  ^ rk0[8],  _AES_INV_SBOX[s[5]]  ^ rk0[9],  _AES_INV_SBOX[s[2]]  ^ rk0[10], _AES_INV_SBOX[s[15]] ^ rk0[11],
        _AES_INV_SBOX[s[12]] ^ rk0[12], _AES_INV_SBOX[s[9]]  ^ rk0[13], _AES_INV_SBOX[s[6]]  ^ rk0[14], _AES_INV_SBOX[s[3]]  ^ rk0[15],
    ])


def aes128_cbc_encrypt(plaintext: bytes, key: bytes, iv: bytes = b"\x00" * 16) -> bytes:
    if len(plaintext) % 16 != 0:
        raise ValueError("AES-128-CBC input length must be a multiple of 16 bytes")
    rks = _aes128_expand_key(key)
    out = bytearray(len(plaintext))
    prev = iv
    for off in range(0, len(plaintext), 16):
        xored = bytes(plaintext[off + i] ^ prev[i] for i in range(16))
        enc = aes128_encrypt_block(xored, rks)
        out[off : off + 16] = enc
        prev = enc
    return bytes(out)


def aes128_cbc_decrypt(ciphertext: bytes, key: bytes, iv: bytes = b"\x00" * 16) -> bytes:
    rem = len(ciphertext) % 16
    usable = len(ciphertext) - rem
    if usable == 0:
        return b""
    # Fast OS OpenSSL CLI path for multi-megabyte XEX payloads when installed;
    # falls back seamlessly to pure-Python FIPS-197 on minimal/Windows runners.
    if usable >= 65536 and shutil.which("openssl"):
        proc = subprocess.run(
            [
                "openssl", "enc", "-d", "-aes-128-cbc", "-nopad",
                "-K", key.hex(), "-iv", iv.hex(),
            ],
            input=ciphertext[:usable],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if proc.returncode == 0 and len(proc.stdout) == usable:
            return proc.stdout
    rks = _aes128_expand_key(key)
    out = bytearray(usable)
    prev = iv
    for off in range(0, usable, 16):
        blk = ciphertext[off : off + 16]
        dec = aes128_decrypt_block(blk, rks)
        for i in range(16):
            out[off + i] = dec[i] ^ prev[i]
        prev = blk
    return bytes(out)


# ============================================================================
# 2. XGD1 / XGD2 / XGD3 / XDVDFS Disc Image Reader & Extractor
# ============================================================================

class XdvdfsImage:
    """Read-only parser for Xbox / Xbox 360 XDVDFS filesystems inside raw or XGD ISOs."""

    def __init__(self, stream: BinaryIO, close_on_exit: bool = False):
        self.stream = stream
        self.close_on_exit = close_on_exit
        self.partition_offset, self.partition_kind, self.root_sector, self.root_size, self.filetime = (
            self._detect_partition()
        )

    def close(self) -> None:
        if self.close_on_exit:
            self.stream.close()

    def __enter__(self) -> "XdvdfsImage":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    @classmethod
    def open(cls, path: Path) -> "XdvdfsImage":
        return cls(path.open("rb"), close_on_exit=True)

    def _detect_partition(self) -> Tuple[int, str, int, int, int]:
        self.stream.seek(0, io.SEEK_END)
        total_len = self.stream.tell()
        for part_off, kind in XGD_PARTITION_CANDIDATES:
            vol_off = part_off + XDVDFS_VOL_SECTOR * XDVDFS_SECTOR_SIZE
            if vol_off + XDVDFS_SECTOR_SIZE > total_len:
                continue
            self.stream.seek(vol_off)
            sec = self.stream.read(XDVDFS_SECTOR_SIZE)
            if len(sec) == XDVDFS_SECTOR_SIZE and sec[:20] == XDVDFS_MAGIC and sec[2028:2048] == XDVDFS_MAGIC:
                root_sector, root_size, filetime = struct.unpack("<IIQ", sec[20:36])
                return part_off, kind, root_sector, root_size, filetime
        raise FormatError("no valid MICROSOFT*XBOX*MEDIA XDVDFS volume descriptor found")

    def list_entries(self) -> List[Dict[str, object]]:
        self.stream.seek(0, io.SEEK_END)
        total_len = self.stream.tell()
        entries: List[Dict[str, object]] = []
        visited_dirs = set()

        def walk_dir(dir_sector: int, dir_size: int, prefix: str, depth: int) -> None:
            if dir_sector == 0 or dir_size == 0:
                return
            if depth > 32:
                raise FormatError("XDVDFS directory nesting exceeds 32 levels")
            key = (dir_sector, dir_size)
            if key in visited_dirs:
                raise FormatError(f"cyclic XDVDFS directory reference at sector {dir_sector}")
            visited_dirs.add(key)

            byte_off = self.partition_offset + dir_sector * XDVDFS_SECTOR_SIZE
            if dir_size > 16 * 1024 * 1024 or byte_off + dir_size > total_len:
                raise FormatError(f"XDVDFS directory table out of bounds: sector={dir_sector} size={dir_size}")
            self.stream.seek(byte_off)
            buf = self.stream.read(dir_size)

            stack = [0]
            seen_nodes = set()
            while stack:
                off = stack.pop()
                if off in seen_nodes or off + 14 > len(buf):
                    continue
                seen_nodes.add(off)
                left_dw, right_dw, start_sec, fsize, attr, nlen = struct.unpack("<HHIIBB", buf[off : off + 14])
                if left_dw == 0xFFFF and right_dw == 0xFFFF:
                    continue
                if nlen == 0 or off + 14 + nlen > len(buf):
                    continue
                raw_name = buf[off + 14 : off + 14 + nlen].decode("ascii", errors="replace")
                if raw_name in ("", ".", "..") or "/" in raw_name or "\\" in raw_name:
                    raise FormatError(f"invalid XDVDFS entry name: {raw_name!r}")
                rel_path = f"{prefix}/{raw_name}" if prefix else raw_name
                is_dir = bool(attr & 0x10)
                if is_dir:
                    walk_dir(start_sec, fsize, rel_path, depth + 1)
                else:
                    file_off = self.partition_offset + start_sec * XDVDFS_SECTOR_SIZE
                    if file_off + fsize > total_len:
                        raise FormatError(f"XDVDFS file extent exceeds image size: {rel_path}")
                    entries.append({
                        "path": rel_path,
                        "sector": start_sec,
                        "offset": file_off,
                        "size": fsize,
                        "attributes": attr,
                    })
                if right_dw:
                    stack.append(right_dw * 4)
                if left_dw:
                    stack.append(left_dw * 4)

        walk_dir(self.root_sector, self.root_size, "", 0)
        entries.sort(key=lambda item: str(item["path"]).lower())
        return entries

    def read_entry_slice(self, entry: Dict[str, object], rel_offset: int = 0, max_bytes: Optional[int] = None) -> bytes:
        size = int(entry["size"])
        base = int(entry["offset"])
        if rel_offset < 0 or rel_offset > size:
            raise FormatError("slice offset outside XDVDFS file")
        rem = size - rel_offset
        to_read = rem if max_bytes is None else min(rem, max_bytes)
        self.stream.seek(base + rel_offset)
        return self.stream.read(to_read)

    def extract_to(self, out_dir: Path, glob_pattern: Optional[str] = None) -> List[Path]:
        out_dir.mkdir(parents=True, exist_ok=True)
        written: List[Path] = []
        for entry in self.list_entries():
            rel = str(entry["path"])
            if glob_pattern and not fnmatch.fnmatch(rel.lower(), glob_pattern.lower()):
                continue
            dst = safe_output_path(out_dir, rel)
            dst.parent.mkdir(parents=True, exist_ok=True)
            self.stream.seek(int(entry["offset"]))
            rem = int(entry["size"])
            with dst.open("wb") as out_fp:
                while rem > 0:
                    chunk = self.stream.read(min(rem, 1024 * 1024))
                    if not chunk:
                        raise FormatError(f"unexpected EOF while extracting {rel}")
                    out_fp.write(chunk)
                    rem -= len(chunk)
            written.append(dst)
        return written


# ============================================================================
# 3. Xbox 360 XEX2 Header Inspector & Basefile Unpacker
# ============================================================================

def parse_xex2_header(data: bytes) -> Dict[str, object]:
    """Parse XEX2 header, security descriptor, and optional directories."""
    if len(data) < 24 or data[:4] != b"XEX2":
        raise FormatError("expected XEX2 magic")
    module_flags, pe_offset, _reserved, security_offset, opt_count = struct.unpack(">IIIII", _take(data, 4, 20))
    if opt_count > 256 or 24 + opt_count * 8 > len(data):
        raise FormatError(f"invalid XEX2 optional header count: {opt_count}")
    if pe_offset > len(data):
        # Allow header-only slices as long as security + optional tables fit
        pass

    sec_hdr_size, image_size = struct.unpack(">II", _take(data, security_offset, 8))
    load_address = _u32(data, security_offset + 0x110, ">")
    encrypted_session_key = _take(data, security_offset + 0x150, 16)

    info: Dict[str, object] = {
        "magic": "XEX2",
        "module_flags": module_flags,
        "pe_offset": pe_offset,
        "security_offset": security_offset,
        "security_header_size": sec_hdr_size,
        "image_size": image_size,
        "load_address": load_address,
        "encrypted_session_key_hex": encrypted_session_key.hex(),
        "entry_point": None,
        "image_base": load_address,
        "default_stack_size": None,
        "original_pe_name": None,
        "execution_info": None,
        "encryption_type": 0,
        "compression_type": 0,
        "basic_blocks": [],
        "lzx_info": None,
        "import_libraries": [],
        "static_libraries": [],
        "optional_keys": [],
    }

    for idx in range(opt_count):
        key, val = struct.unpack(">II", _take(data, 24 + idx * 8, 8))
        info["optional_keys"].append({"key": f"0x{key:08X}", "value": f"0x{val:08X}"})
        if key == 0x00010100:
            info["entry_point"] = val
        elif key == 0x00010201:
            info["image_base"] = val
        elif key == 0x00020200:
            info["default_stack_size"] = val
        elif key == 0x000003FF:
            fmt_size, enc_type, comp_type = struct.unpack(">IHH", _take(data, val, 8))
            if fmt_size < 8:
                raise FormatError("XEX2 FileFormatInfo size < 8")
            info["encryption_type"] = enc_type
            info["compression_type"] = comp_type
            body = _take(data, val + 8, fmt_size - 8)
            if comp_type == 1:
                if len(body) % 8 != 0:
                    raise FormatError("XEX2 basic compression table not 8-byte aligned")
                blocks = []
                for boff in range(0, len(body), 8):
                    dsz, zsz = struct.unpack(">II", body[boff : boff + 8])
                    blocks.append({"data_size": dsz, "zero_size": zsz})
                info["basic_blocks"] = blocks
            elif comp_type == 2 and len(body) >= 8:
                win_sz, first_blk_sz = struct.unpack(">II", body[:8])
                info["lzx_info"] = {"window_size": win_sz, "first_block_size": first_blk_sz}
        elif key == 0x00040006:
            media_id, ver, base_ver, title_id, plat, exec_type, disc_num, disc_cnt, save_id = struct.unpack(
                ">IIIIBBBBI", _take(data, val, 24)
            )
            pub_bytes = struct.pack(">H", (title_id >> 16) & 0xFFFF)
            pub_ascii = "".join(chr(b) if 32 <= b < 127 else "?" for b in pub_bytes)
            info["execution_info"] = {
                "media_id": f"0x{media_id:08X}",
                "title_id": f"0x{title_id:08X}",
                "title_code": f"{pub_ascii}-{title_id & 0xFFFF:04d}",
                "version": ver,
                "base_version": base_ver,
                "platform": plat,
                "executable_type": exec_type,
                "disc_number": disc_num,
                "disc_count": disc_cnt,
                "savegame_id": f"0x{save_id:08X}",
            }
        elif key == 0x000183FF:
            nsz = _u32(data, val, ">")
            raw_nm = _take(data, val + 4, max(0, nsz - 4) if nsz >= 4 else 0)
            if not raw_nm and val + 4 < len(data):
                raw_nm = _take(data, val + 4, min(nsz, len(data) - val - 4))
            info["original_pe_name"] = raw_nm.split(b"\0", 1)[0].decode("ascii", errors="replace")
        elif key == 0x000103FF:
            str_tbl_sz, lib_cnt = struct.unpack(">II", _take(data, val + 4, 8))
            raw_tbl = _take(data, val + 12, str_tbl_sz)
            libs = [s.decode("ascii", errors="replace") for s in raw_tbl.split(b"\0") if s]
            info["import_libraries"] = libs[:lib_cnt]
        elif key == 0x000200FF:
            tbl_sz = _u32(data, val, ">")
            if tbl_sz >= 4:
                raw_libs = _take(data, val + 4, tbl_sz - 4)
                static_libs = []
                for loff in range(0, (len(raw_libs) // 16) * 16, 16):
                    nm = raw_libs[loff : loff + 8].rstrip(b"\0").decode("ascii", errors="replace")
                    maj, minv, bld, qfe = struct.unpack(">HHHH", raw_libs[loff + 8 : loff + 16])
                    static_libs.append({"name": nm, "version": f"{maj}.{minv}.{bld}.{qfe & 0x7FFF}"})
                info["static_libraries"] = static_libs

    return info


def parse_pe_summary(pe_bytes: bytes) -> Dict[str, object]:
    """Validate and summarize an unpacked Xbox 360 PowerPC PE32 image."""
    if len(pe_bytes) < 0x100 or pe_bytes[:2] != b"MZ":
        raise FormatError("unpacked XEX payload does not start with MZ DOS header")
    e_lfanew = _u32(pe_bytes, 0x3C, "<")
    if _take(pe_bytes, e_lfanew, 4) != b"PE\0\0":
        raise FormatError("missing PE\\0\\0 signature in unpacked basefile")
    machine, num_sections, timestamp, _sym_ptr, _sym_cnt, opt_hdr_sz, characteristics = struct.unpack(
        "<HHIIIHH", _take(pe_bytes, e_lfanew + 4, 20)
    )
    sec_table_off = e_lfanew + 24 + opt_hdr_sz
    sections = []
    for i in range(num_sections):
        raw = _take(pe_bytes, sec_table_off + i * 40, 40)
        name = raw[:8].rstrip(b"\0").decode("ascii", errors="replace")
        vsize, vaddr, rsize, roff = struct.unpack("<IIII", raw[8:24])
        flags = struct.unpack("<I", raw[36:40])[0]
        sections.append({
            "name": name,
            "virtual_address": f"0x{vaddr:08X}",
            "virtual_size": vsize,
            "raw_offset": roff,
            "raw_size": rsize,
            "characteristics": f"0x{flags:08X}",
        })
    return {
        "machine": f"0x{machine:04X}",
        "is_powerpc_be": machine == 0x01F2,
        "timestamp": timestamp,
        "characteristics": f"0x{characteristics:04X}",
        "sections": sections,
    }


def unpack_xex2_basefile(xex_bytes: bytes, key_hex: Optional[str] = None) -> Tuple[bytes, Dict[str, object]]:
    """Unpack an unencrypted or caller-keyed encrypted XEX2 into its PE32 image."""
    hdr = parse_xex2_header(xex_bytes)
    pe_off = int(hdr["pe_offset"])
    if pe_off >= len(xex_bytes):
        raise FormatError("XEX2 payload truncated before pe_offset")
    stream = xex_bytes[pe_off:]

    enc_type = int(hdr["encryption_type"])
    if enc_type == 1:
        resolved_hex = key_hex or os.environ.get("XEX_KEY_HEX", "").strip()
        if not resolved_hex:
            raise FormatError(
                "XEX2 uses enc_type=1 (AES-128-CBC); pass --key-hex <32hex> (or pre-decrypt with xextool). "
                "OveredV ships zero console cryptographic keys."
            )
        try:
            kek = bytes.fromhex(resolved_hex)
        except ValueError as exc:
            raise FormatError("invalid --key-hex (expected 32 hex characters)") from exc
        if len(kek) != 16:
            raise FormatError("--key-hex must be 16 bytes (32 hex characters)")
        enc_session = bytes.fromhex(str(hdr["encrypted_session_key_hex"]))
        session_key = aes128_decrypt_block(enc_session, _aes128_expand_key(kek))
        stream = aes128_cbc_decrypt(stream, session_key, b"\x00" * 16)
    elif enc_type != 0:
        raise FormatError(f"unsupported XEX2 encryption_type={enc_type}")

    comp_type = int(hdr["compression_type"])
    image_size = int(hdr["image_size"])
    if comp_type == 0:
        pe_image = stream[:image_size] if image_size and len(stream) >= image_size else stream
    elif comp_type == 1:
        blocks: List[Dict[str, int]] = list(hdr["basic_blocks"])  # type: ignore[arg-type]
        out = bytearray()
        pos = 0
        for blk in blocks:
            dsz = int(blk["data_size"])
            zsz = int(blk["zero_size"])
            if pos + dsz > len(stream):
                raise FormatError("XEX2 basic compression block exceeds payload length")
            out.extend(stream[pos : pos + dsz])
            pos += dsz
            if zsz > 0:
                if len(out) + zsz > max(image_size, 256 * 1024 * 1024):
                    raise FormatError("XEX2 basic compression zero-run exceeds image bounds")
                out.extend(b"\x00" * zsz)
        if image_size and len(out) < image_size:
            out.extend(b"\x00" * (image_size - len(out)))
        pe_image = bytes(out[:image_size] if image_size else out)
    elif comp_type == 2:
        raise FormatError("XEX2 LZX (comp_type=2) requires external LZX bitstream decoder; ACV retail uses comp_type=1")
    else:
        raise FormatError(f"unsupported XEX2 compression_type={comp_type}")

    pe_summary = parse_pe_summary(pe_image)
    return pe_image, {"xex": hdr, "pe": pe_summary}


# ============================================================================
# 4. FromSoftware Gen-5 Archive & Asset Parsers (BHD5, BHF3, DCX, BND3, FLVER2, TPF)
# ============================================================================

def bhd5_path_hash(virtual_path: str) -> int:
    """Compute FromSoftware Gen-5 32-bit BHD5 virtual path hash (`h = h * 37 + ch`)."""
    norm = virtual_path.replace("\\", "/").lower()
    if not norm.startswith("/"):
        norm = "/" + norm
    h = 0
    for b in norm.encode("ascii", errors="ignore"):
        h = (h * 37 + b) & 0xFFFFFFFF
    return h


def build_ps3_hash_dictionary(ps3_usrdir: Path) -> Dict[int, Tuple[str, Path]]:
    """Index all PS3 USRDIR relative paths (plus `.dcx` / stripped-`.dcx` aliases) by BHD5 hash."""
    mapping: Dict[int, Tuple[str, Path]] = {}
    for root, _dirs, files in os.walk(ps3_usrdir):
        for fn in sorted(files):
            full = Path(root) / fn
            rel = full.relative_to(ps3_usrdir).as_posix()
            mapping[bhd5_path_hash(rel)] = (rel, full)
            if rel.lower().endswith(".dcx"):
                stripped = rel[:-4]
                mapping.setdefault(bhd5_path_hash(stripped), (stripped, full))
            else:
                wrapped = rel + ".dcx"
                mapping.setdefault(bhd5_path_hash(wrapped), (wrapped, full))
    return mapping


def parse_bhd5(data: bytes) -> Dict[str, object]:
    """Parse FromSoftware BHD5 bucket directory (`bind/dvdbnd5.bhd`)."""
    if len(data) < 24 or data[:4] != b"BHD5":
        raise FormatError("expected BHD5 magic")
    endian = "<" if data[4] == 0xFF else ">"
    version, file_size, bucket_count, buckets_offset = struct.unpack(endian + "IIII", _take(data, 8, 16))
    if bucket_count > 100000 or buckets_offset + bucket_count * 8 > len(data):
        raise FormatError("BHD5 bucket table out of bounds")
    records: List[Dict[str, int]] = []
    for b in range(bucket_count):
        cnt, off = struct.unpack(endian + "II", _take(data, buckets_offset + b * 8, 8))
        if cnt == 0:
            continue
        if cnt > 100000 or off + cnt * 16 > len(data):
            raise FormatError(f"BHD5 bucket {b} records out of bounds")
        for k in range(cnt):
            phash, padded_size, bdt_offset = struct.unpack(endian + "IIQ", _take(data, off + k * 16, 16))
            records.append({
                "bucket": b,
                "hash": phash,
                "size": padded_size,
                "offset": bdt_offset,
            })
    return {
        "magic": "BHD5",
        "endian": endian,
        "version": version,
        "file_size": file_size,
        "bucket_count": bucket_count,
        "record_count": len(records),
        "records": records,
    }


def parse_bhf3(data: bytes) -> Dict[str, object]:
    """Parse FromSoftware BHF3 split-binder header (`bind/script.bhd`)."""
    if len(data) < 32 or data[:4] != b"BHF3":
        raise FormatError("expected BHF3 magic")
    endian = ">" if data[13] else "<"
    raw_fmt = data[12] if data[14] else int(format(data[12], "08b")[::-1], 2)
    count = _u32(data, 16, endian)
    version = data[4:12].rstrip(b"\0").decode("ascii", errors="replace")
    entries: List[Dict[str, object]] = []
    pos = 32
    for idx in range(count):
        flags = data[pos] if data[14] else int(format(data[pos], "08b")[::-1], 2)
        comp_size = _u32(data, pos + 4, endian)
        pos += 8
        bdt_offset = _u64(data, pos, endian) if (raw_fmt & 0x10) else _u32(data, pos, endian)
        pos += 8 if (raw_fmt & 0x10) else 4
        ident = struct.unpack(endian + "i", _take(data, pos, 4))[0] if (raw_fmt & 0x02) else idx
        pos += 4 if (raw_fmt & 0x02) else 0
        name = None
        if raw_fmt & 0x0C:
            name_off = _u32(data, pos, endian)
            name = _cstring(data, name_off)
            pos += 4
        uncomp_size = _u32(data, pos, endian) if (raw_fmt & 0x20) else comp_size
        pos += 4 if (raw_fmt & 0x20) else 0
        entries.append({
            "id": ident,
            "name": name,
            "offset": bdt_offset,
            "size": comp_size,
            "uncompressed_size": uncomp_size,
            "flags": flags,
        })
    return {
        "magic": "BHF3",
        "version": version,
        "endian": endian,
        "format": raw_fmt,
        "record_count": count,
        "records": entries,
    }


def parse_dcx_header(data: bytes) -> Dict[str, object]:
    if data[:4] not in (b"DCX\0", b"DCP\0"):
        raise FormatError("expected DCX or DCP magic")
    dcp = data.find(b"DCP\0", 0, 128)
    dcs = data.find(b"DCS\0", 0, 128)
    dca = data.find(b"DCA\0", 0, 160)
    if min(dcp, dcs, dca) < 0:
        raise FormatError("missing DCP/DCS/DCA chunk inside DCX header")
    method = _take(data, dcp + 4, 4).decode("ascii", errors="replace")
    uncompressed_size = _u32(data, dcs + 4, ">")
    compressed_size = _u32(data, dcs + 8, ">")
    payload_offset = dca + _u32(data, dca + 4, ">")
    return {
        "method": method,
        "uncompressed_size": uncompressed_size,
        "compressed_size": compressed_size,
        "payload_offset": payload_offset,
        "dca_offset": dca,
    }


def _inflate_stream(payload: bytes, raw_deflate: bool = False) -> bytes:
    dec = zlib.decompressobj(-15 if raw_deflate else 15)
    out = dec.decompress(payload) + dec.flush()
    if not dec.eof:
        raise FormatError("truncated deflate stream")
    return out


def decompress_dcx(data: bytes) -> bytes:
    h = parse_dcx_header(data)
    method = str(h["method"])
    payload_off = int(h["payload_offset"])
    comp_sz = int(h["compressed_size"])
    uncomp_sz = int(h["uncompressed_size"])
    if method == "DFLT":
        out = _inflate_stream(_take(data, payload_off, comp_sz), raw_deflate=False)
    elif method == "EDGE":
        table = int(h["dca_offset"]) + 8
        if _take(data, table, 4) != b"EgdT":
            raise FormatError("missing EgdT chunk in DCX EDGE stream")
        hdr_sz = _u32(data, table + 8, ">")
        stride = _u32(data, table + 12, ">")
        count = _u32(data, table + 28, ">")
        if stride != 16 or hdr_sz < 36:
            raise FormatError("invalid EgdT chunk header")
        _take(data, table + hdr_sz, count * stride)
        chunks = []
        for i in range(count):
            row = table + hdr_sz + i * stride
            off, sz, flag = _u32(data, row + 4, ">"), _u32(data, row + 8, ">"), _u32(data, row + 12, ">")
            blk = _take(data, payload_off + off, sz)
            if flag not in (0, 1):
                raise FormatError(f"invalid EgdT block compression flag: {flag}")
            chunks.append(_inflate_stream(blk, raw_deflate=True) if flag else blk)
        out = b"".join(chunks)
    else:
        raise FormatError(f"unsupported DCX method: {method}")
    if len(out) != uncomp_sz:
        raise FormatError(f"DCX uncompressed size mismatch: got {len(out)}, expected {uncomp_sz}")
    return out


def unwrap_dcx(data: bytes) -> bytes:
    return decompress_dcx(data) if data[:4] in (b"DCX\0", b"DCP\0") else data


def parse_bnd3(data: bytes) -> Tuple[Dict[str, object], List[Dict[str, object]]]:
    if len(data) < 32 or data[:4] != b"BND3":
        raise FormatError("expected BND3 magic")
    endian = ">" if data[13] else "<"
    fmt = data[12] if data[14] else int(format(data[12], "08b")[::-1], 2)
    count = _u32(data, 16, endian)
    headers_end = _u32(data, 20, endian)
    version = data[4:12].rstrip(b"\0").decode("ascii", errors="replace")
    entries: List[Dict[str, object]] = []
    pos = 32
    for index in range(count):
        flags = data[pos] if data[14] else int(format(data[pos], "08b")[::-1], 2)
        size = _u32(data, pos + 4, endian)
        pos += 8
        offset = _u64(data, pos, endian) if (fmt & 0x10) else _u32(data, pos, endian)
        pos += 8 if (fmt & 0x10) else 4
        ident = struct.unpack(endian + "i", _take(data, pos, 4))[0] if (fmt & 0x02) else index
        pos += 4 if (fmt & 0x02) else 0
        name = None
        if fmt & 0x0C:
            name = _cstring(data, _u32(data, pos, endian))
            pos += 4
        raw_size = _u32(data, pos, endian) if (fmt & 0x20) else size
        pos += 4 if (fmt & 0x20) else 0
        _take(data, offset, size)
        entries.append({
            "id": ident,
            "name": name,
            "offset": offset,
            "size": size,
            "uncompressed_size": raw_size,
            "flags": flags,
        })
    if pos > headers_end or headers_end > len(data):
        raise FormatError("invalid BND3 header extent")
    return {
        "magic": "BND3",
        "version": version,
        "endian": endian,
        "format": fmt,
        "count": count,
        "headers_end": headers_end,
    }, entries


def parse_flver2_summary(data: bytes) -> Dict[str, object]:
    if len(data) < 0x80 or data[:6] != b"FLVER\0":
        raise FormatError("expected FLVER\\0 magic")
    endian_tag = chr(data[6])
    if endian_tag not in ("B", "L"):
        raise FormatError(f"invalid FLVER2 endian tag: {endian_tag!r}")
    e = ">" if endian_tag == "B" else "<"
    version, data_offset, data_size, dummy_cnt, mat_cnt, bone_cnt, mesh_cnt, vb_cnt = struct.unpack(
        e + "IIIIIIII", _take(data, 8, 32)
    )
    vertex_index_bits = data[0x48]
    faceset_cnt, layout_cnt, tex_cnt = struct.unpack(e + "III", _take(data, 0x50, 12))
    fs_off = 0x80 + dummy_cnt * 64 + mat_cnt * 32 + bone_cnt * 128 + mesh_cnt * 48
    vb_off = fs_off + faceset_cnt * 32
    lay_off = vb_off + vb_cnt * 32

    uses_edge_geom = False
    uses_triangle_strip = False
    first_faceset_flags = 0
    if faceset_cnt > 0 and fs_off + 32 <= len(data):
        first_faceset_flags = _u32(data, fs_off, e)
        uses_triangle_strip = bool(data[fs_off + 4])
        uses_edge_geom = bool(first_faceset_flags & 0x40000000) or vertex_index_bits == 8

    first_vb_stride = 0
    first_vb_vcount = 0
    if vb_cnt > 0 and vb_off + 32 <= len(data):
        first_vb_stride = _u32(data, vb_off + 8, e)
        first_vb_vcount = _u32(data, vb_off + 12, e)

    first_layout_members = 0
    if layout_cnt > 0 and lay_off + 16 <= len(data):
        first_layout_members = _u32(data, lay_off, e)

    return {
        "magic": "FLVER2",
        "endian": endian_tag,
        "version": f"0x{version:X}",
        "mesh_count": mesh_cnt,
        "vertex_buffer_count": vb_cnt,
        "faceset_count": faceset_cnt,
        "layout_count": layout_cnt,
        "texture_count": tex_cnt,
        "vertex_index_bits": vertex_index_bits,
        "first_faceset_flags": f"0x{first_faceset_flags:08X}",
        "uses_ps3_edge_geom": uses_edge_geom,
        "uses_triangle_strip": uses_triangle_strip,
        "first_vb_stride": first_vb_stride,
        "first_vb_vertex_count": first_vb_vcount,
        "first_layout_member_count": first_layout_members,
        "data_offset": data_offset,
        "data_size": data_size,
    }


def parse_tpf_summary(data: bytes) -> Dict[str, object]:
    if len(data) < 16 or data[:4] != b"TPF\0":
        raise FormatError("expected TPF\\0 magic")
    platform = data[12]
    # Both Xbox 360 (0x01, Xenon PPC) and PS3 (0x02, Cell PPU) store big-endian TPF headers.
    e = ">" if platform in (1, 2) else "<"
    data_size, tex_count = struct.unpack(e + "II", _take(data, 4, 8))
    platform_names = {0: "PC-Win32", 1: "Xbox360-Xenos", 2: "PS3-RSX", 4: "PS4-Orbis", 5: "XboxOne"}
    first_tex = None
    if tex_count > 0:
        if platform == 1 and len(data) >= 16 + 28:
            t_off, t_sz, fmt, ttype, mips, tflags, width, height, _unk, name_off, _unk2 = struct.unpack(
                ">IIBBBBHHIII", _take(data, 16, 28)
            )
            first_tex = {
                "name": _cstring(data, name_off) if name_off < len(data) else "",
                "data_offset": t_off,
                "data_size": t_sz,
                "format_id": fmt,
                "type": ttype,
                "mipmaps": mips,
                "flags": tflags,
                "width": width,
                "height": height,
                "entry_header_size": 28,
            }
        elif platform == 2 and len(data) >= 16 + 32:
            t_off, t_sz, fmt, ttype, mips, tflags, width, height, _unk, _unk2, name_off, _remap = struct.unpack(
                ">IIBBBBHHIIII", _take(data, 16, 32)
            )
            first_tex = {
                "name": _cstring(data, name_off) if name_off < len(data) else "",
                "data_offset": t_off,
                "data_size": t_sz,
                "format_id": fmt,
                "type": ttype,
                "mipmaps": mips,
                "flags": tflags,
                "width": width,
                "height": height,
                "entry_header_size": 32,
            }
        elif platform == 0 and len(data) >= 16 + 20:
            t_off, t_sz, fmt, ttype, mips, tflags, name_off, _unk = struct.unpack(
                "<IIBBBBII", _take(data, 16, 20)
            )
            first_tex = {
                "name": _cstring(data, name_off) if name_off < len(data) else "",
                "data_offset": t_off,
                "data_size": t_sz,
                "format_id": fmt,
                "type": ttype,
                "mipmaps": mips,
                "flags": tflags,
                "entry_header_size": 20,
            }
    return {
        "magic": "TPF",
        "endian": e,
        "platform": platform,
        "platform_name": platform_names.get(platform, f"Unknown(0x{platform:02X})"),
        "flags": data[13],
        "encoding": data[14],
        "data_size": data_size,
        "texture_count": tex_count,
        "first_texture": first_tex,
    }


def parse_fsb4_summary(data: bytes) -> Dict[str, object]:
    if len(data) < 48 or data[:4] != b"FSB4":
        raise FormatError("expected FSB4 magic")
    num_samples, shdr_total, data_sz, version, hdr_mode = struct.unpack("<iiiiI", _take(data, 4, 20))
    first_sample = None
    if num_samples > 0 and len(data) >= 112:
        shdr_sz = _u16(data, 48, "<")
        name = data[50:80].split(b"\0", 1)[0].decode("ascii", errors="replace")
        len_samples, len_comp, _lstart, _lend, smode, def_freq = struct.unpack("<IIIIII", _take(data, 80, 24))
        channels = _u16(data, 110, "<")
        if smode & 0x01000000:
            codec = "XMA2"
        elif smode & 0x00000200:
            codec = "MP3"
        elif smode & 0x00400000:
            codec = "IMA-ADPCM"
        else:
            codec = "PCM/GCADPCM"
        first_sample = {
            "sample_header_size": shdr_sz,
            "name": name,
            "samples": len_samples,
            "compressed_bytes": len_comp,
            "mode": f"0x{smode:08X}",
            "codec": codec,
            "frequency_hz": def_freq,
            "channels": channels,
        }
    return {
        "magic": "FSB4",
        "sample_count": num_samples,
        "sample_headers_size": shdr_total,
        "data_size": data_sz,
        "version": f"0x{version:X}",
        "header_mode": f"0x{hdr_mode:08X}",
        "first_sample": first_sample,
    }


def classify_payload(raw: bytes) -> str:
    if len(raw) >= 4 and raw[:4] in (b"DCX\0", b"DCP\0"):
        h = parse_dcx_header(raw)
        return f"DCX({h['method']})"
    if raw.startswith(b"BND3"):
        return "BND3"
    if raw.startswith(b"BHD5"):
        return "BHD5"
    if raw.startswith(b"BHF3"):
        return "BHF3"
    if raw.startswith(b"BDF3"):
        return "BDF3"
    if raw.startswith(b"FLVER\0"):
        return f"FLVER2({chr(raw[6])})"
    if raw.startswith(b"TPF\0"):
        return f"TPF(plat={raw[12]})"
    if raw.startswith(b"FSB4"):
        return "FSB4"
    if raw.startswith(b"FEV1"):
        return "FEV1"
    if raw.startswith(b"SMD4"):
        return "SMD4"
    if raw.startswith(b"\x00BRD"):
        return "DRB(BE)"
    if raw.startswith(b"DRB\x00"):
        return "DRB(LE)"
    if raw.startswith(b"\x1bLuaP"):
        return "Lua50"
    if raw.startswith(XENOS_XVU_MAGIC):
        return "Xenos-XVU"
    if raw.startswith(XENOS_XPU_MAGIC):
        return "Xenos-XPU"
    if raw.startswith(RSX_CG_MAGIC):
        return "RSX-CgProgram"
    if raw.startswith(ASF_WMV_MAGIC):
        return "ASF/WMV"
    if raw.startswith(PAMF_MAGIC):
        return "PAMF"
    if raw.startswith(b"XEX2"):
        return "XEX2"
    return f"RAW({raw[:4].hex()})"


# ============================================================================
# 5. Automated Cross-Platform Asset Parity Auditor (`compare`)
# ============================================================================

def compare_x360_vs_ps3(x360_source: Path, ps3_usrdir: Path, sample_limit: int = 200) -> Dict[str, object]:
    """Compare an Xbox 360 ISO or extracted root against a PS3 USRDIR dump."""
    if not ps3_usrdir.is_dir():
        raise FormatError(f"PS3 USRDIR is not a directory: {ps3_usrdir}")

    ps3_dict = build_ps3_hash_dictionary(ps3_usrdir)
    report: Dict[str, object] = {
        "x360_container": None,
        "ps3_loose_file_count": sum(1 for _r, _d, fs in os.walk(ps3_usrdir) for _ in fs),
        "xex": None,
        "dvdbnd5": None,
        "script_bhf3": None,
        "dcx_methods": {"x360": {}, "ps3": {}},
        "tpf_comparison": None,
        "flver_comparison": None,
        "param_byte_identical": None,
        "fsb_comparison": None,
        "video_containers": {"x360": [], "ps3": []},
    }

    iso_ctx: Optional[XdvdfsImage] = None
    try:
        if x360_source.is_file():
            iso_ctx = XdvdfsImage.open(x360_source)
            entries = {str(e["path"]).lower(): e for e in iso_ctx.list_entries()}
            report["x360_container"] = {
                "type": "iso",
                "partition_kind": iso_ctx.partition_kind,
                "partition_offset": f"0x{iso_ctx.partition_offset:08X}",
                "top_level_files": len(entries),
            }

            def read_x360_top(rel_lower: str, off: int = 0, max_bytes: Optional[int] = None) -> Optional[bytes]:
                ent = entries.get(rel_lower)
                return iso_ctx.read_entry_slice(ent, off, max_bytes) if ent and iso_ctx else None

            report["video_containers"]["x360"] = sorted(
                str(e["path"]) for p, e in entries.items() if p.endswith(".wmv")
            )[:5]
        elif x360_source.is_dir():
            report["x360_container"] = {"type": "directory"}

            def read_x360_top(rel_lower: str, off: int = 0, max_bytes: Optional[int] = None) -> Optional[bytes]:
                for root, _dirs, files in os.walk(x360_source):
                    for fn in files:
                        cand = Path(root) / fn
                        if cand.relative_to(x360_source).as_posix().lower() == rel_lower:
                            with cand.open("rb") as fp:
                                fp.seek(off)
                                return fp.read() if max_bytes is None else fp.read(max_bytes)
                return None

            report["video_containers"]["x360"] = sorted(
                p.relative_to(x360_source).as_posix() for p in x360_source.rglob("*.wmv")
            )[:5]
        else:
            raise FormatError(f"Xbox 360 path not found: {x360_source}")

        report["video_containers"]["ps3"] = sorted(
            p.relative_to(ps3_usrdir).as_posix() for p in ps3_usrdir.rglob("*.pam")
        )[:5]

        # 1. XEX2 metadata
        xex_hdr_bytes = read_x360_top("default.xex", 0, 0x10000)
        if xex_hdr_bytes:
            xex_meta = parse_xex2_header(xex_hdr_bytes)
            report["xex"] = {
                "title_id": (xex_meta["execution_info"] or {}).get("title_id") if isinstance(xex_meta["execution_info"], dict) else None,
                "original_pe_name": xex_meta["original_pe_name"],
                "entry_point": f"0x{int(xex_meta['entry_point']):08X}" if xex_meta["entry_point"] is not None else None,
                "image_base": f"0x{int(xex_meta['image_base']):08X}",
                "image_size": f"0x{int(xex_meta['image_size']):08X}",
                "encryption_type": xex_meta["encryption_type"],
                "compression_type": xex_meta["compression_type"],
                "import_libraries": xex_meta["import_libraries"],
            }

        # 2. script.bhd (BHF3)
        scr_bhd = read_x360_top("bind/script.bhd")
        if scr_bhd and scr_bhd[:4] == b"BHF3":
            bhf = parse_bhf3(scr_bhd)
            report["script_bhf3"] = {
                "version": bhf["version"],
                "endian": bhf["endian"],
                "record_count": bhf["record_count"],
            }

        # 3. dvdbnd5.bhd + dvdbnd.bdt vs PS3 USRDIR
        dvd_bhd = read_x360_top("bind/dvdbnd5.bhd")
        if dvd_bhd and dvd_bhd[:4] == b"BHD5":
            bhd = parse_bhd5(dvd_bhd)
            recs: List[Dict[str, int]] = list(bhd["records"])  # type: ignore[arg-type]
            matched: Dict[str, Tuple[Dict[str, int], Path]] = {}
            for r in recs:
                hit = ps3_dict.get(int(r["hash"]))
                if hit:
                    matched[hit[0]] = (r, hit[1])
            report["dvdbnd5"] = {
                "endian": bhd["endian"],
                "bucket_count": bhd["bucket_count"],
                "record_count": bhd["record_count"],
                "matched_ps3_paths": len(matched),
            }

            # Sample DCX methods on X360
            x_dcx: Dict[str, int] = {}
            checked = 0
            for r in recs:
                if checked >= sample_limit:
                    break
                hdr = read_x360_top("bind/dvdbnd.bdt", int(r["offset"]), min(int(r["size"]), 160))
                if hdr and hdr[:4] in (b"DCX\0", b"DCP\0"):
                    m = str(parse_dcx_header(hdr)["method"])
                    x_dcx[m] = x_dcx.get(m, 0) + 1
                    checked += 1
            report["dcx_methods"]["x360"] = x_dcx

            # Sample DCX methods on PS3
            p_dcx: Dict[str, int] = {}
            for p in list(ps3_usrdir.rglob("*.dcx"))[:sample_limit]:
                with p.open("rb") as fp:
                    hdr = fp.read(160)
                if hdr[:4] in (b"DCX\0", b"DCP\0"):
                    m = str(parse_dcx_header(hdr)["method"])
                    p_dcx[m] = p_dcx.get(m, 0) + 1
            report["dcx_methods"]["ps3"] = p_dcx

            # First matched TPF
            for rel in sorted(matched):
                if rel.lower().endswith((".tpf", ".tpf.dcx")):
                    rec, ps3_p = matched[rel]
                    x_raw = read_x360_top("bind/dvdbnd.bdt", int(rec["offset"]), int(rec["size"]))
                    if x_raw:
                        report["tpf_comparison"] = {
                            "path": rel,
                            "x360": parse_tpf_summary(unwrap_dcx(x_raw)),
                            "ps3": parse_tpf_summary(unwrap_dcx(ps3_p.read_bytes())),
                        }
                        break

            # First matched FLVER2 mesh BND
            for rel in sorted(matched):
                if "motion" not in rel.lower() and rel.lower().endswith((".bnd", ".bnd.dcx")):
                    rec, ps3_p = matched[rel]
                    if int(rec["size"]) > 8 * 1024 * 1024 or ps3_p.stat().st_size > 8 * 1024 * 1024:
                        continue
                    x_raw = read_x360_top("bind/dvdbnd.bdt", int(rec["offset"]), int(rec["size"]))
                    if not x_raw:
                        continue
                    xb = unwrap_dcx(x_raw)
                    pb = unwrap_dcx(ps3_p.read_bytes())
                    if xb[:4] != b"BND3" or pb[:4] != b"BND3":
                        continue
                    _, xe = parse_bnd3(xb)
                    _, pe = parse_bnd3(pb)
                    x_fe = [e for e in xe if str(e["name"] or "").lower().endswith((".flv", ".flver"))]
                    p_fe = [e for e in pe if str(e["name"] or "").lower().endswith((".flv", ".flver"))]
                    if x_fe and p_fe:
                        xf = xb[int(x_fe[0]["offset"]) : int(x_fe[0]["offset"]) + int(x_fe[0]["size"])]
                        pf = pb[int(p_fe[0]["offset"]) : int(p_fe[0]["offset"]) + int(p_fe[0]["size"])]
                        report["flver_comparison"] = {
                            "binder_path": rel,
                            "entry_name": x_fe[0]["name"],
                            "x360": parse_flver2_summary(unwrap_dcx(xf)),
                            "ps3": parse_flver2_summary(unwrap_dcx(pf)),
                        }
                        break

            # First matched Param .bin
            for rel in sorted(matched):
                if rel.lower().startswith("param/") and rel.lower().endswith(".bin"):
                    rec, ps3_p = matched[rel]
                    x_raw = read_x360_top("bind/dvdbnd.bdt", int(rec["offset"]), int(rec["size"]))
                    p_raw = ps3_p.read_bytes()
                    if x_raw is not None:
                        report["param_byte_identical"] = {
                            "path": rel,
                            "x360_size": len(x_raw),
                            "ps3_size": len(p_raw),
                            "sha256_equal": hashlib.sha256(x_raw).digest() == hashlib.sha256(p_raw).digest(),
                        }
                        break

            # First matched FSB4 soundbank
            for rel in sorted(matched):
                if rel.lower().endswith(".fsb"):
                    rec, ps3_p = matched[rel]
                    x_raw = read_x360_top("bind/dvdbnd.bdt", int(rec["offset"]), min(int(rec["size"]), 256))
                    with ps3_p.open("rb") as fp:
                        p_raw = fp.read(256)
                    if x_raw and x_raw[:4] == b"FSB4" and p_raw[:4] == b"FSB4":
                        report["fsb_comparison"] = {
                            "path": rel,
                            "x360": parse_fsb4_summary(x_raw),
                            "ps3": parse_fsb4_summary(p_raw),
                        }
                        break
    finally:
        if iso_ctx is not None:
            iso_ctx.close()

    return report


# ============================================================================
# 6. CLI Entrypoint
# ============================================================================

def _cmd_inspect_iso(args: argparse.Namespace) -> int:
    with XdvdfsImage.open(args.iso) as img:
        entries = img.list_entries()
        payload = {
            "partition_kind": img.partition_kind,
            "partition_offset": f"0x{img.partition_offset:08X}",
            "root_sector": img.root_sector,
            "root_size": img.root_size,
            "file_count": len(entries),
            "files": entries,
        }
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(f"XDVDFS partition={payload['partition_kind']} offset={payload['partition_offset']} files={len(entries)}")
        for ent in entries:
            print(f"  {int(ent['size']):13,d}  {ent['path']}")
    return 0


def _cmd_extract_iso(args: argparse.Namespace) -> int:
    with XdvdfsImage.open(args.iso) as img:
        written = img.extract_to(args.output, args.glob)
    print(f"Extracted {len(written)} file(s) to {args.output}")
    return 0


def _cmd_inspect_xex(args: argparse.Namespace) -> int:
    with args.xex.open("rb") as fp:
        hdr = parse_xex2_header(fp.read(0x20000))
    if args.json:
        print(json.dumps(hdr, indent=2))
    else:
        ex = hdr.get("execution_info") or {}
        print(
            f"XEX2 orig={hdr['original_pe_name']} title_id={ex.get('title_id')} "
            f"base=0x{int(hdr['image_base']):08X} entry=0x{int(hdr['entry_point'] or 0):08X} "
            f"enc={hdr['encryption_type']} comp={hdr['compression_type']}"
        )
        print(f"  Imports: {', '.join(hdr['import_libraries'])}")
    return 0


def _cmd_unpack_xex(args: argparse.Namespace) -> int:
    pe_bytes, meta = unpack_xex2_basefile(args.xex.read_bytes(), key_hex=args.key_hex)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(pe_bytes)
    print(
        f"Wrote {len(pe_bytes):,d} bytes to {args.output} "
        f"(machine={meta['pe']['machine']}, sections={len(meta['pe']['sections'])})"
    )
    return 0


def _cmd_inspect_bhd(args: argparse.Namespace) -> int:
    raw = args.bhd.read_bytes()
    ps3_dict = build_ps3_hash_dictionary(args.ps3_root) if args.ps3_root else {}
    if raw[:4] == b"BHF3":
        parsed = parse_bhf3(raw)
    else:
        parsed = parse_bhd5(raw)
        if ps3_dict:
            for r in parsed["records"]:  # type: ignore[union-attr]
                hit = ps3_dict.get(int(r["hash"]))
                if hit:
                    r["virtual_path"] = hit[0]
    if args.bdt and args.bdt.is_file():
        with args.bdt.open("rb") as bdt_fp:
            for r in list(parsed["records"])[:50]:  # type: ignore[arg-type]
                bdt_fp.seek(int(r["offset"]))
                r["payload_kind"] = classify_payload(bdt_fp.read(min(int(r["size"]), 160)))
    if args.json:
        summary = dict(parsed)
        summary["records"] = list(parsed["records"])[:50]  # type: ignore[arg-type]
        print(json.dumps(summary, indent=2))
    else:
        print(f"{parsed['magic']} endian={parsed['endian']} records={parsed['record_count']}")
        for r in list(parsed["records"])[:25]:  # type: ignore[arg-type]
            label = r.get("name") or r.get("virtual_path") or f"0x{int(r['hash']):08X}"
            kind = r.get("payload_kind", "")
            print(f"  off=0x{int(r['offset']):010X} size={int(r['size']):10,d} {label} {kind}")
    return 0


def _cmd_extract_bhd(args: argparse.Namespace) -> int:
    raw = args.bhd.read_bytes()
    ps3_dict = build_ps3_hash_dictionary(args.ps3_root) if args.ps3_root else {}
    is_bhf3 = raw[:4] == b"BHF3"
    parsed = parse_bhf3(raw) if is_bhf3 else parse_bhd5(raw)
    records = list(parsed["records"])  # type: ignore[arg-type]
    if args.limit is not None:
        records = records[: args.limit]
    args.output.mkdir(parents=True, exist_ok=True)
    extracted = 0
    with args.bdt.open("rb") as bdt_fp:
        for r in records:
            if is_bhf3:
                rel_name = str(r.get("name") or f"{int(r['id']):08d}.bin")
            else:
                hit = ps3_dict.get(int(r["hash"]))
                rel_name = hit[0] if hit else f"_unmatched/{int(r['hash']):08x}.bin"
            dst = safe_output_path(args.output, rel_name)
            dst.parent.mkdir(parents=True, exist_ok=True)
            bdt_fp.seek(int(r["offset"]))
            payload = bdt_fp.read(int(r["size"]))
            if is_bhf3 and (int(r.get("flags", 0)) & 0x01) and payload[:4] not in (b"DCX\0", b"DCP\0"):
                payload = zlib.decompress(payload)
            elif args.unwrap_dcx and payload[:4] in (b"DCX\0", b"DCP\0"):
                payload = decompress_dcx(payload)
                if dst.name.lower().endswith(".dcx"):
                    dst = dst.with_name(dst.name[:-4])
            dst.write_bytes(payload)
            extracted += 1
    print(f"Extracted {extracted} record(s) to {args.output}")
    return 0


def _cmd_compare(args: argparse.Namespace) -> int:
    report = compare_x360_vs_ps3(args.x360, args.ps3, sample_limit=args.sample)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(json.dumps(report, indent=2))
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    p_iiso = sub.add_parser("inspect-iso", help="Inspect Xbox 360 XGD/XDVDFS ISO directory tree")
    p_iiso.add_argument("iso", type=Path)
    p_iiso.add_argument("--json", action="store_true")
    p_iiso.set_defaults(func=_cmd_inspect_iso)

    p_eiso = sub.add_parser("extract-iso", help="Extract files from Xbox 360 XGD/XDVDFS ISO")
    p_eiso.add_argument("iso", type=Path)
    p_eiso.add_argument("-o", "--output", type=Path, required=True)
    p_eiso.add_argument("--glob", default=None, help="Optional case-insensitive glob filter")
    p_eiso.set_defaults(func=_cmd_extract_iso)

    p_ixex = sub.add_parser("inspect-xex", help="Inspect Xbox 360 XEX2 executable metadata")
    p_ixex.add_argument("xex", type=Path)
    p_ixex.add_argument("--json", action="store_true")
    p_ixex.set_defaults(func=_cmd_inspect_xex)

    p_uxex = sub.add_parser("unpack-xex", help="Unpack unencrypted or user-keyed XEX2 to PowerPC PE32")
    p_uxex.add_argument("xex", type=Path)
    p_uxex.add_argument("-o", "--output", type=Path, required=True)
    p_uxex.add_argument("--key-hex", default=None, help="Caller-supplied 32-hex AES-128 key for enc_type=1")
    p_uxex.set_defaults(func=_cmd_unpack_xex)

    p_ibhd = sub.add_parser("inspect-bhd", help="Inspect FromSoftware BHD5 or BHF3 split binder")
    p_ibhd.add_argument("bhd", type=Path)
    p_ibhd.add_argument("--bdt", type=Path, default=None)
    p_ibhd.add_argument("--ps3-root", type=Path, default=None)
    p_ibhd.add_argument("--json", action="store_true")
    p_ibhd.set_defaults(func=_cmd_inspect_bhd)

    p_ebhd = sub.add_parser("extract-bhd", help="Extract records from BHD5/BDT or BHF3/BDF3 split binder")
    p_ebhd.add_argument("bhd", type=Path)
    p_ebhd.add_argument("--bdt", type=Path, required=True)
    p_ebhd.add_argument("-o", "--output", type=Path, required=True)
    p_ebhd.add_argument("--ps3-root", type=Path, default=None)
    p_ebhd.add_argument("--limit", type=int, default=None)
    p_ebhd.add_argument("--unwrap-dcx", action="store_true")
    p_ebhd.set_defaults(func=_cmd_extract_bhd)

    p_cmp = sub.add_parser("compare", help="Compare Xbox 360 ISO/dir assets against PS3 USRDIR")
    p_cmp.add_argument("--x360", type=Path, required=True)
    p_cmp.add_argument("--ps3", type=Path, required=True)
    p_cmp.add_argument("--sample", type=int, default=200)
    p_cmp.add_argument("--json", action="store_true")
    p_cmp.set_defaults(func=_cmd_compare)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (FormatError, OSError, struct.error, zlib.error) as exc:
        sys.stderr.write(f"error: {exc}\n")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
