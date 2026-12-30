# OveredV — Vanilla+ Roadmap & Engineering Plan

This document tracks the planned **Vanilla+** features, 60 FPS work, multi-title expansion, and self-hostable online/community infrastructure for **OveredV** (*Armored Core V* `BLUS30516` v01.03 & *Armored Core: Verdict Day* `BLUS31194` v01.02 static recompilation).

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

## Wave 2 — 60 FPS Gameplay (Historical Bring-Up — Superseded by Dynamic-`dt` 60 FPS Offline & Online in `v0.6.0-beta`)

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

## Wave 5 — Shipped in `v0.4.1-beta` .. `v0.9.14-beta` & Remaining Follow-Ups

1. **Data Safety, GPU Stability & Net Hotfixes (P0/P1) — SHIPPED (`v0.4.1-beta` .. `v0.6.6-beta`):**
   - Hardened Windows atomic `GPROG.DAT` writes (`MoveFileExW`), Force Upload pre-flight validation, unified `LaunchPlan` save routing, HTTPS enforcement, `RSX_AA`/tpg-bank/ultrawide polish, 4-quadrant FCS reticle fix, `VP_GPU_FETCH` bounds guards, Steam Deck 16:10 frustum fix, Decal depth/projection & `NV3089` emblem/AC Data/CORE bake fixes, damage screen distortion (`#9`), Launcher emblem layer order, `64×64` sub-rect emblem refresh, Matching2 bin-attr stride & World backup hardening, and torn 128B/256B MFC PUT DMA ordering.
2. **Inline Overed Hub Setup & Decoration/Shop/Chat KB+M Overhaul — SHIPPED (`v0.5.0-beta` .. `v0.6.0-beta`):**
   - Replaced the external first-run setup handoff with an inline 4-box setup flow directly inside the Overed Hub (`ISO / Disc`, `Update 01.03`, `RPCS3 / Save Import`, `Firmware`) → live build progress → `Sign In to OVERED` / `Play Independent`, plus unified Backups & Restore, Emblem/Decal KB+M canvas & native top-bar `ShortKeyGuide`, snappy Shop/Assembly `GridCtrlEx` jumps, customizable-part `< Type >` stepper, and Team Chat mouse navigation.
3. **True 60 FPS Performance Overhaul (Offline & Online) — SHIPPED (`v0.6.0-beta` .. `v0.6.1-beta`, `patches/0109..0124`, `spu_schema=5`):**
   - Shipped 7 waves of RSX, PPU lifter, SPU runtime, EdgeGeometry AVX2, VPJ/FIFO batching, 4-cascade scissored shadow clears, 30,720-entry SRV window cache (eliminating the 4,096-draw cliff & Overed Boost hitches), sparse VP CB upload, jump-park fast spin, combat shadow atlas scaling & Windows hybrid P-core soft preference (`#10`), and unlocked dynamic-`dt` 60 FPS physics both offline and online (keeping DevTools/FOV/Visual Clarity competitive locks intact).
4. **Unified Multi-Title ACVD Integration & Phase M4 Verdict War World Mode — SHIPPED (`v0.7.0-beta` .. `v0.9.0-beta`, `patches/0127..0139`):**
   - Integrated **Armored Core: Verdict Day (`BLUS31194` v01.02 `ALPHA`)** into the unified Overed Hub with **Verdict War World Mode (`vd.overed.link:50011`)**, Online Free Battle / Co-op / Hardcore Leaderboards / RPCS3 Crossplay, Ultrawide + FOV + cull/flicker fixes, KB+M menus & dynamic glyphs, live 3D preview, read-only ACV → ACVD save import, Workshop bloom & imported emblem fixes, and full Pre-M4 multi-agent security, backup/uninstall, TLS, RSX, and concurrency hardening.
