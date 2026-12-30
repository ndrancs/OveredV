#include "acv_fps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <mutex>

#ifndef ACV_FPS_UNIT_TEST
#  include "overed_title.h"
#  include "ps3emu/ppu_lift.h"
#  include "acv_devtools.h"
#  include "acv_entity_safety.h"
#  include "acv_game_calls.h"
extern "C" {
extern uint8_t* vm_base;
#ifndef PS3_GAME_SPLIT
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_vblank_set_mhz(int mhz);
}
static inline void fps_drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}
#endif

namespace acv {

int32_t fps_remap_flip_mode(int32_t requested_mode, bool fps60_active)
{
    if (fps60_active && requested_mode == 2) {
        return 1;
    }
    return requested_mode;
}

uint32_t fps_effective_vblank_interval(int32_t native_mode, bool fps60_active)
{
    if (native_mode != 2) {
        return 0u;
    }
    return fps60_active ? 1u : 2u;
}

bool fps_should_suppress_frameskip(int32_t native_mode, bool fps60_active)
{
    return fps60_active && (native_mode == 2);
}

uint64_t fps_sanitize_skip_flip_return(uint64_t raw_r3, int32_t native_mode, bool fps60_active)
{
    if (fps_should_suppress_frameskip(native_mode, fps60_active) &&
        (raw_r3 & 0xFFFFFFFFull) == 2ull) {
        return 0ull;
    }
    return raw_r3;
}

FpsControllerTracker::Entry* FpsControllerTracker::find_or_alloc(uint32_t obj_va)
{
    if (obj_va == 0u) return nullptr;
    for (int i = 0; i < kMaxControllers; i++) {
        if (entries[i].used && entries[i].obj_va == obj_va) {
            return &entries[i];
        }
    }
    for (int i = 0; i < kMaxControllers; i++) {
        if (!entries[i].used) {
            entries[i] = Entry{};
            entries[i].used   = true;
            entries[i].obj_va = obj_va;
            return &entries[i];
        }
    }
    /* Table full: never evict a currently overridden controller if a non-overridden slot exists. */
    for (int i = 0; i < kMaxControllers; i++) {
        if (!entries[i].overridden) {
            entries[i] = Entry{};
            entries[i].used   = true;
            entries[i].obj_va = obj_va;
            return &entries[i];
        }
    }
    return nullptr;
}

int32_t FpsControllerTracker::on_set_flip_mode(uint32_t obj_va, int32_t requested_mode,
                                               bool fps60_active)
{
    const int32_t eff = fps_remap_flip_mode(requested_mode, fps60_active);
    if (Entry* e = find_or_alloc(obj_va)) {
        e->native_mode = requested_mode;
        e->overridden  = (eff != requested_mode);
    }
    return eff;
}

uint32_t FpsControllerTracker::on_flip(uint32_t obj_va, uint32_t current_interval,
                                       bool fps60_active, int32_t* out_native_mode)
{
    Entry* e = find_or_alloc(obj_va);
    if (!e) {
        if (out_native_mode) *out_native_mode = static_cast<int32_t>(current_interval);
        return 0u;
    }
    if (e->native_mode == 0 && !e->overridden) {
        e->native_mode = static_cast<int32_t>(current_interval);
    }
    if (out_native_mode) *out_native_mode = e->native_mode;
    const uint32_t want = fps_effective_vblank_interval(e->native_mode, fps60_active);
    if (want != 0u) {
        e->overridden = (want != static_cast<uint32_t>(e->native_mode));
    }
    return want;
}

void FpsTelemetryTracker::reset()
{
    head    = 0;
    count   = 0;
    last_us = 0;
}

void FpsTelemetryTracker::record(uint64_t now_us)
{
    if (last_us == 0 || now_us <= last_us) {
        last_us = now_us;
        return;
    }
    const uint64_t dt_us = now_us - last_us;
    last_us = now_us;
    /* Ignore multi-second pauses (sleep/minimized/modal pause) so 1% low stays meaningful. */
    if (dt_us > 2000000ull) {
        return;
    }
    const float dt_ms = std::clamp(static_cast<float>(dt_us) * 0.001f, 0.25f, 1000.0f);
    samples_ms[head] = dt_ms;
    head = (head + 1) % kWindowSamples;
    if (count < kWindowSamples) ++count;
}

FpsTelemetry FpsTelemetryTracker::snapshot() const
{
    FpsTelemetry out{};
    if (count <= 0) return out;

    /* Copy recent samples newest-first for rolling ~500ms FPS and 1% low, plus oldest-first graph. */
    float sorted_desc[kWindowSamples];
    double roll_sum_ms = 0.0;
    int    roll_n      = 0;
    for (int i = 0; i < count; ++i) {
        const int idx = (head - 1 - i + kWindowSamples) % kWindowSamples;
        const float ms = samples_ms[idx];
        sorted_desc[i] = ms;
        if (i == 0) out.frametime_last_ms = ms;
        if (roll_n < 2 || roll_sum_ms < 500.0) {
            roll_sum_ms += static_cast<double>(ms);
            ++roll_n;
        }
    }

    if (roll_n > 0 && roll_sum_ms > 0.0) {
        out.frametime_ms = static_cast<float>(roll_sum_ms / static_cast<double>(roll_n));
        out.fps          = (out.frametime_ms > 0.0f) ? (1000.0f / out.frametime_ms) : 0.0f;
        out.valid        = true;
    }

    /* 1% low FPS: average frame time of the slowest max(1, count / 100) frames in the window. */
    const int slow_n = std::max(1, count / 100);
    std::nth_element(sorted_desc, sorted_desc + slow_n, sorted_desc + count,
                     [](float a, float b) { return a > b; });
    double slow_sum_ms = 0.0;
    for (int i = 0; i < slow_n; ++i) slow_sum_ms += static_cast<double>(sorted_desc[i]);
    const float slow_avg_ms = static_cast<float>(slow_sum_ms / static_cast<double>(slow_n));
    out.fps_1pct_low = (slow_avg_ms > 0.0f) ? (1000.0f / slow_avg_ms) : 0.0f;

    /* Chronological graph history (oldest..newest, up to kGraphSamples). */
    const int hist_n = std::min(count, FpsTelemetry::kGraphSamples);
    out.history_count = hist_n;
    float peak_ms = 0.0f;
    for (int i = 0; i < hist_n; ++i) {
        const int age = hist_n - 1 - i;
        const int idx = (head - 1 - age + kWindowSamples) % kWindowSamples;
        const float ms = samples_ms[idx];
        out.history_ms[i] = ms;
        if (ms > peak_ms) peak_ms = ms;
    }
    out.frametime_max_ms = peak_ms;
    return out;
}

static constexpr float kDt30Threshold = (1.0f / 30.0f) - 1e-4f;
static constexpr float kBladeStep60   = 1.0f / 60.0f; /* 0x3C888889 = 0.0166666675f */
static constexpr float kBladeMargin   = 1e-5f;

float fps_equivalent_euler_drag_60(float c, float dt)
{
    if (!std::isfinite(c) || !std::isfinite(dt) || c <= 0.0f || dt <= 0.0f) {
        return std::clamp(std::isfinite(c) ? c : 0.0f, 0.0f, 1.0f);
    }
    const float c_clamped = std::clamp(c, 0.0f, 1.0f);
    /* Compensate smoothly for any frame rate faster than 30 FPS (continuous at dt = 1/30). */
    if (dt >= kDt30Threshold) {
        return c_clamped;
    }
    /* Guest VerticalIntegrate (ACV 0x00A847C8 / ACVD 0x00A8B768) computes
     *   drag = c * |vy| * dt * 60.0f
     * and ONLY applies it when (drag < |vy|); otherwise it SKIPS drag completely (no-op).
     * At 30 FPS (dt*60 = 2.0), any c >= 0.50f (e.g. medium bipeds c = 0.70f) yields
     * drag >= |vy| and retains 100% of vy (r30 = 1.0f), NOT 0.0f. Return 0.0f so downward
     * Boost Charge dive velocity is preserved bit-for-bit at 59.94/60/120+ FPS without
     * float jitter triggering the strict (drag < |vy|) branch and wiping vy. */
    const float r30 = 1.0f - 2.0f * c_clamped;
    if (r30 <= 0.0f) {
        return 0.0f;
    }
    const float r_step = std::pow(r30, dt * 30.0f);
    const float c_eff = (1.0f - r_step) / (dt * 60.0f);
    if (!std::isfinite(c_eff)) return c_clamped;
    return std::clamp(c_eff, 0.0f, 1.0f);
}

bool fps_blade_substep_bump(float accum, float dt, float* out_bumped_accum)
{
    if (out_bumped_accum) *out_bumped_accum = accum;
    if (!std::isfinite(accum) || !std::isfinite(dt) || dt <= 0.0f || accum < 0.0f) {
        return false;
    }
    const float target = kBladeStep60 + kBladeMargin;
    if (dt >= target || (accum + dt) >= target) {
        return false;
    }
    if (out_bumped_accum) {
        *out_bumped_accum = target - dt;
    }
    return true;
}

float fps_blade_substep_reconcile(float accum_pre, float dt, float accum_post)
{
    if (!std::isfinite(accum_post)) {
        return std::isfinite(accum_pre) ? accum_pre : 0.0f;
    }
    /* If guest took an early exit before subtracting 1*kBladeStep60, accum_post is
     * still near (kBladeStep60 + kBladeMargin); restore the unbumped sum (accum_pre + dt). */
    if (accum_post >= kBladeStep60 - 1e-4f) {
        return accum_pre + dt;
    }
    /* Guest executed n == 1 swept capsule from prev_pos to cur_pos; clear tiny epsilon. */
    return 0.0f;
}

float fps_bodycol_tangential_scale(float vx0, float vy0, float vz0,
                                   float vx1, float vy1, float vz1, float dt)
{
    if (!std::isfinite(vx0) || !std::isfinite(vy0) || !std::isfinite(vz0) ||
        !std::isfinite(vx1) || !std::isfinite(vy1) || !std::isfinite(vz1) ||
        !std::isfinite(dt)  || dt <= 0.0f || dt >= kDt30Threshold) {
        return 1.0f;
    }
    const float dvx = vx1 - vx0;
    const float dvy = vy1 - vy0;
    const float dvz = vz1 - vz0;
    if ((dvx * dvx + dvy * dvy + dvz * dvz) < 1e-8f) {
        return 1.0f;
    }
    const float post_sq = vx1 * vx1 + vy1 * vy1 + vz1 * vz1;
    const float dot_01  = vx0 * vx1 + vy0 * vy1 + vz0 * vz1;
    if (post_sq <= 1e-8f || dot_01 <= 1e-8f) {
        return 1.0f;
    }
    const float r30 = post_sq / dot_01;
    if (!std::isfinite(r30) || r30 <= 0.01f || r30 >= 0.9999f) {
        return 1.0f;
    }
    const float exp_scale = std::clamp(dt * 30.0f, 1.0f / 8.0f, 1.0f);
    const float r_step = std::pow(r30, exp_scale);
    const float scale = r_step / r30;
    if (!std::isfinite(scale) || scale <= 1.0f) {
        return 1.0f;
    }
    return std::min(scale, 1.0f / r30);
}

bool fps_kick_reach_compensation(float vx_60, float vy_60, float vz_60, float dt,
                                 float* out_dx, float* out_dy, float* out_dz)
{
    if (out_dx) *out_dx = 0.0f;
    if (out_dy) *out_dy = 0.0f;
    if (out_dz) *out_dz = 0.0f;
    if (!std::isfinite(vx_60) || !std::isfinite(vy_60) || !std::isfinite(vz_60) ||
        !std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) {
        return false;
    }
    const float v_horiz_ms = std::sqrt(vx_60 * vx_60 + vz_60 * vz_60) * 60.0f;
    /* Only compensate active Boost Charge momentum (>= 10 m/s = 36 km/h). */
    if (!std::isfinite(v_horiz_ms) || v_horiz_ms < 10.0f) {
        return false;
    }
    const float missing_dt = std::max(0.0f, (1.0f / 30.0f) - dt);
    const float mult = 60.0f * missing_dt; /* 0.0 @ 30 FPS, 1.0 @ 60 FPS, 1.5 @ 120 FPS */
    float dx = vx_60 * mult;
    float dy = vy_60 * mult;
    float dz = vz_60 * mult;
    const float h_len = std::sqrt(dx * dx + dz * dz);
    /* Scale horizontal reach cap proportionally to missing_dt (150 m/s = 540 km/h max,
     * giving 2.50 m @ 60 FPS and 3.75 m @ 120 FPS -> exact 5.00 m total reach parity). */
    constexpr float kMaxHorizSpeed = 150.0f;
    constexpr float kMaxVertReach  = 1.5f;
    const float max_horiz_reach = kMaxHorizSpeed * missing_dt;
    if (h_len > max_horiz_reach && h_len > 1e-6f) {
        const float s = max_horiz_reach / h_len;
        dx *= s;
        dz *= s;
    }
    dy = std::clamp(dy, -kMaxVertReach, kMaxVertReach);
    if (out_dx) *out_dx = dx;
    if (out_dy) *out_dy = dy;
    if (out_dz) *out_dz = dz;
    return true;
}

float fps_kick_action_dt_deficit(float dt)
{
    if (!std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) {
        return 0.0f;
    }
    const float clamped = std::max(dt, 1.0f / 240.0f);
    return std::max(0.0f, (1.0f / 30.0f) - clamped);
}

float fps_kick_tae_phase_nudge(float cur_tae_t, float dt)
{
    if (!std::isfinite(cur_tae_t) || cur_tae_t < 0.0f) {
        return 0.0f;
    }
    return fps_kick_action_dt_deficit(dt) * 60.0f;
}

bool fps_kick_damage_obj_matches(uint32_t bullet_id, float life,
                                 float dx, float dy, float dz)
{
    if (bullet_id == 0u || !std::isfinite(life) || life <= 0.0f || life > 1.0f ||
        !std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) {
        return false;
    }
    constexpr float kMaxKickDmgDistSq = 20.0f * 20.0f;
    return (dx * dx + dy * dy + dz * dz) < kMaxKickDmgDistSq;
}

void FpsActiveKickTracker::on_kick_move(uint32_t mc_va, uint64_t flip_gen, float dt,
                                        float vx_60, float vy_60, float vz_60)
{
    if (mc_va == 0u || !std::isfinite(dt) || dt <= 0.0f) return;
    const float step_dt = std::clamp(dt, FpsDtEstimator::kMinDt, 1.0f / 20.0f);
    const bool continuing = (kick_mc_va == mc_va && kick_armed &&
                             flip_gen >= kick_gen && (flip_gen - kick_gen) <= (kMaxFlipGenLag + 1ull));
    kick_mc_va           = mc_va;
    kick_gen             = flip_gen;
    kick_dt              = dt;
    kick_armed           = true;
    current_mc_is_kicker = true;
    post_since_kick      = 0u;
    const float live_h = std::sqrt(vx_60 * vx_60 + vz_60 * vz_60);
    const float prev_h = continuing ? std::sqrt(kick_vx_60 * kick_vx_60 + kick_vz_60 * kick_vz_60) : 0.0f;
    if (!continuing || live_h >= prev_h * 0.5f || hold_rem_s <= 1e-5f) {
        kick_vx_60 = vx_60;
        kick_vy_60 = vy_60;
        kick_vz_60 = vz_60;
        hold_rem_s = kHoldDurationSec;
    } else {
        hold_rem_s = std::max(0.0f, hold_rem_s - step_dt);
    }
}

void FpsActiveKickTracker::on_post_update(uint32_t mc_va, uint64_t flip_gen, float dt,
                                          float vx_60, float vy_60, float vz_60)
{
    if (mc_va == 0u || mc_va != kick_mc_va) {
        current_mc_is_kicker = false;
        return;
    }
    if (!kick_armed) {
        current_mc_is_kicker = false;
        return;
    }
    if (post_since_kick >= 1u || (flip_gen >= kick_gen && (flip_gen - kick_gen) > kMaxFlipGenLag)) {
        /* New simulation tick for this AC without a fresh KickMove: kick ended. */
        kick_armed           = false;
        current_mc_is_kicker = false;
        hold_rem_s           = 0.0f;
        return;
    }
    post_since_kick      = 1u;
    current_mc_is_kicker = true;
    if (std::isfinite(dt) && dt > 0.0f) kick_dt = dt;
    const float live_h = std::sqrt(vx_60 * vx_60 + vz_60 * vz_60);
    const float prev_h = std::sqrt(kick_vx_60 * kick_vx_60 + kick_vz_60 * kick_vz_60);
    if (live_h >= prev_h * 0.5f || hold_rem_s <= 1e-5f) {
        kick_vx_60 = vx_60;
        kick_vy_60 = vy_60;
        kick_vz_60 = vz_60;
        hold_rem_s = kHoldDurationSec;
    }
}

bool FpsActiveKickTracker::query_reach(uint64_t flip_gen,
                                       float* out_dx, float* out_dy, float* out_dz) const
{
    if (!kick_armed || !current_mc_is_kicker || kick_mc_va == 0u) {
        return false;
    }
    if (flip_gen >= kick_gen && (flip_gen - kick_gen) > kMaxFlipGenLag) {
        return false;
    }
    return fps_kick_reach_compensation(kick_vx_60, kick_vy_60, kick_vz_60, kick_dt,
                                       out_dx, out_dy, out_dz);
}

void FpsActiveKickTracker::reset()
{
    *this = FpsActiveKickTracker{};
}

bool FpsDamageDelayTracker::should_suppress_decrement(uint32_t obj_va, int32_t cur_delay,
                                                      float dt, bool fps60_active,
                                                      float* out_prev_accum)
{
    if (out_prev_accum) *out_prev_accum = 0.0f;
    if (!fps60_active || obj_va == 0u || cur_delay <= 0 || !std::isfinite(dt) || dt <= 0.0f ||
        dt >= kDt30Threshold) {
        if (obj_va != 0u) on_completed(obj_va);
        return false;
    }
    ++gen;
    Entry* slot = nullptr;
    Entry* free_slot = nullptr;
    Entry* oldest = &entries[0];
    for (int i = 0; i < kMaxObjects; ++i) {
        if (entries[i].used && entries[i].obj_va == obj_va) {
            slot = &entries[i];
            break;
        }
        if (!entries[i].used && !free_slot) {
            free_slot = &entries[i];
        }
        if (entries[i].used && (!oldest->used || entries[i].last_gen < oldest->last_gen)) {
            oldest = &entries[i];
        }
    }
    if (!slot) {
        slot = free_slot ? free_slot : oldest;
        slot->obj_va   = obj_va;
        slot->accum    = 0.0f;
        slot->used     = true;
    }
    if (out_prev_accum) *out_prev_accum = slot->accum;
    slot->last_gen = gen;
    slot->accum += std::clamp(dt * 30.0f, 0.02f, 1.0f);
    if (slot->accum + 1e-4f < 1.0f) {
        return true;
    }
    slot->accum -= 1.0f;
    if (slot->accum < 0.0f) slot->accum = 0.0f;
    return false;
}

void FpsDamageDelayTracker::rollback_last(uint32_t obj_va, float prev_accum)
{
    if (obj_va == 0u) return;
    for (int i = 0; i < kMaxObjects; ++i) {
        if (entries[i].used && entries[i].obj_va == obj_va) {
            entries[i].accum = std::clamp(std::isfinite(prev_accum) ? prev_accum : 0.0f, 0.0f, 1.0f);
            return;
        }
    }
}

void FpsDamageDelayTracker::on_completed(uint32_t obj_va)
{
    if (obj_va == 0u) return;
    for (int i = 0; i < kMaxObjects; ++i) {
        if (entries[i].used && entries[i].obj_va == obj_va) {
            entries[i] = Entry{};
            return;
        }
    }
}

void FpsDamageDelayTracker::reset()
{
    for (int i = 0; i < kMaxObjects; ++i) entries[i] = Entry{};
    gen = 0u;
}

float fps_equivalent_decay(float r30, float dt)
{
    if (!std::isfinite(r30) || r30 <= 0.0f) return 0.0f;
    if (r30 >= 1.0f) return 1.0f;
    if (!std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) return r30;
    const float exp_scale = std::clamp(dt * 30.0f, 1.0f / 8.0f, 1.0f);
    const float r = std::pow(r30, exp_scale);
    return std::isfinite(r) ? std::clamp(r, 0.0f, 1.0f) : r30;
}

float fps_equivalent_decay_60(float r30)
{
    return fps_equivalent_decay(r30, 1.0f / 60.0f);
}

float fps_equivalent_lerp(float alpha30, float dt)
{
    if (!std::isfinite(alpha30) || alpha30 <= 0.0f) return 0.0f;
    const float a = std::clamp(alpha30, 0.0f, 1.0f);
    if (!std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) return a;
    if (a >= 1.0f) return 1.0f;
    return 1.0f - fps_equivalent_decay(1.0f - a, dt);
}

uint32_t fps_scale_frame_count(uint32_t frames30, float dt, bool fps60_active)
{
    if (!fps60_active || frames30 == 0u || !std::isfinite(dt) || dt <= 0.0f ||
        dt >= kDt30Threshold) {
        return frames30;
    }
    const float clamped_dt = std::clamp(dt, FpsDtEstimator::kMinDt, 1.0f / 30.0f);
    const double scaled = std::round(static_cast<double>(frames30) * ((1.0 / 30.0) / static_cast<double>(clamped_dt)) + 1e-4);
    const uint32_t out = static_cast<uint32_t>(std::max<double>(static_cast<double>(frames30), scaled));
    return out;
}

float FpsDtEstimator::record(uint64_t now_us)
{
    if (last_us == 0ull || now_us <= last_us) {
        last_us = now_us;
        return smooth_dt;
    }
    const uint64_t dt_us = now_us - last_us;
    last_us = now_us;
    /* Reject multi-frame stalls / modal pauses (>250ms) so physics dt stays clean. */
    if (dt_us > 250000ull) {
        return smooth_dt;
    }
    const float raw_dt = std::clamp(static_cast<float>(dt_us) * 1e-6f, kMinDt, kMaxDt);
    if (!primed) {
        smooth_dt = raw_dt;
        primed = true;
    } else {
        smooth_dt = smooth_dt * 0.75f + raw_dt * 0.25f;
    }
    return smooth_dt;
}

void FpsDtEstimator::snap(float dt)
{
    if (std::isfinite(dt) && dt > 0.0f) {
        smooth_dt = std::clamp(dt, kMinDt, kMaxDt);
        primed = true;
    }
}

void FpsDtEstimator::reset()
{
    last_us = 0ull;
    smooth_dt = kDefaultDt;
    primed = false;
}

float FpsOwChargeTracker::scale_for_ow_state(uint32_t ow_ctrl, uint32_t param_obj, uint32_t sp,
                                             uint32_t ow_state, bool will_charge, int32_t cur_ap,
                                             bool have_stk_ap, uint64_t stk_ap_word,
                                             float dt, bool fps60_active)
{
    if (!fps60_active || ow_ctrl == 0u || param_obj == 0u || !std::isfinite(dt) ||
        dt <= 0.0f || dt >= kDt30Threshold) {
        return 1.0f;
    }
    Entry* slot = nullptr;
    Entry* free_slot = nullptr;
    for (int i = 0; i < kMaxCtrls; ++i) {
        if (entries[i].used && entries[i].ow_ctrl == ow_ctrl) {
            slot = &entries[i];
            break;
        }
        if (!entries[i].used && !free_slot) free_slot = &entries[i];
    }
    if (ow_state != kOwStateCharging || !will_charge) {
        if (slot) *slot = Entry{};
        return 1.0f;
    }
    if (slot && slot->param_obj == param_obj && slot->sp == sp &&
        cur_ap <= slot->pre_ap &&
        (!have_stk_ap || stk_ap_word == static_cast<uint64_t>(static_cast<int64_t>(slot->pre_ap)))) {
        /* Deterministic 2nd call inside the exact same state-6 OwCtrl charge tick. */
        *slot = Entry{};
        return std::clamp(dt * 30.0f, 0.05f, 1.0f);
    }
    if (cur_ap <= 0) {
        if (slot) *slot = Entry{};
        return 1.0f;
    }
    if (!slot) slot = free_slot ? free_slot : &entries[0];
    slot->ow_ctrl   = ow_ctrl;
    slot->param_obj = param_obj;
    slot->sp        = sp;
    slot->pre_ap    = cur_ap;
    slot->used      = true;
    return 1.0f;
}

float FpsOwChargeTracker::scale_for_call(uint32_t ow_ctrl, uint32_t param_obj, uint32_t sp,
                                         uint64_t flip_gen, float dt, bool fps60_active)
{
    if (!fps60_active || ow_ctrl == 0u || param_obj == 0u || !std::isfinite(dt) ||
        dt <= 0.0f || dt >= kDt30Threshold) {
        return 1.0f;
    }
    Entry* slot = nullptr;
    Entry* free_slot = nullptr;
    for (int i = 0; i < kMaxCtrls; ++i) {
        if (entries[i].used && entries[i].ow_ctrl == ow_ctrl) {
            slot = &entries[i];
            break;
        }
        if (!entries[i].used && !free_slot) free_slot = &entries[i];
    }
    if (slot && slot->flip_gen == flip_gen && slot->param_obj == param_obj && slot->sp == sp) {
        /* 2nd call inside the exact same func_00B34A40 tick = un-dt'd charge buildup. */
        slot->flip_gen = ~0ull; /* consume so a hypothetical 3rd call stays untouched */
        return std::clamp(dt * 30.0f, 0.05f, 1.0f);
    }
    if (!slot) slot = free_slot ? free_slot : &entries[0];
    slot->ow_ctrl   = ow_ctrl;
    slot->param_obj = param_obj;
    slot->sp        = sp;
    slot->flip_gen  = flip_gen;
    slot->used      = true;
    return 1.0f;
}

void FpsOwChargeTracker::reset()
{
    for (int i = 0; i < kMaxCtrls; ++i) entries[i] = Entry{};
}

bool FpsNetRatePacer::should_step(uint32_t rc_va, float dt, bool high_fps_active)
{
    if (rc_va == 0u) return true;
    Entry* slot = nullptr;
    Entry* free_slot = nullptr;
    for (int i = 0; i < kMaxInstances; ++i) {
        if (entries[i].used && entries[i].rc_va == rc_va) {
            slot = &entries[i];
            break;
        }
        if (!entries[i].used && !free_slot) free_slot = &entries[i];
    }
    if (!high_fps_active || !std::isfinite(dt) || dt <= 0.0f || dt >= kBypassMinDt) {
        if (slot) slot->accum = 1.0f;
        return true;
    }
    if (!slot) {
        slot = free_slot ? free_slot : &entries[0];
        slot->rc_va = rc_va;
        slot->accum = 0.0f;
        slot->used  = true;
        return true;
    }
    slot->accum += std::clamp(dt, FpsDtEstimator::kMinDt, kBypassMinDt) * kMaxP2pHz;
    if (slot->accum + 1e-4f < 1.0f) {
        return false;
    }
    slot->accum -= 1.0f;
    if (slot->accum > 1.0f) slot->accum = 1.0f;
    return true;
}

void FpsNetRatePacer::reset()
{
    for (int i = 0; i < kMaxInstances; ++i) entries[i] = Entry{};
}

#ifndef ACV_FPS_UNIT_TEST

namespace {

inline const overed::SkuFpsTable& active_acv_fps_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acv).fps;
}

