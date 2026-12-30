# OveredV — Armored Core V (`BLUS30516` v01.03) & Verdict Day (`BLUS31194` v01.02) Setup & Build Guide

This repository contains **zero game assets, keys, or Sony firmware bytes**. To run the static recompilation, supply your own legally dumped PlayStation 3 disc files (`BLUS30516` for Armored Core V and/or `BLUS31194` for Armored Core: Verdict Day) and PS3 firmware modules (official updates `01.03` / `01.02` are downloaded automatically by OveredV Setup).

## 0. Quickest Path — All-in-One Graphical Setup AppImage (Recommended)

`OveredV-x86_64.AppImage` packages the clean-room `OveredV` split host (`OVEREDV_SPLIT=ON`), the native ACV-themed SDL2 graphical **Setup & Recompiler Wizard** (`overedv-setup`), bundled runtime libraries (`vkd3d 2.1`, `glslang`, `SPIRV-Tools`, portable `SDL2`, LGPL MPEG-2 `FFmpeg`), and clean-room Python lifters + freestanding headers into a single executable with **zero game bytes inside**:

```bash
# Build the clean-room all-in-one AppImage (requires clang, lld, cmake, ninja, SDL2, vkd3d)
./scripts/build_appimage.sh

# Launch! First run opens the graphical Setup Wizard (auto-detects RPCS3, disc, v01.03,
# firmware, decrypts via RPCS3 if needed, compiles freestanding overedv_game.so locally,
# then boots straight into Armored Core V). Future runs skip setup automatically.
./OveredV-x86_64.AppImage

# Re-open the graphical Setup Wizard anytime:
./OveredV-x86_64.AppImage --setup
```

On the player's machine, **no Python or C/C++ compiler install is required** — if Python (`>= 3.10`) or `clang`/`lld` is missing, the Setup Wizard automatically downloads pinned, SHA-256-verified portable builds from `scripts/toolchain.json` into `<data_dir>/tools/` and links `overedv_game.so` / `overedv_game.dll` completely freestanding.

### Minimum GPU Driver Baselines & Windows SmartScreen / Defender Setup

See **[`docs/COMPATIBILITY.md`](COMPATIBILITY.md)** for the complete `Title × SKU × OS/GPU × Mode` matrix. Before first launch, verify your GPU drivers meet these baselines:

- **Windows 10 (`22H2` Build 19045+) / Windows 11 (`23H2` / `24H2`) `x64` (DirectX 12 Feature Level `12_0`):**
  - **AMD Radeon:** **AMD Software: Adrenalin Edition `24.1.1+`** (`24.8.1+` recommended).
  - **NVIDIA GeForce:** **GeForce Game Ready / Studio Driver `551.23+`** (`560.70+` recommended).
  - **Intel Arc / Iris Xe (Experimental):** **Intel Graphics Driver `31.0.101.5333+`** (`32.0.101.5768+` recommended).
- **Linux Desktop (`x86_64`, `glibc >= 2.35`) & SteamOS / Steam Deck:**
  - **AMD Radeon / Steam Deck:** **Mesa `24.0+` (`RADV`)** (`24.2+` / **SteamOS `3.5.19+`** recommended).
  - **NVIDIA GeForce:** **NVIDIA Driver `555.58+`** (`560.35+` recommended).
- **Windows SmartScreen & Scoped Windows Defender Folder Exclusions:**
  1. Verify `OveredV-win64.zip` against `SHA256SUMS.txt` (`Get-FileHash .\OveredV-win64.zip -Algorithm SHA256`). Because builds are not yet signed with a paid EV Authenticode certificate, click **More info → Run anyway** on the first-run Windows SmartScreen prompt.
  2. Never disable Windows Defender globally. However, because inline **Build Game** runs portable `clang-cl` / `lld-link` over thousands of lifted C functions to link `overedv_game.dll` / `overedvd_game.dll` (and the self-updater atomically swaps `bin\OveredV-Host.exe`), real-time scanning can add 2–5 minutes to compilation or transiently lock `.dll`/`.exe` files. If you encounter slow linking or file-lock errors, add scoped folder exclusions for your `<OveredV-install-dir>` and `%LOCALAPPDATA%\OveredV` in **Windows Security → Virus & threat protection → Manage settings → Exclusions** (or `Add-MpPreference -ExclusionPath "D:\Games\OveredV", "$env:LOCALAPPDATA\OveredV"` in elevated PowerShell).

