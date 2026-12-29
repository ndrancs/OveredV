#!/usr/bin/env bash
# Build the all-in-one clean-room OveredV Linux AppImage (OveredV-x86_64.AppImage).
#
# Architecture (Soulbrandt-style split host + graphical setup wizard + game wrapper):
#   - usr/bin/OveredV        : clean-room split host binary (ZERO copyrighted game code)
#   - usr/bin/overedv-setup  : native ACV-themed SDL2 graphical Setup & Recompiler Wizard
#   - usr/lib/               : bundled non-base shared libs (vkd3d, glslang, SPIRV, SDL2/SDL3)
#   - usr/share/overedv/     : clean-room Python lifters, headers, and freestanding module glue
#
# First launch opens the graphical Setup Wizard, verifies the player's own Armored Core V
# (BLUS30516 v01.03) files, lifts & compiles a freestanding local overedv_game.so on the
# player's machine, and launches straight into the game. Every launch after that boots
# directly into OveredV (pass --setup to re-open the wizard).
#
# Usage:
#   ./scripts/build_appimage.sh [--out OveredV-x86_64.AppImage] [--host-build work/build_host]
#                               [--rebuild] [--icon path.png] [--no-download] [--appdir-only]
set -euo pipefail

DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$DIR/OveredV-x86_64.AppImage"
HOST_BUILD="$DIR/work/build_host"
APPDIR="$DIR/work/AppDir"
CUSTOM_ICON=""
REBUILD=0
NO_DOWNLOAD=0
APPDIR_ONLY=0
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

while [ $# -gt 0 ]; do
    case "$1" in
        --out)
            [ $# -ge 2 ] || { echo "ERROR: --out requires a path" >&2; exit 2; }
            OUT="$2"; shift 2 ;;
        --host-build)
            [ $# -ge 2 ] || { echo "ERROR: --host-build requires a directory" >&2; exit 2; }
            HOST_BUILD="$2"; shift 2 ;;
        --appdir)
            [ $# -ge 2 ] || { echo "ERROR: --appdir requires a path" >&2; exit 2; }
            APPDIR="$2"; shift 2 ;;
        --icon)
            [ $# -ge 2 ] || { echo "ERROR: --icon requires a PNG path" >&2; exit 2; }
            CUSTOM_ICON="$2"; shift 2 ;;
        --rebuild)
            REBUILD=1; shift ;;
        --no-download)
            NO_DOWNLOAD=1; shift ;;
        --appdir-only)
            APPDIR_ONLY=1; shift ;;
        -h|--help)
            sed -n '2,18p' "$0"; exit 0 ;;
        *)
            echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
    esac
done

# Auto-build clean-room split host + native graphical setup wizard when missing,
# not configured in split mode, or --rebuild is passed.
HOST_BIN="$HOST_BUILD/OveredV"
SETUP_BIN="$HOST_BUILD/overedv-setup"
CACHE_FILE="$HOST_BUILD/CMakeCache.txt"
SPLIT_CONFIRMED=0
if [ -f "$CACHE_FILE" ] \
    && grep -qx "OVEREDV_SPLIT:BOOL=ON" "$CACHE_FILE" \
    && grep -qx "PS3RECOMP_GAME_SPLIT:BOOL=ON" "$CACHE_FILE" \
    && grep -qx "PS3RECOMP_FFMPEG_RUNTIME:BOOL=ON" "$CACHE_FILE"; then
    SPLIT_CONFIRMED=1
fi
if [ "$REBUILD" = "1" ] || [ "$SPLIT_CONFIRMED" != "1" ] || [ ! -x "$HOST_BIN" ] || [ ! -x "$SETUP_BIN" ]; then
    echo "==> Building clean-room split host & setup wizard in $HOST_BUILD"
    cmake -S "$DIR/port" -B "$HOST_BUILD" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER="${CC:-clang}" \
        -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
        -DPS3RECOMP_DIR="$DIR/ps3recomp" \
        -DOVEREDV_SPLIT=ON \
        -DPS3RECOMP_RSX_D3D12_VKD3D=ON \
        -DPS3RECOMP_RSX_VULKAN=ON \
        -DPS3RECOMP_FFMPEG_RUNTIME=ON
    cmake --build "$HOST_BUILD" --target OveredV overedv-setup -j "$JOBS"
fi

if [ ! -f "$CACHE_FILE" ] \
    || ! grep -qx "OVEREDV_SPLIT:BOOL=ON" "$CACHE_FILE" \
    || ! grep -qx "PS3RECOMP_GAME_SPLIT:BOOL=ON" "$CACHE_FILE" \
    || ! grep -qx "PS3RECOMP_FFMPEG_RUNTIME:BOOL=ON" "$CACHE_FILE"; then
    echo "ERROR: Refusing to package $HOST_BUILD: CMakeCache.txt must confirm OVEREDV_SPLIT=ON, PS3RECOMP_GAME_SPLIT=ON, and PS3RECOMP_FFMPEG_RUNTIME=ON." >&2
    exit 1
fi

if [ ! -x "$HOST_BIN" ] || [ ! -x "$SETUP_BIN" ]; then
    echo "ERROR: Expected split binaries not found: $HOST_BIN / $SETUP_BIN" >&2
    exit 1
fi

# Validate staging and output paths so --appdir can never delete an unrelated
# directory (e.g. repo root or $HOME) and in-repo outputs stay strictly in
# gitignored paths.
python3 -B - "$DIR" "$HOST_BUILD" "$APPDIR" "$OUT" "$APPDIR_ONLY" <<'PY'
import os, sys
from pathlib import Path

repo = Path(os.path.realpath(sys.argv[1]))
host_b = Path(os.path.realpath(sys.argv[2]))
appdir = Path(os.path.realpath(sys.argv[3]))
out_p = Path(os.path.realpath(sys.argv[4]))
appdir_only = sys.argv[5] == "1"
home = Path(os.path.realpath(os.path.expanduser("~")))

def is_same_or_inside(child: Path, parent: Path) -> bool:
    try:
        child.relative_to(parent)
        return True
    except ValueError:
        return False

if appdir in (Path("/"), home, repo) or is_same_or_inside(repo, appdir) or is_same_or_inside(host_b, appdir):
    sys.exit(f"ERROR: Refusing unsafe --appdir path: {appdir}")

if is_same_or_inside(appdir, repo):
    allowed_stage = (
        is_same_or_inside(appdir, repo / "work")
        or is_same_or_inside(appdir, repo / "build")
        or appdir == repo / "AppDir"
    )
    if not allowed_stage:
        sys.exit(
            f"ERROR: In-repo --appdir '{appdir}' must be inside work/, build/, or AppDir/ "
            "(all gitignored)."
        )

if appdir.exists():
    if appdir.is_symlink() or not appdir.is_dir():
        sys.exit(f"ERROR: Refusing to overwrite non-directory/symlink --appdir: {appdir}")
    marker = appdir / ".overedv-appdir-marker"
    entries = list(appdir.iterdir())
    if entries and not marker.is_file():
        sys.exit(
            f"ERROR: Refusing to delete non-empty directory without OveredV staging marker: {appdir}\n"
            "Pass a new/empty directory or remove it manually first."
        )