#define kAddrDefaultFlip          (active_acv_fps_table().default_flip_ea)
#define kAddrDefaultSetFlipMode   (active_acv_fps_table().default_set_flip_mode_ea)
#define kAddrSkipFlip             (active_acv_fps_table().skip_flip_ea)
#define kAddrSkipSetFlipMode      (active_acv_fps_table().skip_set_flip_mode_ea)
#define kAddrMoveCtrlApproach     (active_acv_fps_table().move_ctrl_approach_ea)
#define kAddrMoveCtrlPostUpdate   (active_acv_fps_table().move_ctrl_post_update_ea)
#define kAddrMoveCtrlKickMove     (active_acv_fps_table().move_ctrl_kick_move_ea)
#define kAddrKickActionUpdate     (active_acv_fps_table().kick_action_update_ea)
#define kAddrBodyColEntry         (active_acv_fps_table().body_col_entry_ea)
#define kAddrDamageObjSetXform    (active_acv_fps_table().damage_obj_set_xform_ea)
#define kAddrDamageObjBaseSetXform (active_acv_fps_table().damage_obj_base_set_xform_ea)
#define kAddrDamageObjUpdate      (active_acv_fps_table().damage_obj_update_ea)
#define kAddrOwParamRateGetter    (active_acv_fps_table().ow_param_rate_getter_ea)
#define kVtOwParam                (active_acv_fps_table().vt_ow_param)
#define kAddrAcBehaviorTimerSet   (active_acv_fps_table().ac_behavior_timer_set_ea)
#define kAddrSubMoveCtrlUpdate    (active_acv_fps_table().sub_move_ctrl_update_ea)
#define kAddrSubMoveWrap1         (active_acv_fps_table().sub_move_wrap1_ea)
#define kAddrSubMoveWrap2         (active_acv_fps_table().sub_move_wrap2_ea)
#define kAddrAcActionHelper       (active_acv_fps_table().ac_action_helper_ea)
#define kAddrEnemyBladeUpdate1    (active_acv_fps_table().enemy_blade_update1_ea)
#define kAddrEnemyBladeWrap0      (active_acv_fps_table().enemy_blade_wrap0_ea)
#define kAddrEnemyBladeWrap1      (active_acv_fps_table().enemy_blade_wrap1_ea)
#define kAddrEnemyBladeWrap2      (active_acv_fps_table().enemy_blade_wrap2_ea)
#define kAddrEnemyBladeWrap3      (active_acv_fps_table().enemy_blade_wrap3_ea)
#define kAddrEnemyBladeWrap4      (active_acv_fps_table().enemy_blade_wrap4_ea)
#define kAddrBladeHitShape1       (active_acv_fps_table().blade_hit_shape1_ea)
#define kAddrBladeHitShape2       (active_acv_fps_table().blade_hit_shape2_ea)
#define kAddrEnemyBehavUpdate     (active_acv_fps_table().enemy_behav_update_ea)
#define kAddrEnemyWeaponTrig      (active_acv_fps_table().enemy_weapon_trig_ea)
#define kAddrEnemyBladeUpdate2    (active_acv_fps_table().enemy_blade_update2_ea)
#define kAddrCamFollowUpdate1     (active_acv_fps_table().cam_follow_update1_ea)
#define kAddrCamFollowUpdate2     (active_acv_fps_table().cam_follow_update2_ea)
#define kAddrCamFollowUpdate3     (active_acv_fps_table().cam_follow_update3_ea)
#define kAddrCamCtrlUpdate        (active_acv_fps_table().cam_ctrl_update_ea)
#define kAddrNetVsSceneThunk      (active_acv_fps_table().net_vs_scene_thunk_ea)
#define kAddrNetVsSceneUpdate     (active_acv_fps_table().net_vs_scene_update_ea)
#define kOffAcvNetVsRateCtrlPtr   (active_acv_fps_table().net_vs_rate_ctrl_ptr_off)

