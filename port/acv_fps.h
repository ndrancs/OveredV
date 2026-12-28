#pragma once

#include <cstdint>

namespace acv {

/* Pure flip-mode remapping helper (unit-tested standalone):
 * When fps60_active is true, converts ACV's 30 FPS flip mode (2 VBlanks)
 * into 60 FPS (1 VBlank). All other modes (native 60 FPS = 1, 20 FPS = 3,
 * 15 FPS = 4, unlocked HSYNC = 5) are passed through untouched. */
int32_t fps_remap_flip_mode(int32_t requested_mode, bool fps60_active);

/* Pure live-override helper for Flip(): returns the desired VBlank interval
 * (1 or 2) when the controller's native mode is 2 (30 FPS), or 0 when the
 * controller should not be overridden (e.g. menus already running at native 60 FPS). */
uint32_t fps_effective_vblank_interval(int32_t native_mode, bool fps60_active);

/* Suppresses Dantelion2 FrameSkipFlip::Flip's half-rate frame-skip latch
 * (+0x2C frameskip_mode, +0x2D skipped_draw, return r3 == 2) when >30 FPS
 * gameplay compensation (native_mode == 2 && fps60_active) is active.
 * With interval rewritten 2 -> 1, FrameSkipFlip's hardcoded 59.94/interval
 * threshold trips below ~57 FPS and halves 3D rendering to ~25 FPS even though
 * variable-dt compensation already handles 30..120 FPS smoothly. */
bool     fps_should_suppress_frameskip(int32_t native_mode, bool fps60_active);
uint64_t fps_sanitize_skip_flip_return(uint64_t raw_r3, int32_t native_mode, bool fps60_active);

/* OW Giga Missile (59010 / DLC 59013 -> BulletHitSFX 61010 / 61013 -> f0001808.ffx)
 * proximity-fuse direct-AC-hit explosion fix (Issue #25).
 * Across all of ACV & ACVD bulletmissile.bin + bulletarise.bin, OW Giga Missile is the
 * ONLY proximity-fuse weapon whose ChildArise row (101010/101013 -> Explosion 70010/70013)
 * has SFX = 0, placing its entire 35m volumetric fireball/mushroom cloud in BulletHitSFX
 * (61010/61013 -> 1808). When ProximityFuseSensor::OnTrigger (ACVD 0x00BBC52C) fires on an
 * enemy AC (especially at 60-120 Hz HavokFixedStep where the 5.0m sphere triggers before
 * the 0.0f-radius line raycast), it passes the missile's own QuatPos (-mat_z = +norm(vel))
 * to DamageObj::OnHitRecord (0x00C92898), failing dot(-mat_z, vel) <= 0 and leaving Bit 0
 * (0x8000000000000000ULL, BulletHitSFX) clear when OnHitTerminate sets Bits 1 & 2
 * (0x6000000000000000ULL, ChildArise + Terminate). Restoring Bit 0 spawns f0001808.ffx in
 * world space at dmg->hit_qp (with default sid = 21) without affecting any other missile. */
inline constexpr uint64_t kDmgFlagBulletHitSfx = 0x8000000000000000ULL;
inline constexpr uint64_t kDmgFlagChildArise   = 0x4000000000000000ULL;
inline constexpr uint64_t kDmgFlagTerminate    = 0x2000000000000000ULL;
inline constexpr uint64_t kDmgFlagTop3Mask     = 0xE000000000000000ULL;

inline bool fps_should_restore_prox_hit_sfx(uint64_t dmg_flags, uint32_t bullet_hit_sfx_id)
{
    if ((dmg_flags & kDmgFlagTop3Mask) != (kDmgFlagChildArise | kDmgFlagTerminate)) {
        return false;
    }
    return bullet_hit_sfx_id == 61010u || bullet_hit_sfx_id == 61013u;
}

/* Per-instance flip controller tracker (unit-tested standalone) so switching between
 * multiple controller instances never loses an overridden instance's native 30 FPS cadence. */
struct FpsControllerTracker {
    static constexpr int kMaxControllers = 16;
    struct Entry {
        uint32_t obj_va       = 0u;
        int32_t  native_mode  = 0;
        bool     used         = false;
        bool     overridden   = false;
    };
    Entry entries[kMaxControllers]{};

