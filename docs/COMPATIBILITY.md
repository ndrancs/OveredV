# OveredV Compatibility, SKU & Driver Support Matrix

Falsifiable compatibility specification across **Titles**, **PlayStation 3 SKUs**, **Operating Systems & GPU Drivers**, and **Offline / Online Play Modes**.

- **Host Launcher / Runtime Version:** `OveredV v0.9.14-beta`
- **Per-Title Runtime Versions:**
  - *Armored Core V* (`BLUS30516` Update `01.03`): **`v0.9.14-beta` (`BETA`)**
  - *Armored Core: Verdict Day* (`BLUS31194` Update `01.02`): **`v0.9.14-alpha` (`ALPHA`)**

Both per-title version and maturity strings appear directly on the Overed Hub hero cards, in the Play Modes header, at the top of `overedv.log`, and in `Report a Bug` diagnostic summaries.

---

## 1. Title × Region SKU Matrix

| Title | SKU / Product Code | Media / Region | Required Sony Patch | Native `OveredV` Status | `OveredLink` (`overed.link`) Crossplay via RPCS3 `0.0.43+` |
|---|---|---|---|---|---|
| **Armored Core V** | **`BLUS30516`** | US Blu-ray Disc | **`01.03`** *(auto-downloaded by Setup)* | **Supported (`BETA` · `v0.9.14-beta`)** | **Supported** (`v.overed.link:31313` + `:50017` World Mode) |
| **Armored Core: Verdict Day** | **`BLUS31194`** | US Blu-ray Disc | **`01.02`** *(auto-downloaded by Setup)* | **Supported (`ALPHA` · `v0.9.14-alpha`)** | **Supported** (`vd.overed.link:31313` + `:50011` Verdict War) |
| Armored Core V | `BLES01440` | EU Blu-ray Disc | `01.03` | Not yet lifted *(Milestone 3 `#46`)* | Supported (`OVERED` Free Battle / Co-op via RPCS3) |
| Armored Core V | `BLJS10150` | JP Blu-ray Disc | `01.04` | Not yet lifted *(Milestone 3 `#46`)* | Supported (`OVERED` Free Battle / Co-op via RPCS3) |
| Armored Core: Verdict Day | `BLES01898` / `NPEB01440` | EU Disc / PSN Digital | `01.02` | Not yet lifted *(Milestone 3 `#46`)* | Supported (`OVERED` Free Battle / Co-op via RPCS3) |
| Armored Core: Verdict Day | `BLJM61014` / `NPJB00370` | JP Disc / PSN Digital | `01.02` | Not yet lifted *(Milestone 3 `#46`)* | Supported (`OVERED` Free Battle / Co-op via RPCS3) |
| Armored Core: Verdict Day | `NPUB31245` | US PSN Digital | `01.02` | Not yet verified in inline Setup *(use `BLUS31194` disc)* | Supported (`OVERED` Free Battle / Co-op via RPCS3) |
| Armored Core V / Verdict Day | `BLAS50448` / `BLAS50618` | Asia Disc | Latest | Not yet lifted *(Milestone 3 `#46`)* | Untested |
| Unpatched `01.00` base disc | Any | Any | Missing `01.03` / `01.02` | **Unsupported** *(run inline Setup to install official update)* | **Unsupported** *(mismatched regulation)* |

> **Required PS3 Firmware Modules (`dev_flash/sys/external/`):** `libsre.sprx`, `libspurs_jq.sprx`, and `flashMP3.pic` from official PS3 firmware `4.84`–`4.92+` (copied locally into `<data_dir>/setup/` during one-time Setup so RPCS3 is not required at runtime).

---

## 2. OS × GPU Vendor & Minimum Driver Baselines