enum class LiteralPatchKind : uint8_t {
    FfxFmodTeardown,  /* 0x01BD83E4: 1/60.0f -> (1/60) * (dt * 30) = dt * 0.5f */
    OwChargeDecay,    /* 0x01BD7020: 0.80f   -> pow(0.80, dt * 30) */
    EnemyVDrag01,     /* 0x01BD378C: 0.01f   -> 1 - pow(0.99, dt * 30) */
    EnemyVDrag03,     /* 0x01BD3794: 0.03f   -> 1 - pow(0.97, dt * 30) */
    FfxParticleFade,  /* 0x01BD4440: -0.35f  -> -(1 - pow(0.65, dt * 30)) */
    HavokFixedStep,   /* 0x01BCE300 / 0x01BEE0F8: 1/30.0f -> clamp(dt, 1/240, 1/30) */
    BodyDirtyEps,     /* 0x01BB3078: 0.01f   -> 0.01f * (dt * 30) (Body::SetTransform dirty gate) */
    BodyBvhEps,       /* 0x01BB3084: 0.20f   -> 0.20f * (dt * 30) (Body::Update BVH cache gate) */
};

/* Exclusive single-reader literal-pool float live-patches (verified bit-for-bit in BLUS30516 v01.03 EBOOT.elf): */
struct FpsLiteralPatchState {
    uint32_t         ea;
    uint32_t         bits_30;
    LiteralPatchKind kind;
    const char*      name;
    bool             armed;
    uint32_t         last_bits;
};

std::mutex g_patch_mtx;
FpsLiteralPatchState g_literal_patches[] = {
    { 0u, 0x3C888889u, LiteralPatchKind::FfxFmodTeardown, "ffx-fmod-teardown", false, 0x3C888889u },
    { 0u, 0x3F4CCCCDu, LiteralPatchKind::OwChargeDecay,   "ow-charge-decay",   false, 0x3F4CCCCDu },
    { 0u, 0x3C23D70Au, LiteralPatchKind::EnemyVDrag01,    "enemy-vdrag-0.01",  false, 0x3C23D70Au },
    { 0u, 0x3CF5C28Fu, LiteralPatchKind::EnemyVDrag03,    "enemy-vdrag-0.03",  false, 0x3CF5C28Fu },
    { 0u, 0xBEB33333u, LiteralPatchKind::FfxParticleFade, "ffx-particle-fade", false, 0xBEB33333u },
    { 0u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "havok-step-991EA0", false, 0x3D088889u },
    { 0u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "havok-step-FA0C60", false, 0x3D088889u },
    { 0u, 0x3C23D70Au, LiteralPatchKind::BodyDirtyEps,    "body-dirty-0.01",   false, 0x3C23D70Au },
    { 0u, 0x3E4CCCCDu, LiteralPatchKind::BodyBvhEps,      "body-bvh-0.20",     false, 0x3E4CCCCDu },
};

inline void sync_acv_literal_patch_eas(const overed::SkuFpsTable& ft)
{
    g_literal_patches[0].ea = ft.lit_ffx_fmod_teardown_ea;
    g_literal_patches[1].ea = ft.lit_ow_charge_decay_ea;
    g_literal_patches[2].ea = ft.lit_enemy_vdrag01_ea;
    g_literal_patches[3].ea = ft.lit_enemy_vdrag03_ea;
    g_literal_patches[4].ea = ft.lit_ffx_particle_fade_ea;
    g_literal_patches[5].ea = ft.lit_havok_step1_ea;
    g_literal_patches[6].ea = ft.lit_havok_step2_ea;
    g_literal_patches[7].ea = ft.lit_body_dirty_eps_ea;
    g_literal_patches[8].ea = ft.lit_body_bvh_eps_ea;
}

