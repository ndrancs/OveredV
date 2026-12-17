/*
 * Standalone unit tests for port/acv_fps.cpp pure flip-mode remapping & multi-instance
 * controller tracker (compile with -DACV_FPS_UNIT_TEST).
 */
#include "acv_fps.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>

int main()
{
    std::printf("=== acv_fps unit tests ===\n");

    /* With 60 FPS OFF, every flip mode passes through untouched. */
    assert(acv::fps_remap_flip_mode(1, false) == 1);
    assert(acv::fps_remap_flip_mode(2, false) == 2);
    assert(acv::fps_remap_flip_mode(3, false) == 3);
    assert(acv::fps_remap_flip_mode(4, false) == 4);
    assert(acv::fps_remap_flip_mode(5, false) == 5);

    /* With 60 FPS ON, ONLY native 30 FPS (mode 2) remaps to 60 FPS (mode 1). */
    assert(acv::fps_remap_flip_mode(1, true) == 1);
    assert(acv::fps_remap_flip_mode(2, true) == 1);
    assert(acv::fps_remap_flip_mode(3, true) == 3);
    assert(acv::fps_remap_flip_mode(4, true) == 4);
    assert(acv::fps_remap_flip_mode(5, true) == 5);

    /* Live Flip() interval override only touches native mode 2 (30 FPS) controllers. */
    assert(acv::fps_effective_vblank_interval(2, true)  == 1u);
    assert(acv::fps_effective_vblank_interval(2, false) == 2u);
    assert(acv::fps_effective_vblank_interval(1, true)  == 0u);
    assert(acv::fps_effective_vblank_interval(1, false) == 0u);
    assert(acv::fps_effective_vblank_interval(0, true)  == 0u);
    assert(acv::fps_effective_vblank_interval(3, true)  == 0u);

    /* Codex Round 5 P1 regression: multiple controller instances (A & B) must preserve
     * each instance's original native cadence so disabling 60 FPS restores A back to 2! */
    {
        acv::FpsControllerTracker tr{};
        const uint32_t ctrlA = 0x021334E4u;
        const uint32_t ctrlB = 0x02133600u;
        /* Override A from 2 -> 1 */
        assert(tr.on_set_flip_mode(ctrlA, 2, true) == 1);
        /* Override B from 2 -> 1 */
        assert(tr.on_set_flip_mode(ctrlB, 2, true) == 1);
        /* Now disable 60 FPS live and flip A while A's guest memory still reads 1:
         * tracker MUST still remember A's native mode was 2 and return 2 to restore it! */
        int32_t natA = 0;
        assert(tr.on_flip(ctrlA, 1u, false, &natA) == 2u);
        assert(natA == 2);
        int32_t natB = 0;
        assert(tr.on_flip(ctrlB, 1u, false, &natB) == 2u);
        assert(natB == 2);
        /* Native 60 FPS instance C (mode 1) must stay un-overridden (returns 0). */
        const uint32_t ctrlC = 0x02133700u;
        assert(tr.on_set_flip_mode(ctrlC, 1, true) == 1);
        int32_t natC = 0;
        assert(tr.on_flip(ctrlC, 1u, false, &natC) == 0u);
        assert(natC == 1);
    }

    /* Multi-level performance monitor telemetry tracker (rolling FPS, 1% low, graph history). */
    {
        acv::FpsTelemetryTracker tel{};
        assert(!tel.snapshot().valid);

        /* First timestamp establishes baseline only. */
        uint64_t t = 1000000ull;
        tel.record(t);
        assert(!tel.snapshot().valid);

        /* 100 steady 60 FPS frames (16.667 ms each) */
        for (int i = 0; i < 100; ++i) {
            t += 16667ull;
            tel.record(t);
        }
        auto s = tel.snapshot();
        assert(s.valid);
        assert(s.fps > 59.5f && s.fps < 60.5f);
        assert(s.fps_1pct_low > 59.5f && s.fps_1pct_low < 60.5f);
        assert(s.frametime_ms > 16.5f && s.frametime_ms < 16.8f);
        assert(s.history_count == acv::FpsTelemetry::kGraphSamples);
        assert(s.frametime_max_ms > 16.5f && s.frametime_max_ms < 16.8f);

        /* Inject one 50 ms stutter frame -> 1% low drops to ~20 FPS, max tracks 50 ms,
         * latest graph entry is 50 ms while oldest remains 16.67 ms. */
        t += 50000ull;
        tel.record(t);
        auto s2 = tel.snapshot();
        assert(s2.valid);
        assert(s2.fps_1pct_low > 19.5f && s2.fps_1pct_low < 20.5f);
        assert(s2.frametime_max_ms > 49.5f && s2.frametime_max_ms < 50.5f);
        assert(s2.history_ms[s2.history_count - 1] > 49.5f);
        assert(s2.history_ms[0] < 17.0f);

        /* Multi-second pause (>2s) must NOT pollute 1% low or max frametime. */
        t += 5000000ull;
        tel.record(t);
        auto s3 = tel.snapshot();
        assert(s3.frametime_max_ms < 51.0f);
        assert(s3.fps_1pct_low > 19.5f);

        /* Backward timestamp is safely ignored without crashing or negative dt. */
        tel.record(t - 10000ull);
        auto s4 = tel.snapshot();
        assert(s4.valid && s4.frametime_ms > 0.0f);

        tel.reset();
        assert(!tel.snapshot().valid);
    }

    /* 60 FPS vertical air-drag parity: 2 steps at 60 FPS must match 1 step at 30 FPS. */
    {
        const float dt30 = 1.0f / 30.0f;
        const float dt60 = 1.0f / 60.0f;
        assert(std::fabs(acv::fps_equivalent_euler_drag_60(0.0f, dt60)) < 1e-6f);
        assert(std::fabs(acv::fps_equivalent_euler_drag_60(0.25f, dt30) - 0.25f) < 1e-6f);

        static constexpr float kDrags[] = { 0.05f, 0.15f, 0.25f, 0.40f, 0.49f };
        for (float c : kDrags) {
            const float c60 = acv::fps_equivalent_euler_drag_60(c, dt60);
            const float retain30 = std::max(0.0f, 1.0f - 2.0f * c);
            const float step60   = std::max(0.0f, 1.0f - c60 * dt60 * 60.0f);
            const float retain60 = step60 * step60;
            assert(std::fabs(retain60 - retain30) < 1e-4f);
            assert(c60 > c);
        }
        /* Strong drag (c >= 0.5 kills vy in 1 frame at 30 FPS) clamps c_eff to 1.0. */
        assert(std::fabs(acv::fps_equivalent_euler_drag_60(0.50f, dt60) - 1.0f) < 1e-5f);
        assert(std::fabs(acv::fps_equivalent_euler_drag_60(0.80f, dt60) - 1.0f) < 1e-5f);
    }

    /* DamageObj 2-frame activation delay pacer: 66.7ms (4 ticks) at 60 FPS vs 2 ticks at 30 FPS. */
    {
        acv::FpsDamageDelayTracker dt{};
        const uint32_t dmg_va = 0x41234560u;
        const float dt60 = 1.0f / 60.0f;
        const float dt30 = 1.0f / 30.0f;

        /* At 30 FPS (or 60 FPS off / online-locked), never suppresses. */
        assert(!dt.should_suppress_decrement(dmg_va, 2, dt30, true));
        assert(!dt.should_suppress_decrement(dmg_va, 2, dt60, false));

        /* At 60 FPS with initial delay=2, should arm on tick 4 (66.7ms). */
        int8_t delay = 2;
        int arm_tick = 0;
        for (int tick = 1; tick <= 8; ++tick) {
            const bool sup = dt.should_suppress_decrement(dmg_va, delay, dt60, true);
            if (!sup) {
                --delay;
                if (delay <= 0) {
                    dt.on_completed(dmg_va);
                    arm_tick = tick;
                    break;
                }
            }
        }
        assert(arm_tick == 4);
        assert(delay == 0);

        /* Table saturation (200 distinct objects) must never crash or corrupt. */
        for (uint32_t i = 0; i < 200u; ++i) {
            (void)dt.should_suppress_decrement(0x42000000u + i * 0x100u, 2, dt60, true);
        }
        dt.reset();
    }

    /* 60 Hz equivalent multiplicative decay (OW charge decay 0.8f, enemy drag, recoil damp). */
    {
        const float r60 = acv::fps_equivalent_decay_60(0.80f);
        assert(std::fabs(r60 * r60 - 0.80f) < 1e-5f);
        assert(std::fabs(r60 - 0.8944272f) < 1e-5f);
        assert(std::fabs((1.0f - acv::fps_equivalent_decay_60(0.99f)) - 0.005012563f) < 1e-6f);
        assert(std::fabs((1.0f - acv::fps_equivalent_decay_60(0.97f)) - 0.015114220f) < 1e-6f);
        assert(std::fabs((1.0f - acv::fps_equivalent_decay_60(0.65f)) - 0.1937742f) < 1e-6f);
        assert(std::fabs((1.0f - acv::fps_equivalent_decay_60(0.80f)) - 0.10557281f) < 1e-6f);
    }

    /* Zero-desync Overed Weapon per-tick charge call tracker (AP drain vs un-dt'd charge add). */
    {
        acv::FpsOwChargeTracker ow{};
        const uint32_t ctrl = 0x31001000u, param = 0x31002000u, sp = 0xD001F400u;
        const float dt60 = 1.0f / 60.0f;

        /* Frame 1 (not charging): only Call 1 fires -> scale 1.0f (AP drain untouched). */
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 10ull, dt60, true) - 1.0f) < 1e-6f);

        /* Frame 2 (charging): Call 1 returns 1.0f, Call 2 (same flip_gen+sp) returns 0.5f!
         * Note: Frame 1's unmatched single call MUST NOT desync Frame 2! */
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 11ull, dt60, true) - 1.0f) < 1e-6f);
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 11ull, dt60, true) - 0.5f) < 1e-4f);

        /* 30 FPS or 60 FPS disabled always returns 1.0f. */
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 12ull, 1.0f / 30.0f, true) - 1.0f) < 1e-6f);
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 12ull, dt60, false) - 1.0f) < 1e-6f);

        /* 120 FPS (dt = 1/120) must scale to 0.25, and 240 FPS to 0.125 (not clamped at 0.25!). */
        const float dt120 = 1.0f / 120.0f;
        const float dt240 = 1.0f / 240.0f;
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 13ull, dt120, true) - 1.0f) < 1e-6f);
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 13ull, dt120, true) - 0.25f) < 1e-4f);
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 14ull, dt240, true) - 1.0f) < 1e-6f);
        assert(std::fabs(ow.scale_for_call(ctrl, param, sp, 14ull, dt240, true) - 0.125f) < 1e-4f);
        ow.reset();
    }

    /* Slice 4B: Variable-FPS continuity (no 35 FPS cliff!), 45/60/120 FPS parity, rollback & dt estimator. */
    {
        const float dt32  = 1.0f / 32.0f;
        const float dt45  = 1.0f / 45.0f;
        const float dt60  = 1.0f / 60.0f;
        const float dt120 = 1.0f / 120.0f;

        /* Vertical Euler drag: smooth continuity at 32 FPS and exact 4-step parity at 120 FPS! */
        const float c32 = acv::fps_equivalent_euler_drag_60(0.25f, dt32);
        assert(c32 > 0.25f && c32 < 0.27f);
        for (float c : { 0.05f, 0.15f, 0.25f, 0.35f }) {
            const float c120 = acv::fps_equivalent_euler_drag_60(c, dt120);
            const float retain30 = 1.0f - 2.0f * c;
            const float step120  = 1.0f - c120 * dt120 * 60.0f;
            const float retain120 = step120 * step120 * step120 * step120;
            assert(std::fabs(retain120 - retain30) < 1e-4f);
        }

        /* Variable-FPS multiplicative decay & lerp (30 / 45 / 60 / 120 FPS). */
        const float r120 = acv::fps_equivalent_decay(0.80f, dt120);
        assert(std::fabs(r120 * r120 * r120 * r120 - 0.80f) < 1e-5f);
        const float l60  = acv::fps_equivalent_lerp(0.20f, dt60);
        const float l120 = acv::fps_equivalent_lerp(0.20f, dt120);
        assert(std::fabs(l60 - 0.10557281f) < 1e-5f);
        assert(std::fabs(std::pow(1.0f - l120, 4.0f) - 0.80f) < 1e-5f);
        assert(std::fabs(acv::fps_equivalent_lerp(0.20f, 1.0f / 30.0f) - 0.20f) < 1e-6f);

        /* Integer frame-count scaling (3 frames @ 30 Hz = 100 ms). */
        assert(acv::fps_scale_frame_count(3u, 1.0f / 30.0f, true)  == 3u);
        assert(acv::fps_scale_frame_count(3u, dt60,         true)  == 6u);
        assert(acv::fps_scale_frame_count(3u, dt120,        true)  == 12u);
        assert(acv::fps_scale_frame_count(3u, dt45,         true)  == 5u);
        assert(acv::fps_scale_frame_count(3u, dt60,         false) == 3u);

        /* FpsDamageDelayTracker: 120 FPS (delay=2 arms on tick 8 = 66.7ms), 32 FPS no cliff,
         * and rollback_last prevents early-exit ticks from drifting phase! */
        acv::FpsDamageDelayTracker dt{};
        const uint32_t obj120 = 0x43000010u;
        int32_t delay = 2;
        int arm_tick = 0;
        for (int tick = 1; tick <= 12; ++tick) {
            if (!dt.should_suppress_decrement(obj120, delay, dt120, true)) {
                if (--delay <= 0) {
                    dt.on_completed(obj120);
                    arm_tick = tick;
                    break;
                }
            }
        }
        assert(arm_tick == 8);

        /* 32 FPS (was broken by old 35 FPS cliff): first tick MUST suppress (accum = 30/32 = 0.9375 < 1). */
        const uint32_t obj32 = 0x43000020u;
        assert(dt.should_suppress_decrement(obj32, 2, dt32, true));
        assert(!dt.should_suppress_decrement(obj32, 2, dt32, true));

        /* Early-exit rollback: repeating suppressed ticks with rollback keeps accum pinned at 0! */
        const uint32_t obj_rb = 0x43000030u;
        for (int i = 0; i < 5; ++i) {
            float prev_acc = -1.0f;
            const bool sup = dt.should_suppress_decrement(obj_rb, 2, dt60, true, &prev_acc);
            assert(sup);
            assert(std::fabs(prev_acc) < 1e-6f);
            dt.rollback_last(obj_rb, prev_acc);
        }
        /* Next genuine tick still suppresses (accum -> 0.5), then tick after decrements (accum -> 1.0)! */
        assert(dt.should_suppress_decrement(obj_rb, 2, dt60, true));
        assert(!dt.should_suppress_decrement(obj_rb, 2, dt60, true));

        /* 512-object capacity stress test. */
        for (uint32_t i = 0; i < 550u; ++i) {
            (void)dt.should_suppress_decrement(0x44000000u + i * 0x10u, 3, dt60, true);
        }
        dt.reset();

        /* FpsDtEstimator: converges to 1/60, rejects >250ms pause, clamps extreme dt. */
        acv::FpsDtEstimator est{};
        uint64_t t = 1000000ull;
        est.record(t);
        for (int i = 0; i < 20; ++i) {
            t += 16667ull;
            est.record(t);
        }
        assert(std::fabs(est.smooth_dt - dt60) < 1e-4f);
        /* 1-second pause must be ignored! */
        t += 1000000ull;
        const float after_pause = est.record(t);
        assert(std::fabs(after_pause - dt60) < 1e-4f);
        /* Snap immediately jumps to target dt. */
        est.snap(dt120);
        assert(std::fabs(est.smooth_dt - dt120) < 1e-6f);
        est.reset();
        assert(std::fabs(est.smooth_dt - (1.0f / 30.0f)) < 1e-6f);
    }

    std::printf("ALL acv_fps TESTS PASSED\n");
    return 0;
}
