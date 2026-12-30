# Changelog

All notable user-facing changes to **OveredV** are documented here.
Each tagged release automatically publishes its matching section below as the GitHub Release patch notes.

## [v0.9.15-beta] - 2026-12-30

### Hotfix — Game Module Build / Rebuild `NameError` Fix & Portable `.appimage.home` Hardening
- **Fixed Game Module Build / Rebuild Failure in `v0.9.14-beta` (`scripts/overedv_builder.py`, `scripts/test_overedv_builder.py`):**
  - Fixed an undefined `table` variable inside `compile_freestanding_game_module()` introduced in `76d85cc` (`#63`) that aborted new builds and `spu_schema` rebuilds at the start of Step 5/7 (`ERROR: name 'table' is not defined`).
  - Added a direct `compile_freestanding_game_module()` unit test for both *Armored Core V* and *Armored Core: Verdict Day* plus a repository-wide Python `symtable` undefined-symbol CI check across all 121 Python scripts.
- **Portable `.appimage.home`, RPCS3 Save Deduplication & ACVD `flashMP3.pic` Path Fixes (`port/acv_updater.cpp`, `port/acv_menu.cpp`, `port/acv_maintenance.h`, `scripts/overedv_builder.py`):**
  - Restored the real user `$HOME` via `getpwuid_r()` when AppImage's `type2-runtime` redirects `$HOME` to `<AppImage>.home` without setting `APPIMAGE_ORIGINAL_HOME`, so external URL launches (`xdg-open`) open the user's normal browser session instead of creating a blank profile inside `<AppImage>.home`.
  - Deduplicated RPCS3 save imports during game-module rebuilds by `GPROG.DAT` SHA-256 so repeated rebuilds with `--import-save` do not create duplicate `rpcs3_<uid>_2` / `_3` profiles.
  - Fixed `resolve_title_game_files()` passing `<hub_root>/acvd` instead of `<hub_root>` to `ensure_staged_flash_mp3_pic()`, preventing a nested `acvd/acvd/gamedata/dev_flash` directory from being created on boot.
- **No game module rebuild required** when updating from `v0.9.7-beta` .. `v0.9.14-beta` (`spu_schema=6`, `abi=4` unchanged; installs updating from `v0.9.6-beta` or older will rebuild cleanly to `spu_schema=6`).

---

## [v0.9.14-beta] - 2026-12-30

### EN / `zh-CN` UI Localization (`#29`, `#47`–`#49`), 8 GB / Steam Deck Dynamic VRAM Budgeting (`#54`), Modding / UNAC / Telemetry Tools (`#57`–`#59`), Dual-Audio VFS (`#63`, `#66`) & Candidate RSX / Win32 SPURS Fixes (`#75`, `#76`)
- **Launcher, Setup & Overlay Localization — Dynamic Unicode/CJK Font Atlas & Live EN / `zh-CN` Hot-Swap (`#29`, `#47`, `#48`, `#49`, `port/acv_font.*`, `port/acv_i18n.*`, `port/acv_i18n_table.inc`, `port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`):**
  - Replaced the fixed 95-glyph ASCII font sheet with an on-demand `2048x1024` dynamic Unicode/CJK font atlas (`acv::utf8_next`, CJK line-break wrapping, automatic system CJK TTF/TTC fallback across Linux/SteamOS and Windows) across both the D3D12 Overed Hub/in-game overlay and SDL2 first-run Setup Wizard.
  - Added a key-addressed `1,939`-entry localization table with `Auto (OS Locale)`, `English`, and `简体中文` (`zh-CN`) live hot-swapping across all Hub tabs, 4-page in-game overlay, tooltips, and Setup Wizard, while keeping `overedv.log` and `Report a Bug` diagnostic exports strictly English-canonical.
- **Dynamic 8 GB VRAM / Steam Deck UMA Upload-Ring & `OffRT` Pool Budgeting (`#54`, `patches/0177`, `ps3emu/rsx_vram_budget.h`, `rsx_d3d12_backend.c`):**
  - Replaced eager fixed `3 x 512 MB` (`1,536 MB`) startup D3D12 `UPLOAD` ring allocation with adapter-aware 3-tier budgeting (`UMA / <= 6 GB`, `8 GB`, `>= 12 GB` via `IDXGIAdapter3::QueryVideoMemoryInfo` + `D3D12_FEATURE_DATA_ARCHITECTURE` UMA detection, overridable via `PS3_VRAM_BUDGET_MB`) and lazy 4-segment ring growth (`240 MB` initial upload rings on 8 GB GPUs / `192 MB` on Steam Deck UMA, `-84.2%` at boot; `-1.95 GB` host RSS at 4K internal resolution).
  - Added automatic stale `OffRT` pool reclamation (`rsx_offrt_choose_victim`) with soft/hard byte caps and live `vram_rt_mb` / `vram_ring_mb` / `vram_evict` metrics in the **`F11`** profiler and `overedv.log`.
- **Candidate D3D12 Disabled Texture-Unit Unbind (`#75`) & Windows `Port2TrySync` SPURS Demand Pacing (`#76`, `patches/0175`):**
  - Unbinds disabled RSX fragment sampler slots (`!(tex_ctl & (1u << 31))`) to `s_null_srv_slot` in `rsx_d3d12_backend.c` and resets FP decompiler per-unit cube/shadow/rect sampler tracking when a stage disables a previously active unit (`KT-3N4` Workshop candidate fix, Refs `#75`).
  - Added Win32 `Port2TrySync` demand pacing (`PS3_JQ_DEMAND_US`, default `500 us` on Windows), opt-in multi-CCD worker pinning (`PS3_WIN_LLC_GROUPS=2`), `[SPURS-PROF]` periodic queue/contention counters (`PS3_SPURS_PROF=1`), and OS thread naming + **`F11`** active thread telemetry for multi-CCD Ryzen diagnostics (Refs `#76`).
- **Sandboxed Offline/LAN VFS Mod Loader (`#57`), `OVUC1-` UNAC AI Chip Share Codes (`#58`) & `OVRP` v1 Sortie Telemetry Codec (`#59`, `patches/0174`, `port/acv_vfs_mods.*`, `port/acv_save_tools.*`, `port/acv_replay.*`, `docs/REPLAY_ARCHITECTURE.md`):**
  - Added deterministic priority-ordered `<title_dir>/mods/<pack>/` VFS loose-file overriding (`PS3_MOD_ROOTS`) for `OFFLINE` and `CUSTOM / LAN` sessions, hard-locked disabled with `[VFS-MOD] ONLINE_LOCKOUT` whenever launching `OVERED` or `INDEPENDENT`.
  - Added `OVUC1-` UNAC AI chip share-code export/import and `AI00x.DAT` slot validation (`acv_save_cli export-unac` / `import-unac`, plus Workshop share-code support) for *Armored Core: Verdict Day*.
  - Added clean-room `OVRP` v1 (`.ovrep`) sortie header/input-frame/state-digest recording (`PS3_SORTIE_TELEMETRY_OUT` — offline/non-competitive only) and simulation determinism architecture documentation.
- **Multi-SKU Descriptor Catalog (`#63`), Independent Voice/Subtitle VFS Selector (`#66`) & Xbox 360 Asset Parity Audit Tool (`#60`, `patches/0176`, `port/overed_sku.h`, `port/acv_voice_sub_vfs.*`, `scripts/dev/x360_parity.py`, `docs/X360_ASSET_PARITY.md`):**
  - Added a 12-SKU PS3 disc/PSN catalog (`port/overed_sku.h`) with per-SKU `PARAM.SFO` / update validator (`--list-skus`, `--validate-sku`), an independent in-game Voice (`Original` / `English` / `Japanese`) & Subtitle (`Original` / `English` / `Japanese` / `French` / `German` / `Italian` / `Spanish`) VFS router across registered multi-region dumps, and a standalone clean-room Xbox 360 XGD/XEX2/BHD5/BHF3 unpacker & PS3 asset parity tool.
- **Competitive Room Ruleset Codec (`#50`), Crossplay Conformance CI (`#53`), Per-Title Versioning (`#42`) & Support Matrix (`#38`):**
  - Added `OVCP` / `OVCA` v1 competitive room ruleset attribute codecs & agreed FPS tier lock (`30` / `60` / `90 FPS`), a standalone OveredV ↔ RPCS3 wire & World conformance test suite (`port/tests/test_crossplay_wire_conformance.c`), per-title Hub/log version headers (`ACV v0.9.14-beta [BETA]` / `ACVD v0.9.14-alpha [ALPHA]`), and [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md).
- **No game module rebuild required** when updating from `v0.9.7-beta` .. `v0.9.13-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.13-beta] - 2026-12-30

### Workshop Painted-AC Mipmap Decal Writeback Fix (`#75`) & Community Server Bookmarks / Live Status Browser (`#52`)
- **Workshop Painted-AC Mipmap Decal Writeback Sync & Overlapping Scratch Cache Fix (`#75`, `patches/0173`, `ps3emu/rsx_offrt_select.h`, `rsx_d3d12_backend.c`):**
  - Synchronized `TexCreateThread` Workshop decal/paint mipmap bake fences (`rsx_wb_should_cross_label_defer`) across in-flight `wb_sync` writeback jobs so CPU `NV3089` / `CELL_GCM_TRANSFER` mip downsamples and DXT compressions wait for GPU offscreen render-target writebacks before reading guest VRAM, while keeping mid-scene EdgeGeom (`0x810` at `n_draws > 0`) and ZPASS labels un-delayed (`#71` preserved).
  - Pre-evaluated `guest_dirty[]` and stored overlapping `OffRT` writebacks in chronological `color_write_gen` order (`rsx_wb_sort_slots_by_gen`) inside `rt_writeback_store()`, refreshed clean overlapping `s_fifo_rt_snap` entries (`rsx_wb_snap_should_refresh`) across `TexCreateThread`'s top-down `0xC200700` scratch VRAM stack (`0xBE00700` `1024x1024` overlapping `0xC100700` `512x512`), and invalidated `s_hbq` (`HOST_BUFFER` 1-draw fast-path) ranges on `rt_writeback_store()` and CPU `NV3089` writes.
- **Self-Hosted Community Server Bookmarks & Live Status Browser (`#52`, `port/acv_config.*`, `port/acv_updater.*`, `port/acv_menu.cpp`, `port/acv_menu_tooltips.h`):**
  - Added named `Custom / LAN` community server bookmarks (up to 16 profiles stored in `acv_launcher.ini`) with 1-click switching directly from the ACV & ACVD **Play Modes** screens (**`SERVERS`**) and **`Options -> System / Network`** (**`SERVER BOOKMARKS & LIVE BROWSER...`**).
  - Enforces strict per-bookmark endpoint, verified RPCN TLS host, and World Mode RSA `PublicKey.pem` isolation (rejecting built-in official keys and `*.overed.link` spoofing) and scrubs saved custom bookmark hostnames from exported bug-report diagnostics.
  - Added live pre-launch community server status probing (`probe_custom_server_status` — TCP latency ping + `/api/world/status` online pilot count and World Mode availability).
- **No game module rebuild required** when updating from `v0.9.7-beta` .. `v0.9.12-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.12-beta] - 2026-12-29

### `WorldRayCastPair` Async Teardown Guard (`#70`), Windows Multi-CCD Combat Frame-Pacing (`#71`) & Transactional Windows/Linux Self-Updater (`#40`)
- **`WorldRayCastPair` Async Worker Drain & `DL_PANIC` Guard + `flashMP3.pic` Auto-Staging (`#70`, `port/acv_entity_safety.*`, `scripts/overedv_builder.py`, `port/acv_maintenance.h`):**
  - Guarded `WorldRayCastPairManager::FlipAndDispatchBatch`, `WorldRayCastPairTask::Execute`, and `WorldRayCastPair::OnRayCastFinished` via host-side `ppu_register_function` overrides in both *Armored Core V* (`BLUS30516` v01.03) and *Armored Core: Verdict Day* (`BLUS31194` v01.02), draining in-flight `RAYCAST` (`tid=12`) jobs before slice flip/`Clear()` and retiring late callbacks cleanly when `raycast_type == 0` instead of firing `DL_PANIC("WorldRayCastPair.cpp", 292)`.
  - Fixed direct Sony `PS3UPDAT.PUP` firmware setup skipping `<title_dir>/gamedata/dev_flash/sys/external/flashMP3.pic` staging and `PS3_DEV_FLASH` export (which left `cellAdec`/`flashMP3.pic` MP3 audio silent), and added automatic non-destructive self-healing on launch and `VERIFY & REPAIR`.
- **Windows Movement/Combat Frame-Pacing & Multi-CCD Spin Contention Fixes (`#71`, `patches/0172`, `port/acv_jq_native.c`, `port/acv_edge_hooks.c`, `port/titles/acvd/acvd_edge_hooks.c`):**
  - Prevented Windows `sys_timer_usleep(30)` combat sync loops from escalating into `0.5–1.0 ms` `SetWaitableTimer` sleeps after short streaks by tightening the streak-reset gap to `50 us` and requiring `>= 256` continuous idle polls (`>= 8 ms`) before yielding to OS waitable timers on Win32.
  - Replaced cross-CCD `SwitchToThread()` spin storms on RSX label `0x20000860` with L1-cached read-only pause-polling in `acv_jqn_rsx_parked`, `64x YieldProcessor()` backoff in `spu_dma.h`, and early label wakeups in `edge_ring_wait_impl`.
  - Restricted D3D12 `rsx_submit_defer_tail_lbl_ex` cross-label `match_any_wb` deferral strictly to `0xFF0` (`cellGcmFinish`), bypassed `local_wb_coalesce` sleeps whenever a `present_this_frame` batch is already queued, and handled failed `PUTLLC` reservations inline inside `spu_atomic_lean` without stripe-lock bounce or false `[putllc]` log spam.
- **Transactional Windows/Linux Self-Updater, Zero-Dependency `DEFLATE` Extractor & Rollback Hardening (`#40`, `port/acv_update_archive.h`, `port/acv_updater.*`, `port/overedv_setup_gui.cpp`):**
  - Fixed a Windows self-updater `ERROR_SHARING_VIOLATION` (`0xC0000043`) where an unclosed `std::ifstream` on `update_stage/update.pending` caused `fs::remove(pending)` at commit time to throw and roll back newly installed binaries, fixed drive-root `safe_ancestors` reparse false positives on mounted volumes/VHDs, and cleaned up `SDL2.dll.old` after `--rollback`.
  - Replaced external `tar.exe` / PowerShell extraction with an in-process C++20 `STORE` + RFC 1951 `DEFLATE` + `CRC-32` verified extractor (`update_archive_extract_verified`) and hardened dual-title archive path protection (`overedvd_game.{so,dll}`, `build_manifest.json`, `world_backups/`, `acvd/`).
- **No game module rebuild required** when updating from `v0.9.7-beta` .. `v0.9.11-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.11-beta] - 2026-12-29

### AltiVec `vsubsws` Particle Depth-Sort Fix (`#21`), In-Hub Build/Schema/Cache Health Inspector (`#46`) & `ps3recomp` Stability Backports
- **AltiVec Big-Endian `vsubsws` Particle Depth-Sort Fix (`#21`, `patches/0171`, `ps3recomp/tools/ppu_lifter.py`, `port/acv_particle_sort_fix.h`):**
  - Fixed a big-endian vector lane defect in `ppu_lifter.py`'s `vsubsws` lowering (alongside sibling multi-byte VMX saturating, pack, and multiply-accumulate integer ops) where host little-endian `int32_t` subtraction on big-endian `ctx->vr[]` bytes corrupted Dantelion2's particle depth-sort indices (`func_0179BB40` in *Verdict Day*, `func_0167D560` in *Armored Core V*) whenever an emitter exceeded `252` active particles (`0..255` became `256..511`, indexing `1280..2559` past the inline particle vertex buffer and producing screen-filling sky triangles during close-range combat in ACVD Mission `07-8`).
  - Includes a host-side runtime detour (`port/acv_particle_sort_fix.h`) that repairs existing `overedvd_game.{dll,so}` and `overedv_game.{dll,so}` binaries automatically at module load time without requiring a game-module rebuild.
- **In-Hub Build, Schema & Shader-Cache Health Inspector (`#46`, `port/acv_maintenance.h`, `port/acv_menu.cpp`, `port/acv_menu_tooltips.h`):**
  - Added a live dual-title (`ACV` / `ACVD`) diagnostic card under **`Options -> System & Setup`** and inside **`Health & Maintenance`** displaying module ABI, `spu_schema`, lift stamps, firmware PRX images, disc/update assets, and 0-byte/stale PSO shader-cache health, paired with a non-destructive 1-click **`VERIFY & REPAIR`** action (preserving all save profiles).
- **CLI ACVD Save-Path Normalization & Upstream `ps3recomp` Stability Cherry-Picks (`port/acv_config.cpp`, `run.sh`, `scripts/build_appimage.sh`, `patches/0170`):**
  - Prevented CLI `OVERED_TITLE=acvd` launches from double-nesting `<hub_root>/acvd/acvd/gamedata` when `ACV_DEFAULT_SAVEDATA_ROOT` is unset.
  - Backported 5 standalone upstream `ps3recomp` fixes (`patches/0170`): 3-buffer D3D12 swapchain (`RSX_SWAP_IMAGES=3`) for VSync headroom, Linux untimed `sys_event_queue_receive` waiter counting, `lwmutex` acquire/release slot barriers, `cellAtrac` 32-byte zero read-ahead padding & 64-bit RIFF chunk bounds, and `[BLUS...]` / `[PS3]` bracket-folder `glob.escape` support.
- **No game module rebuild required** when updating from `v0.9.7-beta` .. `v0.9.10-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.10-beta] - 2026-12-29

### ACVD Full-Pool 256-Slot `OffRT` / `RSX_DEPTH_AS_COLOR` Tracker Fix (`#34`)
- **256-Slot Intra-Frame `rsx_lw_tracker` Parity with `MAX_OFF_RTS` (`#34`, `patches/0169`, `ps3emu/rsx_offrt_select.h`, `rsx_d3d12_backend.c`):**
  - Fixed a capacity mismatch where `RSX_LW_MAX_OFF_RTS` was capped at `64` while the D3D12 offscreen render-target pool (`MAX_OFF_RTS`) holds `256` slots, silently dropping intra-frame color write sequence tracking (`r_seq = 0`) for any `OffRT` allocated in slots `64..255` while `ZetaRT` (`16` slots) still recorded `z_seq > 0`.
  - Eliminates both `RSX_DEPTH_AS_COLOR` (`#FFFF00` yellow / 24-bit depth contour stripe) artifacts in *Armored Core: Verdict Day*:
    - **Workshop & View Mode glowing yellow left-arm / OW shoulder unit:** `TexCreateThread`'s `1024x1024` color copy pass at `0x02750000` (`slot >= 64`) now records `r_seq > z_seq` over `0x02750000`'s UV-projection `ZetaRT` before baking the final part decal sheet (`0x0C62FC00`).
    - **Sortie & AC Test Arena yellow sky and red/yellow/green mountain contour bands:** Quarter-res atmospheric/sky Gaussian blur passes reusing `0x03210000` (`320x180`, `slot >= 64`) after volumetric depth passes now record `r_seq > z_seq` and bind the blurred color `OffRT` instead of unpacking `D24S8` far-plane depth (`Z = 1.0 -> #FFFF00`) across the sky and distant terrain.
  - Added compile-time `MAX_OFF_RTS <= RSX_LW_MAX_OFF_RTS` / `MAX_ZETA <= RSX_LW_MAX_ZETA` static guards, oldest-entry eviction on full tracker tables, and `lw_zs != zs` `z_seq` isolation so dimension-incompatible depth atlases sharing a VRAM offset cannot lend intra-frame sequence priority to another `ZetaRT`.
- **No game module rebuild required** when updating from `v0.9.7-beta`, `v0.9.8-beta`, or `v0.9.9-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.9-beta] - 2026-12-28

### Hotfix: Fix `v0.9.8-beta` Boot Hang Past `FROMLOGO` on ACV & ACVD (`#34`, `#27`)
- **Dedicated `[0x4CC00000, 0x4EC00000)` Guest VM Window for 32 MB `DLStaticHeap` (`#34`, `#27`, `port/dl_static_heap.h`, `port/stubs.cpp`, `port/acv_entity_safety.*`, `patches/0168`):**
  - Fixed a `v0.9.8-beta` startup regression where allocating the 32 MB `DLStaticHeap` via `sys_memory_allocate` shifted subsequent `sys_memory_allocate` addresses by `+0x02000000`, moving ACV's (`0x40459180`) and ACVD's (`0x48859180`) `.dcx` decompressor `cellSpursEventFlag` addresses out of `SPURS_ROUND_NOTIFY_SKIP` and causing `BootDataLoad` to hang after `FROMLOGO` before reaching the Main Menu.
  - Committed the 32 MB `DLStaticHeap` slab directly via `vm_commit` in its own dedicated `< 0x50000000` high guest VM window (`[0x4CC00000, 0x4EC00000)`, right below `DLTemporaryHeap` `[0x4F000000, 0x50000000)`) so every `sys_memory_allocate` address and `SYS_MEM_USER_TOTAL` (`213 MB`) remain 100% identical to `v0.9.7-beta`, and registered the committed static-heap window with `GuestMemView` in `acv_entity_safety`.
- **Includes all fixes from `v0.9.8-beta`** (`#34` ACVD Overed Weapon Workshop Purged Left Arm & activation DoF `RSX_DEPTH_AS_COLOR` disambiguation and `#27` 32 MB `DLStaticHeap`).
- **No game module rebuild required** when updating from `v0.9.7-beta` or `v0.9.8-beta` (`spu_schema=6`, `abi=4` unchanged).

---

## [v0.9.8-beta] - 2026-12-28

### ACVD Overed Weapon RSX Depth-as-Color Disambiguation (`#34`) & 32 MB `DLStaticHeap` Enlargement (`#27`)
- **ACVD Overed Weapon Workshop Purged Left Arm & Activation Sky/DoF Artifact Fix (`#34`, `patches/0167`):**
  - Disambiguated `RSX_DEPTH_AS_COLOR` (`zeta_find_for_tex_d2c`) and `rsx_lw_tracker` (`LOCAL` vs `HOST_BUFFER` key space, temporal sequence/generation ordering, and minimum relative sub-width bounds in `rsx_offrt_select.h`) so `256x256` / `512x512` CPU-composited Overed Weapon Purged Left Arm textures and `640x360` OW activation DoF / radial-blur passes no longer bind stale `ZetaRT` depth surfaces as `R8G8` yellow/red-yellow color textures.
  - Added guest-VRAM overwrite tracking (`ZetaRT.guest_overwritten` + `zeta_seed_gsum`) on `OffRT` rewrite/writeback so recycled tile addresses never keep serving stale depth-as-color state.