if not appdir_only:
    if is_same_or_inside(out_p, repo):
        allowed_out = (
            out_p.name.endswith(".AppImage")
            or is_same_or_inside(out_p, repo / "work")
            or is_same_or_inside(out_p, repo / "build")
        )
        if not allowed_out:
            sys.exit(
                f"ERROR: In-repo --out '{out_p}' must end in .AppImage or live under work/ or build/ "
                "(gitignored)."
            )
    if out_p.exists() and out_p.is_dir():
        sys.exit(f"ERROR: --out points to a directory: {out_p}")
PY

rm -rf "$APPDIR"
mkdir -p \
    "$APPDIR/usr/bin" \
    "$APPDIR/usr/lib" \
    "$APPDIR/usr/share/overedv/scripts" \
    "$APPDIR/usr/share/overedv/port" \
    "$APPDIR/usr/share/overedv/port/titles/acvd" \
    "$APPDIR/usr/share/overedv/ps3recomp"
printf 'OveredV AppDir staging marker\n' > "$APPDIR/.overedv-appdir-marker"

echo "==> Staging clean-room OveredV host, Setup Wizard, and recompiler toolkit"
install -m 0755 "$HOST_BIN" "$APPDIR/usr/bin/OveredV"
install -m 0755 "$SETUP_BIN" "$APPDIR/usr/bin/overedv-setup"

# Stage clean-room Python scripts & manifests
for f in overedv_builder.py ps3_iso.py acv_setup.py build_spu_jobs.py gen_prx_glue.py rap2rifkey.py spu_table.json acvd_spu_table.json toolchain.json; do
    install -m 0644 "$DIR/scripts/$f" "$APPDIR/usr/share/overedv/scripts/$f"
done

# Stage project & bundled third-party licenses
mkdir -p "$APPDIR/usr/share/licenses/overedv"
for f in LICENSE THIRD_PARTY_NOTICES.md; do
    if [ -f "$DIR/$f" ]; then
        install -m 0644 "$DIR/$f" "$APPDIR/usr/share/licenses/overedv/$f"
    fi
done
stage_lic() {
    local dst="$APPDIR/usr/share/licenses/$1"
    shift
    local copied=0
    local f
    for f in "$@"; do
        if [ -f "$f" ]; then
            mkdir -p "$dst"
            install -m 0644 "$f" "$dst/$(basename "$f")"
            copied=1
        fi
    done
    return 0
}
stage_lic ps3recomp "$DIR/ps3recomp/LICENSE"
stage_lic at3_standalone "$DIR/ps3recomp/third_party/at3_standalone/COPYING.LGPLv2.1" "$DIR/ps3recomp/third_party/at3_standalone/README.txt"
stage_lic mbedtls "$DIR/ps3recomp/third_party/mbedtls/LICENSE" "$DIR/ps3recomp/third_party/mbedtls/README.txt"
stage_lic monocypher "$DIR/ps3recomp/third_party/monocypher/LICENCE.md" "$DIR/ps3recomp/third_party/monocypher/README.txt"
stage_lic smaa "$DIR/ps3recomp/third_party/smaa/LICENSE.txt" "$DIR/ps3recomp/third_party/smaa/README.txt"
stage_lic volk "$DIR/ps3recomp/third_party/volk/LICENSE.md" "$DIR/ps3recomp/third_party/volk/README.txt"
if [ -n "${OVEREDV_BUNDLE_LICENSES_DIRS:-}" ]; then
    IFS=':' read -r -a _lic_dirs <<< "$OVEREDV_BUNDLE_LICENSES_DIRS"
    for _ld in "${_lic_dirs[@]}"; do
        if [ -d "$_ld" ]; then
            cp -r "$_ld" "$APPDIR/usr/share/licenses/"
        fi
    done
fi

# Stage clean-room freestanding game-module glue & PPU/SPU/Edge hooks
for f in overedv_version.h acv_game_calls.h acv_game_module.cpp acv_spu_hooks.c acv_edge_hooks.c acv_ppu_hooks.c; do
    install -m 0644 "$DIR/port/$f" "$APPDIR/usr/share/overedv/port/$f"
done
for f in acvd_spu_hooks.c acvd_edge_hooks.c acvd_ppu_hooks.c; do
    install -m 0644 "$DIR/port/titles/acvd/$f" "$APPDIR/usr/share/overedv/port/titles/acvd/$f"
done

# Stage clean-room ps3recomp lifters, freestanding headers, and module runtime C sources
python3 -B - "$DIR/ps3recomp" "$APPDIR/usr/share/overedv/ps3recomp" <<'PY'
import shutil, sys
from pathlib import Path

src = Path(sys.argv[1])
dst = Path(sys.argv[2])

def copy_rel(rel: Path):
    target = dst / rel
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src / rel, target)

# 1. Lifter & extractor Python tools (skip tests, __pycache__, scratch logs)
for p in sorted((src / "tools").rglob("*.py")):
    rel = p.relative_to(src)
    parts = rel.parts
    if "__pycache__" in parts or any(part in ("regress", "harness", "compare", "ghidra", "rpcs3_probe") for part in parts):
        continue
    if p.name.startswith("test_"):
        continue
    copy_rel(rel)
for extra in ("tools/nid_from_protos.json",):
    if (src / extra).is_file():
        copy_rel(Path(extra))

# 2. All clean-room public & runtime headers (skip tests/)
for base_dir in ("include", "runtime"):
    for p in sorted((src / base_dir).rglob("*.h")):
        rel = p.relative_to(src)
        if "tests" in rel.parts:
            continue
        copy_rel(rel)

# 3. Freestanding module C sources & Windows kernel32 .def
for rel_s in ("runtime/ppu/game_module.c", "runtime/ppu/game_libc.c", "runtime/ppu/game_libc_kernel32.def"):
    if (src / rel_s).is_file():
        copy_rel(Path(rel_s))
PY

# Bundle non-system-base shared libraries (vkd3d, glslang, SPIRV-Tools, SDL2/SDL3)
bundle_lib() {
    local src="$1"
    local soname="$2"
    if [ ! -r "$src" ]; then
        echo "ERROR: Required shared library not readable: $soname ($src)" >&2
        exit 1
    fi
    local real
    real="$(readlink -f "$src")"
    if [ ! -r "$real" ]; then
        echo "ERROR: Resolved shared library not readable: $soname ($real)" >&2
        exit 1
    fi
    if [ ! -e "$APPDIR/usr/lib/$soname" ]; then
        cp -L "$real" "$APPDIR/usr/lib/$soname"
        chmod 0755 "$APPDIR/usr/lib/$soname"
        echo "  + bundled $soname ($(du -h "$APPDIR/usr/lib/$soname" | cut -f1))"
    fi
}

is_bundle_candidate() {
    case "$1" in
        libvkd3d*.so*|libglslang*.so*|libSPIRV*.so*|libSDL2*.so*|libSDL3*.so*)
            return 0 ;;
        *)
            return 1 ;;
    esac
}

echo "==> Bundling non-base shared libraries"
LDD_OUT="$(ldd "$HOST_BIN"; printf '\n'; ldd "$SETUP_BIN")"
PARSED_LIBS="$(python3 -B - "$LDD_OUT" <<'PY'
import re, sys
text = sys.argv[1]
missing = []
seen = set()
rows = []
for raw in text.splitlines():
    line = raw.strip()
    if not line:
        continue
    if "=>" in line:
        left, right = line.split("=>", 1)
        soname = left.strip()
        right = right.strip()
        if right.startswith("not found"):
            missing.append(soname)
            continue
        m = re.match(r"^(.*?)\s+\(0x[0-9a-fA-F]+\)$", right)
        path = m.group(1).strip() if m else right
        if soname and path and soname not in seen:
            seen.add(soname)
            rows.append((soname, path))
