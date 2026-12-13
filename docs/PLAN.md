# OveredV — Vanilla+ Roadmap & Engineering Plan

This document tracks the planned **Vanilla+** features, 60 FPS work, and self-hostable online/community infrastructure for **OveredV** (*Armored Core V* `BLUS30516` v01.03 static recompilation).

### Design Principles
- **Clean-room & zero game assets:** Every feature lives in `port/`, `scripts/`, `patches/`, or the standalone [`OveredLink`](https://github.com/shameless-vibecoder/OveredLink) server repo — zero copyrighted game/firmware bytes are redistributed.
- **Vanilla+ faithful:** Preserve ACV's core visual identity, balance, and feel; make PC enhancements optional and live-toggleable where possible.
- **No mandatory external dependencies:** Discord integration is strictly optional (gracefully no-ops without Discord, zero OAuth/proprietary SDKs).
- **Self-hostable & IP-private online:** Anyone can host their own OveredV server; the official community server is pre-configured as the default. Public matchmaking relays gameplay traffic through the server so player IPs are never exposed to peers.

---

## Wave 1 — Boot Flow, Welcome UX, Update Alerts & Visual Clarity (`v0.1.9-alpha`) — SHIPPED

1. **Skip Initial PSN / Offline Boot Pop-Ups (Straight to FromSoftware Logo):** **DONE** (`port/acv_welcome.{h,cpp}`, `skip_boot_nags=1` default, fresh-save & existing-save verified; automatically bypassed in Online mode).
2. **Upgraded Welcome Screen (Mouse Navigable + Version/Notes + Clickable GitHub Link):** **DONE** (`port/acv_welcome.{h,cpp}`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_menu.cpp`; bottom interactive bar placed below the copyright line).
3. **Update Checker & Self-Updater:**
   - **Phase 1 (Update Alert):** **DONE** (`port/acv_updater.{h,cpp}`, async GitHub `releases/latest` check with clickable `UPDATE: vX.Y.Z` footer pill; WinHTTP on Windows, `curl` with AppImage library-path safety on Linux).
   - **Phase 2 (1-Click Updater):** Deferred follow-up — optional SHA-256 verified host binary swap preserving local `overedv_game.so/.dll`, saves, and shader cache.
4. **Visual Clarity Toggles (Live in `ESC` / `L3+R3` Overlay):** **DONE** (`port/acv_visual_clarity.{h,cpp}`, `patches/0054-rsx-draw-constant-override-hook.patch`, verified live with 6/6 AC Test Arena GPU screenshots).
   - **Scan Mode Blue Tint:** `Vanilla` / `Subtle (35%)` / `Clean (Neutral)` (`0x732df126817cf0f3`).
   - **Boost Screen Distortion:** `Vanilla` / `Reduced (35%)` / `Off` (`0x4c83462429063a85`, `0xb4a532c9274041f4`).
5. **Follow-Up Quality-of-Life Additions (`v0.2.4-beta` — SHIPPED):**
   - **Mute Audio on Window Unfocus:** **DONE** (`patches/0063-audio-host-mute.patch`, `mute_unfocused=0|1`).
   - **One-Click Privacy-Safe "Copy Bug Report Summary":** **DONE** (`port/acv_menu.cpp`, pure ASCII sanitized diagnostic snapshot).

---

## Wave 2 — True 60 FPS Gameplay (Offline & Online) — VERIFIED & SHIPPED

1. **Static + Runtime Audit of `EBOOT.elf` / `work/recomp/`:** **DONE**
   - Confirmed ACV's combat simulation (`PlayerAc::Update`, `NetAc::Update`, `CLockSightManager::Update`, EN drain/regen, Hi-Boost charge, weapon fire rate, and `Network/` sync) is driven by real-seconds `dt` with zero hardcoded 30 Hz combat/netcode ticks.
   - Confirmed remaining `1/30` / `1/60` / low-pass constants are non-combat (3D sound emitter cleanup, cosmetic leg IK smoothing, async menu job polling, AI altitude predictors).
2. **Automated 30 FPS vs 60 FPS A/B Parity Suite (AC Test Arena):** **DONE**
   - Verified `0.994×–1.016×` wall-clock parity across steady yaw turn rate (`0.999×`), leg jump peak height (`1.010×`), falling gravity (`1.000×`), Hi-Boost EN cost (`1.000×`) & startup delay (`1.007×`), EN regen rate (`0.994×`), and rifle fire rate (`1.016×`).
3. **2-Device Live Private-Room PvP Verification (`60 vs 30` & `60 vs 60`):** **DONE**
   - Verified across PC + Steam Deck and 2-peer unlocked PvP: frame-rate-independent UDP packet rate (`~25 Hz`, zero packet loss), match clock parity within `0.02–0.04 s` across 46+ s of active combat, `0.23–0.79 m` 3D remote AC sync accuracy (at ACV's 0.5 m wire quantization), live mid-match 30↔60 switching, and clean `Versus Result` teardown.
   - Unlocked **Frame Rate** (`30 FPS (Native)` / `60 FPS`) live across both Offline and Online modes (`port/acv_fps.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`).

---

## Wave 3 — Self-Hostable Relay-First Online, Live Tactical Map & Optional Discord (`v0.1.10-alpha`) — LIVE VERIFIED

1. **Self-Hostable Server Stack ([`OveredLink`](https://github.com/shameless-vibecoder/OveredLink)):** **DONE** — split into the standalone `OveredLink` repository (`overedlink` pure-Go stdlib binary unifying the Independent `psnr` forced-relay server, embedded `overed.link` web portal + Pilot Card + shareable friend links, ACVSV World Server with atomic persistence & automated Seasons/Bosses, and localhost mail bridge; Docker Compose + Caddy + optional Discord bot). Deployed live at `v.overed.link:36100` / `https://overed.link/` as the pre-configured community default while keeping full custom/self-hosted support.
2. **Forced-Relay Privacy Mode (`psnr` + `np_psnr.c` + `sysNet.c`):** **DONE** (`patches/0055-psnr-forced-relay-route-flag.patch`, `-relay-only=true` default, RFC 2544 `198.18.x.x` synthetic peer endpoints + `ROUTE` flags `0x03` before `ROOM_JOINED`/`MEMBER_JOINED` + relay routing ahead of `sys_net` LAN checks; zero peer IP exposure).
3. **Halo 3-Style Live Pilot Tactical Map:** **DONE** (`OveredLink` `internal/psnr/http.go`, `web/index.html`, `web/app.js`, `scripts/build_geoip_csv.py`, and OveredV `port/acv_tactical_map.{h,cpp}`; Natural Earth 110m vector world radar in both web UI and Pre-Boot `Online` tab; 2° coarse ~220 km RAM-only GeoIP lookup with zero IP logs and live ACV `0xD0000000` in-match detection).
4. **100% Optional Discord Integration:** **CORE IPC + BOT DONE** (`port/acv_discord.{h,cpp}`, `OveredLink` `discord-bot/bot.py`, zero SDKs/OAuth, silent no-op when Discord is absent or disabled). Rich per-scene telemetry hooks & `ACTIVITY_JOIN` deep-links ready to expand once an optional Discord Application ID is registered.
5. **2-Device Multiplayer Live Verification (PC + Steam Deck):** **VERIFIED** — live room creation, search, join, forced-relay UDP gameplay sync, sortie launch/completion, and clean room teardown verified across PC + Steam Deck through `v.overed.link:36100`. Multi-player stress testing and optional reserved-handle/account sign-in remain next.

---

## Wave 4 — Extended PC & Community Vanilla+ QoL (`v0.2.4-beta` .. `v0.3.4-beta`) — SHIPPED

- **Native 16:10 (Steam Deck `1280×800`) & Ultrawide (`21:9` / `32:9`) Hor+ Support + Custom FOV Slider:** **SHIPPED** (`port/acv_camera.{h,cpp}`, sniper-scope taper, aspect-preserving FMV/cutscene framing, ultrawide HUD/emblem fixes).
- **Keybind Remapping UI + Custom Saveable Control Schemes + `AC6 Modern` Preset + Independent Sniper/Zoom Sensitivity:** **SHIPPED** (`port/acv_input.{h,cpp}`, `port/acv_menu.cpp`).
- **Native SDL2 IMU Gyro Aim** on Steam Deck & DualSense (Linux/SteamOS): **SHIPPED** (`port/acv_input.{h,cpp}`).
- **One-Click `+ PVP-READY CLONE`** directly in Pre-Boot `Save Profiles` + **AC Schematic & 128-Layer Emblem Share Codes**: **SHIPPED** (`port/acv_save_pvp.{h,cpp}`, `port/acv_share_codes.{h,cpp}`).
- **4-Blade ACV-Metallic Launcher, 4-Page Overlay (`ESC`/`L3+R3`), Controller Tooltips, Portable Mode, Shadow Map Resolution / LOD Bias, Shader Compile Toast & Framerate Monitor:** **SHIPPED (`v0.3.4-beta`)**.
- **Full World Mode (Conquest, Teams, Mercenaries, Full v01.03 Shop & `9/9` Weapon Tuning, 5 Extra Mission Bosses & Autonomous 60-Day `00:00Z` Seasons):** **SHIPPED & LIVE ON `v.overed.link`**.
