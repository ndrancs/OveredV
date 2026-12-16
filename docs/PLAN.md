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
   - **Phase 2 (1-Click Updater):** **DONE (`v0.2.7-beta`)** — prerelease-aware GitHub check, strict HTTPS host allowlist, SHA-256 verification against `SHA256SUMS.txt`, Linux AppImage atomic swap, and Windows staged ZIP apply with rollback (`port/acv_updater.{h,cpp}`, `port/overedv_setup_gui.cpp`).
4. **Visual Clarity Toggles (Live in `ESC` / `F1` / `Hold Start + Select` Overlay):** **DONE** (`port/acv_visual_clarity.{h,cpp}`, `patches/0054-rsx-draw-constant-override-hook.patch`, verified live with 6/6 AC Test Arena GPU screenshots).
   - **Scan Mode Blue Tint:** `Vanilla` / `Subtle (35%)` / `Clean (Neutral)` (`0x732df126817cf0f3`).
   - **Boost Screen Distortion:** `Vanilla` / `Reduced (35%)` / `Off` (`0x4c83462429063a85`, `0xb4a532c9274041f4`).
5. **Follow-Up Quality-of-Life Additions (`v0.2.4-beta` — SHIPPED):**
   - **Mute Audio on Window Unfocus:** **DONE** (`patches/0063-audio-host-mute.patch`, `mute_unfocused=0|1`).
   - **One-Click Privacy-Safe "Copy Bug Report Summary":** **DONE** (`port/acv_menu.cpp`, pure ASCII sanitized diagnostic snapshot).

---

## Wave 2 — 60 FPS Gameplay (Offline Partial / Online Locked to 30 FPS) — PARTIAL (FULL PHYSICS DECOUPLING OPEN)

1. **Static + Runtime Audit of `EBOOT.elf` / `work/recomp/`:** **DONE (RE-AUDITED 2026-12-16)**
   - **What is `dt`-driven today:** Core camera yaw, gravity, EN regen/drain, Hi-Boost startup/cost, and weapon fire rates already track real-seconds `dt` (`0.994×–1.016×` measured parity in AC Test Arena), and the 60 FPS toggle is live-switchable in Offline/Independent solo play (`port/acv_fps.{h,cpp}`).
   - **What is NOT yet fully decoupled (open in Wave 5):** Follow-up binary auditing and community vet testing confirmed that several combat/collision subsystems still exhibit framerate dependence at 60 FPS:
     - **Boost-Kick vertical ascent:** `VerticalIntegrate` (`0x00A847C4`) explicit Euler vertical drag breaks when drag coefficient `>= 0.5` and omits acceleration, alongside unhooked `1/30` movement constants.
     - **Boost-Kick low damage / missed hits:** `BodyCol` (`0x00B01680`/`0x00B01094`) evaluates closing speed from `dt`-scaled step displacement, cutting effective kick `v_close` and hitbox windows at 60 FPS.
     - **Collision / Havok step & direct-call bypasses:** Unhooked `1/30` step callers (`0x00991EA0`, `0x00FA0C60`) and 9 direct C++ call sites that bypass existing vtable/wrapper FPS hooks.
     - **Fair-play policy:** Online play (`OVERED` / `INDEPENDENT` multiplayer) locks to native **30 FPS** until full 60 FPS physics parity is verified across kicks, collisions, turn rates, and netcode.
2. **Automated 30 FPS vs 60 FPS A/B Parity Suite (AC Test Arena):** **DONE (BASELINE); EXPANDING IN WAVE 5**
   - Baseline verified `0.994×–1.016×` wall-clock parity across yaw turn rate, leg jump height, gravity, Hi-Boost EN cost/startup, EN regen, and rifle fire rate; Wave 5 adds Boost-Kick ascent, kick damage/hit-registration, and collision-step telemetry tests via `scripts/dev/acv_debug.py`.
3. **2-Device Live Private-Room PvP Verification (`60 vs 30` & `60 vs 60`):** **TESTED (ONLINE LOCKED TO 30 FPS PENDING FULL PHYSICS PARITY)**
   - Verified frame-rate-independent UDP packet rate (`~25 Hz`) and match-clock parity in private tests; online sessions lock to **30 FPS** until Kick/Collision decoupling lands so 60 FPS players cannot gain movement/hitbox discrepancies.

---

## Wave 3 — Self-Hostable Relay-First Online, Live Tactical Map & Optional Discord (`v0.1.10-alpha`) — LIVE VERIFIED