if missing:
    sys.exit("ERROR: Unresolved shared libraries reported by ldd: " + ", ".join(sorted(set(missing))))
for s, p in rows:
    print(f"{s}\t{p}")
PY
)"
while IFS=$'\t' read -r soname libpath; do
    if [ -n "$soname" ] && is_bundle_candidate "$soname"; then
        bundle_lib "$libpath" "$soname"
    fi
done <<< "$PARSED_LIBS"

# Arch/CachyOS ships sdl2-compat, where libSDL2-2.0.so.0 dlopens libSDL3.so.0 at runtime.
if [ -r "$APPDIR/usr/lib/libSDL2-2.0.so.0" ] && LC_ALL=C grep -aq "libSDL3\.so\.0" "$APPDIR/usr/lib/libSDL2-2.0.so.0"; then
    sdl3_src=""
    if command -v ldconfig >/dev/null 2>&1; then
        sdl3_src="$(ldconfig -p 2>/dev/null | awk '!found && /libSDL3\.so\.0[[:space:]]/ && /x86-64/ {sub(/^.*=>[[:space:]]*/, ""); print; found=1}')"
    fi
    if [ -z "$sdl3_src" ] || [ ! -r "$sdl3_src" ]; then
        for cand in /usr/lib/libSDL3.so.0 /usr/lib64/libSDL3.so.0 /usr/lib/x86_64-linux-gnu/libSDL3.so.0; do
            if [ -r "$cand" ]; then
                sdl3_src="$cand"
                break
            fi
        done
    fi
    if [ -z "$sdl3_src" ] || [ ! -r "$sdl3_src" ]; then
        echo "ERROR: Bundled libSDL2-2.0.so.0 (sdl2-compat) requires libSDL3.so.0, but libSDL3.so.0 could not be found." >&2
        exit 1
    fi
    bundle_lib "$sdl3_src" "libSDL3.so.0"
fi

# Optional: bundle standalone MPEG-2-only FFmpeg libraries when provided (e.g. from release CI)
if [ -n "${OVEREDV_BUNDLE_FFMPEG_DIR:-}" ] && [ -d "$OVEREDV_BUNDLE_FFMPEG_DIR" ]; then
    for ffso in "$OVEREDV_BUNDLE_FFMPEG_DIR"/libavcodec.so.* "$OVEREDV_BUNDLE_FFMPEG_DIR"/libavutil.so.*; do
        if [ -r "$ffso" ] && [ ! -L "$ffso" ]; then
            soname="$(readelf -d "$ffso" 2>/dev/null | awk '/SONAME/ {gsub(/[\[\]]/, "", $5); print $5; exit}')"
            if [ -n "$soname" ]; then
                bundle_lib "$ffso" "$soname"
            fi
        fi
    done
fi

# Report host glibc ABI floor
if command -v readelf >/dev/null 2>&1; then
    MAX_GLIBC="$(python3 -B - "$APPDIR/usr/bin/OveredV" "$APPDIR/usr/bin/overedv-setup" "$APPDIR/usr/lib" <<'PY'
import re, subprocess, sys
from pathlib import Path

files = [Path(sys.argv[1]), Path(sys.argv[2])] + sorted(Path(sys.argv[3]).glob("*.so*"))
best = None
for f in files:
    if not f.is_file():
        continue
    out = subprocess.run(["readelf", "-V", str(f)], capture_output=True, text=True).stdout
    for m in re.finditer(r"GLIBC_(\d+)\.(\d+)(?:\.(\d+))?", out):
        ver = (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0))
        if best is None or ver > best:
            best = ver
if best is not None:
    print(f"GLIBC_{best[0]}.{best[1]}" + (f".{best[2]}" if best[2] else ""))
PY
)"
    if [ -n "$MAX_GLIBC" ]; then
        echo "  i host ABI floor: $MAX_GLIBC (build on oldest target distro/container for older glibc systems)"
    fi
    if [ -r "$APPDIR/usr/lib/libSDL2-2.0.so.0" ]; then
        SDL2_NEEDED="$(readelf -d "$APPDIR/usr/lib/libSDL2-2.0.so.0" 2>/dev/null | awk '/\(NEEDED\)/ {gsub(/[\[\]]/, "", $5); printf "%s ", $5}')"
        echo "  i bundled libSDL2-2.0.so.0 DT_NEEDED: ${SDL2_NEEDED:-<none>}"
    fi
fi

# Clean-room integrity check: guarantee zero game/firmware binaries or monolithic lifted code in AppDir
python3 -B - "$APPDIR" <<'PY'
import re, subprocess, sys
from pathlib import Path

appdir = Path(sys.argv[1])
forbidden_ext = {".elf", ".bin", ".prx", ".sprx", ".rap", ".sfo", ".edat", ".sdat", ".o", ".obj"}
for p in appdir.rglob("*"):
    if not p.is_file():
        continue
    name = p.name.lower()
    if name.startswith(("overedv_game.", "overedvd_game.")) or name == ".git":
        sys.exit(f"ERROR: Clean-room violation in AppDir: {p}")
    if p.suffix.lower() in forbidden_ext:
        sys.exit(f"ERROR: Unexpected binary/game artifact in AppDir: {p}")

# Verify OveredV binary is a clean-room split host (NOT a monolithic lifted game executable)
host_bin = appdir / "usr" / "bin" / "OveredV"
size_mb = host_bin.stat().st_size / (1024 * 1024)
if size_mb > 32.0:
    sys.exit(f"ERROR: Clean-room violation: OveredV binary is {size_mb:.1f} MB (looks monolithic, not split host)")
sym_out = ""
for cmd in (["nm", "-C", "--defined-only", str(host_bin)], ["readelf", "-sW", str(host_bin)]):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if r.returncode == 0 and r.stdout:
            sym_out = r.stdout
            break
    except FileNotFoundError:
        continue
if sym_out:
    if re.search(r"(?:^|\s)(func_[0-9A-Fa-f]{8}|libsre_function_table|libspurs_jq_function_table|spu_0000_at_)", sym_out):
        sys.exit("ERROR: Clean-room violation: OveredV binary contains lifted PPU/PRX/SPU symbols!")
    if "ps3_game_title_fn" not in sym_out and "ps3_game_load" not in sym_out:
        sys.exit("ERROR: OveredV binary is missing split-host loader symbols (ps3_game_title_fn / ps3_game_load)")
PY

if [ -n "$CUSTOM_ICON" ]; then
    echo "==> Staging custom icon from $CUSTOM_ICON"
    if [ ! -r "$CUSTOM_ICON" ]; then
        echo "ERROR: --icon file not readable: $CUSTOM_ICON" >&2
        exit 1
    fi
    cp "$CUSTOM_ICON" "$APPDIR/overedv.png"
else
    echo "==> Generating stark white ACV 'V' 256x256 icon"
    python3 -B - "$APPDIR/overedv.png" <<'PY'
import struct, sys, zlib

out_path = sys.argv[1]
W = H = 256
px = bytearray(W * H * 4)