- **ACV & ACVD 32 MB `DLStaticHeap` Enlargement & 240 MB User Memory Ceiling (`#27`, `port/dl_static_heap.h`, `port/stubs.cpp`, `patches/0167`):**
  - Enlarged `AppMemoryManager`'s fixed `g_DLStaticHeap` (`DLBiHeapStrategy<DLSimpleAllocator>`) from retail PS3's `4 MB` (`0x400000`) to `32 MB` (`0x02000000`) at init via `DLHeapManager` registration hook (`ACV` & `ACVD`), preventing mid-mission `DL_PANIC` (`<NULL>(274): Transaction failed`) crashes when cumulative navigation (`NVHnavUtil`) and cutscene/RB-tree allocations exceed 4 MB over multi-mission sessions.
  - Raised `SYS_MEM_USER_TOTAL` from `216 MB` to `240 MB` so retail `sys_memory_get_user_memory_size` reservations are completely unaffected by the dedicated 32 MB slab, and converted deliberate FromSoftware `0x00DEADBA` panic traps into a clean `_Exit(1)` termination after flushing panic logs.
- **No game module rebuild required** when updating from `v0.9.7-beta` (`spu_schema=6`, `abi=4` unchanged; users updating from `v0.9.6-beta` or older will still be prompted once for `spu_schema=6`).

---

## [v0.9.7-beta] - 2026-12-28

### Dynamic-Resolution Screen Stretch Fix (`#28`, `#32`), OW Giga Missile Direct-Hit Fireball (`#25`) & EdgeGeom SPU Schema 6 (`#21`, `#31`)
- **ACV Dynamic-Resolution Screen Stretch & Double/Triple HUD Feedback Loop Fix (`#28`, `#32`, `patches/0166`):**
  - Preserved intra-frame `OffRT` / `ZetaRT` submission-order tracking (`rsx_lw_tracker`) across mid-frame non-present sub-batch flushes (`!s_rf_present`, such as ZPASS occlusion query waits or label-sync bakes), resetting only after a presented batch (`s_rf_present != 0`) and invalidating slots immediately on drop/eviction/recreation.
  - Updated `off_rt_find_for_tex` and `zeta_find_for_tex` (`rsx_offrt_select.h`) so an active full-height sub-width `1024x720` render target (`best_sub_used`) beats an inactive `1280x720` render target from the previous frame (`best_exact_any`), breaking same-activity ties by write generation (`color_write_gen` / `c2d_synced_gen`). Eliminates the `1.0x -> 1.25x -> 1.5625x` compounding horizontal stretch and ghosted double/triple HUD when ACV drops horizontal dynamic resolution to `1024x720`.
  - Raised the FIFO-idle ZPASS occlusion query watchdog timeout from `15 ms` to `100 ms` (`RSX_ZQ_IDLE_MS`) and added automatic L0 system-RAM fallback for `UPLOAD` / `READBACK` D3D12 buffers on `E_OUTOFMEMORY`.
- **OW Giga Missile Direct/Proximity AC Hit Fireball Fix (`#25`, `port/acv_fps.*`, `port/titles/acvd/acvd_fps.cpp`):**
  - Restored `DamageObj` Bit-0 (`BulletHitSFX`, `0x8000000000000000`) inside `DamageObj::Update` when `ProximityFuseSensor::OnTrigger` terminates an OW Giga Missile (`BulletHitSFX` `61010` / DLC `61013`) via `OnHitTerminate` (`0x6000000000000000`), so the 35m volumetric fireball (`f0001808.ffx`) spawns on direct/proximity enemy AC hits just as it does on terrain hits.
- **ACVD Mission 07-8 LOD0 EdgeGeom Ring Wraparound & SPU Lift Cache Auto-Heal (`#21`, `#31`, `scripts/overedv_builder.py`, `port/acv_jq_native.c`, `port/acv_spu_hooks.c`, `port/titles/acvd/acvd_spu_hooks.c`, `port/acv_edge_hooks.c`, `port/titles/acvd/acvd_edge_hooks.c`):**
  - Bumped **`OVEREDV_SPU_SCHEMA` from `5` to `6`** and unlinked `.lift_ppu.stamp`, `.lift_prx.stamp`, and `.lift_spu.stamp` *before* mutating lifted files so an interrupted `v0.9.5-beta` setup (`#30`, `#33`) can never leave an unhooked SPU dispatcher lift (`[spu-smc] microstep img=1`) behind a stale stamp in `v0.9.6-beta`.
  - Enforced strict FIFO push-order 512 KB EdgeGeom output ring serialization (`0x9B28`) and parked-RSX demand-sync (`acv_jqn_rsx_parked`) across **SPURS `jq_pm` workers** as well as native geometry threads (`acv_jqn_ext_push` + `0x0128-0x012C` `acv_hook_edge_job_end_{a,b}` epilogue hook for 100%-culled partitions), preventing out-of-order SPURS ring wraps from rewinding RSX label `0x860` and overwriting undrawn LOD 0 Enemy AC index buffers.
- **One-time game module rebuild required (`spu_schema=6`):** Launching `v0.9.7-beta` will automatically prompt you to click **`BUILD GAME`** once per installed title (`ACV` / `ACVD`) to cleanly relift SPU programs and compile the new `spu_schema=6` hooks into `overedv_game` / `overedvd_game` (existing PPU/PRX caches, saves, and shader caches are preserved).

---

## [v0.9.6-beta] - 2026-12-27

### Hotfix: `BUILD GAME` / `--setup` SPU Dispatcher Lift Failure (`#30`)
- **Fixed `spu_lifter.py --bi-switch 0x5548=0x554C:43` Failure During Setup / Game Rebuild (`#30`, `patches/0165`, `port/acv_spu_hooks.c`):**
  - Removed a stray `tools/find_spu_functions.py` hunk from `v0.9.5-beta` (`patches/0165`) that shifted absolute SPU jump-table targets `< code_size` by `code_start` (`+0x3000`), breaking `BUILD GAME` / `--setup` when lifting the ACV (`spu_0001_at_01A20380`) and ACVD (`spu_0000_at_01B87900`) graphics dispatchers.
  - Added a CI regression assertion for `collect_function_pointer_tables` on `code_start > 0` SPU segments and tidied freestanding header/macro hygiene in `port/acv_spu_hooks.c`.
- Includes all features and fixes from **`v0.9.5-beta`** below (90 FPS Online, startup & background PSO/Shader Precompilation, tank-explosion `[LBL-SYNC]` stall fix, and `#28`, `#27`, `#25`, `#21`, `#18`, `#14`).

---

## [v0.9.5-beta] - 2026-12-27

> **Heads-up:** `v0.9.5-beta` is a large under-the-hood rendering, shader-precompile, memory/threading, and online high-framerate overhaul across both titles. If anything got borked along the way on your setup, please let us know on GitHub Issues with `overedv.log` attached!

### 90 FPS Online, Commercial-Grade PSO/Shader Precompilation, Tank-Explosion Stall Fix & Crash/RSX/Windows Hardening
- **90 FPS Online & Streamlined High-Framerate Modes (`port/acv_fps.*`, `port/titles/acvd/acvd_fps.cpp`, `port/acv_camera.cpp`, `patches/0162`, OveredLink):**
  - Added **90 FPS (3x, Online Ready)** support across Armored Core V and Armored Core: Verdict Day with 3x physics/turn-rate/FCS/cooldown parity, P2P `1 MiB` UDP socket buffers + multi-packet receive draining (`patches/0162`), and synchronized OveredLink 90/120 Hz relay rate-limit & `SetMemberData` support.
  - Locked **120 FPS** strictly to **Offline Singleplayer** (`120 FPS (Offline / Unstable)` — auto-clamping to `90 FPS` whenever entering an online mode) and cleaned up redundant Frame Rate & **Combat Pass Budget** (`Off` / `Balanced` / `Max`) controls so water reflections stay flicker-free even on `Max`.
- **Startup & Background PSO / Shader Precompilation (`port/acv_shader_prework.*`, `port/data/`, `patches/0163`):**
  - Embedded title-specific ACV & ACVD RSX shader/PSO pipeline manifests and added a commercial-grade startup precompilation pass with a live progress bar, `Esc`/`Enter`/`Space`/`Start` **Skip to Background** option, non-stalling background worker threads, and a **Rebuild Shader Cache** maintenance button under **Settings → System**.
- **Combat Explosion Frame-Drop Fix (`patches/0164`, `patches/0165`):**
  - Eliminated the 15–25 FPS slowdown when tanks fire or explode (such as at the start of ACV Story 00) by restricting synchronous `0xFF0` `[LBL-SYNC]` GPU drains strictly to `TexCreateThread` / thumbnail off-screen bakes that are never sampled by the live 3D scene, pooling transient `OffRT` allocations, and fast-pathing SPURS job-chain dispatch.
- **Crash, Visual & Windows/AMD Stability Fixes (`#28`, `#27`, `#25`, `#21`, `#18`, `patches/0163`–`0165`):**
  - **Dynamic-Resolution Frame Flickering (`#28`):** Fixed constant frame-flickering on Windows / RX 6650 XT when ACV drops horizontal dynamic resolution to `1024x720` (`present_src_w` / viewport scaling mismatch).
  - **Mission-Load & Mid-Mission `DLTemporaryHeap` / Thread-Stack Crashes (`#27`):** Added guest thread stack recycling in `vm_stack_alloc` (`test_vm_stack_alloc`), per-callback-thread PPU TLS isolation with automatic thread-exit cleanup, and a dedicated 16 MiB coalescing `DLTemporaryHeap` guest slab pool (`[0x4F000000, 0x50000000)`) so repeated mission loads and mid-mission `SpuPrintf` / streaming bursts cannot exhaust `DLTemporaryHeap.cpp(243)`.
  - **Mission 06-7 Giga Missile Point-Sprite Culling (`#25`):** Fixed RSX register `0x1FF4` (`NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK` bit 5 = `POINTSIZE`, previously misdecoded as `UC0` user clip plane 0) so water clip planes in missions like ACVD 06-7 no longer clip out Giga Missile point-sprite explosions, and included point-sprite state in the D3D12 PSO cache key.
  - **Workshop AC HDR Glow (`#18`):** Added FIFO-time pre-draw `OffRT` guest-VRAM checksum snapshots and full-mip cubemap face writebacks so `CubeMapBlur` never blends against stale or uninitialized guest cubemap mips when returning to the Workshop.
  - **EdgeGeom 512 KB Output Ring Wraparound (`#21`):** Rewrote native (`acv_jq_native.c`) and SPU (`acv_edge_hooks.c`, `acvd_edge_hooks.c`) RSX ring-space waiting to verify real RSX `GET` head consumption across ring wraps and kick pending RSX segments before waiting.
  - **Windows 10/11 & D3D12 Hardening:** Added an 8 ms SPURS idle gate before Win32 `Sleep(1)` (preventing 90/120 FPS mid-frame timer-granularity stalls on Windows), `1 MiB` Winsock P2P buffers, D3D12 command-queue locking across SwapChain/Overlay/3D-AC-Preview, automatic `pso_library.bin` invalidation on root-signature changes, and UTF-8 codepoint boundary safety across menus, tooltips, and setup UI.
- **Game module rebuild note:** Existing `v0.6.0`–`v0.9.4` ACV and `v0.7.0`–`v0.9.4` ACVD builds (`abi=4`, `spu_schema=5`) launch without rebuilding for 90 FPS online, shader precompilation, and `#28`/`#27`/`#25`/`#18`. **Click `BUILD GAME` (or run `--setup`) once** if you want the updated `#21` EdgeGeom SPU ring-wrap hooks compiled into `overedv_game` / `overedvd_game`.

---

## [v0.9.4-beta] - 2026-12-26

### RSX Point-Sprite Explosions, Workshop/Thumbnail & Texture-Bake Sync, Enemy-Density & Windows Hybrid-CPU Fixes
- **Giga Missile & Volumetric Point-Sprite VFX (`#25`, `patches/0159`):**
  - Wired `NV4097_SET_POINT_SIZE` (`0x1EE0`), `NV4097_SET_POINT_PARAMS_ENABLE` (`0x1EE4`), and `NV4097_SET_POINT_SPRITE_CONTROL` (`0x1EE8`), added a `gs_5_0` point-sprite quad-expansion geometry shader, and routed `RSX_PRIMITIVE_POINTS` through the D3D12 VP/FP pipeline so `Sfx_PointSpriteType0/1/2` explosion/smoke clouds (such as ACVD's Giga Missile fireball and mushroom cloud) render properly.
- **Enemy AC Texture Bakes & AC/UNAC Data Thumbnails (`#19`, `#26`, `patches/0158`, `patches/0160`):**
  - Replaced the blanket `>128`-draw scene cutoff from `v0.9.3-beta` with per-`OffRT` `sampled_scene_frame` tracking (including `NV3089` ping-pong chain propagation) so GPU-only in-scene post RTs stay stall-free while `TexCreateThread` AC part bakes (`#19`) and Workshop AC/UNAC save thumbnails (`#26`) always write back and synchronize on label `0xFF0`.
- **Workshop AC Glow Fix (`#18`, `patches/0160`):**
  - Guarded deferred `rt_writeback_store()` against overwriting newly streamed guest VRAM assets (preventing stale world-map/debriefing translucent pixels from poisoning the Workshop's 1-shot reciprocal-alpha RGBM cubemap `CubeMapBlur` pass), enforced mip-count checks on `vp_upload_tex_slot()`'s same-frame fast-path, and clamped PS3 `s10e5` exponent-31 `FP16` values to `±65504.0` on upload.
- **EdgeGeom SPURS Fallback Ring Serialization (`#21`, `port/acv_jq_native.c`, `port/acv_spu_hooks.c`, `port/titles/acvd/acvd_spu_hooks.c`):**
  - Serialized non-runner SPURS fallback workers against `acv_jq_native`'s 512 KB VRAM output ring allocator and drained outstanding native jobs before fallback to prevent ring wraparound corruption.
- **High-Enemy-Density FPS & Windows Hybrid-CPU / 8 GB GPU Fixes (`#14`, `#10`, `patches/0161`, `port/acv_jq_native.c`):**
  - Raised `VP_TEX_SLOTS` from `1024` to `4096` (`VP_TEX_HASH` `16384`) and properly retired evicted texture resources so high-enemy-density missions never cross a 1,024-texture eviction/SRV-cache-drain cliff.
  - Released one-time `OffRT.up` staging buffers immediately after seeding (saving ~1.2–2.5 GB of committed memory at 300% / 4K scale on 8 GB GPUs) and reduced `d3d12_zq_poll` idle ZPASS flush timeout from `150 ms` to `15 ms`.
  - Added `(Group, CoreIndex)` SMT-sibling asymmetry P-core detection for Windows 10 on Intel 12th/13th/14th-gen hybrid CPUs (where `EfficiencyClass` reports `0`), applied P-core preference to `acv_jq_native` and SPURS workers, and raised `RSX_FIFO` / `RSX_SUB` to `THREAD_PRIORITY_ABOVE_NORMAL` on Windows.
- **No game module rebuild required** for existing `v0.6.0`–`v0.9.3` ACV or `v0.7.0`–`v0.9.3` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.9.3-beta] - 2026-12-25

### 120 FPS (Offline), Live Performance Mode, Model & Shadow Detail, 1:1 Sniper Aim, Diagnostics & Standalone Audio
- **120 FPS (Offline) & High-Frame-Rate Optimizations (`port/`, `patches/0146`–`0155`):**
  - Added an experimental **120 FPS (Offline)** mode for both Armored Core V and Armored Core: Verdict Day with high-resolution vblank pacing, `0.1 ms` delta-time precision, AVX2 EdgeGeom hooks, SPU1 flush hooks, div-free texture checksums, sparse SRV prepass, and `-O3` / `x86-64-v3` host & module optimizations.
  - Added live **Performance Mode** (`Off` / `Balanced` / `Max`) and **Model & Shadow Detail** controls, plus hardware polygon-offset depth bias and hardware stencil test support (`#23`).
- **Controls, Visual Clarity, Audio & Bug Reporting (`#19`, `#20`, `#21`, `#22`, `#24`):**
  - Added 1:1 sniper scope mouse aim scaling, mouse wheel & OEM punctuation key rebinding, dark-map Scan Mode clarity filter support (`#22`), multi-TOC `setjmp` lifter support for ACVD Lua unwinding (`#20`), main-memory dynamic vertex fetch bypass (`#21`), non-square pow2 texture bake label-sync (`#19`), standalone `flashMP3.pic` setup copy (`#24`), and automatic scrubbed log attachments in **Report a Bug**.

---

## [v0.9.2-beta] - 2026-12-22

### RSX Shader Cache Isolation, Workshop & Cutscene Fixes, ACVD Playtime Tracking
- **Per-Title Shader Cache & PSO Prebuild Isolation (`#15`, `patches/0140`, `port/acv_menu.cpp`):**
  - Made `shader_cache_dir()` follow live `PS3_SHADER_CACHE` updates, deferred PSO library/manifest loading during multi-title Hub boot (`OVEREDV_SETUP_ONLY=1`), and added `rsx_d3d12_reload_pipeline_cache()` right before launching the chosen title.
  - Fixes ACV performance regressions and cross-title shader recompile storms caused by ACVD writing into ACV's `shader_cache` / `pso_manifest.bin` since `v0.7.2`. *(Tip: delete your old mixed `shader_cache/pso_manifest.bin` once after updating so both titles start with clean, separate caches.)*
- **Workshop Pink/Glowing AC Fix (`#18`, `patches/0140`):**
  - Excluded DXT1/2/3/4/5 compressed textures (`0x86`/`0x87`/`0x88`) from `OffRT` aliasing, expanded `off_rt_is_local_bake()` to cover non-square power-of-two RGBA8 AC texture bakes (`1024x512`, `512x256`, `256x128`, `32x32`), and sanitized FP16 NaN/Inf bit patterns when seeding new `R16G16B16A16_FLOAT` `OffRT`s from guest VRAM.
- **Cutscene Framerate Drop Fix (`#16`, `patches/0140`):**
  - Skipped unnecessary scaled GPU downscale + CPU staging readback passes on non-bake 16:9 cutscene post-process targets (`320x180` / `160x90` DoF/bloom buffers) in `rt_writeback_record()`.
- **ACVD Save Playtime Tracking (`#17`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Added per-profile sidecar playtime tracking (`overedv_playtime.txt` outside `BLUS31194*` save folders) for Armored Core: Verdict Day, flushing every 60s and on Return to Launcher / Quit / shutdown.
- **No game module rebuild required** for existing `v0.6.0`–`v0.9.1` ACV or `v0.7.0`–`v0.9.1` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.9.1-beta] - 2026-12-22

### Launcher Hub & Save Select UI Polish
- **Symmetric ACV / ACVD Launch Hub Cards (`port/acv_menu.cpp`):**
  - Unified card styling, logo sizing, maturity badges (`BETA` / `ALPHA`), and action prompts (`READY TO PLAY` / `SELECT PLAY MODE >`) across Armored Core V and Armored Core: Verdict Day, removing stale VD-only version/mode fluff.
  - Added a stark 1px red `X` overlay across uninstalled game cards with centered *"Armored Core V Not Installed"* / *"Armored Core: Verdict Day Not Installed"* labels.
- **Holographic 3D AC Background Headshots (`port/acv_ac_preview_d3d12.{h,c}`, `port/acv_flver_loader.cpp`, `port/acv_menu.cpp`):**
  - Rendered each title's 3D AC headshot behind its Hub logo with a cyan-ice holographic projection shader (Fresnel edge glow + scanlines), matched zoom (`26°` / `4.2m`), matched vertical neck/visor anchor, and static mirrored 3/4 angles (`+0.46` / `-0.46 rad`).
- **Play Select Inactive Column Half-Fade (`port/acv_menu.cpp`):**
  - Smoothly half-fades (`0.45` opacity) the inactive Overed Account or Independent Saves column when hovering or gamepad-focusing the opposing column on both ACV and ACVD Play Select screens.
- **No game module rebuild required** for existing `v0.6.0`–`v0.9.0` ACV or `v0.7.0`–`v0.9.0` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.9.0-beta] - 2026-12-22

### Phase M4: Armored Core: Verdict Day Verdict War World Mode (`vd.overed.link`) & Combat Stability
- **Armored Core: Verdict Day Verdict War World Mode (`vd.overed.link`) (`port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`, `port/titles/acvd/`, `patches/0137`–`0139`):**
  - Enabled **Verdict War World Mode** in the OveredV Hub & launcher against `vd.overed.link:50011` with live regulation CDN (`v1.02 r1.03`), Welcome Screen, Team creation & Team Session entry, Faction selection, Leaderboards, and full Online Shop (462 parts + 578 decals/workshop items).
  - Implemented `cellJpgEnc` HLE (`patches/0137`) for ACVD emblem/screenshot JPEG encoding.
  - Fixed `dev_hdd1/cache` syscache directory creation and live `PS3_HDD0_ROOT` / `PS3_HDD1_ROOT` reads across in-process title switches (`patches/0138`).
  - Fixed `sceNpSignalingCreateCtx` to auto-initialize signaling implicitly like PS3 firmware and allocate 1-based context IDs (`patches/0139`), resolving Step 3/4 *"Failed to join session."* after creating a team.
- **Combat Stability — ACV/ACVD `DamageObj` & Entity Refcount Fix (`#14`, `port/acv_ppu_hooks.cpp`, `port/titles/acvd/acvd_ppu_hooks.cpp`):**
  - Made ACV Entity refcount increments/decrements atomic and guarded `DamageObj` use-after-free races during multi-enemy missile/rocket/blade combat (`#14`).
- **Setup & Multi-World Infrastructure (`port/acv_config.cpp`, `port/acv_menu.cpp`, `scripts/overedv_builder.py`):**
  - Inferred RPCS3 root automatically from saved `PS3_DEV_FLASH` / `PS3_VFS_ROOT` in `paths.env`, added Windows `rpcs3.exe` auto-discovery regression tests, and added Wave 3 HTTPS & multi-world client seams.
- **No game module rebuild required** for existing `v0.6.0`–`v0.8.2` ACV or `v0.7.0`–`v0.8.2` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.8.2-beta] - 2026-12-21

### Hotfix: Inline Hub "Browse RPCS3" AppImage Picker & KDE `kdialog` Filters
- **Fixed "Browse RPCS3" Hiding `.AppImage` / Executable Files (`port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`):**
  - Inline Hub Setup's **Browse RPCS3** button (`ACT_SETUP_BROWSE_RPCS3`) previously opened a directory-only dialog (`pick_file = false`), preventing users from selecting `rpcs3-*.AppImage`, `rpcs3`, or `rpcs3.exe`. Switched to a file picker with case-insensitive RPCS3 executable filters + `All Files (*)`.
  - Fixed all inline Hub Linux `kdialog` filter strings (`ISO`, `Update / EBOOT`, `RPCS3`, `Import Settings`) to use Qt `QFileDialog::setNameFilter` syntax (`Label (globs);;All Files (*)`) instead of legacy KDE4 `|` syntax.
- **Portable RPCS3 `.AppImage.home` Auto-Discovery (`scripts/overedv_builder.py`, `port/acv_config.cpp`):**
  - Selecting an RPCS3 `.AppImage` now also searches its sibling `<AppImage>.home/.config/rpcs3` and parent directory so `dev_flash`, `BLUS31194_DLC`, and RPCS3 saves are detected automatically alongside the AppImage.
