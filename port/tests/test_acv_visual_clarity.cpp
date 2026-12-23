/*
 * Standalone unit tests for port/acv_visual_clarity.cpp (Scan Mode blue-wash
 * reduction and Boost radial distortion/streak neutralization).
 */
#include "acv_visual_clarity.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

bool approx(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

void fill_scan_grade_fpk(float fpk[13 * 4])
{
    std::memset(fpk, 0, sizeof(float) * 13 * 4);
    fpk[0 * 4 + 0] = 2.0f;
    fpk[1 * 4 + 1] = 1.0f;
    static constexpr int slots[] = { 2, 4, 5, 6, 7, 12 };
    for (int s : slots) {
        fpk[s * 4 + 0] = 1.0f;
        fpk[s * 4 + 1] = 0.0f;
        fpk[s * 4 + 2] = 0.4f;
        fpk[s * 4 + 3] = 0.70588f;
    }
    fpk[3 * 4 + 0] = -0.5f;
    fpk[8 * 4 + 0] = 0.58656f; fpk[8 * 4 + 1] = 1.5874f; fpk[8 * 4 + 2] = 0.5857f;
    fpk[9 * 4 + 0] = 1.299f;   fpk[9 * 4 + 1] = 0.29914f; fpk[9 * 4 + 2] = 0.29853f;
    fpk[10 * 4 + 0] = 0.11444f; fpk[10 * 4 + 1] = 0.11383f; fpk[10 * 4 + 2] = 1.114f;
    fpk[11 * 4 + 0] = -0.7804f; fpk[11 * 4 + 1] = -0.40777f; fpk[11 * 4 + 2] = -0.23952f; fpk[11 * 4 + 3] = 1.0f;
}

void test_scan_tint_rules()
{
    acv::ClarityDrawContext ctx;
    ctx.fp_hash64 = 0x732df126817cf0f3ull;
    ctx.rt_w = 1280;
    ctx.rt_h = 720;
    ctx.blend = 0;

    /* Vanilla preserves constants bit-for-bit, while scan-mode detector still identifies it. */
    float fpk[13 * 4], orig[13 * 4];
    fill_scan_grade_fpk(fpk);
    std::memcpy(orig, fpk, sizeof(orig));
    assert(acv::visual_clarity_is_scan_mode_draw(ctx, fpk, 13));
    acv::ClaritySettings cfg{ acv::ScanTintMode::Vanilla, acv::ScreenDistortionMode::Vanilla };
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));
    assert(std::memcmp(fpk, orig, sizeof(orig)) == 0);

    /* Subtle (35%) scales blue bias and blend weight toward identity. */
    cfg.scan_tint = acv::ScanTintMode::Subtle;
    assert(acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));
    assert(approx(fpk[2 * 4 + 2], 1.0f + 0.35f * (0.4f - 1.0f)));
    assert(approx(fpk[2 * 4 + 3], 0.35f * 0.70588f));
    assert(approx(fpk[11 * 4 + 0], 0.35f * -0.7804f));
    assert(approx(fpk[11 * 4 + 3], 1.0f));

    /* Clean (0%) matches the shader's observed 1280x720 identity pass. */
    fill_scan_grade_fpk(fpk);
    cfg.scan_tint = acv::ScanTintMode::Clean;
    assert(acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));
    assert(approx(fpk[2 * 4 + 2], 1.0f));
    assert(approx(fpk[2 * 4 + 3], 0.0f));
    assert(approx(fpk[12 * 4 + 2], 1.0f));
    assert(approx(fpk[12 * 4 + 3], 0.0f));
    assert(approx(fpk[8 * 4 + 1], 0.0f));
    assert(approx(fpk[11 * 4 + 0], 0.0f));
    assert(approx(fpk[11 * 4 + 1], 0.0f));
    assert(approx(fpk[11 * 4 + 2], 0.0f));
    assert(approx(fpk[11 * 4 + 3], 1.0f));

    /* Monochrome (ACV Beta UAV) strips blue bias and applies equal-channel BT.601 grayscale. */
    fill_scan_grade_fpk(fpk);
    cfg.scan_tint = acv::ScanTintMode::Monochrome;
    assert(acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));
    assert(approx(fpk[2 * 4 + 2], 0.0f));
    assert(approx(fpk[2 * 4 + 3], 1.0f));
    assert(approx(fpk[8 * 4 + 0], fpk[8 * 4 + 1]) && approx(fpk[8 * 4 + 1], fpk[8 * 4 + 2]));
    assert(approx(fpk[9 * 4 + 0], fpk[9 * 4 + 1]) && approx(fpk[9 * 4 + 1], fpk[9 * 4 + 2]));
    assert(approx(fpk[10 * 4 + 0], fpk[10 * 4 + 1]) && approx(fpk[10 * 4 + 1], fpk[10 * 4 + 2]));
    assert(approx(fpk[11 * 4 + 0], fpk[11 * 4 + 1]) && approx(fpk[11 * 4 + 1], fpk[11 * 4 + 2]));
    assert(approx(fpk[11 * 4 + 3], 1.0f));

    /* Online fair-play lock forces ScanTintMode::Vanilla even if user attempts to set Clean/Monochrome. */
    acv::visual_clarity_set_online_locked(true);
    assert(acv::visual_clarity_is_online_locked());
    acv::visual_clarity_set_modes(acv::ScanTintMode::Clean, acv::ScreenDistortionMode::Off);
    assert(acv::visual_clarity_get_modes().scan_tint == acv::ScanTintMode::Vanilla);
    assert(acv::visual_clarity_get_modes().distortion == acv::ScreenDistortionMode::Off);
    acv::visual_clarity_set_online_locked(false);
    acv::visual_clarity_set_modes(acv::ScanTintMode::Monochrome, acv::ScreenDistortionMode::Vanilla);
    assert(acv::visual_clarity_get_modes().scan_tint == acv::ScanTintMode::Monochrome);
    acv::visual_clarity_set_modes(acv::ScanTintMode::Vanilla, acv::ScreenDistortionMode::Vanilla);

    /* Normal 1024x720 combat color grading is NEVER touched or flagged as Scan Mode. */
    fill_scan_grade_fpk(fpk);
    ctx.rt_w = 1024;
    assert(!acv::visual_clarity_is_scan_mode_draw(ctx, fpk, 13));
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));

    /* Non-blue / identity 1280x720 pass is NEVER touched or flagged as Scan Mode. */
    ctx.rt_w = 1280;
    std::memset(fpk, 0, sizeof(fpk));
    fpk[2 * 4 + 2] = 1.0f;
    fpk[11 * 4 + 3] = 1.0f;
    assert(!acv::visual_clarity_is_scan_mode_draw(ctx, fpk, 13));
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, fpk, 13));

    std::printf("  [PASS] test_scan_tint_rules\n");
}

