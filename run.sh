#!/usr/bin/env bash
# Portable launcher for OveredV — Armored Core V (BLUS30516 v01.03) static recompilation.
# Mounts the user's BLUS30516 disc dump (PS3_GAME) read-only and overlays the 01.03
# update + save data from ./gamedata/.
#
# Optional local overrides:
#   - Export PS3_VFS_ROOT (parent dir of PS3_GAME), PS3_DEV_FLASH, RPCS3_DIR, or PS3_RIF_KEY
#   - Or save them once in ./gamedata/acv_paths.env (gitignored).
set -u
DIR="$(cd "$(dirname "$0")" && pwd)"

TITLE_MODE="${OVERED_TITLE:-acv}"
_CALLER_VFS_ROOT="${PS3_VFS_ROOT:-}"
_CALLER_EBOOT="${ACV_EBOOT:-}"
_CALLER_GAME_MODULE="${PS3_GAME_MODULE:-}"
_CALLER_LIBSRE="${PS3_LIBSRE_IMAGE:-}"
_CALLER_LIBSPURS_JQ="${PS3_LIBSPURS_JQ_IMAGE:-}"
_CALLER_DEV_FLASH="${PS3_DEV_FLASH:-}"
_CALLER_RPCS3_DIR="${RPCS3_DIR:-}"

if [ "$TITLE_MODE" = "acvd" ] || [ "$TITLE_MODE" = "ACVD" ]; then
    TITLE_MODE="acvd"
    if [ -r "$DIR/acvd/gamedata/acvd_paths.env" ]; then
        # shellcheck disable=SC1091
        . "$DIR/acvd/gamedata/acvd_paths.env"
    elif [ -r "$DIR/acvd/gamedata/acv_paths.env" ]; then
        # shellcheck disable=SC1091
        . "$DIR/acvd/gamedata/acv_paths.env"
    fi
else
    TITLE_MODE="acv"
    if [ -r "$DIR/gamedata/acv_paths.env" ]; then
        # shellcheck disable=SC1091
        . "$DIR/gamedata/acv_paths.env"
    fi
fi

[ -n "$_CALLER_VFS_ROOT" ]    && PS3_VFS_ROOT="$_CALLER_VFS_ROOT"
[ -n "$_CALLER_EBOOT" ]       && ACV_EBOOT="$_CALLER_EBOOT"
[ -n "$_CALLER_GAME_MODULE" ] && PS3_GAME_MODULE="$_CALLER_GAME_MODULE"
[ -n "$_CALLER_LIBSRE" ]      && PS3_LIBSRE_IMAGE="$_CALLER_LIBSRE"
[ -n "$_CALLER_LIBSPURS_JQ" ] && PS3_LIBSPURS_JQ_IMAGE="$_CALLER_LIBSPURS_JQ"
[ -n "$_CALLER_DEV_FLASH" ]   && PS3_DEV_FLASH="$_CALLER_DEV_FLASH"
[ -n "$_CALLER_RPCS3_DIR" ]   && RPCS3_DIR="$_CALLER_RPCS3_DIR"

# Auto-discover an RPCS3 config directory if the caller did not specify RPCS3_DIR.
if [ -z "${RPCS3_DIR:-}" ]; then
    for cand in \
        "$HOME/.config/rpcs3" \
        "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3"; do
        if [ -d "$cand" ]; then
            RPCS3_DIR="$cand"
            break
        fi
    done
fi

# Auto-discover PS3_VFS_ROOT (directory containing PS3_GAME/ -> /dev_bdvd).
if [ -z "${PS3_VFS_ROOT:-}" ]; then
    for cand in \
        "$DIR/gamedata" \
        "$DIR/game" \
        "${RPCS3_DIR:+$RPCS3_DIR/games/Armored Core V}" \
        "${RPCS3_DIR:+$RPCS3_DIR/games/BLUS30516}" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/disc/BLUS30516}"; do
        if [ -n "$cand" ] && [ -d "$cand/PS3_GAME" ]; then
            PS3_VFS_ROOT="$cand"
            break
        fi
    done
fi