5. **90 FPS Online, 120 FPS Offline, PSO/Shader Precompilation, Localization, Mod/UNAC/Replay Tooling & RSX/Memory Hardening — SHIPPED (`v0.9.2-beta` .. `v0.9.14-beta`+, `patches/0140..0177`, `spu_schema=6`):**
   - Per-title shader cache isolation, **90 FPS Online** (with OveredLink 90/120 Hz relay parity & `OVCP`/`OVCA` v1 competitive ruleset lock `#50`) & **120 FPS (Offline)**, Combat Pass Budget (`Off` / `Balanced` / `Max`), Startup & Background PSO/Shader Precompilation, dynamic 8 GB VRAM / Steam Deck UMA upload-ring & `OffRT` budgeting (`patches/0177`, `#54`), dynamic Unicode/CJK font atlas & EN / `zh-CN` live UI localization (`#29`, `#47`–`#49`), sandboxed offline/LAN VFS mod loader (`patches/0174`, `#57`), `OVUC1-` UNAC chip share codes (`#58`), `OVRP` v1 sortie telemetry codec (`#59`), 12-SKU catalog & independent voice/subtitle VFS router (`patches/0176`, `#63`, `#66`), clean-room Xbox 360 asset parity tool (`#60`), per-title Hub/log versioning & compatibility matrix (`#42`, `#38`, `#53`), point-sprite geometry-shader explosions & OW Giga Missile direct-hit fireball (`#25`), dynamic-res 1024×720 stretch fix (`#28`, `#32`), EdgeGeom FIFO ring serialization (`spu_schema=6`, `#21`, `#31`) + AltiVec big-endian `vsubsws` >256-particle depth-sort fix & host live detour (`patches/0171`, `port/acv_particle_sort_fix.h`, `#21`), `WorldRayCastPair` async teardown drain/guard + `flashMP3.pic` auto-staging (`#70`), Windows `sys_timer_usleep(30)` / RSX label spin / D3D12 `wb_sync` / `PUTLLC` / `Port2TrySync` demand frame-pacing fixes (`patches/0172`, `0175`, `#71`, `#76`), Workshop painted-AC mipmap decal writeback sync, overlapping scratch `s_fifo_rt_snap` refresh, `s_hbq` invalidation & disabled texture-unit SRV unbind (`patches/0173`, `0175`, `#75`), Self-Hosted Community Server Bookmarks & Live Status Browser (`#52`), transactional in-process `DEFLATE` Windows/Linux self-updater & rollback (`#40`), In-Hub Build/Schema/Shader-Cache Health Inspector & 1-click Verify & Repair (`#46`), ACVD OW & 256-slot `OffRT` `RSX_DEPTH_AS_COLOR` disambiguation (`#34`), 32 MB `DLStaticHeap` + 16 MB `DLTemporaryHeap` slab pools (`#27`), and cherry-picked upstream `ps3recomp` stability wins (`patches/0170`: 3-buffer VSync swapchain `RSX_SWAP_IMAGES=3`, Linux untimed `sys_event_queue_receive` waiter counting, `lwmutex` acquire/release slot publication, `cellAtrac` 32-byte zero read-ahead padding & 64-bit RIFF chunk bounds, and `[BLUS...]`/`[PS3]` path glob escaping).
6. **Upstream `ps3recomp` Pinning Policy & Remaining Follow-Ups:**
   - **1.0 Pinning Policy (`ps3recomp @ 9ff4bd23`, `PS3_GAME_ABI=4`):** Keep `1.0` stabilization pinned to `9ff4bd23` (`abi=4`, `SDL2`) so existing user game modules never break on routine host updates, backporting only self-contained upstream fixes (`patches/0170`). Treat upstream's `SDL3` migration, `PS3_GAME_ABI=5`, and `libs/video/rsxcore/*.inc` (`rsxc_vk.c`) refactor strictly as post-1.0 milestone reference work (`#67`–`#69` Native Vulkan Backend).
   - Per-title version labels inside the Overed Hub launcher (`#42`), iterative hardware bugfix rounds, and future localization / multi-region ROM milestones (`#29`, `#47`–`#49`, `#63`–`#66`).