    int32_t on_set_flip_mode(uint32_t obj_va, int32_t requested_mode, bool fps60_active);
    /* Returns desired VBlank interval (1 or 2) to write when native_mode == 2, or 0 for no change. */
    uint32_t on_flip(uint32_t obj_va, uint32_t current_interval, bool fps60_active,
                     int32_t* out_native_mode = nullptr);

private:
    Entry* find_or_alloc(uint32_t obj_va);
};

/* Rolling frame-time & FPS telemetry snapshot for the on-screen performance monitor. */
struct FpsTelemetry {
    static constexpr int kGraphSamples = 60;
    float frametime_ms      = 0.0f; /* rolling ~0.5s average frame time (ms) */
    float frametime_last_ms = 0.0f; /* most recent frame delta (ms) */
    float frametime_max_ms  = 0.0f; /* peak frame time in the visible graph window (ms) */
    float fps               = 0.0f; /* rolling ~0.5s average FPS */
    float fps_1pct_low      = 0.0f; /* 1% low FPS across recent 120-frame window */
    float history_ms[kGraphSamples]{}; /* oldest..newest frame times (ms) */
    int   history_count     = 0;    /* 0..kGraphSamples */
    bool  valid             = false;
};

/* Pure deterministic frame-time accumulator (unit-tested standalone). */
struct FpsTelemetryTracker {
    static constexpr int kWindowSamples = 120;
    float    samples_ms[kWindowSamples]{};
    int      head    = 0; /* next write index */
    int      count   = 0; /* 0..kWindowSamples */
    uint64_t last_us = 0;