void test_boost_distortion_rules()
{
    /* Radial distortion pass (0x4c83462429063a85). */
    acv::ClarityDrawContext ctx;
    ctx.fp_hash64 = 0x4c83462429063a85ull;
    ctx.rt_w = 640;
    ctx.rt_h = 360;
    ctx.blend = 1;

    float fpk[6 * 4] = {};
    fpk[0 * 4 + 0] = 0.06f; fpk[0 * 4 + 1] = 0.96f; fpk[0 * 4 + 2] = 0.9f; fpk[0 * 4 + 3] = 0.01275f;
    fpk[2 * 4 + 0] = 0.022671f; fpk[2 * 4 + 1] = -0.011672f;
    fpk[4 * 4 + 3] = 0.01275f;
    fpk[5 * 4 + 3] = 0.01275f;

    acv::ClaritySettings cfg{ acv::ScanTintMode::Vanilla, acv::ScreenDistortionMode::Reduced };
    assert(acv::visual_clarity_apply_draw(cfg, ctx, fpk, 6));
    assert(approx(fpk[0 * 4 + 0], 0.06f)); /* untouched non-distortion lanes */
    assert(approx(fpk[0 * 4 + 3], 0.35f * 0.01275f));
    assert(approx(fpk[2 * 4 + 0], 0.35f * 0.022671f));
    assert(approx(fpk[2 * 4 + 1], 0.35f * -0.011672f));

    cfg.distortion = acv::ScreenDistortionMode::Off;
    assert(acv::visual_clarity_apply_draw(cfg, ctx, fpk, 6));
    assert(approx(fpk[0 * 4 + 3], 0.0f));
    assert(approx(fpk[2 * 4 + 0], 0.0f));
    assert(approx(fpk[5 * 4 + 3], 0.0f));

    /* Regression guard: AlphaAnimSprite HUD gauge shader (0xb4a532c9274041f4)
     * carries threshold = 1.0 - ratio in k[0] for all 4 circular FCS reticle
     * quadrant meters (AP, EN, L-Weapon, R-Weapon, S-Weapon) and MUST NEVER
     * be modified by Screen Distortion modes (Reduced or Off). */
    ctx.fp_hash64 = 0xb4a532c9274041f4ull;
    float hud_fpk[4] = { 0.42f, 0.42f, 0.42f, 0.42f };
    cfg.distortion = acv::ScreenDistortionMode::Reduced;
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, hud_fpk, 1));
    assert(approx(hud_fpk[0], 0.42f) && approx(hud_fpk[3], 0.42f));
    cfg.distortion = acv::ScreenDistortionMode::Off;
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, hud_fpk, 1));
    assert(approx(hud_fpk[0], 0.42f) && approx(hud_fpk[3], 0.42f));

    /* Unknown shader is never touched. */
    ctx.fp_hash64 = 0xdeadbeefcafebabeull;
    float ufpk[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
    assert(!acv::visual_clarity_apply_draw(cfg, ctx, ufpk, 1));
    assert(approx(ufpk[0], 1.0f) && approx(ufpk[3], 4.0f));

    /* Getting-hit LineNoisePS damage distortion pass (0x05006a89be8e200f). */
    {
        acv::ClarityDrawContext lctx;
        lctx.fp_hash64 = 0x05006a89be8e200full;
        lctx.rt_w = 1280;
        lctx.rt_h = 720;
        lctx.blend = 0;

        float lfpk[8 * 4] = {};
        static constexpr int kShiftSlots[] = { 0, 1, 2, 4 };
        for (int s : kShiftSlots) {
            lfpk[s * 4 + 0] = 0.003125f;
            lfpk[s * 4 + 2] = -0.00390625f;
            lfpk[s * 4 + 3] = 0.14f;
        }
        lfpk[5 * 4 + 0] = 1.0f;
        lfpk[6 * 4 + 0] = -0.5f;
        lfpk[7 * 4 + 0] = 0.5f;

        acv::ClaritySettings lcfg{ acv::ScanTintMode::Vanilla, acv::ScreenDistortionMode::Vanilla };
        assert(!acv::visual_clarity_apply_draw(lcfg, lctx, lfpk, 8));
        assert(approx(lfpk[0 * 4 + 0], 0.003125f));
        assert(approx(lfpk[7 * 4 + 0], 0.5f));

        lcfg.distortion = acv::ScreenDistortionMode::Reduced;
        assert(acv::visual_clarity_apply_draw(lcfg, lctx, lfpk, 8));
        assert(approx(lfpk[0 * 4 + 0], 0.35f * 0.003125f));
        assert(approx(lfpk[2 * 4 + 3], 0.35f * 0.14f));
        assert(approx(lfpk[4 * 4 + 2], 0.35f * -0.00390625f));
        assert(approx(lfpk[5 * 4 + 0], 1.0f));   /* literal preserved */
        assert(approx(lfpk[6 * 4 + 0], -0.5f));  /* literal preserved */
        assert(approx(lfpk[7 * 4 + 0], 0.35f * 0.5f));

        lcfg.distortion = acv::ScreenDistortionMode::Off;
        assert(acv::visual_clarity_apply_draw(lcfg, lctx, lfpk, 8));
        assert(approx(lfpk[0 * 4 + 0], 0.0f));
        assert(approx(lfpk[2 * 4 + 3], 0.0f));
        assert(approx(lfpk[4 * 4 + 2], 0.0f));
        assert(approx(lfpk[5 * 4 + 0], 1.0f));
        assert(approx(lfpk[6 * 4 + 0], -0.5f));
        assert(approx(lfpk[7 * 4 + 0], 0.0f));

        /* MakeLineNoisePS 64x72 line-tear pass (0xa46bf09fbdc2f91a). */
        acv::ClarityDrawContext mctx;
        mctx.fp_hash64 = 0xa46bf09fbdc2f91aull;
        mctx.rt_w = 64;
        mctx.rt_h = 72;
        mctx.blend = 0;
        mctx.draw_slot = 0;
        lcfg.distortion = acv::ScreenDistortionMode::Vanilla;
        assert(!acv::visual_clarity_should_clip_damage_line(lcfg, mctx));
        lcfg.distortion = acv::ScreenDistortionMode::Off;
        assert(acv::visual_clarity_should_clip_damage_line(lcfg, mctx));
        lcfg.distortion = acv::ScreenDistortionMode::Reduced;
        assert(!acv::visual_clarity_should_clip_damage_line(lcfg, mctx)); /* slot 0 kept */
        mctx.draw_slot = 1;
        assert(acv::visual_clarity_should_clip_damage_line(lcfg, mctx));  /* slot 1 clipped */
        mctx.draw_slot = 2;
        assert(acv::visual_clarity_should_clip_damage_line(lcfg, mctx));  /* slot 2 clipped */
        mctx.draw_slot = 3;
        assert(!acv::visual_clarity_should_clip_damage_line(lcfg, mctx)); /* slot 3 kept */
    }

    std::printf("  [PASS] test_boost_distortion_rules\n");
}