---

## 1. Manual CLI Build Prerequisites (Developers)

- **Linux (x86-64, Vulkan GPU with `vkd3d 2.1` D3D12-on-Vulkan support)** or **Windows 10/11 (x86-64, native D3D12 with `clang-cl` + Ninja)**
- **Host toolchain:** `python3` / `python`, `clang` + `clang++` (Linux) or `clang-cl` (Windows), `cmake`, `ninja`, `git`
- **Pinned runtime:** `ps3recomp/` checked out at commit `9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` (can be cloned automatically via `python3 scripts/acv_setup.py --clone-ps3recomp`)
- **User-supplied game & firmware files:**
  1. **Base disc dump (`BLUS30516`):** `PS3_GAME/` (mounted read-only as `PS3_VFS_ROOT`)
  2. **Update `01.03`:** Downloaded & installed automatically by the graphical Setup Wizard (or installed manually under `gamedata/dev_hdd0/game/BLUS30516/USRDIR/` with decrypted `EBOOT.BIN` -> `work/game/EBOOT.elf`)
  3. **PS3 firmware PRXs (decrypted from official PS3 firmware `4.8x`–`4.92+`):**
     - `work/firmware/libsre.prx` (from `dev_flash/sys/external/libsre.sprx`)
     - `work/firmware/libspurs_jq.prx` (from `dev_flash/sys/external/libspurs_jq.sprx`)
     - Optional: `dev_flash/sys/external/flashMP3.pic` (unencrypted SPU ELF used for lifted FMOD SPU MP3 stream decoding)
  4. **Optional DLC license (`.rap`):** `UP0700-BLUS30516_00-ACVDLC0000010000.rap` (converted locally at launch by `scripts/rap2rifkey.py` into `PS3_RIF_KEY` so the 01.03 update's `.edat` parameter files open)

Expected SHA-256 digests, SPU workload FNV-1a-64 fingerprints, and overlay offsets are listed in [`scripts/spu_table.json`](../scripts/spu_table.json).

## 2. Verify Inputs & Toolchain

Stage your decrypted files (or pass `--eboot-elf`, `--libsre-prx`, `--libspurs-jq-prx`) and run the pre-flight check:

```bash
python3 scripts/acv_setup.py --check
```

To verify all 24 extracted SPU ELF images, raw policy modules, JobChain workers, and 36 streamed JobQueue/FMOD overlays (100% of `EBOOT.elf`'s 28 `JOBCRT Ver13` binaries) after extraction:

```bash
python3 scripts/acv_setup.py --check --verify-spu
```

Preview the exact build pipeline without running it:

```bash
python3 scripts/acv_setup.py --dry-run --apply-patches
```

## 3. Patch, Lift, and Build

Run the complete pipeline (applies `patches/0001..0168` to `ps3recomp/`, lifts PPU + SPU + firmware PRXs + JobQueue/FMOD overlays + JobChain workers, configures CMake/Ninja, and compiles `build/OveredV`):

```bash
python3 scripts/acv_setup.py --run --apply-patches --jobs 8
```

Optional: build the clean-room all-in-one Linux AppImage (`OveredV-x86_64.AppImage`) using the split host (`OVEREDV_SPLIT=ON`) + native Setup Wizard (`overedv-setup`) + bundled runtime libraries (`vkd3d`/`glslang`/`SPIRV-Tools`/`SDL2`/`SDL3`). The AppImage contains zero game bytes and requires a host glibc matching or newer than the build machine (build on an older baseline distro/container for older glibc hosts):

```bash
./scripts/build_appimage.sh
```

Subsequent incremental builds only re-lift changed stages:

```bash
./scripts/rebuild.sh
```

## 4. Launch & Configuration

Launch with the built-in 3-screen D3D12 **Overed Hub** (`HUB`, `ACV` with live 3D AC preview + Save Manager, and `SETTINGS` with Display & Audio, Controls, Aim & Reticle, and System/File Locations):

```bash
# Linux AppImage (after ./scripts/build_appimage.sh)
./OveredV-x86_64.AppImage

# Linux direct launcher (set PS3_VFS_ROOT once, place PS3_GAME/ under ./gamedata/PS3_GAME/, or save paths in gamedata/acv_paths.env)
PS3_VFS_ROOT="/path/to/Armored Core V" ./run.sh
```

```bat
rem Windows (or save paths in gamedata\acv_paths.bat)
set PS3_VFS_ROOT=C:\path\to\Armored Core V
run.bat
```

- Press **`ESC`**, **`F1`**, or **`Hold Start + Select`** on controller / Steam Deck (configurable in `SETTINGS -> CONTROLS`) in-game to toggle the 4-page ACV-themed live HUD overlay (`[ DISPLAY & AUDIO ]` | `[ CONTROLS ]` | `[ AIM & RETICLE ]` | `[ ONLINE & FRIENDS ]`, switchable by click, `Tab`, or controller D-pad/bumpers, with hover/focus option tooltips). All video/filter/FPS/input knobs apply **live on the next frame with no restart**: Internal Resolution `720p` / `1080p` / `1440p` / `4K`, **Aspect Ratio** (`Auto` / `16:9` / `16:10 Vert+` / `21:9 Hor+` / `32:9 Hor+`), **Custom FOV Offset** (`-10°..+25°` with sniper-scope taper), Anti-Aliasing `OFF` / `FXAA` / `SMAA`, Upscale / Output Filter `Bilinear` / `Sharp (Bicubic)` / `FSR 1.0` / `CAS Sharpen`, Anisotropic Filtering `Auto` / `4x` / `8x` / `16x`, **Visual Clarity** (Scan Mode tint & Boost distortion), **Mute on Unfocus**, **Frame Rate** `30 FPS (Native)` / `60 FPS` (default `30 FPS (Native)`; live-toggleable both offline & online with dynamic-`dt` physics and Boost Charge kick parity), Borderless Fullscreen, Audio Lag Blocks, SPU Multi-Core Boost, Performance Monitor (`Off` / `FPS` / `Compact` / `Full`), **On-Screen Keyboard** (`Auto (Gamepad)` / `Always ON` / `OFF`), **`ACV Classic (Type-A)` / `Armored Core VI` / `IJKL`** presets + custom saveable Control Schemes, **Sniper/Zoom Sensitivity**, **SDL2 IMU Gyro Aim** (Linux/SteamOS Steam Deck & DualSense), and full Aim & Reticle calibration controls (click `◄` or `►` to step backward/forward).
- **Keyboard + Mouse Controls, Dedicated `Aim & Reticle` Page, Unified Tier-1.5 Mouse Menus, Continuous Workshop Orbit Drag, Hardware Orange Chevron Cursor, & 4-Family Dynamic Button Glyphs (Controller-Free Play):**
  - Enabled by default (`Controls (KB+M)` & `Aim & Reticle` tabs, persisted in `gamedata/acv_launcher.ini`; an explicit `PAD_KEYS` env var always overrides the built-in preset). Both launcher and in-game menus use a procedural ACV **orange chevron/caret hardware cursor** (Linux SDL2 & Windows Win32).
  - **Dedicated `Aim & Reticle` Calibration Page (Live Optics Preview):** Available as the 5th pre-boot tab and 2nd in-game overlay page with a live FCS crosshair & elasticity-ring preview. Tune **`Mouse Aim Mode`** (**`Chase Reticle`** default coupled to ACV's live `CLockSightManager` targeting reticle + camera yaw/pitch, or **`Direct Stick`** fixed velocity integrator), **`Reticle Color`** (`Cyan` / `Blue` / `Green` / `Orange` / `White`), **`Reticle Opacity`** (`25%..100%`), **`Mouse Sensitivity`** (`50%..300%`), **`Mouse Vertical (Y) Scale`** (`50%..200%`), **`Chase Elasticity`** (`25%..200%`: lower = tighter/snappier pull band, higher = wider/looser elastic band), **`Stick Deadzone Comp.`** (`15%..45%` with convex monotonic soft-axial lift + `140 ms` slow 1-count micro-aim accumulation eliminating fine-aim stalls), **`Aim Response Curve`** (`0.45..1.00`), and **`Invert Mouse Y`**, plus one-click **`Reset Aim & Reticle Defaults`**. In **Scan Mode**, the crosshair + center pip remain visible at rest in both Chase and Direct modes.
  - **In-Game Mouse Menus (`mouse_menus=1`) & Continuous Workshop Drag-to-Rotate:** Unified closed-loop `ListNav` navigation drives **all** `CMenuListCtrl` lists/grids (both Lua Assembly/Shop/Paint lists and C++ Workshop Cust./Emblem Settings/AC Data/Mission lists) via ACV's native D-Pad `OnInput` with `disp_cur`-aligned hitboxes, `circular_x`/`circular_y` shortest-path stepping, and sub-dialog focus tracking (`focus_dlg_va`). Fixed/non-scrolling grids (e.g. Emblem Settings, Paint swatches, and non-shifting rows) highlight smoothly on hover; center-anchored scrolling lists (`Workshop Cust.`, `Paint`, `Assembly`, `Shop`) stay steady on hover (preventing runaway auto-scroll), scroll cleanly via **Scroll Wheel**, and **LMB** on any visible row walks ACV's native highlight bar straight to that exact row before confirming `Cross`. Also supports Paint RGB/Material live-drag sliders, Options/Screen Settings `◄ ►` steppers, **RMB** back (`Circle`), and **continuous hold-and-drag 3D AC camera orbit** (hold LMB on empty space or MMB anywhere in Workshop/Assembly/Shop/Paint/View Mode). Mouse capture is strictly gated to active 3D AC piloting (never captures on FromSoft logo, Welcome Tips, loading screens, or garage menus) and automatically hands off when opening/closing the in-game Pause Menu. Set `ACV_UI_MOUSE_DEBUG=1` to draw a debug hitbox outline around the hovered widget/cell.
  - **Dynamic In-Game Button Glyphs (`button_glyphs=auto|kbm|ps3|xbox360|steamdeck`):** In `Auto` mode, ACV's in-game button prompts hot-swap seamlessly between original procedural **KB+M**, **Xbox 360**, **Steam Deck**, and original **PlayStation** icons depending on whether you touch keyboard/mouse or a connected gamepad (auto-detecting Steam Deck / Xbox / PlayStation controllers by device name); any of the 4 icon families can also be forced live in the In-Game Overlay or `Controls`.
  - Click inside the game window (during 3D AC piloting) or press **`F2`** to capture the mouse for right-stick camera look; press **`Esc`** (or **`F2`** / **`F1`**) to release the cursor.
  - Default Type-A layout: `W/A/S/D` move (`LAlt` walk), Mouse (`I/J/K/L` fallback) camera, `LMB`/`RMB` right/left arm weapons (`R2`/`L2`), `Q`/`E` (`Mouse4`/`Mouse3`/`Mouse5`) shoulders (`L1`/`R1`), `Space`/`Enter` Jump/Confirm (`Cross`), `LShift`/`F` High Boost (`Square`), `C`/`Backspace` Scan/Back (`Circle`), `R`/`1` Bay Switch (`Triangle`), `LCtrl`/`X` Glide Boost (`L3`), `V`/`G` Recon (`R3`), `Tab` Mission Pause Menu (`Select`), `P`/`F4` Freeze Pause / Button Guide (`Start`), Arrow keys (D-pad).
- Pilot-named save profiles are isolated under `gamedata/profiles/<name>/` (your `Default` save in `gamedata/savedata/` is never overwritten by custom profiles; includes 1-click **`+ PVP-READY CLONE`** directly in Pre-Boot `Save Profiles`).
- **Online Modes & RPCS3 Crossplay (`OFFLINE` / `OVERED` / `INDEPENDENT` / `CUSTOM / LAN`):**
  - **`OVERED` (`v.overed.link:31313`, dedicated RPCN v34 TLS + optional World Mode `v.overed.link:50017`):** Runs the open-source RPCN server software on OveredLink's own server (separate from the main public RPCN network — register an OveredLink account in-launcher or on **[`https://overed.link/`](https://overed.link/)**). Full **OveredV ↔ RPCS3** crossplay, Ranked & Player Match Free Battles, Friends, non-intrusive Invites, Leaderboards, and opt-in **World Mode (Beta)** (`v.overed.link:50017`). One-time email verification on first login; subsequent sign-ins need only callsign + password.
  - **`INDEPENDENT` (`v.overed.link:36100`, forced-relay PSNR):** Zero-account IP-private Free Battle PvP (no port forwarding or account required). **OveredV-only** (not supported by RPCS3).
  - **`CUSTOM / LAN`:** Connect to a LAN or self-hosted [OveredLink](https://github.com/shameless-vibecoder/OveredLink) (PSNR/World) or RPCN server, or pass `--psnr host[:port] --username Callsign` (configurable `P2P UDP Port` default `3658` — set distinct P2P ports such as `3659` when running multiple clients on the same machine). Offline solo play remains the default.
- **RPCS3 Crossplay Setup (`0.0.43+`, ACV `BLUS30516` v01.03 & ACVD `BLUS31194` v01.02):**
  - **OVERED (ACV & ACVD Free Battle, Co-op, Hardcore Leaderboards, Friends, Invites):** In RPCS3 → **Manage → Network Services → RPCN** (or **Configuration → RPCN** on older builds) → **Account → Add**, add Host `v.overed.link:31313` (or `vd.overed.link:31313`; create a fresh OveredLink callsign, separate from `np.rpcs3.net`). Right-click **Armored Core V [BLUS30516]** or **Armored Core: Verdict Day [BLUS31194]** → **Create Custom Configuration From Global Settings** (or **Change Custom Configuration**) → **Network** and set **Network Status:** `Connected`, **PSN Status:** `RPCN`, **Enable UPNP:** checked, **DNS:** `8.8.8.8`, **Bind address:** `0.0.0.0`, and leave **IP/Hosts switches** empty → **Save custom configuration**.
  - **OVERED World Mode (ACV `BLUS30516` Only — Optional; DO NOT apply to Verdict Day):** Download `overedlink_acv_world_patch.yml` from `https://overed.link/api/world/rpcs3-patch`, open RPCS3 → **Manage → Game Patches**, drag and drop the `.yml` file onto the Patch Manager window → **Import**, enable **OveredLink World Mode** under `BLUS30516 v01.03` → **Save**. Download `publickey.pem` from `https://overed.link/api/world/pubkey`, back up your original `PS3_GAME/USRDIR/system/publickey.pem` in your ACV folder, and replace it. (No `sys_ps3_network.properties` edit needed — the patch bypasses the retail disc overlay automatically.)
  - **INDEPENDENT (`v.overed.link:36100`):** OveredV-only — RPCS3 only speaks `RPCN`, not `psnr`. Use **OVERED** above for OveredV ↔ RPCS3 crossplay.
- **In-Window Keyboard Text Input (`cellOskDialog`) & Toggleable On-Screen Keyboard:** Prompts such as `Name AC`, `Pilot Name`, and `Save AC Data` open a native D3D12 text-input dialog inside the game window on both Linux and Windows (`Enter` confirm, `Ctrl+V` / `PASTE` clipboard paste, `Del`/`CLEAR` clear, `Esc` cancel). Configure **`On-Screen Keyboard`** (`Auto (Gamepad)` / `Always ON` / `OFF`) in `Controls` or the in-game overlay so PC keyboard users get a compact input box by default while gamepad/Steam Deck users get the virtual key grid automatically (or click **`KEYS` / `HIDE KEYS`** anytime). Set `PS3_OSK_TEXT="<value>"` for scripted input or `ACV_OSK_OVERLAY=0` to disable the native overlay (automatically disabled under `PS3_NO_USER_INPUT=1`, `PAD_FILE`, or `ACV_AUTOPAD=1`).
- Set `ACV_SKIP_MENU=1` to bypass the pre-boot launcher menu.

## 5. Runtime Diagnostic Knobs (Optional)

| Variable | Default | Purpose |
|---|---:|---|
| `ACV_NATIVE_LOOP` | `1` | Native `SPU_0001` GCM ring command fast loop (`0`=lifted, `2`=shadow self-check) |
| `ACV_NATIVE_POST` | `1` | Native `SPU_0001` ring post-advance fast path (`0`/`1`/`2`) |
| `ACV_JQ_BACKOFF` | `1` | Read-only JobQueue contention peek + backoff on `SPU_0001` |
| `ACV_EDGE_NORM` | `1` | SSE `edgeGeomNormalizeUniformTable` hook (`0`/`1`/`2`) |
| `ACV_EDGE_XFORM` | `1` | SSE `edgeGeomTransformVertexesForCull` hook (`0`/`1`/`2`) |
| `ACV_EDGE_SKIN` | `1` | SSE/FMA `edgeGeomSkinVertexes` hook (`0`/`1`/`2`) |
| `ACV_EDGE_CULL` | `1` | SSE/FMA `edgeGeomCullOccludedTriangles` hook (`0`/`1`/`2`) |
| `ACV_EDGE_DECOMP` | `1` | SSE/FMA ACV `0xFE` `edgeGeomDecompressVertexes` hook (`0`/`1`/`2`) |
| `AUDIO_LAG_BLOCKS` | `2` | Audio ring headroom (`2` = zero-gap 187.5 blocks/s) |
| `SPURS_BOOST_MULTI_SPUS` | `4` | Multi-SPU EdgeGeometry worker promotion (`4` SPUs) |
| `SPURS_ROUND_NOTIFY_SKIP` | `40459180,01D7A980,01D7AA00` | Prevents synthetic round-notify on SPU-owned DCX / FMOD mix / FMOD MP3-decode flags |
| `RSX_ZPASS_LABEL_SYNC` | `1` | ZPASS occlusion-query label deferral (`0`=off, `1`=ZPASS-scoped auto-learn, `2`=legacy defer-all) |
| `ACV_60FPS` | `0` | Enable **60 FPS** gameplay mode offline & online with dynamic-`dt` physics (`1`=60 FPS, `0`=native 30 FPS; legacy `ACV_SP_60FPS` alias still supported) |
| `ACV_FPS_TRACE` | `0` | Log `SetFlipMode` remaps and rolling 1 s measured flip FPS (`1`=enabled) |
| `ACV_CAMERA_TRACE` | `0` | Log live aspect-ratio / FOV camera hook overrides (`1`=enabled) |
| `ACV_WELCOME_STOCK` | `0` | Set `1` to keep the stock v01.03 online-termination notice on the Welcome Screen instead of the OveredV beta notice |
| `ACV_INIT_SCENE` | *(unset)* | Boot directly into one of FromSoftware's 36 retail `AppSceneContext::CreateScene` scenes or aliases (e.g. `dbmenu`, `viewer`, `movies`, `mapviewer`, `actest`). **Offline-only.** |
| `ACV_DEBUG_FLAGS` | *(unset)* | Comma-separated `g_DebugSetting` (`0x01D12BCC`) flags (e.g. `no_damage,no_en,no_ammo,no_hud,fps_gauge`). **Offline-only.** |
| `ACV_MENU_DEBUG` | `0` | Set `1` to enable `Scr_IsMenuDebug` Lua debug hooks. **Offline-only.** |
| `ACV_DEV_VIEWER_INI` | `0` | Set `1` to redirect `viewer:/MapList.ini` & `viewer:/missionlist.ini` to `/app_home/{map,missions}.ini` for `MapViewer`. **Offline-only.** |
| `ACV_DEV_CMD_FILE` | *(unset)* | File polled each frame for live dev commands (`flag <name> 0|1`, `clear_flags`, `pause 0|1`, `step [N]`, `fps60 0|1`, `dump`). **Offline-only.** |
| `ACV_TELEMETRY_LOG` | *(unset)* | Output path for structured per-frame JSONL scene, FPS, `AcMoveCtrl`/`KickMove`/`BodyCol`, camera, and `flags_mask` telemetry. **Offline-only.** |

### 5b. Developer Debug Menu & Telemetry Harness (`scripts/dev/acv_debug.py`)

`port/acv_devtools.{h,cpp}` and `scripts/dev/acv_debug.py` wrap FromSoftware's built-in retail debug scenes and `g_DebugSetting` toggles for rapid offline QA (60 FPS physics checks, cutscene/movie checks, camera/HUD checks, and automated regression sweeps). All developer overrides are **hard-locked off whenever Online mode (`online_locked`) is active** — any active debug flags are automatically restored to their retail baseline.

```bash
# List all 36 supported scenes (and aliases) and 16 live g_DebugSetting flags
python3 scripts/dev/acv_debug.py --list-scenes
python3 scripts/dev/acv_debug.py --list-flags

# Boot straight into FromSoftware's retail Sortie Debug Setting menu (DbMenu)
python3 scripts/dev/acv_debug.py --scene dbmenu --timeout 30

# Boot MovieSelectScene (all 21 disc .pam movies) or MapViewer (generates /app_home INI)
python3 scripts/dev/acv_debug.py --scene movies --timeout 30
python3 scripts/dev/acv_debug.py --scene mapviewer --viewer-ini --timeout 30

# Record 60 FPS physics/camera JSONL telemetry and toggle flags or pause/step live
python3 scripts/dev/acv_debug.py --scene actest --fps 60 --flags no_damage,no_en \
  --telemetry /tmp/acv.jsonl --cmd-file /tmp/acv.cmd --timeout 60
python3 scripts/dev/acv_debug.py --cmd-file /tmp/acv.cmd --send "flag no_hud 1"
python3 scripts/dev/acv_debug.py --cmd-file /tmp/acv.cmd --send "pause 1"
python3 scripts/dev/acv_debug.py --cmd-file /tmp/acv.cmd --send "step 2"
python3 scripts/dev/acv_debug.py --summarize /tmp/acv.jsonl
```

> **Note on standalone combat sorties:** UI/dev scenes (`SortieDebugSettingScene`, `AppViewer`, `MovieSelectScene`, `MapViewer`, `AcTestScene` briefing, `DbSoundTestScene`) boot directly without touching your save. Launching directly into 3D combat from standalone `AcTestScene` or `MapViewer` without going through `ACVGameScene` first can hit `AcHangerModelResource.cpp(212)` because `ACVGameScene` initializes hanger model resources during normal boot; for full 3D combat/kick telemetry, launch normally (or with `--flags` + `--telemetry` without `--scene`) and enter AC Test or a mission from the Garage.

## 6. Save Data Editor & Multiplayer Prep (`scripts/acv_save_edit.py`)

A zero-dependency Python CLI (`scripts/acv_save_edit.py`) inspects, validates, edits, and clones `GPROG.DAT` save files without touching your default save (`gamedata/savedata/`). It auto-discovers `param/*.bin` from your local disc dump (`--param-dir`, `--bdvd`, `PS3_VFS_ROOT`, or `run.sh`) so no game data is stored in this repository.

**Create an isolated multiplayer-ready profile** (keeps your default save untouched; unlocks `99,999,999 Au`, Offline Team Level 50 / full Shop, all 338 shop parts + 5 playable Overed Weapons in your garage, all 93 Story + Order missions cleared, all 543 emblem pieces, and all workshop themes/props):

```bash
python3 scripts/acv_save_edit.py clone-profile --name MP_Ready --mp-ready
```

Then launch `./run.sh`, open the **Save Profiles** tab in the pre-boot menu, and select `MP_Ready`.

Other common commands:

```bash
# Inspect a save file (read-only; add --json for machine-readable output)
python3 scripts/acv_save_edit.py inspect gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT

# Validate GPROG.DAT structural integrity (size, bounds, WORG header, UTF-16BE, EXP curve)
python3 scripts/acv_save_edit.py verify gamedata/profiles/MP_Ready/BLUS30516GAMEDAT0C8/GPROG.DAT

# Targeted edit to a new file (or --in-place, which writes an atomic .bak.<ts> backup first)
python3 scripts/acv_save_edit.py edit gamedata/profiles/MP_Ready/BLUS30516GAMEDAT0C8/GPROG.DAT \
  --in-place --money 50000000 --team-level 50 --pilot-name "Raven" --own-all-parts --own-overed-weapons
```
