# OveredV Unified Multi-Title Hub Architecture

**OveredV** hosts both **Armored Core V** (`BLUS30516 v01.03` — **`BETA`**) and **Armored Core: Verdict Day** (`BLUS31194 v01.02` — **`ALPHA`**, Verdict War World Mode, Online Free Battle, Co-op, RPCS3 Crossplay & Singleplayer) inside **one clean-room repository** and **one unified host binary**, sharing a single `ps3recomp` patch series (`patches/0001..0177`, pinned at `9ff4bd23` with `PS3_GAME_ABI=4` for zero user-module breakage during `1.0` stabilization; `rsxcore`/native Vulkan deferred to `#67`–`#69`), D3D12/vkd3d renderer, Overed Hub UI, EN/`zh-CN` dynamic Unicode/CJK UI localization, inline 4-box Setup, PSO/Shader Precompilation, dynamic 8 GB/UMA VRAM budgeting, In-Hub Health Inspector & Maintenance/Updater, Community Server Bookmarks & Live Status Browser, Input/KB+M/Gyro/OSK, and Save Manager.

## Architecture (`v0.9.15-beta` — Phases M0–M4 & High-Framerate/RSX Hardening Shipped)

- **One Host Binary + Per-Title Dynamic Game Modules (`PS3_GAME_SPLIT`):**
  - `OveredV` (`OveredV-x86_64.AppImage` / `OveredV-win64.zip`) ships **zero copyrighted assets, firmware, or lifted game code**.
  - Users locally compile whichever game(s) they own from their own legally dumped PS3 discs:
    - **Armored Core V (`BETA`):** `<data_dir>/overedv_game.so|.dll`, `<data_dir>/gamedata/`, `<data_dir>/work/` (`abi=4`, `spu_schema=6`).
    - **Armored Core: Verdict Day (`ALPHA`):** `<data_dir>/acvd/overedvd_game.so|.dll`, `<data_dir>/acvd/gamedata/`, `<data_dir>/acvd/work/` (isolated saves & `shader_cache/`, sharing `<data_dir>/tools/` portable LLVM/Python/firmware).
- **`port/overed_title.h` (`TitleDescriptor` & `TitleHooks` Dispatch):**
  - Parameterizes per-title metadata (`title_id`, `update_version`, `maturity_badge`, `np_comm_id`, `np_service_id`, `module_stem`, `data_subdir`, `save_game_dir`, `default_server_host`, `gprog_min_bytes`) and host-side function/hook dispatch (`ps3_game_title_loaded`, `ps3_title_options_init`, `ps3_title_prework`) via `PS3_TITLE`.
  - Prevents any `BLUS30516` hook or virtual address from ever activating inside a `BLUS31194` session.
- **Runtime Parameterization & Hardening (`patches/0127..0177`):**
  - Shared `ps3recomp` patches include SDK 4.50 HTTP/MsgDialog/Net/JpgEnc NIDs, multi-TOC `setjmp` & PPU lifter stub splitting, AltiVec big-endian `vsubsws`/saturating/pack integer vector fixes (`0171`), runtime `PS3_NP_COMM_ID` / `PS3_NP_SERVICE_ID` / `PS3_NP_PRESENCE_*` knobs + `NPWR04749_00` service-ID derivation & `vd.overed.link` TLS verification, `CAST_MULTICAST_TEAM` room scoping, per-title PSO/shader cache reload & background precompile, point-sprite geometry-shader pipeline, 256-slot intra-frame `OffRT`/`ZetaRT` & `RSX_DEPTH_AS_COLOR` disambiguation, 3-buffer VSync swapchain (`RSX_SWAP_IMAGES=3`), Linux untimed event-queue waiter parity, `lwmutex` acquire/release barriers, `cellAtrac` read-ahead padding & RIFF bounds, `[BLUS...]`/`[PS3]` path glob escaping, 240 MB/32 MB static-heap VM windowing, and 90/120 Hz vblank/P2P pacing.
- **Domain & Server Routing:**
  - `overed.link` (main hub website & unified downloads), `v.overed.link` (ACV World Mode `:50017` + shared RPCN `:31313` / OVRL `:36100` relay), `vd.overed.link` (ACVD Verdict War World Mode `:50011/:50012`, Free Battle, Co-op, Hardcore Leaderboards & RPCS3 Crossplay via multi-title `OveredLink`).