void test_acvd_scan_tint_rules()
{
    constexpr uint64_t kFpAcvd = 0xc939086d8cffb56eull;
    acv::ClarityDrawContext ctx{};
    ctx.fp_hash64 = kFpAcvd;
    ctx.rt_w = 1280u;
    ctx.rt_h = 720u;
    ctx.blend = 0u;

    /* Normal ACVD combat grade pass must NOT match Scan Mode. */
    float normal_k[13 * 4] = {};
    normal_k[1 * 4 + 2]  = 0.12f;
    normal_k[10 * 4 + 0] = -0.156f;
    normal_k[10 * 4 + 1] = -0.082f;
    normal_k[10 * 4 + 2] = -0.047f;
    assert(!acv::visual_clarity_is_scan_mode_draw(ctx, normal_k, 13));

    /* ACVD Scan Mode pass on bright maps (AC Test) matches. */
    float scan_k[13 * 4] = {};
    scan_k[1 * 4 + 2]  = 0.30f;
    scan_k[10 * 4 + 0] = -0.410f;
    scan_k[10 * 4 + 1] = -0.117f;
    scan_k[10 * 4 + 2] = -0.076f;
    assert(acv::visual_clarity_is_scan_mode_draw(ctx, scan_k, 13));

    /* ACVD Scan Mode pass on dark/overcast maps (Mission 06-6, #22):
     * raised base exposure gives k1.z=0.10 and positive k10=[+0.140,+0.433,+0.474],
     * with the exact same cyan/blue bias shift (B-R=+0.334, G-R=+0.293). */
    float dark_normal_k[13 * 4] = {};
    dark_normal_k[1 * 4 + 2]  = 0.07f;
    dark_normal_k[10 * 4 + 0] = -0.100f;
    dark_normal_k[10 * 4 + 1] = -0.10344f;
    dark_normal_k[10 * 4 + 2] = -0.08228f;
    assert(!acv::visual_clarity_is_scan_mode_draw(ctx, dark_normal_k, 13));

    float dark_scan_k[13 * 4] = {};
    dark_scan_k[1 * 4 + 2]  = 0.10f;
    dark_scan_k[10 * 4 + 0] = 0.1397f;
    dark_scan_k[10 * 4 + 1] = 0.43302f;
    dark_scan_k[10 * 4 + 2] = 0.47404f;
    assert(acv::visual_clarity_is_scan_mode_draw(ctx, dark_scan_k, 13));

    /* Clean mode lerps k1.z and k10.r straight to the fallback neutral combat grade. */
    float clean_k[13 * 4];
    std::memcpy(clean_k, scan_k, sizeof(clean_k));
    acv::ClaritySettings cfg_clean{ acv::ScanTintMode::Clean, acv::ScreenDistortionMode::Vanilla };
    assert(acv::visual_clarity_apply_draw(cfg_clean, ctx, clean_k, 13));
    assert(std::fabs(clean_k[1 * 4 + 2] - 0.12f) < 1e-4f);
    assert(std::fabs(clean_k[10 * 4 + 0] - (-0.15608f)) < 1e-4f);

    /* Monochrome UAV mode produces equal R=G=B luma weights across matrix rows. */
    float mono_k[13 * 4];
    std::memcpy(mono_k, scan_k, sizeof(mono_k));
    acv::ClaritySettings cfg_mono{ acv::ScanTintMode::Monochrome, acv::ScreenDistortionMode::Vanilla };
    assert(acv::visual_clarity_apply_draw(cfg_mono, ctx, mono_k, 13));
    assert(std::fabs(mono_k[8 * 4 + 0] - mono_k[8 * 4 + 1]) < 1e-5f);
    assert(std::fabs(mono_k[8 * 4 + 1] - mono_k[8 * 4 + 2]) < 1e-5f);
    assert(std::fabs(mono_k[10 * 4 + 0] - mono_k[10 * 4 + 2]) < 1e-5f);
    std::printf("  [PASS] test_acvd_scan_tint_rules\n");
}