# Crisp, minimalist geometric Armored Core V "V" silhouette on pure matte black
# (clean-room vector polygon, 4x4 supersampled anti-aliasing, razor-sharp apex).
V_POLY = [
    (28.0,  28.0),   # top-left outer
    (66.0,  28.0),   # top-left inner
    (128.0, 153.0),  # sharp inner apex
    (190.0, 28.0),   # top-right inner
    (228.0, 28.0),   # top-right outer
    (128.0, 228.0),  # razor-sharp outer apex
]

def point_in_poly(x: float, y: float, poly: list[tuple[float, float]]) -> bool:
    inside = False
    n = len(poly)
    j = n - 1
    for i in range(n):
        xi, yi = poly[i]
        xj, yj = poly[j]
        if ((yi > y) != (yj > y)) and (x < (xj - xi) * (y - yi) / (yj - yi) + xi):
            inside = not inside
        j = i
    return inside

# 4x4 stratified supersampling grid for razor-sharp diagonals
OFFS = (0.125, 0.375, 0.625, 0.875)

for y in range(H):
    # Pure matte black background (#000000)
    bg_r = bg_g = bg_b = 0

    # Crisp flat ACV silver-white (#EDEDED top -> #DFDFDF bottom)
    t_v = max(0.0, min(1.0, (y - 28.0) / (228.0 - 28.0)))
    fg_r = fg_g = fg_b = int(round(238.0 - 14.0 * t_v))

    row_off = y * W * 4
    for x in range(W):
        hits = 0
        if 26 <= x <= 230 and 26 <= y <= 230:
            for sy in OFFS:
                py = y + sy
                for sx in OFFS:
                    if point_in_poly(x + sx, py, V_POLY):
                        hits += 1
        i = row_off + x * 4
        if hits == 0:
            px[i] = bg_r; px[i + 1] = bg_g; px[i + 2] = bg_b; px[i + 3] = 255
        elif hits == 16:
            px[i] = fg_r; px[i + 1] = fg_g; px[i + 2] = fg_b; px[i + 3] = 255
        else:
            cov = hits / 16.0
            ic = 1.0 - cov
            px[i]     = int(round(fg_r * cov + bg_r * ic))
            px[i + 1] = int(round(fg_g * cov + bg_g * ic))
            px[i + 2] = int(round(fg_b * cov + bg_b * ic))
            px[i + 3] = 255

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

raw_rows = b"".join(b"\x00" + bytes(px[y * W * 4:(y + 1) * W * 4]) for y in range(H))
ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw_rows, 9)) + chunk(b"IEND", b"")
with open(out_path, "wb") as f:
    f.write(png)
PY
fi
cp "$APPDIR/overedv.png" "$APPDIR/.DirIcon"
mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
cp "$APPDIR/overedv.png" "$APPDIR/usr/share/icons/hicolor/256x256/apps/overedv.png"

cat > "$APPDIR/OveredV.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=OveredV
GenericName=Armored Core V & Verdict Day Static Recompilation
Comment=All-in-one setup wizard and native PC static recompilation of Armored Core V (BLUS30516 v01.03) & Verdict Day (BLUS31194 v01.02)
Exec=OveredV
Icon=overedv
Categories=Game;ActionGame;
StartupWMClass=OveredV
Terminal=false
EOF

if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$APPDIR/OveredV.desktop"
fi

cat > "$APPDIR/AppRun" <<'EOF'
#!/usr/bin/env bash
# OveredV All-in-One AppImage Entrypoint (Setup Wizard + Recompiler + Game Wrapper).
#
# - First launch (or --setup): opens the native graphical Setup & Recompiler Wizard,
#   which locates/verifies your BLUS30516 v01.03 files, builds a local freestanding
#   overedv_game.so, and immediately boots OveredV when you click LAUNCH OVEREDV.
# - Subsequent launches: skips setup and boots straight into Armored Core V.
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
ORIG_PWD="$PWD"

# Preserve X11 authority path before portable <AppImage>.home overrides HOME.
if [ -z "${XAUTHORITY:-}" ] && [ -n "${HOME:-}" ] && [ -r "$HOME/.Xauthority" ]; then
    export XAUTHORITY="$HOME/.Xauthority"
fi

# Keep floating-point formatting/parsing locale-independent across all distros.
export LC_NUMERIC=C

# Help standalone/portable Python HTTPS find the host distro CA bundle on
# Fedora/RHEL, openSUSE, Debian/Ubuntu, Arch, and NixOS.
if [ -z "${SSL_CERT_FILE:-}" ]; then
    for _ca in \
        "${NIX_SSL_CERT_FILE:-}" \
        /etc/ssl/certs/ca-certificates.crt \
        /etc/pki/tls/certs/ca-bundle.crt \
        /etc/ssl/ca-bundle.pem \
        /etc/ssl/cert.pem; do
        if [ -n "$_ca" ] && [ -r "$_ca" ]; then
            export SSL_CERT_FILE="$_ca"
            break
        fi
    done
fi

# Consume launcher flags before collecting GAME_ARGS (never pass them after EBOOT).
PORTABLE_CLI=0
SAFE_MODE_CLI=0
ROLLBACK_CLI=0
UNINSTALL_CLI=0
_FILTERED_ARGS=()
for _arg in "$@"; do
    if [ "$_arg" = "--portable" ]; then PORTABLE_CLI=1
    elif [ "$_arg" = "--safe-mode" ]; then SAFE_MODE_CLI=1
    elif [ "$_arg" = "--rollback" ]; then ROLLBACK_CLI=1
    else
        if [ "$_arg" = "--uninstall" ]; then UNINSTALL_CLI=1; fi
        _FILTERED_ARGS+=("$_arg")
    fi
done
set -- "${_FILTERED_ARGS[@]}"
if [ "$SAFE_MODE_CLI" = 1 ]; then
    export OVEREDV_SAFE_MODE=1
fi
APPIMAGE_HOME=""
if [ -n "${APPIMAGE:-}" ]; then
    APPIMAGE_REAL="$(readlink -f "$APPIMAGE" 2>/dev/null || printf '%s' "$APPIMAGE")"
    HOST_DIR="$(dirname "$APPIMAGE_REAL")"
    if [ -d "${APPIMAGE_REAL}.home" ]; then APPIMAGE_HOME="${APPIMAGE_REAL}.home"; fi
else
    HOST_DIR="$HERE"
fi
if [ "$ROLLBACK_CLI" = 1 ]; then
    if [ -n "${APPIMAGE_REAL:-}" ] && [ -f "${APPIMAGE_REAL}.old" ] && [ ! -L "${APPIMAGE_REAL}.old" ]; then
        if mv -f -- "${APPIMAGE_REAL}.old" "$APPIMAGE_REAL"; then
            chmod 0755 "$APPIMAGE_REAL" 2>/dev/null || true
            echo "OveredV: restored previous AppImage ($APPIMAGE_REAL). Re-launch OveredV to run the rolled-back build."
            exit 0
        fi
        echo "ERROR: Could not restore ${APPIMAGE_REAL}.old -> $APPIMAGE_REAL" >&2
        exit 1
    fi
    echo "ERROR: No previous AppImage backup (.old) found to roll back." >&2
    exit 1