#define kAddrCamLerpConst    (active_acv_fps_table().cam_lerp20_const_ea)
constexpr uint32_t kCamLerp30Bits       = 0x3E4CCCCDu;
#define kAddrCamLerp90Const  (active_acv_fps_table().cam_lerp90_const_ea)
constexpr uint32_t kCamLerp90Bits30     = 0x3F666666u;
#define kAddrCamLerp10Const  (active_acv_fps_table().cam_lerp10_const_ea)
constexpr uint32_t kCamLerp10Bits30     = 0x3DCCCCCDu;
std::mutex g_cam_lerp_mtx;
int        g_cam_lerp_depth     = 0;
bool       g_cam_lerp_patched   = false;
bool       g_cam_lerp90_patched = false;
bool       g_cam_lerp10_patched = false;

std::atomic<bool>     g_60fps_active{false};
std::atomic<bool>     g_fps_online_locked{false};
std::atomic<bool>     g_acv_fps_hooks_installed{false};
std::atomic<void(*)(bool)> g_title_fps_sync_cb{nullptr};
std::atomic<float>    g_measured_fps{0.0f};
std::atomic<float>    g_live_frame_dt{1.0f / 30.0f};
std::atomic<int32_t>  g_last_native_mode{0};
std::atomic<uint64_t> g_flip_gen{1ull};

std::mutex            g_damage_delay_mtx;
FpsDamageDelayTracker g_damage_delay_tracker{};
std::mutex            g_net_pacer_mtx;
FpsNetRatePacer       g_net_rate_pacer{};
std::mutex            g_dt_est_mtx;
FpsDtEstimator        g_dt_estimator{};

inline float vm_read_f32(uint32_t ea)
{
    const uint32_t bits = vm_read32(ea);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline void vm_write_f32(uint32_t ea, float f)
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    vm_write32(ea, bits);
}

inline uint32_t f32_to_bits(float f)
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    return bits;
}

bool fps_trace_enabled()
{
    static int s_trace = -1;
    if (s_trace < 0) {
        const char* e = std::getenv("ACV_FPS_TRACE");
        s_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return s_trace != 0;
}

bool fps_havok_dt_enabled()
{
    static int s_en = -1;
    if (s_en < 0) {
        const char* e = std::getenv("ACV_FPS_HAVOK_DT");
        s_en = (e && e[0] == '0') ? 0 : 1;
    }
    return s_en != 0;
}

/* Optional high-refresh gameplay vblank rate (millihertz) for 120 FPS / uncapped
 * stretch mode. Applied ONLY while overriding native 30 FPS gameplay (native_mode == 2)
 * so menus, title screens, Garage (mode 1), and FMVs remain at 59.94 Hz. */
static std::atomic<int> g_target_vblank_mhz{-1};

int fps_gameplay_target_vblank_mhz()
{
    int mhz = g_target_vblank_mhz.load(std::memory_order_acquire);
    if (mhz < 0) {
        if (const char* e = std::getenv("ACV_GAMEPLAY_VBLANK_MHZ")) {
            const int v = std::atoi(e);
            mhz = (v >= 59940 && v <= 240000) ? v : 0;
        } else if (const char* e120 = std::getenv("ACV_120FPS"); e120 && e120[0] && e120[0] != '0') {
            mhz = 120000;
        } else if (const char* e90 = std::getenv("ACV_90FPS"); e90 && e90[0] && e90[0] != '0') {
            mhz = 90000;
        } else {
            mhz = 0;
        }
        g_target_vblank_mhz.store(mhz, std::memory_order_release);
    }
    if (g_fps_online_locked.load(std::memory_order_acquire) && mhz > 90000) {
        mhz = 90000;
    }
    return mhz;
}

inline bool fps_is_compensating_30fps();

void sync_gameplay_vblank_impl(bool gameplay_active)
{
    const int target = fps_gameplay_target_vblank_mhz();
    static std::mutex s_vblank_mtx;
    static int s_applied_mhz = 0;
    std::lock_guard<std::mutex> lk(s_vblank_mtx);
    const int want = (gameplay_active && target > 0) ? target : 0;
    if (s_applied_mhz != want) {
        s_applied_mhz = want;
        ps3_vblank_set_mhz(want);
        if (fps_trace_enabled()) {
            std::fprintf(stderr, "[ACV-FPS] gameplay vblank -> %d mHz (active=%d)\n",
                         want, gameplay_active ? 1 : 0);
        }
    }
}

void sync_gameplay_vblank(bool gameplay_active)
{
    (void)gameplay_active;
    sync_gameplay_vblank_impl(fps_is_compensating_30fps());
}

/* True ONLY when ACV natively requested 30 FPS (mode 2 combat/missions) AND
 * 60+ FPS override is active. Native 60 FPS menus/Garage (mode 1) remain untouched. */
inline bool fps_is_compensating_30fps()
{
    return fps_is_60fps_active() && (g_last_native_mode.load(std::memory_order_acquire) == 2);
}

inline float get_live_frame_dt()
{
    const float dt = g_live_frame_dt.load(std::memory_order_acquire);
    return (std::isfinite(dt) && dt > 0.0f) ? dt : (1.0f / 30.0f);
}

uint32_t compute_literal_patch_bits(const FpsLiteralPatchState& lp, bool compensate_active, float dt)
{
    if (!compensate_active || !std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) {
        return lp.bits_30;
    }
    const float clamped_dt = std::clamp(dt, FpsDtEstimator::kMinDt, 1.0f / 30.0f);
    switch (lp.kind) {
    case LiteralPatchKind::FfxFmodTeardown:
        return f32_to_bits(clamped_dt * 0.5f);
    case LiteralPatchKind::OwChargeDecay:
        return f32_to_bits(fps_equivalent_decay(0.80f, clamped_dt));
    case LiteralPatchKind::EnemyVDrag01:
        return f32_to_bits(fps_equivalent_lerp(0.01f, clamped_dt));
    case LiteralPatchKind::EnemyVDrag03:
        return f32_to_bits(fps_equivalent_lerp(0.03f, clamped_dt));
    case LiteralPatchKind::FfxParticleFade:
        return f32_to_bits(-fps_equivalent_lerp(0.35f, clamped_dt));
    case LiteralPatchKind::HavokFixedStep:
        return fps_havok_dt_enabled() ? f32_to_bits(clamped_dt) : lp.bits_30;
    case LiteralPatchKind::BodyDirtyEps:
        return f32_to_bits(0.01f * (clamped_dt * 30.0f));
    case LiteralPatchKind::BodyBvhEps:
        return f32_to_bits(0.20f * (clamped_dt * 30.0f));
    }
    return lp.bits_30;
}

void sync_runtime_patches_for_fps(bool compensate_active, float live_dt)
{
    if (!vm_base) return;
    std::lock_guard<std::mutex> lk(g_patch_mtx);
    /* Revalidate live 60-FPS / native-mode state INSIDE g_patch_mtx so a
     * flip thread that snapshotted en60=true before a menu mode transition or
     * live 30 FPS toggle can never overwrite restored 30 FPS literals. */
    const bool effective_comp = compensate_active &&
                                g_60fps_active.load(std::memory_order_acquire) &&
                                (g_last_native_mode.load(std::memory_order_acquire) == 2);
    static bool  s_last_comp = false;
    static float s_last_dt   = 0.0f;
    static bool  s_have_sync = false;
    const float  eff_dt      = std::clamp(std::isfinite(live_dt) && live_dt > 0.0f ? live_dt : (1.0f / 30.0f),
                                          FpsDtEstimator::kMinDt, 1.0f / 30.0f);
    const bool crossed_30 = s_have_sync &&
                            ((eff_dt >= kDt30Threshold) != (s_last_dt >= kDt30Threshold));
    if (s_have_sync && s_last_comp == effective_comp && !crossed_30 &&
        (!effective_comp || std::fabs(eff_dt - s_last_dt) < 0.00002f)) {
        return;
    }
    s_have_sync = true;
    s_last_comp = effective_comp;
    s_last_dt   = eff_dt;
    for (auto& lp : g_literal_patches) {
        const uint32_t cur = vm_read32(lp.ea);
        if (!lp.armed) {
            if (cur != lp.bits_30) continue;
            lp.armed = true;
            lp.last_bits = lp.bits_30;
        } else if (cur != lp.last_bits && cur != lp.bits_30) {
            continue;
        }
        const uint32_t want = compute_literal_patch_bits(lp, effective_comp, eff_dt);
        if (cur != want) {
            vm_write32(lp.ea, want);
            lp.last_bits = want;
            if (fps_trace_enabled()) {
                float wf = 0.0f;
                std::memcpy(&wf, &want, sizeof(wf));
                std::fprintf(stderr, "[acv-fps] patch %-18s @0x%08X: 0x%08X -> 0x%08X (%.6f, comp=%d dt=%.4f)\n",
                             lp.name, lp.ea, cur, want, wf, effective_comp ? 1 : 0, eff_dt);
            }
        }
    }
}

/* Flip controllers are mutated strictly on ACV's render/flip PPU thread. */
FpsControllerTracker g_default_tracker{};
FpsControllerTracker g_skip_tracker{};

std::mutex          g_telemetry_mtx;
FpsTelemetryTracker g_present_telemetry{};

std::mutex g_tracker_mtx;
uint64_t g_fps_window_start_us = 0;
uint32_t g_fps_window_frames   = 0;

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xD0000000u && (ea & 3u) == 0u;
}

inline bool valid_guest_or_stack_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xE0000000u && (ea & 3u) == 0u;
}

uint64_t now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void record_flip_sample(const char* kind, int32_t native_mode, uint32_t eff_interval)
{
    const uint64_t t = now_us();
    std::lock_guard<std::mutex> tlk(g_tracker_mtx);
    if (g_fps_window_start_us == 0 || t < g_fps_window_start_us) {
        g_fps_window_start_us = t;
        g_fps_window_frames   = 1;
        return;
    }
    g_fps_window_frames++;
    const uint64_t elapsed = t - g_fps_window_start_us;
    if (elapsed >= 1000000ull) {
        const float fps = static_cast<float>(g_fps_window_frames) * 1000000.0f /
                          static_cast<float>(elapsed);
        g_measured_fps.store(fps, std::memory_order_release);
        if (fps_trace_enabled()) {
            std::printf("[ACV-FPS] %s measured=%.1f fps (native_mode=%d eff_vblanks=%u fps60=%d)\n",
                        kind, fps, native_mode, eff_interval,
                        g_60fps_active.load(std::memory_order_acquire) ? 1 : 0);
            std::fflush(stdout);
        }
        g_fps_window_start_us = t;
        g_fps_window_frames   = 0;
    }
}

void handle_set_flip_mode(ppu_context* ctx, FpsControllerTracker& tracker, const char* kind,
                          void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const int32_t  req    = static_cast<int32_t>(ctx->gpr[4]);
    const bool     en60   = fps_is_60fps_active();
    int32_t        eff    = req;
    {
        std::lock_guard<std::mutex> tlk(g_tracker_mtx);
        eff = tracker.on_set_flip_mode(obj_va, req, en60);
    }

    g_last_native_mode.store(req, std::memory_order_release);
    sync_gameplay_vblank(en60 && req == 2);
    if (req != 2) {
        sync_runtime_patches_for_fps(false, 1.0f / 30.0f);
    }

    if (fps_trace_enabled()) {
        std::printf("[ACV-FPS] %s::SetFlipMode(obj=0x%08X) req=%d -> eff=%d (fps60=%d)\n",
                    kind, obj_va, req, eff, en60 ? 1 : 0);
        std::fflush(stdout);
    }
    ctx->gpr[4] = static_cast<int64_t>(eff);
    orig(ctx);
    fps_drain_trampoline(ctx);
}

