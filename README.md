<div align="center">

# OveredV

**Armored Core V, running natively on PC.**

</div>

> [!NOTE]
> **Platform Testing Disclaimer:** OveredV has been developed and tested primarily on **CachyOS** and **SteamOS (Steam Deck)**, with very little testing on **Windows**. Windows builds are provided and CI-compiled, but expect untested issues on Windows.

OveredV is a static recompilation of *Armored Core V* (PS3) for Linux and Windows, built on [ps3recomp](https://github.com/sp00nznet/ps3recomp).

You need your own copy of the **US PlayStation 3 version (`BLUS30516`)** — the official **PSN Update `01.03`** does not need to be sourced manually and can be downloaded & installed automatically through the OveredV launcher. This repository contains **no game files, no assets, no keys, and no Sony firmware**.

## Status

**v0.3.4-beta** — Campaign, Order Missions, Bosses, Workshop, Assembly, Paint, Emblem Editor, Shop, Overed Weapons, FMV cinematics, **native 16:10 / 21:9 / 32:9 aspect ratio & custom FOV**, **live 60 FPS online & offline gameplay**, **live Online Multiplayer (OveredV ↔ RPCS3 crossplay with non-intrusive 1-click invite join & automatic OVRL P2P relay fallback)**, and opt-in **World Mode** (60-day autonomous Conquest seasons, 5 Extra Mission bosses, full v01.03 Shop & `9/9` weapon tuning) are playable. Expect beta rough edges.

- **Supported release:** US **`BLUS30516` v01.03** only (`BLES01440` Europe and `BLJM60378` Japan are not supported).

## How to Play

**No terminal, Python, or C++ compiler install required.** OveredV bundles the graphical Setup Wizard, recompiler, and game launcher into one download, and automatically fetches portable build tools on first run if needed.

- **Linux (Ubuntu 22.04+, Steam Deck, Fedora, Arch, Bazzite):** Download **`OveredV-x86_64.AppImage`** from [Releases](https://github.com/shameless-vibecoder/OveredV/releases), make it executable, and double-click it.
- **Windows 10 / 11 (x64, DirectX 12):** Download **`OveredV-win64.zip`** from [Releases](https://github.com/shameless-vibecoder/OveredV/releases), extract it, and double-click **`OveredV.exe`**.

1. On first launch, the built-in **Setup Wizard** opens:
   - Accepts either an extracted *Armored Core V* (`BLUS30516`) folder (`PS3_GAME/`) **or** a decrypted `.iso` / `.dec.iso` directly (and auto-detects RPCS3 / EmuDeck folders and saves).
   - Automatically downloads & installs official **Update `01.03`** from Sony's PS3 update server (or accepts a local `.pkg` / `EBOOT.BIN`), decrypts via your RPCS3 if needed, downloads portable build tools automatically if not installed, and compiles your local game module with a live progress bar.
2. Click **Launch OveredV**. Every time you open OveredV after that, it boots straight into the game.

*(To re-open the setup wizard later, run OveredV with `--setup`.)*

## Features

Press **`ESC`** (or click both sticks **`L3 + R3`** on controller / Steam Deck) in-game at any time to adjust settings live.

- **Graphics & Performance**
  - Native **30 FPS** gameplay (`60 FPS` menus/garage) with live-toggleable **60 FPS** mode supported in both **Offline** and **Online Multiplayer** (verified for 30↔60 and 60↔60 PvP parity).
  - Live internal resolution scaling: **`720p`**, **`1080p`**, **`1440p`**, **`4K`**, plus **native `16:10` (Steam Deck Vert+), `21:9` / `32:9` (Ultrawide Hor+)**, and a **Custom FOV Slider** (`-10°..+25°` with smooth sniper-scope taper).
  - Live Anti-Aliasing (**`FXAA`**, **`SMAA`**), Upscaling (**`FSR 1.0`**, **`CAS Sharpen`**, **`Sharp`**), **`16x`** Anisotropic Filtering, Visual Clarity toggles (Scan Mode tint & Boost distortion), and **Mute Audio on Window Unfocus**.
- **Controls & Input**
  - Full **Keyboard + Mouse** support (`Type-A Classic` & `AC6 Modern` presets, interactive click-to-rebind combat keys, independent **Sniper/Zoom Sensitivity**, targeting-coupled **Chase Reticle** + **Direct Stick**, customizable reticle color/opacity/sensitivity/curve, Scan Mode reticle, mouse menus, and drag-to-orbit Workshop camera).
  - Controller support with **native SDL2 IMU Gyro Aim** on Steam Deck & DualSense (Linux/SteamOS), live-switching in-game button prompts (**KB+M**, **PlayStation**, **Xbox 360**, **Steam Deck**), and a toggleable **On-Screen Keyboard** (`Auto (Gamepad)` / `Always ON` / `OFF`, plus an on-demand `KEYS` button and `Ctrl+V` / `PASTE` clipboard support).
- **Launcher, Overlay & Saves**
  - Pilot-named isolated **Save Profiles** (create/clone/delete slots + 1-click **`+ PVP-READY CLONE`** without touching your main save), 4-blade ACV-metallic pre-boot launcher (`OVERED` / `INDEPENDENT` / `OFFLINE` / `SETTINGS`), 4-page `ESC` / `L3+R3` in-game overlay (**Display & Audio**, **Controls**, **Aim & Reticle**, **Online & Friends**) with controller-friendly option tooltips, privacy-safe **`COPY BUG INFO`**, and native in-window `cellOskDialog` text input.
- **Online Multiplayer & RPCS3 Crossplay ([`overed.link`](https://overed.link/))**
  - **4 Online Modes:**
    - **`OVERED` (`v.overed.link:31313`):** Dedicated OveredLink community server (runs the open-source RPCN server software separately from the main public RPCN network) with **live OveredV ↔ RPCS3 crossplay**, Ranked & Player Match Free Battles, Friends, non-intrusive 1-click room invites (passive HUD toast only — accept/join strictly inside `ESC` / `L3+R3` → **Online & Friends**), Leaderboards, opt-in **World Mode** (`v.overed.link:50017`, Teams/Mercenaries/Conquest/World Bosses/Shop/Seasons), and Pilot Card / shareable friend links via **[`https://overed.link/`](https://overed.link/)**.
    - **`INDEPENDENT` (`v.overed.link:36100`):** Zero-account forced-relay IP-private PvP server (no port forwarding, no account required).
    - **`OFFLINE`** (zero network traffic) and **`CUSTOM / LAN`** (self-hosted [OveredLink](https://github.com/shameless-vibecoder/OveredLink) or RPCN server).
  - Live unified **OVERED + INDEPENDENT Global Pilot Map** and **Conquest Territory Map** in **[`https://overed.link/`](https://overed.link/)** (coarse ~220 km region telemetry, RAM-only, zero IP logs).
  - Self-hostable server stack with SSH **Admin TUI + CLI** (`overedlink admin`): **[`OveredLink`](https://github.com/shameless-vibecoder/OveredLink)**.

## What You Need

- Your own legally dumped PS3 copy of *Armored Core V* (**`BLUS30516`** US). The official **PSN Update `01.03`** can be downloaded automatically by the OveredV launcher during setup (or supplied as a local `.pkg` / already-updated folder).
- PS3 firmware modules **`libsre.sprx`** and **`libspurs_jq.sprx`** (automatically found if you have RPCS3 with PS3 firmware installed).
- **RPCS3** (used once during setup to decrypt your files), or already-decrypted `EBOOT.elf` + `.prx` files.
- A 64-bit x86-64 Linux (Vulkan GPU) or Windows 10/11 (DirectX 12 GPU) PC with SSE4.1 (and an internet connection on first run if portable build tools need to be fetched).

## Troubleshooting & Bug Reports

- **Where are logs and saves stored?**
  - **Linux:** `~/.local/share/OveredV/` (game log: `overedv.log`, setup build log: `setup/build.log`, saves: `gamedata/savedata/`). Create an empty `OveredV-x86_64.AppImage.home/` folder beside the AppImage for portable mode.
  - **Windows:** `%LOCALAPPDATA%\OveredV\` (game log: `overedv.log`, setup build log: `setup\build.log`, saves: `gamedata\savedata\`). Create an empty `portable.txt` beside `OveredV.exe` for portable mode.
- **Linux AppImage won't start / FUSE / Wayland / Vulkan:**
  - If your system blocks FUSE mounts (containers, restricted kernels), run `APPIMAGE_EXTRACT_AND_RUN=1 ./OveredV-x86_64.AppImage`.
  - Requires a Vulkan 1.1+ driver (`vulkan-radeon` / `mesa-vulkan-drivers` for AMD/Intel, or proprietary NVIDIA Vulkan drivers).
- **Windows SmartScreen / Defender / RPCS3:**
  - Unsigned beta binaries trigger Windows SmartScreen (**More info → Run anyway**). If Windows Defender slows or locks files during local compilation, temporarily exclude `%LOCALAPPDATA%\OveredV`.
  - If you use a portable RPCS3 folder, browse to `rpcs3.exe` (or its folder) in the Setup Wizard.
- **Filing a bug report:** Please use the [Bug Report template](https://github.com/shameless-vibecoder/OveredV/issues/new?template=bug_report.yml) and attach `overedv.log` (or `setup/build.log` for setup failures).

## Building from Source & Utilities

For developers, manual CLI setup, controls reference, and the `GPROG.DAT` save editor (`scripts/acv_save_edit.py`), see:

- [`CHANGELOG.md`](CHANGELOG.md) — Version patch notes.
- [`docs/setup-guide.md`](docs/setup-guide.md) — Building from source, AppImage packaging, and CLI options.
- [`docs/03-boot-status.md`](docs/03-boot-status.md) — Detailed feature & compatibility notes.

## Legal & Credits

This project contains only original code, scripts, patches, and documentation — never share your locally compiled game module (`overedv_game.so` / `overedv_game.dll`) or `work/` / `gamedata/` folders.

*Armored Core V* is a trademark of FromSoftware, Inc. and Bandai Namco Entertainment. OveredV is an independent fan project with no affiliation.

- Built on [ps3recomp](https://github.com/sp00nznet/ps3recomp) (MIT), inspired by [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt).
- Licensed under [MIT](LICENSE) (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).