fi
# portable.txt never rewrites HOME: preserve host X11/Pulse/XDG behavior.
ORIG_HOME="${APPIMAGE_ORIGINAL_HOME:-$HOME}"
STANDARD_DATA="${XDG_DATA_HOME:-$ORIG_HOME/.local/share}/OveredV"
CUSTOM_PTR_FILE="${XDG_CONFIG_HOME:-$ORIG_HOME/.config}/OveredV/data_dir_override.txt"
CUSTOM_DATA=""
if [ -f "$CUSTOM_PTR_FILE" ] && [ ! -L "$CUSTOM_PTR_FILE" ]; then
    IFS= read -r _raw_custom < "$CUSTOM_PTR_FILE" || _raw_custom=""
    _raw_custom="${_raw_custom%$'\r'}"
    # Trim leading/trailing whitespace and trailing slashes to match acv_maintenance.h
    _raw_custom="${_raw_custom#"${_raw_custom%%[![:space:]]*}"}"
    _raw_custom="${_raw_custom%"${_raw_custom##*[![:space:]]}"}"
    while [ "${#_raw_custom}" -gt 1 ] && [ "${_raw_custom%/}" != "$_raw_custom" ]; do
        _raw_custom="${_raw_custom%/}"
    done
    case "$_raw_custom" in
        /*)
            if [ ! -L "$_raw_custom" ]; then
                case "$_raw_custom" in
                    /|/home|/usr|/etc|/var|/tmp|/run|"$HOME"|"$ORIG_HOME") ;;
                    *) CUSTOM_DATA="$_raw_custom" ;;
                esac
            fi
            ;;
    esac
fi
PORTABLE_MODE=standard
export OVEREDV_PORTABLE_FALLBACK="${OVEREDV_PORTABLE_FALLBACK:-0}"
if [ -n "${OVEREDV_DATA_DIR:-}" ]; then
    DATA_BASE="$OVEREDV_DATA_DIR"
    PORTABLE_MODE="${OVEREDV_PORTABLE_MODE:-standard}"
elif [ "$PORTABLE_CLI" = 1 ]; then
    DATA_BASE="$HOST_DIR"; PORTABLE_MODE=cli
elif [ -f "$HOST_DIR/portable.txt" ]; then
    DATA_BASE="$HOST_DIR"; PORTABLE_MODE=portable_txt
elif [ -n "$APPIMAGE_HOME" ]; then
    PORTABLE_MODE=appimage_home
    if [ -f "$APPIMAGE_HOME/overedv_game.so" ] || [ -d "$APPIMAGE_HOME/gamedata" ]; then
        DATA_BASE="$APPIMAGE_HOME"
    else
        DATA_BASE="$APPIMAGE_HOME/OveredV"
    fi
elif [ -f "$HOST_DIR/overedv_game.so" ] || [ -f "$HOST_DIR/gamedata/acv_paths.env" ] || [ -f "$HOST_DIR/acvd/overedvd_game.so" ] || [ -f "$HOST_DIR/acvd/gamedata/acvd_paths.env" ]; then
    DATA_BASE="$HOST_DIR"; PORTABLE_MODE=legacy_sibling
elif [ -n "$CUSTOM_DATA" ]; then
    if mkdir -p "$CUSTOM_DATA" 2>/dev/null; then
        _probe="$(mktemp "$CUSTOM_DATA/.overedv-probe.XXXXXXXX" 2>/dev/null)" || _probe=""
        if [ -n "$_probe" ] && rm -f -- "$_probe"; then
            DATA_BASE="$CUSTOM_DATA"; PORTABLE_MODE=custom
        else
            [ -z "$_probe" ] || rm -f -- "$_probe"
            DATA_BASE="$STANDARD_DATA"; PORTABLE_MODE=standard
            export OVEREDV_PORTABLE_FALLBACK=1
        fi
    else
        DATA_BASE="$STANDARD_DATA"; PORTABLE_MODE=standard
        export OVEREDV_PORTABLE_FALLBACK=1
    fi
else
    DATA_BASE="$STANDARD_DATA"
fi
if [ -z "${OVEREDV_DATA_DIR:-}" ] && [ "$PORTABLE_MODE" != standard ] && [ "$PORTABLE_MODE" != custom ]; then
    # mktemp uses exclusive creation, never a predictable symlink-following probe.
    if [ "$PORTABLE_MODE" = appimage_home ]; then
        _probe_dir="$APPIMAGE_HOME"
        [ ! -d "$DATA_BASE" ] || _probe_dir="$DATA_BASE"
        _probe="$(mktemp "$_probe_dir/.overedv-probe.XXXXXXXX" 2>/dev/null)" || _probe=""
        if [ -z "$_probe" ] || ! rm -f -- "$_probe"; then
            [ -z "$_probe" ] || rm -f -- "$_probe"
            DATA_BASE="$STANDARD_DATA"; PORTABLE_MODE=standard
            export OVEREDV_PORTABLE_FALLBACK=1
        else
            export APPIMAGE_ORIGINAL_HOME="${APPIMAGE_ORIGINAL_HOME:-$HOME}"
            export HOME="$APPIMAGE_HOME"
        fi
    else
        _probe="$(mktemp "$HOST_DIR/.overedv-probe.XXXXXXXX" 2>/dev/null)" || _probe=""
        if [ -z "$_probe" ] || ! rm -f -- "$_probe"; then
            [ -z "$_probe" ] || rm -f -- "$_probe"
            DATA_BASE="$STANDARD_DATA"; PORTABLE_MODE=standard
            export OVEREDV_PORTABLE_FALLBACK=1
        fi
    fi
fi
if ! mkdir -p "$DATA_BASE" 2>/dev/null; then
    echo "ERROR: Could not create data directory: $DATA_BASE" >&2
    exit 1
fi
DATA_BASE="$(cd "$DATA_BASE" && pwd -P)" || {
    echo "ERROR: Could not resolve data directory: $DATA_BASE" >&2
    exit 1
}

export OVEREDV_DATA_DIR="$DATA_BASE"
export OVEREDV_APP_DIR="$HOST_DIR"
export OVEREDV_PORTABLE_MODE="$PORTABLE_MODE"
export OVEREDV_LOG_PATH="$DATA_BASE/overedv.log"
export OVEREDV_PREV_LOG_PATH="$DATA_BASE/overedv.prev.log"
if [ -z "${OVEREDV_HAS_ORIG_LD_LIBRARY_PATH+x}" ]; then
    export OVEREDV_HAS_ORIG_LD_LIBRARY_PATH="${LD_LIBRARY_PATH+1}"
    export OVEREDV_ORIG_LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
fi
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PYTHONDONTWRITEBYTECODE=1

FORCE_SETUP=0
LEGACY_SETUP=0
SETUP_EXTRA_ARGS=()
GAME_ARGS=()
if [ "$UNINSTALL_CLI" = 1 ]; then
    exec "$HERE/usr/bin/overedv-setup" \
        --src-root "$HERE/usr/share/overedv" \
        --ps3recomp "$HERE/usr/share/overedv/ps3recomp" \
        --data-dir "$DATA_BASE" \
        "$@"
elif [ $# -gt 0 ] && [ "$1" = "--legacy-setup" ]; then
    LEGACY_SETUP=1
    shift
    SETUP_EXTRA_ARGS=("$@")
elif [ $# -gt 0 ] && { [ "$1" = "--setup" ] || [ "$1" = "--reconfigure" ]; }; then
    FORCE_SETUP=1
    shift
    SETUP_EXTRA_ARGS=("$@")
    for _arg in "${SETUP_EXTRA_ARGS[@]}"; do
        case "$_arg" in
            --screenshot|--mock-state|-h|--help)
                LEGACY_SETUP=1
                ;;
        esac
    done
else
    GAME_ARGS=("$@")
fi

resolve_game_paths() {
    IS_ACVD_REQ=0
    case "${OVERED_TITLE:-}" in
        acvd|ACVD|vd|VD|BLUS31194|blus31194) IS_ACVD_REQ=1 ;;
    esac
    if [ "$IS_ACVD_REQ" = "1" ]; then
        TITLE_BASE="$DATA_BASE/acvd"
        TITLE_HOST="$HOST_DIR/acvd"
        TITLE_PWD="$ORIG_PWD/acvd"
        MOD_STEM="overedvd_game.so"
        ENV_FILE="acvd_paths.env"
    else
        TITLE_BASE="$DATA_BASE"
        TITLE_HOST="$HOST_DIR"
        TITLE_PWD="$ORIG_PWD"
        MOD_STEM="overedv_game.so"
        ENV_FILE="acv_paths.env"
    fi
    DATA_DIR="$TITLE_BASE/gamedata"
    # Re-source generated local paths for the requested title
    if [ -r "$DATA_DIR/$ENV_FILE" ]; then
        # shellcheck disable=SC1090
        . "$DATA_DIR/$ENV_FILE"
    elif [ -r "$TITLE_HOST/gamedata/$ENV_FILE" ]; then
        # shellcheck disable=SC1090
        . "$TITLE_HOST/gamedata/$ENV_FILE"
    fi

    # 1. Freestanding game module (overedv_game.so / overedvd_game.so)
    GAME_MOD="${PS3_GAME_MODULE:-}"
    if [ -z "$GAME_MOD" ] || [ ! -r "$GAME_MOD" ]; then
        for cand in \
            "$TITLE_BASE/$MOD_STEM" \
            "$TITLE_HOST/$MOD_STEM" \
            "$TITLE_PWD/$MOD_STEM"; do
            if [ -n "$cand" ] && [ -r "$cand" ]; then
                GAME_MOD="$cand"
                break
            fi
        done
    fi

    # 2. Decrypted title EBOOT.elf
    EBOOT="${ACV_EBOOT:-}"
    if [ -z "$EBOOT" ] || [ ! -r "$EBOOT" ]; then
        for cand in \
            "$TITLE_BASE/work/game/EBOOT.elf" \
            "$TITLE_HOST/work/game/EBOOT.elf" \
            "$TITLE_HOST/EBOOT.elf" \
            "$DATA_DIR/EBOOT.elf" \
            "$TITLE_PWD/work/game/EBOOT.elf"; do
            if [ -n "$cand" ] && [ -r "$cand" ]; then
                EBOOT="$cand"
                break
            fi
        done
    fi

    # 3. Auto-discover RPCS3 config dir (standard, XDG, Flatpak, Steam Deck / EmuDeck)
    if [ -z "${RPCS3_DIR:-}" ]; then
        MEDIA_ROOT="/run/media"
        for cand in \
            "${XDG_CONFIG_HOME:-$HOME/.config}/rpcs3" \
            "$HOME/.config/rpcs3" \
            "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3" \
            "$HOME/Emulation/storage/rpcs3" \
            "$MEDIA_ROOT"/*/Emulation/storage/rpcs3 \
            "$MEDIA_ROOT"/*/*/Emulation/storage/rpcs3 \
            /media/*/Emulation/storage/rpcs3 \
            /media/*/*/Emulation/storage/rpcs3; do
            if [ -d "$cand" ]; then
                RPCS3_DIR="$cand"
                break
            fi
        done
    fi

    # 4. PS3_VFS_ROOT (parent dir of PS3_GAME/)
    if [ -z "${PS3_VFS_ROOT:-}" ] || [ ! -d "${PS3_VFS_ROOT}/PS3_GAME" ]; then
        if [ "$IS_ACVD_REQ" = "1" ]; then
            _VFS_CANDS=(
                "$DATA_DIR"
                "$TITLE_HOST/gamedata"
                "$TITLE_HOST/game"
                "$TITLE_HOST"
                "$TITLE_PWD/gamedata"
                "${RPCS3_DIR:+$RPCS3_DIR/games/Armored Core Verdict Day}"
                "${RPCS3_DIR:+$RPCS3_DIR/games/BLUS31194}"
                "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/disc/BLUS31194}"
            )
        else
            _VFS_CANDS=(
                "$DATA_DIR"
                "$TITLE_HOST/gamedata"
                "$TITLE_HOST/game"
                "$TITLE_HOST"
                "$TITLE_PWD/gamedata"
                "${RPCS3_DIR:+$RPCS3_DIR/games/Armored Core V}"
                "${RPCS3_DIR:+$RPCS3_DIR/games/BLUS30516}"
                "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/disc/BLUS30516}"
            )
        fi
        for cand in "${_VFS_CANDS[@]}"; do
            if [ -n "$cand" ] && [ -d "$cand/PS3_GAME" ]; then
                PS3_VFS_ROOT="$cand"
                break
            fi
        done
    fi

    # 5. Relocated firmware PRX images (libsre_image.bin & libspurs_jq_image.bin)
    if [ -z "${PS3_LIBSRE_IMAGE:-}" ] || [ ! -r "${PS3_LIBSRE_IMAGE}" ]; then
        for cand in \
            "$TITLE_BASE/work/libsre/libsre_image.bin" \
            "$TITLE_HOST/work/libsre/libsre_image.bin"; do
            if [ -r "$cand" ]; then
                PS3_LIBSRE_IMAGE="$cand"
                break
            fi
        done
    fi
    if [ -z "${PS3_LIBSPURS_JQ_IMAGE:-}" ] || [ ! -r "${PS3_LIBSPURS_JQ_IMAGE}" ]; then
        for cand in \
            "$TITLE_BASE/work/libspurs_jq/libspurs_jq_image.bin" \
            "$TITLE_HOST/work/libspurs_jq/libspurs_jq_image.bin"; do
            if [ -r "$cand" ]; then
                PS3_LIBSPURS_JQ_IMAGE="$cand"
                break
            fi
        done
    fi

    # 6. Optional PS3_DEV_FLASH (auto-staging extracted PS3UPDAT.PUP flashMP3.pic when present)
    if [ ! -r "$DATA_DIR/dev_flash/sys/external/flashMP3.pic" ]; then
        for _mp3_src in \
            "$TITLE_BASE/work/firmware/flashMP3.pic" \
            "$DATA_BASE/work/firmware/flashMP3.pic" \
            "$DATA_BASE/gamedata/dev_flash/sys/external/flashMP3.pic" \
            "$TITLE_HOST/work/firmware/flashMP3.pic"; do
            if [ -f "$_mp3_src" ] && [ ! -L "$_mp3_src" ]; then
                mkdir -p "$DATA_DIR/dev_flash/sys/external" 2>/dev/null && \
                    cp -f "$_mp3_src" "$DATA_DIR/dev_flash/sys/external/flashMP3.pic" 2>/dev/null || true
                break
            fi
        done
    fi
    if [ -z "${PS3_DEV_FLASH:-}" ] || [ ! -d "${PS3_DEV_FLASH}" ]; then
        for cand in \
            "$DATA_DIR/dev_flash" \
            "$DATA_BASE/gamedata/dev_flash" \
            "$HOST_DIR/gamedata/dev_flash" \
            "${RPCS3_DIR:+$RPCS3_DIR/dev_flash}"; do
            if [ -n "$cand" ] && [ -d "$cand" ]; then
                PS3_DEV_FLASH="$cand"
                break
            fi
        done
    fi
}