    void         record(uint64_t now_us);
    FpsTelemetry snapshot() const;
    void         reset();
};

/* Exact 30 FPS equivalent explicit-Euler vertical air drag coefficient for
 * AcMoveCtrl::VerticalIntegrate (ACV 0x00A847C8 / ACVD 0x00A8B768).
 * The guest computes drag = c * |vy| * dt * 60.0f and ONLY applies it when
 * (drag < |vy|); otherwise it skips drag completely (no-op).
 * At 30 FPS (dt*60 = 2.0):
 *  - For c >= 0.50f (e.g. medium bipeds c = 0.70f), drag >= |vy| so vanilla
 *    30 FPS retains 100% of vy (r30 = 1.0f); returns 0.0f at >30 FPS so dive
 *    velocity is preserved bit-for-bit without float jitter wiping vy.
 *  - For 0 < c < 0.50f, solving (1 - c_eff * dt * 60)^((1/30)/dt) = 1 - 2c
 *    restores exact 30 FPS vertical damping during downward-accel kicks. */
float fps_equivalent_euler_drag_60(float c, float dt);

/* BladeBehavior swept-capsule HitShape 1/60s substepper dropout guard
 * (ACV 0x00BB5910 / 0x00BB6158, ACVD 0x00B9E8CC / 0x00B9F114).
 * When dt < 1/60 (e.g. 60.5 Hz jitter or 120+ FPS) and (accum + dt) < 1/60,
 * the guest resets active capsules to 0 and its AABB to [+FLT_MAX, -FLT_MAX]
 * and returns with n == 0, blinking melee/kick hitboxes out of broadphase for
 * that frame. Raising accum temporarily so (bumped + dt) yields n == 1 emits
 * one continuous swept capsule from prev_pos to cur_pos; reconcile restores
 * (accum_pre + dt) on early-exit or zeroes the tiny epsilon after an n == 1 step. */
bool  fps_blade_substep_bump(float accum, float dt, float* out_bumped_accum);
float fps_blade_substep_reconcile(float accum_pre, float dt, float accum_post);

/* Exact 30 FPS equivalent tangential contact-braking rescale for
 * AcBodyColListener::OnCollision (ACV 0x00B01680 / ACVD 0x00AF68D0 -> 0x00AF0F08).
 * On each contact tick, the guest projects out inward normal velocity (v_t perp n)
 * and multiplies v_t by (1 - brake) with no dt scaling, draining grazing/contact
 * speed ~2x faster at 60 FPS. By orthogonal projection, r30 = |v1|^2 / dot(v0, v1)
 * recovers (1 - brake) without needing n; returning r30^(dt*30 - 1) makes 2 ticks
 * at 60 FPS match 1 tick at 30 FPS while preserving v1 . n == 0 and |v1*s| <= |v0|. */
float fps_bodycol_tangential_scale(float vx0, float vy0, float vz0,
                                   float vx1, float vy1, float vz1, float dt);

/* Exact 30 FPS single-frame Boost Charge (Kick) penetration reach deficit past an
 * enemy's outer BodyCol pushout shell (ACV 0x00299108 / ACVD 0x002E3790).
 * At 30 FPS, AcObject::Update advances AC + leg DamageObj by V*(1/30) before
 * CollisionWorld Phase 1 pushes BodyCol back out; at 60 FPS only V*(1/60) is
 * traversed (half the reach past wide/low tank shells). Returns true and writes
 * world-space forward delta (dx, dy, dz) = vel_60 * 60 * (1/30 - dt) (clamped). */
bool fps_kick_reach_compensation(float vx_60, float vy_60, float vz_60, float dt,
                                 float* out_dx, float* out_dy, float* out_dz);

/* 60 FPS KickAction (ACV 0x00AC5E80 / ACVD 0x00AC06E0) TAE ID 15 phase & exit parity.
 * KickAction runs a 1-frame State 0 -> State 1 early-return and a State 1 frame-0
 * pre-increment before el advances, while TAE ID 15 (Kick DamageObj event at
 * [40.0..46.0] 60 Hz frames) starts ticking on action entry. At 30 FPS those two
 * frames give tae_t a 4.0-frame head start (so TAE #00 fires at el=0.600s with
 * 1-2 full 30 Hz frames left before dur=0.6333s expires at el=0.6667s). At 60 FPS
 * the head start halves to 2.0 frames and State 1 exits at el=0.6500s — the exact
 * tick TAE #00 crosses 40.0 — leaving 0 active DamageObj frames!
 * fps_kick_action_dt_deficit(dt) returns (1/30 - clamp(dt, 1/240, 1/30)) when
 * compensating (>30 FPS), or 0.0f at <=30 FPS. */
float fps_kick_action_dt_deficit(float dt);
float fps_kick_tae_phase_nudge(float cur_tae_t, float dt);

/* Strict ownership/proximity filter so DamageObj::SetTransform kick-reach lead
 * only touches the kicking AC's short-lived melee/kick DamageObj (never enemy
 * cannon shells or long-lived projectiles in flight while the player kicks). */
bool fps_kick_damage_obj_matches(uint32_t bullet_id, float life,
                                 float dx, float dy, float dz);

/* Per-thread Boost Charge Kick velocity tracker pairing KickMove <-> PostUpdate ->
 * DamageObj::SetTransform (both DamageObjBase 0x00C8CB08/0x00C983A8 and derived
 * 0x00299108/0x002E3790) within an AcObject::Update call. Immune to async DrawThread
 * flip_gen increments and supports both KickMove->PostUpdate and PostUpdate->KickMove
 * call orders while rejecting other ACs and expiring on the next non-kick tick.
 * Retains pre-contact kick velocity for up to 100 ms (dt-driven, invariant across
 * 60/120/240 FPS) while KickMove stays active so sustained Tank BodyCol contact
 * frames (where Phase 1 zeroed inward velocity) keep full 30 FPS reach. */
struct FpsActiveKickTracker {
    static constexpr float    kHoldDurationSec = 0.100f; /* 3 frames @ 30 Hz = 6 @ 60 Hz = 12 @ 120 Hz */
    static constexpr uint64_t kMaxFlipGenLag   = 8ull;   /* survives 120 Hz DrawThread flip_gen increments */

