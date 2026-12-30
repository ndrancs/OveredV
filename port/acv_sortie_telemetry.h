#pragma once
/*
 * OveredV Sortie Telemetry Exporter & Simulation Determinism Spike (#59)
 *
 * Clean-room compact binary keyframe + bitmask-delta telemetry container
 * ("OVRP" v1 / .ovrep) and JSONL exporter for Armored Core V (BLUS30516 v01.03)
 * and Armored Core: Verdict Day (BLUS31194 v01.02) offline and P2P sessions.
 *
 * Passive read-only capture only: never mutates guest simulation state or
 * exposes non-replicated remote peer state in online sessions.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace acv {

inline constexpr uint8_t  kSortieTelemetryVersion     = 1u;
inline constexpr uint32_t kDefaultKeyframeInterval    = 60u;
inline constexpr size_t   kMaxSortieEntities          = 16u;
inline constexpr size_t   kMaxSortieEventsPerTick     = 8u;
inline constexpr uint64_t kDefaultMaxTelemetryFileBytes = 64ull * 1024ull * 1024ull;

enum class SortieTitleId : uint8_t {
    Acv  = 0,
    Acvd = 1,
};

enum class SortieSessionMode : uint8_t {
    Offline       = 0,
    FreeBattleP2P = 1,
    WorldModeP2P  = 2,
    CustomLanP2P  = 3,
};

enum class SortieEntityKind : uint8_t {
    LocalAc      = 0,
    RemotePeerAc = 1,
    Unac         = 2,
    AiOrBoss     = 3,
};

enum class SortieEventKind : uint8_t {
    None            = 0,
    KickBoost       = 1,
    BodyCollision   = 2,
    WeaponFire      = 3,
    DamageRegistered = 4,
    EntityDestroyed = 5,
    SceneTransition = 6,
};

struct SortieSessionMeta {
    SortieTitleId     title             = SortieTitleId::Acv;
    SortieSessionMode mode              = SortieSessionMode::Offline;
    uint32_t          target_vblank_mhz = 60000u;
    uint32_t          keyframe_interval = kDefaultKeyframeInterval;
    uint64_t          start_unix_sec    = 0ull;
    std::string       sku_serial        = "BLUS30516";
    std::string       sku_version       = "01.03";
    std::string       pilot_tag;
    std::string       scene_tag;
};

struct SortieEntityTransform {
    uint32_t         entity_id   = 0u;
    SortieEntityKind kind        = SortieEntityKind::LocalAc;
    uint8_t          team_id     = 0u;
    uint16_t         state_flags = 0u;
    float            pos[3]      = { 0.0f, 0.0f, 0.0f };
    float            vel[3]      = { 0.0f, 0.0f, 0.0f };
    float            yaw_rad     = 0.0f;
    float            pitch_rad   = 0.0f;
    int32_t          ap          = 0;
    float            en          = 0.0f;

    bool operator==(const SortieEntityTransform& o) const;
};

struct SortieCombatEvent {
    SortieEventKind kind      = SortieEventKind::None;
    uint32_t        actor_id  = 0u;
    uint32_t        target_id = 0u;
    uint32_t        param_u32 = 0u;
    float           value_f32 = 0.0f;

    bool operator==(const SortieCombatEvent& o) const;
};

struct SortieTelemetryTick {
    uint32_t tick_index    = 0u;
    uint64_t flip_gen      = 0ull;
    uint64_t mono_us       = 0ull;
    float    dt_sec        = 1.0f / 60.0f;
    uint32_t scene_vtable  = 0u;

    /* Local input snapshot (PS3 16-bit digital pad mask + 4 signed stick axes). */
    uint16_t pad_buttons   = 0u;
    int8_t   stick_lx      = 0;
    int8_t   stick_ly      = 0;
    int8_t   stick_rx      = 0;
    int8_t   stick_ry      = 0;

    /* Camera pose snapshot. */
    bool     has_camera    = false;
    float    cam_pos[3]    = { 0.0f, 0.0f, 0.0f };
    float    cam_fov_deg   = 60.0f;
    float    cam_aspect    = 16.0f / 9.0f;

    std::vector<SortieEntityTransform> entities;
    std::vector<SortieCombatEvent>     events;

    bool operator==(const SortieTelemetryTick& o) const;
};