is_ready_to_play() {
    [ -n "${GAME_MOD:-}" ] && [ -r "$GAME_MOD" ] \
        && [ -n "${EBOOT:-}" ] && [ -r "$EBOOT" ] \
        && [ -n "${PS3_VFS_ROOT:-}" ] && [ -d "$PS3_VFS_ROOT/PS3_GAME" ] \
        && [ -n "${PS3_LIBSRE_IMAGE:-}" ] && [ -r "$PS3_LIBSRE_IMAGE" ] \
        && [ -n "${PS3_LIBSPURS_JQ_IMAGE:-}" ] && [ -r "$PS3_LIBSPURS_JQ_IMAGE" ] || return 1
    # If built by Setup Wizard, verify manifest matches current ABI & SPU schema (e.g. lifted fmod_msmp3).
    local mf
    mf="$(dirname "$GAME_MOD")/build_manifest.json"
    if [ -r "$mf" ]; then
        grep -Eq '"abi"[[:space:]]*:[[:space:]]*4(,|\}|[[:space:]]|$)' "$mf" || return 1
        grep -Eq '"spu_schema"[[:space:]]*:[[:space:]]*6(,|\}|[[:space:]]|$)' "$mf" || return 1
        if [ "$IS_ACVD_REQ" = "1" ]; then
            grep -Eq '"title_id"[[:space:]]*:[[:space:]]*"BLUS31194"' "$mf" || return 1
        elif grep -Eq '"title_id"[[:space:]]*:' "$mf"; then
            grep -Eq '"title_id"[[:space:]]*:[[:space:]]*"BLUS30516"' "$mf" || return 1
        fi
    fi
    return 0
}