| Platform | GPU Vendor & Architecture | Graphics API Path | Minimum Driver Baseline | Recommended Driver | Verification Tier |
|---|---|---|---|---|---|
| **Linux Desktop (`x86_64`, `glibc >= 2.35`)** | **AMD Radeon** (Polaris / Vega / RDNA 1–4) | Bundled `vkd3d 2.1` → Vulkan 1.2+ | **Mesa `24.0.0` (`RADV`)** | **Mesa `24.2+` (`RADV`)** | **Tier 1 — Primary Tested** (CachyOS) |
| **SteamOS / Steam Deck (LCD & OLED)** | **AMD Custom RDNA 2 APU** | Bundled `vkd3d 2.1` → Vulkan 1.2+ | **SteamOS `3.5.19`** | **SteamOS `3.6+`** | **Tier 1 — Primary Tested** (16:10 Vert+, Gyro, Gamepad UI) |
| **Linux Desktop (`x86_64`, `glibc >= 2.35`)** | **NVIDIA GeForce** (GTX 16 / RTX 20–50) | Bundled `vkd3d 2.1` → Vulkan 1.2+ | **NVIDIA `555.58`** | **NVIDIA `560.35+`** | **Tier 2 — Community / CI** |
| **Windows 10 (`22H2` 19045+) & Windows 11 (`23H2` / `24H2`) `x64`** | **NVIDIA GeForce** (DX12 Feature Level `12_0`: GTX 900 / 10 / RTX 20–50) | Native **DirectX 12** (`FL 12_0`, SM 5.1/6.0) | **GeForce `551.23`** | **GeForce `560.70+`** | **Tier 2 — CI-Built & Community Tested** |
| **Windows 10 (`22H2` 19045+) & Windows 11 (`23H2` / `24H2`) `x64`** | **AMD Radeon** (DX12 Feature Level `12_0`: RX 400/500 / Vega / RX 5000–9000) | Native **DirectX 12** (`FL 12_0`, SM 5.1/6.0) | **AMD Adrenalin `24.1.1`** | **AMD Adrenalin `24.8.1+`** | **Tier 2 — CI-Built & Community Tested** *(see note on multi-CCD Ryzen 9 Zen 2 `#76`)* |
| **Linux / Windows `x64`** | **Intel Arc** (Alchemist / Battlemage) & Iris Xe | Vulkan (`ANV`) / Native DX12 | Mesa `24.2+` / Intel `31.0.101.5333` | Mesa `24.3+` / Intel `32.0.101.5768+` | **Experimental** |
| macOS / ARM64 / 32-bit OS / DX11-only GPUs | Any | N/A | N/A | N/A | **Unsupported** (`x86_64` SSE4.1/AVX + DX12 `FL 12_0` / Vulkan 1.2 required) |

