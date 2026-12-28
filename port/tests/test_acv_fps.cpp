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
        /* Strong drag (c >= 0.50f, e.g. medium biped c = 0.70f): in guest VerticalIntegrate
         * (ACV 0x00A847C8 / ACVD 0x00A8B768), drag = c * |vy| * dt * 60.0f is ONLY subtracted
         * when strict (drag < |vy|); at 30 FPS (dt*60 = 2.0), drag >= |vy| skips drag completely
         * (100% vy retained). c_eff MUST be 0.0f across all >30 FPS rates so downward Boost
         * Charge kicks into low-profile tanks never have vy wiped by float jitter! */
        const float kRates[] = { 31.0f, 45.0f, 59.0f, 59.94f, 60.0f, 60.01f, 60.5f, 120.0f, 240.0f };
        for (float fps : kRates) {
            const float dt = 1.0f / fps;
            for (float c : { 0.50f, 0.70f, 0.80f, 1.0f }) {
                const float c_eff = acv::fps_equivalent_euler_drag_60(c, dt);
                assert(std::fabs(c_eff) < 1e-7f);
                /* Exact guest VerticalIntegrate strict-< guard simulation on downward dive vy = -0.25f */
                float vy = -0.25f;
                const float drag = c_eff * std::fabs(vy) * dt * 60.0f;
                if (vy < 0.0f && -drag > vy) vy += drag;
                assert(vy == -0.25f);
            }
        }
        /* Sanity check vanilla 30 FPS skip guard matches our simulated 100% retention */
        {
            float vy = -0.25f;
            const float c_eff = acv::fps_equivalent_euler_drag_60(0.70f, dt30);
            const float drag = c_eff * std::fabs(vy) * dt30 * 60.0f;
            if (vy < 0.0f && -drag > vy) vy += drag;
            assert(vy == -0.25f);
        }
    }

    /* BladeBehavior swept-capsule HitShape 1/60s substepper dropout guard (ACV & ACVD). */
    {
        constexpr float kStep60 = 1.0f / 60.0f;
        float bumped = 0.0f;
        /* At 30 FPS or 59.94 FPS (dt > 1/60 + margin), no bump needed: n >= 1 naturally. */
        assert(!acv::fps_blade_substep_bump(0.0f, 1.0f / 30.0f, &bumped));
        assert(!acv::fps_blade_substep_bump(0.0f, 1.0f / 59.94f, &bumped));
        /* At 60.0, 60.5, 120.0, 240.0 FPS with accum = 0, bump guarantees n == 1 (never 0 or 2). */
        for (float fps : { 60.0f, 60.5f, 120.0f, 240.0f }) {
            const float dt = 1.0f / fps;
            float accum = 0.0f;
            for (int tick = 0; tick < 8; ++tick) {
                const float pre = accum;
                bool did_bump = acv::fps_blade_substep_bump(pre, dt, &bumped);
                assert(did_bump);
                accum = bumped;
                /* Exact guest float32 substep math (func_00BB5910 / func_00B9E8CC) */
                accum = accum + dt;
                const int n = static_cast<int>(accum / kStep60);
                assert(n == 1);
                accum = accum - static_cast<float>(n) * kStep60;
                accum = acv::fps_blade_substep_reconcile(pre, dt, accum);
                assert(accum == 0.0f);
            }
        }
        /* Early-exit rollback path (e.g. func_00C91AB8 returned 0 before n-loop):
         * guest leaves accum = bumped + dt >= kStep60, reconcile restores exact (pre + dt). */
        {
            const float pre = 0.002f;
            const float dt  = 1.0f / 120.0f;
            assert(acv::fps_blade_substep_bump(pre, dt, &bumped));
            const float early_post = bumped + dt;
            const float restored = acv::fps_blade_substep_reconcile(pre, dt, early_post);
            assert(std::fabs(restored - (pre + dt)) < 1e-6f);
        }
    }

    /* AcBodyColListener tangential contact-braking parity (ACV 0x00B01680 / ACVD 0x00AF68D0). */
    {
        /* Oblique graze against wall normal (-1, 0, 0): v0 = (10, 0, 10) -> v_t = (0, 0, 10).
         * With 50% braking per tick, 2 ticks at 60 FPS and 4 ticks at 120 FPS must both
         * match 1 tick at 30 FPS (vz = 5.0), and never exceed pre-contact tangential speed. */
        const float dt60  = 1.0f / 60.0f;
        const float dt120 = 1.0f / 120.0f;
        assert(std::fabs(acv::fps_bodycol_tangential_scale(10.0f, 0.0f, 10.0f, 0.0f, 0.0f, 5.0f, 1.0f / 30.0f) - 1.0f) < 1e-6f);
        /* Pure normal projection with 0% braking (v1 = (0,0,10)) -> scale == 1.0 */
        assert(std::fabs(acv::fps_bodycol_tangential_scale(10.0f, 0.0f, 10.0f, 0.0f, 0.0f, 10.0f, dt60) - 1.0f) < 1e-6f);
        /* Reversal/bounce -> scale == 1.0 */
        assert(std::fabs(acv::fps_bodycol_tangential_scale(0.0f, 0.0f, 10.0f, 0.0f, 0.0f, -5.0f, dt60) - 1.0f) < 1e-6f);
        /* 2 ticks at 60 FPS match 1 tick at 30 FPS */
        float vx = 10.0f, vy = 0.0f, vz = 10.0f;
        for (int i = 0; i < 2; ++i) {
            float nx = 0.0f, ny = 0.0f, nz = vz * 0.5f;
            float s = acv::fps_bodycol_tangential_scale(vx, vy, vz, nx, ny, nz, dt60);
            assert(s > 1.4f && s < 1.43f);
            vx = nx * s; vy = ny * s; vz = nz * s;
            assert(std::fabs(vx) < 1e-6f); /* normal stays zero */
        }
        assert(std::fabs(vz - 5.0f) < 1e-4f);
        /* 4 ticks at 120 FPS match 1 tick at 30 FPS */
        vx = 10.0f; vy = 0.0f; vz = 10.0f;
        for (int i = 0; i < 4; ++i) {
            float nx = 0.0f, ny = 0.0f, nz = vz * 0.5f;
            float s = acv::fps_bodycol_tangential_scale(vx, vy, vz, nx, ny, nz, dt120);
            vx = nx * s; vy = ny * s; vz = nz * s;
        }
        assert(std::fabs(vz - 5.0f) < 1e-4f);
    }

    /* Boost Charge (Kick) single-frame BodyCol penetration reach parity (ACV & ACVD). */
    {
        float dx = 0.0f, dy = 0.0f, dz = 0.0f;
        const float v100_60 = 100.0f / 60.0f; /* 100 m/s in per-1/60s units */
        /* 30 FPS -> no compensation */
        assert(!acv::fps_kick_reach_compensation(0.0f, 0.0f, v100_60, 1.0f / 30.0f, &dx, &dy, &dz));
        /* Slow speed (< 10 m/s) -> no compensation */
        assert(!acv::fps_kick_reach_compensation(0.0f, 0.0f, 5.0f / 60.0f, 1.0f / 60.0f, &dx, &dy, &dz));
        /* 60 FPS @ 100 m/s -> +1.6667 m (restoring 1.67 + 1.67 = 3.33 m = 30 FPS reach) */
        assert(acv::fps_kick_reach_compensation(0.0f, 0.0f, v100_60, 1.0f / 60.0f, &dx, &dy, &dz));
        assert(std::fabs(dz - (100.0f / 60.0f)) < 1e-3f && std::fabs(dx) < 1e-6f);
        /* 120 FPS @ 100 m/s -> +2.50 m (0.833 + 2.500 = 3.333 m = 30 FPS reach) */
        assert(acv::fps_kick_reach_compensation(0.0f, 0.0f, v100_60, 1.0f / 120.0f, &dx, &dy, &dz));
        assert(std::fabs(dz - 2.5f) < 1e-3f);

        /* High-speed 150 m/s (540 km/h) kick reach invariance:
         * 150 * dt + dz MUST equal 5.00 m across 30, 60, 90, 120, and 240 FPS! */
        const float v150_60 = 150.0f / 60.0f;
        for (float fps : { 45.0f, 60.0f, 90.0f, 120.0f, 240.0f }) {
            const float dt = 1.0f / fps;
            assert(acv::fps_kick_reach_compensation(0.0f, 0.0f, v150_60, dt, &dx, &dy, &dz));
            const float total_reach = 150.0f * dt + dz;
            assert(std::fabs(total_reach - 5.00f) < 1e-3f);
        }

        /* ActiveKickTracker: pairs KickMove <-> PostUpdate -> DamageObj::SetTransform on same AC,
         * survives async DrawThread flip_gen increments, works in either KickMove/PostUpdate order,
         * retains pre-contact velocity when Tank BodyCol stops AC mid-kick, and rejects other ACs. */
        acv::FpsActiveKickTracker kt{};
        kt.on_kick_move(0x31001000u, 100ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        /* Works even BEFORE PostUpdate runs (or if PostUpdate ran before KickMove) */
        assert(kt.query_reach(100ull, &dx, &dy, &dz));
        /* Survives DrawThread incrementing flip_gen mid-frame (100 -> 101) */
        assert(kt.query_reach(101ull, &dx, &dy, &dz));
        kt.on_post_update(0x31001000u, 101ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        assert(kt.query_reach(101ull, &dx, &dy, &dz));
        assert(std::fabs(dz - (100.0f / 60.0f)) < 1e-3f);
        /* Sustained contact tick 101: BodyCol zeroed live velocity, KickMove still active -> retains reach */
        kt.on_kick_move(0x31001000u, 101ull, 1.0f / 60.0f, 0.0f, 0.0f, 0.05f);
        kt.on_post_update(0x31001000u, 101ull, 1.0f / 60.0f, 0.0f, 0.0f, 0.05f);
        assert(kt.query_reach(101ull, &dx, &dy, &dz));
        assert(std::fabs(dz - (100.0f / 60.0f)) < 1e-3f);
        /* Other AC runs PostUpdate on tick 101 -> must NOT borrow kicking AC's reach! */
        kt.on_post_update(0x31002000u, 101ull, 1.0f / 60.0f, 0.0f, 0.0f, 0.0f);
        assert(!kt.query_reach(101ull, &dx, &dy, &dz));
        /* Next tick without KickMove -> expires immediately on PostUpdate */
        kt.on_kick_move(0x31001000u, 102ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        kt.on_post_update(0x31001000u, 102ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        assert(kt.query_reach(102ull, &dx, &dy, &dz));
        kt.on_post_update(0x31001000u, 103ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        assert(!kt.query_reach(103ull, &dx, &dy, &dz));
        /* Stale flip_gen (> kMaxFlipGenLag flips without update) also expires */
        kt.on_kick_move(0x31001000u, 104ull, 1.0f / 60.0f, 0.0f, 0.0f, v100_60);
        assert(kt.query_reach(110ull, &dx, &dy, &dz));  /* 120 Hz DrawThread 6-flip lead survives */
        assert(!kt.query_reach(114ull, &dx, &dy, &dz)); /* >8 flips expires cleanly */

        /* 120 FPS sustained Tank BodyCol contact: holds full pre-contact reach across 12 ticks (100 ms)! */
        kt.reset();
        kt.on_kick_move(0x31001000u, 200ull, 1.0f / 120.0f, 0.0f, 0.0f, v150_60);
        kt.on_post_update(0x31001000u, 200ull, 1.0f / 120.0f, 0.0f, 0.0f, v150_60);
        for (int tick = 1; tick <= 11; ++tick) {
            kt.on_kick_move(0x31001000u, 200ull + static_cast<uint64_t>(tick), 1.0f / 120.0f, 0.0f, 0.0f, 0.02f);
            kt.on_post_update(0x31001000u, 200ull + static_cast<uint64_t>(tick), 1.0f / 120.0f, 0.0f, 0.0f, 0.02f);
            assert(kt.query_reach(200ull + static_cast<uint64_t>(tick), &dx, &dy, &dz));
            assert(std::fabs((150.0f / 120.0f + dz) - 5.00f) < 1e-3f);
        }
    }

    /* KickAction TAE ID 15 [40.0..46.0] phase/exit parity + Kick DamageObj filter (ACV & ACVD). */
    {
        const float dt30  = 1.0f / 30.0f;
        const float dt45  = 1.0f / 45.0f;
        const float dt60  = 1.0f / 60.0f;
        const float dt120 = 1.0f / 120.0f;
        const float dt240 = 1.0f / 240.0f;

        /* Deficit helper: 0 at <=30 FPS / invalid dt; exact (1/30 - clamp(dt, 1/240, 1/30)) above 30 FPS. */
        assert(acv::fps_kick_action_dt_deficit(dt30) == 0.0f);
        assert(acv::fps_kick_action_dt_deficit(1.0f / 20.0f) == 0.0f);
        assert(acv::fps_kick_action_dt_deficit(0.0f) == 0.0f);
        assert(acv::fps_kick_action_dt_deficit(-0.01f) == 0.0f);
        assert(acv::fps_kick_action_dt_deficit(std::nanf("")) == 0.0f);
        assert(std::fabs(acv::fps_kick_action_dt_deficit(dt60)  - (dt30 - dt60))  < 1e-6f);
        assert(std::fabs(acv::fps_kick_action_dt_deficit(dt120) - (dt30 - dt120)) < 1e-6f);
        assert(std::fabs(acv::fps_kick_action_dt_deficit(dt240) - (dt30 - dt240)) < 1e-6f);
        assert(std::fabs(acv::fps_kick_action_dt_deficit(1.0f / 1000.0f) - (dt30 - dt240)) < 1e-6f);

        /* TAE phase nudge helper: +1.0 frame at 60 FPS, +1.5 at 120 FPS, 0 at 30 FPS or negative/NaN tae_t. */
        assert(acv::fps_kick_tae_phase_nudge(1.0f, dt30) == 0.0f);
        assert(acv::fps_kick_tae_phase_nudge(-1.0f, dt60) == 0.0f);
        assert(acv::fps_kick_tae_phase_nudge(std::nanf(""), dt60) == 0.0f);
        assert(std::fabs(acv::fps_kick_tae_phase_nudge(1.0f, dt60)  - 1.0f) < 1e-5f);
        assert(std::fabs(acv::fps_kick_tae_phase_nudge(1.0f, dt120) - 1.5f) < 1e-5f);

        /* Kick DamageObj ownership/proximity filter: accepts melee/kick DamageObj (id=99000, life=0.5s, 5.2m),
         * rejects enemy cannon shells (life=6.5s), distant objects (>=20m), zero id, expired life, and NaNs. */
        assert(acv::fps_kick_damage_obj_matches(99000u, 0.50f, 3.0f, 0.2f, 4.2f));
        assert(!acv::fps_kick_damage_obj_matches(0u,     0.50f, 3.0f, 0.2f, 4.2f));
        assert(!acv::fps_kick_damage_obj_matches(6020u,  6.50f, 3.0f, 0.2f, 4.2f));
        assert(!acv::fps_kick_damage_obj_matches(99000u, 0.00f, 3.0f, 0.2f, 4.2f));
        assert(!acv::fps_kick_damage_obj_matches(99000u, 1.01f, 3.0f, 0.2f, 4.2f));
        assert(!acv::fps_kick_damage_obj_matches(99000u, 0.50f, 20.0f, 0.0f, 0.0f));
        assert(!acv::fps_kick_damage_obj_matches(99000u, std::nanf(""), 1.0f, 0.0f, 0.0f));
        assert(!acv::fps_kick_damage_obj_matches(99000u, 0.50f, std::nanf(""), 0.0f, 0.0f));

        /* Full deterministic KickAction + TAE ID 15 [40.0..46.0] Medium Biped tick simulation:
         * Mirrors AcActionMgr::Update order: (1) TAE tick, (2) KickAction::Update, (3) exit destroys DamageObj.
         * Medium biped parameters dumped live: startup=0, min_dur=3/60 (0.050s), max_dur=35/60 (0.5833s),
         * total dur=38/60 (0.633333s), TAE #00 start=40.0, end=46.0. */
        struct KickSimResult {
            int   active_dmg_ticks = 0;
            float active_dmg_sec   = 0.0f;
            float exit_time_sec    = 0.0f;
            bool  tae_fired        = false;
        };
        auto run_kick_sim = [](float dt, bool compensate, float tae_ev_start) -> KickSimResult {
            constexpr float kMinDur = 3.0f / 60.0f;
            constexpr float kMaxDur = 35.0f / 60.0f;
            int   state   = 0;
            float el      = 0.0f;
            float tae_t   = 0.0f;
            float sim_t   = 0.0f;
            bool  dmg_on  = false;
            KickSimResult res{};

            for (int tick = 0; tick < 300; ++tick) {
                /* 1. TAE update (func_00B420A0 / func_00B53C9C): fires when crossing start_t */
                const float prev_tae = tae_t;
                tae_t += dt * 60.0f;
                if (prev_tae < tae_ev_start && tae_t >= tae_ev_start) {
                    res.tae_fired = true;
                    dmg_on = true;
                }

                /* 2. KickAction::Update (ACV 0x00AC5E80 / ACVD 0x00AC06E0) + our hook */
                const int   pre_st = state;
                const float pre_el = el;
                const float deficit = compensate ? acv::fps_kick_action_dt_deficit(dt) : 0.0f;
                const float eff_max_dur = (pre_st == 1) ? (kMaxDur + deficit) : kMaxDur;
                bool exit_action = false;

                if (state == 0) {
                    /* startup == 0 <= el: transition to State 1, reset el=0, early return! */
                    state = 1;
                    el    = 0.0f;
                } else if (state == 1) {
                    if (kMinDur + eff_max_dur < el) {
                        exit_action = true;
                    }
                    el += dt;
                }

                /* Post-hook safe TAE phase nudge (never skips an event start in [cur_t, cur_t + add_t]) */
                if (deficit > 0.0f && ((pre_st == 0 && state == 1) || (pre_st == 1 && pre_el == 0.0f))) {
                    const float add_t = acv::fps_kick_tae_phase_nudge(tae_t, dt);
                    const bool event_in_gap = (tae_ev_start >= tae_t && tae_ev_start <= tae_t + add_t);
                    if (add_t > 0.0f && !event_in_gap) {
                        tae_t += add_t;
                    }
                }

                sim_t += dt;

                /* 3. Action exit immediately destroys TAE DamageObj (0x00AB9928 -> 0x00B74380) */
                if (exit_action) {
                    dmg_on = false;
                    res.exit_time_sec = sim_t;
                    break;
                }
                if (dmg_on) {
                    ++res.active_dmg_ticks;
                    res.active_dmg_sec += dt;
                }
            }
            return res;
        };

        /* Baseline 30 FPS: fires at el=0.600s (tick 19), stays active >= 1 full 30 Hz frame (>=33ms),
         * and exits at el=0.6333+ (tick 20, sim_t=0.700s). */
        const auto r30 = run_kick_sim(dt30, false, 40.0f);
        assert(r30.tae_fired);
        assert(r30.active_dmg_ticks >= 1);
        assert(r30.active_dmg_sec >= 0.033f);

        /* Uncompensated 60 FPS reproduces the exact bug: TAE #00 fires on the exact exit tick -> 0 active frames! */
        const auto r60_bug = run_kick_sim(dt60, false, 40.0f);
        assert(r60_bug.active_dmg_ticks == 0);

        /* Compensated 45 / 60 / 120 FPS all restore active Kick DamageObj time (>= 30 FPS) & exit parity! */
        for (float dt : { dt45, dt60, dt120 }) {
            const auto r = run_kick_sim(dt, true, 40.0f);
            assert(r.tae_fired);
            assert(r.active_dmg_ticks >= 2);
            assert(r.active_dmg_sec >= r30.active_dmg_sec - 1e-4f && r.active_dmg_sec <= 0.100f);
            assert(std::fabs(r.exit_time_sec - r30.exit_time_sec) <= dt30 + 1e-4f);
        }

        /* Early-event safety check: an event starting at t=1.5 inside the nudge window MUST NOT be skipped! */
        const auto r60_early = run_kick_sim(dt60, true, 1.5f);
        assert(r60_early.tae_fired);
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

    /* Multiplayer 120 FPS: deterministic state-6 OwCtrl charge tracker (zero flip_gen race)
     * and 58 Hz P2P NetVsRateController / 59-slot BandwidthRing pacer. */
    {
        acv::FpsOwChargeTracker ow{};
        const uint32_t ctrl = 0x32001000u, param = 0x32002000u, sp = 0xD002A000u;
        const float dt120 = 1.0f / 120.0f;

        /* State 7 (active armed OW, 1-call AP drain only) across 10 consecutive sim ticks at
         * identical sp MUST ALWAYS return 1.0f (never cut AP self-damage by 75%)! */
        for (int i = 0; i < 10; ++i) {
            const int32_t ap = 30000 - i * 120;
            const float s = ow.scale_for_ow_state(ctrl, param, sp, 7u, true, ap, true,
                                                  static_cast<uint64_t>(ap), dt120, true);
            assert(std::fabs(s - 1.0f) < 1e-6f);
        }

        /* State 6 (charging OW, 2 calls/tick): Call 1 (AP drain) returns 1.0f, guest writes
         * pre_ap into sp+0x80 and decrements cur_ap, Call 2 (charge add) returns 0.25f at 120 FPS
         * regardless of DrawThread flip_gen! */
        for (int tick = 0; tick < 8; ++tick) {
            const int32_t pre_ap  = 28000 - tick * 100;
            const int32_t post_ap = pre_ap - 100;
            const float s1 = ow.scale_for_ow_state(ctrl, param, sp, 6u, true, pre_ap,
                                                   true, 0xDEADBEEFull, dt120, true);
            assert(std::fabs(s1 - 1.0f) < 1e-6f);
            const float s2 = ow.scale_for_ow_state(ctrl, param, sp, 6u, true, post_ap,
                                                   true, static_cast<uint64_t>(static_cast<int64_t>(pre_ap)),
                                                   dt120, true);
            assert(std::fabs(s2 - 0.25f) < 1e-4f);
        }

        /* Aborted State 6 (will_charge == false or AP refilled after respawn) disarms cleanly. */
        assert(std::fabs(ow.scale_for_ow_state(ctrl, param, sp, 6u, true, 50, true, 0ull, dt120, true) - 1.0f) < 1e-6f);
        /* Suppose AP hit 0 and player respawned in AC Test with 40000 AP at exact same sp: */
        assert(std::fabs(ow.scale_for_ow_state(ctrl, param, sp, 6u, true, 40000, true, 50ull, dt120, true) - 1.0f) < 1e-6f);

        /* FpsNetRatePacer: 30 FPS & 60 FPS pass 100% untouched; 90/120/240 FPS cap steps to <= 58/sec
         * so the guest 59-slot 1.0s BandwidthRing never overflows and Co-Op/PvP send <= 58 pkt/s! */
        acv::FpsNetRatePacer pacer{};
        const uint32_t rc = 0x45001000u;
        for (int i = 0; i < 60; ++i) {
            assert(pacer.should_step(rc, 1.0f / 30.0f, true));
            assert(pacer.should_step(rc, 1.0f / 60.0f, true));
        }
        for (int fps : { 90, 120, 144, 240 }) {
            pacer.reset();
            const float dt = 1.0f / static_cast<float>(fps);
            int steps = 0;
            for (int f = 0; f < fps; ++f) {
                if (pacer.should_step(rc, dt, true)) ++steps;
            }
            /* Strictly <= 59 usable 1.0s ring slots, and ~58 Hz nominal! */
            assert(steps >= 57 && steps <= 59);
        }
    }

    /* FrameSkipFlip half-rate 25 FPS trap suppression:
     * ONLY active during >30 FPS gameplay compensation (native_mode == 2 && fps60_active).
     * Vanilla 30 FPS (fps60_active == false) and native 60 FPS menus/Garage (native_mode == 1)
     * preserve guest FrameSkipFlip return codes untouched. */
    {
        assert(acv::fps_should_suppress_frameskip(2, true));
        assert(!acv::fps_should_suppress_frameskip(2, false));
        assert(!acv::fps_should_suppress_frameskip(1, true));
        assert(!acv::fps_should_suppress_frameskip(1, false));
        assert(!acv::fps_should_suppress_frameskip(5, true));

        assert(acv::fps_sanitize_skip_flip_return(2ull, 2, true)  == 0ull);
        assert(acv::fps_sanitize_skip_flip_return(0ull, 2, true)  == 0ull);
        assert(acv::fps_sanitize_skip_flip_return(2ull, 2, false) == 2ull);
        assert(acv::fps_sanitize_skip_flip_return(2ull, 1, true)  == 2ull);
    }

    /* Issue #25: OW Giga Missile (59010 -> BulletHitSFX 61010, DLC 59013 -> 61013)
     * proximity-fuse direct AC impact Bit-0 (BulletHitSFX) restoration. */
    {
        constexpr uint64_t kProxTerminateNoHitSfx =
            acv::kDmgFlagChildArise | acv::kDmgFlagTerminate | 0x0015000000000000ULL;
        constexpr uint64_t kDirectRaycastAlreadySet =
            acv::kDmgFlagBulletHitSfx | acv::kDmgFlagChildArise | acv::kDmgFlagTerminate;
        constexpr uint64_t kInFlightNoTerminate = 0x0015000000000000ULL;
        constexpr uint64_t kTerminateOnlyNoArise = acv::kDmgFlagTerminate;

        /* OW Giga Missile (61010) and DLC OW Giga Missile (61013) on proximity terminate
         * with missing Bit 0 MUST restore Bit 0 so f0001808.ffx spawns: */
        assert(acv::fps_should_restore_prox_hit_sfx(kProxTerminateNoHitSfx, 61010u));
        assert(acv::fps_should_restore_prox_hit_sfx(kProxTerminateNoHitSfx, 61013u));

        /* Already-set Bit 0 (direct raycast hit), in-flight ticks, or non-arise terminate
         * must NOT re-trigger: */
        assert(!acv::fps_should_restore_prox_hit_sfx(kDirectRaycastAlreadySet, 61010u));
        assert(!acv::fps_should_restore_prox_hit_sfx(kInFlightNoTerminate,     61010u));
        assert(!acv::fps_should_restore_prox_hit_sfx(kTerminateOnlyNoArise,    61010u));

        /* Other proximity missiles (VTF 71310, Large 70410, Plasma 71910, Flash 70110) already
         * carry airburst SFX in bulletarise.bin and MUST NOT double-spawn surface sparks: */
        for (uint32_t other_sfx : { 0u, 70110u, 70410u, 71010u, 71310u, 71410u, 71910u }) {
            assert(!acv::fps_should_restore_prox_hit_sfx(kProxTerminateNoHitSfx, other_sfx));
        }
    }

    std::printf("ALL acv_fps TESTS PASSED\n");
    return 0;
}