resolve_game_paths

export OVEREDV_SRC_ROOT="$HERE/usr/share/overedv"
export OVEREDV_PS3RECOMP_DIR="$HERE/usr/share/overedv/ps3recomp"

if [ "$LEGACY_SETUP" = "1" ]; then
    "$HERE/usr/bin/overedv-setup" \
        --src-root "$HERE/usr/share/overedv" \
        --ps3recomp "$HERE/usr/share/overedv/ps3recomp" \
        --data-dir "$DATA_BASE" \
        "${SETUP_EXTRA_ARGS[@]}"
    SETUP_RC=$?
    if [ "$SETUP_RC" -ne 42 ]; then
        exit "$SETUP_RC"
    fi
    resolve_game_paths
    if ! is_ready_to_play; then
        echo "ERROR: Setup finished but required game files are still missing in $DATA_BASE." >&2
        exit 1
    fi
fi

EXPLICIT_ELF_ARG=0
_SKIP_NEXT_VAL=0
for _ga in "${GAME_ARGS[@]}"; do
    if [ "$_SKIP_NEXT_VAL" = "1" ]; then
        _SKIP_NEXT_VAL=0
        continue
    fi
    case "$_ga" in
        --psnr|--rpcn|--username|--world|--world-pubkey|--profile|--title|--data-dir)
            _SKIP_NEXT_VAL=1 ;;
        -*) ;;
        *) EXPLICIT_ELF_ARG=1; break ;;
    esac
done
DIRECT_BOOT=0
if [ "$FORCE_SETUP" != "1" ] && { [ "${PS3_NO_USER_INPUT:-0}" != "0" ] || [ "$EXPLICIT_ELF_ARG" = "1" ]; }; then
    DIRECT_BOOT=1
fi

SETUP_DEFERRED=0
if [ "$DIRECT_BOOT" != "1" ] || ! is_ready_to_play; then
    SETUP_DEFERRED=1
    export OVEREDV_SETUP_ONLY=1
    if [ "$FORCE_SETUP" = "1" ]; then
        export OVEREDV_OPEN_SETUP=1
    fi
fi

if ! cd "$DATA_BASE"; then
    echo "ERROR: Failed to enter data directory: $DATA_BASE" >&2
    exit 1
fi

if [ "$SETUP_DEFERRED" != "1" ]; then
    if [ -n "${GAME_MOD:-}" ]; then export PS3_GAME_MODULE="$GAME_MOD"; fi
    if [ -n "${PS3_LIBSRE_IMAGE:-}" ]; then export PS3_LIBSRE_IMAGE; fi
    if [ -n "${PS3_LIBSPURS_JQ_IMAGE:-}" ]; then export PS3_LIBSPURS_JQ_IMAGE; fi
    if [ -n "${PS3_VFS_ROOT:-}" ]; then export PS3_VFS_ROOT; fi
    export PS3_HDD0_ROOT="${PS3_HDD0_ROOT:-$DATA_DIR/dev_hdd0}"
    export PS3_HDD1_ROOT="${PS3_HDD1_ROOT:-$DATA_DIR/dev_hdd1}"
    export ACV_DEFAULT_SAVEDATA_ROOT="${ACV_DEFAULT_SAVEDATA_ROOT:-$DATA_BASE/gamedata/savedata}"
    export PS3_SAVEDATA_ROOT="${PS3_SAVEDATA_ROOT:-$DATA_DIR/savedata}"
    if [ "$IS_ACVD_REQ" = "1" ]; then
        export PS3_NP_COMM_ID="${PS3_NP_COMM_ID:-NPWR04749_00}"
        export PS3_NP_SERVICE_ID="${PS3_NP_SERVICE_ID:-UP0700-BLUS31194_00}"
        export PS3_NP_PRESENCE_TITLE="${PS3_NP_PRESENCE_TITLE:-Armored Core: Verdict Day}"
        export PS3_TITLE="${PS3_TITLE:-OveredV - Armored Core: Verdict Day [ALPHA]}"
        export SPURS_ROUND_NOTIFY_SKIP="${SPURS_ROUND_NOTIFY_SKIP-48859180,01E28F80,01E29000,01E29080}"
        export PS3_SHADER_CACHE="${PS3_SHADER_CACHE:-$TITLE_BASE/shader_cache}"
    else
        export PS3_NP_COMM_ID="${PS3_NP_COMM_ID:-NPWR03050_00}"
        export PS3_NP_SERVICE_ID="${PS3_NP_SERVICE_ID:-UP0700-BLUS30516_00}"
        export PS3_NP_PRESENCE_TITLE="${PS3_NP_PRESENCE_TITLE:-Armored Core V}"
        export PS3_TITLE="${PS3_TITLE:-OveredV - Armored Core V}"
        export SPURS_ROUND_NOTIFY_SKIP="${SPURS_ROUND_NOTIFY_SKIP-40459180,01D7A980,01D7AA00}"
        export PS3_SHADER_CACHE="${PS3_SHADER_CACHE:-$DATA_BASE/shader_cache}"
    fi
else
    # Deferred multi-title Hub: let the Hub select ACV or ACVD before loading any game module.
    unset PS3_GAME_MODULE ACV_EBOOT PS3_VFS_ROOT PS3_LIBSRE_IMAGE PS3_LIBSPURS_JQ_IMAGE \
          PS3_HDD0_ROOT PS3_HDD1_ROOT PS3_SAVEDATA_ROOT SPURS_ROUND_NOTIFY_SKIP
    export PS3_TITLE="${PS3_TITLE:-OveredV}"
    export PS3_SHADER_CACHE="${PS3_SHADER_CACHE:-$DATA_BASE/shader_cache}"
fi
if [ -n "${PS3_DEV_FLASH:-}" ]; then
    export PS3_DEV_FLASH
