/*
 * Standalone unit tests for port/acv_camera.cpp (16:10 Vert+, 21:9/32:9 Hor+,
 * Auto window aspect snapping, custom FOV + sniper zoom taper, and persistent cache).
 */
#include "acv_camera.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <numeric>

static bool nearf(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

static uint32_t fbits(float v)
{
    uint32_t b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

static void test_labels_and_ini()
{
    assert(acv::aspect_mode_from_ini("auto") == acv::AspectMode::Auto);
    assert(acv::aspect_mode_from_ini("16:9") == acv::AspectMode::Native16x9);
    assert(acv::aspect_mode_from_ini("16:10") == acv::AspectMode::Deck16x10);
    assert(acv::aspect_mode_from_ini("21:9") == acv::AspectMode::Ultra21x9);
    assert(acv::aspect_mode_from_ini("32:9") == acv::AspectMode::Super32x9);
    assert(acv::aspect_mode_from_ini("bogus") == acv::AspectMode::Auto);

    for (int i = 0; i <= 4; ++i) {
        const auto m = static_cast<acv::AspectMode>(i);
        assert(acv::aspect_mode_from_ini(acv::aspect_mode_to_ini(m)) == m);
        const std::string lbl = acv::aspect_mode_label(m);
        for (unsigned char c : lbl) assert(c >= 0x20u && c <= 0x7Eu);
    }

    assert(acv::fov_offset_label(0) == "0 deg");
    assert(acv::fov_offset_label(15) == "+15 deg");
    assert(acv::fov_offset_label(-10) == "-10 deg");
    assert(acv::fov_offset_label(99) == "+25 deg");
    assert(acv::fov_offset_label(-99) == "-10 deg");
    std::printf("  [PASS] test_labels_and_ini\n");
}

static void test_resolve_target_aspect()
{
    std::string spec;
    /* Auto on 16:9 windows snaps cleanly to vanilla ("") */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1280, 720, &spec), 16.0f / 9.0f));
    assert(spec.empty());
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1920, 1080, &spec), 16.0f / 9.0f));
    assert(spec.empty());

    /* Auto on Steam Deck 1280x800 picks native 16:10 */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1280, 800, &spec), 1.6f));
    assert(spec == "16:10");

    /* Auto on 21:9 (2560x1080 & 3440x1440) and 32:9 (5120x1440) */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 2560, 1080, &spec), 2560.0f / 1080.0f));
    assert(spec == "2560:1080");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 3440, 1440, &spec), 3440.0f / 1440.0f));
    assert(spec == "3440:1440");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 5120, 1440, &spec), 5120.0f / 1440.0f));
    assert(spec == "5120:1440");

    /* Extreme window aspect ratios are safely clamped to [4:3, 3.60] */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 400, 1000, &spec), 4.0f / 3.0f));
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 8000, 1000, &spec), 3.60f));

    /* Explicit presets */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Native16x9, 1280, 800, &spec), 16.0f / 9.0f));
    assert(spec.empty());
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Deck16x10, 1920, 1080, &spec), 1.6f));
    assert(spec == "16:10");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Ultra21x9, 1280, 720, &spec), 21.0f / 9.0f));
    assert(spec == "21:9");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Super32x9, 1280, 720, &spec), 32.0f / 9.0f));
    assert(spec == "32:9");
    std::printf("  [PASS] test_resolve_target_aspect\n");
}