void handle_flip(ppu_context* ctx, FpsControllerTracker& tracker, uint32_t interval_off,
                 const char* kind, void (*orig)(ppu_context*), bool is_skip_flip = false)
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t cur_iv = 0u;
    int32_t  native_mode = 0;
    bool     en60 = false;
    float    live_dt = 1.0f / 30.0f;
    {
        std::lock_guard<std::mutex> lk(g_dt_est_mtx);
        live_dt = g_dt_estimator.record(now_us());
    }
    g_live_frame_dt.store(live_dt, std::memory_order_release);
    const bool valid_obj = valid_guest_ptr(obj_va);
    if (valid_obj) {
        cur_iv = vm_read32(obj_va + interval_off);
        en60 = g_60fps_active.load(std::memory_order_acquire);
        g_flip_gen.fetch_add(1ull, std::memory_order_relaxed);
        uint32_t want_iv = 0u;
        {
            std::lock_guard<std::mutex> tlk(g_tracker_mtx);
            want_iv = tracker.on_flip(obj_va, cur_iv, en60, &native_mode);
        }
        g_last_native_mode.store(native_mode, std::memory_order_release);
        sync_gameplay_vblank(en60 && (native_mode == 2));
        sync_runtime_patches_for_fps(en60 && (native_mode == 2), live_dt);
        if (want_iv != 0u && cur_iv != want_iv) {
            vm_write32(obj_va + interval_off, want_iv);
            cur_iv = want_iv;
            if (fps_trace_enabled()) {
                std::printf("[ACV-FPS] %s::Flip live-switched vblanks -> %u (obj=0x%08X native_mode=%d fps60=%d)\n",
                            kind, want_iv, obj_va, native_mode, en60 ? 1 : 0);
                std::fflush(stdout);
            }
        }
        if (is_skip_flip && fps_should_suppress_frameskip(native_mode, en60)) {
            vm_write8(obj_va + 0x2Cu, 0u);
            vm_write8(obj_va + 0x2Du, 0u);
        }
    }
    record_flip_sample(kind, native_mode, cur_iv);
    devtools_on_flip(g_fps_online_locked.load(std::memory_order_acquire),
                     fps_is_60fps_active(),
                     g_measured_fps.load(std::memory_order_acquire),
                     g_flip_gen.load(std::memory_order_relaxed));
    orig(ctx);
    fps_drain_trampoline(ctx);
    if (is_skip_flip && valid_obj && fps_should_suppress_frameskip(native_mode, en60)) {
        vm_write8(obj_va + 0x2Cu, 0u);
        vm_write8(obj_va + 0x2Du, 0u);
        ctx->gpr[3] = fps_sanitize_skip_flip_return(ctx->gpr[3], native_mode, en60);
    }
}

void hook_default_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_default_tracker, "DefaultFlip", func_0117AE68);
}

void hook_default_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_default_tracker, 0x14u, "DefaultFlip", func_0117ABE0, false);
}

void hook_skip_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_skip_tracker, "FrameSkipFlip", func_011AC518);
}

void hook_skip_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_skip_tracker, 0x10u, "FrameSkipFlip", func_011ABD60, true);
}

thread_local FpsActiveKickTracker t_active_kick;

void hook_move_ctrl_approach(ppu_context* ctx)
{
    /* AcMoveCtrl::vt[+0x80] (0x00A88120) computes denom = (*(this+0x38) * 60) / dt,
     * halving lateral approach/homing stick gain at 60 FPS. Temporarily present
     * dt = 1/30 during the call so approach gain matches vanilla 30 FPS. */
    const uint32_t mc_va = static_cast<uint32_t>(ctx->gpr[4]);
    bool patched = false;
    uint32_t saved_dt_bits = 0u;
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(mc_va)) {
        saved_dt_bits = vm_read32(mc_va + 0x1ECu);
        float dt = 0.0f;
        std::memcpy(&dt, &saved_dt_bits, sizeof(dt));
        if (std::isfinite(dt) && dt > 0.0f && dt < kDt30Threshold) {
            vm_write_f32(mc_va + 0x1ECu, 1.0f / 30.0f);
            patched = true;
        }
    }
    func_00A88120(ctx);
    fps_drain_trampoline(ctx);
    if (patched) {
        vm_write32(mc_va + 0x1ECu, saved_dt_bits);
    }
}

void hook_move_ctrl_post_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[4]);
    bool patched = false;
    uint32_t saved_drag_bits = 0u;
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(this_va)) {
        const float ay = vm_read_f32(this_va + 0x1E8u);
        const float dt = vm_read_f32(this_va + 0x1ECu);
        if (ay < 0.0f && dt > 0.0f && dt < kDt30Threshold) {
            saved_drag_bits = vm_read32(this_va + 0x1A4u);
            float c = 0.0f;
            std::memcpy(&c, &saved_drag_bits, sizeof(c));
            if (c > 0.0f) {
                const float c_eff = fps_equivalent_euler_drag_60(c, dt);
                vm_write_f32(this_va + 0x1A4u, c_eff);
                patched = true;
            }
        }
    }
    func_00A8B6F0(ctx);
    fps_drain_trampoline(ctx);
    if (patched) {
        vm_write32(this_va + 0x1A4u, saved_drag_bits);
    }
    if (vm_base && valid_guest_ptr(this_va)) {
        const float dt = vm_read_f32(this_va + 0x1ECu);
        const float vx = vm_read_f32(this_va + 0x260u);
        const float vy = vm_read_f32(this_va + 0x264u);
        const float vz = vm_read_f32(this_va + 0x268u);
        t_active_kick.on_post_update(this_va, g_flip_gen.load(std::memory_order_relaxed),
                                     dt, vx, vy, vz);
        devtools_record_move_ctrl(
            this_va,
            dt, vx, vy, vz,
            vm_read_f32(this_va + 0x1E8u),
            vm_read_f32(this_va + 0x21Cu),
            vm_read_f32(this_va + 0x284u),
            vm_read_f32(this_va + 0x1A4u),
            vm_read_f32(this_va + 0x1CCu));
    }
}

bool tae_has_event_start_in_range(uint32_t tae_in, float t_lo, float t_hi)
{
    const uint32_t tdata = vm_read32(tae_in + 0x08u);
    if (!valid_guest_ptr(tdata)) return true;
    const uint32_t gcnt = vm_read32(tdata + 0x08u);
    const uint32_t garr = vm_read32(tdata + 0x0Cu);
    if (gcnt > 64u || !valid_guest_ptr(garr)) return true;
    for (uint32_t g = 0u; g < gcnt; ++g) {
        const uint32_t ge = garr + g * 0x20u;
        const uint32_t ecnt = vm_read32(ge + 0x00u);
        const uint32_t earr = vm_read32(ge + 0x04u);
        if (ecnt > 128u || (ecnt > 0u && !valid_guest_ptr(earr))) return true;
        for (uint32_t e = 0u; e < ecnt; ++e) {
            const uint32_t ev = vm_read32(earr + e * 4u);
            if (!valid_guest_ptr(ev)) continue;
            const float t0 = vm_read_f32(ev + 0x00u);
            if (t0 >= t_lo && t0 <= t_hi) return true;
        }
    }
    return false;
}

void hook_kick_action_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const bool valid_this = (vm_base && valid_guest_ptr(this_va));
    const uint32_t pre_st = valid_this ? vm_read32(this_va + 0x10u) : 99u;
    const float    pre_el = valid_this ? vm_read_f32(this_va + 0x08u) : -1.0f;
    uint32_t tae_in = 0u;
    if (valid_this) {
        const uint32_t ac_ctx = vm_read32(this_va + 0x04u);
        if (valid_guest_ptr(ac_ctx)) {
            const uint32_t tae_wrap = vm_read32(ac_ctx + 0x08u);
            if (valid_guest_ptr(tae_wrap)) {
                const uint32_t ti = vm_read32(tae_wrap + 0x08u);
                if (valid_guest_ptr(ti)) tae_in = ti;
            }
        }
    }

    const float dt = get_live_frame_dt();
    const float deficit = (fps_is_compensating_30fps() && valid_this)
                              ? fps_kick_action_dt_deficit(dt)
                              : 0.0f;

    bool patched_dur = false;
    uint32_t saved_d1_bits = 0u;
    if (pre_st == 1u && deficit > 0.0f) {
        saved_d1_bits = vm_read32(this_va + 0x34u);
        float d1 = 0.0f;
        std::memcpy(&d1, &saved_d1_bits, 4);
        if (std::isfinite(d1) && d1 >= 0.0f) {
            vm_write_f32(this_va + 0x34u, d1 + deficit);
            patched_dur = true;
        }
    }

    func_00AC5E80(ctx);
    fps_drain_trampoline(ctx);

    if (patched_dur) {
        vm_write32(this_va + 0x34u, saved_d1_bits);
    }

    if (tae_in != 0u && deficit > 0.0f) {
        const uint32_t post_st = vm_read32(this_va + 0x10u);
        const bool is_st0_exit  = (pre_st == 0u && post_st == 1u);
        const bool is_st1_entry = (pre_st == 1u && post_st == 1u && pre_el == 0.0f);
        if (is_st0_exit || is_st1_entry) {
            const float cur_t = vm_read_f32(tae_in + 0x0Cu);
            const float add_t = fps_kick_tae_phase_nudge(cur_t, dt);
            if (add_t > 0.0f && !tae_has_event_start_in_range(tae_in, cur_t, cur_t + add_t)) {
                vm_write_f32(tae_in + 0x0Cu, cur_t + add_t);
                if (fps_trace_enabled()) {
                    static uint32_t s_kt_n = 0u;
                    if (++s_kt_n <= 40u || (s_kt_n % 30u) == 0u) {
                        std::fprintf(stderr,
                            "[acv-fps-kick-tae] #%u %s tae_t=%.3f->%.3f dt=%.4f\n",
                            s_kt_n, is_st0_exit ? "st0->1" : "st1[0]",
                            cur_t, cur_t + add_t, dt);
                    }
                }
            }
        }
    }
}

void dispatch_damage_obj_set_transform(ppu_context* ctx, void (*orig)(ppu_context*), const char* tag)
{
    const uint32_t dmg_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t xf_va  = static_cast<uint32_t>(ctx->gpr[4]);
    bool shifted = false;
    uint32_t saved_xyz[3]{};
    if (fps_is_compensating_30fps() && vm_base && valid_guest_or_stack_ptr(xf_va) && valid_guest_ptr(dmg_va)) {
        float dx = 0.0f, dy = 0.0f, dz = 0.0f;
        if (t_active_kick.query_reach(g_flip_gen.load(std::memory_order_relaxed), &dx, &dy, &dz)) {
            const uint32_t bullet_id = vm_read32(dmg_va + 0x264u);
            const float life         = vm_read_f32(dmg_va + 0x280u);
            const uint32_t mc_va     = t_active_kick.kick_mc_va;
            saved_xyz[0] = vm_read32(xf_va + 0x00u);
            saved_xyz[1] = vm_read32(xf_va + 0x04u);
            saved_xyz[2] = vm_read32(xf_va + 0x08u);
            float px = 0.0f, py = 0.0f, pz = 0.0f;
            std::memcpy(&px, &saved_xyz[0], 4);
            std::memcpy(&py, &saved_xyz[1], 4);
            std::memcpy(&pz, &saved_xyz[2], 4);
            if (valid_guest_ptr(mc_va) &&
                fps_kick_damage_obj_matches(
                    bullet_id, life,
                    px - vm_read_f32(mc_va + 0x230u),
                    py - vm_read_f32(mc_va + 0x234u),
                    pz - vm_read_f32(mc_va + 0x238u))) {
                vm_write_f32(xf_va + 0x00u, px + dx);
                vm_write_f32(xf_va + 0x04u, py + dy);
                vm_write_f32(xf_va + 0x08u, pz + dz);
                shifted = true;
                if (fps_trace_enabled()) {
                    static uint32_t s_kd_n = 0u;
                    if (++s_kd_n <= 40u || (s_kd_n % 30u) == 0u) {
                        const uint32_t vt = vm_read32(dmg_va);
                        std::fprintf(stderr,
                            "[acv-fps-kick-dmg] #%u (%s vt=0x%08X id=%u) shift=(%+.2f,%+.2f,%+.2f) dt=%.4f\n",
                            s_kd_n, tag, vt, bullet_id, dx, dy, dz, t_active_kick.kick_dt);
                    }
                }
            }
        }
    }
    orig(ctx);
    fps_drain_trampoline(ctx);
    if (shifted) {
        vm_write32(xf_va + 0x00u, saved_xyz[0]);
        vm_write32(xf_va + 0x04u, saved_xyz[1]);
        vm_write32(xf_va + 0x08u, saved_xyz[2]);
    }
}

