#pragma once

#include <cstdint>
#include <string>

namespace acv {

enum class AspectMode : int {
    Auto       = 0, // Match window aspect automatically (16:9 on 16:9, 16:10 on Steam Deck, 21:9/32:9 on ultrawide)
    Native16x9 = 1, // Force vanilla 16:9 (letterbox/pillarbox in non-16:9 windows)
    Deck16x10  = 2, // Native 16:10 Vert+ (fills Steam Deck 1280x800 with zero cropping)
    Ultra21x9  = 3, // Native 21:9 Hor+ ultrawide
    Super32x9  = 4, // Native 32:9 Hor+ superwide
};

struct CameraProjectionResult {
    float aspect    = 16.0f / 9.0f;
    float fov_y_deg = 45.0f;
    bool  modified  = false;
};

/* Small fixed-size cache preventing double-application when ACV reuses a persistent
 * cam_desc or render_ctx across frames without rewriting its float fields. */
struct CameraFloatCache {
    static constexpr int kCapacity = 64;
    struct Entry {
        uint32_t addr         = 0;
        uint32_t written_bits = 0;
        float    orig_val     = 0.0f;
        bool     used         = false;
    };
    Entry entries[kCapacity]{};
    int   next_evict = 0;

    /* Returns the underlying game-authored float for `addr`.
     * If `cur_bits` matches our last write to `addr`, returns the cached original value;
     * otherwise updates the cached original to `cur_val`. */
    float resolve_original(uint32_t addr, uint32_t cur_bits, float cur_val);

    /* Records what bit pattern we just wrote to `addr` alongside the original value. */
    void record_write(uint32_t addr, uint32_t written_bits, float orig_val);

    void clear();
};

/* Tracks the last game-authored vs effective vertical FOV (degrees) per persistent
 * RenderCtx so func_0019AD40 (SetNearFar -> func_00196E40 -> func_0019A738), which
 * rebuilds a stack CamDesc from [render_ctx + 0x440] (radians), recovers the original
 * authored FOV instead of compounding fov_offset across render passes. */
struct RenderCtxFovCache {
    static constexpr int kCapacity = 16;
    struct Entry {
        uint32_t render_ctx      = 0;
        float    written_fov_deg = 0.0f;
        float    orig_fov_deg    = 0.0f;
        bool     used            = false;
    };
    Entry entries[kCapacity]{};
    int   next_evict = 0;

    /* Resolves the original game-authored FOV when `cur_fov_deg` came back from
     * [render_ctx + 0x440] via rad->deg conversion (tolerates float round-trip jitter). */
    float resolve_from_render_ctx(uint32_t render_ctx, float cur_fov_deg) const;

    /* Records the latest effective written FOV and original authored FOV for `render_ctx`. */
    void record(uint32_t render_ctx, float written_fov_deg, float orig_fov_deg);