static void test_projection_math()
{
    constexpr float k16x9 = 16.0f / 9.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

    /* 1. Vanilla 16:9 + 0 deg offset -> unmodified */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, k16x9, 0);
        assert(!r.modified);
        assert(nearf(r.aspect, k16x9));
        assert(nearf(r.fov_y_deg, 45.0f));
    }

    /* 2. Square 1:1 shadow/env/cube map -> ALWAYS untouched even with 21:9 + +20 deg FOV */
    {
        auto r = acv::camera_compute_projection(1.0f, 90.0f, 21.0f / 9.0f, 20);
        assert(!r.modified);
        assert(nearf(r.aspect, 1.0f));
        assert(nearf(r.fov_y_deg, 90.0f));
    }

    /* 3. 21:9 Hor+ -> keeps vertical FOV constant (45 deg) and widens horizontal FOV */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, 21.0f / 9.0f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, 21.0f / 9.0f));
        assert(nearf(r.fov_y_deg, 45.0f));
        const float orig_tan_x = k16x9 * std::tan(0.5f * 45.0f * kDegToRad);
        const float new_tan_x  = r.aspect * std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(new_tan_x > orig_tan_x * 1.30f);
    }

    /* 4. 16:10 Steam Deck Vert+ -> preserves EXACT 16:9 horizontal FOV (zero left/right crop) */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, 1.6f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, 1.6f));
        assert(r.fov_y_deg > 49.0f && r.fov_y_deg < 51.0f);
        const float orig_tan_x = k16x9 * std::tan(0.5f * 45.0f * kDegToRad);
        const float new_tan_x  = r.aspect * std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(nearf(new_tan_x, orig_tan_x, 1e-4f));
    }

    /* 5. Custom FOV offset (+15 deg) in combat vs Sniper Scope zoom preservation */
    {
        auto combat = acv::camera_compute_projection(k16x9, 45.0f, k16x9, 15);
        assert(combat.modified);
        assert(nearf(combat.fov_y_deg, 60.0f));

        auto sniper = acv::camera_compute_projection(k16x9, 12.0f, k16x9, 15);
        assert(!sniper.modified);
        assert(nearf(sniper.fov_y_deg, 12.0f));

        auto mid_zoom = acv::camera_compute_projection(k16x9, 27.5f, k16x9, 20);
        assert(mid_zoom.modified);
        assert(nearf(mid_zoom.fov_y_deg, 37.5f)); /* halfway taper: +10 deg */
    }

    std::printf("  [PASS] test_projection_math\n");
}

static void test_persistent_cache_stability()
{
    acv::CameraFloatCache cache;
    const uint32_t cam_va = 0x30123440u;

    /* Simulate a persistent heap camera that ACV does NOT rewrite every frame */
    float guest_fov = 45.0f;
    for (int frame = 0; frame < 100; ++frame) {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 45.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 15);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 60.0f)); /* NEVER drifts to 75, 90, ... */
    }

    /* Game zooms in (rewrites guest_fov to 12.0f) -> cache picks up new base 12.0f */
    guest_fov = 12.0f;
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 12.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 15);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 12.0f));
    }

    /* Game exits zoom back to 45.0f, then user sets FOV back to Vanilla (0 deg) -> restores exact 45.0f */
    guest_fov = 45.0f;
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 20);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 65.0f));
    }
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 45.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 0);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 45.0f));
    }

    std::printf("  [PASS] test_persistent_cache_stability\n");
}

