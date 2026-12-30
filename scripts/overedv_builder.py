#!/usr/bin/env python3
"""All-in-one clean-room setup, auto-discovery, RPCS3 decryptor, lifter, and
freestanding game-module compiler for OveredV (Armored Core V BLUS30516 v01.03).

Used both by the native graphical Setup Wizard (overedv-setup --json) and as a
standalone CLI tool. Ships zero game bytes, zero firmware, and zero keys.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import ctypes
import hashlib
import http.client
import importlib.util
import json
import os
import platform
import re
import shlex
import shutil
import ssl
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parent.parent


def _detect_setup_version(src_root: Path) -> str:
    try:
        ver_txt = (src_root / "port" / "overedv_version.h").read_text(encoding="utf-8")
        m = re.search(r'#define\s+OVEREDV_VERSION_STR\s+"v?(\d+\.\d+\.\d+)', ver_txt)
        if m:
            return m.group(1)
    except Exception:
        pass
    return "0.9.8"


SETUP_USER_AGENT = f"OveredV-Setup/{_detect_setup_version(ROOT)}"


def load_spu_table(src_root: Path, title: str = "acv") -> dict:
    spec = get_title_spec(title)
    return json.loads((src_root / spec["spu_table_rel"]).read_text(encoding="utf-8"))


def load_toolchain_manifest(src_root: Path) -> dict:
    p = src_root / "scripts" / "toolchain.json"
    if not p.is_file():
        return {}
    try:
        return json.loads(p.read_text(encoding="utf-8")).get("tools", {})
    except Exception:
        return {}


def current_llvm_tool_key() -> str:
    return "llvm-win64" if os.name == "nt" else "llvm-linux-x64"


def _is_windows() -> bool:
    return os.name == "nt"


_WIN_NO_WINDOW: int = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0


def _retry_replace(src: Path, dst: Path, retries: int = 12, hint: str = "") -> None:
    """Atomic replace with brief backoff on Windows AV/Defender sharing locks."""
    if os.name != "nt":
        os.replace(src, dst)
        return
    last_exc: OSError | None = None
    for attempt in range(retries):
        try:
            os.replace(src, dst)
            return
        except PermissionError as exc:
            last_exc = exc
        except OSError as exc:
            if getattr(exc, "winerror", None) not in (5, 32):
                raise
            last_exc = exc
        time.sleep(min(0.5, 0.05 * (attempt + 1)))
    assert last_exc is not None
    if hint:
        raise RuntimeError(f"Could not replace {dst}: {last_exc}\n{hint}") from last_exc
    raise last_exc


def _find_ca_bundle() -> str | None:
    """Locate a valid system CA bundle (critical for python-build-standalone on Linux)."""
    for env_k in ("SSL_CERT_FILE", "NIX_SSL_CERT_FILE", "CURL_CA_BUNDLE"):
        v = os.environ.get(env_k, "").strip()
        if v and Path(v).is_file():
            return v
    if os.name != "nt":
        for p in (
            "/etc/ssl/certs/ca-certificates.crt",
            "/etc/pki/tls/certs/ca-bundle.crt",
            "/etc/ssl/ca-bundle.pem",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/etc/ssl/cert.pem",
        ):
            if Path(p).is_file():
                return p
    return None


def _ssl_context() -> ssl.SSLContext | None:
    if os.name == "nt":
        return None
    ca = _find_ca_bundle()
    if ca:
        return ssl.create_default_context(cafile=ca)
    return None


def clean_host_env(strip_appimage: bool = False) -> dict[str, str]:
    """Return process env with AppImage's LD_LIBRARY_PATH restored to host original."""
    env = os.environ.copy()
    env["LC_NUMERIC"] = "C"
    env["PYTHONUTF8"] = "1"
    env["PYTHONIOENCODING"] = "utf-8:replace"
    if os.name != "nt" and not env.get("SSL_CERT_FILE"):
        ca = _find_ca_bundle()
        if ca:
            env["SSL_CERT_FILE"] = ca
    if os.name != "nt" and "OVEREDV_HAS_ORIG_LD_LIBRARY_PATH" in env:
        orig = env.get("OVEREDV_ORIG_LD_LIBRARY_PATH", "")
        if env.get("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH") == "1" and orig:
            env["LD_LIBRARY_PATH"] = orig
        else:
            env.pop("LD_LIBRARY_PATH", None)
    if strip_appimage:
        for k in (
            "APPIMAGE",
            "APPDIR",
            "ARGV0",
            "OWD",
            "APPIMAGE_EXTRACT_AND_RUN",
            "OVEREDV_HAS_ORIG_LD_LIBRARY_PATH",
            "OVEREDV_ORIG_LD_LIBRARY_PATH",
            "PYTHONDONTWRITEBYTECODE",
        ):
            env.pop(k, None)
    return env