    uint32_t kick_mc_va           = 0u;
    uint64_t kick_gen             = 0ull;
    float    kick_vx_60           = 0.0f;
    float    kick_vy_60           = 0.0f;
    float    kick_vz_60           = 0.0f;
    float    kick_dt              = 1.0f / 30.0f;
    float    hold_rem_s           = 0.0f;
    uint8_t  post_since_kick      = 0u;
    bool     kick_armed           = false;
    bool     current_mc_is_kicker = false;

    void on_kick_move(uint32_t mc_va, uint64_t flip_gen, float dt,
                      float vx_60, float vy_60, float vz_60);
    void on_post_update(uint32_t mc_va, uint64_t flip_gen, float dt,
                        float vx_60, float vy_60, float vz_60);
    bool query_reach(uint64_t flip_gen, float* out_dx, float* out_dy, float* out_dz) const;
    void reset();
};

/* Per-object 30 Hz frame-delay pacer (unit-tested standalone) for
 * DamageObj::Update (func_00C895E0, *(int8_t*)(obj + 0x29A)) and 30 Hz
 * per-frame i32 countdown fields. Supports variable frame rates (31..240 FPS)
 * with early-exit rollback so non-decrementing ticks do not drift the phase. */
struct FpsDamageDelayTracker {
    static constexpr int kMaxObjects = 512;
    struct Entry {
        uint32_t obj_va   = 0u;
        float    accum    = 0.0f;
        uint32_t last_gen = 0u;
        bool     used     = false;
    };
    Entry    entries[kMaxObjects]{};
    uint32_t gen = 0u;

    /* Returns true when this tick should suppress a raw per-frame decrement
     * so the countdown advances at 30 Hz. If out_prev_accum is non-null, writes
     * the pre-step accumulator so callers can roll back on early-exit paths. */
    bool should_suppress_decrement(uint32_t obj_va, int32_t cur_delay, float dt, bool fps60_active,
                                   float* out_prev_accum = nullptr);
    void rollback_last(uint32_t obj_va, float prev_accum);
    void on_completed(uint32_t obj_va);
    void reset();
};

/* Pure variable-FPS multiplicative decay & lerp conversions (unit-tested standalone):
 * Given a 30 Hz retention factor r30 in (0, 1) and live frame dt (seconds),
 * returns r30^(dt * 30) so any frame rate (30/45/60/120+ FPS) matches 30 Hz decay. */
float fps_equivalent_decay(float r30, float dt);
float fps_equivalent_decay_60(float r30);
float fps_equivalent_lerp(float alpha30, float dt);

/* Convert a 30 Hz integer frame counter (e.g. 3 frames at 30 Hz = 100 ms) to
 * the equivalent integer count at live frame dt. */
uint32_t fps_scale_frame_count(uint32_t frames30, float dt, bool fps60_active);

/* Pure smoothed frame-dt estimator (rejects >250ms pauses, clamps [1/240, 1/20]). */
struct FpsDtEstimator {
    static constexpr float kMinDt     = 1.0f / 240.0f;
    static constexpr float kMaxDt     = 1.0f / 20.0f;
    static constexpr float kDefaultDt = 1.0f / 30.0f;
    uint64_t last_us  = 0ull;
    float    smooth_dt = kDefaultDt;
    bool     primed   = false;