static void test_render_ctx_multipass_no_compounding()
{
    constexpr float k16x9    = 16.0f / 9.0f;
    constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
    constexpr float kRad2Deg = 180.0f / 3.14159265358979323846f;

    acv::RenderCtxFovCache cache;
    const uint32_t rctx_a = 0x40585EB0u;
    const uint32_t rctx_b = 0x40584090u;

    /* Simulate ACV's double-buffered render passes with max +25 deg FOV offset:
     *   1. Main SetCamera (orig=45.0) -> 70.0, written to [rctx + 0x440] as radians
     *   2. func_0019AD40 #1 (far/backdrop pass): reads [rctx+0x440] * (180/pi) -> MUST stay 70.0 (not 95.0!)
     *   3. func_0019AD40 #2 (near/far restore): reads [rctx+0x440] * (180/pi) -> MUST stay 70.0 (not 110.0!)
     *   4. func_0019AD40 #3 (auxiliary pass): MUST stay 70.0! */
    float rctx_a_440_rad = 0.0f;
    float rctx_b_440_rad = 0.0f;

    for (int frame = 0; frame < 30; ++frame) {
        const uint32_t rctx = (frame & 1) ? rctx_b : rctx_a;
        float& ctx440_rad   = (frame & 1) ? rctx_b_440_rad : rctx_a_440_rad;

        /* Pass 1: primary SetCamera with pristine game-authored 45.0 deg */
        const float orig1 = 45.0f;
        const auto res1   = acv::camera_compute_projection(k16x9, orig1, k16x9, 25);
        assert(nearf(res1.fov_y_deg, 70.0f));
        ctx440_rad = res1.fov_y_deg * kDeg2Rad;
        cache.record(rctx, res1.fov_y_deg, orig1);

        /* Passes 2, 3, 4: repeated func_0019AD40 SetNearFar calls round-tripping through [rctx + 0x440] */
        for (int pass = 0; pass < 3; ++pass) {
            const float cur_deg = ctx440_rad * kRad2Deg;
            const float resolved_orig = cache.resolve_from_render_ctx(rctx, cur_deg);
            assert(nearf(resolved_orig, 45.0f, 1e-3f));
            const auto res_nf = acv::camera_compute_projection(k16x9, resolved_orig, k16x9, 25);
            assert(nearf(res_nf.fov_y_deg, 70.0f, 1e-3f)); /* NEVER 95 or 110! */
            ctx440_rad = res_nf.fov_y_deg * kDeg2Rad;
            cache.record(rctx, res_nf.fov_y_deg, resolved_orig);
        }
    }

    /* Live FOV slider change mid-frame (+25 -> +10 -> 0) before func_0019AD40 runs */
    {
        const float cur_deg = rctx_a_440_rad * kRad2Deg; /* still 70.0 from previous +25 frame */
        const float orig    = cache.resolve_from_render_ctx(rctx_a, cur_deg);
        assert(nearf(orig, 45.0f, 1e-3f));
        const auto res10 = acv::camera_compute_projection(k16x9, orig, k16x9, 10);
        assert(nearf(res10.fov_y_deg, 55.0f, 1e-3f));
        rctx_a_440_rad = res10.fov_y_deg * kDeg2Rad;
        cache.record(rctx_a, res10.fov_y_deg, orig);

        const float orig_zero = cache.resolve_from_render_ctx(rctx_a, rctx_a_440_rad * kRad2Deg);
        assert(nearf(orig_zero, 45.0f, 1e-3f));
        const auto res0 = acv::camera_compute_projection(k16x9, orig_zero, k16x9, 0);
        assert(!res0.modified);
        assert(nearf(res0.fov_y_deg, 45.0f, 1e-3f));
        cache.record(rctx_a, res0.fov_y_deg, orig_zero);
    }

    /* Switching to an unmodified letterbox/cutscene camera (20.5 deg) clears stale 45->70 mapping */
    {
        cache.record(rctx_a, 20.5f, 20.5f);
        const float orig = cache.resolve_from_render_ctx(rctx_a, 20.5f);
        assert(nearf(orig, 20.5f, 1e-3f));
    }

    std::printf("  [PASS] test_render_ctx_multipass_no_compounding\n");
}

/* 16:10 (Steam Deck 1280x800): Workshop's 1280x542 3D AC sub-viewport, gameplay Vert+,
 * FOV-offset gating, and the 16:9 menu letterbox target. */
