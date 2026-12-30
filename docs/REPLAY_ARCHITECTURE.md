# Simulation Determinism Audit & Sortie Telemetry / Replay Architecture (`#59`)

## 1. Executive Decision

**Decision:** Full PvP match and singleplayer sortie review in OveredV (`Armored Core V` `BLUS30516 v01.03` and `Armored Core: Verdict Day` `BLUS31194 v01.02`) **requires periodic keyframe + bitmask-delta Entity-Transform & Combat-Event Telemetry Snapshots (`OVRP` v1 / `.ovrep`)** rather than pure `fixed-dt seed + controller input stream` replay.

Pure input-stream replay is **not viable** for two independent, architectural reasons verified directly in the guest binaries and host runtime:

1. **P2P Authority Split (Online Free Battle, Verdict War & Conquest Sorties):**
   - ACV and ACVD do not run deterministic lockstep netcode. In `NetVsScene` (`ACV 0x00FA5B10`, paced at 30 Hz via `g_net_rate_pacer` in `port/acv_fps.cpp`), each peer simulates its own AC locally and exchanges periodic ~30 Hz entity state/action UDP datagrams over direct P2P (`SIGN` v3) or `OveredLink` relay (`OVRL` v1).
   - Remote players' raw pad/stick inputs never exist on the wire. Replaying local inputs alone leaves all remote ACs and remote UNACs unsimulated.
2. **Offline Multi-Threaded & Variable-Rate Simulation Nondeterminism:**
   - Even in offline singleplayer, Dantelion Gen-5 dispatches asynchronous Havok raycasts (`WorldRayCastPairManager::FlipAndDispatchBatch`, `ACV 0x00D17F64` / `ACVD 0x00D1D37C`) to worker threads (`tid=12 RAYCAST`) and SPURS tasksets whose completion callbacks (`OnRayCastFinished`, `ACV 0x00D1A8A8` / `ACVD 0x00D1FF80`) resolve on tick `N` or `N+1` depending on host OS thread scheduling.
   - Variable framerate compensation (`30` / `60` / `90` / `120` Hz in `port/acv_fps.cpp` and `port/titles/acvd/acvd_fps.cpp`) integrates floating-point Euler drag (`fps_equivalent_euler_drag_60`), blade capsule substeps (`fps_blade_substep_bump`), and sub-tick integer countdown suppression (`FpsDamageDelayTracker`) using measured `live_dt`, causing divergence under sub-millisecond host timer jitter or across framerate tiers.

---

## 2. Five Audited Nondeterminism Vectors

| # | Subsystem | Guest / Host Location | Determinism Finding |
|---|---|---|---|
| 1 | **Live `dt` Estimation & Framerate Tiers** | `port/acv_fps.cpp` (`g_dt_estimator`, `fps_equivalent_euler_drag_60`, `FpsDamageDelayTracker`), `port/titles/acvd/acvd_fps.cpp` | `handle_flip` samples host `steady_clock` (`now_us()`) and scales vertical drag, camera lerp/decay, and integer frame countdowns (`DamageObj+0x29A`, behavior timers) by `live_dt`. `±0.25 ms` VBlank jitter or differing `30/60/90/120 Hz` tiers alter floating-point trajectories and sub-tick boundaries. |
| 2 | **Async Havok Raycast Batch Completion** | `WorldRayCastPairManager` (`ACV 0x00D17F64` / `0x00D1A8A8`; `ACVD 0x00D1D37C` / `0x00D1FF80`), `port/acv_entity_safety.h` | Terrain contact, projectile line-of-sight, and FCS obstruction raycasts execute asynchronously on `tid=12 (RAYCAST)`. A 1-tick worker completion slip changes the exact tick when landing clamps, friction, or projectile hits take effect. |
| 3 | **P2P State-Packet Netcode (`NetVsScene`)** | `NetVsScene::Update` (`ACV 0x00FA5B10`), `ps3recomp/libs/network/ps3_net.c` | Peers replicate quantized entity transforms and discrete weapon/damage events at ~30 Hz with UDP jitter and dead-reckoning interpolation; remote inputs are never transmitted. |
| 4 | **x86-64 Host FP Contraction & SIMD** | `port/CMakeLists.txt` (`ACV_ENABLE_FMA`), `port/acv_spu_hooks.c`, `port/titles/acvd/acvd_spu_hooks.c` | Differences between Cell PPU/SPU float rounding and host x86-64 SSE4.1/FMA3 across Intel/AMD Zen generations accumulate 1-ULP differences in Havok rigid-body and missile-homing math. |
| 5 | **Guest Timebase (`mftb`) & Thread Heap Layout** | `ppu_context` timebase reads, async FMOD `MO_Mgr` (`0x02157EA0` / `0x02235D64`) | Unseeded timebase reads and multi-threaded allocation ordering shift particle/spread PRNG consumption across runs. |

---