void hook_damage_obj_set_transform(ppu_context* ctx)
{
    dispatch_damage_obj_set_transform(ctx, func_00299108, "sub");
}

void hook_damage_obj_base_set_transform(ppu_context* ctx)
{
    dispatch_damage_obj_set_transform(ctx, func_00C8CB08, "base");
}

void hook_damage_obj_update(ppu_context* ctx)
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    uint32_t prev_owner_ref = 0u;
    if (vm_base && valid_guest_ptr(obj_va)) {
        entity_safety_acv_damage_pre(obj_va, &prev_owner_ref);
        const uint64_t dmg_flags = vm_read64(obj_va + 0x298u);
        const uint32_t hit_sfx   = vm_read32(obj_va + 0x264u);
        if (fps_should_restore_prox_hit_sfx(dmg_flags, hit_sfx)) {
            vm_write64(obj_va + 0x298u, dmg_flags | kDmgFlagBulletHitSfx);
        }
    }
    if (!fps_is_compensating_30fps() || !vm_base || !valid_guest_ptr(obj_va)) {
        func_00C895E0(ctx);
        fps_drain_trampoline(ctx);
        if (prev_owner_ref != 0u) {
            entity_safety_acv_damage_post(obj_va, prev_owner_ref);
        }
        return;
    }
    const int8_t pre_delay = static_cast<int8_t>(vm_read8(obj_va + 0x29Au));
    if (pre_delay <= 0 || pre_delay >= 127) {
        func_00C895E0(ctx);
        fps_drain_trampoline(ctx);
        if (prev_owner_ref != 0u) {
            entity_safety_acv_damage_post(obj_va, prev_owner_ref);
        }
        return;
    }
    bool suppress = false;
    float prev_accum = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        suppress = g_damage_delay_tracker.should_suppress_decrement(obj_va, pre_delay, dt, true, &prev_accum);
    }
    if (suppress) {
        vm_write8(obj_va + 0x29Au, static_cast<uint8_t>(pre_delay + 1));
    }
    func_00C895E0(ctx);
    fps_drain_trampoline(ctx);
    if (prev_owner_ref != 0u) {
        entity_safety_acv_damage_post(obj_va, prev_owner_ref);
    }
    const int8_t post_delay = static_cast<int8_t>(vm_read8(obj_va + 0x29Au));
    if (suppress && post_delay == pre_delay + 1) {
        /* Early-exit path did not decrement; restore exact pre-call value & roll back accumulator. */
        vm_write8(obj_va + 0x29Au, static_cast<uint8_t>(pre_delay));
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        g_damage_delay_tracker.rollback_last(obj_va, prev_accum);
    } else if ((!suppress && post_delay <= 0) ||
               (post_delay != pre_delay && post_delay != pre_delay - 1 && post_delay != pre_delay + 1)) {
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        g_damage_delay_tracker.on_completed(obj_va);
    }
}

void pace_i32_countdown_hook(ppu_context* ctx, uint32_t field_ea, float dt, void (*orig)(ppu_context*))
{
    if (!fps_is_compensating_30fps() || !vm_base || !valid_guest_ptr(field_ea)) {
        orig(ctx);
        fps_drain_trampoline(ctx);
        return;
    }
    const int32_t pre = static_cast<int32_t>(vm_read32(field_ea));
    if (pre <= 0 || pre >= 0x7FFFFFFE) {
        orig(ctx);
        fps_drain_trampoline(ctx);
        return;
    }
    bool suppress = false;
    float prev_accum = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        suppress = g_damage_delay_tracker.should_suppress_decrement(field_ea, pre, dt, true, &prev_accum);
    }
    if (suppress) {
        vm_write32(field_ea, static_cast<uint32_t>(pre + 1));
    }
    orig(ctx);
    fps_drain_trampoline(ctx);
    const int32_t post = static_cast<int32_t>(vm_read32(field_ea));
    if (suppress && post == pre + 1) {
        vm_write32(field_ea, static_cast<uint32_t>(pre));
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        g_damage_delay_tracker.rollback_last(field_ea, prev_accum);
    } else if ((!suppress && post <= 0) ||
               (post != pre && post != pre - 1 && post != pre + 1)) {
        std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
        g_damage_delay_tracker.on_completed(field_ea);
    }
}

thread_local FpsOwChargeTracker t_ow_charge_tracker;

void hook_ow_param_rate_getter(ppu_context* ctx)
{
    const uint32_t param_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t ow_ctrl  = static_cast<uint32_t>(ctx->gpr[31]);
    const uint32_t sp       = static_cast<uint32_t>(ctx->gpr[1]);
    const float    dt       = static_cast<float>(ctx->fpr[31]);
    const bool is_ow_param  = fps_is_compensating_30fps() && vm_base &&
                              valid_guest_ptr(param_va) && valid_guest_ptr(ow_ctrl) &&
                              vm_read32(param_va) == kVtOwParam;
    func_001FDD08(ctx);
    fps_drain_trampoline(ctx);
    if (!is_ow_param) return;
    const uint32_t ow_state = vm_read32(ow_ctrl + 0x48u);
    const bool will_charge  = (vm_read32(ow_ctrl + 0x54u) != 0u) &&
                              (vm_read32(ow_ctrl + 0x34u) == 0u) &&
                              (vm_read_f32(ow_ctrl + 0x3Cu) == 0.0f);
    const int32_t cur_ap    = static_cast<int32_t>(vm_read32(ow_ctrl + 0x40u));
    const bool have_stk_ap  = valid_guest_or_stack_ptr(sp + 0x80u);
    const uint64_t stk_ap   = have_stk_ap ? vm_read64(sp + 0x80u) : 0ull;
    const float scale       = t_ow_charge_tracker.scale_for_ow_state(
        ow_ctrl, param_va, sp, ow_state, will_charge, cur_ap, have_stk_ap, stk_ap, dt, true);
    if (scale < 0.999f) {
        ctx->fpr[1] = static_cast<double>(static_cast<float>(ctx->fpr[1]) * scale);
    }
}

void hook_ac_behavior_timer_set(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg_va  = static_cast<uint32_t>(ctx->gpr[4]);
    /* func_00B7C194 writes +0xDC4 = 3 ONLY when *r4 != 0 (otherwise returns early).
     * Capture *r4 before the call so a zero-input early return never re-extends an
     * existing countdown that happened to tick down to 3. */
    const uint32_t in_val = (vm_base && valid_guest_or_stack_ptr(arg_va)) ? vm_read32(arg_va) : 0u;
    func_00B7C194(ctx);
    fps_drain_trampoline(ctx);
    if (in_val != 0u && fps_is_compensating_30fps() && vm_base && valid_guest_ptr(this_va) &&
        vm_read32(this_va + 0xDC4u) == 3u) {
        vm_write32(this_va + 0xDC4u, fps_scale_frame_count(3u, get_live_frame_dt(), true));
    }
}

void hook_enemy_weapon_trig(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    if (vm_base && valid_guest_ptr(this_va) &&
        vm_read32(this_va + 0x8u) != 0u && vm_read32(this_va + 0x14u) == 0u) {
        pace_i32_countdown_hook(ctx, this_va + 0x10u, dt, func_00BE3134);
    } else {
        func_00BE3134(ctx);
        fps_drain_trampoline(ctx);
    }
}

void hook_sub_move_ctrl_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x170u) : 0u, dt, func_00A92F9C);
}

void hook_sub_move_wrap1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x170u) : 0u, dt, func_0102FD9C);
}

void hook_sub_move_wrap2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x170u) : 0u, dt, func_0102FFC8);
}

void hook_ac_action_helper(ppu_context* ctx)
{
    /* func_00B4E098: if (sub->0x0 == 0 && sub->0x8 > 0) { sub->0x8--; sub->0x4=0; sub->0x0=1; vt[+8](); return 1; }
     * Simply pre-incrementing sub->0x8 still triggers sub->0x0=1 & vt[+8]() immediately!
     * On suppressed sub-ticks, return 0 directly so the action waits for the 30 Hz step. */
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(this_va)) {
        const uint32_t sub = vm_read32(this_va + 0x4u);
        if (valid_guest_ptr(sub) && vm_read32(sub) == 0u) {
            const uint32_t field_ea = sub + 0x8u;
            const int32_t pre = static_cast<int32_t>(vm_read32(field_ea));
            if (pre > 0) {
                bool suppress = false;
                {
                    std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
                    suppress = g_damage_delay_tracker.should_suppress_decrement(
                        field_ea, pre, get_live_frame_dt(), true);
                }
                if (suppress) {
                    ctx->gpr[3] = 0;
                    return;
                }
                func_00B4E098(ctx);
                fps_drain_trampoline(ctx);
                if (static_cast<int32_t>(vm_read32(field_ea)) <= 0) {
                    std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
                    g_damage_delay_tracker.on_completed(field_ea);
                }
                return;
            }
        }
    }
    func_00B4E098(ctx);
    fps_drain_trampoline(ctx);
}

void hook_enemy_behav_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt = static_cast<float>(ctx->fpr[1]);
    const float dt = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                         ? guest_dt : get_live_frame_dt();
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x49Cu) : 0u,
                            dt, func_00BB943C);
}

void hook_enemy_blade_update1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_00BAD7D8);
}

void hook_enemy_blade_wrap0(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_00BADBE8);
}

void hook_enemy_blade_wrap1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_0102BA48);
}

void hook_enemy_blade_wrap2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_0102BAC4);
}

void hook_enemy_blade_wrap3(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_0102BD74);
}

void hook_enemy_blade_wrap4(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4ECu) : 0u, dt, func_0102BDF0);
}

void hook_enemy_blade_update2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    const bool valid_this = vm_base && valid_guest_ptr(this_va);
    const int32_t pre_0c = valid_this ? static_cast<int32_t>(vm_read32(this_va + 0xCu))  : -1;
    const int32_t pre_14 = valid_this ? static_cast<int32_t>(vm_read32(this_va + 0x14u)) : -1;
    pace_i32_countdown_hook(ctx, valid_this ? (this_va + 0xCu) : 0u, dt, func_00C5CF18);
    /* func_00C5CF18 arms (+0x14 = 1, +0xC = 1) and immediately decrements +0xC (1 -> 0) in the
     * same tick so vanilla 30 FPS fires 1 frame (33.3 ms) later. Re-arm +0xC = 1 when >30 FPS
     * sub-ticks would otherwise fire 8.33 ms later at 120 FPS. */
    if (valid_this && fps_is_compensating_30fps() && pre_0c == 0 && pre_14 == 0 &&
        vm_read32(this_va + 0x14u) == 1u && vm_read32(this_va + 0xCu) == 0u) {
        const float eff_dt = (std::isfinite(dt) && dt > 0.0f) ? dt : get_live_frame_dt();
        bool suppress = false;
        {
            std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
            suppress = g_damage_delay_tracker.should_suppress_decrement(this_va + 0xCu, 1, eff_dt, true);
        }
        if (suppress) {
            vm_write32(this_va + 0xCu, 1u);
        }
    }
}