    float record(uint64_t now_us);
    void  snap(float dt);
    void  reset();
};

/* Pure zero-desync Overed Weapon per-tick charge call tracker for
 * OwCtrl state 6 (ACV func_00B34A40 -> 0x001FDD08, ACVD func_00B21658 -> 0x003363F4).
 * State 6 is the ONLY 2-call OW state (1st call = dt-scaled AP drain -> 1.0f,
 * 2nd call = un-dt'd charge buildup -> clamp(dt * 30.0f, 0.05f, 1.0f)).
 * State 7 (func_00B34C60 / func_00B213C8) is 1-call AP drain only and is strictly
 * disarmed by scale_for_ow_state() without touching async DrawThread flip_gen. */
struct FpsOwChargeTracker {
    static constexpr int      kMaxCtrls        = 16;
    static constexpr uint32_t kOwStateCharging = 6u;
    struct Entry {
        uint32_t ow_ctrl   = 0u;
        uint32_t param_obj = 0u;
        uint32_t sp        = 0u;
        uint64_t flip_gen  = 0u;
        int32_t  pre_ap    = 0;
        bool     used      = false;
    };
    Entry entries[kMaxCtrls]{};

    float scale_for_ow_state(uint32_t ow_ctrl, uint32_t param_obj, uint32_t sp,
                             uint32_t ow_state, bool will_charge, int32_t cur_ap,
                             bool have_stk_ap, uint64_t stk_ap_word,
                             float dt, bool fps60_active);
    float scale_for_call(uint32_t ow_ctrl, uint32_t param_obj, uint32_t sp,
                         uint64_t flip_gen, float dt, bool fps60_active);
    void  reset();
};

/* Pure 58 Hz P2P outbound rate-controller & 59-slot 1-second BandwidthRing pacer
 * for NetVsSceneAdminImpl::Update (ACV 0x00FA5B10, ACVD 0x00EA9018).
 * Passes <= 62 FPS (native 30 FPS & 60 FPS) through 100% untouched. Above 62 FPS
 * (e.g. 120 FPS), paces NetVsRateController's outbound send gate (both 1-team Co-Op
 * and 2-team PvP) and 59-slot 1.0s circular bandwidth ring to <= 58 Hz while keeping
 * incoming UDP RX packet draining and local simulation/rendering at full 120 Hz. */
struct FpsNetRatePacer {
    static constexpr int   kMaxInstances = 8;
    static constexpr float kMaxP2pHz     = 58.0f;
    static constexpr float kBypassMinDt  = 1.0f / 62.0f;
    struct Entry {
        uint32_t rc_va = 0u;
        float    accum = 1.0f;
        bool     used  = false;
    };
    Entry entries[kMaxInstances]{};

    bool should_step(uint32_t rc_va, float dt, bool high_fps_active);
    void reset();
};

/* Install PPU hooks on flip controllers + 60/120 FPS physics/hitbox/P2P parity
 * fixes via ppu_register_function(). Call from ps3_title_options_init(). */
void fps_install_hooks();

/* Record one presented frame timestamp (call once per present from the overlay/present path). */
void         fps_record_present_frame();
FpsTelemetry fps_get_telemetry();

/* Update 60 FPS / 120 FPS mode live (thread-safe;offline & online). */
void fps_set_60fps(bool enabled);
void fps_set_target_vblank_mhz(int mhz);
int  fps_get_target_vblank_mhz();
void fps_sync_gameplay_vblank(bool gameplay_active);
void fps_set_online_locked(bool locked);
bool fps_is_online_locked();

bool    fps_is_60fps_active();
float   fps_get_measured_fps();
int32_t fps_get_native_mode();

/* Multi-title runtime bridge (used by sibling titles like ACVD to share the
 * live Overlay 30/60 FPS toggle, Performance Monitor, and vblank state without
 * ever touching BLUS30516 guest addresses). */
void fps_register_title_sync(void (*cb)(bool enabled));
void fps_publish_title_state(float measured_fps, int32_t native_mode, float live_dt);

} // namespace acv
