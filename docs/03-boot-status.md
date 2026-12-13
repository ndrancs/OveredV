# 03. Compatibility & Status (`OveredV v0.3.6-beta`)

**OveredV** (Armored Core V `BLUS30516` v01.03 native static recompilation, shipped as `OveredV-x86_64.AppImage` and `OveredV-win64.zip`, built atop `ps3recomp @ 9ff4bd23` + **Patches `0001..0088`** with **zero synthetic hacks** in `run.sh`) is playable end-to-end across Campaign, Order Missions, Bosses, Workshop/Assembly/Paint/Emblem/Shop, Overed Weapons, 720p FMV cinematics, **live 60 FPS offline & online PvP**, **OveredV ↔ RPCS3 crossplay** via [OveredLink](https://github.com/shameless-vibecoder/OveredLink) (`https://overed.link/`), and opt-in **World Mode (Beta)** (Teams, Mercenaries, Conquest/Territory War, World Bosses, Seasons).

### Current Feature & Verification Matrix (`v0.3.6-beta`)

- **UI, Launcher & Overlay (`port/acv_menu.cpp`, `port/acv_overlay_d3d12.c`, `port/acv_font.h`):**
  - Native 4-blade ACV-metallic D3D12 pre-boot launcher (`OVERED` / `INDEPENDENT` / `OFFLINE` / `SETTINGS`) + 4-page `ESC` / `L3+R3` (`F1` fallback) in-game overlay (`[ DISPLAY & AUDIO ]` | `[ CONTROLS ]` | `[ AIM & RETICLE ]` | `[ ONLINE & FRIENDS ]`) with controller-friendly option tooltips + native in-window `cellOskDialog` keyboard / toggleable On-Screen Keyboard (`Auto (Gamepad)` / `Always ON` / `OFF`) + privacy-safe `COPY BUG INFO`.
  - Pilot-named isolated **Save Profiles** (`gamedata/profiles/<name>/`, never overwrites default `gamedata/savedata/`), 1-click **`+ PVP-READY CLONE`** (`port/acv_save_pvp.*`), and automatic rolling `world_backups/` + World Mode save-parity check.
- **Graphics, Aspect Ratio & Audio (`patches/0001..0088`, `port/acv_camera.*`, `port/acv_fps.*`, `port/acv_visual_clarity.*`):**
  - Live Internal Resolution (`720p` / `1080p` / `1440p` / `4K`), **16:10 Vert+ (Steam Deck)** & **21:9 / 32:9 Hor+ Ultrawide** + **Custom FOV Slider** (`-10°..+25°` with sniper-scope taper), Anti-Aliasing (`FXAA` / `SMAA`), Upscaling (`FSR 1.0` / `CAS Sharpen` / `Sharp`), `16x` AF, Visual Clarity toggles (Scan Mode tint & Boost distortion), **Mute Audio on Unfocus** (`0063`), and live-toggleable **30 / 60 FPS** verified for offline & online PvP parity.
  - Full-speed FMOD BGM/voice/SFX (`187.5 blocks/s`, `0.0%` silence) and 720p `cellSail` FMV & tutorial PiP videos.
- **Controls & Input (`port/acv_input.*`, `port/acv_ui_mouse.*`, `port/acv_glyphs.*`):**
  - `Type-A Classic` & `AC6 Modern` KB+M presets + interactive click-to-rebind combat keys, **Chase Reticle** & **Direct Stick** mouse aim, independent **Sniper/Zoom Sensitivity**, **native SDL2 IMU Gyro Aim** (Linux/SteamOS Steam Deck & DualSense), unified in-game mouse menus + continuous Workshop drag-to-orbit, and 4-family dynamic button prompts (**KB+M**, **PlayStation**, **Xbox 360**, **Steam Deck**).
- **Online Multiplayer & World Mode (`patches/0055..0066`, `port/acv_social.*`, `port/acv_world.*`):**
  - **4 Modes:** `OVERED` (`v.overed.link:31313` dedicated RPCN v34 TLS + OveredV ↔ RPCS3 crossplay + non-intrusive 1-click invite join + opt-in World Mode `v.overed.link:50017` with cryptographic ECDSA ticket verification), `INDEPENDENT` (`v.overed.link:36100` zero-account forced-relay IP-private PvP), `OFFLINE`, and `CUSTOM / LAN`.
- **SPU Coverage & Biomes Verified:**
  - 100% `JOBCRT Ver13` SPU coverage (`28/28` binaries, `35/35` overlays, `24/24` images, `2/2` jobs, `1/1` JobChain worker `jc_01A21F00`) + 5 SSE4.1/FMA EdgeGeometry hooks. Live-verified across 14 distinct Story, Order, Boss, Training, and PvP biomes with zero streetlamp bleed, zero combat label-poll stalls, and zero occlusion flicker.

> Historical November–December 2026 bring-up investigations (`01-*`, `02-build.md`, `05-helper-scripts.md`, `07-resume.md`, `09..18`, `20..27`) are archived under [`docs/archive/`](archive/).

---

## Historical Bring-Up Milestones (Archived Summary)

The sections below summarize early bring-up milestones resolved during initial porting (full logs in `docs/archive/07-resume.md`):

1. Boots, loads its modules, opens the window (vkd3d backend), creates SPURS tasksets.
2. Runs its SPU programs through the lifted images (`work/spu-lifted/`, 24 images): the
   Dantelion2 graphics dispatcher and the DMA copy task that uploads textures.
   The FMOD mixer now runs after patches 0019/0020.
3. Reads its 01.03 update: `cellGameBootCheck` reports the patch and `cellGamePatchCheck`
   exists (`patches/0002-cellgame-patch-detection.patch`), so the game maps `patch:` to
   `/dev_hdd0/game/BLUS30516/USRDIR` and reads `bind/patch.bnd` (patched key guide, menu
   system). Without this it panics in `AppKeyGuide.cpp` (version 0x100 on disc, 0x101 wanted).
4. Finishes boot: fonts, shaders, filters, every `param/*.bin`, pads, trophies (NPWR03050),
   NP (offline), user info. Needs `patches/0001-spurs-round-notify-on-task-exit.patch`:
   the one-shot DMA copy tasks exit without the taskset's event flag being notified, and the
   main thread waited on it forever.
5. Renders its own dialogs at 30 fps and takes controller input: "It is recommended that you
   sign in" (OK), "You are not signed in" (OK / Cancel), "The following features will not
   be available offline" (OK). Driven from the pad file (`PAD_FILE=work/pad.txt`;
   `spectacle -b -n -f -o shot.png` for the screen). Masks are parsed with `strtoul` base 0,
   so write `0x4000` (CROSS) and `0x0020` (RIGHT), not `4000`. The "You are not signed in"
   dialog needs RIGHT then CROSS to pick Cancel.