void test_ini_roundtrip_helpers()
{
    assert(acv::scan_tint_mode_from_ini("vanilla") == acv::ScanTintMode::Vanilla);
    assert(acv::scan_tint_mode_from_ini("Subtle") == acv::ScanTintMode::Subtle);
    assert(acv::scan_tint_mode_from_ini("CLEAN") == acv::ScanTintMode::Clean);
    assert(acv::scan_tint_mode_from_ini("monochrome") == acv::ScanTintMode::Monochrome);
    assert(acv::scan_tint_mode_from_ini("uav") == acv::ScanTintMode::Monochrome);
    assert(acv::scan_tint_mode_from_ini("3") == acv::ScanTintMode::Monochrome);
    assert(acv::distortion_mode_from_ini("reduced") == acv::ScreenDistortionMode::Reduced);
    assert(acv::distortion_mode_from_ini("OFF") == acv::ScreenDistortionMode::Off);
    assert(std::strcmp(acv::scan_tint_mode_to_ini(acv::ScanTintMode::Subtle), "subtle") == 0);
    assert(std::strcmp(acv::scan_tint_mode_to_ini(acv::ScanTintMode::Monochrome), "monochrome") == 0);
    assert(std::strcmp(acv::distortion_mode_to_ini(acv::ScreenDistortionMode::Off), "off") == 0);
    std::printf("  [PASS] test_ini_roundtrip_helpers\n");
}

} // namespace

int main()
{
    std::printf("Running ACV visual clarity unit tests...\n");
    test_scan_tint_rules();
    test_acvd_scan_tint_rules();
    test_boost_distortion_rules();
    test_ini_roundtrip_helpers();
    std::printf("ALL ACV VISUAL CLARITY TESTS PASSED!\n");
    return 0;
}