fi

# Required shared runtime settings
export PS3_VERBOSE="${PS3_VERBOSE-0}"
export SPU_INTERP_UNLIFTED=1
export AUDIO_LAG_BLOCKS="${AUDIO_LAG_BLOCKS-2}"
export YDKJ_NO_REENTRY_ISO=1
export SPURS_PM_SONY_ABI=1
export SPURS_PM_YIELD_AFTER=64
export SPURS_BOOST_MULTI_SPUS="${SPURS_BOOST_MULTI_SPUS-4}"
export GCM_JUMP_PARK_WAIT_MS="${GCM_JUMP_PARK_WAIT_MS-3000}"
export RSX_WRITE_COLOR_MAX_LOCAL_PX="${RSX_WRITE_COLOR_MAX_LOCAL_PX-65536}"
export LIBSRE_LLE=1
export LIBSRE_LLE_ONLY=0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F

# Optional ACV DLC license (.rap -> PS3_RIF_KEY; never applied to ACVD)
if [ "$IS_ACVD_REQ" != "1" ]; then
    if [ -n "${PS3_RIF_KEY:-}" ]; then
        export PS3_RIF_KEY
    else
        RAP=""
        for cand in \
            "$DATA_BASE/gamedata/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
            "$DATA_BASE/gamedata/dev_hdd0/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
            "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap}"; do
            if [ -n "$cand" ] && [ -r "$cand" ]; then
                RAP="$cand"
                break
            fi
        done
        PY_BIN=""
        if [ -x "$DATA_BASE/tools/python/bin/python3" ]; then
            PY_BIN="$DATA_BASE/tools/python/bin/python3"
        elif command -v python3 >/dev/null 2>&1; then
            PY_BIN="python3"
        fi
        if [ -n "$RAP" ] && [ -n "$PY_BIN" ]; then
            if _rif="$("$PY_BIN" -B "$HERE/usr/share/overedv/scripts/rap2rifkey.py" "$RAP" --hex 2>/dev/null)" && [ -n "$_rif" ]; then
                export PS3_RIF_KEY="$_rif"
            fi
        fi
    fi
fi

mkdir -p "$DATA_BASE/gamedata/dev_hdd1" "$DATA_BASE/gamedata/savedata"
if [ -n "${PS3_HDD1_ROOT:-}" ]; then mkdir -p "$PS3_HDD1_ROOT"; fi
if [ -n "${PS3_SAVEDATA_ROOT:-}" ]; then mkdir -p "$PS3_SAVEDATA_ROOT"; fi
if [ -n "$PS3_SHADER_CACHE" ] && [ "$PS3_SHADER_CACHE" != "0" ]; then
    mkdir -p "$PS3_SHADER_CACHE"
fi
# Capture session output to overedv.log when launched from a desktop icon,
# file manager, or Steam (non-TTY stdout). Set OVEREDV_STDOUT=1 to keep stdout.
# Best-effort only: never abort launch if disk is full or log cannot rotate.
if [ ! -t 1 ] && [ -z "${OVEREDV_STDOUT:-}" ]; then
    if [ ! -L "$OVEREDV_LOG_PATH" ] && [ ! -L "$OVEREDV_PREV_LOG_PATH" ]; then
        if [ "${ACV_INTERNAL_REEXEC:-0}" = 1 ]; then
            exec >>"$OVEREDV_LOG_PATH" 2>&1 || true
        else
            if [ -f "$OVEREDV_LOG_PATH" ]; then
                mv -f -- "$OVEREDV_LOG_PATH" "$OVEREDV_PREV_LOG_PATH" 2>/dev/null || true
                if [ -f "$OVEREDV_PREV_LOG_PATH" ]; then
                    _psz="$(wc -c <"$OVEREDV_PREV_LOG_PATH" 2>/dev/null || echo 0)"
                    if [ "${_psz:-0}" -gt 8388608 ] 2>/dev/null; then
                        _log_tmp="$(mktemp "$DATA_BASE/.overedv-log.XXXXXXXX" 2>/dev/null)" || _log_tmp=""
                        if [ -n "$_log_tmp" ]; then
                            if tail -c 8388608 -- "$OVEREDV_PREV_LOG_PATH" >"$_log_tmp" 2>/dev/null; then
                                mv -f -- "$_log_tmp" "$OVEREDV_PREV_LOG_PATH" 2>/dev/null || rm -f -- "$_log_tmp"
                            else
                                rm -f -- "$_log_tmp"
                            fi
                        fi
                    fi
                fi
            fi
            exec >"$OVEREDV_LOG_PATH" 2>&1 || true
        fi
    fi
fi
if [ "$SETUP_DEFERRED" = "1" ] || [ "$EXPLICIT_ELF_ARG" = "1" ] || [ -z "${EBOOT:-}" ]; then
    exec "$HERE/usr/bin/OveredV" "${GAME_ARGS[@]}"
else
    exec "$HERE/usr/bin/OveredV" "$EBOOT" "${GAME_ARGS[@]}"
fi
EOF
chmod 0755 "$APPDIR/AppRun"
bash -n "$APPDIR/AppRun"

if [ "$APPDIR_ONLY" = "1" ]; then
    echo "OK: staged $APPDIR (--appdir-only)"
    exit 0
fi

# Locate or download appimagetool
TOOL="${APPIMAGETOOL:-}"
if [ -z "$TOOL" ]; then
    if command -v appimagetool >/dev/null 2>&1; then
        TOOL="$(command -v appimagetool)"
    elif [ -x "$DIR/work/tools/appimagetool-x86_64.AppImage" ]; then
        TOOL="$DIR/work/tools/appimagetool-x86_64.AppImage"
    fi
fi

if [ -z "$TOOL" ]; then
    if [ "$NO_DOWNLOAD" = "1" ]; then
        echo "ERROR: appimagetool not found and --no-download was specified." >&2
        exit 1
    fi
    mkdir -p "$DIR/work/tools"
    TOOL="$DIR/work/tools/appimagetool-x86_64.AppImage"
    URL="https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage"
    WANT_SHA="ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"
    WANT_BYTES="15092216"
    echo "==> Downloading pinned appimagetool 1.9.1 into $TOOL"
    curl -fL --proto =https --tlsv1.2 --retry 3 -o "$TOOL.tmp" "$URL"
    GOT_BYTES="$(wc -c < "$TOOL.tmp" | tr -d '[:space:]')"
    GOT_SHA="$(sha256sum "$TOOL.tmp" | awk '{print $1}')"
    if [ "$GOT_BYTES" != "$WANT_BYTES" ] || [ "$GOT_SHA" != "$WANT_SHA" ]; then
        rm -f "$TOOL.tmp"
        echo "ERROR: appimagetool 1.9.1 integrity check failed (bytes=$GOT_BYTES/$WANT_BYTES sha256=$GOT_SHA)" >&2
        exit 1
    fi
    chmod 0755 "$TOOL.tmp"
    mv "$TOOL.tmp" "$TOOL"
fi

echo "==> Building clean-room all-in-one $OUT"
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
if [[ "$TOOL" == *.AppImage ]]; then
    ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream "$APPDIR" "$OUT"
else
    ARCH=x86_64 "$TOOL" --no-appstream "$APPDIR" "$OUT"
fi
chmod 0755 "$OUT"
ls -lh "$OUT"
echo "Done! Launch with: $OUT (or $OUT --setup to re-open the Setup Wizard)"