static void test_1610_workshop_and_letterbox()
{
    constexpr float k16x9     = 16.0f / 9.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    constexpr float kWorkshop = 1280.0f / 542.0f; /* 2.3616 */

    /* Workshop sub-viewport on 16:10: aspect scales by 0.9 and Vert+ keeps the authored
     * horizontal FOV, so the AC is no longer stretched 11.1% vertically. */
    {
        auto r = acv::camera_compute_projection(kWorkshop, 40.0f, 1.6f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, kWorkshop * 0.9f, 1e-4f));
        const float t0 = std::tan(0.5f * 40.0f * kDegToRad);
        const float t1 = std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(nearf(t1, t0 * (k16x9 / 1.6f), 1e-4f));
        /* Horizontal FOV preserved exactly. */
        assert(nearf(r.aspect * t1, kWorkshop * t0, 1e-4f));
        /* Pixels come out square once the 1280x720 frame is shown on 1280x800:
         * x scale = 1/(aspect*t) per 640 px, y scale = 1/t per 271 px * (800/720). */
        const float px_x = 640.0f / (r.aspect * t1);
        const float px_y = (271.0f / t1) * (800.0f / 720.0f);
        assert(nearf(px_x, px_y, 0.05f));
    }

    /* Gameplay 1.7778 on 16:10 is unchanged from before: aspect 1.6, Vert+. */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, 1.6f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, 1.6f, 1e-4f));
        const float orig_tan_x = k16x9 * std::tan(0.5f * 45.0f * kDegToRad);
        const float new_tan_x  = r.aspect * std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(nearf(new_tan_x, orig_tan_x, 1e-4f));
    }

    /* Workshop sub-viewport at native 16:9: untouched, with or without a gameplay FOV offset. */
    {
        auto r0 = acv::camera_compute_projection(kWorkshop, 40.0f, k16x9, 0);
        assert(!r0.modified);
        auto r1 = acv::camera_compute_projection(kWorkshop, 40.0f, k16x9, 25);
        assert(!r1.modified);
        assert(nearf(r1.aspect, kWorkshop) && nearf(r1.fov_y_deg, 40.0f));
    }

    /* FOV offset gating: the offset moves the main camera but not the Workshop sub-viewport,
     * which still gets the identical aspect unstretch on 16:10. */
    {
        auto base = acv::camera_compute_projection(kWorkshop, 40.0f, 1.6f, 0);
        auto off  = acv::camera_compute_projection(kWorkshop, 40.0f, 1.6f, 20);
        assert(off.modified);
        assert(nearf(off.aspect, base.aspect, 1e-5f));
        assert(nearf(off.fov_y_deg, base.fov_y_deg, 1e-4f));

        auto main0 = acv::camera_compute_projection(k16x9, 45.0f, 1.6f, 0);
        auto main1 = acv::camera_compute_projection(k16x9, 45.0f, 1.6f, 20);
        assert(nearf(main1.fov_y_deg, main0.fov_y_deg + 20.0f, 1e-3f));
        assert(nearf(main1.aspect, 1.6f, 1e-4f));
    }

    /* Hor+ on 21:9 also reaches the Workshop sub-viewport (vertical FOV constant). */
    {
        auto r = acv::camera_compute_projection(kWorkshop, 40.0f, 21.0f / 9.0f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, kWorkshop * (21.0f / 9.0f) / k16x9, 1e-4f));
        assert(nearf(r.fov_y_deg, 40.0f));
    }

    /* Square and near-square auxiliary cameras stay untouched on 16:10. */
    {
        assert(!acv::camera_compute_projection(1.0f, 90.0f, 1.6f, 20).modified);
        assert(!acv::camera_compute_projection(1.10f, 60.0f, 1.6f, 0).modified);
        assert(!acv::camera_compute_projection(3.80f, 60.0f, 1.6f, 0).modified);
    }

    /* Menu letterbox / pillarbox: both taller (16:10) and wider (21:9, 32:9) targets fall
     * back to native 16:9 while a full-screen 2D menu / Garage / Workshop is presented at 16:9. */
    {
        assert(nearf(acv::camera_effective_target_aspect(1.6f, true), k16x9));
        assert(nearf(acv::camera_effective_target_aspect(1.6f, false), 1.6f));
        assert(nearf(acv::camera_effective_target_aspect(k16x9, true), k16x9));
        assert(nearf(acv::camera_effective_target_aspect(21.0f / 9.0f, true), k16x9));
        assert(nearf(acv::camera_effective_target_aspect(21.0f / 9.0f, false), 21.0f / 9.0f));
        assert(nearf(acv::camera_effective_target_aspect(32.0f / 9.0f, true), k16x9));
        assert(nearf(acv::camera_effective_target_aspect(32.0f / 9.0f, false), 32.0f / 9.0f));
        /* With letterbox/pillarbox active, every camera stays exactly as authored. */
        const float t_deck = acv::camera_effective_target_aspect(1.6f, true);
        const float t_wide = acv::camera_effective_target_aspect(32.0f / 9.0f, true);
        assert(!acv::camera_compute_projection(kWorkshop, 40.0f, t_deck, 0).modified);
        assert(!acv::camera_compute_projection(k16x9, 45.0f, t_deck, 0).modified);
        assert(!acv::camera_compute_projection(kWorkshop, 40.0f, t_wide, 0).modified);
        assert(!acv::camera_compute_projection(k16x9, 45.0f, t_wide, 0).modified);
    }

    std::printf("  [PASS] test_1610_workshop_and_letterbox\n");
}

