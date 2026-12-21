# OveredV Unified Multi-Title Hub Architecture

**OveredV** hosts both **Armored Core V** (`BLUS30516 v01.03` — **`BETA`**) and **Armored Core: Verdict Day** (`BLUS31194 v01.02` — **`ALPHA`**, Online Free Battle, Co-op, RPCS3 Crossplay & Singleplayer) inside **one clean-room repository** and **one unified host binary**, sharing a single `ps3recomp` patch series (`patches/0001..0136`), D3D12/vkd3d renderer, Overed Hub UI, inline 4-box Setup, Maintenance/Updater, Input/KB+M/Gyro/OSK, and Save Manager.

## Architecture (`v0.8.1-beta` — Phases M0–M3 & Pre-M4 Hardening Shipped)

- **One Host Binary + Per-Title Dynamic Game Modules (`PS3_GAME_SPLIT`):**
  - `OveredV` (`OveredV-x86_64.AppImage` / `OveredV-win64.zip`) ships **zero copyrighted assets, firmware, or lifted game code**.
  - Users locally compile whichever game(s) they own from their own legally dumped PS3 discs:
    - **Armored Core V (`BETA`):** `<data_dir>/overedv_game.so|.dll`, `<data_dir>/gamedata/`, `<data_dir>/work/` (100% backwards-compatible with all `v0.6.x` installs).
    - **Armored Core: Verdict Day (`ALPHA`):** `<data_dir>/acvd/overedvd_game.so|.dll`, `<data_dir>/acvd/gamedata/`, `<data_dir>/acvd/work/` (isolated saves/cache, sharing `<data_dir>/tools/` portable LLVM/Python/firmware).
- **`port/overed_title.h` (`TitleDescriptor` & `TitleHooks` Dispatch):**
  - Parameterizes per-title metadata (`title_id`, `update_version`, `maturity_badge`, `np_comm_id`, `np_service_id`, `module_stem`, `data_subdir`, `save_game_dir`, `default_server_host`, `gprog_min_bytes`) and host-side function/hook dispatch (`ps3_game_title_loaded`, `ps3_title_options_init`, `ps3_title_prework`) via `PS3_TITLE`.
  - Prevents any `BLUS30516` hook or virtual address from ever activating inside a `BLUS31194` session.
- **Runtime Parameterization & Hardening (`patches/0127..0136`):**
  - Shared `ps3recomp` patches include SDK 4.50 HTTP/MsgDialog/Net NIDs, multi-TOC PPU lifter stub splitting, runtime `PS3_NP_COMM_ID` / `PS3_NP_SERVICE_ID` / `PS3_NP_PRESENCE_*` knobs + `NPWR04749_00` service-ID derivation & `vd.overed.link` TLS verification, `CAST_MULTICAST_TEAM` room scoping, disc `cellGameBootCheck` spec compliance, GPU-direct dynamic cubemap OffRT synchronization (`MAX_OFF_RTS 256`), and NV3089 HDR isolation / cubemap TPG span fixes.
- **Domain & Server Routing:**
  - `overed.link` (main hub website & unified downloads), `v.overed.link` (ACV server endpoints + shared RPCN/OVRL relay), `vd.overed.link` (ACVD server endpoints — Free Battle, Co-op, Hardcore Leaderboards & RPCS3 Crossplay live via multi-title `OveredLink` M3; Verdict War World Mode `:50011/:50012` coming in Phase M4).