6. After the last dialog: `cellSaveDataListLoad2` (no save). After the save-data check no
   input is needed; the hangar loads start about 100 s later on their own.
7. The LFQueue init path is fixed. `_cellSpursLFQueueInitialize` (0x011EE38B) and
   `cellSpursLFQueueAttachLv2EventQueue` (0x1656D49F) are routed to the lifted libsre via
   `LIBSRE_LLE_ONLY` in `run.sh`. Both return 0. The queue at 0x40459280 is Sony's layout:
   size 0x20, depth 0x10, buffer 0x40459300 (the pointer is the low half of the u64 at
   Q+0x18, so Q+0x1C). Before the pushes, the game opens its first `.dcx` files from
   `/dev_bdvd`: `model/ac/parts/hanger/hgr0001/hgr0001.tpf.dcx` and the `_m` / `_a`
   `.bnd.dcx` of `hgr0001` and `hgl0001`. The `/dev_hdd0` `ac_patch` copies fail to open,
   which is expected: the update has no such files.
8. Patch 0012 keeps the HLE taskset bitsets consistent, so Sony's
   `_cellSpursSendSignal` accepts the push. The four image-1 tasks (taskset 0x40457880,
   ids 60–63, entry 0x1a16c00, arg = queue 0x40459280) park, get signalled, and resume.
9. With `LIBSRE_LLE_ONLY` including the LFQueue NIDs, patch 0012, and
   `SPURS_ROUND_NOTIFY_SKIP=40459180` (now set by `run.sh`), the SPU decompresses
   the `.dcx` files: 39 jobs, zero inflate errors in `run-20261107-182619.log`
   (grep: 39 `[LFQPUSH]` records, no `EDGE ZLIB ERROR` or
   `edgeZlibInflateRawData failed` matches).
