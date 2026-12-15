# Overed Multi-Title Hub Architecture

Overed's launcher and runtime are structured as a clean 3-layer separation so **Armored Core V (`OveredV`)** stays 100% clean-room and public while future/sibling titles (such as **Armored Core: Verdict Day**) plug into the same Game Hub without duplicating launcher UI or leaking unpublished title code.

## Layer 1 — Shared Title-Agnostic Core (`OVERED_CORE_SOURCES`)
Owned once and shared across Overed titles (tracked in `port/CMakeLists.txt` under `OVERED_CORE_SOURCES`):
- **Rendering & UI:** `acv_overlay_d3d12.{h,c}`, `acv_menu.cpp`, `acv_menu_nav.h`, `acv_menu_tooltips.h`, `acv_font.h`, `acv_emblem_tex.{h,cpp}`
- **Configuration & Saves:** `acv_config.{h,cpp}`, `acv_save_backup.{h,cpp}`, `acv_save_pvp.{h,cpp}`, `acv_share_codes.{h,cpp}`
- **Input & Platform:** `acv_input.{h,cpp}`, `acv_ui_mouse.{h,cpp}`, `acv_glyphs.{h,cpp}`, `acv_osk.h`, `acv_diagnostics.{h,cpp}`, `acv_discord.{h,cpp}`, `acv_updater.{h,cpp}`
- **OveredLink & Multi-Title Hub:** `acv_tactical_map.{h,cpp}`, `acv_social.{h,cpp}`, `overed_hub_manifest.{h,cpp}`

## Layer 2 — Thin Title Adapter (`OVERED_ACV_SOURCES`)
Strictly title-specific hooks, memory layouts, SPU acceleration, and split game modules (`overedv_game.so/.dll`):
- `acv_camera.{h,cpp}`, `acv_fps.{h,cpp}`, `acv_decal_fix.{h,cpp}`, `acv_mo_sync.{h,cpp}`, `acv_visual_clarity.{h,cpp}`, `acv_welcome.{h,cpp}`, `acv_world.{h,cpp}`, `acv_jq_native.c`, `acv_spu_hooks.c`, `acv_edge_hooks.c`, `stubs.cpp`.

## Layer 3 — Zero-Leak Runtime Sibling Discovery (`overed_hub_manifest.{h,cpp}`)
Public `OveredV` compiles **zero** code, addresses, or assets for unpublished sibling titles. On startup, the Game Hub scans only local directories for validated `*.manifest.json` files:
1. `$OVERED_SIBLING_MANIFEST` / `$OVERED_HUB_TITLES_DIR`
2. `<exe_dir>/titles/` and `<exe_dir>/`
3. `<data_dir>/titles/` and `<data_dir>/`
4. Sibling install directory (`../OveredVD/overedvd.manifest.json`, etc.)

If no valid local manifest + executable exists, the Verdict Day card stays cleanly greyed out (`COMING SOON`). If present locally, the card activates and hands off cleanly via direct process spawn (no shell invocation).