static void test_cull_width_scaling()
{
    constexpr float k16x9 = 16.0f / 9.0f;
    /* Native 16:9 leaves occlusion (320x180, 512x288) and scene (1280x720) widths untouched. */
    assert(acv::camera_compute_cull_width(320u, 180u, k16x9) == 320u);
    assert(acv::camera_compute_cull_width(512u, 288u, k16x9) == 512u);
    assert(acv::camera_compute_cull_width(1280u, 720u, k16x9) == 1280u);

    /* Steam Deck 16:10 -> exact aspect match (288/180 == 1.6, 461/288 ~= 1.6, 1152/720 == 1.6). */
    assert(acv::camera_compute_cull_width(320u, 180u, 1.6f) == 288u);
    assert(acv::camera_compute_cull_width(512u, 288u, 1.6f) == 461u);
    assert(acv::camera_compute_cull_width(1280u, 720u, 1.6f) == 1152u);

    /* 21:9 and 32:9 ultrawide -> exact integer aspect match. */
    assert(acv::camera_compute_cull_width(320u, 180u, 21.0f / 9.0f) == 420u);
    assert(acv::camera_compute_cull_width(512u, 288u, 21.0f / 9.0f) == 672u);
    assert(acv::camera_compute_cull_width(1280u, 720u, 21.0f / 9.0f) == 1680u);
    assert(acv::camera_compute_cull_width(320u, 180u, 32.0f / 9.0f) == 640u);
    assert(acv::camera_compute_cull_width(512u, 288u, 32.0f / 9.0f) == 1024u);
    assert(acv::camera_compute_cull_width(1280u, 720u, 32.0f / 9.0f) == 2560u);

    /* Idempotency under nested/re-entrant scaling: already-scaled widths return themselves. */
    assert(acv::camera_compute_cull_width(461u, 288u, 1.6f) == 461u);
    assert(acv::camera_compute_cull_width(1152u, 720u, 1.6f) == 1152u);
    assert(acv::camera_compute_cull_width(672u, 288u, 21.0f / 9.0f) == 672u);
    assert(acv::camera_compute_cull_width(1680u, 720u, 21.0f / 9.0f) == 1680u);
    assert(acv::camera_compute_cull_width(1024u, 288u, 32.0f / 9.0f) == 1024u);
    assert(acv::camera_compute_cull_width(2560u, 720u, 32.0f / 9.0f) == 2560u);

    /* Square shadow/env maps, Workshop 1280x542, and degenerate inputs pass through untouched. */
    assert(acv::camera_compute_cull_width(1024u, 1024u, 1.6f) == 1024u);
    assert(acv::camera_compute_cull_width(1280u, 542u, 1.6f) == 1280u);
    assert(acv::camera_compute_cull_width(0u, 180u, 1.6f) == 0u);
    assert(acv::camera_compute_cull_width(320u, 0u, 1.6f) == 320u);
    std::printf("  [PASS] test_cull_width_scaling\n");
}