- **No game module rebuild required** for existing `v0.6.0`–`v0.8.1` ACV or `v0.7.0`–`v0.8.1` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.8.1-beta] - 2026-12-21

### Pre-M4 Full-Sweep Security, Save Safety, Multi-Title Isolation & RSX/ACVD Hardening
- **Online Anti-Cheat & DevTools Fail-Closed Locks (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/acv_devtools.cpp`, `port/titles/acvd/acvd_devtools.cpp`):**
  - Separated `is_online_session()` from optional `is_competitive_online()` so **DevTools** and online session locks stay enforced across **every** online mode (OVERED, Independent, and Custom/LAN) for both Armored Core V and Armored Core: Verdict Day, backed by independent fail-closed online environment checks inside every devtools hook.
- **Multi-Title Save Backup & Uninstall Safety (`port/acv_maintenance.h`, `port/acv_config.cpp`, `port/acv_save_tools_internal.h`, `port/acv_share_codes.cpp`):**
  - **Backup All Saves (`.zip`)** now backs up **both** Armored Core V (`gamedata/{savedata,profiles}`) and Armored Core: Verdict Day (`acvd/gamedata/{savedata,profiles}` under `acvd/` in the archive).
  - Portable uninstall now requires OveredV-specific markers before deleting generic sibling directories (`tools/`, `work/`, `setup/`, `support/`), carryover `PARAM.SFO` writes are atomic, `.rifkey` writes reject symlinks, save scanning uses lazy UTF-8 traversal, and ACV share-code buffers are bounds-guarded.
- **Multi-Title Launcher, Wrapper & Online/TLS Hardening (`patches/0135`, `port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`, `scripts/build_appimage.sh`, `scripts/overedv_builder.py`, `.github/workflows/release.yml`):**
  - Derived ACVD default RPCN `service_id` (`UP0700-BLUS31194_00`) and presence title from `NPWR04749_00`, enforced TLS certificate verification on `vd.overed.link` (and trailing-dot FQDNs), and scoped `CAST_MULTICAST_TEAM` to matching local room teammates.
  - Eliminated Hub ACVD→ACV environment leakage (`HDD0`/`HDD1`/`SAVEDATA`/`SHADER_CACHE`/`RIF_KEY`), gated ACVD World Mode across all launcher/CLI entry paths until Phase M4, fixed Windows supervised ACVD restart & `OVEREDV_DATA_DIR` relaunch hygiene, fixed Linux `AppRun` flag parsing & explicit ELF/ACVD VFS fallback, and extended clean-room release scanners to reject both `overedv_game.*` and `overedvd_game.*`.
- **RSX HDR / Cubemap & ACVD Runtime Stability (`patches/0136`, `port/titles/acvd/`, `port/acv_fps.cpp`, `port/acv_jq_native.c`, `port/acv_input.cpp`):**
  - Preserved `NV3089` `HOST_BUFFER` isolation, routed guest-vs-host HDR format conversion cleanly through `off_rt_blit_scaled()`, and fixed cubemap linear mip gating & FP16/FP32 TPG hazard spans.
  - Hardened ACVD camera/PPU hooks (bounded occlusion tables, refcounted frustum mutex, atomic 64-bit pre-committed mailbox, live title-switch sync), FPS tracker concurrency + ACVD `eff_comp` pad repeat sync + guest stack bounds, SPU/EdgeGeometry/JobQueue native bounds & atomics, and cursor-hide atomic sync.
- **No game module rebuild required** for existing `v0.6.0`–`v0.8.0` ACV or `v0.7.0`–`v0.8.0` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.8.0-beta] - 2026-12-21

### Phase M3: Armored Core: Verdict Day Online Free Battle, Co-op & RPCS3 Crossplay
- **Armored Core: Verdict Day (`BLUS31194` v01.02) Online Free Battle, Co-op, Hardcore Boards & RPCS3 Crossplay (`port/overed_title.h`, `port/acv_menu.cpp`, `port/acv_menu_tooltips.h`, `port/titles/acvd/`):**
  - Unlocked ACVD online play modes through multi-title **OveredLink** (`v.overed.link` / `vd.overed.link`) while keeping **Verdict War World Mode** cleanly gated to Phase M4 (`ACV_WORLD_SERVER` cleared for ACVD).
  - Upgraded the ACVD Hub card (`ONLINE + SP` / `READY (ONLINE + SP)`) and Play Modes screen to the full 2-column online layout: **Overed Account** (`PLAY FREE BATTLE`, `VERDICT WAR COMING SOON (M4)`, `FRIENDS`) paired with **Independent / Offline Saves** (`NET: RELAY`, `NET: OFFLINE`, `NET: CUSTOM / LAN`).
  - Unified Overed RPCN credential scoping across `v.overed.link` and `vd.overed.link` so both titles share one pilot account, friends list, and forced-relay crossplay with RPCS3, while applying competitive online locks uniformly to both titles.
  - Preserved direct-CLI `PS3_SAVEDATA_ROOT` / `PS3_HDD0_ROOT` overrides on `ACV_SKIP_MENU=1` launches without interfering with interactive Hub title/profile switching.
- **Standalone `OveredVD` Repository Retired:** Consolidated fully into `OveredV` (`shameless-vibecoder/OveredVD` archived).
- **No game module rebuild required** for existing `v0.6.0`–`v0.7.2` ACV or `v0.7.0`–`v0.7.2` ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.7.2-beta] - 2026-12-21

### Hotfix: Multi-Title ACVD Boot Crash (`#13`) & Smart Mouse Cursor Hiding (`#12`)
- **Fixed Instant ACVD Boot Crash When Armored Core V Is Also Installed (`#13`, `port/overedv_setup_gui.cpp`, `scripts/build_appimage.sh`, `port/acv_menu.cpp`, `port/stubs.cpp`):**
  - Previously, `OveredV.exe` (Windows) and `AppRun` (Linux AppImage) pre-bound and `dlopen`'d Armored Core V's `overedv_game.dll/.so` before opening the Overed Hub; clicking **Play** on Armored Core: Verdict Day respawned the wrapper binary, which overwrote `PS3_GAME_MODULE` back to ACV's DLL and caused `acvd_game_host` to refuse the module with 260 missing `BLUS31194` functions.
  - Interactive launches on both Windows and Linux now boot directly into **Deferred Multi-Title Hub Mode** (`OVEREDV_SETUP_ONLY=1`), initializing saved `acv_launcher.ini` graphics/display/audio settings via `ps3_title_launch()` before RSX/D3D12 startup and loading only the selected title's game module (`overedv_game.dll/.so` or `acvd/overedvd_game.dll/.so`) in-process without wrapper respawn.
  - Also made `win_game_ready()` / `AppRun` title-aware for direct CLI / `OVERED_TITLE=acvd` boots, prevented ACV's `.rap` `PS3_RIF_KEY` from leaking into ACVD, preserved `Skip Launcher` and in-game `Apply & Restart` for both ACV and ACVD, and fixed direct-CLI ACVD fallback re-exec to spawn the host binary directly.
- **Smart Mouse Cursor Auto-Hide When Unused (`#12`, `port/acv_input.{h,cpp}`, `port/tests/test_acv_input.cpp`):**
  - **KB+M Controls = OFF:** Automatically hides the mouse cursor in-game while keeping it visible whenever the Overed Hub or `ESC` / `F1` overlay is open.
  - **KB+M Controls = ON + Mouse-Look Camera = OFF:** Automatically hides the mouse cursor during active 3D gameplay and restores it in the Garage, interactive menus, Pause menu, and OveredV overlay (works on both Linux SDL2 and Windows `WM_SETCURSOR` / foreground client area).
- **No game module rebuild required** for existing `v0.6.0`–`v0.7.1` ACV or ACVD builds (`spu_schema=5`, `abi=4` unchanged).

---

## [v0.7.1-beta] - 2026-12-21

### Armored Core: Verdict Day (`ALPHA 2` Singleplayer QoL + 60 FPS) & Shared ACV/ACVD Fixes
- **Armored Core: Verdict Day (`BLUS31194` v01.02) — Alpha 2 Singleplayer QoL (`port/titles/acvd/`, `port/acv_menu.cpp`):**
  - **Dynamic-`dt` 30 / 60 FPS Gameplay & UNAC/AI Physics Parity (`port/titles/acvd/acvd_fps.{h,cpp}`):** Full 60 FPS flip-controller override with dynamic-`dt` Havok step, vertical air drag, blade swept-capsule hitshape guard, tangential collision braking, Overed Weapon decay/charge pacing, camera follow smoothing, menu auto-repeat scaling, and UNAC/AI 30 Hz countdown pacing.
  - **Native 16:10 / 21:9 / 32:9 Ultrawide, Custom FOV & Occlusion Cull Fixes (`port/titles/acvd/acvd_camera.{h,cpp}`, `port/titles/acvd/acvd_ppu_hooks.c`):** Fixed deferred render-thread 3D aspect stretching (`0x00A321F0`), widened scene/world/garage frustum culling, fixed ultrawide/FOV/60 FPS occlusion geometry flicker (`0x00A37D78`, `0x011E4830`, `0x011E4214`), and centered the Welcome Screen `"Start Game"` / `"Loading..."` prompts.
  - **KB+M Mouse Menus, Dynamic Glyphs, Visual Clarity & DevTools (`port/titles/acvd/acvd_ui_mouse.{h,cpp}`, `port/acv_glyphs.cpp`, `port/acv_visual_clarity.cpp`, `port/titles/acvd/acvd_devtools.{h,cpp}`):** Full mouse navigation across ACVD menus (including Mission Select crosshair tracking, AC Test settings, Workshop drag-to-orbit, and Emblem/Decal editors), dynamic KB+M / PlayStation / Xbox / Steam Deck prompts, Scan Mode / distortion visual clarity toggles, and offline DevTools.
  - **Hub 3D ACVD Preview, Logo & Save/UNAC Tools (`port/acv_ac_loadout.cpp`, `port/acv_flver_loader.cpp`, `port/acv_save_*.cpp`, `port/acv_share_codes.cpp`):** Added live 3D garage-posed ACVD preview and ACVD Hub logo, fixed Return-to-Launcher preserving `OVEREDV_DATA_DIR`, and extended Save Profiles, Backups, `+ PVP-READY CLONE`, and `OVAC1-`/`OVEM1-` share codes to ACVD.
  - **Read-Only Armored Core V → Verdict Day Save Transfer (`patches/0132`, `port/acv_menu.cpp`, `port/acv_config.cpp`):** Added `PS3_SAVEDATA_IMPORT_ROOT` read-only fallback in `cellSaveData` with real `statGet.sizeKB` computation so ACVD can natively import your ACV save without copying or mutating ACV files.
- **60 FPS Boost Charge (Kick) Parity Fix — Both ACV & ACVD (`port/acv_fps.{h,cpp}`, `port/titles/acvd/acvd_fps.cpp`, `port/tests/test_acv_fps.cpp`):**
  - Fixed 60 FPS kicks (especially Medium Bipeds vs Tanks) missing targets that hit reliably on 30 FPS: `KickAction::Update` (`0x00AC5E80` ACV / `0x00AC06E0` ACVD) lost 2 frames of TAE ID 15 (`[40.0..46.0]`) lead across State 0/1 entry and exited 16.7 ms early at 60 FPS, leaving 0 active Kick `DamageObj` frames. Restored exact 30 FPS `max_dur` exit timing + safe TAE phase lead (guarded against skipping events) and tightened `DamageObj::SetTransform` kick-reach compensation to only touch the kicking AC's melee hitbox (never enemy projectiles).
- **RSX D3D12 Workshop Cubemap Bloom & Emblem Thumbnail Fixes (`patches/0131`, `patches/0133`, `patches/0134`):**
  - Fixed blinding cyan/pink/white AC bloom in ACVD Workshop after visiting `DesignScene` / `Select Emblem` (fixed `s_down_srv` per-frame-parity slot sizing, cubemap sampler cache key & disabled forced anisotropy on cubemaps, invalidated `cur_bf_valid` after `cube_sync_from_offrt`, tightened `rt_writeback_store` alias/face-mip checksum guards so VRAM reuse drops stale cubemaps, and ranked `off_rt_find_for_tex` by newest `color_write_gen`).
  - Fixed blank imported ACV emblem thumbnails in ACVD via pitch-aware NV3089 destination OffRT ranking (`patches/0133`).
- **Module Rebuild Notes:**
  - **Armored Core V:** No game module rebuild required for `v0.6.0`–`v0.7.0` users (`spu_schema=5`, `abi=4` unchanged).
  - **Armored Core: Verdict Day:** Existing Alpha 1 (`v0.7.0-beta`) builds continue to run as-is; users playing at **21:9 / 32:9 Ultrawide** can optionally run **Maintenance → Force Rebuild** under ACVD to pick up the 3 new ultrawide frustum-culling native PPU hooks (`acvd_ppu_hooks.c`).

---

## [v0.7.0-beta] - 2026-12-20

### Unified Multi-Title Hub: Armored Core V (`BETA`) + Armored Core: Verdict Day (`ALPHA 1` Singleplayer)
- **Armored Core: Verdict Day (`BLUS31194` v01.02) — Singleplayer Alpha 1 (`port/titles/acvd/`, `scripts/acvd_spu_table.json`):**
  - **One App, Two Games:** The Overed Hub now supports both **Armored Core V (`BETA`)** and **Armored Core: Verdict Day (`ALPHA`)** from a single `OveredV` binary (`OveredV-x86_64.AppImage` / `OveredV-win64.zip`). Existing ACV installs keep their exact root layout (`overedv_game.so/.dll`, `gamedata/`); ACVD builds and saves cleanly in an isolated `acvd/` subdirectory while sharing `tools/` (portable LLVM, Python, firmware) so nothing is downloaded twice.
  - **Inline 4-Box Setup & Local Builder (`scripts/overedv_builder.py --title acvd`):** Auto-downloads and cryptographically verifies Sony CDN Update `01.02` for US `BLUS31194`, stages optional `BLUS31194_DLC` & `.rap` files, imports RPCS3 saves, and compiles `acvd/overedvd_game.so/.dll` with `JOBCRT Ver14` SPU hooks, SSE4.1/FMA EdgeGeometry hooks, and the 6-thread native geometry runner (`port/acv_jq_native.c`).
  - **ACVD Singleplayer Alpha Play Screen & Boot Polish:** Dedicated offline launch flow (`Online & Verdict War [ON HOLD]` while singleplayer matures), automatic offline boot-nag skip (`30000`/`30023`/`30124`), Welcome screen notice patch, and full 7-folder `BLUS31194*` save/autosave support.
  - *Known Alpha 1 Limitations (targeted for Alpha 2 / M2):* ACVD currently runs at stock 30 FPS / stock 16:9 / stock UI controls, outdoor Workshop shows excessive pink bloom on metallic ACs, and ACVD 3D Hub preview / 60 FPS / Ultrawide / UNAC KB+M / DLC `.rifkey` auto-derivation are next up in M2.
- **Shared Runtime & Multi-Title Patches (`patches/0127..0130`, `port/overed_title.h`):**
  - Added SDK 4.50 `cellHttp`/`cellHttpUtil`/`cellMsgDialogOpenErrorCode`/`sys_net_abort_socket` NIDs, multi-TOC PPU lifter stubs, runtime `PS3_NP_COMM_ID`/`PS3_NP_SERVICE_ID`/`PS3_NP_PRESENCE_*` parameterization, disc `cellGameBootCheck` content-permit handling, and GPU-direct dynamic cubemap OffRT synchronization (`MAX_OFF_RTS 256`).
  - Introduced `overed::TitleDescriptor` & `overed::TitleHooks` dispatch so zero `BLUS30516` virtual addresses can activate during a `BLUS31194` session.
- **Hub Reliability & Isolation Fixes (`port/acv_menu.cpp`, `port/acv_ac_loadout.cpp`, `port/acv_emblem_tex.cpp`):**
  - Fixed a `g_menu.mtx` self-deadlock in `acv_launcher_prework()` during zero-restart deferred Hub-to-game launches.
  - Isolated ACV vs ACVD disc artwork/logo scanning so ACVD disc files never contaminate ACV's Hub card or header.
- **No ACV game module rebuild required for `v0.6.0`–`v0.6.6` users (`spu_schema=5`, `abi=4` unchanged).**

---

## [v0.6.6-beta] - 2026-12-19

### Full-Stack Security, Reliability & Runtime Hardening Pass
- **Windows Windowing, Update & Rollback Hardening (`port/acv_input.cpp`, `port/overedv_setup_gui.cpp`, `scripts/build_appimage.sh`, `scripts/overedv_builder.py`):**
  - **Win32 Message Collision Fix:** Moved `acv_input` relative-mouse/drag-capture messages from `WM_APP + 0x54 / 0x55` to `WM_APP + 0x70 / 0x71`, eliminating the collision with `WM_RSX_DISPLAY` / `WM_RSX_WINDOW_SIZE` on Windows.
  - **Transactional Update & Rollback:** Hardened Windows `win_apply_pending_update` (records `update.applied` before clearing pending state / staging rollback) and `win_apply_pending_rollback` (reparse-point validation, transactional rename-to-`.old` for locked `SDL2.dll`/`OveredV.exe`, undo-all on partial failure), wired Linux `--rollback` in both `AppRun` and `overedv-setup`, pinned `appimagetool` to `1.9.1` with SHA-256 verification, and rejected symlink ZIP entries in `overedv_builder.py`.
- **Launcher Safety, Settings Import & Maintenance Hardening (`port/acv_maintenance.h`, `port/acv_config.cpp`, `port/acv_menu.cpp`, `port/acv_updater.cpp`):**
  - **Safe Mode & Display Revert Integrity:** `--safe-mode` now blocks `config_save()` so session recovery overrides never overwrite your persisted `acv_launcher.ini`; switching Monitor or Exclusive Fullscreen defers saving to disk until you confirm **Keep Display Changes**.
  - **Settings Import & Uninstall Hardening:** Sanitizing `.ini` export/import now strips and preserves local server/network/TLS keys (`custom_server_*`, `custom_insecure_tls`, `world_server_*`, `gamedata_root`) and applies live settings immediately after resetting omitted keys to defaults. Uninstalling requires OveredV-specific markers, acquires the single-instance lock, preserves `gamedata/PS3_GAME`, scrubs in-memory credentials on success, and cleans `work/obj_split` / caches.
  - **Atomic File I/O & Scrubbing:** Exclusive `O_CREAT|O_EXCL|O_NOFOLLOW` + `fsync` / `CreateFileW(CREATE_NEW|FILE_FLAG_OPEN_REPARSE_POINT)` atomic writes, stricter `acv_paths.env` POSIX quoting & exact JSON int checks in `verify_installation`, Windows usernames with spaces scrubbed in support bundles, and sanitized Linux `curl -q` env in Connection Self-Test.
- **3D AC Preview & Online Weapon/Save Hardening (`port/acv_ac_loadout.cpp`, `port/acv_flver_loader.cpp`, `port/acv_world.cpp`):**
  - Rejects non-finite (`NaN`/`Inf`) decal coordinates, supports independent Left/Right arm decals when arms share one FLVER material, clears stale 3D previews cleanly on load failure, generalizes poisoned `BulletParam+0x08` auto-heal across all projectile types `1..11`, and fails closed on foreign-account World save slots and companion `PAINT`/`DESDOC` backup errors.
- **RSX GPU TDR, Audio, GPU Picker & Kernel Patch (`patches/0126-audit-v066-rsx-tdr-audio-gpu-lwm-fixes.patch`):**
  - Detects `UINT64_MAX` device removal (TDR) and spurious wakeups in `wait_for_gpu()`, gates writeback stores & tail labels on GPU drain success, drains deferred `s_wb_pending` before CPU `NV3089` writes, invokes screenshot callbacks on every error path, updates frozen `ps3_setenv` env cache + non-CPU Vulkan GPU index mapping in `rsx_vkd3d_dxgi.c`, prefers exact DXGI GPU name match, resolves long (>127B) PipeWire/WASAPI audio device names with SDL2 reopen backoff, and returns `CELL_EINVAL`/`CELL_EKRESOURCE` in `sys_lwmutex_*`.
- **No game module rebuild required for `v0.6.0`–`v0.6.5` users (`spu_schema=5`, `abi=4` unchanged).**

---

## [v0.6.5-beta] - 2026-12-19

### 3D Launcher AC Preview Polish & Online / Mercenary Laser Blade Fix
- **3D Launcher AC Preview Overhaul (`port/acv_ac_preview_d3d12.{h,c}`, `port/acv_flver_loader.{h,cpp}`, `port/acv_ac_loadout.{h,cpp}`, `port/acv_emblem_tex.{h,cpp}`):**
  - **Accurate AC Paint Mapping:** Aligned `GPROG.DAT` paint slot ordering (`Main / Sub / Support / Joint / Optional / Glow` + Head zone 0 extra) with ACV's RSX shader (`func_01059D60`) and implemented ACV's Hard Light (`step(pcol, 0.5)`) tint compositing so the Hub preview matches your in-game Garage AC.
  - **Equipped AC Decals on 3D Preview:** Loaded and composited equipped `GPROG.DAT` / `PAINT` decal layers onto per-part decal atlases rendered directly onto the 3D AC mesh via `UV1` / SRV slot 4.
  - **Warmer Front-Lit Garage Lighting:** Rebalanced key/fill/rim light directions, temperatures, and hangar bay backdrop tones for warmer three-quarter front illumination instead of cool backlighting.
- **Online & Mercenary Registration Laser Blade Fix (`port/acv_world.{h,cpp}`, `port/acv_game_calls.h`):**
  - **Missing Blade Beam & Hitbox Fix:** Backfills omitted server `ACVItemData.F6` (`BulletItem`) and `F7` (`ExplodeData`) payloads across all 5 `AcvServerClient` item/shop unpackers from live `regulation.bnd` (`BulletParam` / `ExplodeParam`) while preserving server-provided fields verbatim — restoring full laser blade beams, thermal plasma waves, and melee hitboxes at 30 FPS and 60 FPS in Online Workshop and Mercenary Registration standby.
  - **Automatic Poisoned-Save Healing:** Mode-independent `PartHolder::SetServerPartsParam` healing automatically repairs already-zeroed `BulletBlade` (`len`/`width <= 0`) and `ExplodeParam` radii loaded from earlier online `GPROG.DAT` saves across Offline, Independent, and World Mode.
- **No game module rebuild required for `v0.6.0`–`v0.6.4` users (`spu_schema=5`, `abi=4` unchanged).**

---

## [v0.6.4-beta] - 2026-12-19

### Hardware, Audio, Input, Recovery, OS Integration & Screenshot Pack (Linux + Windows)
- **GPU Adapter, Windowed Size, UI Scale & 10-Second Display Auto-Revert (`patches/0125`, `port/acv_menu.cpp`, `port/acv_config.{h,cpp}`):**
  - **GPU / Adapter Picker:** Enumerates hardware DXGI adapters on Windows and Vulkan GPUs via vkd3d on Linux (`RSX_GPU_ADAPTER`), allowing hybrid/dual-GPU laptops to pin a specific discrete GPU directly in **Options → Display & Audio**.
  - **Windowed Size & UI Text Scale:** Added live **Windowed Size** (`Auto 1280x720`, `1600x900`, `1920x1080`, `2560x1440` decoupled from internal `RSX_SCALE`) and live **UI Text Scale** (`90%`, `100%`, `115%`, `125%`) across both Hub and In-Game Overlay.
  - **Display Auto-Revert Modal:** Switching **Monitor** or entering **Exclusive Fullscreen** now displays a 10-second *"Keep Display Changes?"* confirmation modal that automatically reverts on timeout or `ESC`.
- **Live Master Volume & Audio Output Device Picker (`patches/0125`, `cellAudio.c`):**
  - Added lock-free **Master Volume** (`0%..100%` gauge bar) and live **Audio Output Device** switching (`System Default` or any active speaker/headset) across both **Linux (SDL2)** and **Windows (WASAPI)** without restarting or disturbing mixer pacing.
- **Live Controller Picker, Rumble Toggle & Analog Stick Deadzone (`port/acv_menu.cpp`, `port/acv_config.{h,cpp}`):**
  - Added live **Preferred Controller** (`PAD_CONTROLLER` — prevents HOTAS/wheels/pedals from stealing Player 1), **Controller Rumble** (`ON/OFF`), and **Analog Stick Deadzone** (`5%..40%`) directly in **Options → Controls** (Hub & In-Game Overlay).
- **Recovery, Verification, Shortcuts, Rollback, Settings Portability & Diagnostics (`port/acv_maintenance.h`, `port/acv_updater.{h,cpp}`, `port/overedv_setup_gui.cpp`, `scripts/build_appimage.sh`):**
  - **`--safe-mode` Recovery Boot & Global Reset All Settings:** Launch with `--safe-mode` (or via the Safe Mode shortcut action) to boot in Windowed 720p / primary monitor / Balanced / 30 FPS without wiping your INI; added 2-step **Reset All Settings** in Maintenance (preserves saves, World bindings, and RPCN logins).
  - **Verify Installation Integrity:** 7-check integrity report inside Maintenance checking `overedv_game`, `build_manifest.json` (`abi=4`, `spu_schema=5`), `EBOOT.elf`, `libsre`/`libspurs_jq`, `acv_paths.env`, and `PS3_GAME/PARAM.SFO`.
  - **OS Shortcuts:** 1-click **Create / Remove OS Shortcuts** (Linux Applications `.desktop` with right-click Safe Mode action; Windows pure-COM `IShellLinkW` Start Menu & Safe Mode `.lnk` without PowerShell).
  - **Updater 1-Click Rollback:** Preserves the prior AppImage (`.old`) on Linux and prior binaries (`OveredV.rollback/`) on Windows, with 2-step **Rollback Update** in Maintenance and `--rollback` CLI support.
  - **Sanitized Settings & Control Schemes Export / Import (`.ini`):** Share or sync settings & custom control schemes between Desktop and Steam Deck (automatically strips credentials/callsigns/World bindings and saves a `.bak` backup on import).
  - **OveredLink Connection Self-Test:** Added **Test OveredLink Connection (TLS / RPCN / UDP)** in **Options → System & Setup** checking HTTPS `/api/world/status` latency, RPCN TCP `:31313`, and UDP `:36100` reachability.
  - **Built-in `F12` PNG Screenshot Capture:** Press `F12` anywhere to save crisp RGBA8 PNG screenshots into `<data_dir>/screenshots/` (pristine overlay-free frames during gameplay, Hub captures while in Hub) with a non-blocking corner toast.
- **No game module rebuild required for `v0.6.0`–`v0.6.3` users (`spu_schema=5`, `abi=4` unchanged).**

---

## [v0.6.3-beta] - 2026-12-19

### Custom Install Folder, Built-in Safe Uninstaller, Maintenance Tools & Single-Instance Guard (Linux + Windows)
- **Custom Install / Data Directory Picker & Migration (`port/acv_maintenance.h`, `port/acv_config.{h,cpp}`, `port/overedv_setup_gui.cpp`, `port/acv_menu.cpp`, `scripts/build_appimage.sh`):**
  - Pick any alternate drive or folder (e.g. `D:\Games\OveredV` or a Steam Deck SD card) directly from **Hub Inline Setup (`INSTALL FOLDER...`)** or standalone Setup (`CHANGE FOLDER`), persisted cleanly in a pointer file (`%LOCALAPPDATA%\OveredV\data_dir_override.txt` / `~/.config/OveredV/data_dir_override.txt`) below `OVEREDV_DATA_DIR` and Portable Mode with automatic fallback if unavailable.
  - Added copy-first **Move / Change Install Folder** inside **Settings → System → Maintenance & Uninstall...** (automatically rewrites `acv_paths.env` paths and preserves the original directory as a backup).
- **Built-in Safe Uninstaller (In-Hub Modal + `--uninstall` CLI/Win32):**
  - Uninstall OveredV's build files, tools, caches, logs, and config directly from **Settings → System → Maintenance & Uninstall...** or by running `OveredV.exe --uninstall` / `OveredV-x86_64.AppImage --uninstall [--keep-saves|--remove-saves] [--backup-saves ZIP] [--yes]`.
  - **Safe by default:** Keeps `gamedata/savedata` and `gamedata/profiles` unless explicitly unchecked, supports fail-closed pre-uninstall `.zip` save backup outside `data_dir`, refuses root/system/home/non-OveredV paths, and never deletes unrelated sibling files.
- **Maintenance, Storage & Support Tools (`port/acv_maintenance.h`, `port/acv_menu.cpp`, `scripts/overedv_builder.py`):**
  - **Pre-Flight Disk Space Check:** Estimates required free disk space before downloads/lifting/compiling and surfaces a clear upfront message with a `CHANGE FOLDER` tip if the drive is too full.
  - **1-Click Clear Shader / Pipeline Cache**, **Reclaim Build Scratch Space** (purges intermediate `.cpp`/`.obj` files while preserving compiled game module, runtime `EBOOT.elf` / firmware images, and saves), and 2-step **Force Clean Rebuild**.
  - **1-Click Export Support Bundle (`.zip`):** Packages privacy-scrubbed `summary.txt`, `overedv.log`, `overedv.prev.log`, `build.log`, and `acv_launcher.ini` (strictly excluding `rpcn_account.ini`, passwords, tokens, and home paths) for quick GitHub bug reporting.
- **Single-Instance Guard (Linux + Windows):**
  - Prevents accidental double-launch conflicts on the same data directory (`CreateMutexW` + focus existing window on Windows; `flock` on Linux), while seamlessly handing off internal restarts, setup transitions, and updater relaunches (`OVEREDV_ALLOW_MULTI_INSTANCE=1` escape hatch).
- **No game module rebuild required for `v0.6.0`–`v0.6.2` users (`spu_schema=5`, `abi=4` unchanged).**

---

## [v0.6.2-beta] - 2026-12-19

### Windows In-Game Hub Setup `[WinError 6]` Fix
- **Fixed Windows Hub Setup `[WinError 6]` (`The handle is invalid` / `Controlador no válido`) during `Lifting PPU Code` ([#11](https://github.com/shameless-vibecoder/OveredV/issues/11)):**
  - When `OveredV.exe` launched `OveredV-Host.exe` without a console (standard Explorer double-click), it passed `si.hStdInput = INVALID_HANDLE_VALUE` (`port/overedv_setup_gui.cpp`), which `acv_setup_engine.h` forwarded to `overedv_builder.py` via `GetStdHandle(STD_INPUT_HANDLE)`, causing CPython's Windows `subprocess.Popen` (`Running ppu_loader.py...` and compiler/SPU probes) to fail with `[WinError 6]`.
  - Opened an inheritable `NUL` stdin handle in `port/overedv_setup_gui.cpp` (host launch & `rap2rifkey.py`) and `port/acv_setup_engine.h` (`run_builder_sync`), explicitly passed `stdin=subprocess.DEVNULL` to every `subprocess` call in `scripts/overedv_builder.py` and `scripts/build_spu_jobs.py`, and added an AST/source regression test in `scripts/test_overedv_builder.py`.
- **Includes all `v0.6.0-beta` / `v0.6.1-beta` changes (same `spu_schema=5`, `abi=4`):**
  - 7-Wave 60 FPS overhaul (offline & online), 4-cascade scissored shadow atlas, expanded SRV cache (`30,720`), Windows hybrid P-core scheduling, damage distortion fix (#9), and Linux/Windows `acv_ppu_hooks.c` + Win64 `clang-cl` build fixes.

---

## [v0.6.1-beta] - 2026-12-19

### Release Packaging & Windows `clang-cl` Build Fixes + Multi-Model Audit Hardening
- **Fixed Game Module Build Blockers on Linux & Windows (Supersedes `v0.6.0-beta` pre-release):**
  - Staged `port/acv_ppu_hooks.c` in both the Linux AppImage (`scripts/build_appimage.sh`) and Windows standalone zip (`.github/workflows/release.yml`), fixing `FileNotFoundError` during first-run and `v0.5.0 → v0.6.1` (`spu_schema 4 → 5`) Hub Setup builds; added automated release-bundle completeness tests in `scripts/test_overedv_builder.py`.
  - Restricted `PPU_COLD_CALL` (`__attribute__((preserve_all))`) in `ppu_lift.h` (`patches/0124`) to non-MSVC x86-64 ABIs so Windows `clang-cl` compiles all lifted PPU modules cleanly without hitting `error: cannot mangle this calling convention yet`; added a Windows `clang-cl` freestanding `ppu_lift.h` + `acv_ppu_hooks.c` compile check to CI.
- **RSX D3D12, GCM & Synchronization Hardening (`patches/0124`, `port/acv_fps.cpp`):**
  - Restored the `s_rf_draw_count <= SRV_WIN_SCRATCH_PER_PARITY` (`6,144`) capacity guard on the expanded SRV descriptor window cache (keeping all 4,000–4,700 draw ACV scenes cached while preventing live descriptor overwrites above 6,144 draws).
  - Drained pending async GPU writebacks *before* CPU NV3089/NV309E blits write guest RAM (`g_gcm_nv3089_pre_cpu_write_hook`), preventing late GPU readbacks from overwriting newer CPU blits.
  - Fixed async backend label ordering (`rsx_submit_defer_tail_lbl` tracks queued tail labels and exact dependency `wb_seq`; routed `0x1D74` texture release and `0x006C` semaphore release through the same pending-writeback check).
  - Included full mip chains + cube face stride in `rsx_tex_tpg_span()` and `prev_mips != new_mips` in `tpg_ep` invalidation; made `CreateDescriptorHeap` (`srv_heap`) failure fatal on init and returned completion status from `wait_for_gpu()` (requiring `WAIT_OBJECT_0` + completed fence before reusing descriptors or publishing readbacks).
  - Preserved `.rcap` capture prefix compatibility by moving the 7 `clear_rect_*`/`poly_offset_*` fields to the end of `rsx_state`; published render-target state before `NV4097_CLEAR_SURFACE`; skipped last-writer updates on empty scissored clears; disabled sparse VP CB under `FP_OFF=1`; protected shared FP CB slots at `MAX_DRAWS`; excluded color-backed depth surfaces from `rsx_shadow_scale_apply()`; released `srv_heap`, `vp_cb`, and `vp_fpcb` on shutdown.
  - Serialized `sync_gameplay_vblank()` under a mutex and capped `ACV_GAMEPLAY_VBLANK_MHZ` at `240000` mHz to match the `1/240` physics `dt` clamp.
- **SPU, PPU, JQ Native & Scheduler Hardening (`patches/0124`, `port/acv_spu_hooks.c`, `port/acv_jq_native.c`, `scripts/overedv_builder.py`):**
  - Formalized 128B-aligned RSX FIFO reads in `cellGcmSys.c` with `__atomic_load_n(..., __ATOMIC_ACQUIRE)` pairing with `mfc_put_copy` release stores, and skipped unlocked small-PUT `memcmp` on SPU-reserved lines.
  - Scoped generated `ppu_context* __restrict ctx` in `ppu_lifter.py` strictly to pure leaf functions (preventing transitive aliasing UB via `g_active_ctx`), fixed `g_hle_reg_gen` `| 1u` cache collision in `ppu_hle.cpp`, fixed `sys_lwmutex_trylock` returning `CELL_EBUSY` (`0x8001000A`) instead of `CELL_ETIMEDOUT` (and returning `CELL_EKRESOURCE` on slot exhaustion), and prevented Linux `RLIMIT_NICE` fallback from demoting an already-nicer PPU thread.
  - Added `gcm_ctx` vs shadow overlap checks & explicit cursor passing in `acv_spu_hooks.c`, validated JobQueue port state before native submission, pre-allocated `acv_jq_native` worker contexts before thread spawn, enforced `>= 0x60` stack / `16 KiB` MFC DMA list / depth-under-mutex / window-clamp bounds, and hashed PPU lifter hook args into `.lift_ppu.stamp`.
- **Same `spu_schema=5` (`abi=4`) as `v0.6.0-beta`:** Users upgrading from `v0.5.0-beta` will be prompted in Hub Setup for a quick 1-click **BUILD GAME** rebuild with all existing game files and saves automatically preserved.

---

## [v0.6.0-beta] - 2026-12-18

### 60 FPS Overhaul (Offline & Online), 4-Cascade Shadows, 4,096+ Draw SRV Cache, Damage Distortion (#9) & Windows Hybrid P-Core Scheduling
- **7-Wave 60 FPS Performance Campaign Across RSX, PPU, SPU, EdgeGeometry & Scheduling (`patches/0113..0123`, `port/acv_edge_hooks.c`, `port/acv_jq_native.c`, `port/acv_fps.cpp`, `port/CMakeLists.txt`, `scripts/overedv_builder.py`):**
  - **RSX & D3D12 Hotpath (`patches/0113`, `0117`, `0121`, `0122`):** Expanded the SRV descriptor window cache (`12,288` cached + `2 × 6,144` scratch = `30,720` windows, `32,768`-slot hash table) and removed the `4,096`-draw cache disable cliff + mid-frame `wait_for_gpu()` stalls on `s_res_gen` bumps — eliminating Overed Boost hitches and frame-rate cliffs in 4,000–4,700 draw combat arenas. Added sparse VP constant-buffer upload (`RSX_VCB_SPARSE=1`), VPJ batching + inline drain in `vpj_sync`, FIFO command batching, async label sync, and a fast atomic `jump-park` spin loop in `cellGcmSys.c`.
  - **PPU Lifter, HLE & Game Libc (`patches/0114`, `0115`, `0118`, `0121`):** Added SSE4.1 VMX helpers, `local vm_base` + `__restrict` pointer aliasing annotations, `preserve_all` helper calling convention, lean HLE `YDKJ_NO_REENTRY_ISO` fast paths, SIMD `game_libc`, and fast `sysprx` indirect call dispatch.
  - **SPU & EdgeGeometry (`patches/0116`, `0119`, `0121`, `port/acv_edge_hooks.c`, `port/acv_jq_native.c`):** Added AVX2/FMA EdgeGeometry acceleration, SPU coherency/channel/DMA fast paths, exact-lookup rejoin bloom + `__builtin_setjmp`, background-load-aware scheduling, and fixed a torn 128B/256B MFC PUT DMA ordering race (eliminating RSX FIFO resyncs and VPVB spikes during sustained combat).
  - **Online & Offline Dynamic-`dt` 60 FPS (`port/acv_config.cpp`, `port/acv_fps.cpp`):** Unlocked 60 FPS with continuous dynamic-`dt` physics & Havok decoupling across both Offline and Online sessions (while keeping DevTools, FOV, and Visual Clarity competitive locks enforced online), and fixed the `0.5 ms` Havok deadband stall, mode-2 transition restore, and `func_00B7C194` early-return timer guard.
- **4-Cascade Scissored Shadow Atlas & Combat Shadow Scaling (`patches/0117`, `patches/0122`, addresses [#10](https://github.com/shameless-vibecoder/OveredV/issues/10)):**
  - Implemented `NV4097_SET_CLEAR_RECT_HORIZONTAL/VERTICAL` (`0x1D98`/`0x1D9C`), `NV4097_SET_POLY_OFFSET_*`, and scissored `CLEAR_SURFACE` (`RSX_SCISSOR_CLEAR=1`), preventing Cascade 3 clears from wiping Cascades 0–2 in ACV's `1280×1280` 4-cascade shadow atlas — restoring crisp near/mid/far shadows and clean white-border falloff on distant mountains.
  - Wired Combat Shadow Atlas scaling (`RSX_SHADOW_SCALE`) and added Windows hybrid CPU P-core soft scheduling preference (`patches/0120`, `ps3_pcore.h`) for hybrid Intel/AMD CPUs ([#10](https://github.com/shameless-vibecoder/OveredV/issues/10)).
- **Damage Screen Distortion, Emblem Refresh & Rendering Fixes (`patches/0109`, `0110`, `0112`, `port/acv_visual_clarity.{h,cpp}`, `port/acv_emblem_tex.cpp`, fixes [#9](https://github.com/shameless-vibecoder/OveredV/issues/9)):**
  - Kept `64×72` `F_X32` line-noise render targets at 1:1 guest dimensions under `RSX_SCALE > 100%`, propagated compatible `A8R8G8B8` clears to format-aliased OffRTs so stale distortion segments no longer accumulate, and extended the **Screen Distortion** (`Vanilla` / `Reduced` / `Off`) toggle to `LineNoisePS` and `MakeLineNoisePS`.
  - Fixed `64×64` emblem/decal grid thumbnail refresh via GPU sub-offset `LOCAL` `NV3089` blits + CPU-write OffRT/`VPTexSlots` invalidation, and fixed Hub emblem layer compositing to forward `0..127` painter's order.
  - Hardened `RSX_GPU_OVERLAP=1` (`s_wb_pending` gating, deferred writeback clipping around `s_cpu_wrote`, `s_zq_lock` ZPASS serialization, parity fence recycling, cubemap mip pyramids, full mip-chain hashing, and placed-heap cleanup).
- **Matching2, World Backups, KB+M & Setup Polish (`patches/0111`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_world.cpp`, `port/acv_launch_plan.h`, `port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`):**
  - Fixed `PSNR_MEMBER_DATA` binary-attribute stride (`20 → 24`), `parse_joined` bounds checks, thread-local Matching2 room/search options, and checked notification errors.
  - Added snappy Shop/Assembly `GridCtrlEx` multi-row jump + wheel scrolling, Buy New Parts customizable `< Type >` stepper, and Team Chat hover/wheel/LMB/RMB navigation.
  - Expanded World companion backups to capture unhyphenated `BLUS30516PAINT014` & `BLUS30516DESDOC`, routed Skip-Launcher through `resolve_launch_plan()`, hardened Force Upload/restore/Win32 rollback & PowerShell escaping, and added Win32 `MOUSE_MOVE_ABSOLUTE` fallback.
- **One-time game module rebuild required (`spu_schema` `4 → 5`, `abi=4`):** Upgrading from `v0.5.0-beta` will prompt **Setup Required** in the Overed Hub with your existing disc, 01.03 update, firmware, and saves already detected — click **Build Game** once to re-lift `overedv_game.so/.dll` with all Wave 4–6 PPU/SPU lifter optimizations.

---

## [v0.5.0-beta] - 2026-12-17

### Inline Hub Setup, RSX GPU Pipelining, Dynamic-dt 60/120 FPS Physics, Reticle/Decal/Emblem Bake & Decoration KB+M Overhaul
- **Inline 4-Box Overed Hub Setup & Unified Save/Launch Flow (`patches/0103`, `port/acv_launch_plan.h`, `port/acv_menu.cpp`, `port/acv_setup_engine.h`, `scripts/overedv_builder.py`, `scripts/build_appimage.sh`):**
  - Decoupled Overed Hub startup from `ps3_game_load()` so first-time users launch straight into the Hub and click Armored Core V to complete inline **ISO / Update 01.03 / RPCS3 Saves (all user IDs) / PS3 Firmware** setup & local compilation without an external setup window (accessible anytime via **Setup / Game Files**; `--legacy-setup` retains the standalone wizard).
  - Replaced scattered launch flags with `acv_launch_plan.h` (`resolve_launch_plan`), added a clear pre-launch slot summary pill, separated `[WORLD]` profiles from Independent lists, and added a unified **Backups & Restore** modal covering `.zip`, `world_backups/`, `pre_force_upload_*`, and `default_pre_reset_*` snapshots.
- **RSX GPU Pipelining & True Dynamic-`dt` 60/120 FPS Physics (`patches/0105`, `port/acv_fps.{h,cpp}`, `port/acv_jq_native.c`, `port/CMakeLists.txt`):**
  - Enabled 3-parity GPU pipelining (`RSX_GPU_OVERLAP=1` default) replacing unconditional `wait_for_gpu()` stalls with per-parity fence retirement, deferred placed-heap texture graveyards, deferred SRV generation bumps, `vfo_find()` reuse pre-checks, explicit `TEXTURE_CONTROL3` linear texture pitch, and 6-face cubemap checksums.
  - Replaced static 60 Hz patches with continuous dynamic-`dt` physics decoupling (combat-only `native_mode == 2` gating, Havok `1/30` step literals `0x01BCE300`/`0x01BEE0F8`, 7 direct-call virtual wrapper hooks, 4 camera follow lerp hooks, clean `0x00B4E098` sub-tick suppression, `FpsDamageDelayTracker` early-exit rollback, and verified `BodyCol` stack `v_close` telemetry).
  - Upgraded `acv_jq_native` spin deadlines to monotonic clocks and enabled `ACV_ENABLE_FMA=ON` by default on Windows x86_64 builds.
- **4-Quadrant FCS Reticle Fix, Decal/Emblem Bake & RSX Polish (`patches/0102`, `patches/0106`, `patches/0107`, `port/acv_visual_clarity.cpp`):**
  - Fixed `NV4097_SET_SCISSOR` / HUD viewport clipping so all 4 circular FCS reticle arc meters (including the combat EN gauge reported in [#4](https://github.com/shameless-vibecoder/OveredV/issues/4)) drain and refill accurately.
  - Fixed depth-only clear zeta dimensions and shared-offset `RSX_DEPTH_AS_COLOR` disambiguation so live **Decal Paste / Decal Preview** projections render cleanly on AC parts (`patches/0106`).
  - Added `NV3089 LOCAL→MAIN` scaled GPU blit and square RGBA8 `LOCAL` bake writeback (`patches/0107`), fixing custom `64×64` emblem/decal thumbnails, `128×128` AC Data previews, and jet-black decal-baked COREs in missions.
  - Hardened lock-free `RSX_AA` (`FXAA`/`SMAA`), froze per-submission texture-page banks (`tpg`), closed remaining ultrawide pause/emblem stretch edge cases, and added the **ACV Beta Monochrome (UAV)** Scan Mode filter option.
- **Decoration Menus KB+M Overhaul & Native Top-Bar Navigation (`patches/0108`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_input.{h,cpp}`, `port/acv_glyphs.{h,cpp}`, `port/acv_menu.cpp`):**
  - Added direct canvas mouse gestures, 1:1 piece drag, clickable toolbars (including a 2-row 14-button `DecalPaste` toolbar), and keyboard micro-step nudging with `cellPad` key suppression (`patches/0108`) across **Emblem Editor** and **Decal Editor**.
  - Fixed multi-panel focus arbitration on `EmblemPieceSelect` and 3-panel `Decal Set` (slots / picker / OK & Cancel), synced scrollbars across all 4 Emblem/Decal grids, added clickable `Ac45DesignDialog` tabs (`USER 01..04`/`TRADE`/`ALL`), and fixed Shop category hover descriptions.
  - Injected native-styled clickable top-bar `ShortKeyGuide` slots (including `[RMB] Back` with crisp mouse icon) gated to KB+M and active screens (including `Select Mission` / `@MissionInfo`).
- **Conquest Matching2 Wire Fields & Windows Platform Hardening (`patches/0104`, `port/acv_input.cpp`, `port/acv_updater.cpp`, `port/overedv_setup_gui.cpp`):**
  - Preserved room-group configs, `teamId`, `sigOptParam`, `SearchRoom` filters, and `RPCN_NTF_UPDATED_MEMBER_DATA_INTERNAL` for World Mode Conquest.
  - Migrated Windows Mouse Look to Raw Input (`WM_INPUT` with `WM_MOUSEMOVE` fallback), fixed DXGI `fse_apply()` exit error handling, added WinHTTP `AUTOMATIC_PROXY` + atomic `MoveFileExW` replacement, and added a PowerShell `Expand-Archive` fallback when `tar.exe` is absent.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.4.1-beta] - 2026-12-16

### Scan Mode FPS & D3D12 Stability, Mipmaps, Mock Battle AC, KB+M Workshop, Steam Deck & Save Safety Hotfix
- **Scan Mode FPS Implosion & D3D12/Vulkan Stability (`patches/0098..0101`, `port/acv_overlay_d3d12.c`, `port/acv_tactical_map.{h,cpp}`):**
  - Masked `vp_sampler_table()` keys by per-draw `fp_used_units` and tracked sampler LRU against `s_rf_serial` / `samp_gpu_drained_serial`, eliminating `>128 sampler combinations` fallbacks and cascading mid-frame GPU stalls in Scan Mode and heavy HUD scenes.
  - Hardened D3D12 command-allocator fencing (`wait_frame_fence(fi)`, explicit `did_present`, snapshotted `of_mode`, thread-safe FSR 1.0/outfilter shader compiles, transactional `smaa_ready()`, complete `rsx_scale_apply()` state resets), fixed simultaneous DSV+SRV read-only depth binding, fixed Linux `vkd3d` `vkQueueSubmit()` fence waits, and fixed WinHTTP async POST lifetime.
  - Added `VP_GPU_FETCH` upper-bounds/overflow guards and `+16B` ring tail padding to prevent AMD RDNA / Intel Arc TDR crashes.
  - Enabled full guest mipmap chain uploads (`RSX_MIPS=1`) and fixed BC3/DXT5 emblem black corruption (`port/acv_emblem_tex.cpp`).
- **Steam Deck 16:10 Frustum Flicker Fix (`port/acv_camera.{h,cpp}`):**
  - Fed effective projection `(fov_y, aspect)` from `camera_compute_projection()` into `hook_world_frustum_a06ed8()`, eliminating edge-of-screen geometry flickering on 16:10 displays and with custom FOV offsets.
- **Mock Battle Custom AC, KB+M Workshop Assembly & Controls (`port/acv_world.cpp`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_input.h`, `port/acv_glyphs.cpp`, `port/acv_fps.cpp`):**
  - Hooked `FlowObj::GetActiveDoc` (`0x001C3C54`) so Mock Battle respects your custom Workshop AC and briefing AC Data instead of falling back to the Junk Midweight.
  - Fixed KB+M Workshop Assembly/Shop/Trade lists snapping back to the equipped item by stepping `GridCtrlEx` screens without `0x0104` handlers via native D-Pad `OnBtnAccel`.
  - Swapped default KB+M arm triggers to **Left Arm = LMB (`L2`)** and **Right Arm = RMB (`R2`)** across presets, glyphs, and the in-game controls legend.
  - Fixed `acv_fps.cpp` `handle_set_flip_mode` online lock check and `pace_i32_countdown_hook` tail-call drain.
- **Save Safety, Credential Scoping, Client Network & Setup Hardening (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/acv_world.cpp`, `port/overedv_setup_gui.cpp`, `patches/0098`, `patches/0100`):**
  - Host-scoped `rpcn_cred_host` credentials (replaced TLS heuristic with RFC1918/local check), validated Force Upload saves locally *before* resetting server state, atomic Windows save replacement (`MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`), fail-closed runtime World Mode backups, recoverable `gamedata/profiles/.trash/` deletions, explicit `world_profile_bindings`, and one-shot `.world_launch_once` eliminating net-mode restart bounces.
  - Hardened `sysNet.c` socket locking & error returns, `cellSaveData.c` scratch allocation, `sceNp.c` NULL checks, and `ppu_loader.cpp` deep callback stack frames.
  - Added Setup Wizard gamepad Quit/Cancel confirmation guards, disc path persistence, and extracted `port/acv_setup_engine.h` + clean-room FromSoftware debug/telemetry harness (`port/acv_devtools.{h,cpp}`, `scripts/dev/acv_debug.py`).
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.4.0-beta] - 2026-12-16

### Live 3D Equipped AC Preview, Official ACV Logo, Dramatic Hangar Lighting & RSX Stutter Fixes
- **Live 3D Equipped AC Renderer in the Overed Hub (`port/acv_ac_loadout.{h,cpp}`, `port/acv_flver_loader.{h,cpp}`, `port/acv_ac_preview_d3d12.{h,c}`, `port/tests/test_acv_ac_loader.cpp`):**
  - Added a clean-room runtime DCX/EDGE/BND3/FLVER2/TPF loader that assembles your equipped Armored Core directly from your local `GPROG.DAT` and mounted `BLUS30516` disc (or a weathered gunmetal `OVERED-V` showcase AC on a fresh install).
  - Native D3D12 offscreen renderer implementing FromSoftware's `Flver_AC_ColDifSpcBmpColor` paint-zone shader (high-res `*_gt.tpf.dcx` garage textures up to 2048px, point-filtered `*_c` paint masks, sRGB Overlay blending, exact `(r*a, g*b)` normal map unpack, fixed `GPROG.DAT` 6-color slot mapping, fixed `am0311` atlas mismatch, corrected LH→RH handedness and R/L weapon hand slots).
  - Matched authentic ACV Workshop Garage wide stance and weapon hold angles, paired with dramatic high-contrast directional hangar spotlighting, dual-tone cyan/amber rim lighting, and glowing optical visors.
- **Official Armored Core V Logo & Streamlined Game Hub (`port/acv_emblem_tex.{h,cpp}`, `port/acv_menu.cpp`):**
  - Extracts the official Armored Core V logo (`V + ARMORED CORE` and standalone `V`) at runtime directly from the player's own ACV disc (`nowload/tex/04_t.bnd` with `ICON0.PNG` fallback — zero copyrighted assets tracked in git).
  - Displays the current OveredV version and accurate populated save count directly on the ACV Hub card; removed Verdict Day art and sibling launch hooks for now (greyed-out placeholder card with a 1px red `X`).
- **Story Mission 00 RSX Frame-Time & Stutter Fixes (`patches/0097-rsx-perf-dsv-prebake-nonpresent-fence-and-log-noise.patch`, `port/acv_input.cpp`, `port/acv_social.{h,cpp}`):**
  - Prebaked DSV descriptors, fixed non-present frame fence indexing (`old_fi`), and silenced hot-path debug log spam to smooth out Story Mission 00 frame pacing.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.10-beta] - 2026-12-15

### 60 FPS Performance Fix, Redesigned 3-Screen Overed Hub Launcher, World Save Sync Overhaul & UI Audit
- **2× Story Mission 00 Performance Regression Fixed (`patches/0096-posix-env-cache-and-sync-perf.patch`, `port/acv_jq_native.c`, `port/CMakeLists.txt`):**
  - Replaced the fixed 2,048-slot POSIX `getenv()` cache (which saturated on Vulkan/NVIDIA/vkd3d init probes and serialized all 6 native JQ workers + RSX FIFO behind a global mutex) with an 8,192-slot frozen lock-free snapshot, guarded hot `SPU_ARGWATCH`/`BLENDDBG`/`SPURS_TRACE` lookups with `PS3_KNOB`, and demand-synced GCM jump-park drains. Restores Story Mission 00 from `25.3 FPS` back to **`51–59 FPS`** (`0` frames over `36.3 ms`).
  - Aligned CMake PPU module optimization (`-O2`) with the release builder.
- **Redesigned 3-Screen Overed Hub Launcher (`port/acv_menu.cpp`, `port/acv_emblem_tex.{h,cpp}`, `port/overed_hub_manifest.{h,cpp}`):**
  - Clean 3-screen flow (**Game Hub → Play Mode Select → Options / Save Manager / News / Friends**) with anti-aliased graphics, frame-rate-independent transitions, delayed floating hover tooltips, and live rendered pilot emblems.
  - Modularized shared core (`OVERED_CORE_SOURCES`) vs thin ACV title adapter (`OVERED_ACV_SOURCES`) with clean-room runtime sibling title manifest discovery (`docs/hub-architecture.md`).
- **World Mode Save Sync Clarity & Authenticated "Force Upload Local Save → Replace Server" (`port/acv_config.cpp`, `port/acv_tactical_map.cpp`, `port/acv_menu.cpp`):**
  - Live `/api/pilot` server probe directly on Play Select and in the redesigned side-by-side **World Save Sync** dialog (`LOCAL SAVE ON THIS PC` vs `OVEREDLINK WORLD SERVER RECORD`) with a plain-English breakdown of what lives in local `GPROG.DAT` vs on the server.
  - Added a 2-step crimson **Force Upload Local Save → Replace Server** workflow (both in the World Save Sync prompt and Manage Saves) backed by OveredLink's authenticated `POST /api/rpcn/world/reset-save` endpoint — takes an automatic server backup, explicitly warns about server-side grown/tuned weapon stats and team reset, clones your local save into an isolated World slot with cleared `sync_ts`, and never modifies your original local save.
- **Multi-Model UI/UX Audit Fixes (`port/acv_menu.cpp`, `port/overedv_setup_gui.cpp`):**
  - Fixed modal action filtering so all buttons/fields inside the **OveredLink Sign In / Create / Recover** modal respond cleanly to mouse and gamepad.
  - Added Enter/Start safety guards on destructive & World sync dialogs, fixed Independent Custom/LAN inheriting `world_mode`, fixed logout credential/probe cleanup, fixed News `"Open GitHub Releases"` URL, fixed gamepad hover-tooltip arming, added AA outlines to the Scan Mode caret, and fixed Setup GUI `AUTO-DOWNLOAD` cyan pill width/color and key-repeat guards.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.9-beta] - 2026-12-15

### Mock Battle / Briefing Fixes, Start+Select Overlay Shortcut, FCS Box Reticle & Online Toggles
- **Mock Battle & Pre-Mission Briefing Fixes (`port/acv_world.cpp`, `port/acv_game_calls.h`, `patches/0094-savedata-thread-safety-mutex.patch`):**
  - **Controls / Auto-XYZ / HUD reset fixed:** Guarded ACV's save DLC-voice validator (`0x001C75E0`) so missing local PSN DLC voices safely fall back to the default CPU voice without `func_001B2388` wiping live controls (68B), options (12B), and extra options (12B) through FromSoft's shallow stack copy.
  - **Default junk midweight in Mock Battle / Briefing Assembly fixed:** Removed the one-shot `g_flag98_enabled_once` gate and added a `WorldSortieScene::OnEnter` (`0x0082A2E4`) hook so `S+0x98` stays armed across Lobby, SetupJob, and Mock Battle transitions instead of splitting Workshop and Briefing AC slots.
  - **Infinite loading screen opening `AC Data` in Briefing fixed:** Added a `VersusBriefingScene::OnAction` (`0x0087B3A8`) hook resetting stale `DesDoc+0x08` via `DesDoc::Reset` (`0x00442598`) on `r4 == 1`, plus a recursive host mutex in `cellSaveData.c` (`patches/0094`) preventing concurrent `GPROG.DAT` autosaves and `DESDOC.DAT` loads from corrupting the shared `0x024E0000` callback scratch window.
- **Configurable Gamepad Overlay Shortcut (`port/acv_input.cpp`, `port/acv_config.cpp`, `port/acv_menu.cpp`):**
  - Replaced the default `L3+R3` overlay chord (which collided with Scan Mode + Glide Boost binds) with **Hold Start+Select (0.4s)** by default, configurable to `Off (ESC / F1 Only)`, `Hold L3+R3 (0.4s)`, or `L3+R3 (Tap)` across XInput and SDL/Sony gamepads.
- **Abstract `FCS Box` Mouse Reticle Style (`port/acv_config.cpp`, `port/acv_menu.cpp`):**
  - Added `Reticle Style`: **FCS Box** (default — subtle HUD-themed translucent corner brackets indicating mouse pull direction without a pinpoint center `+` sniper predictor), **Crosshair**, or **Off**. Scan Mode continues to show the centered directional caret unless `Off`.
- **All Options Togglable Online (`port/acv_config.cpp`, `port/acv_menu.cpp`):**
  - Re-enabled user toggles for **60 FPS**, **FOV**, **Scan Mode filter**, and **Mouse Reticle** across both Online and Offline modes for community testing while keeping enforcement hooks wired for future Competitive rulesets.
- **Companion OveredLink Server Update (live on `v.overed.link`):**
  - Automatically normalizes legacy persisted `OwnedPart` inventory/junk categories (`9/14/15/16` → `13/12/10`) on server startup.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.8-beta] - 2026-12-15

### Online Stability, AMD GPU Fetch & HUD Lines, Output Filter Live Swaps, Fair-Play Locks & 60 FPS Kick Fixes
- **Online Networking Stability & Crash Fixes (`patches/0090-net-thread-safety-and-callback-stacks.patch`):**
  - Replaced shared global `sysNet` errno / unsynchronized socket table with per-thread guest `_sys_net_errno_loc` cells, locked socket snapshotting before blocking syscalls, atomic `gcm_guest_alloc()`, and `accept()` returning `-1` (fixing ACV treating `0x80010223` as a valid FD and aborting).
  - Disabled Windows `SIO_UDP_CONNRESET` on all `SOCK_DGRAM` sockets (eliminating spurious World Mode FSDP ICMP resets), added `WSAEMSGSIZE` truncation handling, `EINTR` retry loops, and `exceptfds` support.
  - Replaced the shared `0xCFFE0000` callback stack (overlapping VRAM) with per-thread 128 KB guest callback stacks, inherited guest TLS (`r13`), fixed 5-arg `ppu_guest_call` declarations in `sceNp.c`/`spurs_runtime.c`, added full `sceNpMatching2` locking, `ps3_tls` `EINTR` deadline retries, and atomic `rpcn` frame sends + thread-local `online_id`.
- **AMD RDNA2 `VP_GPU_FETCH` & Missing HUD Lines (`patches/0091-rsx-vp-gpu-fetch-aba-and-amd-fixes.patch`, `patches/0093-rsx-vp-line-primitives.patch`, fixes [#4](https://github.com/shameless-vibecoder/OveredV/issues/4)):**
  - Eliminated a 32-bit ABA race in `vpj_claim`/`vpj_sync` via 64-bit `(epoch << 32) | idx` CAS, added `GCM_RSX_SYNC()` before `g_gcm_park_ea` release and `s_fx.valid = 0` in `vfo_next()` so native Edge threads cannot overwrite the output ring mid-copy, blocked non-fetch VS fallback on fetch draws, 16-byte aligned `vf_desc` for AMD RDNA2 `ByteAddressBuffer.Load4()`, and added `0xFFFFFFFF`/bounds guards in `vf_fetch()`.
  - Routed `RSX_PRIMITIVE_LINES`, `LINE_LOOP`, and `LINE_STRIP` through the VP path with dedicated `D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE` PSOs + `LINELIST`, restoring missing pixel-space HUD lines (garage performance/defense graphs and reticle objective boxes).
- **Output Filter Rapid-Swap Fix (`patches/0092-rsx-outfilter-live-swap-and-safe-env.patch`, `port/acv_menu.cpp`):**
  - Added lock-free POSIX `cached_getenv`/`cached_setenv` (freezing `environ` before worker threads start), atomic `ps3_env_gen` + `rsx_d3d12_set_outfilter()`, and dirty-diffing in `apply_live_settings_locked()`.
  - Merged FSR 1.0 SRVs into `blit_srv_heap` and moved outfilter/FSR target & SRV creation outside open command lists after `wait_for_gpu()` + deferred release, eliminating `vkd3d` descriptor-update GPU faults when rapidly cycling Output Filters.
- **Competitive Fair-Play Locks, Monochrome UAV Filter & Save Setup UX (`port/acv_config.cpp`, `port/acv_visual_clarity.cpp`, `port/acv_camera.cpp`, `port/acv_input.cpp`, `port/acv_world.cpp`, `port/acv_menu.cpp`):**
  - Hard-locked competitive Online sessions to **30 FPS**, **Vanilla FOV (`0 deg`)**, **Vanilla Scan Mode**, and **no Mouse Aim Reticle** (reticle is also auto-hidden in Sniper/Zoom offline, and a `0% (OFF)` opacity option is now available).
  - Added **Monochrome (ACV Beta UAV)** Scan Mode filter offline.
  - Added **Reset Default** profile action (with automatic symlink-safe pre-reset backup under `<gamedata>/backups/default_pre_reset_<ts>/`), automatic isolated per-account World save slot creation (`ensure_isolated_world_profile`), fixed World launch-guard ordering, and a runtime `world_install_hooks()` guard rejecting mismatched `world_synced.marker` profiles.
- **Offline 60 FPS Boost-Charge Kick Physics & Hitbox Parity (`port/acv_fps.cpp`, `port/acv_game_calls.h`):**
  - Fixed 2× faster deferred TAE melee/kick hitshape teardown (`0x01BD83E4`: `1/60 -> 1/120` at 60 FPS), paced `DamageObj::Update` (`0x00C895E0`) 2-frame hitshape activation delay at 30 Hz (`66.7 ms` parity), and compensated `AcMoveCtrl::PostUpdate` (`0x00A8B6F0`) explicit-Euler vertical air drag for exact 30 FPS damping (strictly offline 60 FPS only).
- **Companion OveredLink Server Fixes (live on `v.overed.link`):**
  - Fixed Parts Shop `RPC 1078` client-to-server category translation (Arm Units, Shoulder Units, Recon Units, Overed Weapons), raised `RPC 1144` veteran save sync caps, fixed FSDP queued-packet ACK stalls & NAT port rebinds, and fixed Conquest Matchmaking & Arbitration (`RPC 1123/1160/1101/1138/1139/1083/1085/1086/1090/1087/1059`).
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.7-beta] - 2026-12-14

### AMD / Native Windows D3D12 3D Rendering, Shader & Async Render Fixes
- **3D Models & Textures on AMD RDNA2 / Native Windows D3D12 (`patches/0089-rsx-d3d12-amd-native-3d-and-async-fixes.patch`, fixes [#4](https://github.com/shameless-vibecoder/OveredV/issues/4)):**
  - **Fixed `VP_GPU_FETCH` 32-bit unsigned offset underflow on AMD RDNA2:** Indexed 3D draws previously subtracted `base_vertex * stride` into `d.x` (`0xFFFFxxxx`), which trips hardware MUBUF bounds clamping on AMD RDNA2/GFX10.3 and collapses 3D AC models and world geometry while leaving 2D menus unaffected. Base vertex index (`elo`) is now stored in `d.w` and the 16-bit frequency divider in `d.z[31:16]`, keeping all Root SRV `ByteAddressBuffer` offsets strictly non-negative (`d.x + (ei - d.w) * d.y`). Old cached fetch `.dxbc` / `pso_library.bin` entries invalidate automatically.
  - **Fixed D3D12 `NumElements == 0` input-layout spec violation & silent non-fetch fallback:** `vp_fp_desc()` and `psj_add()` now pass `pInputElementDescs = NULL` when `NumElements == 0` (matching `pso_prebuild_one()`), failed fetch PSO draws are skipped and logged instead of binding non-fetch `vpso` against 2D `vp_vb`, and `rsx_vp_set_branch_base(vstart / 16)` is propagated into VP decompilation and shader cache hashes.
  - **Aligned all 7 fragment-program walkers with `FP_BRANCH`:** `fp_instruction_has_constant()`, `rsx_fp_program_size()`, and `rsx_fp_texture_units()` now skip branch payloads just like `rsx_fp_decompile_internal()`, preventing branch target bits from shifting `fp_constants[]` or dropping sampled texture units under `RSX_SRV_USED=1`.
  - **Fixed native D3D12 texture/cubemap/SRV compliance:** Padded non-multiple-of-4 BC1/BC2/BC3 texture resources and `CopyTextureRegion` footprints (avoiding `E_INVALIDARG` -> NULL SRV), aligned cubemap staging face strides to 512 bytes using `tl.block_bytes` for DXT3/DXT5, preserved `TEXTURECUBE` SRVs on NULL/unused fallback slots, and snapshotted FP bytes and texture checksums before decode to close async TOCTOU races.
  - **Fixed async render fence, writeback, DSV, and lifetime sync:** Made D3D12 fence signaling strictly monotonic across `wait_for_gpu()`, `move_to_next_frame()`, and `swap_resize()`; enforced `RSX_WRITE_COLOR_MAX_LOCAL_PX` *before* Windows GPU-direct VRAM writeback (`wbg_record()`) and skipped GPU-direct DMA under async defer; deferred OffRT/FSR/hold/readback releases; stopped resetting monotonic `frame_count` every second in `d3d12_present()`; fixed DSV coverage tracking and `cur_rt`/`cur_z` restore after SMAA/sub-viewport capture; and locked `pso_lib_save()`.
- **Port & Diagnostics Hardening (`port/acv_jq_native.c`, `port/acv_edge_hooks.c`, `port/acv_diagnostics.cpp`):**
  - Auto-probes native geometry SPU image `103` then `102` when optional `flashMP3.pic` is absent.
  - Switched remaining EdgeGeometry hook env checks to thread-local knobs.
  - Fixed bug-report log scrubbing so `[D3D12]` tags are no longer redacted as bracketed IPv6 addresses.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.6-beta] - 2026-12-13

### Clearer Start-Screen Save & Login Badges
- **Pre-Boot Launcher Save Safety Clarity (`port/acv_menu.cpp`, `port/acv_menu_tooltips.h`):**
  - Made the difference between **`OVERED`** and **`INDEPENDENT`** / **`OFFLINE`** save behavior immediately visible on the start screen so pilots don't accidentally overwrite World Mode progress:
    - **`OVERED` blade:** Added amber `ACCOUNT LOGIN // 1 SYNCED WORLD SAVE PER ACCOUNT` hero badge (and collapsed `ACCOUNT LOGIN REQUIRED` + `1 WORLD SAVE PER ACCOUNT` pills), updated the `WORLD MODE` toggle bar to state the 1-save rule directly (`1 synced save per account - don't mix saves across PCs`), and pointed signed-out users to `CREATE` or `INDEPENDENT (no login)`.
    - **`INDEPENDENT` blade:** Added cyan `NO LOGIN NEEDED` and `MULTIPLE SAVES OK` badges (both collapsed right next to `OVERED` and expanded) plus explicit confirmation that Independent saves & PvP-Ready clones never sync or overwrite OVERED World saves.
    - **`OFFLINE` & `SETTINGS -> SAVES`:** Highlighted `NO LOGIN - LOCAL ONLY` + `Multiple local saves & clones` and clarified the split save rule in Save Profiles.
    - **Contextual Help Bar:** Added hover/controller tooltips for all 4 pre-boot blades and tightened `WORLD MODE` / `SAVE PROFILES` tooltip wording.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.5-beta] - 2026-12-13

### ACV Metallic Setup Wizard Redesign, Usability Fixes & Windows Launch Parity
- **ACV Metallic Setup Wizard (`port/overedv_setup_gui.cpp`):**
  - Redesigned the native SDL2 first-run Setup & Recompiler Wizard across all 4 views (`Configure`, `Building`, `Done`, `Error`) to match the `v0.3.4` Launcher/Overlay: vertical steel bezel gradient + technical blueprint grid, burnt-amber metallic `V` emblem, split-horizon 2-band gunmetal cards with status-colored left accent bars, sapphire-cyan hover & controller focus frames with left-edge orange chevron, burnt-amber metallic primary action buttons, crimson cancel button, and a beveled amber progress bar with active step highlight.
  - Added a **`RESET`** button to clear manual path overrides back to auto-detection, unified `SCANNING` badges & clean all-card messaging if scan/Python bootstrap fails, cleared stale step progress labels on step transitions, clarified `Step ETA` vs overall percentage, and preserved source-line colors across wrapped build log lines.
  - Improved drag-and-drop & firmware guidance: recognizes `.prx` / `.sprx` files and `libsre.prx` directories, intercepts `PS3UPDAT.PUP` drops with clear RPCS3 `Install Firmware` guidance instead of overwriting the game path, updates the Firmware card subtitle (`libsre.sprx`, `libspurs_jq.sprx` + optional `flashMP3.pic`), adds RPCS3 file filters, locks the save-import checkbox while busy with hover/gamepad focus framing, auto-clears the expired 3 s Esc/B exit hint, and fixes mutex guards on `import_save` and file-picker overrides.
- **Windows Launch & Relaunch Parity (`port/overedv_setup_gui.cpp`):**
  - Scrubbed launcher-owned `ACV_JQ_NATIVE` / `ACV_LAUNCHER_JQ_NATIVE` on Windows auto-update relaunch, set `LC_NUMERIC=C`, added `PS3_DEV_FLASH` fallback, and aligned optional DLC `.rap` lookup across all 3 canonical paths (`exdata/`, `dev_hdd0/home/00000001/exdata/`, and `RPCS3_DIR`).
- **Documentation & Issue Template Sync (`README.md`, `docs/`, `.github/ISSUE_TEMPLATE/bug_report.yml`):**
  - Fixed setup build log path references (`setup/build.log`), firmware MP3 module name (`flashMP3.pic`), patch range (`0001..0088`), 4-blade launcher / 4-page overlay docs, RPCS3 `Enable UPNP` step, and World Mode autonomous season / 5-boss documentation.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.4-beta] - 2026-12-12

### ACV Menu Aesthetics, Dedicated In-Game Controls, Controller Tooltips, Top Radar Map & Server MOTD
- **Authentic Armored Core V Aesthetics (`port/acv_menu.cpp`):**
  - Upgraded both the Pre-Boot Launcher and Running Game System Overlay to match Armored Core V's in-game monitor aesthetic: split-horizon 2-band metallic bevel bars, sapphire-cyan hover/focus gloss, burnt-amber primary & crimson danger buttons, faint blueprint technical grid, chamfered ice-cyan HUD outer frames, and metallic section headers.
  - Repositioned the OVERED blade's world radar map to the **top** hero band (both expanded and collapsed) with crisp glowing pilot location dots (strictly without cluttering location names) unobstructed above the Pilot Card.
- **Running Game Menu Overhaul (`port/acv_menu.cpp`, `port/acv_menu_tooltips.h`):**
  - Promoted **`CONTROLS`** to a dedicated 4th folder tab (`DISPLAY & AUDIO` | `CONTROLS` | `AIM & RETICLE` | `ONLINE & FRIENDS`) with full Control Scheme CRUD (`NEW`/`CLONE`/`RENAME`/`DELETE`), live `KB+M Controls` / `Mouse-Look` / `Mouse Menus` / `Gyro` / `Glyphs` / `OSK` toggles, and 2-column live grids displaying all **17 KB+M** actions and all **16 Gamepad** buttons simultaneously without pagination.
  - Added a dedicated **Controller + Mouse Contextual Help Bar** across both the Running Game Overlay and Pre-Boot Launcher showing `[LIVE]` / `[NEXT LAUNCH]` / `[RESTART]` badges, plain-English option explanations, and adaptive PlayStation / Xbox / KB+M adjustment cues on hover or D-pad/stick focus.
  - Fixed in-game `Tab` / `Shift+Tab` / `PgUp` / `PgDn` page cycling across all 4 tabs, modal close focus restoration (returning focus to the triggering control/bind row), `ESC` rebind modal cleanup, and controller auto-scroll on Launcher bind lists.
- **Geometry Job Threads Setting & Server Announcements (`port/acv_config.{h,cpp}`, `port/acv_tactical_map.{h,cpp}`):**
  - Added a **`Geom Threads`** selector (`Auto`, `Off`, `1`..`8`) in `SETTINGS -> SYSTEM` with launcher-owned env tracking (`ACV_LAUNCHER_JQ_NATIVE`) so pre-boot changes take effect immediately on launch while explicit `ACV_JQ_NATIVE` overrides still win.
  - Added the Launcher top-bar **Server Announcements / MOTD Banner** (fetched from OveredLink `/api/world/status` with severity styling, clickable wrapped detail modal, optional `OPEN LINK`, per-ID dismiss, and zero network traffic in Offline mode).
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.3-beta] - 2026-12-12

### Native Windows Edge Geometry Job Runner (+59% Heavy-Scene FPS)
- **Ported Native Edge Geometry Job Runner to Windows (`port/acv_jq_native.c`, `port/acv_config.cpp`):**
  - Replaced the Windows stub implementation with native Win32 concurrency primitives (`SRWLOCK`, `CONDITION_VARIABLE` with overflow-safe `QueryPerformanceCounter` absolute deadlines, `CreateThread` with 16 MB reserved SPU call stacks, 64-byte aligned `spu_context` allocation, `YieldProcessor`/`SwitchToThread`, and `GetSystemInfo` core-count wait-policy detection).
  - Enabled automatic `ACV_JQ_NATIVE` thread scaling on Windows (`6` threads on ≥16 hardware threads, `5` on ≥12, `3` on ≥8, `2` on ≥6; `geometry_threads` in `acv_launcher.ini` or an explicit `ACV_JQ_NATIVE` environment variable still overrides).
  - **Measured (Story Mission 00 heavy 3D night-city intro under Wine, 150% render scale, `spu_schema=4`):**
    - `v0.3.2-beta` baseline (no runner): **27.2 FPS** avg (`p50 = 36.6 ms`, `p95 = 53.5 ms`, `p99 = 59.3 ms`).
    - `v0.3.3-beta` auto spin mode (>8 hw threads): **43.4 FPS** avg (**+59.6%**, `p50 = 22.7 ms`, `p95 = 32.7 ms`, `p99 = 36.8 ms`, peak **90.9k Edge jobs/s**).
    - `v0.3.3-beta` sleep-bucket mode (`ACV_JQ_NATIVE_SLEEP=1`, ≤8 hw threads): **40.3 FPS** avg (**+48.2%**, `p50 = 25.0 ms`, `p95 = 35.5 ms`, `p99 = 40.3 ms`, peak **81.8k Edge jobs/s**).
- **Windows & Cross-Platform Runner Tests (`port/tests/test_acv_jq_native.c`, `port/tests/test_acv_config.cpp`, `.github/workflows/ci.yml`):**
  - Added cross-platform `acv_jqn_rsx_parked` and `geometry_threads` test coverage and wired `clang-cl /W3 /WX` Windows CI execution of `test_acv_jq_native` in both sleep and spin wait modes alongside Linux ASan/UBSan and TSan.
- **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.2-beta] - 2026-12-12

### Async RSX Pipelining, Linux/vkd3d PSO Prebuild Cache & Stability Fixes
- **Frame-Level Async RSX Pipeline & CPU Scaling (`patches/0083`, `patches/0084`, `port/acv_jq_native.c`, `port/acv_edge_hooks.c`, `port/acv_config.cpp`):**
  - Pipelined D3D12 command recording/submit/present onto a dedicated worker thread (`RSX_ASYNC_RENDER=1` by default) with a triple-buffered upload parity ring (`patches/0085`), non-blocking async ZPASS report handling, and 64 KB texture-page tracking for 2D VRAM writes.
  - Added SPURS idle JobQueue backoff (~7× less empty worker polling), auto-scaled native geometry threads up to 6 on 16+ thread CPUs with per-slot allocation-gate condvars, and vectorized hot Edge geometry transform/cull helpers.
  - **Measured (Story Mission 00, 60 FPS mode, 150% render scale):** full 14-minute playthrough averaged **56.1 FPS** (`p95 = 23.8 ms`, `p99 = 27.3 ms`), **+6–8 FPS** over `v0.3.1-beta` in dense Night City scenes, with **0 frames ≥ 100 ms** during live gameplay and transitions.
- **Linux/vkd3d & Wine PSO Prebuild Cache Fallback (`patches/0087-rsx-d3d12-vkd3d-pso-mem-prebuild.patch`):**
  - Added an in-memory PSO cache fallback (`s_pso_mem`) backed by `pso_manifest.bin` + `pso_blobs/` whenever `ID3D12Device1::CreatePipelineLibrary` is unavailable (Linux/Steam Deck `vkd3d` and Wine), including `uvclamp_gs()` geometry-shader PSOs, prebuilt and prebaked in parallel at startup (~400 ms for 417 pipelines).
  - Eliminates multi-second area-transition stutters on subsequent runs (Story 00 overground-to-underground transition worst frame dropped from ~3 s to `< 98 ms` on first record and `0` live compiles once cached).
- **Rendering, Input & Crash Fixes (`patches/0085`, `patches/0086`, `patches/0088`, `port/acv_ui_mouse.cpp`, `port/acv_input.cpp`, `port/acv_menu.cpp`):**
  - Eliminated random 1-frame dark-blue/geometry flashes under async RSX via triple-buffered parity fences and VRAM 2D-write synchronization; added `NV4097_SET_BLEND_COLOR` (`OMSetBlendFactor`) and NV40 fragment-program `RET` flow-control support (0 unhandled ops across all 1,170 `.fpo` and 205 `.vpo` ACV shaders).
  - Fixed a Linux `sdl2-compat` multi-thread `JoystickList` double-free (`SIGABRT`) by routing all SDL gamepad init, enumeration, and pumping exclusively onto `window_thread`.
  - Hardened mouse-capture 3D freshness timeout (`180 ms -> 600 ms`, plus a `5 s` grace window during shader/PSO compiles) so area transitions no longer drop mouse focus.
  - Added opt-in `ACV_INIT_SCENE=<name>` override in `port/stubs.cpp` for testing FromSoftware's unstripped retail debug scenes (e.g. `ACV_INIT_SCENE=AppViewer`).
  - **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`). Verified on both Linux and Windows (`OveredV-win64.zip` live 3D Story 00 + warm PSO prebuild under Wine).

---

## [v0.3.1-beta] - 2026-12-12

### Native Windows D3D12 Right-Side Black Bar Fix & Runner Hardening
- **Fixed Native Windows D3D12 `1024/1280` Right-Side Gameplay/Cutscene Crop (`patches/0082-rsx-d3d12-dsv-size-match-and-zeta-pitch.patch`):**
  - Stopped `OMSetRenderTargets` from carrying a smaller depth-stencil buffer (`1024x720`, `1024x1024`, `640x360`, or `512x288` `ZetaRT`) onto `1280x720` colour render targets when depth testing is disabled (`DepthEnable=FALSE`). Native Direct3D 12 clips rasterization to `min(RTV, DSV)` (whereas `vkd3d` on Linux/Wine does not), cropping gameplay & in-engine cutscene frames to `1024/1280` on Windows 11.
  - Also recorded `surface_zeta_pitch` into draw records for pitch-implied depth width matching and guarded AA restore / oversized colour targets against smaller DSVs.
  - Removed the unused experimental `RSX_CL_THREAD` patch (`0082-d3d12-command-list-thread.patch`).
- **Native Geometry Job Runner & Audit Fixes (`port/acv_jq_native.c`, `port/acv_edge_hooks.c`, `port/CMakeLists.txt`, `port/acv_fps.cpp`, `port/acv_menu.cpp`, `port/tests/test_acv_jq_native.c`):**
  - Fixed ThreadSanitizer/C11 data races on `s_mode`, `s_ctxs`, `s_head`, `s_max_since_drain`, and `edge_ring_wait_impl` log counter; switched runner condvars to `CLOCK_MONOTONIC`, used portable `JQN_PAUSE()`, rejected unaligned `>=16 B` DMA input list entries in `jqn_desc_ok()`, and added `test_acv_jq_native` (ASan/UBSan + TSan verified).
  - Fixed monolithic (`OVEREDV_SPLIT=OFF`) CMake builds missing `acv_jq_native.c`, bounds-checked `r[24]` in `ACV_JQ_NATIVE_STATS`, guarded `ACV_BENCH_PROF` against invalid/zero intervals, and fixed the reconnect attempt counter off-by-one in the Online overlay.
  - **No game module rebuild needed** (`abi=4`, `spu_schema=4` unchanged from `v0.3.0-beta`).

---

## [v0.3.0-beta] - 2026-12-11

### Performance: Heavy Scenes Run About 30% Faster on PC
- **Multi-Threaded Geometry Jobs (Linux & Steam Deck; `port/acv_jq_native.c`, `port/acv_edge_hooks.c`, `port/acv_spu_hooks.c`, `scripts/spu_table.json`):**
  - The game's Edge geometry jobs (skinning, culling, vertex decompression) now run on host threads instead of the emulated SPURS workers. Jobs take their place in the shared output ring in the order the game pushed them, so the picture is identical to before.
  - Thread count is chosen from the CPU: 4 on 12+ hardware threads, 3 on 8 (Steam Deck), 2 on 6, off below that. Override with `geometry_threads=` in `overedv_config.ini` (`-1` auto, `0` off, `1..8`), or the `ACV_JQ_NATIVE` environment variable.
  - On CPUs with 8 or fewer hardware threads the runner's waits sleep instead of spinning, so it does not take cores from the game's own threads.
  - Windows builds do not have the runner yet; they get the compiler change below.
- **Lifted Game Code Compiled at `-O2` (`scripts/overedv_builder.py`):** about 6-8% on the two guest threads that set the frame rate in dense scenes, for about 8% more build time (`OVEREDV_PPU_OPT=-O1` restores the old level).
- **Renderer (`patches/0079..0082`):** exact SPURS taskset line filter, faster blit row copies and primitive-restart index lists, and an opt-in command-list thread (`RSX_CL_THREAD=1`, experimental, off by default; do not use it on the Steam Deck).
- **Measured (Story 00, 60 FPS mode, Ryzen 7 laptop, 150% render scale):** standing view in the mission 38 -> 49-50 fps, opening cutscene 31-56 -> 44-60 fps. The Steam Deck is still CPU-bound at roughly 17-30 fps in the same scenes; its tuning is deferred to a later release.
- **One-Time Rebuild (`spu_schema` `3 -> 4`):** existing installs run the Setup Wizard update on first launch to rebuild `overedv_game` with the new hooks and optimisation level. This is a full recompile of the game module (several minutes on a desktop CPU, considerably longer on a Steam Deck); the game dump used for the original setup must still be available.

### Fixes
- **Stray Polygons & Rare Freezes With the Runner (`port/acv_edge_hooks.c`):** the Edge output-ring allocation is now one transaction at a time, and a job waiting for ring space while the RSX is parked on that job's own output no longer waits forever on either of the allocator's two call paths.

---

## [v0.2.10-beta] - 2026-12-09

### Live Ping Indicator & Automatic Reconnect After Sleep / Wi-Fi Drops
- **Live Network / Ping Indicator (`patches/0078-rpcn-link-health-rtt-and-auto-reconnect.patch`, `port/acv_menu.cpp`):**
  - The Perf Monitor (**Compact** and **Detailed**) now shows a `NET` line with the live round-trip time to the server, `RELAY` / `P2P` while in a room, a `?` when the reading is stale, and `RECONNECTING...` while the session is being restored, so network lag can be told apart from FPS drops.
  - The in-game overlay's session line shows `PING N ms` and the reconnect state.
- **Sleep/Wake & Disconnect Recovery (`patches/0078-rpcn-link-health-rtt-and-auto-reconnect.patch`, `port/tests/test_np_rpcn_relay_multiroom.c`):**
  - A server session that silently died (Steam Deck sleep/resume, Wi-Fi drop or roam) is now detected within about 30 seconds, or right after waking, instead of leaving the game half-connected.
  - The session is re-established automatically in the background with back-off, without stalling the game. Signing out cancels it.
  - Rooms lost with the session are reported to the game instead of being silently dropped, and requests in flight fail at once.
  - Verified on Linux, Steam Deck (real sleep/wake and Wi-Fi toggles) and the Windows build under Wine; no `overedv_game.so`/`.dll` rebuild required.
- **Server (`v.overed.link`):** vanished connections are now released after about 30 seconds instead of 150, so reconnecting players are no longer refused with "already logged in elsewhere".

---

## [v0.2.9-beta] - 2026-12-09

### Cutscenes & Co-op/Versus Teammate Emblems in Ultrawide / 16:10
- **Native 16:9 Cutscenes Across Odd Aspect Ratios (`port/acv_ui_mouse.{h,cpp}`, `port/acv_camera.{h,cpp}`):**
  - Locked both pre-rendered FMV cinematics and real-time 3D `.mqb` / in-engine cutscenes (including story drop-in sequences and mid-mission cinema bars) to native **16:9** (pillarboxed on `21:9` / `32:9`, letterboxed on `16:10`) with original authored FOV (`fov_offset` suppressed during cutscenes, Sniper Mode, and 16:9 menus/briefings).
  - Kept edge-to-edge `16:10` Vert+ and `21:9` / `32:9` Hor+ strictly for active 3D combat and in-combat Pause/Result dialogs, snapping cleanly from 16:9 drop-in to full ultrawide the moment Combat Mode engages.
- **Fixed Floating Co-op & Versus Player Emblems in Ultrawide / 16:10 (`port/acv_camera.{h,cpp}`, `port/acv_game_calls.h`, `port/tests/test_acv_camera.cpp`):**
  - Fixed Co-op (`MissionFrontend` `0x0060D238`) and Versus (`VsFE_Player` `0x0062F928`) Friend AC emblems, squad numbers, and off-screen arrows floating away from teammate ACs on `21:9`, `32:9`, and `16:10` displays.
  - Temporarily rebuilds `render_ctx`'s world-to-screen projection (`0x00212EE0`) to native `16:9` (with `camera_hud_projection_fov_rad` handling `16:10` Vert+ un-expansion) across teammate emblem updates so RSX's 2D HUD unstretch cancels out identically to `MapScan` — no `overedv_game.so`/`.dll` rebuild required.

---

## [v0.2.8-beta] - 2026-12-09

### Windows CTD Fix (Issues #1 & #2)
- **Fixed Windows Win32 Capture-Reentrancy Crash (`0xE06D7363`, `port/acv_input.cpp`, `port/acv_menu.cpp`, `port/tests/test_acv_input.cpp`):**
  - Fixed a crash-to-desktop on Windows 10/11 when clicking or releasing the mouse button (`std::system_error: resource_deadlock_would_occur`, exception `0xE06D7363`) caused by Win32 `ReleaseCapture()` / `SetCapture()` synchronously dispatching `WM_CAPTURECHANGED` / `WM_SETCURSOR` back into `WndProc` while holding `g_input_mtx`.
  - Switched `g_input_mtx` to `std::recursive_mutex`, added lock-free `g_mouse_captured_fast` for `WM_SETCURSOR`, committed capture flags prior to OS capture calls with rollback on failure, and filtered non-input Win32 notifications in `overlay_wndproc()` before acquiring `g_menu.mtx`.

### Wide & Ultrawide (`16:10`, `21:9`, `32:9`, `Auto`) Unstretched UI, HUD & Culling Fixes
- **Unstretched 2D Menus & Combat HUD Across All Aspect Ratios (`patches/0072-rsx-16x10-ui-unstretch.patch`, `patches/0077-rsx-ultrawide-ui-unstretch.patch`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_menu.cpp`):**
  - Full-2D & menu screens (Title, Loading, World Menu, Garage, Workshop, Shop, Paint, Decal/Emblem) now cleanly **pillarbox to 16:9** on `21:9` / `32:9` displays and **letterbox to 16:9** on `16:10` displays instead of stretching.
  - Combat 3D renders full edge-to-edge **Hor+** (`21:9` / `32:9`) and **Vert+** (`16:10`) while keeping 2D HUD elements 1:1 unstretched inside the centered 16:9 band, preserving full-width post-process passes, and keeping mouse menus, Recon markers, and Chase Reticle / Scan caret aligned.
- **Eliminated 16:10 / Ultrawide Edge-of-Screen Geometry Flicker (`port/acv_camera.{h,cpp}`, `port/acv_game_calls.h`):**
  - Expanded view-frustum, occlusion-culling, and Combat CSM shadow cascade hooks (`0x00A06ED8`, `0x00A2E238`, `0x00A30070`, `0x00A3CC1C`, `0x00A51A30`, `0x010D3640`) so panning on `16:10` (including Steam Deck preset) and ultrawide no longer pops geometry near screen edges.
  - Added read-only `ACV_SniperMode` detection (`0x00A0B950`) so sniper scope views pillarbox/letterbox cleanly to `16:9` with no ultrawide edge light leak.

### Display, Graphics, Performance Monitor & Save/Community Tools
- **Live Perf Monitor Overlay (`port/acv_menu.cpp`, `port/acv_config.{h,cpp}`):**
  - Added a toggleable in-game Performance Monitor (`Off` / `FPS` / `Compact` / `Full` with frametime sparkline and PPU/SPU/RSX metrics) in **Display & Controls**.
- **Graphics Presets, Display Extras & Clean Shader Toast (`patches/0071..0076`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Added live **Graphics Presets** (`Steam Deck`, `Balanced`, `High`, `Ultra`), **Monitor Selector**, **Window Mode** (`Windowed` / `Borderless` / `Fullscreen`), **Anisotropic Filtering**, **Shadow Resolution**, **Texture LOD Bias**, **VSync** toggle, and a concise **`COMPILING SHADERS...`** toast.
- **Save Backup / Restore & AC Schematic Share Codes (`port/acv_save_backup.{h,cpp}`, `port/acv_share_codes.{h,cpp}`):**
  - Added 1-click ZIP Save Backup / Restore inside Save Profiles and copy/paste **`ACV1-...`** AC Schematic Share Codes.

### Decal Freeze Fix, Controls, UI Mouse & GPU Button Glyphs
- **Fixed Paint / Decal Apply Freeze (`port/acv_decal_fix.{h,cpp}`, `patches/0071-gcm-tile-info-abi.patch`):**
  - Fixed a hang/freeze when applying decals (`func_0092CE50` jump-table dispatch & `cellGcmGetTileInfo` ABI).
- **Controls, Scan Mode Caret, Native UI Mouse & GPU Button Prompts (`port/acv_input.{h,cpp}`, `port/acv_ui_mouse.{h,cpp}`, `port/acv_glyphs.{h,cpp}`, `port/acv_menu.cpp`):**
  - Centered the Scan Mode cursor and rendered a directional caret that rotates toward mouse pull.
  - Added custom control schemes (including `IJKL` preset), live 16-button gamepad remapping reflected in the F1 overlay legend, native decoupled UI list hover/scroll/click + Mission Select tactical map cursor, and uncompressed `1024x512` RGBA8 GPU-side button prompt overrides with mipmaps.

---

## [v0.2.7-beta] - 2026-12-08

### High-FOV World Geometry Fix
- **Eliminated Multi-Pass FOV Compounding & Edge Culling Breakage (`port/acv_camera.{h,cpp}`, `port/tests/test_acv_camera.cpp`):**
  - Fixed high custom FOV offsets (`+15 deg`..`+25 deg`) breaking world geometry, popping out walls/bridges/buildings at screen edges, shrinking the HUD reticle, and desyncing the distant backdrop from foreground terrain.
  - **Root causes fixed:**
    1. `func_0019AD40` (`SetNearFar`, called every frame by distant/backdrop and restore render passes) reconstructed a stack `CamDesc` from `[render_ctx + 0x440]` (already offset by `+fov_offset`), compounding `+fov_offset` 2x–3x per frame (`45 -> 70 -> 95 -> 110 deg`) while frustum culling (`func_00212EE0`) ran at `70 deg`. Added `RenderCtxFovCache` per persistent `RenderCtx` to recover the exact game-authored FOV on `SetNearFar` round-trips.
    2. In-place writes to persistent heap `CamDesc` structs caused subsequent render passes copying them (`func_00DC3FA8`/`func_00DC3B08` in Workshop and menus) to double-apply `+fov_offset` (`40 -> 65 -> 90 deg`). Switched to a non-mutating 32-slot scratch `CamDesc` redirect via `func_0019A738`'s callee-saved `r31` in `VM_HLE_INJECT_BASE`.

### Expanding-Blade Launcher, Folder-Tabbed Overlay & SteamOS UX
- **Pre-Boot Launcher Redesign (`port/acv_menu.cpp`, `port/acv_tactical_map.{h,cpp}`):**
  - Replaced the flat vertical menu with an expanding 3-column blade layout (`OVERED` with live `v.overed.link` tactical map backdrop, `INDEPENDENT`, and stacked `OFFLINE` / `SETTINGS` tiles) that smoothly animates focus (`dt`-clamped) with full mouse hover/click and controller/keyboard navigation.
  - Added clickable **World Mode** toggle inside the `OVERED` blade, calm Signed-In pilot card, and an always-visible `v0.2.7-beta` / update badge.
- **Folder-Tabbed In-Game Overlay (`F1` / `Home`, `port/acv_menu.cpp`):**
  - Reorganized the in-game overlay into compact manila-folder tabs (`GENERAL`, `DISPLAY`, `CONTROLS`, `ONLINE`, `ABOUT`) with `LB`/`RB` (or `Q`/`E`) switching, slider bars with hover/drag, and live **Field of View** / **Aspect Ratio** controls.
- **SteamOS / Steam Deck On-Screen Keyboard (`port/acv_menu.cpp`):**
  - Automatically triggers SteamOS's native GamepadUI floating virtual keyboard (`steam://open/keyboard`) when focusing text inputs in Gaming Mode, with a manual `Keyboard` toggle and `virtual_keyboard` setting (`auto` / `on` / `off`).

### 1-World-Save-Per-Account, Auto-Updater, Portable Mode & Diagnostics
- **1-World-Save-Per-Account Rework (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Scoped `[WORLD]` save tracking per account (`world_account=<online_id>` in `world_synced.marker`), preventing accidental cross-account overwrite and guiding pilots cleanly when switching World accounts or cloning Independent saves.
- **Phase 2 SHA-256 Verified 1-Click Auto-Updater (`port/acv_updater.{h,cpp}`, `port/tests/test_acv_updater.cpp`):**
  - Downloads releases directly from GitHub (`OveredV-x86_64.AppImage` on Linux, `OveredV-win64.zip` on Windows), verifies `SHA256SUMS.txt` cryptographically before staging, and applies atomically with automatic rollback and clean re-exec (`Linux`) / helper swap (`Windows`).
- **Official Portable Mode, Rotating Logs, Crash Detector & Unified Bug Report (`port/acv_diagnostics.{h,cpp}`, `port/acv_menu.cpp`, `.github/ISSUE_TEMPLATE/`):**
  - Added official Portable Mode detection (`.home` / `portable.txt` / sibling `gamedata/`), one-click **Open Folder**, 5-file rotating `overedv.log`, previous-session unclean-exit detection (with PID/lock verification), and a unified **Report a Bug** button that copies privacy-scrubbed diagnostics and opens the pre-filled GitHub issue template.

### Cross-Play & Networking Hardening (`Patches 0068–0070`)
- **Unified RPCS3 PBKDF2-HMAC-SHA3-256 Wire Password (`Patch 0070`, `port/acv_config.cpp`):**
  - Derives RPCS3's `PBKDF2-HMAC-SHA3-256` wire password automatically on login with transparent legacy fallback so the same OveredLink account works seamlessly across OveredV, RPCS3, and the web portal.
- **Retail PS3/RPCS3 Main-Thread Stack Parity (`Patch 0069`):**
  - Allocates `main_thread`'s 512 KB stack first at `0xD0001000..0xD0080FFF` matching retail PS3/RPCS3, eliminating `0x00F58880` / `0x00E4354C` `FixedString` pointer crashes during simultaneous OveredV <-> RPCS3 cross-play sessions.
- **Domain-Separated OVRL v1 Relay Cookies (`Patch 0068`):**
  - Prefixes OVRL v1 relay HMAC ticket tokens with `OVRL1` domain separation matching `OveredLink`.

---

## [v0.2.6-beta] - 2026-12-08

### Networking, Multi-Room RPCN, OVRL v1 Relay & Host Migration
- **Authenticated OVRL v1 UDP P2P Relay & Concurrent Multi-Room Isolation (`patches/0066-rpcn-multiroom-and-ovrl-relay.patch`, `port/tests/test_np_rpcn_relay_multiroom.c`):**
  - Added automatic authenticated **OVRL v1** UDP P2P relay fallback (`v.overed.link:36100`, verified via ECDSA-signed RPCN tickets) when direct UDP hole-punching is blocked by strict/symmetric NAT, VPNs, or routers without NAT hairpinning — with automatic upgrade back to direct P2P whenever direct traffic succeeds.
  - Scoped room & peer state per `room_id` so World Mode **Team Sessions** and **Sortie / Mission Rooms** run concurrently without leaving a sortie tearing down the team room.
  - Fast-fallback same-WAN (hairpin) peers to OVRL at `200 ms`, inherit relay state across concurrent rooms, route outbound packets by connection priority (`direct > relay_connected > relay_bound`), avoid gating live packets for peers already established in another room, and recover seamlessly from dropped `OVRL_BIND_ACK` packets or transient RPCN disconnects.
- **Team Room Host Migration (`patches/0066-rpcn-multiroom-and-ovrl-relay.patch`, `ps3recomp/libs/network/tests/test_np_matching2.c`):**
  - Emits `ROOM_EV_RoomOwnerChanged` (`0x1105`, 32-byte PS3 SDK `SceNpMatching2RoomOwnerUpdateInfo`) when a room owner leaves an `OWNER_AUTO_GRANT` / RPCN room and selects the lowest remaining `member_id` (matching RPCN's `BTreeMap`), preventing remaining teammates from timing out and dropping out of the Team Room when the host disconnects.
- **Cross-Subnet LAN & Double-NAT P2P Support (`patches/0065-rpcn-cross-subnet-lan-p2p.patch`, `port/tests/test_np_rpcn_lan.c`):**
  - Allows cross-subnet RFC 1918 LAN peers and double-NAT / hairpinned `SIGN v3` handshakes to connect cleanly without false private-IP rejection.

### Audio & Graphics Fixes
- **Eliminated Sortie Audio Hitching (`scripts/build_spu_jobs.py`, `scripts/spu_table.json`, `spu_schema` `2 -> 3`):**
  - Lifted the missing FMOD SFXReverb SPU DSP overlay (`fmod_dsp_sfxreverb`, `spu_0022`), eliminating `10-27 ms` SPU interpreter stalls per `5.33 ms` audio block during sorties. Existing installs will run a quick incremental Setup Wizard update on first launch to rebuild `overedv_game` with the newly lifted overlay.
- **Fixed World Menu Marquee Clipping (`patches/0067-rsx-d3d12-vp-scissor.patch`):**
  - Recorded `NV4097_SET_SCISSOR_HORIZONTAL/VERTICAL` per VP draw in `rsx_d3d12_backend.c` (with draw-merge scissor guards) and intersected the guest scissor rect with the viewport before `RSX_SCALE` scaling, keeping scrolling UI marquees clipped inside their boxes.

---

## [v0.2.5-beta] - 2026-12-07

### Cross-Play Rendezvous & NAT Compatibility Fix (OveredV <-> RPCS3)
- **Eliminated False NAT Type Mismatch (`0x7A1C`) When Joining Cross-Play Rooms (`patches/0064-matching2-signaling-abi-and-nat-sync.patch`, `port/tests/test_np_online_patch47.c`):**
  - Fixed a Matching2 signaling race where joining a World Mode Team Rendezvous / Mock Battle / Free Battle room hosted by RPCS3 (or another OveredV client) failed with *"There are NAT Type compatibility issues with one of the participants. Could not join."*
  - **Fast RPCN SIGN v3 Lockstep Signaling:** `sceNpMatching2` now processes inbound signaling updates on `P2P_SIG` (`0x11`) immediately without stalling on an unrelated recv timer, exchanges `SIGN_REQ` / `SIGN_ACK` directly via RPCN v34 relay/direct paths, and delivers `SIG_EV_Established` (`0x5102`) cleanly before the game's NAT check window expires.
  - **Pre-Established P2P Packet Gate:** Incoming UDP game packets from a peer whose `SIG_EV_Established` (`0x5102`) notification is still queued are held back until signaling establishment is delivered, matching retail PS3/RPCS3 ordering so ACV's signaling-ready check never trips prematurely.
  - **Exact PS3 SDK Matching2 Struct ABI & Capacity:** Fixed `SceNpMatching2RoomMemberDataInternal` (exact 80-byte layout) and internal binary attribute struct alignment (24 bytes), propagated `world_id` on `JoinRoom`, raised PSNR `MAX_PEERS` to `32`, and reported `STUN_OK` from `cellNetCtlGetNatInfo()`.

### RPCS3 World Mode Setup & Maintenance
- **RPCS3 World Mode Guide & Repo Hygiene (`docs/setup-guide.md`, `patches/0062-matching2-team-session-and-rpcn-fixes.patch`):**
  - Documented retail `v01.03` `EnvironmentID=50011` patching alongside the OveredLink RPCS3 patch generator so RPCS3 cross-play pilots see World Mode sessions cleanly.
  - Removed dead `room_has_pwd` checks in patch `0062` and cleaned up CI/repo hygiene across Linux and Windows workflows.

---

## [v0.2.4-beta] - 2026-12-07

### Native 16:10 (Steam Deck) & Ultrawide Hor+ Aspect Ratio + Custom FOV
- **Live 3D Camera Projection Hook (`port/acv_camera.{h,cpp}`, `port/acv_game_calls.h`, `port/acv_menu.cpp`):**
  - Added live **Aspect Ratio** modes (`Auto (Window)`, `16:9 (Native)`, `16:10 (Steam Deck)`, `21:9 (Ultrawide)`, `32:9 (Superwide)`) paired with `RSX_ASPECT`.
  - Uses **Vert+** on taller-than-16:9 displays (`16:10` Steam Deck `1280x800` fills the screen with zero black bars and zero horizontal cropping) and **Hor+** on ultrawide displays (`21:9` / `32:9`), while leaving 1:1 shadow/env maps untouched and keeping `CLockSightManager` lock-on boxes 1:1 aligned.
  - Added a live **Field of View (FOV)** offset (`-10 deg` to `+25 deg`) with automatic smooth zoom taper below 35 deg so Sniper Rifles and Sniper Cannons preserve their exact magnification.

### One-Click PvP-Ready Profile, AC6 KB+M Preset, Keybind Remapping & SDL2 IMU Gyro Aim
- **In-Launcher `+ PVP-READY CLONE` (`port/acv_save_pvp.{h,cpp}`, `port/acv_menu.cpp`):**
  - Clean-room C++ port of `scripts/acv_save_edit.py --mp-ready` inside **Save Profiles**. Clones the selected pilot into a brand-new isolated `[INDEP]` profile (never touching your default save or `[WORLD]` slot) with `99,999,999 Au`, Team Level 50, all 338 Shop parts + 5 playable Overed Weapons, cleared Story/Order missions (from your local mounted `param/` files), and all emblems & workshop items unlocked.
- **KB+M Presets, Interactive Keybind Remapper & Sniper Zoom Sensitivity (`port/acv_input.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Added **AC6 Modern** KB+M preset alongside **Type-A (Classic)** and clickable live **Combat Keybinds** remapping (supporting keyboard + RMB/MMB/Mouse4/Mouse5 + explicit `BIND LMB`, protecting `Esc`/`F1`/`F2`).
  - Added independent **Sniper / Zoom Sensitivity** (`25%..200%`, default `100%`) in **Aim & Reticle** scaling both mouse and gyro smoothly while zoomed.
- **Native SDL2 IMU Gyro Aim (`port/acv_input.{h,cpp}`):**
  - Native Steam Deck & DualSense gyroscope aiming via `SDL_SENSOR_GYRO` (`OFF`, `Aim (Hold L2)`, `Scan / Zoom`, `Always ON (3D)`) with sensitivity, invert Y, deadband filtering, automatic disable in menus/overlay, and sensor power-off when `OFF`.

### Quality of Life & RPCS3 Crossplay Documentation
- **Mute Audio on Window Unfocus (`patches/0063-audio-host-mute.patch`, `port/acv_menu.cpp`):**
  - Lock-free host mute silences SDL2/WASAPI audio cleanly when Alt-Tabbed while keeping ACV's mixer clock intact.
- **One-Click `COPY BUG INFO` (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Copies a privacy-safe, pure-ASCII diagnostic summary (version, platform, display/aspect/FOV, controls/gyro, online mode) with zero IPs, hostnames, credentials, Online IDs, pilot names, or local file paths.
- **RPCS3 Crossplay & World Mode Docs (`docs/setup-guide.md` + `OveredLink` `/api/world/rpcs3-patch`):**
  - Documented exact RPCS3 0.0.43 configuration for **OVERED** crossplay, optional World Mode patch download, and why **INDEPENDENT** is OveredV-only.

---

## [v0.2.3-beta] - 2026-12-07

### World Mode Team Session Fix & Offline-to-Online Save Parity
- **Team Creation & Team Session (`QuickJoin`) Fixed (`patches/0062-matching2-team-session-and-rpcn-fixes.patch`):**
  - Fixed `sceNpMatching2LeaveRoom` returning `SCE_NP_MATCHING2_ERROR_ROOM_NOT_FOUND` (`0x80022335`) synchronously when not yet in a room (instead of sending a bogus `LeaveRoom(0)` that caused an async `0x80022B13` abort right before `CreateJoinRoom`).
  - Implemented `binFilter` matching in `SearchRoom`, forwarded `roomPassword` + `passwordSlotMask` via `np_rpcn_set_room_password`, clamped `SearchRoomRequest.max` from `100` to `20`, raised room/member capacity from `16` to `32`, and handled `NO_SUCH_ROOM` leave-race responses cleanly.
- **Full World Mode <-> Independent Save Parity (`OveredLink` + `port/acv_world.cpp`, `port/stubs.cpp`):**
  - Fixed `RPC 1001` (`GetUserInfo`) on `OveredLink` to stay read-only and return ACV's authentic `0x1C` (`USER_NOT_FOUND`) detail code for unregistered pilots so ACV enters its retail offline-to-online registration flow (`1073 -> 1145 -> 1144 -> 1109`) instead of triggering `"Found save data on server"` and wiping `GPROG.DAT`.
  - Preserved local `GPROG.DAT` Au (`RPC 1145` field `F3`), local/preset player & team emblems (`RPC 1061` & `RPC 1062`), and existing user metadata (`RPC 1004`), and moved `world_install_hooks()` after the pre-boot launcher so non-World profiles are never backed up or marked `[WORLD]` before clicking Launch.
- **Pilot-Named Save Profiles & World Mode Save Check (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Save profiles now read and display their actual in-game Pilot Name, Au balance, and playtime directly from `GPROG.DAT`, tagged with `[INDEP]` or `[WORLD]` badges.
  - Launching a non-World profile with World Mode enabled now prompts **`WORLD MODE SAVE CHECK`** with one-click **`CLONE FOR WORLD`** (skipping `world_backups/` and `world_synced.marker` so clones stay cleanly isolated for two-way Independent/World switching), **`USE THIS SAVE`**, or **`CANCEL`**.

### Pre-Boot Launcher Fixes & Decluttered UI
- **Bugs Fixed & Visually Verified (`port/CMakeLists.txt`, `port/acv_config.cpp`, `port/acv_menu.cpp`, `port/acv_tactical_map.{h,cpp}`, `run.sh`):**
  - Single-sourced version `v0.2.3-beta` across the launcher, Setup Wizard, Welcome notice, and Windows resource metadata (fixing the stale `v0.2.1-beta` display).
  - Fixed Steam Deck input detection (`SteamDeck=1` / `SteamGamepadUI=1` / Valve `Jupiter` & `Galileo` DMI) so Steam Deck shows `Input: Steam Deck` and defaults fresh configs to gamepad controls + Steam Deck glyphs instead of `KB+M`.
  - Replaced all non-ASCII separator glyphs (`·`, `—`) across launcher UI strings and `run.sh` window title with pure printable ASCII (fixing `??` artifacts in Online Modes and the X11 title bar) and added an ASCII regression unit test.
  - Preserved true `860:360` aspect ratio on the Pilot Map (`lat -56..+84`, matching `overed.link`) to eliminate map squishing.
  - Decluttered the pre-boot `ACTIVE CONFIG` card and calm Signed-In OVERED card (hiding Sign In / Create / Recover behind `SWITCH ACCOUNT`).

---

## [v0.2.2-beta] - 2026-12-06

### Non-Intrusive 1-Click Invite Join (OveredV ↔ RPCS3)
- **Zero Gameplay Interruptions (`port/acv_social.{h,cpp}`, `port/acv_menu.cpp`, `patches/0061-scenp-basic-invite-join.patch`):**
  - Incoming room invites and friend requests now queue cleanly (FIFO) so simultaneous notifications never overwrite each other, show device-aware hints (`[L3+R3]` on controller/Steam Deck vs `[ESC]` on KB+M), and leave a subtle corner pip (`1 INVITE` / `1 FRIEND REQ`) after expiring until you open **Online & Friends**. They **never** pause gameplay or pop up overlays.
  - Added an explicit **`JOIN`** button (plus `+N` count) to the incoming invite banner inside `ESC` / `L3+R3` → **Online & Friends**. Clicking `JOIN` triggers ACV's native `sceNpBasic` invite-accept path (`sceNpBasicGetEvent` `0x0E` + `sceNpBasicRecvMessageAttachmentLoad` `0x64A704CC`) across both OveredV ↔ OveredV and OveredV ↔ RPCS3 invites.

### Streamlined 4-Mode Online Stack, World Mode (Beta) & UI/UX Polish
- **4 Online Modes & OveredLink Stack (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/acv_world.{h,cpp}`):**
  - Simplified Online Modes to **`OFFLINE`**, **`OVERED`** (dedicated OveredLink RPCN server — separate from main public RPCS3 RPCN — with RPCS3 crossplay, friends, leaderboards, and opt-in **World Mode Beta** at `v.overed.link:50017` with pinned RSA key & automatic `GPROG.DAT` backup), **`INDEPENDENT`** (zero-account IP-private forced relay), and **`CUSTOM / LAN`** (self-hosted [OveredLink](https://github.com/shameless-vibecoder/OveredLink)).
  - Multi-pass UI/UX polish across the Pre-Boot Launcher, In-Game Live Settings (`PILOT PROFILE`, disabled `COPY ROOM DETAILS` when outside a lobby, cleaner `ONLINE & FRIENDS` footer, higher legibility on Steam Deck, `ACCOUNT REMEMBERED` vs `VERIFIED` distinction, RPCS3 crossplay hint), and the **Setup Wizard** (`Update 01.03` shows cyan `AUTO-DOWNLOAD` badge instead of red `MISSING`, plus a 2-press `B` / `Esc` exit guard during configuration).

---

## [v0.2.1-beta] - 2026-12-06

### Online 60 FPS Unlocked (Vanilla+ Complete)
- **Live 60 FPS Mode in Online Multiplayer (`port/acv_fps.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Removed the offline-only lock on 60 FPS after completing full static + runtime gameplay parity audits (`0.994×–1.016×` across yaw turn speed, jump peak height, gravity, Hi-Boost EN/delay, EN regen, and rifle fire rate) and live 2-device private-room PvP testing (`60 vs 30` and `60 vs 60` over `overedv-server`, verifying ~25 Hz frame-rate-independent UDP packet rate, `0.02–0.04 s` match clock parity, `0.23–0.79 m` 3D remote AC sync, live mid-match switching, and clean `Versus Result` teardown).
  - Renamed the setting cleanly to **`Frame Rate`** (`30 FPS (Native)` / `60 FPS`, persisted as `fps_60=0|1` with full backward-compatibility for `sp_60fps_test` and `ACV_SP_60FPS` / `ACV_60FPS`), live-toggleable via `ESC` / `L3+R3` in both Offline and Online modes.

---

## [v0.2.0-beta] - 2026-12-06

### Live OveredV ↔ RPCS3 Crossplay & 5 Online Modes
- **Live RPCN v34 Crossplay with RPCS3 (`patches/0057-np-rpcn-client-and-crossplay.patch`, `patches/0058-rpcn-crossplay-signaling-and-worlds.patch`):**
  - Built a clean-room RPCN v34 TLS + UDP 3657 signaling client (`ps3recomp/libs/network/rpcn/`) implementing RPCS3's exact 75-byte VPort-0 Subset-1 `SIGN v3` P2P handshake (`CONNECT` → `CONNECT_ACK` → `CONFIRM` with RTT timestamp echo), 6-byte VPort P2P framing, multi-world `GetWorldInfoList` (`[65537, 65538]`), and official PS3 `CASTTYPE` constants.
  - Verified live end-to-end **OveredV ↔ RPCS3 (`v0.0.43`)** Free Battle matchmaking, room join, `SIGN v3` P2P establishment, synchronized Briefing, and live 3D PvP combat on **`v.overed.link:31313`**.
- **5 Online Modes (`OFFLINE` / `OVERED` / `UNRANKED` / `LOCAL` / `CUSTOM`):**
  - **`OVERED` (`v.overed.link:31313`):** Community RPCN v34 server with full OveredV + RPCS3 crossplay, persistent accounts with email verification & password recovery, friends list, and leaderboards.
  - **`UNRANKED` (`v.overed.link:36100`):** Zero-account forced-relay IP-private PvP server (no port forwarding, no account required).
  - **`LOCAL`** & **`CUSTOM`**: One-click LAN/localhost or custom self-hosted RPCN/PSNR servers with per-host credential scoping and strict TLS verification.
  - Private RPCN credentials are stored separately in a `chmod 0600` file (`gamedata/rpcn_account.ini`) and passed in-memory only (never exported to process environment variables or written to `acv_launcher.ini`).

### Account Portal, Friend Management & Unified Pilot Map (`https://overed.link/`)
- **Web Account Portal & Friend Management (`server/`):**
  - Minimalist ACV-themed web portal at **`https://overed.link/`** supporting account creation (with one-time email verification), sign-in (verification code only needed on first login), password recovery, account deletion, and live **Friend Management** (`+ ADD` by callsign, inline `ACCEPT` / `DECLINE` for incoming requests, `CANCEL` sent requests, and two-tap `REMOVE`).
  - Split-secret `HttpOnly; Secure; SameSite=Strict` session cookies (AES-256-GCM in-memory credential sealing, zero disk persistence, strict CSRF `Origin`/`Sec-Fetch-Site` enforcement, and per-IP/per-user rate limits).
- **Unified OVERED + UNRANKED Global Pilot Map:**
  - Merged live coarse (~220 km) regional telemetry from both **OVERED** (RPCN) and **UNRANKED** (relay) onto a single map with orange (`OVERED`), cyan (`UNRANKED`), and split two-tone markers while preserving `/api/map` v1 backward compatibility for older launchers.

### Controls, Clipboard & UI/UX Polish
- **Toggleable On-Screen Keyboard (`Controls` & In-Game Overlay Page 0):**
  - Added an **`On-Screen Keyboard`** setting (`Auto (Gamepad)` / `Always ON` / `OFF`, persisted in `acv_launcher.ini`) so PC keyboard+mouse players get sleek compact text modals & in-game OSK dialogs without an unwanted virtual key grid popping up, while gamepad / Steam Deck users still get full virtual key input automatically — plus an on-demand **`KEYS` / `HIDE KEYS`** button inside every text dialog.
- **Full Clipboard Access (`Ctrl+V` / `PASTE` + Invite Copy):**
  - Wired OS clipboard paste (SDL2 on Linux, Win32 Unicode clipboard on Windows) into all launcher modals, in-game `cellOskDialog` prompts, and one-click room/server invite copying.
- **Menu & Navigation Polish:**
  - Added two-tap confirmation guards on in-game **Restart to Launcher** and **Quit Game**, safe default focus on **CANCEL** in profile delete confirmations, password **SHOW / HIDE** toggles, and clean pre-boot Online Mode & Account sub-panels (`Sign In`, `Create`, `Recover`).

---

## [v0.1.11-alpha] - 2026-12-06

### Integrated OveredV Mini-XMB (`ONLINE & FRIENDS` Overlay Page)
- **Fixed Blank-Screen Hangs on Player Profile & Invite Friend (`patches/0056-np-profile-basic-gui-and-invites.patch`):**
  - Implemented all 6 previously missing `sceNp` NIDs ACV imports (`sceNpProfileCallGui`, `sceNpBasicSendMessageGui`, `sceNpBasicAbortGui`, `sceNpBasicGetBlockListEntry`, `sceNpLookupNpIdAsync`, `sceNpManagerGetNetworkTime`).
  - Clicking a pilot's profile or **"Invite Friend"** inside ACV now wakes and opens the native OveredV overlay directly on **Page 2 (`ONLINE & FRIENDS`)** instead of getting stuck on a blank PSN loading screen, and always completes ACV's `SceNpProfileCallback` / `SceNpBasicEventHandler` (`SEND_CUSTOM_DATA_RESULT`) + `SYSTEM_MENU_CLOSE` on close (with a non-blocking headless fallback).
- **Unified In-Game Social & Online Hub (`port/acv_social.{h,cpp}`, `port/acv_menu.cpp`):**
  - Expanded the `ESC` / `L3+R3` in-game overlay to 3 pages (**`DISPLAY & CONTROLS`**, **`AIM & RETICLE`**, **`ONLINE & FRIENDS`**) with an unread invite count badge.
  - Added **Friends**, **Recent Pilots** (auto-populated from Free Battle rooms), and **Block List** persisted atomically to `gamedata/social.ini` and bridged directly to ACV's `sceNpBasicGetFriendList*` / `sceNpBasicGetBlockList*`.
  - Added live presence badges (**Offline / Online / In Room `#id` / In Match**), one-click **Invite** buttons, **Pilot Profile Cards**, clickable room member chips, **Copy Room & Server Info to Clipboard** (SDL2 on Linux, Win32 Unicode clipboard on Windows), live **Discord Rich Presence** toggle, and **Global Pilot Radar** summary.
  - Added a non-blocking top-right **In-Game Invite Toast** during gameplay when another pilot invites you to a room.
- **Backward-Compatible Presence & Invite Server Opcodes (`server/`):**
  - Added `QUERY_PRESENCE` (`0x17`) -> `PRESENCE_LIST` (`0x97`) and `SEND_INVITE` (`0x18`) -> `INVITE_RECEIVED` (`0xA8`) push to `overedv-server` (live on `v.overed.link:36100` while remaining 100% compatible with `v0.1.10-alpha` clients).

---

## [v0.1.10-alpha] - 2026-12-05

### Live Forced-Relay Online Multiplayer (PC + Steam Deck Verified)
- **Fixed Forced-Relay P2P Room Joins (`patches/0055-psnr-forced-relay-route-flag.patch` + `server/`):**
  - Routed `np_psnr_p2p_route()` and `np_psnr_stream_connect()` ahead of `sys_net`'s direct-LAN address guard in `sysNet.c` so relayed peer datagrams and streams are never blocked as local addresses.
  - Switched server synthetic peer endpoints from `100.64.x.x` to RFC 2544 **`198.18.x.x`** and emitted `ROUTE` (`0x03`) ahead of `ROOM_JOINED` / `MEMBER_JOINED` so clients enable forced-relay before signaling fires (zero direct UDP punches).
  - Updated UDP relay handling to learn/refresh authenticated client UDP endpoints on first relay packet (preventing dropped initial handshakes and surviving NAT rebinds) and raised the default per-IP UDP limit to `1200` pkt/s for multi-device home routers / CGNAT.
  - Added a 4-second non-blocking TCP connect timeout in `psnr.c` so unreachable or mistyped server hostnames fall back cleanly instead of stalling boot.
- **Automatic Default Server Migration (`v.overed.link:36100`):** Fresh installs and untouched pre-`v0.1.9` configs (`127.0.0.1` while Offline) automatically default to **`v.overed.link:36100`** while preserving explicit self-hosted server settings.

### Higher-Detail Natural Earth Live Pilot Map & Active Match Tracking
- **Natural Earth 110m Vector World Map:** Upgraded both the web radar at **`https://overed.link/`** (113 rings / 3,162 vertices) and the in-launcher D3D12 **Online** tab widget (`port/acv_tactical_map.cpp`, 71 rings / 1,015 vertices) from blocky placeholder polygons to crisp Public Domain Natural Earth 110m coastlines.
- **Live Coarse GeoIP & ACV Match Status:** Added compact gzipped `O(log N)` binary-search coarse 2° (~220 km) region lookup (`server/scripts/build_geoip_csv.py`, city names stripped, RAM-only, zero IP logs) and updated the default `MatchFlag` (`0x40000001`) so ACV's live in-sortie flag (`0xD0000000`) accurately lights up **`IN MATCH`** on `/api/stats` and `/api/map`.

---

## [v0.1.9-alpha] - 2026-12-05

### Faster Boot, Mouse-Navigable Welcome Screen & Update Alerts
- **Skip Offline PSN Boot Pop-Ups (On by Default, Toggleable):** Automatically skips the 3 offline PSN sign-in/error prompts at boot straight to the FromSoftware logo and Welcome Screen (verified safe on both brand-new saves and existing saves; automatically disabled in Online mode).
- **Interactive Welcome Screen:** Displays the active OveredV version, concise patch notes, and GitHub URL, with full left-click advance anywhere on the screen and a clickable bottom **Report Bug / GitHub** button below the copyright line.
- **Non-Blocking GitHub Update Checker:** Checks `releases/latest` asynchronously on startup (WinHTTP on Windows, `curl` with AppImage library-path safety on Linux) and shows a clickable **`UPDATE: vX.Y.Z`** pill in the launcher footer when a newer version is available (toggleable in Display & Audio).

### Live Visual Clarity Controls (Scan Mode Tint & Boost Distortion)
- **Scan Mode Blue Tint (`Vanilla` / `Subtle 35%` / `Clean Neutral`):** Applies live host-side constant overrides to ACV's 1280×720 Scan Mode color-grading pass (`0x732df126817cf0f3`), dialing down or removing the heavy dark-blue wash while preserving Scan Mode HUD overlays, enemy outlines, Recon wave rings, and normal Combat grading.
- **Boost Screen Distortion (`Vanilla` / `Reduced 35%` / `Off`):** Reduces or removes Hi-Boost radial distortion and motion-streak overlay passes (`0x4c83462429063a85`, `0xb4a532c9274041f4`) live via the Pre-Boot Display menu or in-game `ESC` / `L3+R3` overlay.

### Relay-First IP-Private Multiplayer, Live Global Pilot Map & Optional Discord IPC
- **Self-Hostable Forced-Relay Server Stack (`server/`):** Added a pure-Go stdlib, MIT-licensed `overedv-server` (`psnr` wire-compatible TCP + UDP + TCP stream relay, atomic JSON leaderboards, per-IP rate limiting, Docker/Caddy ops, and an optional Python stdlib Discord status publisher). Defaults to **`-relay-only=true`**, assigning synthetic `100.64.x.x` virtual peer endpoints and immediate relayed UDP (`ROUTE` flags `0x03`, `patches/0055-psnr-forced-relay-route-flag.patch`) so players' real IP addresses are never exposed to other peers and zero port-forwarding is required.
- **Community Default + Self-Hosting Support:** Pre-configured **`v.overed.link:36100`** as the default Online server preset while keeping **Offline** local play and **Custom / Self-Hosted** server host/port editing one click away.
- **Halo 3-Style Live Global Pilot Map:** Added a privacy-first coarse (~220 km 2° grid, RAM-only, zero IP logs) `/api/map` & `/api/stats` feed, a self-contained web radar UI at `https://v.overed.link/`, and a native D3D12 vector world radar widget inside the launcher's **Online** tab (`port/acv_tactical_map.{h,cpp}`).
- **100% Optional Zero-SDK Discord Rich Presence (`port/acv_discord.{h,cpp}`):** Native local IPC client over Windows named pipes and Linux/Flatpak/Snap Unix sockets; silently no-ops with zero errors if Discord is absent or disabled.

### 60 FPS Engine Audit Notes
- Static and reverse-engineering audit confirmed ACV's main loop (`func_002281A0`), EN drain/recovery (`func_00B902A8`), `AcAction` timers, and enemy weapon timers are already variable-timestep (`dt` in seconds, no 30 Hz clamp), and that `func_00A984E4`/`func_00A944E8`'s `1/30` values are `2.0/60` movement tuning constants rather than timesteps. `Frame Rate (Offline SP Test)` remains live-toggleable in Offline mode while the remaining 3 edge candidates are profiled.

---

## [v0.1.8-alpha] - 2026-12-05

### Cross-Distro Linux & AppImage Portability
- **Built portable SDL2 2.32.8 with dynamic (`dlopen`) backends** (`X11`, `Wayland`, `libdecor`, `PipeWire`, `PulseAudio`, `ALSA`, `KMSDRM`), eliminating the 18 distro-specific `DT_NEEDED` dependencies from Ubuntu's stock `libsdl2` that prevented launch on Fedora Workstation/Silverblue, pure PipeWire setups, minimal Arch, and NixOS.
- **Hardened `AppRun` and `overedv_builder.py` across Linux distros:**
  - Enforced `LC_NUMERIC=C` across `AppRun`, `run.sh`, Setup Wizard, and C++ runtime so comma-decimal locales (`de_DE`, `fr_FR`, etc.) no longer break float parsing or INI/JSON serialization.
  - Auto-detected host CA certificate bundles (`SSL_CERT_FILE` / `NIX_SSL_CERT_FILE` / `/etc/pki/tls/...` / `/etc/ssl/...`) so portable Python HTTPS works on Fedora, openSUSE, Arch, Ubuntu, and NixOS.
  - Preserved `XAUTHORITY` before portable `<AppImage>.home` overrides `HOME`, added desktop/Steam non-TTY session logging to `~/.local/share/OveredV/overedv.log`, fixed a stray `set -e` after Setup Wizard completion, guarded `.rap` key derivation, and expanded RPCS3 auto-discovery (`/media/*`, `$XDG_CONFIG_HOME/rpcs3`, `~/AppImages`).
  - Added desktop-aware file pickers (`XDG_CURRENT_DESKTOP` choosing `zenity`/`kdialog`/`yad`/`qarma`), drag-and-drop (`SDL_DROPFILE`) for folders/ISOs/PKGs/RPCS3, full controller + keyboard navigation in the Setup Wizard, exFAT/FAT32 symlink fallback, and `noexec`/NixOS `cc-wrapper` compiler checks.

### Windows 10/11 Hardening & Setup Fixes
- **Embedded Windows UTF-8, LongPath, and PerMonitorV2 DPI manifest** (`port/overedv.manifest`) in both `OveredV.exe` and `OveredV-Host.exe`, plus UTF-8 `fs::path` helpers and AV-lock retry on atomic saves — fixing crashes on non-ASCII Windows usernames and HiDPI displays.
- **Fixed Windows RPCS3 decryption (`--decrypt`):** removed Linux-only `QT_QPA_PLATFORM=offscreen` and `--no-gui` on Windows, ensured `RPCS3_CONFIG_DIR` ends with `\`, passed relative filenames inside `in_dir`, added `WinError 740` elevation guidance, and detected portable `rpcs3.exe` beside `dev_hdd0`.
- **Fixed Windows portable toolchain bootstrap & launcher reliability:** invoked `%SystemRoot%\System32\{curl,tar}.exe` directly (avoiding Git for Windows GNU `tar` path collisions), added Defender rename retry, replaced broken legacy folder picker with `IFileOpenDialog`, added `MessageBoxW` error popups (showing `overedv.log` tail on startup crash), and verified `portable.txt` paths before auto-launching.
- **Fixed Windows input, cursor, and restart behavior:** marshaled mouse capture/cursor visibility changes onto the window thread, refreshed `ClipCursor` on window resize/move, hid the cursor cleanly via `WM_SETCURSOR`, added DualShock 4 / DualSense HID auto-detection for PlayStation glyphs on Windows, and preserved CLI arguments & `overedv.log` across restarts.

### Runtime Safety, Licensing & Public Readiness
- **Hardened host/overlay edge cases:** null-checked split game-module tables, skipped FP16 draw cleanly if FP16 PSO creation fails, fixed HDR 80-nit gamma bypass in the D3D12 overlay, and prevented pre-boot hangs when GPU initialization fails.
- **Expanded LGPL-2.1 & third-party license compliance:** published exact verified corresponding source archives (`ffmpeg-8.1.3.tar.xz`, `vkd3d-2.1.tar.xz`, `SDL2-2.32.8.tar.gz`) on the [`third-party-sources`](https://github.com/shameless-vibecoder/OveredV/releases/tag/third-party-sources) release, bundled all `ps3recomp` / `at3_standalone` / `Mbed TLS` / `Monocypher` / `SMAA` / `volk` / `SDL2` / `glslang` / `SPIRV-Tools` license texts in both releases, and included the full Fira Sans SIL OFL 1.1 notice in `THIRD_PARTY_NOTICES.md`.
- **Public repo polish:** added `.github/ISSUE_TEMPLATE/bug_report.yml`, expanded `README.md` troubleshooting & log paths, updated stale docs, scrubbed internal notes, and expanded `.gitignore` clean-room patterns.

---

## [v0.1.7-alpha] - 2026-12-05

### Controller & Menu Navigation
- **Redesigned 2D spatial D-pad / Left-Stick navigation** across the Pre-Boot Launcher and In-Game Overlay:
  - All 5 top-left sidebar section tabs (**Save Profiles**, **Online (Exp.)**, **Display & Audio**, **Controls (KB+M)**, **Aim & Reticle**) are now directly focusable and highlighted with the focus frame and directional caret, along with **LAUNCH GAME** and **QUIT** on the left rail.
  - Highlighting a sidebar tab previews that section live; pressing **Right** or **A** enters the section's controls, and pressing **Left** or **B** returns cleanly to the active tab without accidental tab switches.
  - Fixed 2-column grids (**Controls (KB+M)** 2×2 settings and **In-Game Overlay Page 0** left/right columns) and made both In-Game Overlay top page tabs D-pad navigable.
  - **`A` (Cross)** selects/toggles or cycles `< Value >` settings forward; **`X` (Square)** steps `< Value >` settings backward.
  - Pre-boot opens with controller focus visible immediately when a gamepad is connected (such as on Steam Deck), while keeping mouse/trackpad hover seamless on desktop.

### Documentation & Release Pipeline
- Added a prominent **Platform Testing Disclaimer** to the top of `README.md` noting primary testing on CachyOS and SteamOS (Steam Deck) with minimal Windows testing.
- Automated per-version **patch notes** on GitHub Releases from `CHANGELOG.md` (with commit-history fallback).

---

## [v0.1.6-alpha] - 2026-12-05

### Steam Deck & Linux Performance
- **Fixed broken shader cache inside the AppImage** (`PS3_SHADER_CACHE` was unset, causing silent `EROFS` writes inside the read-only AppImage squashfs mount and 9+ second shader/PSO stalls on every launch). Shaders now persist in `~/.local/share/OveredV/shader_cache` (and `<data_dir>/shader_cache` on Windows), cutting warm transition stutter from `9.01s` down to `0.03s`.
- **Cut Linux/Steam Deck 3D `render_frame` CPU overhead in half** by capping oversized RSX-local VRAM CPU readbacks (`RSX_WRITE_COLOR_MAX_LOCAL_PX=65536`) while preserving host-DMA paint/decal baking and exposure targets.
- **Silenced hot `cellSpurs` stdout spam** (~244 lines/sec) unless `PS3_VERBOSE=1` is enabled.

### Controller Menu Support
- Added initial controller navigation (`SDL_GameController` on Linux/Steam Deck including pre-boot, XInput + Sony HID on Windows) across the Pre-Boot Menu, In-Game Overlay, modals, and In-Game OSK, with a pad-release guard so closing menus never bleeds button presses into gameplay.

---

## [v0.1.5-alpha] - 2026-12-05

### Audio Fixes
- **Fixed missing mission music and SFX** (where only vocals played in missions) by resolving FMOD DSP/bank playback issues on Linux/Steam Deck and desktop.
- **Fixed choppy combat audio** by tuning audio buffering and runtime scheduling so mission audio stays clean under load.

---

## [v0.1.4-alpha] - 2026-12-05

### Steam Deck & New-Profile Fixes
- **Fixed empty Select Emblem screen** when creating a new save profile on Steam Deck by ensuring required `USRDIR` emblem/param assets are preserved during game extraction/setup.
- **Fixed Steam Deck mouse detection** and cursor/input handling in Desktop and Game Mode.

### Windows Setup Fixes
- Fixed Windows `>2 GB` file/build handling and toolchain compilation issues in the Setup Wizard and split game module build.

---

## [v0.1.3-alpha] - 2026-12-05

### Firmware Compatibility
- **Dynamic PS3 firmware PRX support:** Setup Wizard and recompiler now accept official PS3 firmware **`4.8x`–`4.92+`** (`libsre.sprx` / `libspurs_jq.sprx`) dynamically instead of requiring one hardcoded firmware hash.

---

## [v0.1.2-alpha] - 2026-12-05

### Controls & Steam Deck Usability
- **Changed In-Game Overlay toggle** to **`ESC`** (keyboard) and **`L3 + R3`** (click both sticks on controller / Steam Deck), keeping `F1` as fallback.
- **Hardened Steam Deck Setup Wizard builds** with clearer diagnostics and readable error logs on the Deck's 1280×800 screen.

---

## [v0.1.1-alpha] - 2026-12-05

### Setup Wizard & Steam Deck / EmuDeck Polish
- Added direct **decrypted `.iso` / `.dec.iso` extraction** in the Setup Wizard (no manual extraction required).
- Added automatic **Sony Update `01.03` PKG download & installation** (with local `.pkg` / `EBOOT.BIN` support).
- Added automatic **RPCS3 / EmuDeck path and save detection** on Steam Deck and Linux.

---

## [v0.1.0-alpha] - 2026-12-04

### Initial Alpha Release
- First standalone clean-room releases for **Linux (`OveredV-x86_64.AppImage`)** and **Windows (`OveredV-win64.zip`)** with bundled graphical Setup Wizard, zero-install portable toolchain bootstrap, and LGPL MPEG-2 FMV playback.
- Playable Campaign, Order Missions, Bosses, Workshop, Assembly, Paint, Emblem Editor, Shop, Overed Weapons, and FMVs for *Armored Core V* (`BLUS30516` US v01.03).
- Native 30 FPS gameplay (60 FPS menus/garage) + optional offline-only 60 FPS SP Test mode, live `720p`–`4K` internal scaling, `FXAA`/`SMAA`, `FSR 1.0`/`CAS`/`Sharp` upscaling, `16x` anisotropic filtering, full Keyboard + Mouse support (Chase Reticle & Direct Stick), live-switching controller glyphs, isolated Save Profiles, and experimental `psnr` online play.