def compiler_subprocess_env(
    clang_bin: str,
    lld_bin: str | None = None,
    tmp_dir: Path | None = None,
) -> dict[str, str]:
    env = clean_host_env()
    for poison in ("CL", "_CL_", "LINK", "_LINK_", "INCLUDE", "LIB", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"):
        env.pop(poison, None)
    if tmp_dir is not None:
        tmp_dir.mkdir(parents=True, exist_ok=True)
        env["TMPDIR"] = str(tmp_dir)
        env["TEMP"] = str(tmp_dir)
        env["TMP"] = str(tmp_dir)
    if os.name != "nt":
        sys_libs = {"/lib", "/lib64", "/usr/lib", "/usr/lib64", "/usr/local/lib", "/usr/local/lib64"}
        extra_libs: list[str] = []
        for tool in (clang_bin, lld_bin or ""):
            if not tool:
                continue
            try:
                cand_lib = Path(tool).resolve().parent.parent / "lib"
            except OSError:
                continue
            cand_s = str(cand_lib)
            if (
                cand_s not in sys_libs
                and cand_s not in extra_libs
                and cand_lib.is_dir()
                and any(cand_lib.glob("libxml2.so*"))
            ):
                extra_libs.append(cand_s)
        if extra_libs:
            prev = env.get("LD_LIBRARY_PATH", "")
            env["LD_LIBRARY_PATH"] = ":".join(extra_libs + ([prev] if prev else []))
    return env


def _safe_extract_zip(zip_path: Path, dst_dir: Path) -> None:
    dst_real = dst_dir.resolve()
    with zipfile.ZipFile(zip_path, "r") as zf:
        for zi in zf.infolist():
            name = zi.filename.replace("\\", "/")
            if not name or name.endswith("/"):
                continue
            mode = (zi.external_attr >> 16) & 0o170000
            if mode == 0o120000:
                raise RuntimeError(f"Refusing symlink inside zip archive: {zi.filename!r}")
            parts = PurePosixPath(name).parts
            if name.startswith("/") or ".." in parts or (parts and ":" in parts[0]):
                raise RuntimeError(f"Refusing unsafe zip entry: {zi.filename!r}")
            target = (dst_real / PurePosixPath(*parts)).resolve()
            try:
                target.relative_to(dst_real)
            except ValueError:
                raise RuntimeError(f"Zip entry escapes destination: {zi.filename!r}")
            target.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(zi, "r") as src, open(target, "wb") as out:
                shutil.copyfileobj(src, out, 1 << 20)


def _safe_extract_tar(tar_path: Path, dst_dir: Path) -> None:
    dst_real = dst_dir.resolve()
    with tarfile.open(tar_path, "r:*") as tf:
        for m in tf.getmembers():
            name = m.name.replace("\\", "/")
            while name.startswith("./"):
                name = name[2:]
            if not name or name == ".":
                continue
            parts = PurePosixPath(name).parts
            if name.startswith("/") or ".." in parts or (parts and ":" in parts[0]):
                raise RuntimeError(f"Refusing unsafe tar entry: {m.name!r}")
            if not (m.isdir() or m.isreg()):
                raise RuntimeError(f"Refusing non-regular tar entry: {m.name!r}")
            target = (dst_real / PurePosixPath(*parts)).resolve()
            try:
                target.relative_to(dst_real)
            except ValueError:
                raise RuntimeError(f"Tar entry escapes destination: {m.name!r}")
            if m.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                src = tf.extractfile(m)
                if src is None:
                    continue
                with src, open(target, "wb") as out:
                    shutil.copyfileobj(src, out, 1 << 20)
                if m.mode & 0o111:
                    os.chmod(target, 0o755)
                else:
                    os.chmod(target, 0o644)


def _find_system_curl() -> str | None:
    if os.name == "nt":
        sys_root = Path(os.environ.get("SystemRoot", r"C:\Windows"))
        sys_curl = sys_root / "System32" / "curl.exe"
        if sys_curl.is_file():
            return str(sys_curl)
        return shutil.which("curl.exe") or shutil.which("curl")
    return shutil.which("curl") or shutil.which("wget")


def _download_with_curl(
    url: str,
    dl_tmp: Path,
    exp_size: int,
    em: Emitter,
    label_prefix: str,
    progress_scale: float,
    timeout_s: float,
) -> tuple[int, str]:
    """Download via system curl (or wget on Linux) when Python OpenSSL hits
    CERTIFICATE_VERIFY_FAILED or transient TLS failures."""
    curl_bin = _find_system_curl()
    if not curl_bin:
        raise OSError("System curl/wget not available for fallback")
    dl_tmp.unlink(missing_ok=True)
    is_wget = Path(curl_bin).name.lower().startswith("wget")
    if is_wget:
        cmd = [
            curl_bin,
            "-q",
            "--timeout=30",
            "-U", SETUP_USER_AGENT,
            "-O", dl_tmp.name,
            url,
        ]
    else:
        cmd = [
            curl_bin,
            "-fSL",
            "--silent",
            "--show-error",
            "--connect-timeout", "30",
            "--max-time", str(max(60, int(timeout_s))),
            "-A", SETUP_USER_AGENT,
            "-o", dl_tmp.name,
            url,
        ]
    env = clean_host_env(strip_appimage=True)
    t0 = time.monotonic()
    last_emit = 0.0
    proc = subprocess.Popen(
        cmd,
        cwd=str(dl_tmp.parent),
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        env=env,
        creationflags=_WIN_NO_WINDOW,
    )
    try:
        while proc.poll() is None:
            now = time.monotonic()
            if now - t0 > timeout_s:
                proc.kill()
                proc.wait(timeout=5)
                raise RuntimeError(f"{label_prefix} download timed out after {int(timeout_s)} seconds")
            got_now = 0
            try:
                if dl_tmp.is_file():
                    got_now = dl_tmp.stat().st_size
            except OSError:
                got_now = 0
            if got_now > exp_size:
                proc.kill()
                proc.wait(timeout=5)
                raise RuntimeError(f"{label_prefix} download exceeded expected size ({exp_size} bytes)")
            if now - last_emit >= 0.25:
                last_emit = now
                frac = min(1.0, got_now / float(max(1, exp_size)))
                elapsed = max(0.05, now - t0)
                eta = (elapsed / frac - elapsed) if frac > 0.02 else None
                em.emit(
                    "progress",
                    fraction=frac * progress_scale,
                    done=got_now,
                    total=exp_size,
                    eta_s=eta,
                    label=f"Downloading {label_prefix}: {got_now / (1024*1024):.1f} / {exp_size / (1024*1024):.1f} MB",
                )
            time.sleep(0.15)
        stderr_out = (proc.stderr.read() if proc.stderr else b"").decode("utf-8", errors="replace").strip()
        if proc.returncode != 0:
            raise OSError(f"{Path(curl_bin).name} failed (exit {proc.returncode}): {stderr_out or 'download error'}")
        if not dl_tmp.is_file():
            raise OSError(f"{Path(curl_bin).name} exited 0 without creating output file")
        got = dl_tmp.stat().st_size
        if got > exp_size:
            raise RuntimeError(f"{label_prefix} download exceeded expected size ({exp_size} bytes)")
        got_sha = sha256_file(dl_tmp)
        em.emit(
            "progress",
            fraction=min(1.0, got / float(max(1, exp_size))) * progress_scale,
            done=got,
            total=exp_size,
            eta_s=0.0,
            label=f"Downloading {label_prefix}: {got / (1024*1024):.1f} / {exp_size / (1024*1024):.1f} MB",
        )
        return got, got_sha
    finally:
        if proc.stderr:
            try:
                proc.stderr.close()
            except OSError:
                pass


def download_and_extract_tool(entry: dict, dst_dir: Path, em: Emitter, label_prefix: str = "Portable LLVM") -> None:
    url = str(entry.get("url") or "").strip()
    exp_sha = str(entry.get("sha256") or "").strip().lower()
    exp_size = int(entry.get("size") or 0)
    if not url or not exp_sha or exp_size <= 0:
        raise RuntimeError(f"{label_prefix} download entry is not pinned in scripts/toolchain.json")

    stamp = dst_dir / ".toolchain.stamp"
    if stamp.is_file() and stamp.read_text(encoding="utf-8").strip() == exp_sha:
        return

    dst_dir.parent.mkdir(parents=True, exist_ok=True)
    ext = ".zip" if url.lower().endswith(".zip") else (".tar.xz" if url.lower().endswith(".tar.xz") else ".tar.gz")
    dl_tmp = dst_dir.parent / f".dl_{dst_dir.name}.{os.getpid()}{ext}"
    unpack_tmp = dst_dir.parent / f".unpack_{dst_dir.name}.{os.getpid()}"
    try:
        em.emit("log", line=f"Downloading {label_prefix} ({exp_size / (1024 * 1024):.1f} MB)...")
        last_dl_err: Exception | None = None
        got = 0
        got_sha = ""
        use_curl_fallback = False
        is_http = url.lower().startswith(("http://", "https://"))
        for attempt in range(1, 4):
            try:
                if use_curl_fallback and is_http:
                    got, got_sha = _download_with_curl(url, dl_tmp, exp_size, em, label_prefix, 0.85, 600.0)
                else:
                    req = urllib.request.Request(url, headers={"User-Agent": SETUP_USER_AGENT})
                    h = hashlib.sha256()
                    got = 0
                    t0 = time.monotonic()
                    last_emit = 0.0
                    with urllib.request.urlopen(req, timeout=60, context=_ssl_context()) as resp, open(dl_tmp, "wb") as out:
                        while True:
                            if time.monotonic() - t0 > 600.0:
                                raise RuntimeError(f"{label_prefix} download timed out after 600 seconds")
                            chunk = resp.read(256 * 1024)
                            if not chunk:
                                break
                            if got + len(chunk) > exp_size:
                                raise RuntimeError(
                                    f"{label_prefix} download exceeded expected size ({exp_size} bytes)"
                                )
                            out.write(chunk)
                            h.update(chunk)
                            got += len(chunk)
                            now = time.monotonic()
                            if now - last_emit >= 0.25 or got >= exp_size:
                                last_emit = now
                                frac = min(1.0, got / float(exp_size))
                                elapsed = max(0.05, now - t0)
                                eta = (elapsed / frac - elapsed) if frac > 0.02 else None
                                em.emit(
                                    "progress",
                                    fraction=frac * 0.85,
                                    done=got,
                                    total=exp_size,
                                    eta_s=eta,
                                    label=f"Downloading {label_prefix}: {got / (1024*1024):.1f} / {exp_size / (1024*1024):.1f} MB",
                                )
                    got_sha = h.hexdigest().lower()
                if got < exp_size and attempt < 3:
                    raise OSError(f"Incomplete download ({got} / {exp_size} bytes)")
                last_dl_err = None
                break
            except (urllib.error.URLError, http.client.HTTPException, TimeoutError, ConnectionError, OSError) as exc:
                last_dl_err = exc
                dl_tmp.unlink(missing_ok=True)
                if attempt < 3:
                    if not use_curl_fallback and is_http and _find_system_curl():
                        use_curl_fallback = True
                        em.emit(
                            "log",
                            line=f"{label_prefix} download attempt {attempt}/3 failed ({exc}); retrying via system curl...",
                        )
                    else:
                        em.emit("log", line=f"{label_prefix} download attempt {attempt}/3 failed ({exc}); retrying...")
                    time.sleep(2.0 * attempt)
                else:
                    raise RuntimeError(f"Failed downloading {label_prefix} from {url}:\n{exc}") from exc
        if last_dl_err is not None:
            raise RuntimeError(f"Failed downloading {label_prefix}: {last_dl_err}")

        if got != exp_size or got_sha != exp_sha:
            raise RuntimeError(
                f"{label_prefix} download integrity check failed!\n"
                f"Expected: {exp_sha} ({exp_size} bytes)\n"
                f"Got:      {got_sha} ({got} bytes)"
            )

        em.emit("progress", fraction=0.90, done=exp_size, total=exp_size, label=f"Extracting {label_prefix}...")
        em.emit("log", line=f"Verified SHA-256 ({got_sha[:16]}...); extracting into {dst_dir}...")
        if unpack_tmp.exists():
            shutil.rmtree(unpack_tmp)
        unpack_tmp.mkdir(parents=True, exist_ok=True)
        if ext == ".zip":
            _safe_extract_zip(dl_tmp, unpack_tmp)
        else:
            _safe_extract_tar(dl_tmp, unpack_tmp)
        (unpack_tmp / ".toolchain.stamp").write_text(exp_sha + "\n", encoding="utf-8")

        backup = dst_dir.parent / f".old_{dst_dir.name}.{os.getpid()}"
        if backup.exists():
            shutil.rmtree(backup)
        if dst_dir.exists():
            _retry_replace(dst_dir, backup)
        _retry_replace(unpack_tmp, dst_dir)
        if backup.exists():
            shutil.rmtree(backup, ignore_errors=True)
        em.emit("progress", fraction=1.0, done=exp_size, total=exp_size, label=f"{label_prefix} ready")
    finally:
        dl_tmp.unlink(missing_ok=True)
        if unpack_tmp.exists():
            shutil.rmtree(unpack_tmp, ignore_errors=True)


def ensure_compiler(
    data_dir: Path,
    src_root: Path,
    em: Emitter,
    explicit_clang: str | None = None,
) -> dict[str, str | None]:
    comp = find_compiler(data_dir, explicit_clang=explicit_clang)
    if comp["clang"] and comp["lld"]:
        return comp
    tools_mf = load_toolchain_manifest(src_root)
    key = current_llvm_tool_key()
    entry = tools_mf.get(key)
    if not entry or not entry.get("sha256"):
        raise RuntimeError(
            "Compiler (clang + lld) not found locally and no pinned portable LLVM archive is available."
        )
    llvm_dir = data_dir / "tools" / "llvm"
    download_and_extract_tool(entry, llvm_dir, em, label_prefix=f"Portable LLVM {entry.get('version', '')}".strip())
    comp = find_compiler(data_dir, explicit_clang=explicit_clang)
    if not comp["clang"] or not comp["lld"]:
        raise RuntimeError(f"Portable LLVM extracted into {llvm_dir}, but clang/lld binaries were not found")
    return comp

OVEREDV_SPLIT_ABI = 4
OVEREDV_MANIFEST_VERSION = 1
OVEREDV_SPU_SCHEMA = 6
EXPECTED_TITLE_ID = "BLUS30516"
DLC_RAP_NAME = "UP0700-BLUS30516_00-ACVDLC0000010000.rap"
SAVE_DIR_NAME = "BLUS30516GAMEDAT0C8"

# Official Sony PS3 CDN Update 01.03 cumulative PKG for US Armored Core V (BLUS30516).
# Matches Sony's official BLUS30516-ver.xml manifest; verified by exact size, SHA-1, and SHA-256.
UPDATE_0103_PKG_NAME = "UP0700-BLUS30516_00-ACVPATCH00000103-A0103-V0101-PE.pkg"
UPDATE_0103_PKG_URL = (
    "http://b0.ww.np.dl.playstation.net/tppkg/np/BLUS30516/BLUS30516_T2/"
    "edcaea5b3ac20e46/UP0700-BLUS30516_00-ACVPATCH00000103-A0103-V0101-PE.pkg"
)
UPDATE_0103_PKG_SIZE = 13913936
UPDATE_0103_PKG_SHA256 = "e1328184afd610a9ed7af82d9dd3df52d3f3625414fec426a1f077d6b5a34372"

# Official Sony PS3 CDN Update 01.02 cumulative PKG for US Armored Core: Verdict Day (BLUS31194).
# Matches Sony's official BLUS31194-ver.xml manifest (SHA-1 body aa677e6e1bcc4af85256c0458c31d1fca071c9d8).
UPDATE_0102_PKG_NAME = "UP0700-BLUS31194_00-ACVDDGPATCH00102-A0102-V0100-PE.pkg"
UPDATE_0102_PKG_URL = (
    "http://b0.ww.np.dl.playstation.net/tppkg/np/BLUS31194/BLUS31194_T1/"
    "f715ab00b64011e8/UP0700-BLUS31194_00-ACVDDGPATCH00102-A0102-V0100-PE.pkg"
)
UPDATE_0102_PKG_SIZE = 36605104
UPDATE_0102_PKG_SHA256 = "c2cd02b514ce5c037607a25c96d5d241ca1cbccf89cbdf936e6ea161921ce19f"

TITLE_SPECS: dict[str, dict] = {
    "acv": {
        "key": "acv",
        "display_name": "Armored Core V",
        "title_id": EXPECTED_TITLE_ID,
        "update_ver": "01.03",
        "update_size_label": "13.3 MB",
        "update_pkg_name": UPDATE_0103_PKG_NAME,
        "update_pkg_url": UPDATE_0103_PKG_URL,
        "update_pkg_size": UPDATE_0103_PKG_SIZE,
        "update_pkg_sha256": UPDATE_0103_PKG_SHA256,
        "dlc_rap_name": DLC_RAP_NAME,
        "dlc_game_dir": "",
        "save_dir_name": SAVE_DIR_NAME,
        "save_sibling_prefixes": ("BLUS30516PAINT014", "BLUS30516ASSMBLY064", "BLUS30516DESDOC"),
        "region_hints": {
            "BLES01440": " (Europe)",
            "BLJM60378": " (Japan)",
        },
        "disc_search_names": ("Armored Core V", "BLUS30516"),
        "iso_keywords": ("blus30516", "armored", "acv"),
        "spu_table_rel": "scripts/spu_table.json",
        "data_subdir": "",
        "module_stem": "overedv_game",
        "paths_env_name": "acv_paths.env",
        "ppu_native_hooks": ("0x0016BE94=acv_hook_ppu_memcpy",),
        "spu_hooks_src": "port/acv_spu_hooks.c",
        "edge_hooks_src": "port/acv_edge_hooks.c",
        "ppu_hooks_src": "port/acv_ppu_hooks.c",
        "spu_workloads_title": "acv",
        "spu_fmod_elf": "spu_0003_at_01AA1200",
        "spu_fmod_blocks": (
            "0x5160-0x51E8=acv_hook_fmod_mix8",
            "0xF97C-0xF994=acv_hook_fmod_throttle",
        ),
        "spu_inflate_elf": "spu_0000_at_01A06C00",
        "spu_inflate_hook": "0x8768=spu_hook_inflate_ls",
        "spu_disp_elf": "spu_0001_at_01A20380",
        "spu_disp_bi_switches": (
            "0x5548=0x554C:43",
            "0x9230=0x9234:16",
            "0x11958=0x1195C:4",
            "0x12500=0x12504:4",
        ),
        "spu_disp_native_hooks": (
            "0x6178=acv_hook_spu1_flush_rs0",
            "0x6680=acv_hook_spu1_flush_rs",
            "0x6E58=acv_hook_spu1_flush_fp",
            "0x7638=acv_hook_spu1_flush_rs3",
            "0x7928=acv_hook_spu1_flush_rs2",
            "0x8128=acv_hook_spu1_flush_tex",
            "0x8DA8=acv_hook_spu1_flush_vp_rt",
            "0x9D50=acv_hook_spu1_flush_vp",
            "0xA580=spu_hook_put_wait",
            "0xA6F0=acv_hook_get_wait",
            "0x12F90=acv_hook_jq_push",
            "0x131E0=acv_hook_jq_trysync",
        ),
        "spu_disp_native_blocks": (
            "0x5420-0x5524=acv_hook_ring_fetch",
            "0x56E8-0x56F8=acv_hook_ring_post",
        ),
    },
    "acvd": {
        "key": "acvd",
        "display_name": "Armored Core: Verdict Day",
        "title_id": "BLUS31194",
        "update_ver": "01.02",
        "update_size_label": "34.9 MB",
        "update_pkg_name": UPDATE_0102_PKG_NAME,
        "update_pkg_url": UPDATE_0102_PKG_URL,
        "update_pkg_size": UPDATE_0102_PKG_SIZE,
        "update_pkg_sha256": UPDATE_0102_PKG_SHA256,
        "dlc_rap_name": "UP0700-BLUS31194_00-ACVDCATALOG00100.rap",
        "dlc_game_dir": "BLUS31194_DLC",
        "save_dir_name": "BLUS31194GAME20C8",
        "save_sibling_prefixes": ("BLUS31194",),
        "region_hints": {
            "BLES01898": " (Europe)",
            "BLJM61014": " (Japan)",
            "NPUB31245": " (PSN Digital)",
        },
        "disc_search_names": (
            "Armored Core Verdict Day",
            "Armored Core - Verdict Day",
            "Armored Core: Verdict Day",
            "ACVD",
            "ACVD Unbound",
            "BLUS31194",
        ),
        "iso_keywords": ("blus31194", "verdict", "acvd", "armored"),
        "spu_table_rel": "scripts/acvd_spu_table.json",
        "data_subdir": "acvd",
        "module_stem": "overedvd_game",
        "paths_env_name": "acvd_paths.env",
        "ppu_native_hooks": (
            "0x0018225C=acv_hook_ppu_memcpy",
            "0x01A64B14=acvd_hook_scene_cull_frustum",
            "0x01A5AD34=acvd_hook_world_frustum_rebuild",
            "0x01A55C34=acvd_hook_garage_frustum",
        ),
        "spu_hooks_src": "port/titles/acvd/acvd_spu_hooks.c",
        "edge_hooks_src": "port/titles/acvd/acvd_edge_hooks.c",
        "ppu_hooks_src": "port/titles/acvd/acvd_ppu_hooks.c",
        "spu_workloads_title": "acvd",
        "spu_fmod_elf": "spu_0003_at_01BA7A00",
        "spu_fmod_blocks": (
            "0x4948-0x49D0=acv_hook_fmod_mix8",
            "0x110A4-0x110BC=acv_hook_fmod_throttle",
        ),
        "spu_inflate_elf": "spu_0002_at_01B9D200",
        "spu_inflate_hook": "0x7D70=spu_hook_inflate_ls",
        "spu_disp_elf": "spu_0000_at_01B87900",
        "spu_disp_bi_switches": (
            "0x5548=0x554C:43",
            "0x9390=0x9394:16",
            "0x11AD8=0x11ADC:4",
            "0x12680=0x12684:4",
        ),
        "spu_disp_native_hooks": (
            "0x6230=acv_hook_spu1_flush_rs0",
            "0x67E0=acv_hook_spu1_flush_rs",
            "0x6FB8=acv_hook_spu1_flush_fp",
            "0x7798=acv_hook_spu1_flush_rs3",
            "0x7A88=acv_hook_spu1_flush_rs2",
            "0x8288=acv_hook_spu1_flush_tex",
            "0x8F10=acv_hook_spu1_flush_vp_rt",
            "0x9EA8=acv_hook_spu1_flush_vp",
            "0xA6D8=spu_hook_put_wait",
            "0xA848=acv_hook_get_wait",
            "0x13110=acv_hook_jq_push",
            "0x13360=acv_hook_jq_trysync",
        ),
        "spu_disp_native_blocks": (
            "0x5420-0x5524=acv_hook_ring_fetch",
            "0x56E8-0x56F8=acv_hook_ring_post",
        ),
    },
}


# Multi-SKU catalog mirroring port/overed_sku.h (#63) across all 12 regional & PSN PS3 releases.
SKU_CATALOG: dict[str, dict[str, object]] = {
    # Armored Core V (NPWR03050_00)
    "BLUS30516": {
        "serial": "BLUS30516", "title_key": "acv", "display_name": "Armored Core V",
        "region_code": "US", "region_label": "US", "media_kind": "Blu-ray Disc",
        "required_update": "01.03", "np_comm_id": "NPWR03050_00", "np_service_id": "UP0700-BLUS30516_00",
        "save_dir_prefix": "BLUS30516", "save_dir_name": "BLUS30516GAMEDAT0C8",
        "supported": True, "roadmap_issue": "",
    },
    "BLJM60378": {
        "serial": "BLJM60378", "title_key": "acv", "display_name": "Armored Core V",
        "region_code": "JP", "region_label": "Japan", "media_kind": "Blu-ray Disc",
        "required_update": "01.04", "np_comm_id": "NPWR03050_00", "np_service_id": "JP0506-BLJM60378_00",
        "save_dir_prefix": "BLJM60378", "save_dir_name": "BLJM60378GAMEDAT0C8",
        "supported": False, "roadmap_issue": "#64",
    },
    "BLES01440": {
        "serial": "BLES01440", "title_key": "acv", "display_name": "Armored Core V",
        "region_code": "EU", "region_label": "Europe", "media_kind": "Blu-ray Disc",
        "required_update": "01.03", "np_comm_id": "NPWR03050_00", "np_service_id": "EP0700-BLES01440_00",
        "save_dir_prefix": "BLES01440", "save_dir_name": "BLES01440GAMEDAT0C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "BLAS50448": {
        "serial": "BLAS50448", "title_key": "acv", "display_name": "Armored Core V",
        "region_code": "ASIA", "region_label": "Asia", "media_kind": "Blu-ray Disc",
        "required_update": "01.03", "np_comm_id": "NPWR03050_00", "np_service_id": "HP0700-BLAS50448_00",
        "save_dir_prefix": "BLAS50448", "save_dir_name": "BLAS50448GAMEDAT0C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "NPUB30992": {
        "serial": "NPUB30992", "title_key": "acv", "display_name": "Armored Core V",
        "region_code": "US-PSN", "region_label": "US PSN Digital", "media_kind": "PSN Digital",
        "required_update": "01.03", "np_comm_id": "NPWR03050_00", "np_service_id": "UP0700-NPUB30992_00",
        "save_dir_prefix": "BLUS30516", "save_dir_name": "BLUS30516GAMEDAT0C8",
        "supported": False, "roadmap_issue": "#65",
    },
    # Armored Core: Verdict Day (NPWR04749_00)
    "BLUS31194": {
        "serial": "BLUS31194", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "US", "region_label": "US", "media_kind": "Blu-ray Disc",
        "required_update": "01.02", "np_comm_id": "NPWR04749_00", "np_service_id": "UP0700-BLUS31194_00",
        "save_dir_prefix": "BLUS31194", "save_dir_name": "BLUS31194GAME20C8",
        "supported": True, "roadmap_issue": "",
    },
    "BLJM61014": {
        "serial": "BLJM61014", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "JP", "region_label": "Japan", "media_kind": "Blu-ray Disc",
        "required_update": "01.03", "np_comm_id": "NPWR04749_00", "np_service_id": "JP0506-BLJM61014_00",
        "save_dir_prefix": "BLJM61014", "save_dir_name": "BLJM61014GAME20C8",
        "supported": False, "roadmap_issue": "#64",
    },
    "BLES01898": {
        "serial": "BLES01898", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "EU", "region_label": "Europe", "media_kind": "Blu-ray Disc",
        "required_update": "01.02", "np_comm_id": "NPWR04749_00", "np_service_id": "EP0700-BLES01898_00",
        "save_dir_prefix": "BLES01898", "save_dir_name": "BLES01898GAME20C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "BLAS50618": {
        "serial": "BLAS50618", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "ASIA", "region_label": "Asia", "media_kind": "Blu-ray Disc",
        "required_update": "01.02", "np_comm_id": "NPWR04749_00", "np_service_id": "HP0700-BLAS50618_00",
        "save_dir_prefix": "BLAS50618", "save_dir_name": "BLAS50618GAME20C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "NPUB31245": {
        "serial": "NPUB31245", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "US-PSN", "region_label": "US PSN Digital", "media_kind": "PSN Digital",
        "required_update": "01.02", "np_comm_id": "NPWR04749_00", "np_service_id": "UP0700-NPUB31245_00",
        "save_dir_prefix": "BLUS31194", "save_dir_name": "BLUS31194GAME20C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "NPEB01440": {
        "serial": "NPEB01440", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "EU-PSN", "region_label": "Europe PSN Digital", "media_kind": "PSN Digital",
        "required_update": "01.02", "np_comm_id": "NPWR04749_00", "np_service_id": "EP0700-NPEB01440_00",
        "save_dir_prefix": "BLES01898", "save_dir_name": "BLES01898GAME20C8",
        "supported": False, "roadmap_issue": "#65",
    },
    "NPJB00370": {
        "serial": "NPJB00370", "title_key": "acvd", "display_name": "Armored Core: Verdict Day",
        "region_code": "JP-PSN", "region_label": "Japan PSN Digital", "media_kind": "PSN Digital",
        "required_update": "01.03", "np_comm_id": "NPWR04749_00", "np_service_id": "JP0506-NPJB00370_00",
        "save_dir_prefix": "BLJM61014", "save_dir_name": "BLJM61014GAME20C8",
        "supported": False, "roadmap_issue": "#64",
    },
}

_PS3_SERIAL_RE = re.compile(r"(?<![A-Z0-9])((?:BL|NP)[A-Z]{2})[-_ ]?(\d{5})(?!\d)", re.IGNORECASE)


def extract_ps3_serial(raw: str | None) -> str:
    if not raw:
        return ""
    m = _PS3_SERIAL_RE.search(raw)
    if not m:
        return ""
    return f"{m.group(1).upper()}{m.group(2)}"


def find_sku_entry(raw: str | None) -> dict[str, object] | None:
    serial = extract_ps3_serial(raw)
    return SKU_CATALOG.get(serial) if serial else None


def get_title_spec(title: str | None = "acv") -> dict:
    raw = (title or "acv").strip()
    sku = find_sku_entry(raw)
    if sku is not None:
        return TITLE_SPECS[str(sku["title_key"])]
    key = raw.lower()
    if key in ("vd", "overedvd", "npwr04749_00"):
        key = "acvd"
    elif key in ("v", "overedv", "npwr03050_00", ""):
        key = "acv"
    if key not in TITLE_SPECS:
        raise ValueError(f"Unsupported title {title!r} (expected one of: {', '.join(sorted(TITLE_SPECS))})")
    return TITLE_SPECS[key]


def title_work_root(data_dir: Path, title: str | None = "acv") -> Path:
    sub = get_title_spec(title)["data_subdir"]
    return (data_dir / sub) if sub else data_dir

_FAST_AES_FN = None
_FAST_AES_PROBED = False


def _make_fast_aes128_ecb():
    """Return a fast OS-native AES-128-ECB(key, blocks) -> bytes function using OpenSSL
    libcrypto (Linux/macOS) or Windows BCrypt (bcrypt.dll), verified against FIPS-197."""
    global _FAST_AES_FN, _FAST_AES_PROBED
    if _FAST_AES_PROBED:
        return _FAST_AES_FN
    _FAST_AES_PROBED = True

    fips_key = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
    fips_pt = bytes.fromhex("00112233445566778899aabbccddeeff")
    fips_ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")

    fn = None
    if os.name == "nt":
        try:
            bc = ctypes.windll.bcrypt
            BCRYPT_ALG_HANDLE = ctypes.c_void_p
            BCRYPT_KEY_HANDLE = ctypes.c_void_p

            def _win_ecb(key: bytes, blocks: bytes) -> bytes:
                if not blocks:
                    return b""
                alg = BCRYPT_ALG_HANDLE()
                kh = BCRYPT_KEY_HANDLE()
                if bc.BCryptOpenAlgorithmProvider(ctypes.byref(alg), ctypes.c_wchar_p("AES"), None, 0) != 0:
                    raise OSError("BCryptOpenAlgorithmProvider failed")
                try:
                    mode = ctypes.create_unicode_buffer("ChainingModeECB")
                    if bc.BCryptSetProperty(
                        alg, ctypes.c_wchar_p("ChainingMode"),
                        ctypes.byref(mode), ctypes.sizeof(mode), 0,
                    ) != 0:
                        raise OSError("BCryptSetProperty ECB failed")
                    if bc.BCryptGenerateSymmetricKey(
                        alg, ctypes.byref(kh), None, 0,
                        ctypes.c_char_p(key), len(key), 0,
                    ) != 0:
                        raise OSError("BCryptGenerateSymmetricKey failed")
                    try:
                        out = ctypes.create_string_buffer(len(blocks))
                        cb_res = ctypes.c_ulong(0)
                        st = bc.BCryptEncrypt(
                            kh, ctypes.c_char_p(blocks), len(blocks),
                            None, None, 0, out, len(blocks), ctypes.byref(cb_res), 0,
                        )
                        if st != 0 or cb_res.value != len(blocks):
                            raise OSError(f"BCryptEncrypt failed (status={st})")
                        return out.raw[:len(blocks)]
                    finally:
                        bc.BCryptDestroyKey(kh)
                finally:
                    bc.BCryptCloseAlgorithmProvider(alg, 0)

            fn = _win_ecb
        except Exception:
            fn = None
    else:
        for libname in ("libcrypto.so.3", "libcrypto.so.1.1", "libcrypto.so"):
            try:
                lc = ctypes.CDLL(libname)
                lc.EVP_CIPHER_CTX_new.restype = ctypes.c_void_p
                lc.EVP_aes_128_ecb.restype = ctypes.c_void_p
                lc.EVP_EncryptInit_ex.argtypes = [
                    ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p
                ]
                lc.EVP_CIPHER_CTX_set_padding.argtypes = [ctypes.c_void_p, ctypes.c_int]
                lc.EVP_EncryptUpdate.argtypes = [
                    ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_char_p, ctypes.c_int
                ]
                lc.EVP_CIPHER_CTX_free.argtypes = [ctypes.c_void_p]

                def _ossl_ecb(key: bytes, blocks: bytes, _lc=lc) -> bytes:
                    if not blocks:
                        return b""
                    ctx = _lc.EVP_CIPHER_CTX_new()
                    if not ctx:
                        raise OSError("EVP_CIPHER_CTX_new failed")
                    try:
                        cipher = _lc.EVP_aes_128_ecb()
                        if _lc.EVP_EncryptInit_ex(ctx, cipher, None, key, None) != 1:
                            raise OSError("EVP_EncryptInit_ex failed")
                        _lc.EVP_CIPHER_CTX_set_padding(ctx, 0)
                        out = ctypes.create_string_buffer(len(blocks) + 16)
                        out_len = ctypes.c_int(0)
                        # Process in <= 64 MiB chunks to stay well inside c_int range
                        pos = 0
                        pieces: list[bytes] = []
                        while pos < len(blocks):
                            chunk = blocks[pos:pos + (64 << 20)]
                            if _lc.EVP_EncryptUpdate(ctx, out, ctypes.byref(out_len), chunk, len(chunk)) != 1:
                                raise OSError("EVP_EncryptUpdate failed")
                            pieces.append(out.raw[:out_len.value])
                            pos += len(chunk)
                        return b"".join(pieces)
                    finally:
                        _lc.EVP_CIPHER_CTX_free(ctx)

                if _ossl_ecb(fips_key, fips_pt) == fips_ct:
                    fn = _ossl_ecb
                    break
            except Exception:
                continue

    if fn is not None:
        try:
            if fn(fips_key, fips_pt) == fips_ct:
                _FAST_AES_FN = fn
        except Exception:
            _FAST_AES_FN = None
    return _FAST_AES_FN


def is_ps3_pkg_file(path: Path) -> bool:
    try:
        with path.open("rb") as f:
            return f.read(4) == b"\x7fPKG"
    except OSError:
        return False


def _load_ps3_iso_module(src_root: Path):
    mod_path = src_root / "scripts" / "ps3_iso.py"
    if not mod_path.is_file():
        mod_path = Path(__file__).resolve().parent / "ps3_iso.py"
    spec = importlib.util.spec_from_file_location("overedv_ps3_iso", str(mod_path))
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not load ISO helper: {mod_path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules["overedv_ps3_iso"] = mod
    spec.loader.exec_module(mod)
    return mod


def extract_ps3_pkg_fast(
    pkg_path: Path,
    dst_dir: Path,
    ps3recomp_dir: Path,
    em: Emitter,
    validate_stage_cb=None,
    update_label: str = "Update 01.03",
) -> Path:
    """Extract a PS3 .pkg using ps3recomp/tools/pkg_extract.py accelerated with OS-native AES.

    Extracts and validates completely inside a private staging directory (rejecting truncated
    payloads and path escapes), then installs atomically with rollback and zero symlink following.
    """
    pkg_tool = ps3recomp_dir / "tools" / "pkg_extract.py"
    if not pkg_tool.is_file():
        raise RuntimeError(f"Missing ps3recomp PKG extractor: {pkg_tool}")

    spec = importlib.util.spec_from_file_location("ps3recomp_pkg_extract", str(pkg_tool))
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not import {pkg_tool}")
    pe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(pe)

    fast_aes = _make_fast_aes128_ecb()
    if fast_aes is not None:
        pe._ecb_encrypt = fast_aes

    pkg_file_size = pkg_path.stat().st_size
    with pkg_path.open("rb") as f:
        hdr = f.read(0xA0)
        if len(hdr) < 0xA0 or hdr[:4] != b"\x7fPKG":
            raise RuntimeError(f"Not a valid PS3 .pkg file: {pkg_path}")
        rev = struct.unpack(">H", hdr[4:6])[0]
        item_count = struct.unpack(">I", hdr[0x14:0x18])[0]
        data_off = struct.unpack(">Q", hdr[0x20:0x28])[0]
        data_size = struct.unpack(">Q", hdr[0x28:0x30])[0]
        if data_off < 0xA0 or data_off + data_size > pkg_file_size:
            raise RuntimeError(
                f"Truncated PS3 .pkg data region (declared {data_off + data_size} bytes, file is {pkg_file_size} bytes)"
            )
        riv = hdr[0x70:0x80]
        hdr60 = hdr[0x60:0xA0]

        def decrypt_range(used: str, start: int, length: int) -> bytes:
            if start < 0 or length < 0 or start + length > data_size:
                raise RuntimeError(
                    f"PS3 .pkg entry out of bounds (start={start}, length={length}, data_size={data_size})"
                )
            if length == 0:
                return b""
            sb = start // 16
            off = start - sb * 16
            nb = (off + length + 15) // 16
            read_pos = data_off + sb * 16
            read_len = min(nb * 16, pkg_file_size - read_pos)
            if read_len < off + length:
                raise RuntimeError(
                    f"Truncated PS3 .pkg payload (wanted {off + length} bytes at {read_pos}, got {read_len})"
                )
            f.seek(read_pos)
            chunk = f.read(read_len)
            if len(chunk) < off + length:
                raise RuntimeError(f"Short read from PS3 .pkg (wanted {off + length}, got {len(chunk)})")
            ks = pe._keystream(used, riv, hdr60, sb, (len(chunk) + 15) // 16)
            m = min(len(chunk), len(ks))
            if m < off + length:
                raise RuntimeError("Short keystream while decrypting PS3 .pkg")
            a = int.from_bytes(chunk[:m], "big") ^ int.from_bytes(ks[:m], "big")
            dec = a.to_bytes(m, "big")[off:off + length]
            if len(dec) != length:
                raise RuntimeError(f"Decrypted PS3 .pkg entry truncated ({len(dec)} != {length})")
            return dec

        def parse_table(used: str):
            hdr_len = min(data_size, item_count * 0x20 + (1 << 20))
            dec = decrypt_range(used, 0, hdr_len)
            alt = {used: dec}

            def with_key(k: str, off: int, n: int) -> bytes:
                if off + n > hdr_len:
                    return decrypt_range(k, off, n)
                if k not in alt:
                    alt[k] = decrypt_range(k, 0, hdr_len)
                return alt[k][off:off + n]

            names = []
            for i in range(item_count):
                e = dec[i * 0x20:(i + 1) * 0x20]
                if len(e) < 0x20:
                    return None
                no, ns = struct.unpack(">II", e[:8])
                fo, fs = struct.unpack(">QQ", e[8:0x18])
                flags = struct.unpack(">I", e[0x18:0x1C])[0]
                k = used if used == "debug" else ("psp" if flags & 0x10000000 else "finalized")
                if no + ns > data_size or fo + fs > data_size:
                    return None
                nm = with_key(k, no, ns)
                if not nm or any(c < 0x20 or c > 0x7E for c in nm):
                    return None
                names.append((nm.decode("ascii"), fo, fs, k))
            return names

        used = None
        names = None
        for cand in (("debug" if rev == 0 else "finalized"), "finalized", "psp", "debug"):
            names = parse_table(cand)
            if names:
                used = cand
                break
        if not used or not names:
            raise RuntimeError(f"Could not decrypt PS3 PKG file table: {pkg_path.name}")

        # Refuse symlinked destination ancestors
        dst_dir.parent.mkdir(parents=True, exist_ok=True)
        stage = Path(tempfile.mkdtemp(prefix=f".pkg_extract_{os.getpid()}_", dir=str(dst_dir.parent)))
        stage_real = stage.resolve()
        try:
            file_items = [(nm, fo, fs, k) for (nm, fo, fs, k) in names if fs > 0]
            em.emit(
                "log",
                line=f"Extracting {pkg_path.name} ({len(file_items)} files, "
                     f"{'native AES' if fast_aes else 'pure-Python AES'})...",
            )
            extracted_rels: set[Path] = set()
            for idx, (nm, fo, fs, k) in enumerate(file_items):
                op = Path(pe.out_path(str(stage_real), nm)).resolve()
                try:
                    rel = op.relative_to(stage_real)
                except ValueError:
                    raise RuntimeError(f"PKG entry escapes destination: {nm!r}")
                op.parent.mkdir(parents=True, exist_ok=True)
                op.write_bytes(decrypt_range(k, fo, fs))
                extracted_rels.add(rel)
                em.emit(
                    "progress",
                    fraction=0.65 + 0.30 * ((idx + 1) / max(1, len(file_items))),
                    done=idx + 1,
                    total=len(file_items),
                    label=f"Extracting {update_label} ({idx + 1}/{len(file_items)}): {nm}",
                )

            if validate_stage_cb is not None:
                validate_stage_cb(stage_real)

            # Preserve any non-conflicting real regular files already in dst_dir (e.g. DLC assets)
            # without ever following symlinks inside dst_dir.
            if dst_dir.is_dir() and not dst_dir.is_symlink():
                for root_s, dirnames, filenames in os.walk(dst_dir, followlinks=False):
                    root_p = Path(root_s)
                    # Do not descend into symlinked subdirectories
                    dirnames[:] = [d for d in dirnames if not (root_p / d).is_symlink()]
                    for fn in filenames:
                        src_f = root_p / fn
                        if src_f.is_symlink() or not src_f.is_file():
                            continue
                        rel_f = src_f.relative_to(dst_dir)
                        if rel_f not in extracted_rels:
                            dst_f = stage_real / rel_f
                            dst_f.parent.mkdir(parents=True, exist_ok=True)
                            shutil.copy2(src_f, dst_f)

            # Atomic directory swap with rollback (never merges through existing descendant symlinks)
            backup = dst_dir.parent / f".old_{dst_dir.name}.{os.getpid()}"
            if backup.exists():
                shutil.rmtree(backup)
            moved_old = False
            if dst_dir.is_symlink():
                dst_dir.unlink()
            elif dst_dir.exists():
                _retry_replace(dst_dir, backup)
                moved_old = True
            try:
                _retry_replace(stage_real, dst_dir)
            except Exception:
                if moved_old and backup.exists() and not dst_dir.exists():
                    _retry_replace(backup, dst_dir)
                raise
            if moved_old and backup.exists():
                shutil.rmtree(backup, ignore_errors=True)
        finally:
            if stage_real.exists():
                shutil.rmtree(stage_real, ignore_errors=True)
    return dst_dir


def ensure_update_pkg(
    data_dir: Path,
    src_root: Path,
    ps3recomp_dir: Path,
    em: Emitter,
    local_pkg: Path | None = None,
    title: str = "acv",
) -> tuple[Path, Path]:
    """Download (if needed), cryptographically verify, and extract the official cumulative
    title update PKG into <title_dir>/gamedata/dev_hdd0/game/<TITLE_ID>/."""
    spec = get_title_spec(title)
    title_dir = title_work_root(data_dir, title)
    title_id = spec["title_id"]
    upd_ver = spec["update_ver"]
    upd_label = f"Update {upd_ver}"
    pkg_name = spec["update_pkg_name"]
    pkg_url = spec["update_pkg_url"]
    pkg_size = int(spec["update_pkg_size"])
    pkg_sha256 = spec["update_pkg_sha256"].lower()

    table = load_spu_table(src_root, title=title)
    exp_bin = table["inputs"]["eboot_bin"]
    exp_bin_sha = exp_bin["sha256"].lower()
    exp_bin_sz = int(exp_bin["size"])

    patch_dst = title_dir / "gamedata" / "dev_hdd0" / "game" / title_id
    eboot_bin_dst = patch_dst / "USRDIR" / "EBOOT.BIN"
    patch_bnd_dst = patch_dst / "USRDIR" / "bind" / "patch.bnd"

    if (
        local_pkg is None
        and not patch_dst.is_symlink()
        and eboot_bin_dst.is_file()
        and patch_bnd_dst.is_file()
        and eboot_bin_dst.stat().st_size == exp_bin_sz
        and sha256_file(eboot_bin_dst) == exp_bin_sha
    ):
        em.emit("log", line=f"{upd_label} already installed and verified.")
        return eboot_bin_dst, patch_dst

    if local_pkg is not None:
        pkg_to_use = local_pkg
        if not is_ps3_pkg_file(pkg_to_use):
            raise RuntimeError(f"Selected file is not a valid PS3 .pkg: {pkg_to_use}")
        pkg_fp = inspect_pkg_header_for_title(pkg_to_use, title=title)
        if not pkg_fp["ok"]:
            raise RuntimeError(str(pkg_fp["message"]))
    else:
        cache_dir = title_dir / "setup" / "cache"
        cache_dir.mkdir(parents=True, exist_ok=True)
        cached_pkg = cache_dir / pkg_name
        need_dl = True
        if cached_pkg.is_file() and cached_pkg.stat().st_size == pkg_size:
            if sha256_file(cached_pkg) == pkg_sha256:
                need_dl = False
                em.emit("log", line=f"Using cached {upd_label} PKG ({pkg_name}).")
        if need_dl:
            em.emit(
                "log",
                line=f"Downloading official {title_id} {upd_label} from Sony PS3 CDN "
                     f"({pkg_size / (1024 * 1024):.1f} MB)...",
            )
            dl_tmp = cache_dir / f".dl_update_{os.getpid()}.pkg.tmp"
            try:
                got = 0
                got_sha256 = ""
                use_curl_fallback = False
                for attempt in range(1, 4):
                    try:
                        if use_curl_fallback:
                            got, got_sha256 = _download_with_curl(
                                pkg_url,
                                dl_tmp,
                                pkg_size,
                                em,
                                upd_label,
                                0.60,
                                300.0,
                            )
                        else:
                            req = urllib.request.Request(
                                pkg_url,
                                headers={"User-Agent": SETUP_USER_AGENT},
                            )
                            h256 = hashlib.sha256()
                            got = 0
                            t0 = time.monotonic()
                            last_emit = 0.0
                            with urllib.request.urlopen(req, timeout=60, context=_ssl_context()) as resp, open(dl_tmp, "wb") as out:
                                while True:
                                    if time.monotonic() - t0 > 300.0:
                                        raise RuntimeError(f"{upd_label} PKG download timed out after 300 seconds")
                                    chunk = resp.read(256 * 1024)
                                    if not chunk:
                                        break
                                    if got + len(chunk) > pkg_size:
                                        raise RuntimeError(
                                            f"{upd_label} PKG download exceeded expected size ({pkg_size} bytes)"
                                        )
                                    out.write(chunk)
                                    h256.update(chunk)
                                    got += len(chunk)
                                    now = time.monotonic()
                                    if now - last_emit >= 0.20 or got >= pkg_size:
                                        last_emit = now
                                        frac = min(1.0, got / float(pkg_size))
                                        elapsed = max(0.05, now - t0)
                                        eta = (elapsed / frac - elapsed) if frac > 0.02 else None
                                        em.emit(
                                            "progress",
                                            fraction=frac * 0.60,
                                            done=got,
                                            total=pkg_size,
                                            eta_s=eta,
                                            label=f"Downloading {upd_label}: {got / (1024*1024):.1f} / "
                                                  f"{pkg_size / (1024*1024):.1f} MB",
                                        )
                            got_sha256 = h256.hexdigest().lower()
                        if got < pkg_size and attempt < 3:
                            raise OSError(f"Incomplete PKG download ({got} / {pkg_size} bytes)")
                        break
                    except (urllib.error.URLError, http.client.HTTPException, TimeoutError, ConnectionError, OSError) as exc:
                        dl_tmp.unlink(missing_ok=True)
                        if attempt < 3:
                            if not use_curl_fallback and _find_system_curl():
                                use_curl_fallback = True
                                em.emit(
                                    "log",
                                    line=f"{upd_label} download attempt {attempt}/3 failed ({exc}); retrying via system curl...",
                                )
                            else:
                                em.emit("log", line=f"{upd_label} download attempt {attempt}/3 failed ({exc}); retrying...")
                            time.sleep(2.0 * attempt)
                        else:
                            raise RuntimeError(
                                f"Failed downloading {title_id} {upd_label} from Sony PS3 CDN:\n{exc}\n"
                                "Check internet connection, or click BROWSE FILE on Card 2 to select a local .pkg."
                            ) from exc
                if got != pkg_size or got_sha256 != pkg_sha256:
                    raise RuntimeError(
                        f"{upd_label} PKG download failed integrity verification!\n"
                        f"Expected SHA-256: {pkg_sha256} ({pkg_size} bytes)\n"
                        f"Got SHA-256:      {got_sha256} ({got} bytes)"
                    )
                _retry_replace(dl_tmp, cached_pkg)
                em.emit("log", line=f"Verified {upd_label} PKG SHA-256 ({got_sha256[:16]}...).")
            finally:
                dl_tmp.unlink(missing_ok=True)
        pkg_to_use = cached_pkg

    def _validate_stage(stage_root: Path) -> None:
        eb = stage_root / "USRDIR" / "EBOOT.BIN"
        pb = stage_root / "USRDIR" / "bind" / "patch.bnd"
        if not eb.is_file() or not pb.is_file():
            raise RuntimeError(
                f"Extracted PKG did not contain expected {title_id} {upd_label} files "
                "(USRDIR/EBOOT.BIN and USRDIR/bind/patch.bnd)."
            )
        got_eb_sha = sha256_file(eb)
        if eb.stat().st_size != exp_bin_sz or got_eb_sha != exp_bin_sha:
            raise RuntimeError(
                f"Extracted PKG EBOOT.BIN does not match US {title_id} {upd_label}!\n"
                f"Expected: {exp_bin_sha} ({exp_bin_sz} bytes)\n"
                f"Got:      {got_eb_sha} ({eb.stat().st_size} bytes)"
            )

    extract_ps3_pkg_fast(
        pkg_to_use, patch_dst, ps3recomp_dir, em,
        validate_stage_cb=_validate_stage,
        update_label=upd_label,
    )
    em.emit("log", line=f"Installed {upd_label} into {patch_dst}.")
    return eboot_bin_dst, patch_dst


def ensure_update_0103_pkg(
    data_dir: Path,
    src_root: Path,
    ps3recomp_dir: Path,
    em: Emitter,
    local_pkg: Path | None = None,
) -> tuple[Path, Path]:
    """Backwards-compatible wrapper for BLUS30516 Update 01.03."""
    return ensure_update_pkg(data_dir, src_root, ps3recomp_dir, em, local_pkg=local_pkg, title="acv")


class Emitter:
    def __init__(self, json_mode: bool = False, log_path: Path | None = None):
        self.json_mode = json_mode
        self.log_path = log_path
        self._lock = threading.Lock()
        self._log_fp = None
        if log_path is not None:
            try:
                log_path.parent.mkdir(parents=True, exist_ok=True)
                self._log_fp = open(log_path, "w", encoding="utf-8")
                self._log_fp.write(
                    f"=== OveredV Setup Build Log ({time.strftime('%Y-%m-%d %H:%M:%S')}) ===\n"
                    f"Platform: {platform.platform()} ({platform.machine()})\n"
                    f"Python:   {sys.executable} ({platform.python_version()})\n"
                    f"CPUs:     {os.cpu_count()}  AvailRAM: {available_memory_mb()} MB\n\n"
                )
                self._log_fp.flush()
            except OSError:
                self._log_fp = None

    def close(self) -> None:
        with self._lock:
            if self._log_fp is not None:
                try:
                    self._log_fp.flush()
                    self._log_fp.close()
                except OSError:
                    pass
                self._log_fp = None

    def _write_log_locked(self, kind: str, payload: dict) -> None:
        if self._log_fp is None:
            return
        try:
            ts = time.strftime("%H:%M:%S")
            if kind == "step":
                self._log_fp.write(
                    f"[{ts}] STEP {payload.get('index', 0) + 1}/{payload.get('total', 1)} "
                    f"{payload.get('name', '')}: {payload.get('detail', '')}\n"
                )
            elif kind == "log":
                self._log_fp.write(f"[{ts}] {payload.get('line', '')}\n")
            elif kind == "error":
                self._log_fp.write(f"[{ts}] ERROR: {payload.get('message', '')}\n")
                if payload.get("detail"):
                    self._log_fp.write(f"{payload['detail']}\n")
            elif kind == "done":
                self._log_fp.write(f"[{ts}] DONE: {payload.get('game_module', '')}\n")
            self._log_fp.flush()
        except OSError:
            pass

    def emit(self, kind: str, **payload) -> None:
        with self._lock:
            if kind == "error" and self.log_path is not None and not payload.get("log_path"):
                payload["log_path"] = str(self.log_path)
            self._write_log_locked(kind, payload)
            if self.json_mode:
                obj = {"type": kind, **payload}
                sys.stdout.write(json.dumps(obj, ensure_ascii=True) + "\n")
                sys.stdout.flush()
            else:
                if kind == "step":
                    print(f"[{payload.get('index', 0) + 1}/{payload.get('total', 1)}] "
                          f"{payload.get('name', '')}: {payload.get('detail', '')}", flush=True)
                elif kind == "progress":
                    pct = int(round(float(payload.get("fraction", 0.0)) * 100.0))
                    eta = payload.get("eta_s")
                    eta_s = f" (ETA {int(eta)}s)" if eta is not None and eta >= 1 else ""
                    print(f"  {pct:3d}% {payload.get('label', '')}{eta_s}", flush=True)
                elif kind == "log":
                    print(f"  | {payload.get('line', '')}", flush=True)
                elif kind == "error":
                    print(f"ERROR: {payload.get('message', '')}", file=sys.stderr, flush=True)
                    if payload.get("detail"):
                        print(payload["detail"], file=sys.stderr, flush=True)
                elif kind == "done":
                    print(f"READY: {payload.get('game_module', '')}", flush=True)


def parse_param_sfo(path: Path) -> dict[str, str]:
    """Minimal pure-Python PS3 PARAM.SFO parser returning string/int fields."""
    data = path.read_bytes()
    if len(data) < 20 or data[:4] != b"\x00PSF":
        raise ValueError("Not a valid PS3 PARAM.SFO file")
    key_off, data_off, count = struct.unpack_from("<III", data, 8)
    out: dict[str, str] = {}
    for i in range(count):
        off = 20 + i * 16
        if off + 16 > len(data):
            break
        k_off, fmt, v_len, _v_max, v_off = struct.unpack_from("<HHIII", data, off)
        k_start = key_off + k_off
        k_end = data.find(b"\x00", k_start)
        if k_end < 0:
            continue
        key = data[k_start:k_end].decode("utf-8", errors="replace")
        v_start = data_off + v_off
        raw = data[v_start:v_start + v_len]
        if fmt == 0x0404 and len(raw) >= 4:
            out[key] = str(struct.unpack_from("<I", raw, 0)[0])
        else:
            out[key] = raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    return out


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def is_elf_file(path: Path) -> bool:
    try:
        with path.open("rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def is_ps3_prx_elf(path: Path) -> bool:
    """Validate that a file is a structurally sound decrypted PPC64 PS3 PRX ELF."""
    try:
        st = path.stat()
        file_sz = st.st_size
        if file_sz < 8192 or file_sz > 8 * 1024 * 1024:
            return False
        with path.open("rb") as f:
            hdr = f.read(64)
            if len(hdr) < 64 or hdr[:4] != b"\x7fELF":
                return False
            if hdr[4] != 2 or hdr[5] != 2:  # ELFCLASS64, ELFDATA2MSB
                return False
            e_type, e_machine = struct.unpack_from(">HH", hdr, 16)
            if e_type != 0xFFA4 or e_machine != 0x0015:  # ET_SCE_PRX, EM_PPC64
                return False
            e_phoff = struct.unpack_from(">Q", hdr, 0x20)[0]
            e_phentsize, e_phnum = struct.unpack_from(">HH", hdr, 0x36)
            if e_phentsize != 0x38 or not (1 <= e_phnum <= 64):
                return False
            ph_bytes = e_phnum * 0x38
            if e_phoff < 64 or e_phoff + ph_bytes > file_sz:
                return False
            f.seek(e_phoff)
            ph_data = f.read(ph_bytes)
        if len(ph_data) != ph_bytes:
            return False
        load_count = 0
        has_rela = False
        max_end = 0
        for i in range(e_phnum):
            p_type, _p_flags, p_off, p_vaddr, p_paddr, p_filesz, p_memsz, _p_align = struct.unpack_from(
                ">IIQQQQQQ", ph_data, i * 0x38
            )
            if p_type == 1:  # PT_LOAD
                if p_memsz < p_filesz or p_off + p_filesz > file_sz:
                    return False
                end = p_vaddr + p_memsz
                if end > 0x1F0000:  # must fit comfortably inside the 2 MiB PRX guest slot
                    return False
                if load_count == 0 and p_paddr + 52 > file_sz:
                    return False
                if end > max_end:
                    max_end = end
                load_count += 1
            elif p_type == 0x700000A4:  # PT_SCE_PPURELA
                if p_off + p_filesz > file_sz or (p_filesz % 24) != 0:
                    return False
                has_rela = True
        return load_count >= 1 and has_rela and max_end > 0
    except OSError:
        return False


def detect_ps3_fw_version(dev_flash: Path | None) -> str:
    """Read official PS3 version string (e.g. '4.92') from dev_flash/vsh/etc/version.txt if present."""
    if not dev_flash:
        return ""
    vt = dev_flash / "vsh" / "etc" / "version.txt"
    if not vt.is_file():
        return ""
    try:
        first = vt.read_text(encoding="utf-8", errors="ignore").splitlines()[0]
        m = re.search(r"release:\s*0*(\d+)\.(\d{2})", first)
        if m:
            return f"{m.group(1)}.{m.group(2)}"
    except Exception:
        pass
    return ""


REQUIRED_LIBSRE_NIDS = frozenset({
    0x011EE38B, 0x1656D49F, 0x1D2BCA4B, 0x73E06F91, 0x8A85674D,
})
REQUIRED_LIBSPURS_JQ_NIDS = frozenset({
    0x0F03F712, 0x26FA81B4, 0x43DDAB4F, 0x8C97A96C, 0x8CE4CFFA, 0x983BE7FC,
    0xB53436E7, 0xC39173A4, 0xC485D207, 0xF11FE0F1, 0xF244E799, 0xF5DE6363,
    0xFACB3CED,
})


def validate_lifted_prx_exports(mod: str, exports_json: Path) -> None:
    """Verify lifted PS3 firmware PRX exports the NIDs required by OveredV (works across 4.8x-4.92+)."""
    data = json.loads(exports_json.read_text(encoding="utf-8"))
    exports = data.get("exports") or {}
    if mod == "libsre":
        spurs_fns = exports.get("cellSpurs") or {}
        spurs_nids = {int(str(nid_s), 16) for nid_s in spurs_fns.keys()}
        missing = sorted(REQUIRED_LIBSRE_NIDS - spurs_nids)
        if missing or len(spurs_fns) < 20:
            miss_s = ", ".join(f"0x{n:08X}" for n in missing[:8])
            detail = (
                f"missing {len(missing)} required cellSpurs NID export(s): {miss_s}"
                if missing
                else f"only {len(spurs_fns)} cellSpurs exports found"
            )
            raise RuntimeError(
                f"libsre.prx failed export verification ({detail}).\n"
                "Make sure you are using official PS3 system firmware (dev_flash/sys/external/libsre.sprx)."
            )
    elif mod == "libspurs_jq":
        jq_fns = exports.get("cellSpursJq") or {}
        jq_nids = {int(str(nid_s), 16) for nid_s in jq_fns.keys()}
        missing = sorted(REQUIRED_LIBSPURS_JQ_NIDS - jq_nids)
        if missing or len(jq_fns) < 20:
            miss_s = ", ".join(f"0x{n:08X}" for n in missing[:8])
            detail = (
                f"missing {len(missing)} required cellSpursJq NID export(s): {miss_s}"
                if missing
                else f"only {len(jq_fns)} cellSpursJq exports found"
            )
            raise RuntimeError(
                f"libspurs_jq.prx failed export verification ({detail}).\n"
                "Make sure you are using official PS3 system firmware (dev_flash/sys/external/libspurs_jq.sprx)."
            )


def compute_prx_bridge_bases(libsre_img_sz: int, jq_img_sz: int) -> tuple[int, int]:
    """Compute non-overlapping 64 KiB-aligned bridge guest addresses past each PRX image."""
    libsre_bridge = max(0x30040000, (0x30000000 + libsre_img_sz + 0xFFFF) & ~0xFFFF)
    jq_bridge = max(0x30220000, (0x30200000 + jq_img_sz + 0xFFFF) & ~0xFFFF)
    if libsre_bridge >= 0x30200000:
        raise RuntimeError(f"libsre_image.bin too large ({libsre_img_sz} bytes; overlaps libspurs_jq base)")
    if jq_bridge >= 0x30400000:
        raise RuntimeError(f"libspurs_jq_image.bin too large ({jq_img_sz} bytes)")
    return libsre_bridge, jq_bridge


def _spu_fnv1a64(buf: bytes) -> int:
    # Matches ps3recomp's spu_workload_fingerprint / build_spu_jobs.py basis
    h = 1469598103934665603
    for b in buf:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def extract_jq_pm_from_image(
    jq_img: bytes,
    table: dict,
    em: Emitter,
    base: int = 0x30200000,
) -> tuple[bytes, bool]:
    """Locate and extract the embedded CellSpursJobQueue SPU policy module (jq_pm)
    from any official PS3 firmware's relocated libspurs_jq_image.bin."""
    jq_meta = (table.get("jobs") or {}).get("jq_pm") or {}
    def_off = int(jq_meta.get("source_offset", 29184))
    def_size = int(jq_meta.get("size", 31488))
    fp_bytes = int(jq_meta.get("fp_bytes", 16384))
    exp_fnv = int(str(jq_meta.get("fnv", "0x176499270D9C012A")), 16)
    exp_sha256 = str(jq_meta.get("sha256") or "").strip().lower()

    def _is_exact_ref(pm: bytes) -> bool:
        if len(pm) < fp_bytes or _spu_fnv1a64(pm[:fp_bytes]) != exp_fnv:
            return False
        if exp_sha256:
            return len(pm) == def_size and hashlib.sha256(pm).hexdigest() == exp_sha256
        return len(pm) == def_size

    prefix_fallback: tuple[int, bytes] | None = None

    # 1. Fast path: exact reference offset, prefix FNV, and full SHA-256 match
    if def_off + def_size <= len(jq_img):
        cand = jq_img[def_off:def_off + def_size]
        if _is_exact_ref(cand):
            return cand, True
        if _spu_fnv1a64(cand[:fp_bytes]) == exp_fnv:
            prefix_fallback = (def_off, cand)

    # 2. Relocated exact reference: same SPU policy module at a different 128-byte aligned offset
    if len(jq_img) >= def_size:
        # Fast prologue pre-check before full FNV scan across all 128-byte boundaries
        for check_prologue in (True, False):
            for off in range(0, len(jq_img) - def_size + 1, 128):
                if check_prologue and jq_img[off:off + 4] != b"\x43\x63\xde\x02":
                    continue
                if _spu_fnv1a64(jq_img[off:off + fp_bytes]) == exp_fnv:
                    cand = jq_img[off:off + def_size]
                    if _is_exact_ref(cand):
                        em.emit("log", line=f"Located jq_pm policy module at relocated offset {off} (0x{off:X}).")
                        return cand, True
                    if prefix_fallback is None:
                        prefix_fallback = (off, cand)

    # 3. Descriptor fallback: parse Sony's CellSpursJobQueue PM struct referencing "_sreJQ\0" & "JobQueue\0"
    def _find_all_offsets(buf: bytes, needle: bytes) -> list[int]:
        offs: list[int] = []
        p = 0
        while True:
            idx = buf.find(needle, p)
            if idx < 0:
                break
            offs.append(idx)
            p = idx + 1
        return offs

    sre_offs = _find_all_offsets(jq_img, b"_sreJQ\x00")
    jq_offs = _find_all_offsets(jq_img, b"JobQueue\x00")
    if sre_offs and jq_offs:
        ea_jq_set = {base + o for o in jq_offs}
        for sre_off in sre_offs:
            ea_sre = base + sre_off
            pat_sre = struct.pack(">I", ea_sre)
            pos = 0
            while True:
                hit = jq_img.find(pat_sre, pos)
                if hit < 0 or hit + 20 > len(jq_img):
                    break
                pos = hit + 1
                if hit % 4 != 0:
                    continue
                w0, _w1, pm_size, pm_ea, w4 = struct.unpack_from(">IIIII", jq_img, hit)
                if w0 != ea_sre or w4 not in ea_jq_set:
                    continue
                if not (0x4000 <= pm_size <= 0x10000):
                    continue
                if pm_ea < base:
                    continue
                pm_off = pm_ea - base
                aligned_size = (pm_size + 127) & ~127
                if pm_off % 128 != 0 or pm_off + pm_size > len(jq_img):
                    continue
                if pm_off + aligned_size <= len(jq_img):
                    pm = jq_img[pm_off:pm_off + aligned_size]
                else:
                    pm = jq_img[pm_off:pm_off + pm_size].ljust(aligned_size, b"\x00")
                if any(pm[:256]):
                    exact = _is_exact_ref(pm)
                    em.emit(
                        "log",
                        line=f"Extracted jq_pm policy module via descriptor at 0x{pm_off:X} ({aligned_size} bytes, "
                             f"fnv=0x{_spu_fnv1a64(pm[:min(len(pm), fp_bytes)]):016X}, exact={exact}).",
                    )
                    return pm, exact

    # 4. Prefix-FNV fallback if descriptor could not be parsed but the 16 KiB prefix matched
    if prefix_fallback is not None:
        off, cand = prefix_fallback
        em.emit("log", line=f"Located modified jq_pm via prefix FNV at 0x{off:X} ({len(cand)} bytes).")
        return cand, False

    raise RuntimeError(
        f"Could not locate CellSpursJobQueue SPU policy module (jq_pm) inside libspurs_jq_image.bin "
        f"({len(jq_img)} bytes).\n"
        "Make sure you are using official PS3 system firmware (dev_flash/sys/external/libspurs_jq.sprx)."
    )


def extract_fmod_msmp3_from_flash(
    pic_bytes: bytes,
    table: dict,
    em: Emitter,
) -> tuple[bytes, dict[str, object], bool] | None:
    """Extract the PS3 firmware MP3 SPU decoder overlay (fmod_msmp3) from
    dev_flash/sys/external/flashMP3.pic (unencrypted ELF32-BE EM_SPU).

    Returns (raw_bytes, jobs_json_meta, is_exact_ref) or None on invalid input
    (caller falls back cleanly to SPU_INTERP_UNLIFTED=1).
    """
    if len(pic_bytes) < 52 or pic_bytes[:4] != b"\x7fELF":
        em.emit("log", line="WARNING: flashMP3.pic is not a valid ELF file; MP3 SPU decode will use interpreter fallback.")
        return None
    ei_class = pic_bytes[4]
    ei_data = pic_bytes[5]
    e_type, e_machine = struct.unpack_from(">HH", pic_bytes, 16)
    if ei_class != 1 or ei_data != 2 or e_machine != 23:  # ELFCLASS32, ELFDATA2MSB, EM_SPU
        em.emit(
            "log",
            line=f"WARNING: flashMP3.pic unexpected ELF header (class={ei_class}, data={ei_data}, machine={e_machine}); skipping.",
        )
        return None
    e_entry, e_phoff, _e_shoff, _e_flags, _e_ehsize, e_phentsize, e_phnum = struct.unpack_from(">IIIIHHH", pic_bytes, 24)
    if e_phnum < 1 or e_phentsize < 32 or e_phoff + e_phnum * e_phentsize > len(pic_bytes):
        em.emit("log", line="WARNING: flashMP3.pic has invalid ELF program headers; skipping.")
        return None

    segs: list[tuple[int, int, int, int, int]] = []
    for i in range(e_phnum):
        p_type, p_off, p_vaddr, _p_paddr, p_filesz, p_memsz, p_flags, _p_align = struct.unpack_from(
            ">IIIIIIII", pic_bytes, e_phoff + i * e_phentsize
        )
        if p_type != 1 or p_memsz == 0:  # PT_LOAD
            continue
        if p_filesz > p_memsz or p_off + p_filesz > len(pic_bytes):
            em.emit("log", line="WARNING: flashMP3.pic has out-of-bounds PT_LOAD segment; skipping.")
            return None
        segs.append((p_off, p_vaddr, p_filesz, p_memsz, p_flags))
    if not segs:
        em.emit("log", line="WARNING: flashMP3.pic contains no PT_LOAD segments; skipping.")
        return None

    fmod_meta = (table.get("jobs") or {}).get("fmod_msmp3") or {}
    base = int(str(fmod_meta.get("base", "0x19AF0")), 0)
    ref_entry = int(str(fmod_meta.get("entry", "0x20F10")), 0)
    ref_code_end = str(fmod_meta.get("code_end", "0x248B0"))
    ref_size = int(fmod_meta.get("size", 66432))
    ref_fnv = int(str(fmod_meta.get("fnv", "0x3AAF264145BDE663")), 16)
    ref_sha = str(fmod_meta.get("sha256") or "").strip().lower()

    # 1. Exact reference path (official PS3 4.8x - 4.92+ flashMP3.pic)
    ph0_off = segs[0][0]
    if ph0_off + ref_size <= len(pic_bytes):
        cand = pic_bytes[ph0_off : ph0_off + ref_size]
        if _spu_fnv1a64(cand) == ref_fnv and (not ref_sha or hashlib.sha256(cand).hexdigest() == ref_sha):
            meta_out: dict[str, object] = {
                "base": f"0x{base:X}",
                "entry": f"0x{ref_entry:X}",
                "code_end": ref_code_end,
                "overlay_sig": True,
            }
            return cand, meta_out, True

    # 2. General ELF PT_LOAD fallback for modified firmware revisions
    min_vaddr = min(s[1] for s in segs)
    max_end = max(s[1] + s[3] for s in segs)
    raw_span = max_end - min_vaddr
    if raw_span < 0x1000 or raw_span > 0x30000:
        em.emit("log", line=f"WARNING: flashMP3.pic PT_LOAD span 0x{raw_span:X} out of expected range; skipping.")
        return None
    span = (raw_span + 127) & ~127
    if base + span > 0x40000:
        em.emit("log", line=f"WARNING: flashMP3.pic image (0x{span:X} bytes) exceeds 256 KiB SPU LS at 0x{base:X}; skipping.")
        return None
    entry_in_exec = any(
        (p_flags & 1) != 0 and p_vaddr <= e_entry and e_entry + 4 <= p_vaddr + p_filesz
        for _p_off, p_vaddr, p_filesz, _p_memsz, p_flags in segs
    )
    if not entry_in_exec or ((e_entry - min_vaddr) & 3) != 0:
        em.emit("log", line=f"WARNING: flashMP3.pic entry 0x{e_entry:X} is not in file-backed executable PT_LOAD; skipping.")
        return None

    buf = bytearray(span)
    for p_off, p_vaddr, p_filesz, _p_memsz, _p_flags in segs:
        rel = p_vaddr - min_vaddr
        buf[rel : rel + p_filesz] = pic_bytes[p_off : p_off + p_filesz]
    if not any(buf[:16]):
        em.emit("log", line="WARNING: flashMP3.pic produced empty overlay signature; skipping.")
        return None

    entry_lsa = base + (e_entry - min_vaddr)
    meta_out = {
        "base": f"0x{base:X}",
        "entry": f"0x{entry_lsa:X}",
        "overlay_sig": True,
    }
    return bytes(buf), meta_out, False


def is_sce_encrypted(path: Path) -> bool:
    try:
        with path.open("rb") as f:
            return f.read(4) == b"SCE\x00"
    except OSError:
        return False


def parse_env_file(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    if not path.is_file():
        return out
    try:
        for raw in path.read_text(encoding="utf-8", errors="replace").splitlines():
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            if line.startswith("export "):
                line = line[7:].strip()
            k, v = line.split("=", 1)
            k = k.strip()
            v = v.strip()
            if v:
                try:
                    parts = shlex.split(v, posix=True)
                    v = " ".join(parts) if len(parts) > 1 else (parts[0] if parts else "")
                except ValueError:
                    if len(v) >= 2 and v[0] == v[-1] and v[0] in ("'", '"'):
                        v = v[1:-1]
            if k:
                out[k] = v
    except OSError:
        pass
    return out


def write_env_file(path: Path, kv: dict[str, str]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# Generated by OveredV Setup Wizard (personal local paths; never commit)"]
    for k, v in kv.items():
        if v:
            # Safe POSIX single-quoted assignment
            sq = "'" + v.replace("'", "'\"'\"'") + "'"
            lines.append(f"export {k}={sq}")
    tmp = path.with_name(f"{path.name}.tmp.{os.getpid()}")
    tmp.write_text("\n".join(lines) + "\n", encoding="utf-8")
    _retry_replace(tmp, path)


class DataDirLock:
    """Cross-process exclusive lock preventing concurrent builders from corrupting data_dir."""

    def __init__(self, data_dir: Path) -> None:
        self.lock_path = data_dir / ".overedv_build.lock"
        self._fp = None

    def __enter__(self) -> "DataDirLock":
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        fp = open(self.lock_path, "a+b")
        try:
            if os.name == "nt":
                import msvcrt
                fp.seek(0)
                msvcrt.locking(fp.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(fp.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            fp.close()
            raise RuntimeError(
                f"Another OveredV setup/build process is already running in {self.lock_path.parent}"
            )
        self._fp = fp
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        if self._fp is not None:
            try:
                if os.name == "nt":
                    import msvcrt
                    self._fp.seek(0)
                    msvcrt.locking(self._fp.fileno(), msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self._fp.fileno(), fcntl.LOCK_UN)
            except OSError:
                pass
            finally:
                self._fp.close()
                self._fp = None


def compute_toolkit_fingerprint(
    src_root: Path,
    ps3recomp_dir: Path,
    clang_bin: str | None = None,
    mode: str = "compile",
    title: str = "acv",
) -> str:
    """Fast deterministic fingerprint over headers+compiler (compile) or lifter scripts (lift)."""
    spec = get_title_spec(title)
    h = hashlib.sha256()
    h.update(f"title={spec['key']}\0mode={mode}\0abi={OVEREDV_SPLIT_ABI}\0mf={OVEREDV_MANIFEST_VERSION}\0".encode())
    if clang_bin:
        try:
            ver = subprocess.check_output(
                [clang_bin, "--version"],
                stdin=subprocess.DEVNULL,
                stderr=subprocess.STDOUT,
                text=True,
                timeout=10,
                env=compiler_subprocess_env(clang_bin),
                creationflags=_WIN_NO_WINDOW,
            )
            h.update(f"clang={ver.splitlines()[0] if ver else clang_bin}\0".encode())
        except Exception:
            h.update(f"clang={clang_bin}\0".encode())
    watch_paths: list[Path] = []
    if mode in ("lift", "lift_ppu", "lift_spu"):
        if mode == "lift":
            for rel in (
                "scripts/overedv_builder.py",
                "scripts/build_spu_jobs.py",
                "scripts/gen_prx_glue.py",
                spec["spu_table_rel"],
            ):
                p = src_root / rel
                if p.is_file():
                    watch_paths.append(p)
        elif mode == "lift_spu":
            for rel in ("scripts/overedv_builder.py", "scripts/build_spu_jobs.py", spec["spu_table_rel"]):
                p = src_root / rel
                if p.is_file():
                    watch_paths.append(p)
        tools_dir = ps3recomp_dir / "tools"
        if tools_dir.is_dir():
            for p in sorted(tools_dir.rglob("*.py")):
                if "__pycache__" in p.parts or "tests" in p.parts:
                    continue
                if mode == "lift_spu" and not (
                    p.name.startswith("spu_")
                    or p.name in ("extract_spu_images.py", "build_spu_workloads.py", "wrap_spu_elf.py")
                ):
                    continue
                watch_paths.append(p)
    else:
        for rel in ("port/acv_game_calls.h", "port/titles/acvd/acvd_game_calls.h"):
            p = src_root / rel
            if p.is_file():
                watch_paths.append(p)
        for base_dir in (ps3recomp_dir / "include", ps3recomp_dir / "runtime"):
            if base_dir.is_dir():
                for p in sorted(base_dir.rglob("*.h")):
                    if "tests" in p.parts:
                        continue
                    watch_paths.append(p)
        k32 = ps3recomp_dir / "runtime" / "ppu" / "game_libc_kernel32.def"
        if k32.is_file():
            watch_paths.append(k32)
    for p in watch_paths:
        try:
            data = p.read_bytes()
            h.update(f"{p.name}:{len(data)}:".encode())
            h.update(hashlib.sha256(data).digest())
            h.update(b"\0")
        except OSError:
            pass
    return h.hexdigest()[:24]


def host_has_fma() -> bool:
    if platform.machine().lower() not in ("x86_64", "amd64"):
        return False
    if os.name == "nt":
        try:
            import ctypes
            # PF_AVX2_INSTRUCTIONS_AVAILABLE (40, Win10 2004+ / Win11); every AVX2 x86-64 CPU has FMA3.
            return bool(ctypes.windll.kernel32.IsProcessorFeaturePresent(40))
        except Exception:
            return False
    cpuinfo = Path("/proc/cpuinfo")
    if cpuinfo.is_file():
        try:
            text = cpuinfo.read_text(encoding="utf-8", errors="ignore")[:8192]
            return bool(re.search(r"[ \t]fma([ \t\r\n]|$)", text))
        except OSError:
            pass
    return False


def host_has_x86_64_v3() -> bool:
    """Return True if the build host supports x86-64-v3 (AVX2+FMA+BMI1+BMI2+MOVBE+F16C+POPCNT).

    Because the game module is compiled locally on the user's machine, targeting
    x86-64-v3 lets Clang emit single-uop `movbe` for big-endian PowerPC guest
    loads/stores, BMI1/2 shifts/rotates for PPC `rlwinm`/`rldicl`, and 3-operand
    VEX/FMA instructions for VMX128/SPU math. Set OVEREDV_ARCH=sse4.1 to force
    the portable SSE4.1 baseline.
    """
    override = os.environ.get("OVEREDV_ARCH", "").strip().lower()
    if override in ("sse4.1", "v2", "baseline"):
        return False
    if override in ("v3", "x86-64-v3"):
        return True
    if platform.machine().lower() not in ("x86_64", "amd64"):
        return False
    if os.name == "nt":
        try:
            import ctypes
            # PF_AVX2_INSTRUCTIONS_AVAILABLE (40): every x86-64 AVX2 CPU (Haswell+/Zen+) is full x86-64-v3.
            return bool(ctypes.windll.kernel32.IsProcessorFeaturePresent(40))
        except Exception:
            return False
    cpuinfo = Path("/proc/cpuinfo")
    if cpuinfo.is_file():
        try:
            text = cpuinfo.read_text(encoding="utf-8", errors="ignore")[:8192]
            req = ("avx2", "fma", "bmi1", "bmi2", "movbe", "f16c", "popcnt")
            return all(re.search(rf"[ \t]{f}([ \t\r\n]|$)", text) for f in req)
        except OSError:
            pass
    return False


def available_memory_mb() -> int:
    if os.name == "nt":
        try:
            import ctypes

            class _MemoryStatusEx(ctypes.Structure):
                _fields_ = [
                    ("dwLength", ctypes.c_uint32),
                    ("dwMemoryLoad", ctypes.c_uint32),
                    ("ullTotalPhys", ctypes.c_uint64),
                    ("ullAvailPhys", ctypes.c_uint64),
                    ("ullTotalPageFile", ctypes.c_uint64),
                    ("ullAvailPageFile", ctypes.c_uint64),
                    ("ullTotalVirtual", ctypes.c_uint64),
                    ("ullAvailVirtual", ctypes.c_uint64),
                    ("ullAvailExtendedVirtual", ctypes.c_uint64),
                ]

            st = _MemoryStatusEx()
            st.dwLength = ctypes.sizeof(_MemoryStatusEx)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(st)):
                avail = st.ullAvailPhys
                if st.ullAvailPageFile > 0:
                    avail = min(avail, st.ullAvailPageFile)
                return max(512, int(avail // (1024 * 1024)))
        except Exception:
            pass
    meminfo = Path("/proc/meminfo")
    if meminfo.is_file():
        try:
            for line in meminfo.read_text(encoding="utf-8", errors="ignore").splitlines():
                if line.startswith("MemAvailable:"):
                    parts = line.split()
                    if len(parts) >= 2:
                        return max(512, int(parts[1]) // 1024)
        except OSError:
            pass
    return 8192


def recommended_jobs(requested: int | None = None) -> int:
    cpus = os.cpu_count() or 4
    # Large lifted PPU TUs peak at ~1.6-1.8 GB RSS each under clang -O1 or -O2; keep >=3 GB
    # headroom for OS/GPU VRAM (especially Steam Deck's 16 GB unified memory).
    mem_cap = max(1, (available_memory_mb() - 3072) // 2000)
    auto = max(1, min(cpus, mem_cap))
    if requested and requested > 0:
        return max(1, min(requested, cpus))
    return auto


def find_rpcs3_dirs(extra_dirs: list[Path]) -> list[Path]:
    cands: list[Path] = []
    home = Path.home()
    env_r = os.environ.get("RPCS3_DIR", "").strip()
    if env_r:
        cands.append(Path(env_r))
    env_df = os.environ.get("PS3_DEV_FLASH", "").strip()
    if env_df:
        df_p = Path(env_df)
        if df_p.name.lower() == "dev_flash" and df_p.parent.is_dir():
            cands.append(df_p.parent)
        elif (df_p / "dev_flash").is_dir():
            cands.append(df_p)
    for d in extra_dirs:
        for env_rel in (
            Path("gamedata") / "acv_paths.env",
            Path("gamedata") / "acvd_paths.env",
            Path("acvd") / "gamedata" / "acvd_paths.env",
        ):
            env_map = parse_env_file(d / env_rel)
            if env_map.get("RPCS3_DIR"):
                cands.append(Path(env_map["RPCS3_DIR"]))
            if env_map.get("PS3_DEV_FLASH"):
                df_p = Path(env_map["PS3_DEV_FLASH"])
                if df_p.name.lower() == "dev_flash" and df_p.parent.is_dir():
                    cands.append(df_p.parent)
                elif (df_p / "dev_flash").is_dir():
                    cands.append(df_p)
            if env_map.get("PS3_VFS_ROOT"):
                vf_p = Path(env_map["PS3_VFS_ROOT"])
                if vf_p.parent.name.lower() == "games":
                    rp_parent = vf_p.parent.parent
                    if (rp_parent / "dev_hdd0").is_dir() or (rp_parent / "dev_flash").is_dir():
                        cands.append(rp_parent)
        # Portable AppImage .home layouts nearby
        for pat in ("rpcs3*.AppImage.home/.config/rpcs3", "../rpcs3*.AppImage.home/.config/rpcs3"):
            for m in d.glob(pat):
                cands.append(m)
    if os.name == "nt":
        for envk in ("APPDATA", "LOCALAPPDATA"):
            base = os.environ.get(envk, "")
            if base:
                cands.append(Path(base) / "rpcs3")
        for base in (Path(r"C:\RPCS3"), Path(r"C:\Games\RPCS3"), home / "Desktop", home / "Downloads", home / "Games"):
            if not base.is_dir():
                continue
            if (base / "rpcs3.exe").is_file() or (base / "dev_flash").is_dir():
                cands.append(base)
            else:
                try:
                    for sub in base.iterdir():
                        if sub.is_dir() and "rpcs3" in sub.name.lower():
                            cands.append(sub)
                except OSError:
                    pass
    else:
        xdg_cfg = os.environ.get("XDG_CONFIG_HOME", "").strip()
        if xdg_cfg:
            cands.append(Path(xdg_cfg) / "rpcs3")
        cands.extend([
            home / ".config" / "rpcs3",
            home / ".var" / "app" / "net.rpcs3.RPCS3" / "config" / "rpcs3",
            home / "Emulation" / "storage" / "rpcs3",
        ])
        for pat in (
            "Applications/rpcs3*.AppImage.home/.config/rpcs3",
            "AppImages/rpcs3*.AppImage.home/.config/rpcs3",
            "Emulation/tools/rpcs3*.AppImage.home/.config/rpcs3",
        ):
            for m in home.glob(pat):
                cands.append(m)
        for root_m in (Path("/run/media"), Path("/media")):
            if root_m.is_dir():
                for pat in ("*/Emulation/storage/rpcs3", "*/*/Emulation/storage/rpcs3"):
                    try:
                        for m in root_m.glob(pat):
                            cands.append(m)
                    except OSError:
                        pass
    seen: set[str] = set()
    out: list[Path] = []
    for p in cands:
        try:
            rp = str(p.resolve())
        except OSError:
            continue
        if rp not in seen and p.is_dir():
            seen.add(rp)
            out.append(p)
    return out


def find_rpcs3_binary(rpcs3_dirs: list[Path], explicit: str | None = None) -> str | None:
    if explicit:
        p = Path(explicit)
        if p.is_file():
            return str(p)
        if shutil.which(explicit):
            return shutil.which(explicit)
    # Check beside portable .AppImage.home folders and Steam Deck / EmuDeck Applications dir
    home = Path.home()
    extra_parents: list[Path] = []
    is_win = _is_windows()
    for rd in rpcs3_dirs:
        extra_parents.extend([rd, rd.parent, rd.parent.parent, rd.parent.parent.parent])
    if not is_win:
        extra_parents.extend([home / "Applications", home / "AppImages", home / "Emulation" / "tools"])
    for parent in extra_parents:
        if not parent.is_dir():
            continue
        try:
            entries = list(parent.iterdir())
        except OSError:
            continue
        matched: list[Path] = []
        for name in entries:
            lname = name.name.lower()
            if name.is_file() and (
                (is_win and lname == "rpcs3.exe")
                or (not is_win and lname.startswith("rpcs3") and lname.endswith(".appimage") and os.access(name, os.X_OK))
            ):
                matched.append(name)
        if matched:
            matched.sort(key=lambda p: p.stat().st_mtime if p.is_file() else 0.0, reverse=True)
            return str(matched[0])
    for exe in ("rpcs3.exe",) if is_win else ("rpcs3",):
        hit = shutil.which(exe)
        if hit:
            return hit
    if not is_win and shutil.which("flatpak"):
        r = subprocess.run(
            ["flatpak", "info", "net.rpcs3.RPCS3"],
            env=clean_host_env(strip_appimage=True),
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        if r.returncode == 0:
            return "flatpak:net.rpcs3.RPCS3"
    return None


def _probe_compiler_tool(path: Path, *, is_clang: bool = False) -> bool:
    if not path.is_file():
        return False
    if os.name != "nt" and not os.access(path, os.X_OK):
        return False
    try:
        env = compiler_subprocess_env(str(path), str(path))
        r = subprocess.run(
            [str(path), "--version"],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
            timeout=10,
            creationflags=_WIN_NO_WINDOW,
        )
        if r.returncode != 0:
            return False
        if is_clang and os.name != "nt":
            # Reject NixOS cc-wrapper / wrappers that inject host glibc headers under -nostdlibinc.
            if "/nix/store/" in str(path.resolve()) and "wrapper" in str(path.resolve()).lower():
                return False
    except (OSError, subprocess.SubprocessError):
        return False
    return True


def find_compiler(data_dir: Path, explicit_clang: str | None = None) -> dict[str, str | None]:
    is_win = os.name == "nt"
    clang_names = ("clang-cl.exe", "clang.exe") if is_win else ("clang",)
    lld_names = ("lld-link.exe",) if is_win else ("ld.lld",)
    search_dirs: list[Path] = []
    if explicit_clang:
        ep = Path(explicit_clang)
        search_dirs.append(ep.parent if ep.is_file() else ep)
    search_dirs.append(data_dir / "tools" / "llvm" / "bin")
    if is_win:
        search_dirs.append(Path(r"C:\Program Files\LLVM\bin"))
    clang_bin = None
    lld_bin = None
    for d in search_dirs:
        if not d.is_dir():
            continue
        if not clang_bin:
            for n in clang_names:
                cand = d / n
                if _probe_compiler_tool(cand, is_clang=True):
                    clang_bin = str(cand)
                    break
        if not lld_bin:
            for n in lld_names:
                cand = d / n
                if _probe_compiler_tool(cand):
                    lld_bin = str(cand)
                    break
    if not clang_bin:
        for n in clang_names:
            hit = shutil.which(n)
            if hit and _probe_compiler_tool(Path(hit), is_clang=True):
                clang_bin = hit
                break
    if not lld_bin:
        for n in lld_names:
            hit = shutil.which(n)
            if hit and _probe_compiler_tool(Path(hit)):
                lld_bin = hit
                break
    return {"clang": clang_bin, "lld": lld_bin}


def read_pkg_content_id(pkg_path: Path) -> str:
    """Read the unencrypted 48-byte ASCII Content-ID at header offset 0x30..0x60 of a PS3 .pkg."""
    try:
        with pkg_path.open("rb") as f:
            hdr = f.read(0x60)
        if len(hdr) < 0x60 or hdr[:4] != b"\x7fPKG":
            return ""
        raw_cid = hdr[0x30:0x60].split(b"\x00", 1)[0]
        if not raw_cid or any(b < 0x20 or b > 0x7E for b in raw_cid):
            return ""
        return raw_cid.decode("ascii").strip()
    except OSError:
        return ""


def parse_pkg_content_id_info(content_id: str, filename: str = "") -> dict[str, str]:
    """Extract PS3 SKU serial and patch version (if encoded) from a PSN Content-ID / PKG filename."""
    probe = f"{content_id} {filename}".strip()
    serial = extract_ps3_serial(content_id) or extract_ps3_serial(filename)
    ver = ""
    for pat in (
        r"-A(\d{2})(\d{2})-V\d{4}",
        r"PATCH0*(\d{2})(\d{2})(?:\b|[^0-9])",
    ):
        m = re.search(pat, probe, re.IGNORECASE)
        if m:
            ver = f"{int(m.group(1)):02d}.{int(m.group(2)):02d}"
            break
    return {"content_id": content_id, "serial": serial, "version": ver}


def inspect_pkg_header_for_title(pkg_path: Path, title: str = "acv") -> dict[str, object]:
    """Validate a local PS3 update .pkg against the target title SKU before extraction."""
    spec = get_title_spec(title)
    exp_tid = spec["title_id"]
    upd_ver = spec["update_ver"]
    if not is_ps3_pkg_file(pkg_path):
        return {
            "ok": False,
            "content_id": "",
            "serial": "",
            "version": "",
            "message": f"Selected file is not a valid PS3 .pkg: {pkg_path.name}",
        }
    cid = read_pkg_content_id(pkg_path)
    info = parse_pkg_content_id_info(cid, pkg_path.name if cid else "")
    det_tid = info["serial"]
    det_ver = info["version"]
    if det_tid and det_tid != exp_tid:
        sku = SKU_CATALOG.get(det_tid)
        if sku is not None:
            reg = str(sku["region_label"])
            ver_s = f" v{det_ver}" if det_ver else ""
            if sku["title_key"] != spec["key"]:
                msg = (
                    f"Cross-title update PKG detected ({sku['display_name']} [{det_tid}, {reg}]{ver_s}) - "
                    f"select US {spec['display_name']} ({exp_tid}) Update v{upd_ver}, or clear the override to auto-download v{upd_ver}"
                )
            else:
                msg = (
                    f"Regional update PKG detected ({det_tid} [{reg}]{ver_s}; tracked in Milestone 8 {sku['roadmap_issue']}) - "
                    f"OveredV currently requires US {exp_tid} Update v{upd_ver}"
                )
        else:
            msg = f"Mismatched PS3 PKG [{det_tid}] - OveredV requires US {exp_tid} Update v{upd_ver}"
        return {"ok": False, "content_id": cid, "serial": det_tid, "version": det_ver, "message": msg}
    if det_ver and det_ver != upd_ver:
        return {
            "ok": False,
            "content_id": cid,
            "serial": det_tid or exp_tid,
            "version": det_ver,
            "message": (
                f"Wrong update PKG version ({det_tid or exp_tid} v{det_ver}; requires official cumulative Update v{upd_ver}) - "
                f"clear the Update override to auto-download v{upd_ver} or select the v{upd_ver} .pkg"
            ),
        }
    return {
        "ok": True,
        "content_id": cid,
        "serial": det_tid or exp_tid,
        "version": det_ver or upd_ver,
        "message": f"Local PS3 PKG selected ({pkg_path.name}; will extract & verify v{upd_ver})",
    }


def fingerprint_disc_sfo(
    meta: dict[str, str],
    title: str = "acv",
    *,
    is_patch_layout: bool = False,
) -> dict[str, object]:
    """Classify a parsed PS3 PARAM.SFO dictionary against OveredV's multi-SKU catalog (#63)."""
    spec = get_title_spec(title)
    exp_tid = spec["title_id"]
    upd_ver = spec["update_ver"]
    raw_tid = meta.get("TITLE_ID", "").strip()
    tid = extract_ps3_serial(raw_tid) or raw_tid
    title_name = meta.get("TITLE", "").strip() or "PS3 Title"
    app_ver = meta.get("APP_VER", "").strip()
    sfo_ver = meta.get("VERSION", "").strip()
    disp_ver = app_ver or sfo_ver
    category = meta.get("CATEGORY", "").strip().upper()
    sku = SKU_CATALOG.get(tid)

    if category == "GD" or is_patch_layout:
        ver_tag = f" v{disp_ver}" if disp_ver else ""
        return {
            "ok": False,
            "title_id": tid,
            "title": title_name,
            "region": str(sku["region_label"]) if sku else "",
            "app_ver": disp_ver,
            "category": category or "GD",
            "supported_sku": False,
            "message": (
                f"Found {tid or title_name}{ver_tag} Title Update / Game Data folder (CATEGORY=GD), not a base game disc - "
                f"select your US {exp_tid} base disc folder (PS3_GAME/) or decrypted .iso on Card 1"
            ),
        }

    if tid != exp_tid:
        ver_tag = f", disc v{disp_ver}" if disp_ver else ""
        if sku is not None:
            reg = str(sku["region_label"])
            media = str(sku["media_kind"])
            if sku["title_key"] != spec["key"]:
                msg = (
                    f"Found {sku['display_name']} [{tid} ({reg}){ver_tag}] - "
                    f"switch to {sku['display_name']} in Overed Hub, or select US {spec['display_name']} ({exp_tid} v{upd_ver})"
                )
            else:
                msg = (
                    f"Found {title_name} [{tid} ({reg} {media}){ver_tag}] - "
                    f"regional SKU support is tracked in Milestone 8 ({sku['roadmap_issue']}); "
                    f"OveredV currently requires US {exp_tid} v{upd_ver} only"
                )
            return {
                "ok": False,
                "title_id": tid,
                "title": title_name,
                "region": reg,
                "app_ver": disp_ver,
                "category": category,
                "supported_sku": bool(sku["supported"]),
                "message": msg,
            }
        region_hint = spec["region_hints"].get(tid, "")
        return {
            "ok": False,
            "title_id": tid,
            "title": title_name,
            "region": "",
            "app_ver": disp_ver,
            "category": category,
            "supported_sku": False,
            "message": f"Found {title_name} [{tid}{region_hint}{ver_tag}] - OveredV requires US {exp_tid} v{upd_ver} only",
        }

    ver_suffix = f", US v{disp_ver}" if disp_ver else ""
    return {
        "ok": True,
        "title_id": tid,
        "title": title_name,
        "region": str(sku["region_label"]) if sku else "US",
        "app_ver": disp_ver,
        "category": category or "DG",
        "supported_sku": True,
        "message": f"{title_name} ({tid}{ver_suffix})",
    }


def fingerprint_disc_dir(cand: Path, title: str = "acv") -> dict[str, object]:
    """Inspect a candidate PS3_VFS_ROOT (or PS3_GAME / mistakenly selected patch folder)."""
    spec = get_title_spec(title)
    exp_tid = spec["title_id"]
    if (cand / "PARAM.SFO").is_file() and cand.name == "PS3_GAME":
        cand = cand.parent
    sfo = cand / "PS3_GAME" / "PARAM.SFO"
    if not sfo.is_file():
        # Check if the user accidentally pointed Disc Folder at a dev_hdd0/game/<TITLE_ID> update folder!
        alt_sfo = cand / "PARAM.SFO"
        if alt_sfo.is_file() and ((cand / "USRDIR" / "bind" / "patch.bnd").is_file() or (cand / "USRDIR").is_dir()):
            try:
                meta = parse_param_sfo(alt_sfo)
                cat = meta.get("CATEGORY", "").strip().upper()
                is_patch = (cat == "GD") or (cand / "USRDIR" / "bind" / "patch.bnd").is_file()
                if is_patch or cat == "HG":
                    return fingerprint_disc_sfo(meta, title=title, is_patch_layout=is_patch)
            except Exception:
                pass
        return {
            "ok": False,
            "title_id": "",
            "title": "",
            "region": "",
            "app_ver": "",
            "category": "",
            "supported_sku": False,
            "message": f"No PS3_GAME/PARAM.SFO found in folder (select your {exp_tid} disc dump folder containing PS3_GAME/)",
        }
    try:
        meta = parse_param_sfo(sfo)
    except Exception as e:
        return {
            "ok": False,
            "title_id": "",
            "title": "",
            "region": "",
            "app_ver": "",
            "category": "",
            "supported_sku": False,
            "message": f"Unreadable PARAM.SFO: {e}",
        }
    return fingerprint_disc_sfo(meta, title=title)


def validate_disc_dir(cand: Path, title: str = "acv") -> tuple[bool, str, str]:
    """Return (ok, title_id, message) for a candidate PS3_VFS_ROOT (or PS3_GAME dir)."""
    fp = fingerprint_disc_dir(cand, title=title)
    return bool(fp["ok"]), str(fp["title_id"]), str(fp["message"])


def diagnose_eboot_override_mismatch(ep: Path, title: str = "acv") -> dict[str, str]:
    """Inspect sibling/ancestor PARAM.SFO around a mismatched user-selected --eboot path
    to distinguish unpatched v01.00 disc dumps, outdated patches, regional/cross-title EBOOTs,
    and modded non-retail EBOOTs (#63)."""
    spec = get_title_spec(title)
    exp_tid = spec["title_id"]
    upd_ver = spec["update_ver"]

    sfo_cands: list[Path] = []
    base_dir = ep if ep.is_dir() else ep.parent
    for anc in (base_dir, base_dir.parent, base_dir.parent.parent):
        sfo_cands.append(anc / "PARAM.SFO")
        sfo_cands.append(anc / "PS3_GAME" / "PARAM.SFO")
    for sub_sku in SKU_CATALOG:
        if ep.is_dir():
            sfo_cands.append(ep / "game" / sub_sku / "PARAM.SFO")
            sfo_cands.append(ep / "dev_hdd0" / "game" / sub_sku / "PARAM.SFO")

    meta: dict[str, str] = {}
    sfo_found: Path | None = None
    for sc in sfo_cands:
        if sc.is_file():
            try:
                meta = parse_param_sfo(sc)
                sfo_found = sc
                break
            except Exception:
                continue

    det_tid = extract_ps3_serial(meta.get("TITLE_ID", "")) or extract_ps3_serial(str(ep))
    det_ver = (meta.get("APP_VER", "") or meta.get("VERSION", "")).strip()
    det_cat = meta.get("CATEGORY", "").strip().upper()
    in_ps3_game = any(p.upper() == "PS3_GAME" for p in (sfo_found.parts if sfo_found else ep.parts))
    has_patch_bnd = False
    if sfo_found is not None:
        has_patch_bnd = (sfo_found.parent / "USRDIR" / "bind" / "patch.bnd").is_file()

    if det_tid and det_tid != exp_tid:
        sku = SKU_CATALOG.get(det_tid)
        if sku is not None:
            reg = str(sku["region_label"])
            ver_s = f" v{det_ver}" if det_ver else ""
            if sku["title_key"] != spec["key"]:
                msg = (
                    f"Cross-title EBOOT detected ({sku['display_name']} [{det_tid}, {reg}]{ver_s}) - "
                    f"clear the Update override to auto-download US {exp_tid} Update v{upd_ver}, "
                    f"or switch to {sku['display_name']} in Overed Hub"
                )
            else:
                msg = (
                    f"Regional EBOOT detected ({det_tid} [{reg}]{ver_s}; tracked in Milestone 8 {sku['roadmap_issue']}) - "
                    f"OveredV currently requires US {exp_tid} Update v{upd_ver}"
                )
        else:
            msg = f"Mismatched EBOOT SKU [{det_tid}] - OveredV requires US {exp_tid} Update v{upd_ver}"
        return {"serial": det_tid, "version": det_ver, "message": msg}

    if det_cat == "DG" or in_ps3_game or (det_ver in ("01.00", "1.00") and not has_patch_bnd):
        ver_lbl = det_ver or "01.00"
        return {
            "serial": det_tid or exp_tid,
            "version": ver_lbl,
            "message": (
                f"Unpatched retail disc EBOOT detected ({det_tid or exp_tid} v{ver_lbl}) - "
                f"OveredV requires official Update v{upd_ver}; clear the Update override to auto-download v{upd_ver} automatically"
            ),
        }

    if det_ver and det_ver != upd_ver:
        return {
            "serial": det_tid or exp_tid,
            "version": det_ver,
            "message": (
                f"Outdated update EBOOT detected ({det_tid or exp_tid} v{det_ver}; requires official Update v{upd_ver}) - "
                f"clear the Update override to auto-download v{upd_ver} or install Update v{upd_ver}"
            ),
        }

    if det_ver == upd_ver and (det_tid == exp_tid or not det_tid):
        return {
            "serial": exp_tid,
            "version": upd_ver,
            "message": (
                f"Modified or non-retail {exp_tid} v{upd_ver} EBOOT detected (SHA-256 mismatch) - "
                f"OveredV lifts clean official Update v{upd_ver}; clear the Update override to auto-download clean v{upd_ver}"
            ),
        }

    return {
        "serial": det_tid,
        "version": det_ver,
        "message": (
            f"Wrong EBOOT version or SHA-256 (needs US {exp_tid} official Update v{upd_ver} - "
            f"clear the Update override to auto-download v{upd_ver} automatically)"
        ),
    }


def scan_environment(
    data_dir: Path,
    src_root: Path,
    *,
    vfs_root: str | None = None,
    eboot_path: str | None = None,
    firmware_dir: str | None = None,
    rpcs3_bin: str | None = None,
    clang_path: str | None = None,
    title: str = "acv",
) -> dict:
    """Auto-discover game disc, update EBOOT, PS3 firmware, RPCS3, DLC, save, and compiler."""
    spec = get_title_spec(title)
    title_key = spec["key"]
    title_dir = title_work_root(data_dir, title_key)
    exp_tid = spec["title_id"]
    upd_ver = spec["update_ver"]
    upd_sz_lbl = spec["update_size_label"]
    dlc_rap_name = spec["dlc_rap_name"]
    dlc_game_dir_name = spec["dlc_game_dir"]
    save_dir_name = spec["save_dir_name"]
    paths_env_name = spec["paths_env_name"]
    pkg_size = int(spec["update_pkg_size"])
    pkg_sha256 = spec["update_pkg_sha256"].lower()

    table = load_spu_table(src_root, title=title_key)
    exp_inputs = table["inputs"]

    search_roots: list[Path] = []
    for r in (title_dir, data_dir, src_root):
        if r not in search_roots:
            search_roots.append(r)

    env_map: dict[str, str] = {}
    for base in search_roots:
        for k, v in parse_env_file(base / "gamedata" / paths_env_name).items():
            env_map.setdefault(k, v)
    # Also borrow RPCS3_DIR / PS3_DEV_FLASH from the shared ACV env file if present.
    if paths_env_name != "acv_paths.env":
        for base in (data_dir, src_root):
            acv_env = parse_env_file(base / "gamedata" / "acv_paths.env")
            for shared_k in ("RPCS3_DIR", "PS3_DEV_FLASH"):
                if acv_env.get(shared_k):
                    env_map.setdefault(shared_k, acv_env[shared_k])

    rpcs3_dirs = find_rpcs3_dirs(search_roots)
    # Feed user-browsed --rpcs3 / --firmware parents into rpcs3_dirs so portable Windows
    # RPCS3 folders and Linux .AppImage.home layouts auto-detect dev_flash/, game updates,
    # saves, and the RPCS3 executable right beside them.
    extra_user_rd: list[Path] = []
    if rpcs3_bin and not rpcs3_bin.startswith("flatpak:"):
        rp_p = Path(rpcs3_bin)
        if rp_p.is_file():
            app_home = Path(str(rp_p) + ".home")
            for cand in (app_home / ".config" / "rpcs3", app_home, rp_p.parent):
                if cand.is_dir():
                    extra_user_rd.append(cand)
            if rp_p.parent.is_dir():
                for m in rp_p.parent.glob("rpcs3*.AppImage.home/.config/rpcs3"):
                    if m.is_dir():
                        extra_user_rd.append(m)
        elif rp_p.is_dir():
            for cand in (rp_p / ".config" / "rpcs3", rp_p):
                if cand.is_dir():
                    extra_user_rd.append(cand)
    if firmware_dir:
        fw_p = Path(firmware_dir)
        for anc in (fw_p, fw_p.parent, fw_p.parent.parent):
            if anc.is_dir():
                extra_user_rd.append(anc)
    for anc in extra_user_rd:
        try:
            anc_r = anc.resolve()
        except OSError:
            continue
        if all(d.resolve() != anc_r for d in rpcs3_dirs):
            rpcs3_dirs.insert(0, anc)
    rpcs3_exe = find_rpcs3_binary(rpcs3_dirs, explicit=rpcs3_bin)

    # 1. Base disc folder (PS3_GAME/) OR decrypted PS3 ISO (.iso / .dec.iso)
    ps3_iso_mod = _load_ps3_iso_module(src_root)
    disc_candidates: list[Path] = []
    iso_candidates: list[Path] = []
    if vfs_root:
        vp = Path(vfs_root)
        if vp.is_file() and vp.name.lower().endswith(".iso"):
            iso_candidates.append(vp)
        else:
            disc_candidates.append(vp)
    else:
        if os.environ.get("PS3_VFS_ROOT"):
            disc_candidates.append(Path(os.environ["PS3_VFS_ROOT"]))
        if env_map.get("PS3_VFS_ROOT"):
            disc_candidates.append(Path(env_map["PS3_VFS_ROOT"]))
        for base in search_roots:
            disc_candidates.extend([base / "gamedata", base / "game", base])
        for rd in rpcs3_dirs:
            for dname in spec["disc_search_names"]:
                disc_candidates.append(rd / "games" / dname)
            disc_candidates.append(rd / "dev_hdd0" / "disc" / exp_tid)
            games_dir = rd / "games"
            if games_dir.is_dir():
                try:
                    for sub in sorted(games_dir.iterdir()):
                        if sub.is_dir():
                            disc_candidates.append(sub)
                        elif sub.is_file() and sub.name.lower().endswith(".iso"):
                            iso_candidates.append(sub)
                except OSError:
                    pass
        # Common Steam Deck / EmuDeck / desktop PS3 ROM locations (folders and .iso/.dec.iso)
        home = Path.home()
        rom_roots: list[Path] = [
            home / "Emulation" / "roms" / "ps3",
            home / "Games",
            home / "Downloads",
        ]
        if os.name != "nt" and Path("/run/media").is_dir():
            for pat in ("*/Emulation/roms/ps3", "*/*/Emulation/roms/ps3"):
                try:
                    rom_roots.extend(Path("/run/media").glob(pat))
                except OSError:
                    pass
        for rdir in rom_roots:
            if not rdir.is_dir():
                continue
            try:
                for sub in sorted(rdir.iterdir()):
                    if sub.is_dir() and (sub / "PS3_GAME" / "PARAM.SFO").is_file():
                        disc_candidates.append(sub)
                    elif sub.is_file() and sub.name.lower().endswith(".iso"):
                        iso_candidates.append(sub)
            except OSError:
                pass

    found_disc = None
    disc_kind = "missing"
    disc_msg = f"Not found - select your {exp_tid} folder (PS3_GAME/) or decrypted .iso/.dec.iso"
    disc_ok = False
    disc_sku_serial = ""
    disc_region = ""
    disc_app_ver = ""
    for cand in disc_candidates:
        if not cand.exists():
            if vfs_root:
                disc_msg = f"Path does not exist: {cand}"
            continue
        actual = cand.parent if cand.name == "PS3_GAME" else cand
        fp = fingerprint_disc_dir(actual, title=title_key)
        if fp["ok"]:
            found_disc = str(actual.resolve())
            disc_kind = "dir"
            disc_ok = True
            disc_msg = str(fp["message"])
            disc_sku_serial = str(fp["title_id"])
            disc_region = str(fp["region"])
            disc_app_ver = str(fp["app_ver"])
            break
        elif vfs_root:
            disc_msg = str(fp["message"])
            disc_sku_serial = str(fp["title_id"])
            disc_region = str(fp["region"])
            disc_app_ver = str(fp["app_ver"])
    if not disc_ok:
        iso_kw = spec["iso_keywords"]
        iso_candidates.sort(
            key=lambda p: (
                0 if any(k in p.name.lower() for k in iso_kw) else 1,
                p.name.lower(),
            )
        )
        for cand in iso_candidates[:32]:
            res = ps3_iso_mod.inspect_ps3_iso(cand, expected_title_id=exp_tid)
            if res["ok"]:
                found_disc = str(cand.resolve())
                disc_kind = "iso"
                disc_ok = True
                disc_msg = res["message"]
                disc_sku_serial = str(res.get("title_id") or exp_tid)
                disc_region = str(res.get("region") or "US")
                disc_app_ver = str(res.get("app_ver") or "")
                break
            elif vfs_root:
                disc_msg = res["message"]
                disc_sku_serial = str(res.get("title_id") or "")
                disc_region = str(res.get("region") or "")
                disc_app_ver = str(res.get("app_ver") or "")

    # 2. Title Update (decrypted EBOOT.elf, encrypted EBOOT.BIN, local .pkg, OR auto-download from Sony CDN)
    eboot_cands: list[Path] = []
    explicit_pkg: Path | None = None
    if eboot_path:
        ep = Path(eboot_path)
        if ep.is_file() and ep.name.lower().endswith(".pkg"):
            explicit_pkg = ep
        elif ep.is_dir():
            eboot_cands.extend([
                ep / "EBOOT.elf",
                ep / "EBOOT.ELF",
                ep / "EBOOT.BIN",
                ep / "USRDIR" / "EBOOT.elf",
                ep / "USRDIR" / "EBOOT.BIN",
                ep / "PS3_GAME" / "USRDIR" / "EBOOT.elf",
                ep / "PS3_GAME" / "USRDIR" / "EBOOT.BIN",
                ep / "game" / exp_tid / "USRDIR" / "EBOOT.BIN",
                ep / "dev_hdd0" / "game" / exp_tid / "USRDIR" / "EBOOT.BIN",
            ])
            for sub_sku in SKU_CATALOG:
                if sub_sku == exp_tid:
                    continue
                eboot_cands.append(ep / "game" / sub_sku / "USRDIR" / "EBOOT.BIN")
                eboot_cands.append(ep / "dev_hdd0" / "game" / sub_sku / "USRDIR" / "EBOOT.BIN")
        else:
            eboot_cands.append(ep)
    else:
        for base in search_roots:
            eboot_cands.extend([
                base / "work" / "game" / "EBOOT.elf",
                base / "gamedata" / "dev_hdd0" / "game" / exp_tid / "USRDIR" / "EBOOT.elf",
                base / "gamedata" / "dev_hdd0" / "game" / exp_tid / "USRDIR" / "EBOOT.BIN",
            ])
        for rd in rpcs3_dirs:
            eboot_cands.extend([
                rd / "dev_hdd0" / "game" / exp_tid / "USRDIR" / "EBOOT.elf",
                rd / "dev_hdd0" / "game" / exp_tid / "USRDIR" / "EBOOT.BIN",
            ])

    found_eboot_elf = None
    found_eboot_bin = None
    found_pkg_path = None
    eboot_status = "missing"
    eboot_msg = f"Will download & install official {exp_tid} v{upd_ver} update ({upd_sz_lbl}) automatically"
    eboot_det_sku = ""
    eboot_det_ver = ""
    exp_elf_sha = exp_inputs["eboot_elf"]["sha256"].lower()
    exp_bin_sha = exp_inputs["eboot_bin"]["sha256"].lower()
    saw_wrong_eboot = False
    mismatch_cand: Path | None = None
    if explicit_pkg is not None:
        pkg_fp = inspect_pkg_header_for_title(explicit_pkg, title=title_key)
        eboot_det_sku = str(pkg_fp.get("serial") or "")
        eboot_det_ver = str(pkg_fp.get("version") or "")
        if pkg_fp["ok"]:
            found_pkg_path = str(explicit_pkg.resolve())
            eboot_status = "pkg"
            if explicit_pkg.stat().st_size == pkg_size and sha256_file(explicit_pkg) == pkg_sha256:
                eboot_msg = f"Official {exp_tid} v{upd_ver} PKG verified (will extract & decrypt automatically)"
            else:
                eboot_msg = str(pkg_fp["message"])
        else:
            saw_wrong_eboot = True
            eboot_status = "mismatch"
            eboot_msg = str(pkg_fp["message"])
    else:
        for cand in eboot_cands:
            if not cand.is_file():
                continue
            if is_elf_file(cand):
                if cand.stat().st_size == exp_inputs["eboot_elf"]["size"] and sha256_file(cand) == exp_elf_sha:
                    found_eboot_elf = str(cand.resolve())
                    eboot_status = "decrypted"
                    eboot_det_sku = exp_tid
                    eboot_det_ver = upd_ver
                    eboot_msg = f"{exp_tid} v{upd_ver} EBOOT.elf verified"
                    break
                saw_wrong_eboot = True
                if mismatch_cand is None:
                    mismatch_cand = cand
            elif is_sce_encrypted(cand):
                if cand.stat().st_size == exp_inputs["eboot_bin"]["size"] and sha256_file(cand) == exp_bin_sha:
                    found_eboot_bin = str(cand.resolve())
                    if not found_eboot_elf:
                        eboot_status = "encrypted"
                        eboot_det_sku = exp_tid
                        eboot_det_ver = upd_ver
                        eboot_msg = f"{exp_tid} v{upd_ver} EBOOT.BIN verified (will auto-decrypt via RPCS3)"
                else:
                    saw_wrong_eboot = True
                    if mismatch_cand is None:
                        mismatch_cand = cand
        if not found_eboot_elf and not found_eboot_bin and eboot_path:
            ep_obj = Path(eboot_path)
            if not ep_obj.exists():
                saw_wrong_eboot = True
                eboot_status = "mismatch"
                eboot_msg = f"Selected Update/EBOOT path does not exist: {ep_obj}"
            elif saw_wrong_eboot or ep_obj.is_dir():
                diag = diagnose_eboot_override_mismatch(mismatch_cand or ep_obj, title=title_key)
                saw_wrong_eboot = True
                eboot_status = "mismatch"
                eboot_det_sku = diag["serial"]
                eboot_det_ver = diag["version"]
                eboot_msg = diag["message"]
        if found_eboot_elf and not found_eboot_bin:
            for cand in eboot_cands:
                if cand.is_file() and is_sce_encrypted(cand) and cand.stat().st_size == exp_inputs["eboot_bin"]["size"]:
                    if sha256_file(cand) == exp_bin_sha:
                        found_eboot_bin = str(cand.resolve())
                        break

    # Also detect title update patch data directory (dev_hdd0/game/<TITLE_ID>)
    patch_game_dir = None
    patch_cands: list[Path] = []
    for eb_found in (found_eboot_elf, found_eboot_bin):
        if eb_found:
            p = Path(eb_found)
            if p.parent.name == "USRDIR" and (p.parent / "bind" / "patch.bnd").is_file():
                patch_cands.append(p.parent.parent)
    for base in search_roots:
        patch_cands.append(base / "gamedata" / "dev_hdd0" / "game" / exp_tid)
    for rd in rpcs3_dirs:
        patch_cands.append(rd / "dev_hdd0" / "game" / exp_tid)
    for cand in patch_cands:
        if not (cand / "USRDIR" / "bind" / "patch.bnd").is_file():
            continue
        # Guard against modded/wrong-version RPCS3 patch directories (e.g. ACVD Unbound EBOOT.BIN)
        cand_eb = cand / "USRDIR" / "EBOOT.BIN"
        if cand_eb.is_file() and is_sce_encrypted(cand_eb):
            if cand_eb.stat().st_size != exp_inputs["eboot_bin"]["size"] or sha256_file(cand_eb) != exp_bin_sha:
                continue
        patch_game_dir = str(cand.resolve())
        break

    # Auto-download official Update PKG from Sony CDN if missing (unless user explicitly picked
    # a wrong/invalid file). Even if EBOOT.elf is already decrypted but patch.bnd is missing,
    # we auto-download the PKG to install clean retail patch data while keeping EBOOT.elf.
    if eboot_status == "missing" and not (eboot_path and saw_wrong_eboot):
        eboot_status = "auto_download"
        eboot_msg = f"Will download & install official {exp_tid} v{upd_ver} update ({upd_sz_lbl}) automatically"
    elif eboot_status == "encrypted" and not patch_game_dir:
        eboot_status = "auto_download"
        eboot_msg = f"Patch data missing - will download & install official v{upd_ver} update ({upd_sz_lbl})"
    elif eboot_status == "decrypted" and not patch_game_dir:
        eboot_msg = f"EBOOT.elf verified (will auto-download official v{upd_ver} patch data, {upd_sz_lbl})"

    # 3. PS3 Firmware modules (libsre & libspurs_jq — shared across titles!)
    fw_dirs: list[Path] = []
    if firmware_dir:
        fp = Path(firmware_dir)
        fw_dirs.extend([fp, fp / "sys" / "external", fp / "dev_flash" / "sys" / "external"])
    else:
        if os.environ.get("PS3_DEV_FLASH"):
            df = Path(os.environ["PS3_DEV_FLASH"])
            fw_dirs.extend([df / "sys" / "external", df])
        if env_map.get("PS3_DEV_FLASH"):
            df = Path(env_map["PS3_DEV_FLASH"])
            fw_dirs.extend([df / "sys" / "external", df])
        for base in search_roots:
            fw_dirs.extend([base / "work" / "firmware", base / "gamedata" / "dev_flash" / "sys" / "external"])
        for rd in rpcs3_dirs:
            fw_dirs.append(rd / "dev_flash" / "sys" / "external")

    fw_found: dict[str, dict[str, str | None]] = {
        "libsre": {"prx": None, "sprx": None},
        "libspurs_jq": {"prx": None, "sprx": None},
    }
    fw_mismatch = False
    dev_flash_dir = None
    flash_mp3_pic = None
    for d in fw_dirs:
        if not d.is_dir():
            continue
        if ((d / "libsre.sprx").is_file() or (d / "libsre.prx").is_file()) and d.name == "external" and d.parent.name == "sys":
            if not dev_flash_dir:
                dev_flash_dir = str(d.parent.parent.resolve())
        if not flash_mp3_pic:
            for cand_name in ("flashMP3.pic", "flashmp3.pic"):
                mp3_p = d / cand_name
                if mp3_p.is_file() and is_elf_file(mp3_p):
                    flash_mp3_pic = str(mp3_p.resolve())
                    break
        for mod in ("libsre", "libspurs_jq"):
            if not fw_found[mod]["prx"]:
                prx = d / f"{mod}.prx"
                if prx.is_file():
                    if is_ps3_prx_elf(prx):
                        fw_found[mod]["prx"] = str(prx.resolve())
                    else:
                        fw_mismatch = True
            if not fw_found[mod]["sprx"]:
                sprx = d / f"{mod}.sprx"
                if sprx.is_file() and is_sce_encrypted(sprx):
                    fw_found[mod]["sprx"] = str(sprx.resolve())

    fw_ver = detect_ps3_fw_version(Path(dev_flash_dir) if dev_flash_dir else None)
    fw_ver_tag = f"PS3 {fw_ver} " if fw_ver else "PS3 "

    if fw_found["libsre"]["prx"] and fw_found["libspurs_jq"]["prx"]:
        fw_status = "decrypted"
        fw_msg = f"{fw_ver_tag}libsre.prx & libspurs_jq.prx verified"
    elif (fw_found["libsre"]["prx"] or fw_found["libsre"]["sprx"]) and (
        fw_found["libspurs_jq"]["prx"] or fw_found["libspurs_jq"]["sprx"]
    ):
        fw_status = "encrypted"
        fw_msg = f"Found in {fw_ver_tag}dev_flash (will auto-decrypt via RPCS3)"
    else:
        fw_status = "missing"
        fw_msg = (
            "Invalid firmware PRX (expected decrypted PS3 PPC64 libsre.prx & libspurs_jq.prx)"
            if fw_mismatch
            else "Not found - install PS3 firmware in RPCS3 or browse to dev_flash/"
        )

    # 4. Optional DLC (.rap + DLC game overlay dir) and RPCS3 saves (scan ALL dev_hdd0/home/* user IDs)
    dlc_rap = None
    dlc_raps: list[str] = []
    seen_dlc_raps: set[str] = set()
    dlc_game_dir = None
    rpcs3_save = None
    rpcs3_saves: list[dict[str, str]] = []
    seen_rpcs3_saves: set[str] = set()
    exdata_dirs: list[Path] = [
        title_dir / "gamedata" / "exdata",
        data_dir / "gamedata" / "exdata",
        src_root / "gamedata" / "exdata",
    ]
    rap_cands: list[Path] = [d / dlc_rap_name for d in exdata_dirs]
    dlc_dir_cands: list[Path] = []
    if dlc_game_dir_name:
        dlc_dir_cands.append(title_dir / "gamedata" / "dev_hdd0" / "game" / dlc_game_dir_name)
    for rd in rpcs3_dirs:
        if dlc_game_dir_name:
            dlc_dir_cands.append(rd / "dev_hdd0" / "game" / dlc_game_dir_name)
        home_dir = rd / "dev_hdd0" / "home"
        if not home_dir.is_dir():
            continue
        try:
            user_dirs = sorted(
                (p for p in home_dir.iterdir() if p.is_dir()),
                key=lambda p: (0 if p.name == "00000001" else 1, p.name),
            )
        except OSError:
            user_dirs = []
        for udir in user_dirs:
            exdata_dirs.append(udir / "exdata")
            rap_cands.append(udir / "exdata" / dlc_rap_name)
            sv = udir / "savedata" / save_dir_name
            if (sv / "GPROG.DAT").is_file():
                resolved_sv = str(sv.resolve())
                if resolved_sv not in seen_rpcs3_saves:
                    seen_rpcs3_saves.add(resolved_sv)
                    rpcs3_saves.append({"user_id": udir.name, "path": resolved_sv})
                    if not rpcs3_save:
                        rpcs3_save = resolved_sv
    for c in rap_cands:
        if c.is_file() and c.stat().st_size == 16:
            dlc_rap = str(c.resolve())
            break
    tid_upper = exp_tid.upper()
    for ex_dir in exdata_dirs:
        if not ex_dir.is_dir():
            continue
        try:
            entries = sorted(ex_dir.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            continue
        for p in entries:
            if not p.is_file() or p.suffix.lower() != ".rap":
                continue
            if tid_upper not in p.name.upper():
                continue
            try:
                if p.stat().st_size != 16:
                    continue
            except OSError:
                continue
            key_name = p.name.lower()
            if key_name not in seen_dlc_raps:
                seen_dlc_raps.add(key_name)
                dlc_raps.append(str(p.resolve()))
    for dc in dlc_dir_cands:
        if (dc / "USRDIR").is_dir():
            dlc_game_dir = str(dc.resolve())
            break

    # 5. Compiler (local clang+lld OR shared portable LLVM in <data_dir>/tools/llvm)
    comp = find_compiler(data_dir, explicit_clang=clang_path)
    tools_mf = load_toolchain_manifest(src_root)
    llvm_entry = tools_mf.get(current_llvm_tool_key()) or {}
    llvm_pinned = bool(llvm_entry.get("url") and llvm_entry.get("sha256") and int(llvm_entry.get("size") or 0) > 0)
    if comp["clang"] and comp["lld"]:
        comp_ok = True
        comp_status = "ready"
        comp_msg = f"Ready ({Path(comp['clang']).name} + {Path(comp['lld']).name})"
    elif llvm_pinned:
        comp_ok = True
        comp_status = "auto_download"
        mb = int(llvm_entry["size"]) / (1024 * 1024)
        comp_msg = f"Portable LLVM {llvm_entry.get('version', '')} ({mb:.0f} MB) will download automatically"
    else:
        comp_ok = False
        comp_status = "missing"
        comp_msg = (
            "Install LLVM (winget install LLVM.LLVM)"
            if os.name == "nt"
            else "Missing clang or lld - install clang & lld"
        )

    # 6. Existing compiled game module status
    mod_name = f"{spec['module_stem']}.dll" if os.name == "nt" else f"{spec['module_stem']}.so"
    mod_path = title_dir / mod_name
    manifest_path = title_dir / "build_manifest.json"
    already_built = False
    if mod_path.is_file() and manifest_path.is_file():
        try:
            mf = json.loads(manifest_path.read_text(encoding="utf-8"))
            if (
                mf.get("abi") == OVEREDV_SPLIT_ABI
                and mf.get("version") == OVEREDV_MANIFEST_VERSION
                and mf.get("spu_schema") == OVEREDV_SPU_SCHEMA
                and mf.get("title_id", exp_tid) == exp_tid
            ):
                already_built = True
        except Exception:
            pass

    needs_decrypt = (eboot_status in ("encrypted", "pkg", "auto_download")) or (fw_status == "encrypted")
    decrypt_ok = (not needs_decrypt) or bool(rpcs3_exe)
    eboot_ok = eboot_status in ("decrypted", "encrypted", "pkg", "auto_download")
    can_build = bool(
        disc_ok
        and eboot_ok
        and fw_status in ("decrypted", "encrypted")
        and decrypt_ok
        and comp_ok
    )

    disk_ok, disk_free, disk_req, disk_msg = check_disk_space_preflight(title_dir, {
        "disc": {"ok": disc_ok, "kind": disc_kind, "path": found_disc},
        "eboot": {"status": eboot_status},
        "compiler": {"status": comp_status},
        "already_built": already_built,
    })

    return {
        "title": title_key,
        "title_id": exp_tid,
        "data_dir": str(data_dir),
        "title_dir": str(title_dir),
        "disc": {
            "ok": disc_ok,
            "kind": disc_kind,
            "path": found_disc,
            "sku_serial": disc_sku_serial,
            "region": disc_region,
            "app_ver": disc_app_ver,
            "message": disc_msg,
        },
        "eboot": {
            "ok": eboot_ok,
            "status": eboot_status,
            "elf_path": found_eboot_elf,
            "bin_path": found_eboot_bin,
            "pkg_path": found_pkg_path,
            "patch_game_dir": patch_game_dir,
            "detected_sku": eboot_det_sku or (exp_tid if eboot_status == "auto_download" else ""),
            "detected_version": eboot_det_ver or (upd_ver if eboot_status == "auto_download" else ""),
            "message": eboot_msg,
        },
        "firmware": {
            "ok": fw_status in ("decrypted", "encrypted"),
            "status": fw_status,
            "libsre_prx": fw_found["libsre"]["prx"],
            "libsre_sprx": fw_found["libsre"]["sprx"],
            "libspurs_jq_prx": fw_found["libspurs_jq"]["prx"],
            "libspurs_jq_sprx": fw_found["libspurs_jq"]["sprx"],
            "flash_mp3_pic": flash_mp3_pic,
            "dev_flash": dev_flash_dir,
            "message": fw_msg,
        },
        "rpcs3": {
            "needed": needs_decrypt,
            "ok": decrypt_ok,
            "binary": rpcs3_exe,
            "dirs": [str(d) for d in rpcs3_dirs],
            "message": (
                "Not needed (files already decrypted)"
                if not needs_decrypt
                else (f"Found ({rpcs3_exe})" if rpcs3_exe else "Install RPCS3 to auto-decrypt files")
            ),
        },
        "compiler": {
            "ok": comp_ok,
            "status": comp_status,
            "clang": comp["clang"],
            "lld": comp["lld"],
            "message": comp_msg,
        },
        "disk": {
            "ok": disk_ok,
            "free_bytes": disk_free,
            "required_bytes": disk_req,
            "message": disk_msg,
        },
        "extras": {
            "dlc_rap": dlc_rap,
            "dlc_raps": dlc_raps,
            "dlc_game_dir": dlc_game_dir,
            "rpcs3_save": rpcs3_save,
            "rpcs3_saves": rpcs3_saves,
        },
        "already_built": already_built,
        "game_module": str(mod_path) if already_built else None,
        "can_build": can_build,
    }


def estimate_required_build_bytes(data_dir: Path, info: dict) -> int:
    """Estimate conservative free disk space needed on data_dir's volume before building."""
    mib = 1024 * 1024
    need = 300 * mib  # safety headroom
    disc = info.get("disc") or {}
    if disc.get("kind") == "iso" and disc.get("path"):
        extracted_sfo = data_dir / "gamedata" / "PS3_GAME" / "PARAM.SFO"
        if not extracted_sfo.is_file():
            try:
                iso_sz = Path(disc["path"]).stat().st_size
            except OSError:
                iso_sz = 4 * 1024 * mib
            need += iso_sz + 512 * mib
    eboot = info.get("eboot") or {}
    if eboot.get("status") == "auto_download":
        need += 150 * mib
    comp = info.get("compiler") or {}
    if comp.get("status") == "auto_download":
        need += 700 * mib
    if info.get("already_built"):
        need += 350 * mib
    else:
        need += 1200 * mib
    return need


def check_disk_space_preflight(data_dir: Path, info: dict) -> tuple[bool, int, int, str]:
    """Return (ok, free_bytes, required_bytes, message) for data_dir's filesystem."""
    req = estimate_required_build_bytes(data_dir, info)
    probe = data_dir
    while not probe.exists() and probe.parent != probe:
        probe = probe.parent
    try:
        free = shutil.disk_usage(probe).free
    except OSError:
        return True, 0, req, "Disk space check unavailable"
    gib = float(1024 ** 3)
    if free < req:
        msg = (
            f"Not enough free disk space in {data_dir}: "
            f"{free / gib:.2f} GB available, ~{req / gib:.2f} GB needed. "
            "Free up space or click CHANGE FOLDER in Setup to install onto another drive."
        )
        return False, free, req, msg
    return True, free, req, f"{free / gib:.2f} GB free (~{req / gib:.2f} GB needed)"


def decrypt_with_rpcs3(
    rpcs3_bin: str,
    files: list[Path],
    unlock_dir: Path,
    em: Emitter,
) -> dict[Path, Path]:
    """Run the player's own RPCS3 --decrypt on isolated copies inside a unique temp subdir.

    Includes automatic fallbacks for Steam Deck / Flatpak / AppImage / older RPCS3 quirks:
    - cleans OveredV AppImage env vars (APPIMAGE/APPDIR/LD_LIBRARY_PATH)
    - retries with --allow-any-location if RPCS3 complains about temporary paths
    - retries with APPIMAGE_EXTRACT_AND_RUN=1 if an RPCS3 AppImage hits a FUSE error
    - retries without QT_QPA_PLATFORM=offscreen (using --no-gui on active display) if Qt offscreen fails
    - falls back to one-file-at-a-time decryption if batch --decrypt only handles one file
    """
    unlock_dir = unlock_dir.resolve()
    unlock_dir.mkdir(parents=True, exist_ok=True)
    in_dir = Path(tempfile.mkdtemp(prefix=f"in_{os.getpid()}_", dir=str(unlock_dir))).resolve()
    cfg_dir = (unlock_dir / f"rpcs3_cfg_{os.getpid()}").resolve()
    cfg_dir.mkdir(parents=True, exist_ok=True)

    is_win = _is_windows()
    is_flatpak = rpcs3_bin.startswith("flatpak:")
    is_appimage = (not is_flatpak) and rpcs3_bin.lower().endswith(".appimage")
    if not is_win and not is_flatpak:
        p_bin = Path(rpcs3_bin)
        if p_bin.is_file() and not os.access(p_bin, os.X_OK):
            raise RuntimeError(
                f"RPCS3 binary is not marked executable: {rpcs3_bin}\n"
                "Right-click the RPCS3 AppImage -> Properties -> Permissions -> Is Executable (or run chmod +x)."
            )

    try:
        copies: list[tuple[Path, Path, Path]] = []
        for src in files:
            dst = in_dir / src.name
            shutil.copy2(src, dst)
            if src.name.upper() == "EBOOT.BIN":
                expected_out = in_dir / "EBOOT.elf"
            elif src.suffix.lower() == ".sprx":
                expected_out = dst.with_suffix(".prx")
            else:
                expected_out = dst.with_suffix(".dec")
            copies.append((src, dst, expected_out))

        results: dict[Path, Path] = {}
        last_rc = 0
        last_out = ""
        last_cmd_desc = rpcs3_bin

        def _collect_outputs(subset: list[tuple[Path, Path, Path]]) -> list[tuple[Path, Path, Path]]:
            still_missing: list[tuple[Path, Path, Path]] = []
            for src, dst, exp in subset:
                if src in results:
                    continue
                hit = None
                if exp.is_file() and is_elf_file(exp):
                    hit = exp
                else:
                    for cand in in_dir.iterdir():
                        if cand.name.lower() == exp.name.lower() and is_elf_file(cand):
                            hit = cand
                            break
                if hit:
                    final_out = unlock_dir / hit.name
                    _retry_replace(hit, final_out)
                    results[src] = final_out
                else:
                    still_missing.append((src, dst, exp))
            return still_missing

        def _invoke(
            subset: list[tuple[Path, Path, Path]],
            *,
            use_offscreen: bool,
            allow_any_loc: bool = False,
            extract_and_run: bool = False,
            tag: str = "",
        ) -> list[tuple[Path, Path, Path]]:
            nonlocal last_rc, last_out, last_cmd_desc
            cmd_args: list[str] = []
            if allow_any_loc:
                cmd_args.append("--allow-any-location")
            if not use_offscreen and not is_win:
                cmd_args.append("--no-gui")
            use_rel_decrypt = is_win and not is_flatpak
            for _src, dst, _exp in subset:
                cmd_args.extend(["--decrypt", dst.name if use_rel_decrypt else str(dst)])

            env = clean_host_env(strip_appimage=True)
            env["QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES"] = "1"
            # On Windows, RPCS3 slices RPCS3_CONFIG_DIR at its last separator; trailing '\' is required.
            env["RPCS3_CONFIG_DIR"] = str(cfg_dir) + ("\\" if is_win else "")
            env["XDG_CONFIG_HOME"] = str(cfg_dir)
            if use_offscreen and not is_win:
                env["QT_QPA_PLATFORM"] = "offscreen"
            else:
                if env.get("QT_QPA_PLATFORM") == "offscreen":
                    env.pop("QT_QPA_PLATFORM", None)
            if extract_and_run and is_appimage:
                env["APPIMAGE_EXTRACT_AND_RUN"] = "1"

            if is_flatpak:
                app_id = rpcs3_bin.split(":", 1)[1]
                cmd = [
                    "flatpak", "run",
                    f"--filesystem={unlock_dir}",
                    "--env=QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES=1",
                    f"--env=RPCS3_CONFIG_DIR={cfg_dir}",
                    f"--env=XDG_CONFIG_HOME={cfg_dir}",
                ]
                if use_offscreen:
                    cmd.append("--env=QT_QPA_PLATFORM=offscreen")
                cmd.extend([app_id, *cmd_args])
            else:
                cmd = [rpcs3_bin, *cmd_args]

            last_cmd_desc = " ".join(cmd[:6]) + (" ..." if len(cmd) > 6 else "")
            em.emit("log", line=f"Running RPCS3 decrypt ({tag or 'batch'}) on {len(subset)} file(s)...")
            try:
                proc = subprocess.run(
                    cmd,
                    cwd=str(in_dir) if use_rel_decrypt else None,
                    env=env,
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    timeout=120,
                    creationflags=_WIN_NO_WINDOW,
                )
            except FileNotFoundError as exc:
                raise RuntimeError(f"Could not launch RPCS3 ({cmd[0]}): {exc}") from exc
            except OSError as exc:
                if getattr(exc, "winerror", None) == 740:
                    raise RuntimeError(
                        f"RPCS3 ({cmd[0]}) is configured to require Administrator privileges (WinError 740).\n"
                        "Right-click rpcs3.exe -> Properties -> Compatibility -> uncheck 'Run this program as an administrator', then retry."
                    ) from exc
                raise RuntimeError(f"Could not launch RPCS3 ({cmd[0]}): {exc}") from exc
            except subprocess.TimeoutExpired:
                raise RuntimeError("RPCS3 decryption timed out after 120 seconds")

            last_rc = proc.returncode
            combined = ((proc.stderr or "") + "\n" + (proc.stdout or "")).strip()
            if combined:
                last_out = combined
            missing_now = _collect_outputs(subset)
            if missing_now and combined:
                em.emit("log", line=f"RPCS3 ({tag or 'batch'}) exit={proc.returncode}, tail: {combined[-300:].replace(chr(10), ' | ')}")
            return missing_now

        # Strategy loop: adapt reactively to newly exposed RPCS3/FUSE/Qt/temp-path errors.
        # Official Windows RPCS3 builds only ship qwindows.dll (no qoffscreen.dll).
        allow_loc = False
        extract_run = False
        use_offscreen = not is_win
        has_display = is_win or bool(os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"))

        rem = _invoke(copies, use_offscreen=use_offscreen, tag="headless")
        for _ in range(4):
            if not rem:
                break
            lo = last_out.lower()
            changed = False
            tag = "retry"
            if not allow_loc and "temporary location" in lo:
                allow_loc = True
                changed = True
                tag = "allow-any-location"
            elif not extract_run and is_appimage and any(k in lo for k in ("fuse", "libfuse", "appimage", "mount")):
                extract_run = True
                changed = True
                tag = "extract-and-run"
            elif use_offscreen and (
                has_display or any(k in lo for k in ("offscreen", "platform plugin", "qpa", "xcb", "wayland"))
            ):
                use_offscreen = False
                changed = True
                tag = "no-gui-display"
            if not changed:
                break
            rem = _invoke(
                rem,
                use_offscreen=use_offscreen,
                allow_any_loc=allow_loc,
                extract_and_run=extract_run,
                tag=tag,
            )

        # Single-file fallback: older RPCS3 builds only process one --decrypt argument per launch.
        # Reuse the working strategy (allow_loc / extract_run / use_offscreen) discovered above.
        if rem and len(copies) > 1:
            for item in list(rem):
                still = _invoke(
                    [item],
                    use_offscreen=use_offscreen,
                    allow_any_loc=allow_loc,
                    extract_and_run=extract_run,
                    tag=f"single:{item[0].name}",
                )
                if still and use_offscreen and has_display:
                    _invoke(
                        [item],
                        use_offscreen=False,
                        allow_any_loc=allow_loc,
                        extract_and_run=extract_run,
                        tag=f"single-gui:{item[0].name}",
                    )
            rem = _collect_outputs(copies)

        if rem:
            missing_names = [src.name for src, _dst, _exp in rem]
            tail = last_out[-900:].strip()
            raise RuntimeError(
                f"RPCS3 did not produce decrypted output for: {', '.join(missing_names)}\n"
                f"Command: {last_cmd_desc} (exit {last_rc})"
                + (f"\n{tail}" if tail else "")
            )
        return results
    finally:
        shutil.rmtree(in_dir, ignore_errors=True)
        shutil.rmtree(cfg_dir, ignore_errors=True)


def _run_logged(
    cmd: list[str],
    cwd: Path,
    em: Emitter,
    label: str = "",
    env: dict[str, str] | None = None,
) -> None:
    if label:
        em.emit("log", line=label)
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
        creationflags=_WIN_NO_WINDOW,
    )
    tail: list[str] = []
    assert proc.stdout is not None
    for raw in proc.stdout:
        line = raw.rstrip("\r\n")
        if line:
            tail.append(line)
            if len(tail) > 40:
                tail.pop(0)
            em.emit("log", line=line)
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(
            f"Command failed (exit {rc}): {' '.join(cmd[:4])}\n" + "\n".join(tail[-15:])
        )


def _strip_constructor(src_path: Path, dst_path: Path) -> Path:
    text = src_path.read_text(encoding="utf-8")
    cleaned = re.sub(
        r"__attribute__\(\(constructor\)\)\s*static\s+void\s+\w+\s*\([^)]*\)\s*\{[^}]*\}",
        "/* constructor disabled for split game module; called by overedv_game_init */",
        text,
    )
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    if not dst_path.is_file() or dst_path.read_text(encoding="utf-8") != cleaned:
        dst_path.write_text(cleaned, encoding="utf-8")
    return dst_path


def compile_freestanding_game_module(
    data_dir: Path,
    src_root: Path,
    ps3recomp_dir: Path,
    clang_bin: str,
    lld_bin: str,
    jobs: int,
    em: Emitter,
    step_index: int,
    total_steps: int,
    title: str = "acv",
) -> Path:
    """Compile all lifted PPU, SPU, PRX, and hook sources into the freestanding
    game module (overedv_game / overedvd_game .so|.dll) with per-object resume."""
    spec = get_title_spec(title)
    title_key = spec["key"]
    title_dir = title_work_root(data_dir, title_key)
    is_win = os.name == "nt"
    work = title_dir / "work"
    obj_dir = work / "obj_split"
    obj_dir.mkdir(parents=True, exist_ok=True)

    recomp_dir = work / "recomp"
    spu_dir = work / "spu-lifted"
    game_libc_inc = ps3recomp_dir / "include" / "ps3emu" / "game_libc"
    freestanding_h = ps3recomp_dir / "include" / "ps3emu" / "game_freestanding.h"
    use_v3 = host_has_x86_64_v3()
    use_fma = use_v3 or host_has_fma()

    # Optimisation level of the lifted PPU sources. -O2 costs about 8% more build time than
    # -O1 at the same peak compiler memory, and the two guest threads that set the frame rate
    # in dense scenes run about 6% faster. OVEREDV_PPU_OPT=-O1 restores the old level.
    ppu_opt = os.environ.get("OVEREDV_PPU_OPT", "").strip()
    if ppu_opt not in ("-O1", "-O2", "-O3"):
        ppu_opt = "-O2"

    lto_mode = os.environ.get("OVEREDV_LTO", "").strip().lower()
    use_thinlto = lto_mode in ("1", "thin", "thinlto", "on", "true")

    if is_win:
        arch_flags = (
            ["/clang:-march=x86-64-v3", "/clang:-mprefer-vector-width=128"]
            if use_v3 else ["/clang:-msse4.1"]
        )
        lto_flags = ["/clang:-flto=thin"] if use_thinlto else []
        common = [
            "-DDS_NO_SHADOW_STACK",
            "-DPS3_GAME_FREESTANDING",
            f"-I{game_libc_inc}",
            f"-I{ps3recomp_dir / 'include'}",
            f"-I{ps3recomp_dir / 'runtime' / 'ppu'}",
            f"-I{src_root / 'port'}",
            "/X",
            "/GS-",
            "/w",
            f"/FI{freestanding_h}",
        ]
        cpp_flags = [*common, "/std:c++20", "/EHs-c-", "/GR-", "/bigobj",
                     f"/clang:{ppu_opt}", *arch_flags, *lto_flags, "/clang:-fwrapv",
                     "/clang:-fno-strict-aliasing", "/clang:-ffp-contract=off",
                     "/clang:-mllvm", "/clang:-capture-tracking-max-uses-to-explore=4096"]
        c_flags = [*common, "/std:c17", "/clang:-O2", *arch_flags, *lto_flags,
                   "/clang:-fwrapv", "/clang:-fno-strict-aliasing", "/clang:-ffp-contract=off"]
        spu_extra = [
            f"-I{ps3recomp_dir / 'runtime' / 'spu'}",
            "-DSPU_USE_DISPATCH_MT",
            "-DSPU_MXCSR_DAZ_FTZ",
            "/clang:-O3",
            *arch_flags,
            *lto_flags,
            "/clang:-fdenormal-fp-math=positive-zero",
        ]
        if use_fma and not use_v3:
            spu_extra.extend(["/clang:-mfma", "/clang:-mprefer-vector-width=128"])
    else:
        arch_flags = (
            ["-march=x86-64-v3", "-mprefer-vector-width=128"]
            if use_v3 else ["-msse4.1"]
        )
        lto_flags = ["-flto=thin"] if use_thinlto else []
        common = [
            "-DDS_NO_SHADOW_STACK",
            "-DPS3_GAME_FREESTANDING",
            "-D_GNU_SOURCE",
            f"-I{game_libc_inc}",
            f"-I{ps3recomp_dir / 'include'}",
            f"-I{ps3recomp_dir / 'runtime' / 'ppu'}",
            f"-I{src_root / 'port'}",
            "-fPIC",
            "-fwrapv",
            *arch_flags,
            *lto_flags,
            "-fno-strict-aliasing",
            "-ffp-contract=off",
            "-w",
            "-nostdlibinc",
            "-fvisibility=hidden",
            "-ftls-model=initial-exec",
            "-fno-stack-protector",
            f"-include{freestanding_h}",
        ]
        cpp_flags = [*common, "-std=gnu++20", ppu_opt, "-fno-rtti", "-fno-exceptions",
                     "-mllvm", "-capture-tracking-max-uses-to-explore=4096"]
        c_flags = [*common, "-std=gnu17", "-O2"]
        spu_extra = [
            f"-I{ps3recomp_dir / 'runtime' / 'spu'}",
            "-DSPU_USE_DISPATCH_MT",
            "-DSPU_MXCSR_DAZ_FTZ",
            "-O3",
            "-fdenormal-fp-math=positive-zero",
        ]
        if use_fma and not use_v3:
            spu_extra.extend(["-mfma", "-mprefer-vector-width=128"])

    # Gather every TU for the freestanding game module
    tasks: list[tuple[str, Path, list[str]]] = []

    # 1. Lifted PPU chunks
    ppu_files = sorted(recomp_dir.glob("*.cpp")) + sorted(recomp_dir.glob("*.c"))
    if not ppu_files:
        raise RuntimeError(f"No lifted PPU sources found in {recomp_dir}")
    for f in ppu_files:
        flags = [*cpp_flags, f"-I{recomp_dir}"] if f.suffix == ".cpp" else [*c_flags, f"-I{recomp_dir}"]
        tasks.append((f"ppu_{f.stem}", f, flags))

    # 2. Lifted firmware PRXs (libsre + libspurs_jq) + prx_glue.c
    for mod in ("libsre", "libspurs_jq"):
        for f in sorted((work / mod / "lifted").glob("*.cpp")):
            tasks.append((f"prx_{mod}_{f.stem}", f, [*cpp_flags, f"-I{work / mod / 'lifted'}"]))
    prx_glue = work / "gen" / "prx_glue.c"
    if not prx_glue.is_file():
        raise RuntimeError(f"Missing generated PRX glue: {prx_glue}")
    tasks.append(("prx_glue", prx_glue, [*c_flags, f"-I{ps3recomp_dir / 'runtime' / 'prx'}"]))

    # 3. Lifted SPU images + overlays + jobs
    spu_files = sorted(spu_dir.glob("*/spu_recomp.c"))
    if not spu_files:
        raise RuntimeError(f"No lifted SPU sources found in {spu_dir}")
    for f in spu_files:
        tasks.append((f"spu_{f.parent.name}", f, [*c_flags, *spu_extra]))

    # 4. SPU workload & job registries (with constructors stripped/disabled)
    sw_src = _strip_constructor(spu_dir / "spu_workloads.c", obj_dir / "spu_workloads_split.c")
    tasks.append(("spu_workloads", sw_src, [*c_flags, "-DPS3_GAME_MODULE", f"-I{ps3recomp_dir / 'runtime' / 'spu'}"]))
    jm_src = _strip_constructor(spu_dir / "jobmods_register.c", obj_dir / "jobmods_register_split.c")
    tasks.append(("jobmods_register", jm_src, [*c_flags, "-DPS3_GAME_MODULE", f"-I{ps3recomp_dir / 'runtime' / 'spu'}"]))

    # 5. Native title-specific SPU, EdgeGeometry SIMD, and optional PPU hooks
    table = load_spu_table(src_root, title=title_key)
    edge_ov = next((ov for ov in (table.get("overlays") or []) if ov.get("name") == "jq_edgegeom"), None)
    sku_spu_defs: list[str] = []
    if edge_ov is not None and edge_ov.get("ea") and edge_ov.get("size"):
        edge_ea_int = int(str(edge_ov["ea"]), 0)
        edge_sz_int = int(edge_ov["size"])
        sku_spu_defs = [
            f"-DOVERED_SKU_EDGEGEOM_EA=0x{edge_ea_int:08X}u",
            f"-DOVERED_SKU_EDGEGEOM_SIZE=0x{edge_sz_int:X}u",
        ]
    spu_hook_flags = [*c_flags, *sku_spu_defs, f"-I{ps3recomp_dir / 'runtime' / 'spu'}", "-O3" if not is_win else "/clang:-O3"]
    if use_fma and not use_v3:
        spu_hook_flags.extend(["-mfma", "-mprefer-vector-width=128"] if not is_win else ["/clang:-mfma", "/clang:-mprefer-vector-width=128"])
    tasks.append(("acv_spu_hooks", src_root / spec["spu_hooks_src"], spu_hook_flags))
    tasks.append(("acv_edge_hooks", src_root / spec["edge_hooks_src"], list(spu_hook_flags)))
    if spec.get("ppu_hooks_src"):
        tasks.append(("acv_ppu_hooks", src_root / spec["ppu_hooks_src"], [*c_flags, "-O3" if not is_win else "/clang:-O3"]))

    # 6. Freestanding module glue (game_module.c, game_libc.c, acv_game_module.cpp)
    tasks.append((
        "game_module",
        ps3recomp_dir / "runtime" / "ppu" / "game_module.c",
        [*c_flags, "-DPS3_GAME_MODULE"],
    ))
    tasks.append((
        "game_libc",
        ps3recomp_dir / "runtime" / "ppu" / "game_libc.c",
        [*c_flags],
    ))
    tasks.append((
        "acv_game_module",
        src_root / "port" / "acv_game_module.cpp",
        [*cpp_flags, "-DPS3_GAME_MODULE"],
    ))

    # Interleave largest and smallest TUs so all giant TUs don't peak RAM simultaneously at T=0.
    tasks.sort(key=lambda t: t[1].stat().st_size if t[1].is_file() else 0, reverse=True)
    if len(tasks) > 4:
        interleaved: list[tuple[str, Path, list[str]]] = []
        lo, hi = 0, len(tasks) - 1
        while lo <= hi:
            interleaved.append(tasks[lo])
            lo += 1
            if lo <= hi:
                interleaved.append(tasks[hi])
                hi -= 1
        tasks = interleaved

    isa_tag = "x86-64-v3" if use_v3 else ("FMA=ON" if use_fma else "SSE4.1")
    lto_tag = ", ThinLTO" if use_thinlto else ""
    em.emit(
        "step",
        index=step_index,
        total=total_steps,
        name="Compiling Game Module",
        detail=f"{len(tasks)} translation units ({jobs} parallel workers, {isa_tag}, {ppu_opt}{lto_tag})",
    )

    obj_paths: list[Path] = []
    t_start = time.monotonic()
    completed = 0
    total_bytes = sum(t[1].stat().st_size for t in tasks if t[1].is_file()) or 1
    done_bytes = 0
    cancel_ev = threading.Event()
    err_box: list[str] = []
    oom_retry_items: list[tuple[str, Path, list[str]]] = []

    toolkit_fp = compute_toolkit_fingerprint(src_root, ps3recomp_dir, clang_bin, title=title_key)
    comp_env = compiler_subprocess_env(clang_bin, lld_bin, tmp_dir=work / "tmp")
    is_clang_cl_name = Path(clang_bin).name.lower().startswith("clang-cl")
    win_cl_prefix = (
        [clang_bin, "--target=x86_64-pc-windows-msvc", "/nologo"]
        if (is_win and is_clang_cl_name)
        else [clang_bin, "--driver-mode=cl", "--target=x86_64-pc-windows-msvc", "/nologo"]
    )

    class _OomRetrySignal(Exception):
        def __init__(self, rc: int) -> None:
            super().__init__(f"Compiler killed (exit {rc})")
            self.rc = rc

    def _looks_like_oom(rc: int, msg: str) -> bool:
        lo = msg.lower()
        if rc in (-9, 137, -1073741801, 0xC0000017, 0xE06D7363, -529697949):
            return True
        return any(
            k in lo
            for k in (
                "unable to execute command: killed",
                "out of memory",
                "bad_alloc",
                "allocation failed",
                "paging file is too small",
            )
        )

    def compile_one(item: tuple[str, Path, list[str]], allow_oom_defer: bool = True) -> tuple[Path, int]:
        name, src, flags = item
        if cancel_ev.is_set():
            return obj_dir / f"{name}.o", 0
        ext = ".obj" if is_win else ".o"
        out_o = obj_dir / f"{name}{ext}"
        stamp = obj_dir / f"{name}.stamp"
        src_size = src.stat().st_size
        key_h = hashlib.sha256()
        key_h.update(f"{title_key}\0{toolkit_fp}\0{clang_bin}\0{OVEREDV_SPLIT_ABI}\0".encode())
        # Normalize mount-specific prefixes (e.g. AppImage /tmp/.mount_OveredXXXXXX)
        # so cached .o files stay reusable across AppImage launches and updates.
        ps3_s = str(ps3recomp_dir)
        src_s = str(src_root)
        norm_flags = [f.replace(ps3_s, "<PS3RECOMP>").replace(src_s, "<SRC_ROOT>") for f in flags]
        key_h.update("\0".join(norm_flags).encode())
        key_h.update(f"\0{src_size}\0{int(src.stat().st_mtime_ns)}".encode())
        key = key_h.hexdigest()
        if out_o.is_file() and stamp.is_file() and stamp.read_text(encoding="utf-8", errors="ignore").strip() == key:
            return out_o, src_size

        tmp_o = obj_dir / f"{name}.tmp.{os.getpid()}{ext}"
        if is_win:
            cmd = [*win_cl_prefix, *flags, "/c", str(src), f"/Fo{tmp_o}"]
        else:
            cmd = [clang_bin, *flags, "-c", str(src), "-o", str(tmp_o)]
        r = subprocess.run(
            cmd,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=comp_env,
            creationflags=_WIN_NO_WINDOW,
        )
        if r.returncode != 0:
            try:
                tmp_o.unlink(missing_ok=True)
            except OSError:
                pass
            msg = (r.stderr or r.stdout or "")[-1500:].strip()
            if allow_oom_defer and jobs > 1 and _looks_like_oom(r.returncode, msg):
                raise _OomRetrySignal(r.returncode)
            cancel_ev.set()
            if not msg and r.returncode < 0:
                sig_num = -r.returncode
                hint = " (likely out of memory -- close other apps and retry)" if sig_num == 9 else ""
                msg = f"Killed by signal {sig_num}{hint}"
            elif not msg and r.returncode == 137:
                msg = "Killed by SIGKILL / exit 137 (likely out of memory -- close other apps and retry)"
            raise RuntimeError(f"Failed compiling {src.name} (exit {r.returncode}):\n{msg}")
        _retry_replace(tmp_o, out_o)
        stamp.write_text(key, encoding="utf-8")
        return out_o, src_size

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futs = {pool.submit(compile_one, item, True): item for item in tasks}
        for fut in concurrent.futures.as_completed(futs):
            item = futs[fut]
            try:
                out_o, sz = fut.result()
                obj_paths.append(out_o)
                completed += 1
                done_bytes += sz
                elapsed = max(0.01, time.monotonic() - t_start)
                frac = min(1.0, done_bytes / total_bytes)
                eta = (elapsed / frac - elapsed) if frac > 0.02 else None
                em.emit(
                    "progress",
                    fraction=frac,
                    done=completed,
                    total=len(tasks),
                    eta_s=eta,
                    label=f"Compiled {completed}/{len(tasks)} ({item[1].name})",
                )
            except _OomRetrySignal as oom_e:
                em.emit("log", line=f"Low memory on {item[1].name} (exit {oom_e.rc}); deferring for single-threaded retry...")
                oom_retry_items.append(item)
            except Exception as e:
                err_box.append(str(e))
                cancel_ev.set()

    if err_box:
        raise RuntimeError(err_box[0])

    if oom_retry_items:
        em.emit("log", line=f"Retrying {len(oom_retry_items)} unit(s) one at a time to stay within available RAM...")
        for item in oom_retry_items:
            out_o, sz = compile_one(item, allow_oom_defer=False)
            obj_paths.append(out_o)
            completed += 1
            done_bytes += sz
            frac = min(1.0, done_bytes / total_bytes)
            em.emit(
                "progress",
                fraction=frac,
                done=completed,
                total=len(tasks),
                eta_s=None,
                label=f"Compiled {completed}/{len(tasks)} ({item[1].name})",
            )

    # Link freestanding shared module
    mod_stem = spec["module_stem"]
    em.emit(
        "step",
        index=step_index + 1,
        total=total_steps,
        name="Linking Game Module",
        detail=f"Linking freestanding {mod_stem} shared library...",
    )
    mod_name = f"{mod_stem}.dll" if is_win else f"{mod_stem}.so"
    out_mod = title_dir / mod_name
    tmp_mod = title_dir / f"{mod_name}.tmp.{os.getpid()}"
    rsp = obj_dir / f"link_objects.{os.getpid()}.rsp"
    obj_paths.sort(key=lambda p: p.name)
    rsp.write_text("\n".join(f'"{p}"' for p in obj_paths) + "\n", encoding="utf-8")

    k32_lib: Path | None = None
    implib_tmp: Path | None = None
    try:
        link_threads = max(1, min(jobs, 4))
        if is_win:
            k32_def = ps3recomp_dir / "runtime" / "ppu" / "game_libc_kernel32.def"
            if not k32_def.is_file():
                raise RuntimeError(f"Missing Windows import definition: {k32_def}")
            k32_lib = obj_dir / f"kernel32_min.{os.getpid()}.lib"
            implib_tmp = obj_dir / f"{mod_stem}.{os.getpid()}.lib"
            _run_logged(
                [lld_bin, "/lib", "/machine:x64", f"/def:{k32_def}", f"/out:{k32_lib}"],
                title_dir, em, label="Generating minimal kernel32 import library...", env=comp_env,
            )
            link_cmd = [
                lld_bin, "/dll", "/nodefaultlib", "/noentry", "/opt:ref",
                f"/threads:{link_threads}",
                *([f"/opt:lldltojobs={link_threads}"] if use_thinlto else []),
                f"/implib:{implib_tmp}",
                f"/out:{tmp_mod}", f"@{rsp}", str(k32_lib),
            ]
            link_cmd_1t = [
                "/threads:1" if a.startswith("/threads:") else
                ("/opt:lldltojobs=1" if a.startswith("/opt:lldltojobs=") else a)
                for a in link_cmd
            ]
        else:
            link_cmd = [
                clang_bin,
                "-fPIC",
                "-nostdlib",
                f"-fuse-ld={lld_bin}",
                *(["-flto=thin", f"-Wl,--thinlto-jobs={link_threads}"] if use_thinlto else []),
                f"-Wl,--threads={link_threads}",
                "-Wl,-z,defs",
                "-Wl,-z,now",
                "-shared",
                f"-Wl,-soname,{mod_name}",
                "-o", str(tmp_mod),
                f"@{rsp}",
            ]
            link_cmd_1t = [
                "-Wl,--threads=1" if a.startswith("-Wl,--threads=") else
                ("-Wl,--thinlto-jobs=1" if a.startswith("-Wl,--thinlto-jobs=") else a)
                for a in link_cmd
            ]
        try:
            _run_logged(link_cmd, title_dir, em, label=f"Linking {mod_name} ({len(obj_paths)} objects)...", env=comp_env)
        except RuntimeError as link_err:
            err_s = str(link_err)
            if link_threads > 1 and (_looks_like_oom(0, err_s) or "exit -9" in err_s or "exit 137" in err_s):
                tmp_mod.unlink(missing_ok=True)
                em.emit("log", line=f"Link hit memory limit ({err_s}); retrying single-threaded...")
                _run_logged(link_cmd_1t, title_dir, em, label=f"Linking {mod_name} (1 thread)...", env=comp_env)
            else:
                raise
        _retry_replace(
            tmp_mod,
            out_mod,
            hint="Close OveredV if it is currently running and retry." if is_win else "",
        )
    finally:
        rsp.unlink(missing_ok=True)
        tmp_mod.unlink(missing_ok=True)
        if k32_lib is not None:
            k32_lib.unlink(missing_ok=True)
        if implib_tmp is not None:
            implib_tmp.unlink(missing_ok=True)
            implib_tmp.with_suffix(".exp").unlink(missing_ok=True)
    em.emit("progress", fraction=1.0, done=1, total=1, label=f"Linked {mod_name}")
    return out_mod


def read_edat_npd_info(edat_path: Path) -> tuple[int, str] | None:
    """Return (license_type, content_id) for an NPD/EDAT file, or None if not NPD."""
    try:
        with edat_path.open("rb") as f:
            hdr = f.read(0x34)
    except OSError:
        return None
    if len(hdr) < 0x34 or hdr[:4] != b"NPD\x00":
        return None
    lic = int.from_bytes(hdr[8:12], "big")
    cid = hdr[0x10:0x34].split(b"\x00", 1)[0].decode("ascii", errors="ignore").strip()
    return (lic, cid)


def _stage_shadow_dlc_tree(src: Path, dst: Path, edat_rel_dirs: set[Path]) -> None:
    """Mirror src into dst without mutating src: dirs on an .edat ancestor path become real
    directories with symlinked children; sibling subdirs without .edat files are symlinked whole."""
    dst.mkdir(parents=True, exist_ok=True)
    for child in sorted(src.iterdir(), key=lambda p: p.name):
        target = dst / child.name
        if child.is_dir():
            rel = child.relative_to(src)
            if rel in edat_rel_dirs:
                if target.is_symlink():
                    target.unlink()
                _stage_shadow_dlc_tree(
                    child,
                    target,
                    {r.relative_to(rel) for r in edat_rel_dirs if r != rel and r.parts[: len(rel.parts)] == rel.parts},
                )
            else:
                if target.is_symlink():
                    if target.resolve() == child.resolve():
                        continue
                    target.unlink()
                if not target.exists():
                    try:
                        os.symlink(child, target)
                    except OSError:
                        shutil.copytree(child, target, dirs_exist_ok=True)
        else:
            if target.is_symlink():
                if target.resolve() == child.resolve():
                    continue
                target.unlink()
            if not target.exists():
                try:
                    os.symlink(child, target)
                except OSError:
                    shutil.copy2(child, target)


def stage_dlc_dir_and_rifkeys(
    dlc_src: Path,
    dlc_dst: Path,
    exdata_dir: Path,
    rap_paths: list[Path],
    *,
    em: Emitter | None = None,
) -> int:
    """Stage optional DLC directory into dlc_dst and derive local <file>.edat.rifkey sidecars
    from the player's own 16-byte .rap files (never writing into an external dlc_src folder)."""
    import rap2rifkey

    src_real = dlc_src.resolve()
    dst_is_same_real = dlc_dst.exists() and not dlc_dst.is_symlink() and dlc_dst.resolve() == src_real

    # Discover all license-type-1/2 .edat files inside dlc_src.
    edat_entries: list[tuple[Path, str]] = []
    edat_rel_dirs: set[Path] = set()
    if src_real.is_dir():
        for p in sorted(src_real.rglob("*.edat")):
            if not p.is_file():
                continue
            npd = read_edat_npd_info(p)
            if not npd:
                continue
            lic, cid = npd
            if lic in (1, 2) and cid:
                rel = p.relative_to(src_real)
                edat_entries.append((rel, cid))
                cur = rel.parent
                while cur != Path(".") and cur != cur.parent:
                    edat_rel_dirs.add(cur)
                    cur = cur.parent

    # Stage dlc_dst: if dlc_dst is a symlink to an external RPCS3 DLC dir and we have
    # .edat files to pair with .rifkey sidecars, replace the top-level symlink with a
    # lightweight shadow directory so we never write .rifkey files into the user's RPCS3 tree.
    if not dst_is_same_real:
        need_stage = (not (dlc_dst / "USRDIR").is_dir()) or (dlc_dst.is_symlink() and bool(edat_entries))
        if need_stage:
            if em:
                em.emit("log", line=f"Staging optional DLC data ({dlc_dst.name}) from {dlc_src}...")
            dlc_dst.parent.mkdir(parents=True, exist_ok=True)
            if os.name == "nt":
                shutil.copytree(src_real, dlc_dst, dirs_exist_ok=True)
            else:
                if dlc_dst.is_symlink():
                    dlc_dst.unlink()
                if edat_entries:
                    _stage_shadow_dlc_tree(src_real, dlc_dst, edat_rel_dirs)
                elif not dlc_dst.exists():
                    try:
                        os.symlink(src_real, dlc_dst)
                    except OSError:
                        shutil.copytree(src_real, dlc_dst, dirs_exist_ok=True)

    # Index available 16-byte .rap files by Content ID (filename stem, case-insensitive).
    rap_by_cid: dict[str, Path] = {}
    cand_raps: list[Path] = list(rap_paths)
    if exdata_dir.is_dir():
        for p in sorted(exdata_dir.glob("*.rap")):
            cand_raps.append(p)
    for rp in cand_raps:
        try:
            if rp.is_file() and rp.stat().st_size == 16:
                rap_by_cid.setdefault(rp.stem.upper(), rp)
        except OSError:
            continue

    derived_count = 0
    for rel, cid in edat_entries:
        rap_path = rap_by_cid.get(cid.upper())
        if not rap_path:
            continue
        edat_in_dst = dlc_dst / rel
        if not edat_in_dst.exists():
            continue
        rif_path = Path(str(edat_in_dst) + ".rifkey")
        # Never write into an external directory via a directory symlink.
        if rif_path.parent.is_symlink():
            continue
        try:
            if not rif_path.is_symlink() and rif_path.is_file() and rif_path.stat().st_size == 16:
                continue
            rap_bytes = rap_path.read_bytes()
            if len(rap_bytes) != 16:
                continue
            rif_key = rap2rifkey.rap_to_rif(rap_bytes)
            if rif_path.is_symlink():
                rif_path.unlink()
            open_flags = os.O_CREAT | os.O_WRONLY | os.O_TRUNC | getattr(os, "O_NOFOLLOW", 0)
            fd = os.open(str(rif_path), open_flags, 0o600)
            try:
                os.write(fd, rif_key)
            finally:
                os.close(fd)
            derived_count += 1
        except (OSError, ValueError):
            continue
    return derived_count


def run_full_build(args: argparse.Namespace, em: Emitter) -> int:
    title_key = get_title_spec(getattr(args, "title", "acv"))["key"]
    spec = get_title_spec(title_key)
    exp_tid = spec["title_id"]
    upd_ver = spec["update_ver"]
    display_name = spec["display_name"]
    dlc_rap_name = spec["dlc_rap_name"]
    dlc_game_dir_name = spec["dlc_game_dir"]
    save_dir_name = spec["save_dir_name"]

    data_dir = Path(args.data_dir).resolve()
    title_dir = title_work_root(data_dir, title_key)
    src_root = Path(args.src_root).resolve() if args.src_root else ROOT
    ps3recomp_dir = Path(args.ps3recomp).resolve() if args.ps3recomp else (src_root / "ps3recomp")
    data_dir.mkdir(parents=True, exist_ok=True)
    title_dir.mkdir(parents=True, exist_ok=True)

    info = scan_environment(
        data_dir,
        src_root,
        vfs_root=args.vfs_root,
        eboot_path=args.eboot,
        firmware_dir=args.firmware,
        rpcs3_bin=args.rpcs3,
        clang_path=args.clang,
        title=title_key,
    )

    if not info["disc"]["ok"]:
        em.emit("error", message=f"{display_name} ({exp_tid}) disc folder not found", detail=info["disc"]["message"])
        return 1
    if not info["eboot"]["ok"]:
        em.emit("error", message=f"{exp_tid} v{upd_ver} EBOOT not found", detail=info["eboot"]["message"])
        return 1
    if not info["firmware"]["ok"]:
        em.emit("error", message="PS3 firmware modules (libsre + libspurs_jq) not found", detail=info["firmware"]["message"])
        return 1
    if not info["rpcs3"]["ok"]:
        em.emit("error", message="RPCS3 is required to decrypt your encrypted PS3 files", detail=info["rpcs3"]["message"])
        return 1
    if not info["compiler"]["ok"]:
        em.emit("error", message="Compiler (clang + lld) not found", detail=info["compiler"]["message"])
        return 1
    disk_ok, _disk_free, _disk_req, disk_msg = check_disk_space_preflight(title_dir, info)
    if not disk_ok:
        em.emit("error", message=f"Not enough free disk space to build {display_name}", detail=disk_msg)
        return 1

    total_steps = 7
    work = title_dir / "work"
    (work / "game").mkdir(parents=True, exist_ok=True)
    (work / "firmware").mkdir(parents=True, exist_ok=True)
    (title_dir / "gamedata" / "dev_hdd0").mkdir(parents=True, exist_ok=True)
    (title_dir / "gamedata" / "dev_hdd1").mkdir(parents=True, exist_ok=True)
    (title_dir / "gamedata" / "savedata").mkdir(parents=True, exist_ok=True)

    # Step 0: Extract ISO (if .iso/.dec.iso), Download/Install Update PKG (if needed), Decrypt & Stage inputs
    em.emit("step", index=0, total=total_steps, name="Preparing Game Files",
            detail=f"Preparing {exp_tid} game files, Update {upd_ver}, and PS3 firmware...")

    vfs_root_final = info["disc"]["path"] or ""
    if info["disc"].get("kind") == "iso":
        ps3_iso_mod = _load_ps3_iso_module(src_root)
        iso_src = Path(info["disc"]["path"])
        em.emit("log", line=f"Extracting PS3_GAME/ from decrypted ISO: {iso_src.name}...")
        t_iso = time.monotonic()
        last_iso_emit = 0.0

        def _iso_prog(done_b: int, total_b: int, cur_rel: str) -> None:
            nonlocal last_iso_emit
            now = time.monotonic()
            if now - last_iso_emit >= 0.25 or done_b >= total_b:
                last_iso_emit = now
                frac = min(1.0, done_b / float(max(1, total_b)))
                elapsed = max(0.05, now - t_iso)
                eta = (elapsed / frac - elapsed) if frac > 0.02 else None
                em.emit(
                    "progress",
                    fraction=frac * 0.50,
                    done=done_b,
                    total=total_b,
                    eta_s=eta,
                    label=f"Extracting ISO ({done_b / (1024**3):.2f} / {total_b / (1024**3):.2f} GB): {cur_rel}",
                )

        extracted_root = ps3_iso_mod.extract_ps3_game_from_iso(
            iso_src,
            title_dir / "gamedata",
            expected_title_id=exp_tid,
            progress_cb=_iso_prog,
        )
        vfs_root_final = str(extracted_root.resolve())
        em.emit("log", line=f"ISO extracted cleanly to {vfs_root_final}/PS3_GAME")

    eboot_bin_resolved = Path(info["eboot"]["bin_path"]) if info["eboot"]["bin_path"] else None
    patch_dir_resolved = Path(info["eboot"]["patch_game_dir"]) if info["eboot"]["patch_game_dir"] else None
    if info["eboot"]["status"] in ("auto_download", "pkg") or (
        info["eboot"]["status"] == "decrypted" and not patch_dir_resolved
    ):
        local_pkg = Path(info["eboot"]["pkg_path"]) if info["eboot"].get("pkg_path") else None
        pkg_eboot_bin, pkg_patch_dir = ensure_update_pkg(
            data_dir, src_root, ps3recomp_dir, em, local_pkg=local_pkg, title=title_key
        )
        patch_dir_resolved = pkg_patch_dir
        if not info["eboot"]["elf_path"]:
            eboot_bin_resolved = pkg_eboot_bin

    to_decrypt: list[Path] = []
    if not info["eboot"]["elf_path"] and eboot_bin_resolved:
        to_decrypt.append(eboot_bin_resolved)
    if not info["firmware"]["libsre_prx"] and info["firmware"]["libsre_sprx"]:
        to_decrypt.append(Path(info["firmware"]["libsre_sprx"]))
    if not info["firmware"]["libspurs_jq_prx"] and info["firmware"]["libspurs_jq_sprx"]:
        to_decrypt.append(Path(info["firmware"]["libspurs_jq_sprx"]))

    decrypted_map: dict[Path, Path] = {}
    unlock_root = title_dir / "setup" / "unlock"
    try:
        if to_decrypt:
            decrypted_map = decrypt_with_rpcs3(
                info["rpcs3"]["binary"],
                to_decrypt,
                unlock_root,
                em,
            )

        def stage_file(src: Path, dst: Path) -> None:
            dst.parent.mkdir(parents=True, exist_ok=True)
            if src.resolve() == dst.resolve():
                return
            if dst.is_file() and dst.stat().st_size == src.stat().st_size and sha256_file(dst) == sha256_file(src):
                return
            shutil.copy2(src, dst)

        eboot_elf_src = (
            Path(info["eboot"]["elf_path"])
            if info["eboot"]["elf_path"]
            else decrypted_map[eboot_bin_resolved]
        )
        libsre_src = (
            Path(info["firmware"]["libsre_prx"])
            if info["firmware"]["libsre_prx"]
            else decrypted_map[Path(info["firmware"]["libsre_sprx"])]
        )
        libspurs_jq_src = (
            Path(info["firmware"]["libspurs_jq_prx"])
            if info["firmware"]["libspurs_jq_prx"]
            else decrypted_map[Path(info["firmware"]["libspurs_jq_sprx"])]
        )

        eboot_elf = work / "game" / "EBOOT.elf"
        libsre_prx = work / "firmware" / "libsre.prx"
        libspurs_jq_prx = work / "firmware" / "libspurs_jq.prx"
        flash_mp3_pic_dst = work / "firmware" / "flashMP3.pic"
        stage_file(eboot_elf_src, eboot_elf)
        stage_file(libsre_src, libsre_prx)
        stage_file(libspurs_jq_src, libspurs_jq_prx)
        if info["firmware"].get("flash_mp3_pic"):
            stage_file(Path(info["firmware"]["flash_mp3_pic"]), flash_mp3_pic_dst)
        else:
            flash_mp3_pic_dst.unlink(missing_ok=True)
    finally:
        if to_decrypt and unlock_root.is_dir():
            for pat in (f"in_{os.getpid()}_*", f"rpcs3_cfg_{os.getpid()}"):
                for p in unlock_root.glob(pat):
                    shutil.rmtree(p, ignore_errors=True)

    # Verify exact SHA-256 of EBOOT.elf and firmware PRXs before lifting or offset extraction
    table = load_spu_table(src_root, title=title_key)
    exp_elf = table["inputs"]["eboot_elf"]
    got_sha = sha256_file(eboot_elf)
    if eboot_elf.stat().st_size != exp_elf["size"] or got_sha != exp_elf["sha256"].lower():
        raise RuntimeError(
            f"Decrypted EBOOT.elf hash mismatch!\n"
            f"Expected: {exp_elf['sha256']} ({exp_elf['size']} bytes)\n"
            f"Got:      {got_sha} ({eboot_elf.stat().st_size} bytes)\n"
            f"Make sure you are using US {exp_tid} Update {upd_ver}."
        )
    # Validate decrypted PS3 firmware PRXs structurally (works across official PS3 4.8x - 4.92+
    # without locking players to one specific firmware build's SHA-256; exports & jq_pm are
    # verified dynamically in Steps 2 and 3).
    fw_ver_str = detect_ps3_fw_version(
        Path(info["firmware"]["dev_flash"]) if info["firmware"].get("dev_flash") else None
    )
    for fw_label, fw_path, exp_key in (
        ("libsre.prx", libsre_prx, "libsre_prx"),
        ("libspurs_jq.prx", libspurs_jq_prx, "libspurs_jq_prx"),
    ):
        if not is_ps3_prx_elf(fw_path):
            raise RuntimeError(
                f"Decrypted {fw_label} is not a valid PS3 PPC64 PRX ELF ({fw_path.stat().st_size} bytes).\n"
                "Make sure you are using official PS3 system firmware installed in RPCS3."
            )
        got_fw_sha = sha256_file(fw_path)
        exp_fw = table["inputs"].get(exp_key) or {}
        same_ref = (
            bool(exp_fw)
            and fw_path.stat().st_size == exp_fw.get("size")
            and got_fw_sha == str(exp_fw.get("sha256", "")).lower()
        )
        ver_note = f"PS3 {fw_ver_str}, " if fw_ver_str else ""
        ref_note = "matches reference" if same_ref else "dynamic PRX verification"
        em.emit("log", line=f"Verified {fw_label} ({ver_note}{fw_path.stat().st_size} bytes, sha256={got_fw_sha[:12]}..., {ref_note}).")

    # Stage title update patch data (dev_hdd0/game/<TITLE_ID>) if found in RPCS3 and not already staged
    patch_dst = title_dir / "gamedata" / "dev_hdd0" / "game" / exp_tid
    if patch_dir_resolved:
        patch_src = patch_dir_resolved
        if patch_src.resolve() != patch_dst.resolve() and not (patch_dst / "USRDIR" / "bind" / "patch.bnd").is_file():
            em.emit("log", line=f"Staging v{upd_ver} patch data from {patch_src}...")
            patch_dst.parent.mkdir(parents=True, exist_ok=True)
            if os.name == "nt":
                shutil.copytree(patch_src, patch_dst, dirs_exist_ok=True)
            else:
                if patch_dst.is_symlink():
                    patch_dst.unlink()
                if not patch_dst.exists():
                    try:
                        os.symlink(patch_src, patch_dst)
                    except OSError:
                        # exFAT/FAT32/NTFS mounts disallow symlinks; copy patch cleanly.
                        shutil.copytree(patch_src, patch_dst, dirs_exist_ok=True)
                else:
                    shutil.copytree(patch_src, patch_dst, dirs_exist_ok=True)

    # Stage optional DLC .rap files into exdata/ and derive .rifkey sidecars for any
    # staged license-type-1/2 .edat files inside dlc_game_dir without mutating external RPCS3 dirs.
    exdata_dst = title_dir / "gamedata" / "exdata"
    staged_raps: list[Path] = []
    if info["extras"]["dlc_rap"]:
        rap_dst = exdata_dst / dlc_rap_name
        stage_file(Path(info["extras"]["dlc_rap"]), rap_dst)
        staged_raps.append(rap_dst)
    for extra_rap in info["extras"].get("dlc_raps") or []:
        rp = Path(extra_rap)
        rap_dst = exdata_dst / rp.name
        stage_file(rp, rap_dst)
        if rap_dst not in staged_raps:
            staged_raps.append(rap_dst)

    if dlc_game_dir_name and info["extras"].get("dlc_game_dir"):
        dlc_src = Path(info["extras"]["dlc_game_dir"])
        dlc_dst = title_dir / "gamedata" / "dev_hdd0" / "game" / dlc_game_dir_name
        derived = stage_dlc_dir_and_rifkeys(dlc_src, dlc_dst, exdata_dst, staged_raps, em=em)
        if derived > 0:
            em.emit("log", line=f"Derived {derived} local DLC .rifkey sidecar(s) in {dlc_game_dir_name}")

    # Optionally import RPCS3 save (never overwrites existing save; if default
    # already has GPROG.DAT, imports into a new named Independent profile instead of no-oping!)
    rpcs3_save_chosen = getattr(args, "rpcs3_save_path", None) or info["extras"]["rpcs3_save"]
    if args.import_save and rpcs3_save_chosen:
        sv_src = Path(rpcs3_save_chosen)
        if sv_src.is_dir() and (sv_src / save_dir_name / "GPROG.DAT").is_file():
            sv_src = sv_src / save_dir_name
        if (sv_src / "GPROG.DAT").is_file():
            src_gprog_sha = sha256_file(sv_src / "GPROG.DAT")
            sv_dst_default = title_dir / "gamedata" / "savedata" / save_dir_name
            dst_root: Path | None = None
            label_dst = ""
            if not (sv_dst_default / "GPROG.DAT").is_file():
                dst_root = title_dir / "gamedata" / "savedata"
                label_dst = "default save"
            else:
                uid_hint = sv_src.parent.parent.name if sv_src.parent.name == "savedata" else "import"
                uid_clean = "".join(ch for ch in uid_hint if ch.isalnum() or ch in ("_", "-"))[:16] or "import"
                prof_base = f"rpcs3_{uid_clean}"
                profs_root = title_dir / "gamedata" / "profiles"
                existing_match = ""
                if sha256_file(sv_dst_default / "GPROG.DAT") == src_gprog_sha:
                    existing_match = "default save"
                elif profs_root.is_dir():
                    for cand_p in sorted(profs_root.glob(f"{prof_base}*")):
                        cand_gp = cand_p / save_dir_name / "GPROG.DAT"
                        if cand_gp.is_file() and sha256_file(cand_gp) == src_gprog_sha:
                            existing_match = f"profile '{cand_p.name}'"
                            break
                if existing_match:
                    em.emit("log", line=f"RPCS3 save already matches {existing_match}; skipping duplicate import.")
                else:
                    dst_root = profs_root / prof_base
                    suffix = 2
                    while dst_root.exists():
                        dst_root = profs_root / f"{prof_base}_{suffix}"
                        suffix += 1
                    label_dst = f"profile '{dst_root.name}'"
            if dst_root is not None:
                em.emit("log", line=f"Importing RPCS3 save from {sv_src} -> {label_dst}...")
                shutil.copytree(sv_src, dst_root / save_dir_name, dirs_exist_ok=True)
                sib_prefixes = spec["save_sibling_prefixes"]
                for sib in sorted(sv_src.parent.iterdir()):
                    if not sib.is_dir() or sib.name == save_dir_name:
                        continue
                    nm = sib.name.upper()
                    if any(nm.startswith(pref) for pref in sib_prefixes):
                        dst_sib = dst_root / sib.name
                        if not dst_sib.exists():
                            shutil.copytree(sib, dst_sib, dirs_exist_ok=True)

    em.emit("progress", fraction=1.0, done=1, total=1, label="Inputs verified")

    # Step 1: Analyze & Lift PPU
    tools = ps3recomp_dir / "tools"
    jobs = recommended_jobs(args.jobs)
    lift_ppu_fp = compute_toolkit_fingerprint(src_root, ps3recomp_dir, mode="lift_ppu", title=title_key)
    lift_spu_fp = compute_toolkit_fingerprint(src_root, ps3recomp_dir, mode="lift_spu", title=title_key)
    prx_glue_script = src_root / "scripts" / "gen_prx_glue.py"
    prx_glue_sha = sha256_file(prx_glue_script)[:16] if prx_glue_script.is_file() else "none"
    loader_dir = work / "loader"
    recomp_dir = work / "recomp"
    loader_dir.mkdir(parents=True, exist_ok=True)
    recomp_dir.mkdir(parents=True, exist_ok=True)

    em.emit("step", index=1, total=total_steps, name="Lifting PPU Code",
            detail="Analyzing ELF and lifting PowerPC functions to C++...")
    ppu_stamp = work / ".lift_ppu.stamp"
    ppu_native_hooks = tuple(spec["ppu_native_hooks"])
    ppu_hooks_tag = ",".join(ppu_native_hooks)
    ppu_key = f"{title_key}:{got_sha}:{lift_ppu_fp}:hooks={ppu_hooks_tag}:chunk=150000"
    if not (recomp_dir / "ppu_recomp.h").is_file() or not ppu_stamp.is_file() or ppu_stamp.read_text(encoding="utf-8", errors="ignore").strip() != ppu_key:
        ppu_stamp.unlink(missing_ok=True)
        for stale in recomp_dir.glob("*.cpp"):
            stale.unlink(missing_ok=True)
        for stale in recomp_dir.glob("*.h"):
            stale.unlink(missing_ok=True)
        _run_logged(
            [sys.executable, "-B", str(tools / "ppu_loader.py"), str(eboot_elf), "-o", str(loader_dir)],
            title_dir, em, label="Running ppu_loader.py...",
        )
        em.emit("progress", fraction=0.2, done=1, total=5, label="Analyzing functions...")
        ppu_lift_cmd = [
            sys.executable, "-B", str(tools / "ppu_lifter.py"),
            str(eboot_elf),
            "--functions", str(loader_dir / "EBOOT.functions.json"),
            "--hle-stubs", str(loader_dir / "EBOOT.imports.json"),
            "--shadow-stack",
        ]
        for nh in ppu_native_hooks:
            ppu_lift_cmd.extend(["--native-hook", nh])
        ppu_lift_cmd.extend([
            "--chunk-lines", "150000",
            "--output", str(recomp_dir),
            "-j", str(jobs),
        ])
        _run_logged(ppu_lift_cmd, title_dir, em, label="Running ppu_lifter.py...")
        ppu_stamp.write_text(ppu_key, encoding="utf-8")
    else:
        em.emit("log", line="PPU lift cache up to date; skipping.")
    em.emit("progress", fraction=1.0, done=1, total=1, label="PPU lift complete")

    # Step 2: Lift firmware PRXs (libsre & libspurs_jq — needed before jq_pm extraction)
    em.emit("step", index=2, total=total_steps, name="Lifting Firmware Modules",
            detail="Lifting libsre.prx and libspurs_jq.prx...")
    prx_stamp = work / ".lift_prx.stamp"
    prx_key = f"{sha256_file(libsre_prx)}:{sha256_file(libspurs_jq_prx)}:{lift_ppu_fp}:{prx_glue_sha}"
    if (
        not (work / "gen" / "prx_glue.c").is_file()
        or not (work / "libsre" / "libsre_image.bin").is_file()
        or not (work / "libspurs_jq" / "libspurs_jq_image.bin").is_file()
        or not prx_stamp.is_file()
        or prx_stamp.read_text().strip() != prx_key
    ):
        prx_stamp.unlink(missing_ok=True)
        for idx_m, (mod, prx_p, base) in enumerate((
            ("libsre", libsre_prx, "0x30000000"),
            ("libspurs_jq", libspurs_jq_prx, "0x30200000"),
        )):
            mod_dir = work / mod
            lifted_dir = mod_dir / "lifted"
            if lifted_dir.exists():
                shutil.rmtree(lifted_dir)
            lifted_dir.mkdir(parents=True, exist_ok=True)
            _run_logged(
                [sys.executable, "-B", str(tools / "lift_prx.py"), str(prx_p), "--base", base, "-o", str(mod_dir)],
                title_dir, em, label=f"Extracting {mod}...",
            )
            validate_lifted_prx_exports(mod, mod_dir / f"{mod}_exports.json")
            toc = str(json.loads((mod_dir / f"{mod}_exports.json").read_text(encoding="utf-8"))["toc"])
            _run_logged(
                [
                    sys.executable, "-B", str(tools / "ppu_lifter.py"),
                    str(mod_dir / f"{mod}_image.bin"),
                    "--raw", "--base", base,
                    "--functions", str(mod_dir / f"{mod}_functions.json"),
                    "--symbol-prefix", f"{mod}_",
                    "--output", str(mod_dir / "lifted"),
                    "--toc", toc,
                ],
                title_dir, em, label=f"Lifting {mod}...",
            )
            em.emit("progress", fraction=0.4 * (idx_m + 1), done=idx_m + 1, total=3, label=f"Lifted {mod}")
        libsre_img_sz = (work / "libsre" / "libsre_image.bin").stat().st_size
        jq_img_sz = (work / "libspurs_jq" / "libspurs_jq_image.bin").stat().st_size
        libsre_bridge, jq_bridge = compute_prx_bridge_bases(libsre_img_sz, jq_img_sz)
        (work / "gen").mkdir(parents=True, exist_ok=True)
        _run_logged(
            [
                sys.executable, "-B", str(src_root / "scripts" / "gen_prx_glue.py"),
                "--out", str(work / "gen" / "prx_glue.c"),
                f"libsre={work / 'libsre'}:0x{libsre_bridge:08X}",
                f"libspurs_jq={work / 'libspurs_jq'}:0x{jq_bridge:08X}",
            ],
            title_dir, em, label="Generating prx_glue.c...",
        )
        prx_stamp.write_text(prx_key, encoding="utf-8")
    else:
        em.emit("log", line="Firmware PRX lift cache up to date; skipping.")
    em.emit("progress", fraction=1.0, done=1, total=1, label="Firmware lift complete")

    # Step 3: Lift SPU images, native hooks, and JobQueue/FMOD overlays
    em.emit("step", index=3, total=total_steps, name="Lifting SPU Programs",
            detail="Extracting and lifting SPU images, hooks, and JobQueue overlays...")
    spu_raw_dir = work / "spu"
    spu_lifted_dir = work / "spu-lifted"
    spu_jobs_dir = work / "spu-jobs"
    spu_raw_dir.mkdir(parents=True, exist_ok=True)
    spu_lifted_dir.mkdir(parents=True, exist_ok=True)
    spu_jobs_dir.mkdir(parents=True, exist_ok=True)

    spu_stamp = work / ".lift_spu.stamp"
    flash_mp3_sha = sha256_file(flash_mp3_pic_dst) if flash_mp3_pic_dst.is_file() else "none"
    spu_key = f"{title_key}:schema={OVEREDV_SPU_SCHEMA}:{got_sha}:{prx_key}:{lift_spu_fp}:{flash_mp3_sha}"
    if (
        not (spu_lifted_dir / "spu_workloads.c").is_file()
        or not (spu_lifted_dir / "jobmods_register.c").is_file()
        or not spu_stamp.is_file()
        or spu_stamp.read_text().strip() != spu_key
    ):
        spu_stamp.unlink(missing_ok=True)
        _run_logged(
            [sys.executable, "-B", str(tools / "extract_spu_images.py"), str(eboot_elf), "-o", str(spu_raw_dir)],
            title_dir, em, label="Extracting SPU images from EBOOT.elf...",
        )
        em.emit("progress", fraction=0.2, done=1, total=5, label="Computing FMOD SPU return targets...")
        fmod_elf_name = spec["spu_fmod_elf"]
        spu3_elf = spu_raw_dir / f"{fmod_elf_name}.elf"
        spu3_bytes = spu3_elf.read_bytes()
        spu3_exec_ranges: list[tuple[int, int]] = []
        if len(spu3_bytes) >= 52 and spu3_bytes[:4] == b"\x7fELF" and spu3_bytes[4] == 1 and spu3_bytes[5] == 2:
            e_phoff = struct.unpack_from(">I", spu3_bytes, 28)[0]
            e_phentsize, e_phnum = struct.unpack_from(">HH", spu3_bytes, 42)
            for i in range(e_phnum):
                off = e_phoff + i * e_phentsize
                if off + 32 <= len(spu3_bytes):
                    p_type, _p_off, p_vaddr, _p_pa, p_filesz, _p_memsz, p_flags, _p_al = struct.unpack_from(
                        ">8I", spu3_bytes, off
                    )
                    if p_type == 1 and (p_flags & 1) and p_filesz > 0:
                        spu3_exec_ranges.append((p_vaddr, p_vaddr + p_filesz))
        spu3_dis = subprocess.check_output(
            [sys.executable, "-B", str(tools / "spu_disasm.py"), str(spu3_elf)],
            stdin=subprocess.DEVNULL,
            text=True,
            creationflags=_WIN_NO_WINDOW,
        )
        spu3_rets = sorted({
            a
            for ln in spu3_dis.splitlines()
            for m in [re.match(r"^([0-9A-F]{8}):\s+[0-9A-F]{8}\s+(bisl|brsl|brasl|bisled)\b", ln, re.I)]
            if m
            for a in [int(m.group(1), 16) + 0x2F04]
            if not spu3_exec_ranges or any(lo <= a < hi for lo, hi in spu3_exec_ranges)
        })
        spu3_addrs = ",".join(f"0x{a:05X}" for a in spu3_rets)

        em.emit("progress", fraction=0.35, done=2, total=5, label="Lifting SPU workloads...")
        _run_logged(
            [
                sys.executable, "-B", str(tools / "build_spu_workloads.py"),
                "--images", str(spu_raw_dir),
                "--lifted", str(spu_lifted_dir),
                "--out", str(spu_lifted_dir / "spu_workloads.c"),
                "--register-fn", "acv_spu_register_all",
                "--constructor",
                "--title", spec["spu_workloads_title"],
                "--extra-funcs", f"{fmod_elf_name}={spu3_addrs}",
                "--relift",
            ],
            title_dir, em, label="Lifting SPU workloads...",
        )

        em.emit("progress", fraction=0.55, done=3, total=5, label="Applying native inflate & dispatcher SPU hooks...")
        inf_elf = spec["spu_inflate_elf"]
        _run_logged(
            [
                sys.executable, "-B", str(tools / "spu_lifter.py"),
                "--auto-functions",
                str(spu_raw_dir / f"{inf_elf}.elf"),
                "--symbol-prefix", f"{inf_elf}_",
                "--native-hook", spec["spu_inflate_hook"],
                "-o", str(spu_lifted_dir / inf_elf),
            ],
            title_dir, em, label="Applying zlib inflate SPU hook...",
        )
        disp_elf = spec["spu_disp_elf"]
        disp_cmd = [
            sys.executable, "-B", str(tools / "spu_lifter.py"),
            "--auto-functions",
            str(spu_raw_dir / f"{disp_elf}.elf"),
            "--regions",
            "--symbol-prefix", f"{disp_elf}_",
        ]
        for sw in spec["spu_disp_bi_switches"]:
            disp_cmd.extend(["--bi-switch", sw])
        for nh in spec["spu_disp_native_hooks"]:
            disp_cmd.extend(["--native-hook", nh])
        for nb in spec["spu_disp_native_blocks"]:
            disp_cmd.extend(["--native-block", nb])
        disp_cmd.extend(["-o", str(spu_lifted_dir / disp_elf)])
        _run_logged(
            disp_cmd,
            title_dir, em, label=f"Applying {title_key.upper()} graphics dispatcher SPU hooks...",
        )
        fmod_cmd = [
            sys.executable, "-B", str(tools / "spu_lifter.py"),
            "--auto-functions",
            str(spu3_elf),
            "--regions",
            "--symbol-prefix", f"{fmod_elf_name}_",
            "--extra-funcs", spu3_addrs,
        ]
        for fb in spec["spu_fmod_blocks"]:
            fmod_cmd.extend(["--native-block", fb])
        fmod_cmd.extend(["-o", str(spu_lifted_dir / fmod_elf_name)])
        _run_logged(
            fmod_cmd,
            title_dir, em, label="Optimizing FMOD SPU mixer with region gotos & native hooks...",
        )

        # Extract jq_pm.bin dynamically from relocated libspurs_jq_image.bin (works across PS3 4.8x-4.92+)
        jq_img = (work / "libspurs_jq" / "libspurs_jq_image.bin").read_bytes()
        jq_pm, jq_pm_exact = extract_jq_pm_from_image(jq_img, table, em, base=0x30200000)
        (spu_jobs_dir / "jq_pm.bin").write_bytes(jq_pm)
        jq_meta_out: dict[str, object] = {"base": "0xA00", "entry": "0xA00", "fp_bytes": 16384}
        if not jq_pm_exact:
            # Avoid injecting 4.88-specific extra_funcs if a different PS3 firmware modified jq_pm code
            jq_meta_out["extra_funcs"] = ""
        jobs_manifest: dict[str, object] = {
            "jq_pm": jq_meta_out,
            "_jq_overlays": table.get("overlays", []),
            "_jc_jobs": table.get("jc_jobs", []),
        }

        # Extract lifted MP3 SPU decoder overlay (fmod_msmp3) from PS3 firmware flashMP3.pic
        # so FMOD music & SFX decode natively on SPU instead of hitting the slow interpreter.
        fmod_bin_path = spu_jobs_dir / "fmod_msmp3.bin"
        fmod_lifted_dir = spu_lifted_dir / "fmod_msmp3"
        fmod_extracted = None
        if flash_mp3_pic_dst.is_file():
            fmod_extracted = extract_fmod_msmp3_from_flash(flash_mp3_pic_dst.read_bytes(), table, em)
        if fmod_extracted is not None:
            fmod_bytes, fmod_meta_out, fmod_exact = fmod_extracted
            fmod_bin_path.write_bytes(fmod_bytes)
            jobs_manifest["fmod_msmp3"] = fmod_meta_out
            em.emit(
                "log",
                line=f"Extracted fmod_msmp3 SPU decoder overlay from flashMP3.pic ({len(fmod_bytes)} bytes, exact={fmod_exact}).",
            )
        else:
            fmod_bin_path.unlink(missing_ok=True)
            if fmod_lifted_dir.exists():
                shutil.rmtree(fmod_lifted_dir, ignore_errors=True)
            if not flash_mp3_pic_dst.is_file():
                em.emit(
                    "log",
                    line="WARNING: dev_flash/sys/external/flashMP3.pic not found; MP3 audio will fall back to SPU interpreter.",
                )

        (spu_jobs_dir / "jobs.json").write_text(
            json.dumps(jobs_manifest) + "\n",
            encoding="utf-8",
        )

        em.emit("progress", fraction=0.75, done=4, total=5, label="Lifting JobQueue & FMOD overlays...")
        _run_logged(
            [
                sys.executable, "-B", str(src_root / "scripts" / "build_spu_jobs.py"),
                "--jobs", str(spu_jobs_dir),
                "--lifted", str(spu_lifted_dir),
                "--ps3recomp", str(ps3recomp_dir),
                "--eboot", str(eboot_elf),
            ],
            title_dir, em, label="Running build_spu_jobs.py...",
        )
        spu_stamp.write_text(spu_key, encoding="utf-8")
    else:
        em.emit("log", line="SPU lift cache up to date; skipping.")
    em.emit("progress", fraction=1.0, done=1, total=1, label="SPU lift complete")

    # Ensure local or shared portable LLVM compiler is present (<data_dir>/tools/llvm)
    comp = find_compiler(data_dir, explicit_clang=args.clang)
    if not comp["clang"] or not comp["lld"]:
        em.emit("step", index=4, total=total_steps, name="Compiling Game Module",
                detail="Downloading portable LLVM compiler (one-time)...")
        comp = ensure_compiler(data_dir, src_root, em, explicit_clang=args.clang)

    # Steps 4 & 5: Compile & Link freestanding game module
    game_mod = compile_freestanding_game_module(
        data_dir,
        src_root,
        ps3recomp_dir,
        comp["clang"],
        comp["lld"],
        jobs,
        em,
        step_index=4,
        total_steps=total_steps,
        title=title_key,
    )

    # Step 6: Save manifest & local paths config
    em.emit("step", index=6, total=total_steps, name="Finalizing Setup",
            detail="Writing local configuration and manifest...")
    env_kv = {
        "OVERED_TITLE": title_key,
        "PS3_VFS_ROOT": vfs_root_final,
        "ACV_EBOOT": str(eboot_elf),
        "PS3_GAME_MODULE": str(game_mod),
        "PS3_LIBSRE_IMAGE": str(work / "libsre" / "libsre_image.bin"),
        "PS3_LIBSPURS_JQ_IMAGE": str(work / "libspurs_jq" / "libspurs_jq_image.bin"),
        "PS3_NP_COMM_ID": "NPWR04749_00" if title_key == "acvd" else "NPWR03050_00",
        "PS3_NP_SERVICE_ID": "UP0700-BLUS31194_00" if title_key == "acvd" else "UP0700-BLUS30516_00",
        "PS3_NP_PRESENCE_TITLE": display_name,
    }
    local_df = title_dir / "gamedata" / "dev_flash"
    if info["firmware"]["dev_flash"]:
        src_df = Path(info["firmware"]["dev_flash"])
        src_mp3 = src_df / "sys" / "external" / "flashMP3.pic"
        if src_mp3.is_file():
            dst_mp3 = local_df / "sys" / "external" / "flashMP3.pic"
            dst_mp3.parent.mkdir(parents=True, exist_ok=True)
            if src_mp3.resolve() != dst_mp3.resolve():
                shutil.copy2(src_mp3, dst_mp3)
            src_ver = src_df / "vsh" / "etc" / "version.txt"
            if src_ver.is_file():
                dst_ver = local_df / "vsh" / "etc" / "version.txt"
                dst_ver.parent.mkdir(parents=True, exist_ok=True)
                if src_ver.resolve() != dst_ver.resolve():
                    shutil.copy2(src_ver, dst_ver)
            env_kv["PS3_DEV_FLASH"] = str(local_df)
        else:
            env_kv["PS3_DEV_FLASH"] = info["firmware"]["dev_flash"]
    if flash_mp3_pic_dst.is_file():
        dst_mp3 = local_df / "sys" / "external" / "flashMP3.pic"
        if not dst_mp3.is_file():
            dst_mp3.parent.mkdir(parents=True, exist_ok=True)
            if flash_mp3_pic_dst.resolve() != dst_mp3.resolve():
                shutil.copy2(flash_mp3_pic_dst, dst_mp3)
        if "PS3_DEV_FLASH" not in env_kv:
            env_kv["PS3_DEV_FLASH"] = str(local_df)
    if info["rpcs3"]["dirs"]:
        env_kv["RPCS3_DIR"] = info["rpcs3"]["dirs"][0]
    write_env_file(title_dir / "gamedata" / spec["paths_env_name"], env_kv)

    manifest = {
        "version": OVEREDV_MANIFEST_VERSION,
        "abi": OVEREDV_SPLIT_ABI,
        "spu_schema": OVEREDV_SPU_SCHEMA,
        "title": title_key,
        "title_id": exp_tid,
        "game_module": str(game_mod),
        "game_module_sha256": sha256_file(game_mod),
        "eboot_elf": str(eboot_elf),
        "vfs_root": vfs_root_final,
        "built_at": int(time.time()),
    }
    mf_path = title_dir / "build_manifest.json"
    mf_tmp = mf_path.with_suffix(".json.tmp")
    mf_tmp.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    _retry_replace(mf_tmp, mf_path)

    em.emit("progress", fraction=1.0, done=1, total=1, label=f"{display_name} is ready to play!")
    em.emit(
        "done",
        title=title_key,
        title_id=exp_tid,
        game_module=str(game_mod),
        data_dir=str(data_dir),
        title_dir=str(title_dir),
        eboot_elf=str(eboot_elf),
        vfs_root=vfs_root_final,
    )
    return 0


def default_data_dir() -> Path:
    if os.environ.get("OVEREDV_DATA_DIR"):
        return Path(os.environ["OVEREDV_DATA_DIR"])
    if os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or str(Path.home())
        return Path(base) / "OveredV"
    xdg = os.environ.get("XDG_DATA_HOME") or str(Path.home() / ".local" / "share")
    return Path(xdg) / "OveredV"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="OveredV automated setup & freestanding builder")
    ap.add_argument("--title", default="acv", choices=sorted(TITLE_SPECS.keys()),
                    help="target title to scan or build (acv = BLUS30516, acvd = BLUS31194)")
    ap.add_argument("--scan", action="store_true", help="auto-detect inputs and print status")
    ap.add_argument("--build", action="store_true", help="decrypt (if needed), lift, and compile the title game module")
    ap.add_argument("--compile-only", action="store_true",
                    help="compile freestanding game module from existing work/ lift in --data-dir")
    ap.add_argument("--ensure-compiler", action="store_true",
                    help="download and verify portable LLVM if no local clang/lld is available")
    ap.add_argument("--json", action="store_true", help="emit structured JSON-lines progress for GUI")
    ap.add_argument("--data-dir", default=str(default_data_dir()), help="persistent OveredV data directory")
    ap.add_argument("--src-root", default=str(ROOT), help="OveredV source/scripts root")
    ap.add_argument("--ps3recomp", default=None, help="path to ps3recomp SDK headers & tools")
    ap.add_argument("--vfs-root", default=None, help="explicit path to disc dump (parent of PS3_GAME) or decrypted ISO")
    ap.add_argument("--eboot", default=None, help="explicit path to update EBOOT.BIN, EBOOT.elf, or .pkg")
    ap.add_argument("--firmware", default=None, help="explicit path to PS3 dev_flash or folder with libsre/libspurs_jq")
    ap.add_argument("--rpcs3", default=None, help="explicit path to RPCS3 executable or AppImage")
    ap.add_argument("--clang", default=None, help="explicit path to clang / clang-cl")
    ap.add_argument("--jobs", type=int, default=0, help="parallel compile jobs (0 = auto RAM-aware)")
    ap.add_argument("--import-save", action="store_true", help="import RPCS3 save if present")
    ap.add_argument("--rpcs3-save-path", default=None, help="explicit RPCS3 savedata directory path to import")
    args = ap.parse_args(argv)

    title_key = get_title_spec(args.title)["key"]
    data_dir = Path(args.data_dir).resolve()
    title_dir = title_work_root(data_dir, title_key)
    src_root = Path(args.src_root).resolve()
    ps3recomp_dir = Path(args.ps3recomp).resolve() if args.ps3recomp else (src_root / "ps3recomp")
    write_log = bool(args.build or args.compile_only or args.ensure_compiler)
    log_path = (title_dir / "setup" / "build.log") if write_log else None
    em = Emitter(json_mode=args.json, log_path=log_path)

    try:
        if args.ensure_compiler:
            with DataDirLock(data_dir):
                comp = ensure_compiler(data_dir, src_root, em, explicit_clang=args.clang)
            print(json.dumps(comp, indent=2))
            return 0

        if args.compile_only:
            with DataDirLock(data_dir):
                comp = ensure_compiler(data_dir, src_root, em, explicit_clang=args.clang)
                mod = compile_freestanding_game_module(
                    data_dir, src_root, ps3recomp_dir, comp["clang"], comp["lld"],
                    recommended_jobs(args.jobs), em, step_index=0, total_steps=2,
                    title=title_key,
                )
            em.emit("done", title=title_key, game_module=str(mod), data_dir=str(data_dir), title_dir=str(title_dir))
            return 0

        if args.build:
            with DataDirLock(data_dir):
                return run_full_build(args, em)

        # Default: --scan
        info = scan_environment(
            data_dir, src_root,
            vfs_root=args.vfs_root,
            eboot_path=args.eboot,
            firmware_dir=args.firmware,
            rpcs3_bin=args.rpcs3,
            clang_path=args.clang,
            title=title_key,
        )
        if args.json:
            sys.stdout.write(json.dumps({"type": "scan", **info}, ensure_ascii=True) + "\n")
            sys.stdout.flush()
        else:
            print(json.dumps(info, indent=2))
        return 0
    except Exception as e:
        raw = str(e).strip() or e.__class__.__name__
        lines = [ln for ln in raw.splitlines() if ln.strip()]
        msg = lines[0] if lines else raw
        detail = "\n".join(lines[1:]) if len(lines) > 1 else ""
        em.emit(
            "error",
            message=msg,
            detail=detail,
            log_path=str(log_path) if log_path else "",
        )
        return 1
    finally:
        em.close()


if __name__ == "__main__":
    sys.exit(main())