1. **Self-Hostable Server Stack ([`OveredLink`](https://github.com/shameless-vibecoder/OveredLink)):** **DONE** — split into the standalone `OveredLink` repository (`overedlink` pure-Go stdlib binary unifying the Independent `psnr` forced-relay server, embedded `overed.link` web portal + Pilot Card + shareable friend links, ACVSV World Server with atomic persistence & automated Seasons/Bosses, and localhost mail bridge; Docker Compose + Caddy + optional Discord bot). Deployed live at `v.overed.link:36100` / `https://overed.link/` as the pre-configured community default while keeping full custom/self-hosted support.
2. **Forced-Relay Privacy Mode (`psnr` + `np_psnr.c` + `sysNet.c`):** **DONE** (`patches/0055-psnr-forced-relay-route-flag.patch`, `-relay-only=true` default, RFC 2544 `198.18.x.x` synthetic peer endpoints + `ROUTE` flags `0x03` before `ROOM_JOINED`/`MEMBER_JOINED` + relay routing ahead of `sys_net` LAN checks; zero peer IP exposure).
3. **Halo 3-Style Live Pilot Tactical Map:** **DONE** (`OveredLink` `internal/psnr/http.go`, `web/index.html`, `web/app.js`, `scripts/build_geoip_csv.py`, and OveredV `port/acv_tactical_map.{h,cpp}`; Natural Earth 110m vector world radar in both web UI and Overed Hub; 2° coarse ~220 km RAM-only GeoIP lookup with zero IP logs and live ACV `0xD0000000` in-match detection).
4. **100% Optional Discord Integration:** **CORE IPC + BOT DONE** (`port/acv_discord.{h,cpp}`, `OveredLink` `discord-bot/bot.py`, zero SDKs/OAuth, silent no-op when Discord is absent or disabled). Rich per-scene telemetry hooks & `ACTIVITY_JOIN` deep-links ready to expand once an optional Discord Application ID is registered.
5. **2-Device Multiplayer Live Verification (PC + Steam Deck):** **VERIFIED** — live room creation, search, join, forced-relay UDP gameplay sync, sortie launch/completion, and clean room teardown verified across PC + Steam Deck through `v.overed.link:36100`. Multi-player stress testing and optional reserved-handle/account sign-in remain next.

---

## Wave 4 — Extended PC & Community Vanilla+ QoL (`v0.2.4-beta` .. `v0.4.0-beta`) — SHIPPED

- **Native 16:10 (Steam Deck `1280×800`) & Ultrawide (`21:9` / `32:9`) Hor+ Support + Custom FOV Slider:** **SHIPPED** (`port/acv_camera.{h,cpp}`, sniper-scope taper, aspect-preserving FMV/cutscene framing, ultrawide HUD/emblem fixes).
- **Keybind Remapping UI + Custom Saveable Control Schemes + `AC6 Modern` Preset + Independent Sniper/Zoom Sensitivity:** **SHIPPED** (`port/acv_input.{h,cpp}`, `port/acv_menu.cpp`).
- **Native SDL2 IMU Gyro Aim** on Steam Deck & DualSense (Linux/SteamOS): **SHIPPED** (`port/acv_input.{h,cpp}`).
- **One-Click `+ PVP-READY CLONE`** directly in `Save Manager` + **AC Schematic & 128-Layer Emblem Share Codes**: **SHIPPED** (`port/acv_save_pvp.{h,cpp}`, `port/acv_share_codes.{h,cpp}`).
- **3-Screen Overed Hub (`HUB` / `ACV` / `SETTINGS`) with Live 3D Garage-Posed AC Preview, 4-Page In-Game Overlay (`ESC` / `F1` / `Hold Start + Select`), Controller Tooltips, Portable Mode, Shadow Map Resolution / LOD Bias, Shader Compile Toast, 1-Click Auto-Updater & Framerate Monitor:** **SHIPPED (`v0.3.4-beta` .. `v0.4.0-beta`)**.
- **Async RSX Submit/Present Thread, Linux/vkd3d PSO Prebuild Cache & Native Linux/Windows EdgeGeometry Job Runner:** **SHIPPED (`v0.3.0-beta` .. `v0.3.3-beta`)**.
- **Full World Mode (Conquest, Teams, Mercenaries, Full v01.03 Shop & `9/9` Weapon Tuning, 5 Extra Mission Bosses & Autonomous 60-Day `00:00Z` Seasons):** **SHIPPED & LIVE ON `v.overed.link`**.
- **Clean-Room FromSoft Debug Menu & Telemetry Tooling (`port/acv_devtools.{h,cpp}`, `scripts/dev/acv_debug.py`):** **ADDED** (strictly opt-in, hard-locked off online).

---

## Wave 5 — Next Priorities (Post-`v0.4.0-beta`)

1. **Data Safety, GPU Stability & Net Hotfixes (P0/P1):**
   - Harden Windows atomic `GPROG.DAT` writes (`MoveFileExW`), Force Upload pre-flight validation, strict World/Independent save routing, and HTTPS enforcement for custom servers.
   - Fix rapid Output Filter / menu toggle D3D12 command-allocator synchronization (`0097`), `VP_GPU_FETCH` bounds guards (AMD/Intel TDR), Steam Deck 16:10 frustum edge flicker, and remaining ultrawide pause/emblem stretch cases.
   - Fix client `sysNet` / `cellSaveData` / `sceNp` HLE edge cases and `OveredLink` Free Enlistment team-join, Admin TUI/CLI, and Conquest state-machine bugs.
2. **HIGH PRIORITY — Inline Overed Hub Setup:**
   - Replace the separate external first-run setup window with an inline 4-box setup flow directly inside the Overed Hub when ACV is not yet built (`ISO / Disc`, `Update 01.03`, `RPCS3 / Save Import`, `Firmware`) → live build progress → `Sign In to OVERED` / `Play Independent`, plus a `Re-run Setup` entry in Settings.
3. **True 60 FPS Performance & Complete Physics Decoupling:**
   - Remove the per-batch `wait_for_gpu()` stall on triple-buffered upload rings and enable proper mipmap chains on regular RSX textures so Texture LOD bias works and GPU texture cache thrashing drops.
   - Complete binary-verified 60 FPS decoupling for Boost-Kick vertical ascent, `BodyCol` kick damage/hitboxes, Havok/Collision `1/30` steps, and all remaining direct-call hook bypasses; validate via automated telemetry tests before re-evaluating online 60 FPS.
4. **Community Vet QoL & Multi-Title Hub Architecture:**
   - Toggleable competitive/fair-play options (mouse aim reticle toggle, beta-style monochrome Scan Mode filter, future optional competitive room rules).
   - Extract Layer 1 (`overed-core`) cleanly and split the thin multi-title Hub host from per-title runtime executables (see [`docs/hub-architecture.md`](hub-architecture.md)).