    void clear();
};

/* Pure helpers (safe for unit tests without ps3recomp runtime). */
const char* aspect_mode_label(AspectMode mode);
const char* aspect_mode_short_label(AspectMode mode);
const char* aspect_mode_to_ini(AspectMode mode);
AspectMode  aspect_mode_from_ini(const char* s);
std::string fov_offset_label(int fov_offset_deg);
int         clamp_fov_offset(int fov_offset_deg);

/* Resolve target display aspect ratio and RSX_ASPECT env spec ("" means native 16:9). */
float camera_resolve_target_aspect(AspectMode mode, unsigned win_w, unsigned win_h,
                                   std::string* out_rsx_aspect_spec = nullptr);

/* Target aspect the 3D cameras must use. While the backend presents the frame as a clean
 * native 16:9 letterbox (16:10) or pillarbox (21:9, 32:9) for full-screen 2D menus, Garage,
 * Workshop, title, and loading screens, the cameras stay at native 16:9; otherwise `target_aspect`. */
float camera_effective_target_aspect(float target_aspect, bool ui_letterbox_16x9);

/* Compute adjusted 3D perspective aspect and vertical FOV (degrees).
 * - Square auxiliary cameras (1:1 shadow/env/cube maps) pass through untouched.
 * - Every other scene camera (orig aspect 1.15..3.50, incl. Workshop's 2.3616 sub-viewport)
 *   is scaled relative to native 16:9: aspect' = orig * target / (16/9).
 * - Target > 16:9 uses Hor+ (widens horizontal FOV while keeping vertical FOV constant).
 * - Target < 16:9 (e.g. 16:10 Steam Deck) uses Vert+ (preserves the full authored horizontal FOV).
 * - Custom FOV offset applies only to main full-screen cameras (orig aspect 1.55..1.95) and
 *   smoothly tapers down below 35 deg so Sniper/Scope zooms keep exact magnification. */
CameraProjectionResult camera_compute_projection(float orig_aspect, float orig_fov_deg,
                                                 float target_aspect, int fov_offset_deg);

struct WorldFrustumResult {
    uint32_t width     = 1280u;
    float    fov_y_rad = 0.0f;
    bool     modified  = false;
};

/* Compute adjusted integer pixel width for ACV's DLFrustum::BuildPerspective (func_00212EE0),
 * which derives culling/occlusion aspect from float(width)/float(height) instead of reading
 * [render_ctx + 0x4C0]. Non-widescreen buffers (e.g. 1:1 shadow maps) pass through untouched. */
uint32_t camera_compute_cull_width(uint32_t orig_w, uint32_t orig_h, float target_aspect);

/* Compute adjusted world-culling frustum width & vertical FOV (radians) for func_00A06ED8.
 * Feeds the full Vert+/Hor+ + custom FOV projection into DLFrustum::BuildPerspective so
 * 16:10 (Steam Deck) expands vertical FOV alongside width=1152 instead of narrowing the
 * horizontal cull frustum by ~10%, and 16:9 with custom fov_offset > 0 updates frustum FOV. */
WorldFrustumResult camera_compute_world_frustum(uint32_t orig_w, uint32_t orig_h,
                                                float orig_ar, float orig_fov_rad,
                                                float target_aspect, int fov_offset_deg);

/* Compute the native 16:9 vertical FOV (radians) matching the active 3D scene camera so that
 * 2D HUD world-to-screen projectors (func_005D9080: Co-op & Versus Friend AC emblems/arrows)
 * cancel RSX's 2D HUD squeeze across 16:10 (Vert+), 21:9 (Hor+), and 32:9 (Hor+):
 *  - Wider than 16:9 (Hor+): vertical FOV is unchanged; rebuilding VP at 16:9 scales P00 by
 *    target_ar / (16/9) = 1 / ui_rx, cancelling RSX's horizontal ui_rx squeeze.
 *  - Taller than 16:9 (Vert+, 16:10): un-applies the Vert+ vertical FOV expansion so P11
 *    scales by (16/9) / target_ar = 1 / ui_r, cancelling RSX's vertical ui_r squeeze. */
float camera_hud_projection_fov_rad(float cur_fov_rad, float cur_aspect);

/* Runtime hooks & live controls (no-op in ACV_CAMERA_UNIT_TEST builds). */
void  camera_install_hooks();
void  camera_set_config(AspectMode mode, int fov_offset_deg, bool user_rsx_aspect_override);
void  camera_set_online_locked(bool locked);
bool  camera_is_online_locked();
void  camera_update_window_size(unsigned win_w, unsigned win_h);
float camera_get_last_orig_fov_deg();
bool  camera_is_sniper_mode_active();

/* Full-screen 2D menu / Workshop / Paint / Decal / Emblem screen is open outside combat:
 * on non-16:9 displays (16:10, 21:9, 32:9) the frame is presented as a pixel-aligned 16:9
 * letterbox/pillarbox (rsx_d3d12_set_ui_letterbox) and the 3D cameras stay at native 16:9. */
void  camera_set_menu_letterbox(bool active);
bool  camera_get_menu_letterbox();

/* Multi-title runtime bridge (shared live Aspect/FOV/Letterbox state for sibling titles). */
float camera_get_target_aspect();
int   camera_get_fov_offset();
bool  camera_any_16x9_lock_active();
void  camera_publish_orig_fov_deg(float fov_deg);
void  camera_set_runtime_letterbox(bool sniper_active, bool cutscene_active);
void  camera_sync_backend_ui_letterbox();
void  camera_register_title_sync(void (*cb)());

/* Performance Mode (0=Off/Vanilla, 1=Balanced, 2=Max): live Dantelion2 draw-phase
 * budgeting shared across ACV and ACVD. Safe to call from any thread. */
void  camera_set_performance_mode(int mode);
int   camera_get_performance_mode();

/* Model & Shadow Detail (0=Vanilla, 1=High [LOD0 + 1.5x CSM], 2=Max [LOD0 + 2.0x CSM]):
 * live PPU-driven AC model LOD override & CSM shadow cascade distance scaling shared
 * across ACV and ACVD. Safe to call from any thread. */
void  camera_set_detail_level(int level);
int   camera_get_detail_level();

/* 4-pass 8-bit stable ascending LSD radix sort for Dantelion2 32-bit DRAWPHASE sort keys
 * (host C++ replacement for lifted func_010B7820 inside DrawThread func_001CA8F8).
 * Skips single-bucket byte passes in O(1) and writes sorted task indices [0..count-1]
 * into `out_indices`. `scratch_indices` must have capacity >= `count`. */
void  radix_sort_render_keys(const uint32_t* keys, uint32_t count,
                             uint32_t* out_indices, uint32_t* scratch_indices);

} // namespace acv
