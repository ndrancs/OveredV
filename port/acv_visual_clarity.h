#pragma once

#include <cstdint>

namespace acv {

/* Live Visual Clarity presets (applied strictly to host draw constant buffers;
 * never mutates guest RSX memory or rsx_state). */
enum class ScanTintMode : uint8_t {
    Vanilla    = 0, /* 100% original Scan Mode color grading */
    Subtle     = 1, /* Reduced Scan Mode blue color wash (~35% tint) */
    Clean      = 2, /* Neutralized Scan Mode blue wash (preserves outlines/HUD) */
    Monochrome = 3, /* ACV Beta UAV high-contrast monochrome grayscale feed */
};

enum class ScreenDistortionMode : uint8_t {
    Vanilla = 0, /* 100% original boost/radial/heat screen distortion */
    Reduced = 1, /* Reduced screen distortion & radial blur (~35%) */
    Off     = 2, /* Neutralized screen distortion & radial blur */
};

struct ClaritySettings {
    ScanTintMode         scan_tint  = ScanTintMode::Vanilla;
    ScreenDistortionMode distortion = ScreenDistortionMode::Vanilla;
};

struct ClarityDrawContext {
    uint64_t fp_hash64    = 0;
    uint64_t vp_hash64    = 0;
    uint32_t fp_addr      = 0;
    uint32_t draw_slot    = 0;
    uint32_t rt_w         = 0;
    uint32_t rt_h         = 0;
    uint32_t vertex_count = 0;
    uint32_t index_count  = 0;
    uint32_t blend        = 0;
    uint32_t depth        = 0;
};

/* Pure detector for ACV's 1280x720 Scan Mode blue color-grading post-process pass
 * (works even when scan_tint == Vanilla). */
bool visual_clarity_is_scan_mode_draw(const ClarityDrawContext& ctx,
                                      const float* fpk,
                                      int fpk_count);

/* Pure helper for ACV's 64x72 F_X32 MakeLineNoisePS damage-tear line pass
 * (fp_hash64 = 0xa46bf09fbdc2f91a). Returns true when this line draw should be
 * clipped (Off clips all lines; Reduced keeps ~1/3; Vanilla keeps all). */
bool visual_clarity_should_clip_damage_line(const ClaritySettings& cfg,
                                            const ClarityDrawContext& ctx);

/* Pure host constant transformation (unit-testable offline). Returns true if any
 * fp_k lane was modified. Unknown shaders are never touched. */
bool visual_clarity_apply_draw(const ClaritySettings& cfg,
                               const ClarityDrawContext& ctx,
                               float* fpk,
                               int fpk_count);

/* Runtime hooks (no-op in unit-test builds without RSX D3D12 backend). */
void visual_clarity_install_hooks();
void visual_clarity_set_modes(ScanTintMode scan_tint, ScreenDistortionMode distortion);
void visual_clarity_set_online_locked(bool locked);
bool visual_clarity_is_online_locked();
ClaritySettings visual_clarity_get_modes();
/* True when ACV's Scan Mode post-process pass ran on the current or immediately
 * preceding RSX frame (works even when scan_tint == Vanilla). */
bool visual_clarity_is_scan_mode_active();

/* Config/UI helpers. */
const char* scan_tint_mode_to_ini(ScanTintMode m);
ScanTintMode scan_tint_mode_from_ini(const char* s);
const char* scan_tint_mode_label(ScanTintMode m);

const char* distortion_mode_to_ini(ScreenDistortionMode m);
ScreenDistortionMode distortion_mode_from_ini(const char* s);
const char* distortion_mode_label(ScreenDistortionMode m);

} // namespace acv