void bracket_cam_lerp_hook(ppu_context* ctx, void (*orig)(ppu_context*))
{
    bool entered = false;
    if (fps_is_compensating_30fps() && vm_base) {
        const float live_dt = get_live_frame_dt();
        const uint32_t want20 = f32_to_bits(fps_equivalent_lerp(0.20f, live_dt));
        const float decay90   = fps_equivalent_decay(0.90f, live_dt);
        const uint32_t want90 = f32_to_bits(decay90);
        const uint32_t want10 = f32_to_bits(1.0f - decay90);
        if (want20 != kCamLerp30Bits || want90 != kCamLerp90Bits30) {
            std::lock_guard<std::mutex> lk(g_cam_lerp_mtx);
            if (g_cam_lerp_depth == 0) {
                if (vm_read32(kAddrCamLerpConst) == kCamLerp30Bits) {
                    vm_write32(kAddrCamLerpConst, want20);
                    g_cam_lerp_patched = true;
                }
                if (vm_read32(kAddrCamLerp90Const) == kCamLerp90Bits30) {
                    vm_write32(kAddrCamLerp90Const, want90);
                    g_cam_lerp90_patched = true;
                }
                if (vm_read32(kAddrCamLerp10Const) == kCamLerp10Bits30) {
                    vm_write32(kAddrCamLerp10Const, want10);
                    g_cam_lerp10_patched = true;
                }
                if (g_cam_lerp_patched || g_cam_lerp90_patched || g_cam_lerp10_patched) {
                    g_cam_lerp_depth = 1;
                    entered = true;
                }
            } else {
                ++g_cam_lerp_depth;
                entered = true;
            }
        }
    }
    orig(ctx);
    fps_drain_trampoline(ctx);
    if (entered) {
        std::lock_guard<std::mutex> lk(g_cam_lerp_mtx);
        if (g_cam_lerp_depth > 0 && --g_cam_lerp_depth == 0) {
            if (g_cam_lerp_patched) {
                vm_write32(kAddrCamLerpConst, kCamLerp30Bits);
                g_cam_lerp_patched = false;
            }
            if (g_cam_lerp90_patched) {
                vm_write32(kAddrCamLerp90Const, kCamLerp90Bits30);
                g_cam_lerp90_patched = false;
            }
            if (g_cam_lerp10_patched) {
                vm_write32(kAddrCamLerp10Const, kCamLerp10Bits30);
                g_cam_lerp10_patched = false;
            }
        }
    }
}

void hook_cam_follow_update1(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, func_00DC9EC8); }
void hook_cam_follow_update2(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, func_00DCA0AC); }
void hook_cam_follow_update3(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, func_00DCA2FC); }
void hook_cam_ctrl_update(ppu_context* ctx)    { bracket_cam_lerp_hook(ctx, func_00A0BF80); }

void guard_blade_hitshape_substep(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg_va  = static_cast<uint32_t>(ctx->gpr[4]);
    bool bumped = false;
    float accum_pre = 0.0f;
    float dt = 0.0f;
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(this_va) && valid_guest_or_stack_ptr(arg_va) &&
        vm_read32(this_va + 0x28u) == 0u) {
        accum_pre = vm_read_f32(this_va + 0x38u);
        dt = vm_read_f32(arg_va + 0xE0u);
        float accum_bumped = accum_pre;
        if (fps_blade_substep_bump(accum_pre, dt, &accum_bumped)) {
            vm_write_f32(this_va + 0x38u, accum_bumped);
            bumped = true;
        }
    }
    orig(ctx);
    fps_drain_trampoline(ctx);
    if (bumped) {
        const float accum_post = vm_read_f32(this_va + 0x38u);
        vm_write_f32(this_va + 0x38u, fps_blade_substep_reconcile(accum_pre, dt, accum_post));
    }
}

void hook_blade_hitshape1(ppu_context* ctx) { guard_blade_hitshape_substep(ctx, func_00BB6120); }
void hook_blade_hitshape2(ppu_context* ctx) { guard_blade_hitshape_substep(ctx, func_00BB6968); }

void dispatch_net_vs_scene_update(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t scene_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt = static_cast<float>(ctx->fpr[1]);
    const float dt = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                         ? guest_dt : get_live_frame_dt();
    uint32_t rc_va = 0u;
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(scene_va) &&
        valid_guest_ptr(scene_va + kOffAcvNetVsRateCtrlPtr)) {
        const uint32_t cand = vm_read32(scene_va + kOffAcvNetVsRateCtrlPtr);
        if (valid_guest_ptr(cand)) rc_va = cand;
    }
    bool suppress_p2p_step = false;
    if (rc_va != 0u) {
        std::lock_guard<std::mutex> lk(g_net_pacer_mtx);
        suppress_p2p_step = !g_net_rate_pacer.should_step(rc_va, dt, true);
    }
    if (!suppress_p2p_step) {
        orig(ctx);
        fps_drain_trampoline(ctx);
        return;
    }
    const uint32_t saved_rate_num = vm_read32(rc_va + 0x04u);
    const uint32_t saved_accum    = vm_read32(rc_va + 0x0Cu);
    const uint32_t saved_bytes    = vm_read32(rc_va + 0x208u);
    const float    saved_timer    = vm_read_f32(rc_va + 0x210u);
    vm_write32(rc_va + 0x208u, 0u);

    orig(ctx);
    fps_drain_trampoline(ctx);

    if (vm_base && valid_guest_ptr(scene_va) &&
        vm_read32(scene_va + kOffAcvNetVsRateCtrlPtr) == rc_va) {
        const uint32_t during_bytes = vm_read32(rc_va + 0x208u);
        vm_write32(rc_va + 0x04u,  saved_rate_num);
        vm_write32(rc_va + 0x0Cu,  saved_accum);
        vm_write32(rc_va + 0x10u,  0u);
        vm_write32(rc_va + 0x208u, saved_bytes + during_bytes);
        if (std::isfinite(saved_timer)) {
            vm_write_f32(rc_va + 0x210u, std::max(1e-4f, saved_timer - dt));
        }
    }
}

void hook_net_vs_scene_thunk(ppu_context* ctx)  { dispatch_net_vs_scene_update(ctx, func_00FA5B0C); }
void hook_net_vs_scene_update(ppu_context* ctx) { dispatch_net_vs_scene_update(ctx, func_00FA5B10); }

void hook_kick_move_trace(ppu_context* ctx)
{
    /* Capture incoming AcMoveCtrl* BEFORE calling func_00A8C4D8 (which overwrites r3 with return code 1). */
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    func_00A8C4D8(ctx);
    fps_drain_trampoline(ctx);
    if (!vm_base || !valid_guest_ptr(this_va)) return;
    const float dt      = vm_read_f32(this_va + 0x1ECu);
    const float vx      = vm_read_f32(this_va + 0x260u);
    const float vy      = vm_read_f32(this_va + 0x264u);
    const float vz      = vm_read_f32(this_va + 0x268u);
    const float ay      = vm_read_f32(this_va + 0x1E8u);
    const float vcap    = vm_read_f32(this_va + 0x21Cu);
    const float gscale  = vm_read_f32(this_va + 0x284u);
    const float drag    = vm_read_f32(this_va + 0x1A4u);
    const float extra_y = vm_read_f32(this_va + 0x1CCu);
    t_active_kick.on_kick_move(this_va, g_flip_gen.load(std::memory_order_relaxed),
                               dt, vx, vy, vz);
    devtools_record_kick(this_va, dt, vx, vy, vz, ay, vcap, gscale, drag, extra_y);
    if (!fps_trace_enabled()) return;
    static uint32_t s_log_n = 0u;
    if (++s_log_n <= 120u || (s_log_n % 30u) == 0u) {
        std::fprintf(stderr,
                     "[acv-fps-kick] #%u 60=%d dt=%.4f ay=%.4f vy=%.4f cap=%.4f gscale=%.3f drag=%.4f extra_y=%.4f\n",
                     s_log_n, fps_is_60fps_active() ? 1 : 0,
                     dt, ay, vy, vcap, gscale, drag, extra_y);
    }
}

void hook_body_col_trace(ppu_context* ctx)
{
    /* func_00B01680 allocates a 0x460-byte stack frame and builds its BodyCol
     * payload at (sp_inside + 0x330), where func_00B01098 stores the km/h
     * closing velocity returned by func_00AFBE4C at +0x0C (sp_entry - 0x124). */
    const uint32_t col_va   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t sp_entry = static_cast<uint32_t>(ctx->gpr[1]);
    const bool can_probe_stk = vm_base && (sp_entry >= 0xD0000460u) && ((sp_entry & 0xFu) == 0u);
    const uint32_t vclose_ea = can_probe_stk ? (sp_entry - 0x460u + 0x33Cu) : 0u;
    uint32_t body_va = 0u;
    float vx0 = 0.0f, vy0 = 0.0f, vz0 = 0.0f;
    if (fps_is_compensating_30fps() && vm_base && valid_guest_ptr(col_va)) {
        const uint32_t b = vm_read32(col_va + 0x8u);
        if (valid_guest_ptr(b)) {
            body_va = b;
            vx0 = vm_read_f32(body_va + 0x60u);
            vy0 = vm_read_f32(body_va + 0x64u);
            vz0 = vm_read_f32(body_va + 0x68u);
        }
    }
    if (vclose_ea) {
        vm_write32(vclose_ea, 0u);
    }
    func_00B01680(ctx);
    fps_drain_trampoline(ctx);
    if (body_va != 0u) {
        const float vx1 = vm_read_f32(body_va + 0x60u);
        const float vy1 = vm_read_f32(body_va + 0x64u);
        const float vz1 = vm_read_f32(body_va + 0x68u);
        const float s = fps_bodycol_tangential_scale(vx0, vy0, vz0, vx1, vy1, vz1, get_live_frame_dt());
        if (s > 1.0001f) {
            vm_write_f32(body_va + 0x60u, vx1 * s);
            vm_write_f32(body_va + 0x64u, vy1 * s);
            vm_write_f32(body_va + 0x68u, vz1 * s);
        }
    }
    if (!vclose_ea) return;
    const float v_close = vm_read_f32(vclose_ea);
    if (std::isfinite(v_close) && v_close > 0.01f && v_close < 5000.0f) {
        devtools_record_body_col(v_close);
        if (fps_trace_enabled()) {
            std::fprintf(stderr, "[acv-fps-col] 60=%d obj=0x%08X v_close=%.2f km/h\n",
                         fps_is_60fps_active() ? 1 : 0, col_va, v_close);
        }
    }
}

} // namespace

