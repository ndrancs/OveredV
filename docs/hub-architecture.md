# Overed Multi-Title Hub Architecture

Overed's launcher and runtime are designed so **Armored Core V (`OveredV`)** stays 100% clean-room and public while future sibling titles (such as **Armored Core: Verdict Day**) can plug into the same **Overed Hub** without duplicating launcher UI or leaking unpublished title code.

## Current State (`v0.5.0-beta`)

Today, `OveredV` compiles a single host binary (`OveredV` / `OveredV.exe`) paired with its split lifted game module (`overedv_game.so/.dll`), with deferred `ps3_game_load()` allowing the **Overed Hub** and inline 4-box Setup to run before any game module is built, organized into two source groups inside `port/CMakeLists.txt`:

- **Layer 1 — Shared UI, Config & Platform Sources (`OVERED_CORE_SOURCES`):**
  - Rendering & UI: `acv_overlay_d3d12.{h,c}`, `acv_ac_preview_d3d12.{h,c}`, `acv_menu.cpp`, `acv_menu_nav.h`, `acv_menu_tooltips.h`, `acv_font.h`, `acv_emblem_tex.{h,cpp}`
  - Configuration & Saves: `acv_config.{h,cpp}`, `acv_save_backup.{h,cpp}`, `acv_save_pvp.{h,cpp}`, `acv_share_codes.{h,cpp}`
  - Input & Platform: `acv_input.{h,cpp}`, `acv_ui_mouse.{h,cpp}`, `acv_glyphs.{h,cpp}`, `acv_osk.h`, `acv_diagnostics.{h,cpp}`, `acv_discord.{h,cpp}`, `acv_updater.{h,cpp}`
  - OveredLink Networking: `acv_tactical_map.{h,cpp}`, `acv_social.{h,cpp}`
- **Layer 2 — Title-Specific ACV Adapter (`OVERED_ACV_SOURCES`):**
  - `acv_ac_loadout.{h,cpp}`, `acv_flver_loader.{h,cpp}`, `acv_camera.{h,cpp}`, `acv_fps.{h,cpp}`, `acv_devtools.{h,cpp}`, `acv_decal_fix.{h,cpp}`, `acv_mo_sync.{h,cpp}`, `acv_visual_clarity.{h,cpp}`, `acv_welcome.{h,cpp}`, `acv_world.{h,cpp}`, `acv_jq_native.c`, `acv_spu_hooks.c`, `acv_edge_hooks.c`, `stubs.cpp`.

> **Honest extraction status:** Several Layer 1 files (`acv_config.cpp`, `acv_menu.cpp`, `acv_save_backup.cpp`, `acv_share_codes.cpp`) still reference ACV title constants (`BLUS30516`, `GPROG.DAT`, default server endpoints) directly; decoupling those behind a small `OveredTitleDescriptor` interface is tracked for Wave 5.

## Target Multi-Title Architecture (Hybrid A+B)

As sibling Overed titles mature, the Hub and title runtimes will evolve into a clean two-tier split:

1. **Shared Public Library (`overed-core`):** Pure C/C++ library (submodule or vendored package) holding the D3D12/vkd3d overlay renderer, 3D AC previewer, menu framework, controller/KB+M/OSK input, save-backup ZIP utilities, updater, and OveredLink social/map clients — zero title-specific virtual addresses or save offsets.
2. **Thin **Overed Hub** Host Process:** Boots with **zero game files installed**, handles inline per-title first-run setup (disc/update/RPCS3/firmware verification and local compilation), reads signed per-title `manifest.json` descriptors, renders each installed title's card & save manager, and spawns the selected title's standalone runtime executable (`OveredV-runtime`, etc.) with a structured launch contract.
3. **Standalone Per-Title Runtimes:** Each game repository owns its own `ps3recomp` patches, lifted game module, memory hooks, and save format (`OveredTitleDescriptor`) independently, can still launch standalone (`--skip-hub`), and shares UI/overlay code via `overed-core` without coupling release cycles.

## Clean-Room Title Boundary

Public `OveredV` compiles **zero** code, virtual addresses, artwork, or discovery hooks for unpublished future titles; the second Hub card remains an inactive placeholder until a sibling title is publicly released.