# Auto-stage extracted PS3UPDAT.PUP flashMP3.pic into dev_flash if missing (Issue #70).
_TITLE_ROOT="$DIR"
[ "$TITLE_MODE" = "acvd" ] && _TITLE_ROOT="$DIR/acvd"
if [ ! -r "$_TITLE_ROOT/gamedata/dev_flash/sys/external/flashMP3.pic" ]; then
    for _mp3_src in \
        "$_TITLE_ROOT/work/firmware/flashMP3.pic" \
        "$DIR/work/firmware/flashMP3.pic" \
        "$DIR/gamedata/dev_flash/sys/external/flashMP3.pic"; do
        if [ -f "$_mp3_src" ] && [ ! -L "$_mp3_src" ]; then
            mkdir -p "$_TITLE_ROOT/gamedata/dev_flash/sys/external" 2>/dev/null && \
                cp -f "$_mp3_src" "$_TITLE_ROOT/gamedata/dev_flash/sys/external/flashMP3.pic" 2>/dev/null || true
            break
        fi
    done
fi

# Auto-discover PS3_DEV_FLASH (read-only PS3 firmware files, optional if already staged).
if [ -z "${PS3_DEV_FLASH:-}" ]; then
    for cand in \
        "$_TITLE_ROOT/gamedata/dev_flash" \
        "$DIR/gamedata/dev_flash" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_flash}"; do
        if [ -n "$cand" ] && [ -d "$cand" ]; then
            PS3_DEV_FLASH="$cand"
            break
        fi
    done
fi

# Auto-select the newest available OveredV binary (preferring split-host work/build_host/OveredV
# when present alongside overedv_game.so, falling back to monolithic build/OveredV).
OVEREDV_BIN="${OVEREDV_BIN:-}"
if [ -z "$OVEREDV_BIN" ]; then
    SPLIT_BIN="$DIR/work/build_host/OveredV"
    MONO_BIN="$DIR/build/OveredV"
    HAS_SPLIT=0
    if [ -x "$SPLIT_BIN" ] && { [ -r "$DIR/work/build_host/overedv_game.so" ] || [ -r "$DIR/overedv_game.so" ]; }; then
        HAS_SPLIT=1
    fi
    if [ "$HAS_SPLIT" = "1" ] && { [ ! -x "$MONO_BIN" ] || [ "$SPLIT_BIN" -nt "$MONO_BIN" ]; }; then
        OVEREDV_BIN="$SPLIT_BIN"
    elif [ -x "$MONO_BIN" ]; then
        OVEREDV_BIN="$MONO_BIN"
    elif [ "$HAS_SPLIT" = "1" ]; then
        OVEREDV_BIN="$SPLIT_BIN"
    fi
fi