void fps_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready) return;
    {
        std::lock_guard<std::mutex> lk(g_patch_mtx);
        sync_acv_literal_patch_eas(sku.fps);
    }
    g_acv_fps_hooks_installed.store(true, std::memory_order_release);
    ppu_register_function(kAddrDefaultFlip,        hook_default_flip);
    ppu_register_function(kAddrDefaultSetFlipMode, hook_default_set_flip_mode);
    ppu_register_function(kAddrSkipFlip,           hook_skip_flip);
    ppu_register_function(kAddrSkipSetFlipMode,    hook_skip_set_flip_mode);
    ppu_register_function(kAddrMoveCtrlApproach,   hook_move_ctrl_approach);
    ppu_register_function(kAddrMoveCtrlPostUpdate, hook_move_ctrl_post_update);
    ppu_register_function(kAddrDamageObjSetXform,     hook_damage_obj_set_transform);
    ppu_register_function(kAddrDamageObjBaseSetXform, hook_damage_obj_base_set_transform);
    ppu_register_function(kAddrDamageObjUpdate,       hook_damage_obj_update);
    ppu_register_function(kAddrOwParamRateGetter,  hook_ow_param_rate_getter);
    ppu_register_function(kAddrAcBehaviorTimerSet, hook_ac_behavior_timer_set);
    ppu_register_function(kAddrEnemyWeaponTrig,    hook_enemy_weapon_trig);
    ppu_register_function(kAddrSubMoveCtrlUpdate,  hook_sub_move_ctrl_update);
    ppu_register_function(kAddrSubMoveWrap1,       hook_sub_move_wrap1);
    ppu_register_function(kAddrSubMoveWrap2,       hook_sub_move_wrap2);
    ppu_register_function(kAddrAcActionHelper,     hook_ac_action_helper);
    ppu_register_function(kAddrEnemyBehavUpdate,   hook_enemy_behav_update);
    ppu_register_function(kAddrEnemyBladeUpdate1,  hook_enemy_blade_update1);
    ppu_register_function(kAddrEnemyBladeWrap0,    hook_enemy_blade_wrap0);
    ppu_register_function(kAddrEnemyBladeWrap1,    hook_enemy_blade_wrap1);
    ppu_register_function(kAddrEnemyBladeWrap2,    hook_enemy_blade_wrap2);
    ppu_register_function(kAddrEnemyBladeWrap3,    hook_enemy_blade_wrap3);
    ppu_register_function(kAddrEnemyBladeWrap4,    hook_enemy_blade_wrap4);
    ppu_register_function(kAddrBladeHitShape1,     hook_blade_hitshape1);
    ppu_register_function(kAddrBladeHitShape2,     hook_blade_hitshape2);
    ppu_register_function(kAddrEnemyBladeUpdate2,  hook_enemy_blade_update2);
    ppu_register_function(kAddrCamFollowUpdate1,   hook_cam_follow_update1);
    ppu_register_function(kAddrCamFollowUpdate2,   hook_cam_follow_update2);
    ppu_register_function(kAddrCamFollowUpdate3,   hook_cam_follow_update3);
    ppu_register_function(kAddrCamCtrlUpdate,      hook_cam_ctrl_update);
    ppu_register_function(kAddrMoveCtrlKickMove,   hook_kick_move_trace);
    ppu_register_function(kAddrKickActionUpdate,   hook_kick_action_update);
    ppu_register_function(kAddrBodyColEntry,       hook_body_col_trace);
    ppu_register_function(kAddrNetVsSceneThunk,    hook_net_vs_scene_thunk);
    ppu_register_function(kAddrNetVsSceneUpdate,   hook_net_vs_scene_update);
}

/* ACV_BENCH_PROF=<delay_s>,<seconds>,<file prefix>: one unattended profile session
 * (render phases per present + what each guest thread waited on). Benchmark aid. */
extern "C" {
void rsx_prof_begin(const char* prefix);
int  rsx_prof_end(char* digest, size_t cap);
struct acv_waits_ent { uint32_t tid; int32_t hle; uint32_t key; uint32_t obj; const char* name; uint64_t ticks; uint32_t n; };
extern volatile int g_waits_armed;
extern acv_waits_ent g_waits[65536];
uint64_t ppu_waits_now(void);
}
static void bench_prof_start_once()
{
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    const char* e = std::getenv("ACV_BENCH_PROF");
    if (!e || !*e) return;
    int delay = 0, secs = 0; char prefix[512] = "";
    if (std::sscanf(e, "%d,%d,%511s", &delay, &secs, prefix) != 3 || delay < 0 || secs <= 0) return;
    std::string pfx = prefix;
    std::thread([delay, secs, pfx]() {
        std::this_thread::sleep_for(std::chrono::seconds(delay));
        std::memset(static_cast<void*>(g_waits), 0, sizeof(g_waits));
        const uint64_t w0 = ppu_waits_now();
        const auto c0 = std::chrono::steady_clock::now();
        g_waits_armed = 1;
        rsx_prof_begin(pfx.c_str());
        std::this_thread::sleep_for(std::chrono::seconds(secs));
        g_waits_armed = 0;
        const double win_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        const uint64_t dw = ppu_waits_now() - w0;
        const double tms = (dw > 0 && win_ms > 0.0) ? (win_ms / static_cast<double>(dw)) : 0.0;
        char digest[256] = "";
        const int n = rsx_prof_end(digest, sizeof digest);
        std::FILE* f = std::fopen((pfx + "_waits.txt").c_str(), "w");
        if (!f) return;
        std::fprintf(f, "window %.0f ms, %d presents, %s\n", win_ms, n, digest);
        struct G { uint32_t tid; int32_t hle; uint32_t key; const char* name; double ms; uint64_t n; };
        std::vector<G> g;
        for (unsigned i = 0; i < 65536; i++) {
            const acv_waits_ent& w = g_waits[i];
            if (!w.n) continue;
            size_t k = 0;
            while (k < g.size() && (g[k].tid != w.tid || g[k].hle != w.hle || g[k].key != w.key)) k++;
            if (k == g.size()) g.push_back({w.tid, w.hle, w.key, w.name, 0.0, 0});
            g[k].ms += static_cast<double>(w.ticks) * tms; g[k].n += w.n;
        }
        std::sort(g.begin(), g.end(), [](const G& a, const G& b) { return a.ms > b.ms; });
        for (size_t i = 0; i < g.size() && i < 60; i++)
            std::fprintf(f, "tid %3u %s %08X %-34s %6.1f%%  %8.3f ms/present  %llu calls\n", g[i].tid,
                         g[i].hle ? "hle" : "sys", g[i].key, g[i].name ? g[i].name : "", 100.0 * g[i].ms / win_ms,
                         n > 0 ? g[i].ms / n : 0.0, static_cast<unsigned long long>(g[i].n));
        std::fclose(f);
    }).detach();
}

/* ACV_FRAME_LOG=<file>: one present interval (ms) per line. Benchmark aid. */
static void bench_frame_log(uint64_t t_us)
{
    static std::FILE* s_log = nullptr;
    static int s_state = 0;
    static uint64_t s_last = 0;
    static unsigned s_n = 0;
    if (s_state == 0) {
        const char* e = std::getenv("ACV_FRAME_LOG");
        s_log = (e && *e) ? std::fopen(e, "w") : nullptr;
        s_state = s_log ? 1 : -1;
    }
    if (s_state > 0) {
        if (s_last && t_us > s_last) {
            std::fprintf(s_log, "%.3f\n", static_cast<double>(t_us - s_last) * 0.001);
            if ((++s_n & 63u) == 0) std::fflush(s_log);
        }
        s_last = t_us;
    }
}

void fps_record_present_frame()
{
    const uint64_t t = now_us();
    bench_prof_start_once();
    bench_frame_log(t);
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    g_present_telemetry.record(t);
}

FpsTelemetry fps_get_telemetry()
{
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    return g_present_telemetry.snapshot();
}

static float target_snap_dt(bool enabled)
{
    if (!enabled) return 1.0f / 30.0f;
    const int mhz = fps_gameplay_target_vblank_mhz();
    if (mhz >= 90000) {
        return 1000.0f / static_cast<float>(mhz);
    }
    return 1.0f / 60.0f;
}

void fps_set_60fps(bool enabled)
{
    const bool prev = g_60fps_active.exchange(enabled, std::memory_order_acq_rel);
    if (prev != enabled) {
        const float snap_dt = target_snap_dt(enabled);
        {
            std::lock_guard<std::mutex> lk(g_dt_est_mtx);
            g_dt_estimator.snap(snap_dt);
        }
        g_live_frame_dt.store(snap_dt, std::memory_order_release);
    }
    sync_gameplay_vblank(fps_is_compensating_30fps());
    if (g_acv_fps_hooks_installed.load(std::memory_order_acquire)) {
        sync_runtime_patches_for_fps(fps_is_compensating_30fps(), get_live_frame_dt());
    }
    if (auto cb = g_title_fps_sync_cb.load(std::memory_order_acquire)) {
        cb(enabled);
    }
    if (!enabled) {
        {
            std::lock_guard<std::mutex> lk(g_damage_delay_mtx);
            g_damage_delay_tracker.reset();
        }
        {
            std::lock_guard<std::mutex> lk(g_net_pacer_mtx);
            g_net_rate_pacer.reset();
        }
    }
}

void fps_set_online_locked(bool locked)
{
    /* Tracks online session state for DevTools gating and caps online VBlank at
     * 90,000 mHz (90 FPS Online Max; 120 FPS Unstable is Offline Singleplayer only). */
    const bool prev = g_fps_online_locked.exchange(locked, std::memory_order_acq_rel);
    if (prev != locked) {
        if (fps_is_60fps_active()) {
            const float snap_dt = target_snap_dt(true);
            {
                std::lock_guard<std::mutex> lk(g_dt_est_mtx);
                g_dt_estimator.snap(snap_dt);
            }
            g_live_frame_dt.store(snap_dt, std::memory_order_release);
            if (auto cb = g_title_fps_sync_cb.load(std::memory_order_acquire)) {
                cb(true);
            }
        }
        sync_gameplay_vblank_impl(fps_is_compensating_30fps());
    }
}

bool fps_is_online_locked()
{
    return g_fps_online_locked.load(std::memory_order_acquire);
}

bool fps_is_60fps_active()
{
    return g_60fps_active.load(std::memory_order_acquire);
}

float fps_get_measured_fps()
{
    const float flip_fps = g_measured_fps.load(std::memory_order_acquire);
    if (flip_fps > 0.1f) return flip_fps;
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    const FpsTelemetry snap = g_present_telemetry.snapshot();
    return snap.valid ? snap.fps : 0.0f;
}

int32_t fps_get_native_mode()
{
    return g_last_native_mode.load(std::memory_order_acquire);
}

void fps_register_title_sync(void (*cb)(bool enabled))
{
    g_title_fps_sync_cb.store(cb, std::memory_order_release);
}

void fps_publish_title_state(float measured_fps, int32_t native_mode, float live_dt)
{
    if (measured_fps > 0.0f && std::isfinite(measured_fps)) {
        g_measured_fps.store(measured_fps, std::memory_order_release);
    }
    g_last_native_mode.store(native_mode, std::memory_order_release);
    if (std::isfinite(live_dt) && live_dt > 0.0f) {
        g_live_frame_dt.store(live_dt, std::memory_order_release);
    }
    sync_gameplay_vblank(fps_is_compensating_30fps());
}

void fps_sync_gameplay_vblank(bool gameplay_active)
{
    sync_gameplay_vblank_impl(gameplay_active);
}

void fps_set_target_vblank_mhz(int mhz)
{
    const int clamped = (mhz >= 59940 && mhz <= 240000) ? mhz : 0;
    const int prev = g_target_vblank_mhz.exchange(clamped, std::memory_order_acq_rel);
    if (prev != clamped && fps_is_60fps_active()) {
        const float snap_dt = target_snap_dt(true);
        {
            std::lock_guard<std::mutex> lk(g_dt_est_mtx);
            g_dt_estimator.snap(snap_dt);
        }
        g_live_frame_dt.store(snap_dt, std::memory_order_release);
        if (auto cb = g_title_fps_sync_cb.load(std::memory_order_acquire)) {
            cb(true);
        }
    }
    sync_gameplay_vblank_impl(fps_is_compensating_30fps());
}

int fps_get_target_vblank_mhz()
{
    return fps_gameplay_target_vblank_mhz();
}

#else /* ACV_FPS_UNIT_TEST */

void fps_install_hooks() {}
void fps_record_present_frame() {}
FpsTelemetry fps_get_telemetry() { return FpsTelemetry{}; }
void fps_set_60fps(bool) {}
void fps_set_target_vblank_mhz(int) {}
int  fps_get_target_vblank_mhz() { return 0; }
void fps_sync_gameplay_vblank(bool) {}
void fps_set_online_locked(bool) {}
bool fps_is_online_locked() { return false; }
bool fps_is_60fps_active() { return false; }
float fps_get_measured_fps() { return 0.0f; }
int32_t fps_get_native_mode() { return 0; }
void fps_register_title_sync(void (*)(bool)) {}
void fps_publish_title_state(float, int32_t, float) {}

#endif /* ACV_FPS_UNIT_TEST */

} // namespace acv
