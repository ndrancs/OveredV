#!/usr/bin/env python3
"""Clean-room pure-Python ISO 9660 + Joliet + Rock Ridge reader/extractor for
decrypted PlayStation 3 disc images (.iso / .dec.iso).

Zero external dependencies (no 7z/bsdtar/fuseiso needed) and zero keys.
Validates that PS3_GAME/PARAM.SFO and PS3_GAME/USRDIR/EBOOT.BIN are actually
decrypted before accepting an ISO, so still-encrypted Redump ISOs produce a
clear actionable error instead of garbage extracted files.
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

SECTOR_SIZE = 2048
JOLIET_ESCAPES = (b"%/@", b"%/C", b"%/E")
ISO_SENTINEL_NAME = ".overedv_iso_source.json"


@dataclass
class IsoEntry:
    rel_path: str                     # POSIX path relative to ISO root (e.g. "PS3_GAME/PARAM.SFO")
    is_dir: bool
    extents: list[tuple[int, int]]    # list of (lba, byte_len)

    @property
    def size(self) -> int:
        return sum(n for _, n in self.extents)


def _sanitize_component(name: str) -> str:
    s = name.strip("\x00")
    if not s or s in (".", "..") or "/" in s or "\\" in s or ":" in s:
        raise ValueError(f"Unsafe ISO path component: {name!r}")
    if any(ord(c) < 0x20 for c in s):
        raise ValueError(f"Control character in ISO path component: {name!r}")
    return s


def _parse_rock_ridge_name(su: bytes) -> str | None:
    """Extract Rock Ridge NM (alternate name) from an ISO 9660 System Use field."""
    pos = 0
    parts: list[str] = []
    n = len(su)
    while pos + 4 <= n:
        sig = su[pos:pos + 2]
        length = su[pos + 2]
        if length < 4 or pos + length > n:
            break
        if sig == b"NM" and length >= 5:
            flags = su[pos + 4]
            if not (flags & 0x06):  # ignore CURRENT/PARENT flags
                parts.append(su[pos + 5:pos + length].decode("utf-8", errors="replace"))
                if not (flags & 0x01):  # CONTINUE bit clear -> done
                    break
        pos += length
    return "".join(parts) if parts else None


class Ps3IsoReader:
    def __init__(self, iso_path: Path):
        self.path = Path(iso_path)
        self._fp = open(self.path, "rb")
        self.file_size = self.path.stat().st_size
        self.block_size = SECTOR_SIZE
        self.is_joliet = False
        self.root_lba = 0
        self.root_size = 0
        self._parse_volume_descriptors()

    def close(self) -> None:
        if self._fp:
            self._fp.close()
            self._fp = None

    def __enter__(self) -> "Ps3IsoReader":
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    def _read_at(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.file_size:
            raise ValueError(f"ISO read out of bounds (off={offset}, len={length}, file={self.file_size})")
        self._fp.seek(offset)
        data = self._fp.read(length)
        if len(data) != length:
            raise ValueError(f"Short ISO read (wanted {length}, got {len(data)})")
        return data

    def _parse_volume_descriptors(self) -> None:
        pvd: tuple[int, int, int] | None = None
        svd: tuple[int, int, int] | None = None
        for sec in range(16, 64):
            off = sec * SECTOR_SIZE
            if off + SECTOR_SIZE > self.file_size:
                break
            vd = self._read_at(off, SECTOR_SIZE)
            if vd[1:6] != b"CD001":
                break
            vtype = vd[0]
            if vtype == 255:
                break
            if vtype not in (1, 2):
                continue
            blk_sz = struct.unpack_from("<H", vd, 128)[0] or SECTOR_SIZE
            if blk_sz not in (512, 1024, 2048, 4096):
                continue
            root_rec = vd[156:190]
            if root_rec[0] < 34:
                continue
            rlba = struct.unpack_from("<I", root_rec, 2)[0]
            rsz = struct.unpack_from("<I", root_rec, 10)[0]
            if vtype == 1 and pvd is None:
                pvd = (blk_sz, rlba, rsz)
            elif vtype == 2 and svd is None:
                esc = vd[88:91]
                if esc in JOLIET_ESCAPES:
                    svd = (blk_sz, rlba, rsz)

        chosen = svd or pvd
        if chosen is None:
            raise ValueError("Not a valid ISO 9660 disc image (no CD001 volume descriptor)")
        self.block_size, self.root_lba, self.root_size = chosen
        self.is_joliet = svd is not None

    def _read_dir_records(self, lba: int, size: int) -> list[IsoEntry]:
        if size <= 0 or size > 64 * 1024 * 1024:
            return []
        raw = self._read_at(lba * self.block_size, size)
        out: list[IsoEntry] = []
        pending: dict[str, IsoEntry] = {}
        pos = 0
        bs = self.block_size
        while pos < size:
            rec_len = raw[pos]
            if rec_len == 0:
                # Zero padding to next logical block boundary
                next_blk = ((pos // bs) + 1) * bs
                if next_blk <= pos:
                    break
                pos = next_blk
                continue
            if rec_len < 34 or pos + rec_len > size:
                raise ValueError(f"Malformed ISO directory record (rec_len={rec_len}, pos={pos}, dir_size={size})")
            rec = raw[pos:pos + rec_len]
            pos += rec_len

            ext_lba = struct.unpack_from("<I", rec, 2)[0]
            ext_len = struct.unpack_from("<I", rec, 10)[0]
            flags = rec[25]
            name_len = rec[32]
            if 33 + name_len > rec_len:
                raise ValueError(f"Malformed ISO directory entry name_len={name_len} > rec_len={rec_len}")
            raw_name = rec[33:33 + name_len]
            if raw_name in (b"\x00", b"\x01"):
                continue

            is_dir = bool(flags & 0x02)
            more_extents = bool(flags & 0x80)

            if self.is_joliet:
                name = raw_name.decode("utf-16-be", errors="strict")
                if ";" in name:
                    name = name.split(";", 1)[0]
            else:
                su_off = 33 + name_len + (0 if (name_len % 2 == 1) else 1)
                rr_name = _parse_rock_ridge_name(rec[su_off:]) if su_off < rec_len else None
                if rr_name:
                    name = rr_name
                else:
                    name = raw_name.decode("ascii", errors="replace")
                    if ";" in name:
                        name = name.split(";", 1)[0]
                    if not is_dir and name.endswith("."):
                        name = name[:-1]

            name = _sanitize_component(name)
            if name in pending:
                entry = pending[name]
                entry.extents.append((ext_lba, ext_len))
                if not more_extents:
                    del pending[name]
            else:
                entry = IsoEntry(rel_path=name, is_dir=is_dir, extents=[(ext_lba, ext_len)])
                out.append(entry)
                if more_extents and not is_dir:
                    pending[name] = entry
        if pending:
            raise ValueError(f"Unterminated multi-extent ISO entry: {', '.join(sorted(pending))}")
        return out

    def find_entry(self, path_str: str) -> IsoEntry | None:
        """Case-insensitive lookup of a path like 'PS3_GAME/PARAM.SFO' without scanning the whole disc."""
        parts = [p for p in path_str.replace("\\", "/").split("/") if p]
        if not parts:
            return None
        cur_lba = self.root_lba
        cur_sz = self.root_size
        for i, want in enumerate(parts):
            want_l = want.lower()
            hit = None
            for ent in self._read_dir_records(cur_lba, cur_sz):
                if ent.rel_path.lower() == want_l:
                    hit = ent
                    break
            if hit is None:
                return None
            if i == len(parts) - 1:
                return hit
            if not hit.is_dir or not hit.extents:
                return None
            cur_lba, cur_sz = hit.extents[0]
        return None

    def read_entry_bytes(self, entry: IsoEntry, max_bytes: int | None = None) -> bytes:
        chunks: list[bytes] = []
        rem = max_bytes
        for lba, length in entry.extents:
            if rem is not None and rem <= 0:
                break
            take = length if rem is None else min(length, rem)
            chunks.append(self._read_at(lba * self.block_size, take))
            if rem is not None:
                rem -= take
        return b"".join(chunks)

    def walk_subdir(self, subdir_name: str = "PS3_GAME") -> list[IsoEntry]:
        """Return all directory and file entries under subdir_name (paths relative to subdir_name)."""
        root_ent = self.find_entry(subdir_name)
        if root_ent is None or not root_ent.is_dir or not root_ent.extents:
            return []
        entries: list[IsoEntry] = []
        visited_lbas: set[int] = set()

        def _recurse(lba: int, size: int, prefix: str, depth: int) -> None:
            if depth > 32 or lba in visited_lbas:
                return
            visited_lbas.add(lba)
            for child in self._read_dir_records(lba, size):
                rel = f"{prefix}/{child.rel_path}" if prefix else child.rel_path
                entries.append(IsoEntry(rel_path=rel, is_dir=child.is_dir, extents=child.extents))
                if child.is_dir and child.extents:
                    _recurse(child.extents[0][0], child.extents[0][1], rel, depth + 1)

        _recurse(root_ent.extents[0][0], root_ent.extents[0][1], "", 0)
        return entries

    def copy_entry_to_file(
        self,
        entry: IsoEntry,
        dst_file: Path,
        chunk_cb: Callable[[int], None] | None = None,
    ) -> None:
        dst_file.parent.mkdir(parents=True, exist_ok=True)
        with open(dst_file, "wb") as out:
            for lba, length in entry.extents:
                off = lba * self.block_size
                if off + length > self.file_size:
                    raise ValueError(f"ISO extent out of bounds for {entry.rel_path}")
                self._fp.seek(off)
                rem = length
                while rem > 0:
                    buf = self._fp.read(min(rem, 1 << 20))
                    if not buf:
                        raise ValueError(f"Unexpected EOF while reading {entry.rel_path} from ISO")
                    out.write(buf)
                    rem -= len(buf)
                    if chunk_cb:
                        chunk_cb(len(buf))


def _iso_identity_fingerprint(iso_path: Path, sfo_bytes: bytes, entries: list[IsoEntry]) -> dict:
    """Fast cache identity combining canonical source path, size, mtime_ns, PARAM.SFO hash,
    and full PS3_GAME directory/extent table digest."""
    st = iso_path.stat()
    h = hashlib.sha256()
    h.update(sfo_bytes)
    for e in sorted(entries, key=lambda x: x.rel_path):
        h.update(e.rel_path.encode("utf-8"))
        h.update(b"\x00")
        for lba, length in e.extents:
            h.update(struct.pack("<QQ", lba, length))
    return {
        "source_path": str(iso_path.resolve()),
        "size": st.st_size,
        "mtime_ns": st.st_mtime_ns,
        "tree_sha256": h.hexdigest(),
    }


def parse_param_sfo_bytes(data: bytes) -> dict[str, str]:
    if len(data) < 20 or data[:4] != b"\x00PSF":
        return {}
    key_off, data_off, count = struct.unpack_from("<III", data, 8)
    out: dict[str, str] = {}
    for i in range(count):
        base = 20 + i * 16
        if base + 16 > len(data):
            break
        k_off, d_fmt, d_len, _d_max, v_off = struct.unpack_from("<HHIII", data, base)
        k_start = key_off + k_off
        k_end = data.find(b"\x00", k_start)
        if k_end < 0:
            continue
        key = data[k_start:k_end].decode("utf-8", errors="replace")
        v_start = data_off + v_off
        raw = data[v_start:v_start + d_len]
        if d_fmt in (0x0204, 0x0004):
            out[key] = raw.rstrip(b"\x00").decode("utf-8", errors="replace")
        elif d_fmt == 0x0404 and len(raw) >= 4:
            out[key] = str(struct.unpack_from("<I", raw, 0)[0])
    return out


def _looks_like_encrypted_ps3_iso(iso_path: Path) -> bool:
    try:
        with open(iso_path, "rb") as f:
            sec0 = f.read(4096)
        if len(sec0) >= 0x810:
            # PS3 encrypted discs store big-endian region count at offset 0 and "PlayStation3" at 0x800
            regions = struct.unpack_from(">I", sec0, 0)[0]
            if regions > 0 and regions <= 64 and b"PlayStation3" in sec0[0x800:0x820]:
                return True
    except OSError:
        pass
    return False


PS3_SKU_CATALOG: dict[str, dict[str, object]] = {
    # Armored Core V (NPWR03050_00)
    "BLUS30516": {"title_key": "acv",  "display_name": "Armored Core V", "region": "US",                 "media": "Blu-ray Disc", "req_ver": "01.03", "supported": True,  "roadmap": ""},
    "BLJM60378": {"title_key": "acv",  "display_name": "Armored Core V", "region": "Japan",              "media": "Blu-ray Disc", "req_ver": "01.04", "supported": False, "roadmap": "#64"},
    "BLES01440": {"title_key": "acv",  "display_name": "Armored Core V", "region": "Europe",             "media": "Blu-ray Disc", "req_ver": "01.03", "supported": False, "roadmap": "#65"},
    "BLAS50448": {"title_key": "acv",  "display_name": "Armored Core V", "region": "Asia",               "media": "Blu-ray Disc", "req_ver": "01.03", "supported": False, "roadmap": "#65"},
    "NPUB30992": {"title_key": "acv",  "display_name": "Armored Core V", "region": "US PSN Digital",     "media": "PSN Digital",  "req_ver": "01.03", "supported": False, "roadmap": "#65"},
    # Armored Core: Verdict Day (NPWR04749_00)
    "BLUS31194": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "US",                 "media": "Blu-ray Disc", "req_ver": "01.02", "supported": True,  "roadmap": ""},
    "BLJM61014": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "Japan",              "media": "Blu-ray Disc", "req_ver": "01.03", "supported": False, "roadmap": "#64"},
    "BLES01898": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "Europe",             "media": "Blu-ray Disc", "req_ver": "01.02", "supported": False, "roadmap": "#65"},
    "BLAS50618": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "Asia",               "media": "Blu-ray Disc", "req_ver": "01.02", "supported": False, "roadmap": "#65"},
    "NPUB31245": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "US PSN Digital",     "media": "PSN Digital",  "req_ver": "01.02", "supported": False, "roadmap": "#65"},
    "NPEB01440": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "Europe PSN Digital", "media": "PSN Digital",  "req_ver": "01.02", "supported": False, "roadmap": "#65"},
    "NPJB00370": {"title_key": "acvd", "display_name": "Armored Core: Verdict Day", "region": "Japan PSN Digital",  "media": "PSN Digital",  "req_ver": "01.03", "supported": False, "roadmap": "#64"},
}


def _normalize_ps3_serial(raw: str) -> str:
    s = (raw or "").strip().upper().replace("-", "").replace("_", "").replace(" ", "")
    if len(s) >= 9 and s[:2] in ("BL", "NP") and s[:4].isalpha() and s[4:9].isdigit():
        return s[:9]
    return (raw or "").strip()


def inspect_ps3_iso(iso_path: Path, expected_title_id: str = "BLUS30516") -> dict:
    """Fast (<10 ms) validation of a PS3 .iso / .dec.iso without extracting files."""
    exp_tid = _normalize_ps3_serial(expected_title_id) or "BLUS30516"
    exp_sku = PS3_SKU_CATALOG.get(exp_tid) or PS3_SKU_CATALOG["BLUS30516"]
    exp_name = str(exp_sku["display_name"])
    exp_ver = str(exp_sku["req_ver"])
    if not iso_path.is_file():
        return {"ok": False, "encrypted": False, "title_id": "", "message": f"ISO file not found: {iso_path}"}
    try:
        with Ps3IsoReader(iso_path) as rd:
            sfo_ent = rd.find_entry("PS3_GAME/PARAM.SFO")
            if sfo_ent is None or sfo_ent.is_dir:
                return {
                    "ok": False,
                    "encrypted": False,
                    "title_id": "",
                    "message": "Not a PS3 game disc ISO (PS3_GAME/PARAM.SFO missing)",
                }
            sfo_bytes = rd.read_entry_bytes(sfo_ent, max_bytes=262144)
            if sfo_bytes[:4] != b"\x00PSF":
                enc = _looks_like_encrypted_ps3_iso(iso_path)
                return {
                    "ok": False,
                    "encrypted": True,
                    "title_id": "",
                    "message": (
                        "Encrypted PS3 ISO — decrypt it first (e.g. PS3Dec -> .dec.iso) or extract PS3_GAME/"
                        if enc
                        else "PS3_GAME/PARAM.SFO is encrypted or unreadable — decrypt this ISO first"
                    ),
                }
            sfo = parse_param_sfo_bytes(sfo_bytes)
            tid = _normalize_ps3_serial(sfo.get("TITLE_ID", ""))
            title = sfo.get("TITLE", "").strip()
            app_ver = (sfo.get("APP_VER", "") or sfo.get("VERSION", "")).strip()
            ver_tag = f" v{app_ver}" if app_ver else ""
            found_sku = PS3_SKU_CATALOG.get(tid)
            if tid != exp_tid:
                if found_sku is not None:
                    region = str(found_sku["region"])
                    if found_sku["title_key"] != exp_sku["title_key"]:
                        return {
                            "ok": False,
                            "encrypted": False,
                            "title_id": tid,
                            "region": region,
                            "app_ver": app_ver,
                            "message": (
                                f"Found {found_sku['display_name']} ISO [{tid} ({region}){ver_tag}] — "
                                f"switch to {found_sku['display_name']} in Overed Hub, or select US {exp_name} ({exp_tid})"
                            ),
                        }
                    roadmap = str(found_sku["roadmap"])
                    return {
                        "ok": False,
                        "encrypted": False,
                        "title_id": tid,
                        "region": region,
                        "app_ver": app_ver,
                        "message": (
                            f"Wrong region ({tid}, {region}{ver_tag}) — regional SKU support is tracked in "
                            f"Milestone 8 ({roadmap}); OveredV currently requires US {exp_tid} + Update v{exp_ver}"
                        ),
                    }
                return {
                    "ok": False,
                    "encrypted": False,
                    "title_id": tid,
                    "region": "",
                    "app_ver": app_ver,
                    "message": f"Not {exp_name} US {exp_tid} (found {tid or 'unknown'}{ver_tag})",
                }
            eboot_ent = rd.find_entry("PS3_GAME/USRDIR/EBOOT.BIN")
            if eboot_ent is None or eboot_ent.is_dir:
                return {
                    "ok": False,
                    "encrypted": False,
                    "title_id": tid,
                    "message": "ISO is missing PS3_GAME/USRDIR/EBOOT.BIN",
                }
            eb_hdr = rd.read_entry_bytes(eboot_ent, max_bytes=16)
            if not (eb_hdr.startswith(b"SCE\x00") or eb_hdr.startswith(b"\x7fELF")):
                return {
                    "ok": False,
                    "encrypted": True,
                    "title_id": tid,
                    "message": "Encrypted PS3 ISO (data sectors still encrypted) — decrypt it first (e.g. PS3Dec)",
                }
            gb = iso_path.stat().st_size / (1024 ** 3)
            return {
                "ok": True,
                "encrypted": False,
                "title_id": tid,
                "title": title,
                "region": str(exp_sku["region"]),
                "app_ver": app_ver,
                "joliet": rd.is_joliet,
                "message": f"Decrypted ISO verified ({tid}{ver_tag}, {gb:.2f} GB — will extract PS3_GAME/ automatically)",
            }
    except Exception as exc:
        if _looks_like_encrypted_ps3_iso(iso_path):
            return {
                "ok": False,
                "encrypted": True,
                "title_id": "",
                "message": "Encrypted PS3 ISO — decrypt it first (e.g. PS3Dec -> .dec.iso) or extract PS3_GAME/",
            }
        return {"ok": False, "encrypted": False, "title_id": "", "message": f"Invalid ISO image: {exc}"}


def extract_ps3_game_from_iso(
    iso_path: Path,
    dst_vfs_root: Path,
    expected_title_id: str = "BLUS30516",
    progress_cb: Callable[[int, int, str], None] | None = None,
) -> Path:
    """Extract PS3_GAME/ from a verified decrypted PS3 ISO into dst_vfs_root/PS3_GAME/.

    Uses a fingerprint sentinel so re-running setup skips re-extracting unchanged ISOs,
    and extracts into a staging directory before swapping atomically into place.
    """
    info = inspect_ps3_iso(iso_path, expected_title_id=expected_title_id)
    if not info["ok"]:
        raise RuntimeError(info["message"])

    dst_vfs_root.mkdir(parents=True, exist_ok=True)
    final_dir = dst_vfs_root / "PS3_GAME"
    sentinel_path = final_dir / ISO_SENTINEL_NAME

    with Ps3IsoReader(iso_path) as rd:
        sfo_ent = rd.find_entry("PS3_GAME/PARAM.SFO")
        assert sfo_ent is not None
        sfo_bytes = rd.read_entry_bytes(sfo_ent, max_bytes=262144)
        entries = rd.walk_subdir("PS3_GAME")
        files = [e for e in entries if not e.is_dir]
        total_bytes = sum(e.size for e in files)
        if not files or total_bytes <= 0:
            raise RuntimeError("No files found inside PS3_GAME/ in ISO")

        fp = _iso_identity_fingerprint(iso_path, sfo_bytes, entries)
        if (
            sentinel_path.is_file()
            and (final_dir / "PARAM.SFO").is_file()
            and (final_dir / "USRDIR" / "EBOOT.BIN").is_file()
        ):
            try:
                prev = json.loads(sentinel_path.read_text(encoding="utf-8"))
                if (
                    prev.get("source_path") == fp["source_path"]
                    and prev.get("size") == fp["size"]
                    and prev.get("mtime_ns") == fp["mtime_ns"]
                    and prev.get("tree_sha256") == fp["tree_sha256"]
                ):
                    if progress_cb:
                        progress_cb(1, 1, "Extracted ISO cache up to date")
                    return dst_vfs_root
            except Exception:
                pass

        # Require extracted size + 512 MiB headroom
        free_bytes = shutil.disk_usage(dst_vfs_root).free
        need_bytes = total_bytes + (512 << 20)
        if free_bytes < need_bytes:
            raise RuntimeError(
                f"Not enough free disk space in {dst_vfs_root} to extract ISO "
                f"(need {need_bytes / (1024**3):.2f} GB free, only {free_bytes / (1024**3):.2f} GB available)"
            )

        stage_dir = dst_vfs_root / f".PS3_GAME.extract.{os.getpid()}"
        if stage_dir.exists():
            shutil.rmtree(stage_dir)
        stage_dir.mkdir(parents=True, exist_ok=True)
        stage_real = stage_dir.resolve()
        done_bytes = 0
        try:
            for e in entries:
                if e.is_dir:
                    target = (stage_real / e.rel_path).resolve()
                    target.relative_to(stage_real)
                    target.mkdir(parents=True, exist_ok=True)

            for e in files:
                target = (stage_real / e.rel_path).resolve()
                target.relative_to(stage_real)

                def _on_chunk(n: int, _rel: str = e.rel_path) -> None:
                    nonlocal done_bytes
                    done_bytes += n
                    if progress_cb:
                        progress_cb(done_bytes, total_bytes, _rel)

                rd.copy_entry_to_file(e, target, chunk_cb=_on_chunk)

            fp_record = dict(fp)
            fp_record["file_count"] = len(files)
            fp_record["total_bytes"] = total_bytes
            (stage_dir / ISO_SENTINEL_NAME).write_text(json.dumps(fp_record, indent=2) + "\n", encoding="utf-8")

            backup = dst_vfs_root / f".PS3_GAME.old.{os.getpid()}"
            if backup.exists():
                shutil.rmtree(backup)
            def _safe_replace(a: Path, b: Path) -> None:
                if os.name != "nt":
                    os.replace(a, b)
                    return
                import time as _t
                for attempt in range(12):
                    try:
                        os.replace(a, b)
                        return
                    except PermissionError:
                        if attempt == 11:
                            raise
                        _t.sleep(min(0.5, 0.05 * (attempt + 1)))
                    except OSError as exc:
                        if getattr(exc, "winerror", None) not in (5, 32) or attempt == 11:
                            raise
                        _t.sleep(min(0.5, 0.05 * (attempt + 1)))

            if final_dir.is_symlink():
                final_dir.unlink()
            elif final_dir.exists():
                _safe_replace(final_dir, backup)
            try:
                _safe_replace(stage_dir, final_dir)
            except Exception:
                if backup.exists() and not final_dir.exists():
                    _safe_replace(backup, final_dir)
                raise
            if backup.exists():
                shutil.rmtree(backup, ignore_errors=True)
        finally:
            if stage_dir.exists():
                shutil.rmtree(stage_dir, ignore_errors=True)

    return dst_vfs_root