# Allow `./run.sh --setup` to launch the sibling graphical Setup & Recompiler Wizard directly.
if [ $# -gt 0 ] && { [ "$1" = "--setup" ] || [ "$1" = "--reconfigure" ]; }; then
    SETUP_BIN=""
    for cand in "$(dirname "${OVEREDV_BIN:-$DIR/work/build_host/OveredV}")/overedv-setup" \
                "$DIR/work/build_host/overedv-setup" \
                "$DIR/build/overedv-setup"; do
        if [ -x "$cand" ]; then
            SETUP_BIN="$cand"
            break
        fi
    done
    if [ -n "$SETUP_BIN" ]; then
        exec "$SETUP_BIN" "$@"
    fi
fi

if [ -z "$OVEREDV_BIN" ] || [ ! -x "$OVEREDV_BIN" ]; then
    echo "ERROR: No OveredV binary found in $DIR/work/build_host/OveredV or $DIR/build/OveredV." >&2
    echo "Build first with: cmake --build work/build_host --target OveredV" >&2
    exit 1
fi
EBOOT_PATH="${ACV_EBOOT:-}"
if [ -z "$EBOOT_PATH" ]; then
    if [ "$TITLE_MODE" = "acvd" ]; then
        EBOOT_PATH="$DIR/acvd/work/game/EBOOT.elf"
    else
        EBOOT_PATH="$DIR/work/game/EBOOT.elf"
    fi
fi
if [ ! -r "$EBOOT_PATH" ]; then
    echo "ERROR: $EBOOT_PATH not found." >&2
    echo "Place your decrypted EBOOT.elf there or run ./run.sh --setup (see docs/setup-guide.md)." >&2
    exit 1
fi
if [ -z "${PS3_VFS_ROOT:-}" ] || [ ! -d "$PS3_VFS_ROOT/PS3_GAME" ]; then
    echo "ERROR: Could not locate your BLUS30516 disc dump (PS3_GAME/)." >&2
    echo "Set PS3_VFS_ROOT=/path/to/parent-of-PS3_GAME, place PS3_GAME/ under ./gamedata/PS3_GAME/," >&2
    echo "or save RPCS3_DIR=\"/path/to/rpcs3\" in ./gamedata/acv_paths.env." >&2
    exit 1
fi

export LC_NUMERIC=C
export PS3_VERBOSE="${PS3_VERBOSE:-0}"
export PS3_VFS_ROOT
if [ -z "${PS3_SAVEDATA_ROOT:-}" ] && [ -z "${OVEREDV_DATA_DIR:-}" ]; then
    export OVEREDV_DATA_DIR="$DIR"
fi
export ACV_DEFAULT_SAVEDATA_ROOT="${ACV_DEFAULT_SAVEDATA_ROOT:-$DIR/gamedata/savedata}"
if [ "$TITLE_MODE" = "acvd" ]; then
    export OVERED_TITLE="acvd"
    export PS3_HDD0_ROOT="${PS3_HDD0_ROOT:-$DIR/acvd/gamedata/dev_hdd0}"
    export PS3_HDD1_ROOT="${PS3_HDD1_ROOT:-$DIR/acvd/gamedata/dev_hdd1}"
    export PS3_SAVEDATA_ROOT="${PS3_SAVEDATA_ROOT:-$DIR/acvd/gamedata/savedata}"
    export PS3_SHADER_CACHE="${PS3_SHADER_CACHE:-$DIR/acvd/shader_cache}"
    export PS3_TITLE="${PS3_TITLE:-OveredV - Armored Core: Verdict Day}"
    _DEFAULT_ROUND_SKIP="48859180,01E28F80,01E29000,01E29080"
else
    export PS3_HDD0_ROOT="${PS3_HDD0_ROOT:-$DIR/gamedata/dev_hdd0}"    # /dev_hdd0: game/BLUS30516 = 01.03 update
    export PS3_HDD1_ROOT="${PS3_HDD1_ROOT:-$DIR/gamedata/dev_hdd1}"    # /dev_hdd1: game cache
    export PS3_SAVEDATA_ROOT="${PS3_SAVEDATA_ROOT:-$DIR/gamedata/savedata}"
    export PS3_SHADER_CACHE="${PS3_SHADER_CACHE:-$DIR/work/shader_cache}"
    export PS3_TITLE="${PS3_TITLE:-OveredV - Armored Core V}"
    _DEFAULT_ROUND_SKIP="40459180,01D7A980,01D7AA00"
fi
if [ -n "${PS3_DEV_FLASH:-}" ]; then
    export PS3_DEV_FLASH
fi

# Required ACV / ACVD runtime settings:
export SPU_INTERP_UNLIFTED=1   # FMOD's SPU master DMAs codec/DSP plugins into local store and calls them
export AUDIO_LAG_BLOCKS="${AUDIO_LAG_BLOCKS-2}"   # 2 blocks = 16.0 ms headroom for 0 audio gaps
# Firmware LLE (work/gen/prx_glue.c): libsre + libspurs_jq lifted from the player's firmware.
export YDKJ_NO_REENTRY_ISO=1   # libspurs_jq reads stack-passed arguments
export SPURS_PM_SONY_ABI=1     # Sony JobQueue policy module ABI
export SPURS_PM_YIELD_AFTER=64 # JobQueue PM idle poll yield threshold
export SPURS_BOOST_MULTI_SPUS="${SPURS_BOOST_MULTI_SPUS-4}"
export SPURS_ROUND_NOTIFY_SKIP="${SPURS_ROUND_NOTIFY_SKIP-$_DEFAULT_ROUND_SKIP}"
export GCM_JUMP_PARK_WAIT_MS="${GCM_JUMP_PARK_WAIT_MS-3000}"
export RSX_WRITE_COLOR_MAX_LOCAL_PX="${RSX_WRITE_COLOR_MAX_LOCAL_PX-65536}"
export LIBSRE_LLE=1
export LIBSRE_LLE_ONLY=0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F
if [ -r "$DIR/work/libsre/libsre_image.bin" ]; then
    export PS3_LIBSRE_IMAGE="${PS3_LIBSRE_IMAGE:-$DIR/work/libsre/libsre_image.bin}"
fi
if [ -r "$DIR/work/libspurs_jq/libspurs_jq_image.bin" ]; then
    export PS3_LIBSPURS_JQ_IMAGE="${PS3_LIBSPURS_JQ_IMAGE:-$DIR/work/libspurs_jq/libspurs_jq_image.bin}"
fi

# Optional DLC license: derive PS3_RIF_KEY from the player's own RAP so the 01.03 update's .edat params open.
if [ -n "${PS3_RIF_KEY:-}" ]; then
    export PS3_RIF_KEY
elif [ "$TITLE_MODE" = "acv" ]; then
    RAP=""
    for cand in \
        "$DIR/gamedata/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
        "$PS3_HDD0_ROOT/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap}"; do
        if [ -n "$cand" ] && [ -r "$cand" ]; then
            RAP="$cand"
            break
        fi
    done
    if [ -n "$RAP" ]; then
        PS3_RIF_KEY="$(python3 -B "$DIR/scripts/rap2rifkey.py" "$RAP" --hex)" && export PS3_RIF_KEY
    fi
fi

export PS3_DEBUG="${PS3_DEBUG:-$DIR/work/dbg.txt}"
mkdir -p "$(dirname "$PS3_DEBUG")" "$PS3_HDD1_ROOT" "$PS3_SAVEDATA_ROOT" "$DIR/work/runs"
if [ -n "$PS3_SHADER_CACHE" ] && [ "$PS3_SHADER_CACHE" != "0" ]; then
    mkdir -p "$PS3_SHADER_CACHE"
fi
: > "$PS3_DEBUG"
LOG="$DIR/work/runs/run-$(date +%Y%m%d-%H%M%S).log"
echo "bin: $OVEREDV_BIN"
echo "log: $LOG"

# A real controller is read through SDL; KB+M is enabled by default via the launcher.
# ACV_AUTOPAD=1 drives the pad from work/pad.txt for automated boot testing.
if [ "${ACV_AUTOPAD-0}" = "1" ]; then
    export PAD_FILE="$DIR/work/pad.txt"
    : > "$PAD_FILE"
    ( sleep 50; for i in $(seq 1 15); do sleep 4; echo 0x0020 >> "$PAD_FILE"; sleep 4; echo 0x4000 >> "$PAD_FILE"; done ) &
    AUTOPAD_PID=$!
    trap 'kill "$AUTOPAD_PID" 2>/dev/null' EXIT
fi

if [ -n "${ACV_GDB:-}" ]; then
    if [ -n "${ACV_GDB_SCRIPT:-}" ]; then
        gdb -q -batch -ex "handle SIGINT stop print" -ex run -x "$ACV_GDB_SCRIPT" \
             --args "$OVEREDV_BIN" "$EBOOT_PATH" "$@" 2>&1 | tee "$LOG"
        exit "${PIPESTATUS[0]}"
    fi
    gdb -q -batch -ex "handle SIGINT stop print" -ex run -ex "thread apply all bt 14" -ex continue -ex "thread apply all bt 14" \
         --args "$OVEREDV_BIN" "$EBOOT_PATH" "$@" 2>&1 | tee "$LOG"
    exit "${PIPESTATUS[0]}"
fi

"$OVEREDV_BIN" "$EBOOT_PATH" "$@" 2>&1 | tee "$LOG"
exit "${PIPESTATUS[0]}"