### Known Hardware / Platform Caveats (`v0.9.14-beta`)
- **Windows multi-CCD Ryzen 9 Zen 2 (`3900X` / `3950X`):** Active movement/combat frame-rate ceiling (~30–40 FPS vs. 60–120 FPS static) is under active profiling and investigation in [`#76`](https://github.com/shameless-vibecoder/OveredV/issues/76) / [`#71`](https://github.com/shameless-vibecoder/OveredV/issues/71).
- **Windows clean-VM inline Setup (`#33`):** Native Windows 10/11 first-run qualification remains gated on [`#38`](https://github.com/shameless-vibecoder/OveredV/issues/38) / [`#33`](https://github.com/shameless-vibecoder/OveredV/issues/33).

---

## 3. Title × Play Mode × Frame-Rate Matrix

| Play Mode | Server / Transport | `ACV` (`BLUS30516 01.03`) | `ACVD` (`BLUS31194 01.02`) | `OveredV` ↔ `RPCS3 0.0.43+` Crossplay | Supported Frame Rates | Competitive Visual / Physics Rules |
|---|---|---|---|---|---|---|
| **Offline Singleplayer** *(Story, Order, Subquests, Workshop, UNAC, AC Test)* | None (local isolated save profile) | **Supported (`BETA`)** | **Supported (`ALPHA`)** | N/A *(RPCS3 save import supported)* | **`30` / `60` / `90 FPS`** + **`120 FPS` *(Offline / Unstable)*** | All ultrawide, FOV (`-10°..+25°`), visual clarity, and offline devtools unlocked |
| **`OVERED` — Free Battle & Co-op** | `v.overed.link:31313` / `vd.overed.link:31313` (Dedicated RPCN v34 TLS + P2P UDP `3658` + automatic `OVRL` v1 UDP relay fallback) | **Supported (`BETA`)** *(Free Battle, Leaderboards, Friends, Invites)* | **Supported (`ALPHA`)** *(Free Battle, Co-op Mercenary, Hardcore Leaderboards, Friends, Invites)* | **Supported** *(Note: stock RPCS3 requires UPnP or UDP `3658` open; `OveredV` auto-relays via `OVRL` v1)* | **`30` / `60` / `90 FPS`** *(`120 FPS` auto-clamped to `90 FPS`)* | `1:1` dynamic-`dt` simulation parity with 30 Hz PS3/RPCS3; offline devtools locked out |
| **`OVERED` — World Mode** *(Conquest / Verdict War)* | **ACV:** `v.overed.link:50017` + `:50018/udp`<br>**ACVD:** `vd.overed.link:50011` + `:50012/udp` + signed Regulation CDN | **Supported (`BETA`)** *(24-block Conquest, 60-day Seasons, 5 World Bosses, v01.03 Shop, Teams)* | **Supported (`ALPHA`)** *(3-Faction / 7-Front Verdict War, 8 Special Sortie Bosses, UNAC Cloud, Teams)* | **Supported** *(via `overed.link` RPCS3 YAML PPU patch + per-title `PublicKey.pem`)* | **`30` / `60` / `90 FPS`** *(`120 FPS` auto-clamped to `90 FPS`)* | Dedicated `WORLD` save slot protection, ECDSA RPCN ticket auth, server-signed ACVD regulation digest check |
| **`INDEPENDENT` — Zero-Account PvP** | `v.overed.link:36100` (`PSNR` IP-private forced relay, `198.18.x.x`) | **Supported (`BETA`)** | **Supported (`ALPHA`)** | **OveredV & `PSNR` clients only** *(stock RPCS3 only speaks `RPCN`)* | **`30` / `60` / `90 FPS`** | Zero account or port-forwarding required; host/peer real IPs never exposed |
| **`CUSTOM / LAN` — Self-Hosted** | Self-hosted [`OveredLink`](https://github.com/shameless-vibecoder/OveredLink) (up to 16 saved Server Bookmarks with pinned `PublicKey.pem`) | **Supported (`BETA`)** | **Supported (`ALPHA`)** | **Supported** *(when self-hosting full `OveredLink` + patched `RPCN` stack)* | **`30` / `60` / `90 FPS`** | Per-bookmark isolated World `PublicKey.pem` & live status/ping browser |

---

## 4. Windows SmartScreen & Antivirus (Windows Defender) Guidance

Because `OveredV` is an open-source fan project distributed without a commercial EV Authenticode certificate — and because first-time Setup runs portable `clang-cl` / `lld-link` locally to compile `overedv_game.dll` / `overedvd_game.dll` from your PS3 disc dump — Windows 10/11 security prompts behave as follows:

1. **Verifying Download Integrity (Recommended Before First Run):**
   Compare your downloaded `OveredV-win64.zip` against `SHA256SUMS.txt` on the [GitHub Release](https://github.com/shameless-vibecoder/OveredV/releases/latest):
   ```powershell
   Get-FileHash .\OveredV-win64.zip -Algorithm SHA256
   ```
2. **Windows SmartScreen Prompt on First Launch:**
   When launching an unsigned `OveredV.exe` for the first time, Windows SmartScreen may show *"Windows protected your PC"*. After confirming the download came from `https://github.com/shameless-vibecoder/OveredV/releases` and matches `SHA256SUMS.txt`, click **More info** → **Run anyway**.
3. **Scoped Folder Exclusions for Compilation Speed & Self-Updater Reliability (Optional, Never Disable Defender Globally):**
   During one-time **Build Game** compilation (`overedv_game.dll` / `overedvd_game.dll`) and in-app self-updates, real-time antivirus scanning of thousands of generated C/object files can add several minutes to linking or briefly lock `bin\OveredV-Host.exe` / `.dll.tmp` during atomic replacement.
   - Do **not** turn off Windows Defender Real-Time Protection globally.
   - Instead, if builds stall or `bin\OveredV-Host.exe` / `overedv_game.dll` is locked during setup or updating, add **folder exclusions** limited strictly to your `OveredV` application folder and `%LOCALAPPDATA%\OveredV` data folder (**Windows Security → Virus & threat protection → Manage settings → Exclusions → Add or remove exclusions**), or via elevated PowerShell:
     ```powershell
     # Replace D:\Games\OveredV with the folder where you extracted OveredV-win64.zip
     Add-MpPreference -ExclusionPath "D:\Games\OveredV", "$env:LOCALAPPDATA\OveredV"
     ```
   *(If using `portable.txt` next to `OveredV.exe`, only the single `D:\Games\OveredV` folder is needed.)*