/* Quantitative simulation determinism audit summary (#59 Criterion 1). */
struct DeterminismAuditReport {
    uint32_t simulated_ticks                     = 0u;
    /* Identical seed + fixed 60 Hz dt + synchronous callbacks -> 0.0f drift. */
    float    ideal_fixed_dt_drift_m              = 0.0f;
    /* Realistic +-0.25 ms OS frame-time jitter through live dt estimator & drag compensation. */
    float    wallclock_dt_jitter_drift_m         = 0.0f;
    int32_t  wallclock_countdown_tick_skew       = 0;
    /* Cross-framerate tier drift (60 Hz Balanced vs 90 Hz Online Max vs 120 Hz Offline). */
    float    tier_60_vs_90hz_drift_m             = 0.0f;
    float    tier_60_vs_120hz_drift_m            = 0.0f;
    /* Single 1-tick async Havok raycast callback slip (tid=12 RAYCAST N vs N+1) under locked dt. */
    float    async_raycast_1tick_slip_drift_m    = 0.0f;
    /* P2P remote entity authority gap when replaying local input stream without state snapshots. */
    float    p2p_input_only_remote_pos_error_m   = 0.0f;
    /* OVRP v1 entity-transform snapshot reconstruction error (must be 0.0f). */
    float    snapshot_telemetry_max_error_m      = 0.0f;
    bool     requires_entity_transform_snapshots = false;
};

/* Encode/decode complete OVRP v1 binary streams with keyframe + bitmask-delta chunks & CRC-32. */
bool encode_sortie_telemetry_stream(const SortieSessionMeta& meta,
                                    std::span<const SortieTelemetryTick> ticks,
                                    std::vector<uint8_t>* out_bytes,
                                    std::string* err = nullptr);

bool decode_sortie_telemetry_stream(std::span<const uint8_t> bytes,
                                    SortieSessionMeta* out_meta,
                                    std::vector<SortieTelemetryTick>* out_ticks,
                                    std::vector<uint32_t>* out_keyframe_ticks = nullptr,
                                    std::string* err = nullptr);

/* O(keyframe_interval) random-access seek to an arbitrary tick index without full-stream decode. */
bool seek_sortie_telemetry_tick(std::span<const uint8_t> bytes,
                                uint32_t target_tick_index,
                                SortieTelemetryTick* out_tick,
                                std::string* err = nullptr);

/* Export human/tool-readable JSONL (1 "session" header line + N "tick" lines). */
std::string export_sortie_telemetry_jsonl(const SortieSessionMeta& meta,
                                          std::span<const SortieTelemetryTick> ticks);

/* Streaming binary .ovrep file recorder (bounded by max_file_bytes). */
class SortieTelemetryRecorder {
public:
    SortieTelemetryRecorder() = default;
    ~SortieTelemetryRecorder();

    SortieTelemetryRecorder(const SortieTelemetryRecorder&) = delete;
    SortieTelemetryRecorder& operator=(const SortieTelemetryRecorder&) = delete;

    bool open(const std::filesystem::path& path,
              const SortieSessionMeta& meta,
              uint64_t max_file_bytes = kDefaultMaxTelemetryFileBytes,
              std::string* err = nullptr);

    bool append_tick(const SortieTelemetryTick& tick, std::string* err = nullptr);

    void close();

    bool     is_open() const { return fp_ != nullptr; }
    uint32_t ticks_written() const { return ticks_written_; }
    uint64_t bytes_written() const { return bytes_written_; }
    bool     size_capped() const { return size_capped_; }

private:
    std::FILE*          fp_             = nullptr;
    SortieSessionMeta   meta_{};
    SortieTelemetryTick prev_tick_{};
    bool                has_prev_       = false;
    bool                size_capped_    = false;
    uint32_t            ticks_written_  = 0u;
    uint64_t            bytes_written_  = 0ull;
    uint64_t            max_file_bytes_ = kDefaultMaxTelemetryFileBytes;
};

/* Run the self-contained quantitative simulation determinism audit (#59). */
DeterminismAuditReport run_simulation_determinism_audit(uint32_t num_ticks = 600u);

/* Optional live runtime flip hook armed via ACV_SORTIE_TELEMETRY_PATH=<file.ovrep>. */
void sortie_telemetry_init_from_env(SortieTitleId title, bool online_locked, uint32_t target_vblank_mhz);
bool sortie_telemetry_env_active();
void sortie_telemetry_record_live_flip(uint64_t flip_gen,
                                       uint64_t mono_us,
                                       float dt_sec,
                                       uint32_t scene_vtable,
                                       bool has_local_ac,
                                       uint32_t local_ac_id,
                                       const float local_pos[3],
                                       const float local_vel[3],
                                       bool has_camera,
                                       const float cam_pos[3],
                                       float cam_fov_deg,
                                       float cam_aspect,
                                       float last_col_vclose_kmh,
                                       uint32_t kick_count);
void sortie_telemetry_shutdown();

} // namespace acv
