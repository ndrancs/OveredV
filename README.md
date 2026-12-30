<div align="center">

# OveredV

**Armored Core V (`BETA`) & Armored Core: Verdict Day (`ALPHA`), running natively on PC.**

[Download Latest](https://github.com/shameless-vibecoder/OveredV/releases/latest) · [overed.link](https://overed.link/) · [OveredLink Server](https://github.com/shameless-vibecoder/OveredLink) · [Changelog](CHANGELOG.md)

</div>

> [!NOTE]
> Developed and tested primarily on **CachyOS** and **SteamOS (Steam Deck)**. Windows 10/11 builds are CI-compiled and lightly tested — expect rough edges.

OveredV is a clean-room static recompilation of *Armored Core V* and *Armored Core: Verdict Day* (PS3) for Linux and Windows, built on [ps3recomp](https://github.com/sp00nznet/ps3recomp). **No game files, assets, encryption keys, or Sony firmware are included.**

**Current release:** **`v0.9.15-beta`**
- **Armored Core V (`BETA` · `v0.9.15-beta`, US `BLUS30516` v01.03 only):** Campaign, Order Missions, World Bosses, Workshop/Paint/Emblem/Decals, FMVs, **30 / 60 / 90 FPS (offline & online)** + **120 FPS (offline)**, Startup & Background PSO/Shader Precompilation, Ultrawide, **OveredV ↔ RPCS3 crossplay**, and **World Mode** (`v.overed.link`) are playable.
- **Armored Core: Verdict Day (`ALPHA` · `v0.9.15-alpha`, US `BLUS31194` v01.02 only):** **Verdict War World Mode (`vd.overed.link`)**, **Online Free Battle, Co-op, Hardcore Leaderboards & OveredV ↔ RPCS3 crossplay** via [OveredLink](https://github.com/shameless-vibecoder/OveredLink), plus **30 / 60 / 90 FPS (offline & online)** + **120 FPS (offline)**, Startup & Background PSO/Shader Precompilation, 16:10/21:9/32:9 Ultrawide + FOV, KB+M mouse menus & dynamic glyphs, live 3D Hub preview, read-only ACV → ACVD save import, and native EdgeGeometry thread pool.

## Quick Start

No terminal, Python, or C++ compiler install required — Setup downloads portable build tools and official updates (**`01.03`** for ACV, **`01.02`** for ACVD) automatically.

1. Download the latest build from [Releases](https://github.com/shameless-vibecoder/OveredV/releases/latest):
   - **Linux / Steam Deck:** `OveredV-x86_64.AppImage` (mark executable and run)
   - **Windows 10/11 (x64, DX12):** `OveredV-win64.zip` (extract and run `OveredV.exe`)
2. Open the **Overed Hub** and click **Armored Core V** or **Armored Core: Verdict Day** to run inline Setup — point it at your legal `BLUS30516` and/or `BLUS31194` dump (`PS3_GAME/` folder or decrypted `.iso` / `.dec.iso`) and PS3 firmware (`dev_flash/` — auto-detected from RPCS3), and optionally import any RPCS3 save.
3. Click **Build Game** once to compile your local game module. Once built, sign in to **OVERED** (Crossplay / ACV World Mode / ACVD Free Battle & Co-op) or launch **Independent** / **Offline** directly from the Hub (or enable *Skip Launcher* to boot straight in; use **Setup / Game Files** or `--setup` anytime to reconfigure).

**Requirements:** Your own `BLUS30516` (ACV US) and/or `BLUS31194` (ACVD US) PS3 dump, PS3 firmware (`libsre.sprx`, `libspurs_jq.sprx`, `flashMP3.pic`), **RPCS3** for one-time decryption (skipped if your files are already decrypted), and a 64-bit x86-64 PC meeting the [minimum GPU driver baselines](docs/COMPATIBILITY.md#2-os--gpu-vendor--minimum-driver-baselines):
- **Linux / SteamOS:** Vulkan 1.2+ with **Mesa `24.0+` (`RADV`)** (`24.2+` / SteamOS `3.5.19+` recommended) or **NVIDIA `555.58+`** (`560+` recommended).
- **Windows 10 (`22H2`) / Windows 11 (`x64`):** DirectX 12 Feature Level `12_0` with **AMD Adrenalin `24.1.1+`** (`24.8.1+` recommended) or **NVIDIA GeForce `551.23+`** (`560.70+` recommended).

## Highlights

- **Graphics & Performance:** Live **30 / 60 / 90 FPS** (offline & online, with dynamic-`dt` physics parity) + **120 FPS (Offline)**, Startup & Background **PSO / Shader Precompilation**, **Combat Pass Budget** (`Off` / `Balanced` / `Max`), **720p–4K** scaling, native **16:10 / 21:9 / 32:9** aspect ratios + FOV slider, **FXAA / SMAA**, **FSR 1.0 / CAS**, 16× AF, 4-cascade scissored shadows + Shadow Scale, Visual Clarity toggles, and Mute on Unfocus.
- **Controls:** Full **Keyboard + Mouse** (`Type-A` & `AC6 Modern` presets, custom saveable schemes, Chase Reticle / Direct Stick aim, mouse menus, Workshop orbit drag), **Steam Deck / DualSense Gyro** (Linux), dynamic **KB+M / PS / Xbox / Steam Deck** button prompts, and an optional On-Screen Keyboard.
- **Saves & Overlay:** Press **`ESC`**, **`F1`**, or **`Hold Start + Select`** (configurable) anytime for the live 4-page overlay with controller tooltips. Includes isolated **Save Profiles**, RPCS3 save/emblem import, 1-click **PvP-Ready Clone**, and **AC Schematic / Emblem Share Codes**.
- **Online & Crossplay ([`overed.link`](https://overed.link/)):**
  - **`OVERED`:** Dedicated community server with **OveredV ↔ RPCS3 crossplay**, Free Battle, Friends, Invites, Leaderboards, and persistent **World Mode** (Teams, Conquest, 60-day autonomous seasons, 5 World Bosses, v01.03 Shop).
  - **`INDEPENDENT`:** Zero-account, IP-masked forced-relay Free Battle lobbies (OveredV-only).
  - **`OFFLINE`** and **`CUSTOM / LAN`** (self-host with [OveredLink](https://github.com/shameless-vibecoder/OveredLink)).

## Troubleshooting & Bug Reports

| Platform | Data & Saves | Logs | Portable Mode |
|---|---|---|---|
| **Linux** | `~/.local/share/OveredV/{gamedata,acvd/gamedata}/savedata/` | `overedv.log` · `setup/build.log` | Create empty `portable.txt` (or legacy `.home/`) next to AppImage |
| **Windows** | `%LOCALAPPDATA%\OveredV\{gamedata,acvd\gamedata}\savedata\` | `overedv.log` · `setup\build.log` | Create empty `portable.txt` next to `OveredV.exe` |

- **Linux FUSE blocked:** run `APPIMAGE_EXTRACT_AND_RUN=1 ./OveredV-x86_64.AppImage`.
- **Windows SmartScreen & Defender exclusions:** unsigned open-source builds trigger SmartScreen on first launch (verify `SHA256SUMS.txt` with `Get-FileHash`, then click *More info → Run anyway*). Because one-time **Build Game** runs portable `clang-cl` / `lld-link` to compile `overedv_game.dll` / `overedvd_game.dll`, adding scoped Windows Defender folder exclusions for your `<OveredV-folder>` and `%LOCALAPPDATA%\OveredV` prevents multi-minute AV scan stalls or transient `.dll`/`.exe` file locks during setup and self-updates (never disable Defender globally; see [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md#4-windows-smartscreen--antivirus-windows-defender-guidance)).
- **Found a bug?** Open a [Bug Report](https://github.com/shameless-vibecoder/OveredV/issues/new?template=bug_report.yml) and attach `overedv.log` (or `setup/build.log`). Never upload game files or compiled game modules.

## Docs & Legal

- [`CHANGELOG.md`](CHANGELOG.md) — Release notes
- [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md) — Full `Title × SKU × OS/GPU × Mode` support matrix, driver baselines & SmartScreen/Defender guide
- [`docs/setup-guide.md`](docs/setup-guide.md) — Building from source, CLI flags, RPCS3 crossplay & save editor
- [`docs/hub-architecture.md`](docs/hub-architecture.md) — Unified ACV + ACVD multi-title Hub architecture
- [`docs/03-boot-status.md`](docs/03-boot-status.md) — Compatibility & technical notes
- [`SECURITY.md`](SECURITY.md) — Private vulnerability reporting policy

Original code, scripts, and patches are licensed under [MIT](LICENSE) (see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). Built on [ps3recomp](https://github.com/sp00nznet/ps3recomp), inspired by [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt). *Armored Core V* and *Armored Core: Verdict Day* are trademarks of FromSoftware, Inc. and Bandai Namco Entertainment; OveredV is an unaffiliated fan project.