## 3. Quantitative Determinism Spike Results (`test_acv_sortie_telemetry`)

Simulated over a deterministic 10.0-second (`600`-tick at 60 Hz) boost-glide, dive, terrain-landing, and melee-cooldown maneuver (`acv::run_simulation_determinism_audit` in `port/acv_sortie_telemetry.cpp`):

- **Ideal synthetic fixed-dt (`60.000 Hz`, synchronous callbacks):** `0.000000 m` drift (baseline sanity check).
- **Realistic `±0.25 ms` host frame-time jitter + 1-frame hitch (`60 Hz`):** `0.0540 m` trajectory drift within 10s.
- **Cross-tier (`60 Hz` Balanced vs `90 Hz` Online Max / `120 Hz` Offline):** `6.0648 m` (`90 Hz`) and `6.2667 m` (`120 Hz`) drift within 10s across boost-dive contact boundaries.
- **Single 1-tick async Havok raycast callback slip (`tid=12`, locked `60.000 Hz` `dt`):** `0.0282 m` immediate trajectory divergence from a single landing contact slip despite identical seed, `dt`, and inputs (compounding nonlinearly across subsequent collisions and lock-on checks).
- **P2P 2-AC session under input-only capture:** `38.73 m` remote AC error within 10s (remote peer unsimulated).
- **`OVRP` v1 Keyframe + Bitmask-Delta Snapshot Stream:** **`0.000000 m` (`0` ULP IEEE-754 lossless reconstruction)** across all ticks and `O(K)` random-access timeline seeks.

---

## 4. `OVRP` v1 (`.ovrep`) Sortie Telemetry Specification

Implemented in `port/acv_sortie_telemetry.h` and `port/acv_sortie_telemetry.cpp`:

- **Preamble (8 bytes):** ASCII `"OVRP"`, `version = 1`, 3 zero reserved bytes.
- **Framed Chunks (`12`-byte header + payload + `4`-byte IEEE CRC-32):**
  - `0x01` (`SessionHeader`): Title (`ACV` / `ACVD`), SKU (`BLUS30516 01.03` / `BLUS31194 01.02`), session mode (`Offline`, `FreeBattleP2P`, `WorldModeP2P`, `CustomLanP2P`), VBlank tier (`mHz`), keyframe interval (`K = 60` default), Unix start timestamp, pilot tag, and initial scene tag.
  - `0x02` (`Keyframe`): Full self-contained tick state (`flip_gen`, `mono_us`, `dt_sec`, `scene_vtable`, 16-bit pad mask + 4 stick axes, camera `pos/fov/aspect`, up to 16 `SortieEntityTransform` slots [`id`, `kind`, `team`, `flags`, `pos[3]`, `vel[3]`, `yaw`, `pitch`, `ap`, `en`], and up to 8 `SortieCombatEvent` records). Emitted at tick `0`, every `K` ticks, and whenever the active entity roster changes.
  - `0x03` (`Delta`): Lossless bitmask-delta against tick `N-1` (omits unchanged scene, pad, sticks, camera, and per-entity stationary fields while storing exact IEEE-754 `f32` bits for changed fields).
- **Measured Bandwidth:** A 600-tick (`10s`) 4-entity ACVD 2v2 sortie encodes to **`122,889` bytes (`204.81` bytes/tick)** — **~`3.52 MiB` for a full 5-minute 60 Hz PvP match** with exact IEEE-754 `f32` precision, `O(K)` random-access seeking (`seek_sortie_telemetry_tick`), and JSONL export (`export_sortie_telemetry_jsonl`).
- **Opt-In Runtime Capture & Online Safety:**
  - Set `ACV_SORTIE_TELEMETRY_PATH=/path/to/sortie.ovrep` to arm streaming capture (`SortieTelemetryRecorder`, capped at `64 MiB` by default, flushing cleanly on chunk boundaries).
  - Strictly **read-only passive observation**: never writes to guest memory, never unlocks debug flags, and records only locally replicated state visible to the client.

---

## 5. Phase 2 Full 3D Theater Playback Roadmap

1. **Multi-Entity Replication Tap:** Extend the live flip tap from `AcMoveCtrl` + `CamDesc` to walk the active `NetVsScene` / `MissionScene` AC & UNAC entity list (`up to 16` units) and weapon-fire event ring.
2. **2D Tactical Minimap & Telemetry Review Tool:** Render `.ovrep` / JSONL streams as a scrubbable 2D top-down sortie replay + AP/EN/speed/closing-velocity timeline in Overed Hub or `overed.link`.
3. **In-Engine 3D Ghost / Theater Playback (Offline Only):** Load the target map in an offline-locked `MapViewer` / `AcTestScene` harness with Havok velocity integration paused, driving spawned AC models and free/orbit/player-POV `CamDesc` directly from `seek_sortie_telemetry_tick` + cubic Hermite (`pos`, `vel`) interpolation at any playback framerate (`60`–`120+` FPS).