10. Loads `lang/jp/menu/fromlogo`, emblem thumbnails, pilot menu textures,
    `param/welcometips.bin`, and `sound/bgm.fsb`, then reaches the save-data screen
    with audio. `patches/0013-acv-diagnostics-and-round-notify-skip.patch` packages
    the selective round-notify skip and the diagnostics used to identify it.

## Resolved blocker: early round notification

Previously the screen stayed black after five DCX jobs: EDGE zlib saw the wrong
compressed bytes and rejected the output size. The generic taskset round notifier
faked the decompressor flag (0x40459180) when idle poppers parked, releasing the
PPU wait before inflation finished; the loader then refilled the shared staging
buffer mid-job. Skipping round notification for this flag leaves completion to
the SPU's work counter and event-flag code. The earlier missing-payload-read
hypothesis was superseded by the per-push dumps. Details are in
`docs/archive/07-resume.md` (Update 18:30), `docs/archive/10-dcx-submit-protocol.md`, and
`docs/archive/09-lfqueue-push-analysis.md` (the push-side fix in 0012).

## Resolved: FMOD mixer and Start Game

Patches 0017/0018 execute JobQueue jobs loaded into local store, with kernel
service handoff and Sony poll-return packing. Start Game loads the garage's
models and AC textures. Patch 0019 interprets runtime-loaded SPU code, including
FMOD DSP plugins; patch 0020 fixes return ownership so mixer rounds no longer
leak host frames into the recursion guard. In run-20261108-011943.log, depth
stayed at 9 with 17,927 real completions of 0x01D7A980 and no blocked waits or
assertions (`docs/archive/07-resume.md`, Update 01:40; `docs/archive/16-*`–`20-*`).

Both `0x01D7A980` (FMOD mix completion) and `0x01D7AA00` (FMOD SPU MP3 stream-decode completion) are
SPU-owned and listed in `SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980,01D7AA00` (both `run.sh` and
`port/acv_config.cpp`). Previously omitting `01D7AA00` caused SPURS round-notify to poke the MP3 decoder
wait flag at `187.5 Hz`, making BGM choppy and ~3–4× too fast. The earlier forced-A assertions
and stalled mixer are historical, not current blockers. The DLC-bank hide
(`PS3_FS_HIDE=acv_dlc_stationary.fev`, patch 0016) previously bypassed the
DLC loader stall and reached Basic Guide; mixer execution was subsequently fixed.

## Reached at 04:45 on 2026-11-08: lobby and Select Mission render

The black lobby was caused by FIFO self-JUMP handling, not a lost dispatcher
wakeup. ACV appends a segment behind a park while PUT already points farther
on, then patches the park 2–6 ms later. Immediate GET-to-PUT resync skipped the
segment and its label-255 release, leaving the main thread waiting forever
(`docs/archive/22-lobby-main-poll.md`, `docs/archive/23-dispatcher-wakeup.md`, `docs/archive/24-dispatcher-kick.md`, `docs/archive/07-resume.md` Update 04:45).

Patch 0023 adds `GCM_JUMP_PARK_WAIT_MS=<ms>` to poll inside the drain pass;
`run.sh` sets 3000. In run-20261108-042957.log, 65,536+ parks were patched in
2–6 ms with no timeouts. The lobby renders at 30–40 fps; automated CROSS
presses advance World Menu -> Start Mission -> Select Mission. *(Note: the
satellite terrain map and mission markers were later restored by Patches 0032
& 0033; see `docs/archive/25-select-mission-textures.md`.)*

## Also open
- Lifted-task SPU printf/read_ls ownership and mailbox acknowledgements remain
  unresolved (`spu_id=0`); the diagnostic dump exposes text but does not fix that path.
- `lv2 syscall 144` is stubbed (called 6 times at boot).
- The game picks `lang/jp` for some params (`lang/jp/param/missioninfo.bin`); check the
  system-language HLE.
- 45 DLC `.edat` params in the update need a RIF key from the player's RAP (`run.sh` derives `PS3_RIF_KEY` automatically via `scripts/rap2rifkey.py`). `sceNpDrmIsAvailable` (`0xAD218FAF`) is implemented in Patch `0047`; `0` unresolved NIDs are hit across offline campaign, DLC load, Leaderboards, Voice, and live 2P online PvP.