static void test_hud_marker_projection_cancellation()
{
    constexpr float k16x9     = 16.0f / 9.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

    /* For every aspect ratio & custom FOV offset, projecting a 3D world point with the
     * native-16:9 HUD VP (using camera_hud_projection_fov_rad) and then applying RSX's 2D
     * HUD squeeze must land on the EXACT same physical screen coordinate as the 3D scene! */
    const float test_aspects[] = { 1.6f, 21.0f / 9.0f, 32.0f / 9.0f, k16x9 };
    const int   test_fovs[]    = { -5, 0, 15, 25 };
    const float vx = 7.5f, vy = -3.2f, vz = 25.0f; /* arbitrary off-center teammate AC in view space */

    for (float ar : test_aspects) {
        for (int fov_off : test_fovs) {
            const auto proj = acv::camera_compute_projection(k16x9, 45.0f, ar, fov_off);
            const float fov_3d_rad = proj.fov_y_deg * kDegToRad;
            const float p11_3d = 1.0f / std::tan(fov_3d_rad * 0.5f);
            const float p00_3d = p11_3d / proj.aspect;
            const float ndc_x_3d = (p00_3d * vx) / vz;
            const float ndc_y_3d = (p11_3d * vy) / vz;

            /* Rebuilt 16:9 HUD projection matrix (used by func_005D9080 inside 0x0060D238/0x0062F928) */
            const float fov_hud_rad = acv::camera_hud_projection_fov_rad(fov_3d_rad, proj.aspect);
            const float p11_hud = 1.0f / std::tan(fov_hud_rad * 0.5f);
            const float p00_hud = p11_hud / k16x9;
            const float ndc_x_hud = (p00_hud * vx) / vz;
            const float ndc_y_hud = (p11_hud * vy) / vz;

            /* Apply RSX 2D HUD squeeze (ui_rx horizontally for >16:9, ui_r vertically for <16:9) */
            const float ui_rx = (ar > k16x9 + 0.01f) ? (k16x9 / ar) : 1.0f;
            const float ui_ry = (ar < k16x9 - 0.01f) ? (ar / k16x9) : 1.0f;
            const float final_x = ndc_x_hud * ui_rx;
            const float final_y = ndc_y_hud * ui_ry;

            assert(nearf(final_x, ndc_x_3d, 1e-4f));
            assert(nearf(final_y, ndc_y_3d, 1e-4f));
        }
    }
    /* Degenerate inputs pass through safely */
    assert(nearf(acv::camera_hud_projection_fov_rad(0.0f, 1.6f), 0.0f));
    std::printf("  [PASS] test_hud_marker_projection_cancellation\n");
}

static void test_world_frustum_1610_and_fov()
{
    constexpr float k16x9     = 16.0f / 9.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float fov45 = 45.0f * kDegToRad;

    /* Native 16:9 with 0 FOV offset -> untouched */
    {
        const auto wf = acv::camera_compute_world_frustum(1280, 720, k16x9, fov45, k16x9, 0);
        assert(!wf.modified);
        assert(wf.width == 1280);
        assert(nearf(wf.fov_y_rad, fov45, 1e-5f));
    }
    /* Steam Deck 16:10 Vert+ (fov_offset=0): width=1152 AND vertical FOV expanded so
     * horizontal frustum tan(fov_x/2) = (w/h)*tan(fov_y/2) equals native 16:9 (no edge flicker!). */
    {
        const auto wf = acv::camera_compute_world_frustum(1280, 720, k16x9, fov45, 1.6f, 0);
        assert(wf.modified);
        assert(wf.width == 1152);
        assert(wf.fov_y_rad > fov45 + 0.05f);
        const float orig_tan_x = k16x9 * std::tan(fov45 * 0.5f);
        const float new_tan_x  = (static_cast<float>(wf.width) / 720.0f) * std::tan(wf.fov_y_rad * 0.5f);
        assert(nearf(new_tan_x, orig_tan_x, 1e-4f));
    }
    /* Native 16:9 with custom +15 deg FOV: frustum FOV MUST update (no longer skipped on 16:9). */
    {
        const auto wf = acv::camera_compute_world_frustum(1280, 720, k16x9, fov45, k16x9, 15);
        assert(wf.modified);
        assert(wf.width == 1280);
        assert(nearf(wf.fov_y_rad, 60.0f * kDegToRad, 1e-4f));
    }
    /* 21:9 ultrawide with +10 deg FOV: both width AND vertical FOV expand cleanly. */
    {
        const float ar219 = 2560.0f / 1080.0f;
        const auto wf = acv::camera_compute_world_frustum(1280, 720, k16x9, fov45, ar219, 10);
        assert(wf.modified);
        assert(wf.width == 1707);
        assert(nearf(wf.fov_y_rad, 55.0f * kDegToRad, 1e-4f));
    }
    /* 1:1 shadow buffer passes through untouched. */
    {
        const auto wf = acv::camera_compute_world_frustum(1024, 1024, 1.0f, fov45, 1.6f, 15);
        assert(!wf.modified);
    }
    std::printf("  [PASS] test_world_frustum_1610_and_fov\n");
}

