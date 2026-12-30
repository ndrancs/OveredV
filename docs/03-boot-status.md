# 03. Compatibility & Status (`OveredV v0.9.15-beta`)

> **Falsifiable `Title × SKU × OS/GPU × Mode` Support Matrix & Driver Baselines:** See **[`docs/COMPATIBILITY.md`](COMPATIBILITY.md)** for the full table of supported PS3 SKUs (`BLUS30516 01.03` & `BLUS31194 01.02`), per-title port versions (`ACV v0.9.15-beta [BETA]` & `ACVD v0.9.15-alpha [ALPHA]`), minimum AMD Adrenalin / NVIDIA GeForce / Mesa RADV driver versions, online/offline FPS rules, and Windows SmartScreen / Defender exclusion guidance.

**OveredV** (`OveredV-x86_64.AppImage` and `OveredV-win64.zip`, built atop `ps3recomp @ 9ff4bd23` + **Patches `0001..0177`** with **zero synthetic hacks** in `run.sh`) now hosts both **Armored Core V (`BETA` · `v0.9.15-beta`, US `BLUS30516` v01.03)** — playable end-to-end across Campaign, Order Missions, 5 Extra Mission World Bosses, Workshop/Assembly/Paint/Decals/Emblem/Shop, Overed Weapons, 720p FMV cinematics, **dynamic-`dt` 30/60/90 FPS offline & online gameplay (+ 120 FPS offline)**, **OveredV ↔ RPCS3 crossplay** via [OveredLink](https://github.com/shameless-vibecoder/OveredLink) (`https://overed.link/`), and **World Mode (Beta)** — and **Armored Core: Verdict Day (`ALPHA` · `v0.9.15-alpha`, US `BLUS31194` v01.02)** — **Verdict War World Mode (`vd.overed.link`), Online Free Battle, Co-op, Hardcore Leaderboards & OveredV ↔ RPCS3 crossplay** plus full PC QoL (dynamic-`dt` 30/60/90 FPS offline & online + 120 FPS offline, Startup & Background PSO/Shader Precompilation, dynamic 8 GB VRAM / Steam Deck UMA upload-ring & `OffRT` budgeting, EN / `zh-CN` live UI localization with dynamic Unicode/CJK font atlas, 16:10/21:9/32:9 Ultrawide + FOV + cull/flicker fixes, KB+M mouse menus & dynamic glyphs, live 3D Hub preview, read-only ACV → ACVD save import, `OVUC1-` UNAC AI chip share codes, sandboxed offline/LAN VFS mod loader, multi-SKU dual-audio/subtitle VFS router, Workshop cubemap bloom, imported emblem & mipmap decal bake fixes, 7-folder saves, native EdgeGeometry pool with `spu_schema=6` FIFO ring serialization, AltiVec `vsubsws` >256-particle depth-sort fix, `WorldRayCastPair` async teardown guard, Win32 combat frame-pacing, 32 MB `DLStaticHeap`, In-Hub Health Inspector, Community Server Bookmarks & Live Status Browser, transactional in-process `DEFLATE` self-updater/rollback, and zero-restart Hub handoff).

### Current Feature & Verification Matrix (`v0.9.15-beta`)

- **UI, Overed Hub & Overlay (`port/acv_menu.cpp`, `port/acv_launch_plan.h`, `port/acv_setup_engine.h`, `port/acv_overlay_d3d12.c`, `port/acv_ac_preview_d3d12.c`, `port/acv_font.h`):**
  - Native 3-screen ACV-metallic D3D12 **Overed Hub** (`HUB` / `ACV` / `SETTINGS`) with **inline 4-box Setup** (opens with zero game files built), live 3D garage-posed AC preview, unified `LaunchPlan` state machine, Backups & Restore modal, Community Server Bookmarks & Live Status Browser, and 4-page **`ESC` / `F1` / `Hold Start + Select`** (configurable) in-game overlay (`[ DISPLAY & AUDIO ]` | `[ CONTROLS ]` | `[ AIM & RETICLE ]` | `[ ONLINE & FRIENDS ]`) with hover/focus tooltips, native in-window `cellOskDialog` keyboard / toggleable On-Screen Keyboard (`Auto (Gamepad)` / `Always ON` / `OFF`), 1-click Auto-Updater, and privacy-safe `REPORT BUG` diagnostics.
  - Pilot-named isolated **Save Profiles** (`gamedata/profiles/<name>/`, never overwrites default `gamedata/savedata/`), 1-click **`+ PVP-READY CLONE`** (`port/acv_save_pvp.*`), ZIP backup/restore + `OVAC1-`/`OVEM1-` share codes, and automatic rolling `world_backups/` + World Mode save-parity/replacement safeguards.
- **Graphics, Aspect Ratio & Audio (`patches/0001..0177`, `port/acv_camera.*`, `port/acv_fps.*`, `port/acv_shader_prework.*`, `port/acv_visual_clarity.*`):**
  - Live Internal Resolution (`720p` / `1080p` / `1440p` / `4K`), **16:10 Vert+ (Steam Deck)** & **21:9 / 32:9 Hor+ Ultrawide** + **Custom FOV Slider** (`-10°..+25°` with sniper-scope taper), Anti-Aliasing (`FXAA` / `SMAA`), Upscaling (`FSR 1.0` / `CAS Sharpen` / `Sharp`), `16x` AF, 4-cascade scissored shadow atlas + Shadow Scale, Visual Clarity toggles (Scan Mode Vanilla/Subtle/Clean/Monochrome UAV, Boost & LineNoise Screen Distortion), **Mute Audio on Unfocus** (`0063`), Performance Monitor (`Off` / `FPS` / `Compact` / `Full`), async RSX submit/present + **`RSX_GPU_OVERLAP=1`** 3-parity GPU pipelining + expanded 30,720-entry SRV window cache + sparse VP CB upload + Linux/vkd3d PSO prebuild cache, 4-quadrant reticle + decal/emblem GPU bake fixes, Windows hybrid P-core soft scheduling preference, and live **dynamic-`dt` 30 / 60 FPS** physics & Havok decoupling (both offline & online).
  - Full-speed FMOD BGM/voice/SFX (`187.5 blocks/s`, `0.0%` silence) and 720p `cellSail` FMV & tutorial PiP videos.
- **Controls & Input (`port/acv_input.*`, `port/acv_ui_mouse.*`, `port/acv_glyphs.*`):**
  - `ACV Classic (Type-A)`, `Armored Core VI`, & `IJKL Left-Handed` presets + custom saveable Control Schemes (17 KB+M + 16 gamepad live rebinds), **Chase Reticle** & **Direct Stick** mouse aim (Win32 `WM_INPUT` Raw Input), independent **Sniper/Zoom Sensitivity**, **native SDL2 IMU Gyro Aim** (Linux/SteamOS Steam Deck & DualSense), unified in-game mouse menus + continuous Workshop drag-to-orbit + full Emblem/Decal Editor canvas gestures/toolbars/nudging + clickable native top-bar `ShortKeyGuide` (`[RMB] Back`), and 4x HD procedural dynamic button prompts (**KB+M**, **PlayStation**, **Xbox 360**, **Steam Deck**).
- **Online Multiplayer & World Mode (`patches/0055..0078`, `port/acv_social.*`, `port/acv_world.*`):**
  - **4 Modes:** `OVERED` (`v.overed.link:31313` dedicated RPCN v34 TLS + OveredV ↔ RPCS3 crossplay + non-intrusive 1-click invite join + World Mode `v.overed.link:50017` with cryptographic ECDSA ticket verification & OVRL UDP relay fallback), `INDEPENDENT` (`v.overed.link:36100` zero-account forced-relay IP-private PvP), `OFFLINE`, and `CUSTOM / LAN`.
- **SPU Coverage, Native Runner & Developer Tooling:**
  - 100% `JOBCRT Ver13` SPU coverage (`28/28` binaries, `36/36` overlays, `24/24` images, `2/2` jobs, `1/1` JobChain worker `jc_01A21F00`) + SSE4.1/FMA/AVX2 EdgeGeometry hooks + native Linux/Windows EdgeGeometry job runner (`port/acv_jq_native.c`) + PPU/SPU lifter optimizations (`spu_schema=6`). Live-verified across 14 distinct Story, Order, Boss, Training, and PvP biomes.
  - Clean-room offline-only developer debug tooling (`port/acv_devtools.{h,cpp}`, `scripts/dev/acv_debug.py`) exposing FromSoftware's retail debug scenes (`SortieDebugSettingScene`, `AppViewer`, `MovieSelectScene`, `MapViewer`, `AcTestScene`, etc.), live `g_DebugSetting` toggles, frame pause/step, and JSONL physics/camera telemetry (hard-locked off whenever online).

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