static void test_radix_sort_render_keys()
{
    /* Empty and single-element edge cases */
    {
        uint32_t out[4] = {99, 99, 99, 99};
        uint32_t tmp[4] = {};
        acv::radix_sort_render_keys(nullptr, 0, out, tmp);
        assert(out[0] == 99);
        const uint32_t k1[1] = {0xAABBCCDDu};
        acv::radix_sort_render_keys(k1, 1, out, tmp);
        assert(out[0] == 0u);
    }
    /* Odd and even numbers of non-trivial byte passes + strict duplicate stability */
    {
        /* Only pass 1 (bits 8..15) varies -> 1 active pass (odd swap back into out_indices) */
        const uint32_t keys_1pass[6] = {
            0x2C0300AAu, 0x2C0100AAu, 0x2C0300AAu,
            0x2C0000AAu, 0x2C0100AAu, 0x2C0200AAu
        };
        uint32_t out[6]{}, tmp[6]{};
        acv::radix_sort_render_keys(keys_1pass, 6, out, tmp);
        const uint32_t expect[6] = {3u, 1u, 4u, 5u, 0u, 2u};
        for (int i = 0; i < 6; ++i) assert(out[i] == expect[i]);
    }
    /* Large pseudo-random 2048-task render queue with duplicate keys vs std::stable_sort */
    {
        constexpr uint32_t N = 2048;
        std::vector<uint32_t> keys(N), out(N), tmp(N), ref(N);
        uint32_t s = 0x12345678u;
        for (uint32_t i = 0; i < N; ++i) {
            s = s * 1664525u + 1013904223u;
            /* Mix realistic DRAWPHASE top bits + repeated material/depth keys */
            const uint32_t phase = ((s >> 26) % 12u) << 26;
            const uint32_t sub   = ((s >> 24) & 3u) << 24;
            const uint32_t mat   = (s & 0x7Fu) * 0x0101u;
            keys[i] = phase | sub | mat;
        }
        std::iota(ref.begin(), ref.end(), 0u);
        std::stable_sort(ref.begin(), ref.end(), [&](uint32_t a, uint32_t b) {
            return keys[a] < keys[b];
        });
        acv::radix_sort_render_keys(keys.data(), N, out.data(), tmp.data());
        for (uint32_t i = 0; i < N; ++i) {
            assert(out[i] == ref[i]);
        }
    }
    std::printf("  [PASS] test_radix_sort_render_keys\n");
}

int main()
{
    std::printf("Running ACV camera aspect & FOV unit tests...\n");
    test_labels_and_ini();
    test_resolve_target_aspect();
    test_projection_math();
    test_1610_workshop_and_letterbox();
    test_cull_width_scaling();
    test_hud_marker_projection_cancellation();
    test_world_frustum_1610_and_fov();
    test_persistent_cache_stability();
    test_render_ctx_multipass_no_compounding();
    test_radix_sort_render_keys();
    std::printf("ALL ACV CAMERA TESTS PASSED!\n");
    return 0;
}
