#include "acv_camera.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

#if defined(_MSC_VER) && !defined(__clang__)
#  ifndef __builtin_expect
#    define __builtin_expect(x, v) (x)
#  endif
#  ifndef __builtin_bswap32
#    define __builtin_bswap32(x) _byteswap_ulong(x)
#  endif
#endif

#ifndef ACV_CAMERA_UNIT_TEST
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include "overed_title.h"
#  include "ps3emu/ppu_lift.h"
#  include "vm.h"
#  include "acv_devtools.h"
#  include "acv_game_calls.h"
extern "C" {
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_indirect_call(ppu_context* ctx);
void ps3_setenv(const char* name, const char* value);
void rsx_d3d12_set_ui_letterbox(int full_frame_16x9);
int  rsx_d3d12_ui_letterbox_active(void);
void rsx_d3d12_set_skip_zpass_fix(int on);
extern unsigned g_vm_inl_rd_lim, g_vm_inl_rd_hole;
}
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
#endif

namespace acv {

namespace {

constexpr float kNativeAspect = 16.0f / 9.0f;
constexpr float kPi           = 3.14159265358979323846f;
constexpr float kDegToRad     = kPi / 180.0f;
constexpr float kRadToDeg     = 180.0f / kPi;

inline bool ieq(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

} // namespace

float CameraFloatCache::resolve_original(uint32_t addr, uint32_t cur_bits, float cur_val)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].addr == addr) {
            if (entries[i].written_bits == cur_bits) {
                return entries[i].orig_val;
            }
            entries[i].orig_val = cur_val;
            entries[i].written_bits = cur_bits;
            return cur_val;
        }
    }
    return cur_val;
}

void CameraFloatCache::record_write(uint32_t addr, uint32_t written_bits, float orig_val)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].addr == addr) {
            entries[i].written_bits = written_bits;
            entries[i].orig_val = orig_val;
            return;
        }
    }
    for (int i = 0; i < kCapacity; ++i) {
        if (!entries[i].used) {
            entries[i] = Entry{ addr, written_bits, orig_val, true };
            return;
        }
    }
    const int slot = next_evict % kCapacity;
    next_evict = (slot + 1) % kCapacity;
    entries[slot] = Entry{ addr, written_bits, orig_val, true };
}

void CameraFloatCache::clear()
{
    for (int i = 0; i < kCapacity; ++i) entries[i] = Entry{};
    next_evict = 0;
}

void radix_sort_render_keys(const uint32_t* keys, uint32_t count,
                            uint32_t* out_indices, uint32_t* scratch_indices)
{
    if (count == 0 || !out_indices) return;
    if (count == 1 || !keys || !scratch_indices) {
        for (uint32_t i = 0; i < count; ++i) out_indices[i] = i;
        return;
    }
    uint32_t hist[4][256]{};
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t k = keys[i];
        out_indices[i] = i;
        ++hist[0][ k        & 0xFFu];
        ++hist[1][(k >>  8) & 0xFFu];
        ++hist[2][(k >> 16) & 0xFFu];
        ++hist[3][(k >> 24) & 0xFFu];
    }
    const uint32_t k0 = keys[0];
    uint32_t* src = out_indices;
    uint32_t* dst = scratch_indices;
    for (int pass = 0; pass < 4; ++pass) {
        const unsigned shift = static_cast<unsigned>(pass * 8);
        if (hist[pass][(k0 >> shift) & 0xFFu] == count) {
            continue;
        }
        uint32_t off[256];
        uint32_t sum = 0;
        for (int b = 0; b < 256; ++b) {
            const uint32_t c = hist[pass][b];
            off[b] = sum;
            sum += c;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t idx = src[i];
            const uint32_t byte = (keys[idx] >> shift) & 0xFFu;
            dst[off[byte]++] = idx;
        }
        std::swap(src, dst);
    }
    if (src != out_indices) {
        std::memcpy(out_indices, src, static_cast<size_t>(count) * sizeof(uint32_t));
    }
}

float RenderCtxFovCache::resolve_from_render_ctx(uint32_t render_ctx, float cur_fov_deg) const
{
    if (!std::isfinite(cur_fov_deg)) return cur_fov_deg;
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].render_ctx == render_ctx) {
            /* func_0019A738 writes fov_deg * (pi/180) into [render_ctx + 0x440], and
             * func_00196E40 converts it back via *(180/pi). Allow 0.05 deg tolerance for
             * IEEE-754 round-trip error (typically < 1e-4 deg). */
            if (std::fabs(cur_fov_deg - entries[i].written_fov_deg) <= 0.05f) {
                return entries[i].orig_fov_deg;
            }
            return cur_fov_deg;
        }
    }
    return cur_fov_deg;
}

void RenderCtxFovCache::record(uint32_t render_ctx, float written_fov_deg, float orig_fov_deg)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].render_ctx == render_ctx) {
            entries[i].written_fov_deg = written_fov_deg;
            entries[i].orig_fov_deg    = orig_fov_deg;
            return;
        }
    }
    for (int i = 0; i < kCapacity; ++i) {
        if (!entries[i].used) {
            entries[i] = Entry{ render_ctx, written_fov_deg, orig_fov_deg, true };
            return;
        }
    }
    const int slot = next_evict % kCapacity;
    next_evict = (slot + 1) % kCapacity;
    entries[slot] = Entry{ render_ctx, written_fov_deg, orig_fov_deg, true };
}

void RenderCtxFovCache::clear()
{
    for (int i = 0; i < kCapacity; ++i) entries[i] = Entry{};
    next_evict = 0;
}

const char* aspect_mode_label(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9 (Native)";
    case AspectMode::Deck16x10:  return "16:10 (Steam Deck)";
    case AspectMode::Ultra21x9:  return "21:9 (Ultrawide)";
    case AspectMode::Super32x9:  return "32:9 (Superwide)";
    case AspectMode::Auto:
    default:                     return "Auto (Window)";
    }
}

const char* aspect_mode_short_label(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9";
    case AspectMode::Deck16x10:  return "16:10";
    case AspectMode::Ultra21x9:  return "21:9";
    case AspectMode::Super32x9:  return "32:9";
    case AspectMode::Auto:
    default:                     return "Auto";
    }
}

const char* aspect_mode_to_ini(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9";
    case AspectMode::Deck16x10:  return "16:10";
    case AspectMode::Ultra21x9:  return "21:9";
    case AspectMode::Super32x9:  return "32:9";
    case AspectMode::Auto:
    default:                     return "auto";
    }
}

AspectMode aspect_mode_from_ini(const char* s)
{
    if (!s || !*s) return AspectMode::Auto;
    if (ieq(s, "16:9")  || ieq(s, "16x9")  || ieq(s, "native") || ieq(s, "1")) return AspectMode::Native16x9;
    if (ieq(s, "16:10") || ieq(s, "16x10") || ieq(s, "deck")   || ieq(s, "2")) return AspectMode::Deck16x10;
    if (ieq(s, "21:9")  || ieq(s, "21x9")  || ieq(s, "ultra")  || ieq(s, "3")) return AspectMode::Ultra21x9;
    if (ieq(s, "32:9")  || ieq(s, "32x9")  || ieq(s, "super")  || ieq(s, "4")) return AspectMode::Super32x9;
    return AspectMode::Auto;
}

int clamp_fov_offset(int fov_offset_deg)
{
    return std::clamp(fov_offset_deg, -10, 25);
}

std::string fov_offset_label(int fov_offset_deg)
{
    const int v = clamp_fov_offset(fov_offset_deg);
    if (v == 0) return "0 deg";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+d deg", v);
    return buf;
}

float camera_resolve_target_aspect(AspectMode mode, unsigned win_w, unsigned win_h,
                                   std::string* out_rsx_aspect_spec)
{
    auto set_spec = [&](const std::string& s) {
        if (out_rsx_aspect_spec) *out_rsx_aspect_spec = s;
    };

    switch (mode) {
    case AspectMode::Native16x9:
        set_spec("");
        return kNativeAspect;
    case AspectMode::Deck16x10:
        set_spec("16:10");
        return 1.6f;
    case AspectMode::Ultra21x9:
        set_spec("21:9");
        return 21.0f / 9.0f;
    case AspectMode::Super32x9:
        set_spec("32:9");
        return 32.0f / 9.0f;
    case AspectMode::Auto:
    default: {
        if (win_w == 0u || win_h == 0u) {
            set_spec("");
            return kNativeAspect;
        }
        const float raw = static_cast<float>(win_w) / static_cast<float>(win_h);
        const float clamped = std::clamp(raw, 4.0f / 3.0f, 3.60f);
        if (std::fabs(clamped - kNativeAspect) <= 0.015f) {
            set_spec("");
            return kNativeAspect;
        }
        if (std::fabs(clamped - 1.6f) <= 0.005f) {
            set_spec("16:10");
            return 1.6f;
        }
        char spec[40];
        if (std::fabs(raw - clamped) <= 0.001f) {
            std::snprintf(spec, sizeof(spec), "%u:%u", win_w, win_h);
        } else {
            std::snprintf(spec, sizeof(spec), "%.4f", static_cast<double>(clamped));
        }
        set_spec(spec);
        return clamped;
    }
    }
}

float camera_effective_target_aspect(float target_aspect, bool ui_letterbox_16x9)
{
    /* Both taller (16:10 letterbox) and wider (21:9 / 32:9 pillarbox) targets keep their
     * 3D cameras at native 16:9 while a full-frame 2D/menu screen is presented at 16:9. */
    if (ui_letterbox_16x9 && std::isfinite(target_aspect) &&
        std::fabs(target_aspect - kNativeAspect) > 0.01f) {
        return kNativeAspect;
    }
    return target_aspect;
}

CameraProjectionResult camera_compute_projection(float orig_aspect, float orig_fov_deg,
                                                 float target_aspect, int fov_offset_deg)
{
    CameraProjectionResult out;
    out.aspect    = orig_aspect;
    out.fov_y_deg = orig_fov_deg;
    out.modified  = false;

    if (!std::isfinite(orig_aspect) || !std::isfinite(orig_fov_deg)) return out;
    /* Touch every non-square 3D scene camera: the main 16:9 view and wide sub-viewports
     * such as Workshop's 1280x542 (2.3616) AC preview. 1:1 shadow/env/cube maps stay untouched. */
    if (orig_aspect < 1.15f || orig_aspect > 3.50f) return out;
    if (orig_fov_deg < 3.0f || orig_fov_deg > 140.0f) return out;

    const float clamped_target =
        (std::isfinite(target_aspect) && target_aspect >= 1.25f && target_aspect <= 3.65f)
            ? target_aspect
            : kNativeAspect;
    const int clamped_off = clamp_fov_offset(fov_offset_deg);
    /* Main full-screen widescreen gameplay cameras (the only ones the custom FOV offset applies to). */
    const bool main_camera = (orig_aspect >= 1.55f && orig_aspect <= 1.95f);

    float eff_aspect = orig_aspect;
    float eff_fov    = orig_fov_deg;

    /* The whole 1280x720 frame is presented at clamped_target instead of 16:9, so every
     * camera's aspect scales by the same factor (reduces to clamped_target for a 16:9 camera). */
    if (std::fabs(clamped_target - kNativeAspect) > 0.01f) {
        eff_aspect = orig_aspect * (clamped_target / kNativeAspect);
        if (clamped_target < kNativeAspect) {
            /* Vert+ for taller-than-16:9 displays (e.g. Steam Deck 16:10):
             * preserve the full authored horizontal FOV so nothing is cropped on left/right. */
            const float half_orig = 0.5f * orig_fov_deg * kDegToRad;
            const float tan_new   = std::tan(half_orig) * (kNativeAspect / clamped_target);
            eff_fov = 2.0f * std::atan(tan_new) * kRadToDeg;
        }
        /* For wider-than-16:9 (21:9, 32:9): Hor+ keeps eff_fov unchanged and widens horizontal FOV. */
    }

    if (clamped_off != 0 && main_camera) {
        /* Taper custom FOV offset smoothly below 35 deg so Sniper/Scope zooms preserve magnification. */
        const float zoom_t = std::clamp((orig_fov_deg - 20.0f) / 15.0f, 0.0f, 1.0f);
        eff_fov += static_cast<float>(clamped_off) * zoom_t;
    }

    /* Guard against degenerate projection matrices; preserve narrow vanilla zooms if unmodified. */
    const float min_fov = std::min(orig_fov_deg, 20.0f);
    eff_fov = std::clamp(eff_fov, min_fov, 110.0f);

    const bool changed = (std::fabs(eff_aspect - orig_aspect) > 1e-4f) ||
                         (std::fabs(eff_fov - orig_fov_deg) > 1e-3f);
    out.aspect    = eff_aspect;
    out.fov_y_deg = eff_fov;
    out.modified  = changed;
    return out;
}

uint32_t camera_compute_cull_width(uint32_t orig_w, uint32_t orig_h, float target_aspect)
{
    if (orig_w == 0u || orig_h == 0u) return orig_w;
    const float orig_ar = static_cast<float>(orig_w) / static_cast<float>(orig_h);
    /* Only adjust 16:9-class scene/occlusion buffers (e.g. 320x180, 1280x720). */
    if (orig_ar < 1.55f || orig_ar > 1.95f) return orig_w;
    const float clamped_target =
        (std::isfinite(target_aspect) && target_aspect >= 1.25f && target_aspect <= 3.65f)
            ? target_aspect
            : kNativeAspect;
    if (std::fabs(clamped_target - kNativeAspect) <= 0.01f) return orig_w;
    const float scaled = std::round(static_cast<float>(orig_h) * clamped_target);
    const uint32_t out_w = static_cast<uint32_t>(std::clamp(scaled, 16.0f, 16384.0f));
    return out_w;
}

WorldFrustumResult camera_compute_world_frustum(uint32_t orig_w, uint32_t orig_h,
                                                float orig_ar, float orig_fov_rad,
                                                float target_aspect, int fov_offset_deg)
{
    WorldFrustumResult out;
    out.width     = orig_w;
    out.fov_y_rad = orig_fov_rad;
    out.modified  = false;

    if (orig_w == 0u || orig_h == 0u) return out;
    if (!std::isfinite(orig_ar) || !std::isfinite(orig_fov_rad) ||
        orig_fov_rad < 0.05f || orig_fov_rad > 2.5f) {
        return out;
    }
    const float buf_ar = static_cast<float>(orig_w) / static_cast<float>(orig_h);
    if (buf_ar < 1.55f || buf_ar > 1.95f) return out;

    const float orig_fov_deg = orig_fov_rad * kRadToDeg;
    const CameraProjectionResult proj =
        camera_compute_projection(orig_ar, orig_fov_deg, target_aspect, fov_offset_deg);
    const uint32_t new_w = camera_compute_cull_width(orig_w, orig_h, target_aspect);
    const float new_fov_rad = proj.modified ? (proj.fov_y_deg * kDegToRad) : orig_fov_rad;

    if (new_w == orig_w && std::fabs(new_fov_rad - orig_fov_rad) <= 1e-4f) {
        return out;
    }
    out.width     = new_w;
    out.fov_y_rad = new_fov_rad;
    out.modified  = true;
    return out;
}

float camera_hud_projection_fov_rad(float cur_fov_rad, float cur_aspect)
{
    if (!std::isfinite(cur_fov_rad) || cur_fov_rad <= 0.01f || cur_fov_rad >= 3.10f) {
        return cur_fov_rad;
    }
    if (!std::isfinite(cur_aspect) || cur_aspect < 1.15f || cur_aspect >= kNativeAspect - 0.01f) {
        /* Hor+ (21:9, 32:9) and native 16:9 preserve vertical FOV unchanged. */
        return cur_fov_rad;
    }
    /* Vert+ (e.g. 16:10): undo tan(fov_3d/2) = tan(fov_16x9/2) * (16/9 / cur_aspect). */
    const float tan_native = std::tan(cur_fov_rad * 0.5f) * (cur_aspect / kNativeAspect);
    return std::clamp(2.0f * std::atan(tan_native), 0.02f, 3.05f);
}

#ifndef ACV_CAMERA_UNIT_TEST

namespace {

inline const overed::SkuCameraTable& active_acv_camera_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acv).camera;
}

#define kAddrCamDescGetView   (active_acv_camera_table().cam_desc_get_view_ea)
#define kAddrDrawExecThunk    (active_acv_camera_table().draw_exec_thunk_ea)
#define kAddrDrawExec         (active_acv_camera_table().draw_exec_ea)
#define kAddrSceneCullMain    (active_acv_camera_table().scene_cull_main_ea)
#define kAddrSceneDispatch    (active_acv_camera_table().scene_dispatch_ea)
#define kAddrSceneDispatchT1  (active_acv_camera_table().scene_dispatch_t1_ea)
#define kAddrSceneDispatchT2  (active_acv_camera_table().scene_dispatch_t2_ea)
#define kAddrSceneClearCombat (active_acv_camera_table().scene_clear_combat_ea)
#define kAddrSceneClearGarage (active_acv_camera_table().scene_clear_garage_ea)
#define kAddrOccUpdate        (active_acv_camera_table().occ_update_ea)
#define kAddrOccUpdateThunk   (active_acv_camera_table().occ_update_thunk_ea)
#define kAddrWorldFrustum     (active_acv_camera_table().world_frustum_ea)
#define kAddrHudPassDraw      (active_acv_camera_table().hud_pass_draw_ea)
#define kAddrFriendEmblemCoop (active_acv_camera_table().friend_emblem_coop_ea)
#define kAddrFriendEmblemVs   (active_acv_camera_table().friend_emblem_vs_ea)
#define kAddrCombatCsmSplit   (active_acv_camera_table().combat_csm_split_ea)
#define kVtblSniperModeHud    (active_acv_camera_table().vtbl_sniper_mode_hud)
#define kAddrAuxOccRebuild    (active_acv_camera_table().aux_occ_rebuild_ea)
#define kLrSetNearFarCaller   (active_acv_camera_table().lr_set_near_far_caller)
constexpr uint32_t kCamScratchOffset    = 0x70000u;    /* unused 4 KB page under VM_HLE_INJECT_BASE */
constexpr uint32_t kCamScratchSlotCount = 32u;
constexpr uint32_t kCamScratchSlotBytes = 128u;        /* 32 * 128 = 4096 bytes */

std::mutex g_cam_cfg_mtx;
AspectMode g_mode                = AspectMode::Auto;
bool       g_user_rsx_override   = false;
unsigned   g_win_w               = 1280u;
unsigned   g_win_h               = 720u;
std::string g_applied_rsx_spec;
bool        g_rsx_spec_initialized = false;

std::atomic<float> g_target_aspect{kNativeAspect};
std::atomic<bool>  g_menu_letterbox{true};
std::atomic<bool>  g_sniper_letterbox{false};
std::atomic<bool>  g_cutscene_letterbox{false};

inline bool any_16x9_lock_active()
{
    return g_menu_letterbox.load(std::memory_order_acquire) ||
           g_sniper_letterbox.load(std::memory_order_acquire) ||
           g_cutscene_letterbox.load(std::memory_order_acquire);
}

std::atomic<void(*)()> g_title_sync_cb{nullptr};

inline void notify_title_camera_sync()
{
    if (auto cb = g_title_sync_cb.load(std::memory_order_acquire)) {
        cb();
    }
}

inline void sync_backend_ui_letterbox()
{
    rsx_d3d12_set_ui_letterbox(any_16x9_lock_active() ? 1 : 0);
    notify_title_camera_sync();
}
std::atomic<int>   g_fov_offset{0};
std::atomic<bool>  g_fov_online_locked{false};
std::atomic<float> g_last_orig_fov_deg{45.0f};
std::atomic<int>   g_performance_mode{0}; /* 0=Off, 1=Balanced, 2=Max */
std::atomic<int>   g_detail_level{0};     /* 0=Vanilla, 1=High, 2=Max */

/* Accessed on ACV's main and render PPU threads (protected by mutex). */
std::mutex        g_cache_mtx;
CameraFloatCache  g_aspect_cache{};
RenderCtxFovCache g_rctx_fov_cache{};

std::once_flag        g_scratch_once;
uint32_t              g_scratch_base = 0u;
std::atomic<uint32_t> g_scratch_slot{0u};

uint32_t ensure_cam_scratch_base()
{
    std::call_once(g_scratch_once, []() {
        const uint32_t ea = VM_HLE_INJECT_BASE + kCamScratchOffset;
        const uint32_t sz = kCamScratchSlotCount * kCamScratchSlotBytes;
        if (vm_commit(ea, sz) == CELL_OK) {
            std::memset(vm_base + ea, 0, sz);
            g_scratch_base = ea;
        }
    });
    return g_scratch_base;
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xE0000000u && (ea & 3u) == 0u;
}

inline uint32_t float_to_bits(float v)
{
    uint32_t b = 0u;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

inline float bits_to_float(uint32_t b)
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

bool camera_trace_enabled()
{
    static int s_trace = -1;
    if (s_trace < 0) {
        const char* e = std::getenv("ACV_CAMERA_TRACE");
        s_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return s_trace != 0;
}

float parse_env_aspect_fallback(const char* s)
{
    if (!s || !*s) return kNativeAspect;
    char* end = nullptr;
    double a = std::strtod(s, &end);
    if (end && (*end == ':' || *end == 'x' || *end == 'X' || *end == '/')) {
        const double b = std::strtod(end + 1, nullptr);
        a = (b > 0.0) ? (a / b) : 0.0;
    }
    if (a >= 0.5 && a <= 8.0) return static_cast<float>(a);
    return kNativeAspect;
}

void sync_aspect_locked()
{
    if (g_user_rsx_override) {
        const float env_ar = parse_env_aspect_fallback(std::getenv("RSX_ASPECT"));
        g_target_aspect.store(env_ar, std::memory_order_release);
        return;
    }
    std::string spec;
    const float ar = camera_resolve_target_aspect(g_mode, g_win_w, g_win_h, &spec);
    g_target_aspect.store(ar, std::memory_order_release);
    if (!g_rsx_spec_initialized || spec != g_applied_rsx_spec) {
        g_applied_rsx_spec = spec;
        g_rsx_spec_initialized = true;
        ps3_setenv("RSX_ASPECT", spec.c_str());
        ps3_setenv("ACV_LAUNCHER_ASPECT", "1");
    }
}

void hook_cam_desc_get_view(ppu_context* ctx)
{
    /* Verify we were invoked via func_0019A738's exact bctrl call site:
     *   r31 == r4 (cam_desc)
     *   r20 == render_ctx, r21 == (r20 + 0x400) & 0xFFFFFFFF
     *   r3  == (r1 + 0x130) & 0xFFFFFFFF
     * Works identically in monolithic and OVEREDV_SPLIT (DS_NO_SHADOW_STACK) builds. */
    const uint32_t cam_desc    = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r31         = static_cast<uint32_t>(ctx->gpr[31]);
    const uint32_t render_ctx  = static_cast<uint32_t>(ctx->gpr[20]);
    const uint32_t r21         = static_cast<uint32_t>(ctx->gpr[21]);
    const uint32_t r3          = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t expected_r3 = static_cast<uint32_t>(ctx->gpr[1] + 0x130u);
    const bool from_set_camera =
        (cam_desc == r31 &&
         r3 == expected_r3 &&
         valid_guest_ptr(cam_desc) &&
         valid_guest_ptr(render_ctx) &&
         r21 == static_cast<uint32_t>(render_ctx + 0x400u));
    const uint32_t caller_lr = from_set_camera
        ? static_cast<uint32_t>(vm_read64(ctx->gpr[1] + 0x540u))
        : 0u;

    /* Run the real view-matrix builder on the untouched guest CamDesc first. */
    func_00DC3BF8(ctx);

    if (!from_set_camera) return;

    const uint32_t is_ortho    = vm_read32(cam_desc + 0x48u);
    const uint32_t cur_fv_bits = vm_read32(cam_desc + 0x40u);
    const float    cur_fv      = bits_to_float(cur_fv_bits);

    if (is_ortho != 0u) {
        /* func_0019A738 still writes [cam_desc + 0x40] * deg2rad into [render_ctx + 0x440]
         * on the ortho path; refresh render_ctx state so stale perspective data never lingers. */
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_rctx_fov_cache.record(render_ctx, cur_fv, cur_fv);
        return;
    }

    const uint32_t aspect_ea   = render_ctx + 0x4C0u;
    const uint32_t cur_ar_bits = vm_read32(aspect_ea);
    const float    cur_ar      = bits_to_float(cur_ar_bits);

    float orig_ar = cur_ar;
    float orig_fv = cur_fv;
    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        orig_ar = g_aspect_cache.resolve_original(aspect_ea, cur_ar_bits, cur_ar);
        if (caller_lr == kLrSetNearFarCaller) {
            /* func_0019AD40 (SetNearFar) populated stack cam_desc + 0x40 via func_00196E40
             * from [render_ctx + 0x440], which already carries our previous effective FOV. */
            orig_fv = g_rctx_fov_cache.resolve_from_render_ctx(render_ctx, cur_fv);
        }
    }

    if (orig_ar >= 1.55f && orig_ar <= 1.95f && orig_fv >= 3.0f && orig_fv <= 140.0f) {
        g_last_orig_fov_deg.store(orig_fv, std::memory_order_release);
    }

    const bool  lock_16x9 = any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0);
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        lock_16x9);
    /* Keep authored native FOV during cutscenes, Sniper Mode, 16:9 menus, and competitive online modes. */
    const bool  lock_fov  = lock_16x9 || g_fov_online_locked.load(std::memory_order_acquire);
    const int   fov_off   = lock_fov ? 0 : g_fov_offset.load(std::memory_order_acquire);
    const auto  res       = camera_compute_projection(orig_ar, orig_fv, target_ar, fov_off);

    const uint32_t new_ar_bits = float_to_bits(res.aspect);
    const uint32_t new_fv_bits = float_to_bits(res.fov_y_deg);
    if (new_ar_bits != cur_ar_bits) {
        vm_write32(aspect_ea, new_ar_bits);
    }

    /* Never mutate the caller's guest CamDesc in place: other render passes (Workshop,
     * post-FX, UI 3D) copy persistent heap CamDescs via func_00DC3FA8/func_00DC3B08.
     * Instead, redirect func_0019A738's callee-saved r31 (used only for +0x48 and +0x40
     * before func_0019A738 restores caller r31) to a scratch copy in HLE inject space. */
    float recorded_written_fv = cur_fv;
    if (new_fv_bits != cur_fv_bits) {
        const uint32_t scratch_base = ensure_cam_scratch_base();
        if (scratch_base != 0u) {
            const uint32_t slot = g_scratch_slot.fetch_add(1u, std::memory_order_relaxed) &
                                  (kCamScratchSlotCount - 1u);
            const uint32_t scratch_ea = scratch_base + slot * kCamScratchSlotBytes;
            vm_write32(scratch_ea + 0x40u, new_fv_bits);
            vm_write32(scratch_ea + 0x48u, 0u);
            ctx->gpr[31] = scratch_ea;
            recorded_written_fv = res.fov_y_deg;
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_rctx_fov_cache.record(render_ctx, recorded_written_fv, orig_fv);
        if (res.modified || new_ar_bits != cur_ar_bits) {
            g_aspect_cache.record_write(aspect_ea, new_ar_bits, orig_ar);
        }
    }
    if (valid_guest_ptr(cam_desc)) {
        devtools_record_camera(
            bits_to_float(vm_read32(cam_desc + 0x10u)),
            bits_to_float(vm_read32(cam_desc + 0x14u)),
            bits_to_float(vm_read32(cam_desc + 0x18u)),
            recorded_written_fv,
            res.aspect);
    }

    if (camera_trace_enabled()) {
        static std::mutex s_trace_mtx;
        static int s_log_count = 0;
        static uint32_t s_seen_lrs[32]{};
        static int s_seen_cnt[32]{};
        static int s_num_lrs = 0;
        std::lock_guard<std::mutex> tlk(s_trace_mtx);
        int slot = -1;
        for (int i = 0; i < s_num_lrs; ++i) {
            if (s_seen_lrs[i] == caller_lr) { slot = i; break; }
        }
        if (slot < 0 && s_num_lrs < 32) {
            slot = s_num_lrs++;
            s_seen_lrs[slot] = caller_lr;
            s_seen_cnt[slot] = 0;
        }
        const bool print_it = (slot >= 0 && s_seen_cnt[slot] < 6) || (s_log_count % 1000 == 0);
        if (slot >= 0) s_seen_cnt[slot]++;
        if (print_it) {
            const float near_z = bits_to_float(vm_read32(render_ctx + 0x444u));
            const float far_z  = bits_to_float(vm_read32(render_ctx + 0x448u));
            std::printf("[ACV-Camera] #%06d lr=0x%08X rctx=0x%08X ar=%.4f->%.4f cur_fv=%.2f orig_fv=%.2f->%.2f z=[%.2f,%.1f] off=%+d\n",
                        s_log_count, caller_lr, render_ctx,
                        static_cast<double>(orig_ar), static_cast<double>(res.aspect),
                        static_cast<double>(cur_fv), static_cast<double>(orig_fv),
                        static_cast<double>(recorded_written_fv),
                        static_cast<double>(near_z), static_cast<double>(far_z), fov_off);
            std::fflush(stdout);
        }
        s_log_count++;
    }
}

/* Resolve ACV's global occlusion-culling slot entry (occ_base + idx * 0x350) from TOC r2.
 * Returns 0 if TOC or indices are out of valid guest range. */
uint32_t resolve_occ_mgr_entry(uint64_t r2, int32_t explicit_idx, uint32_t* out_idx = nullptr)
{
    const uint32_t toc_ea = static_cast<uint32_t>(r2 - 0x6D40ull);
    if (!valid_guest_ptr(toc_ea)) return 0u;
    const uint32_t r30 = vm_read32(toc_ea);
    if (!valid_guest_ptr(r30)) return 0u;
    const uint32_t base_ptr_ea = r30 - 0x7F34u;
    if (!valid_guest_ptr(base_ptr_ea)) return 0u;
    const uint32_t occ_base = vm_read32(base_ptr_ea);
    if (!valid_guest_ptr(occ_base)) return 0u;

    uint32_t idx = 0u;
    if (explicit_idx >= 0) {
        idx = static_cast<uint32_t>(explicit_idx);
    } else {
        const uint32_t idx_ptr_ea = r30 - 0x8000u;
        if (!valid_guest_ptr(idx_ptr_ea)) return 0u;
        const uint32_t idx_ptr = vm_read32(idx_ptr_ea);
        if (!valid_guest_ptr(idx_ptr)) return 0u;
        idx = vm_read32(idx_ptr);
    }
    if (idx > 64u) return 0u;
    if (out_idx) *out_idx = idx;
    const uint32_t occ_mgr = occ_base + idx * 0x350u;
    return valid_guest_ptr(occ_mgr) ? occ_mgr : 0u;
}

/* Temporarily scale a guest width/height pair so DLFrustum::BuildPerspective (func_00212EE0)
 * builds its occlusion/frustum projection matrix at the exact effective target aspect instead
 * of hardcoded 16:9 (320/180 or 1280/720), then restore the original guest width on exit. */
struct ScopedGuestCullWidth {
    uint32_t ea     = 0u;
    uint32_t orig_w = 0u;
    bool     active = false;

    ScopedGuestCullWidth(uint32_t w_ea, uint32_t h_ea, float target_ar)
    {
        if (!valid_guest_ptr(w_ea) || !valid_guest_ptr(h_ea)) return;
        const uint32_t ow = vm_read32(w_ea);
        const uint32_t oh = vm_read32(h_ea);
        const uint32_t nw = camera_compute_cull_width(ow, oh, target_ar);
        if (nw != ow) {
            ea     = w_ea;
            orig_w = ow;
            active = true;
            vm_write32(ea, nw);
        }
    }

    ~ScopedGuestCullWidth()
    {
        if (active) {
            vm_write32(ea, orig_w);
        }
    }
};

void trace_cull_hook(const char* name, uint32_t occ_mgr, uint32_t render_ctx,
                     float target_ar, float ar_before, float ar_after,
                     uint32_t occ_w_orig, uint32_t occ_w_new)
{
    if (!camera_trace_enabled()) return;
    static std::mutex s_mtx;
    static const char* s_names[8]{};
    static int s_counts[8]{};
    static int s_num = 0;
    std::lock_guard<std::mutex> lk(s_mtx);
    int slot = -1;
    for (int i = 0; i < s_num; ++i) {
        if (s_names[i] == name) { slot = i; break; }
    }
    if (slot < 0 && s_num < 8) {
        slot = s_num++;
        s_names[slot] = name;
        s_counts[slot] = 0;
    }
    const int c = (slot >= 0) ? s_counts[slot]++ : 0;
    if (c < 12 || (c % 1000) == 0) {
        std::printf("[ACV-Camera-Cull] %s #%05d occ=0x%08X rctx=0x%08X target=%.4f occ_w=%u->%u rctx_ar=%.4f->%.4f\n",
                    name, c, occ_mgr, render_ctx,
                    static_cast<double>(target_ar), occ_w_orig, occ_w_new,
                    static_cast<double>(ar_before), static_cast<double>(ar_after));
        std::fflush(stdout);
    }
}

void run_scene_cull_with_aspect(ppu_context* ctx, const char* tag, void (*orig)(ppu_context*))
{
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = resolve_occ_mgr_entry(ctx->gpr[2], -1);

    const bool has_rctx = valid_guest_ptr(render_ctx);
    const float ar_before = has_rctx ? bits_to_float(vm_read32(render_ctx + 0x4C0u)) : 0.0f;
    const uint32_t fov_before = has_rctx ? vm_read32(render_ctx + 0x440u) : 0u;
    const bool need_aspect_fix = (std::fabs(target_ar - kNativeAspect) > 0.01f);

    /* Preserve the full camera projection & frustum block [render_ctx + 0x4C0..+0x65F]
     * built by func_0019A738 so func_00A27BEC's hardcoded 1280x720 func_00212EE0 call
     * at the end of func_00A3CC1C/func_00A3CC34 cannot clobber the main camera aspect back to 16:9. */
    uint8_t saved_proj_block[0x1A0]{};
    const bool restore_proj = need_aspect_fix && has_rctx &&
                              std::fabs(ar_before - target_ar) < 0.05f;
    if (restore_proj) {
        std::memcpy(saved_proj_block, vm_base + render_ctx + 0x4C0u, sizeof(saved_proj_block));
    }

    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        /* Fix BOTH the occlusion depth buffer projection (func_0105D654 reads
         * [occ_mgr+0x30C]/[+0x310]) AND the copied scene size (func_0105D330 reads
         * [occ_mgr+0x230]/[+0x234] copied from [render_ctx+0x44C]/[+0x450]). */
        ScopedGuestCullWidth sc_occ(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                    occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(has_rctx ? render_ctx + 0x44Cu : 0u,
                                     has_rctx ? render_ctx + 0x450u : 0u, target_ar);
        orig(ctx);
    }

    const float ar_after = has_rctx ? bits_to_float(vm_read32(render_ctx + 0x4C0u)) : 0.0f;
    if (restore_proj && vm_read32(render_ctx + 0x440u) == fov_before &&
        std::fabs(ar_after - target_ar) > 0.02f) {
        std::memcpy(vm_base + render_ctx + 0x4C0u, saved_proj_block, sizeof(saved_proj_block));
    }
    const uint32_t occ_w_new = occ_mgr ? camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar) : 0u;
    trace_cull_hook(tag, occ_mgr, render_ctx, target_ar, ar_before, ar_after, occ_w_orig, occ_w_new);
}

void hook_scene_cull_a3cc1c(ppu_context* ctx)
{
    run_scene_cull_with_aspect(ctx, "A3CC1C", func_00A3CC1C);
}

/* Performance Mode draw-phase skip masks for ACV (BLUS30516):
 *   Balanced (1): skips CSM shadow cascades (phases 1..4), screen-space pre-shadow (phase 8),
 *                 and velocity map (phase 32). Keeps Z-prepass (phase 7) intact so water,
 *                 reflections, decals, rotor blades (phase 31), and rain/trails (phase 41)
 *                 render with 100% vanilla depth/lighting accuracy and zero flicker.
 *   Max      (2): Balanced + skips phase 41 (rain, bullet trails, projectiles, heat distortion)
 *                 while keeping Z-prepass (phase 7) intact so water never flickers. */
constexpr uint64_t kAcvPerfMaskBalanced = (1ULL << 1u) | (1ULL << 2u) | (1ULL << 3u) | (1ULL << 4u) |
                                          (1ULL << 8u) | (1ULL << 32u);
constexpr uint64_t kAcvPerfMaskMax      = kAcvPerfMaskBalanced | (1ULL << 41u);

uint64_t active_acv_skip_phase_mask()
{
    static int      s_env_checked = 0;
    static uint64_t s_env_mask    = 0ULL;
    static bool     s_has_env     = false;
    if (!s_env_checked) {
        s_env_checked = 1;
        const char* e = std::getenv("ACV_SKIP_PHASES");
        if (e && *e) {
            s_env_mask = std::strtoull(e, nullptr, 16);
            s_has_env  = true;
        }
    }
    if (s_has_env) return s_env_mask;
    const int mode = g_performance_mode.load(std::memory_order_acquire);
    if (mode >= 2) return kAcvPerfMaskMax;
    if (mode == 1) return kAcvPerfMaskBalanced;
    return 0ULL;
}

inline uint32_t fast_vm_read32(uint32_t ea)
{
    if (__builtin_expect(ea - 0x10000u < g_vm_inl_rd_lim && ea != g_vm_inl_rd_hole, 1)) {
        uint32_t v;
        std::memcpy(&v, vm_base + ea, sizeof(v));
        return __builtin_bswap32(v);
    }
    return vm_read32(ea);
}

inline void drain_trampoline_camera(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}

void native_exec_render_queue_1c9a38(ppu_context* ctx, uint32_t rq, uint32_t draw_ctx, uint32_t toc_r30)
{
    const int32_t cnt = static_cast<int32_t>(fast_vm_read32(rq + 0x08u));
    if (cnt == 0) return;

    const uint64_t saved_r22 = ctx->gpr[22];
    const uint64_t saved_r23 = ctx->gpr[23];
    const uint64_t saved_r24 = ctx->gpr[24];
    const uint64_t saved_r25 = ctx->gpr[25];
    const uint64_t saved_r26 = ctx->gpr[26];
    const uint64_t saved_r27 = ctx->gpr[27];
    const uint64_t saved_r28 = ctx->gpr[28];
    const uint64_t saved_r29 = ctx->gpr[29];
    const uint64_t saved_r30 = ctx->gpr[30];
    const uint64_t saved_r31 = ctx->gpr[31];
    const uint64_t saved_lr  = ctx->lr;
    const uint8_t  saved_cr4 = ctx->crf[4];
    const uint64_t sp0       = ctx->gpr[1];
    const uint64_t sp1       = sp0 - 0xC0ULL;
    vm_write64(static_cast<uint32_t>(sp1), sp0);
    vm_write64(static_cast<uint32_t>(sp1 + 0xD0ULL), saved_lr);
    ctx->gpr[1] = sp1;

    const uint32_t tasks_ea   = fast_vm_read32(rq + 0x24u);
    const uint32_t keys_ea    = fast_vm_read32(rq + 0x28u);
    const uint32_t idx_out_ea = fast_vm_read32(toc_r30 - 0x7FD0u);

    if (cnt > 0 && cnt <= 65536 &&
        valid_guest_ptr(tasks_ea) && valid_guest_ptr(keys_ea) && valid_guest_ptr(idx_out_ea)) {
        const uint32_t ucnt = static_cast<uint32_t>(cnt);
        thread_local std::vector<uint32_t> tl_keys;
        thread_local std::vector<uint32_t> tl_idx;
        thread_local std::vector<uint32_t> tl_tmp;
        if (tl_keys.size() < ucnt) {
            tl_keys.resize(ucnt);
            tl_idx.resize(ucnt);
            tl_tmp.resize(ucnt);
        }
        if (__builtin_expect(keys_ea - 0x10000u < g_vm_inl_rd_lim &&
                             (keys_ea + ucnt * 4u) - 0x10000u < g_vm_inl_rd_lim, 1)) {
            const uint8_t* kp = vm_base + keys_ea;
            for (uint32_t i = 0; i < ucnt; ++i) {
                uint32_t v;
                std::memcpy(&v, kp + i * 4u, 4u);
                tl_keys[i] = __builtin_bswap32(v);
            }
        } else {
            for (uint32_t i = 0; i < ucnt; ++i) {
                tl_keys[i] = fast_vm_read32(keys_ea + i * 4u);
            }
        }

        radix_sort_render_keys(tl_keys.data(), ucnt, tl_idx.data(), tl_tmp.data());

        /* Mirror sorted big-endian index table into guest [toc_r30 - 0x7FD0] */
        for (uint32_t i = 0; i < ucnt; ++i) {
            vm_write32(idx_out_ea + i * 4u, tl_idx[i]);
        }

        vm_write32(rq + 0x10u, 0xFFFFFFFFu);

        int32_t cur_phase = -1;
        for (uint32_t step = 0; step < ucnt; ++step) {
            uint32_t idx = fast_vm_read32(idx_out_ea + step * 4u);
            const uint32_t cur_keys_ea = fast_vm_read32(rq + 0x28u);
            const uint32_t key = fast_vm_read32(cur_keys_ea + idx * 4u);
            const int32_t phase = static_cast<int32_t>(key >> 26u);
            if (cur_phase != phase) {
                cur_phase = phase;
                const uint32_t phase_tbl = fast_vm_read32(rq + 0x1Cu);
                vm_write32(rq + 0x10u, static_cast<uint32_t>(cur_phase));
                const uint32_t phase_val = valid_guest_ptr(phase_tbl)
                    ? fast_vm_read32(phase_tbl + static_cast<uint32_t>(cur_phase) * 12u + 4u)
                    : 0u;
                vm_write32(draw_ctx + 0x920u, static_cast<uint32_t>(cur_phase));
                vm_write32(draw_ctx + 0x91Cu, phase_val);
                ctx->gpr[3] = draw_ctx;
                ctx->lr = 0x001C9B6Cu;
                func_00199738(ctx);
                drain_trampoline_camera(ctx);
                idx = fast_vm_read32(idx_out_ea + step * 4u);
            }

            const uint32_t task_ea = tasks_ea + idx * 12u;
            const uint32_t obj_ea  = fast_vm_read32(task_ea + 0u);
            const uint32_t arg1    = fast_vm_read32(task_ea + 4u);
            const uint32_t arg2    = fast_vm_read32(task_ea + 8u);
            vm_write32(draw_ctx + 0x968u, arg1);
            vm_write32(draw_ctx + 0x96Cu, arg2);
            if (!valid_guest_ptr(obj_ea)) continue;
            const uint32_t vtbl_ea = fast_vm_read32(obj_ea);
            if (!valid_guest_ptr(vtbl_ea)) continue;
            const uint32_t opd_ea  = fast_vm_read32(vtbl_ea + 8u);
            if (!valid_guest_ptr(opd_ea)) continue;
            const uint32_t fn_ea   = fast_vm_read32(opd_ea + 0u);
            const uint32_t fn_toc  = fast_vm_read32(opd_ea + 4u);

            const uint64_t caller_toc = ctx->gpr[2];
            vm_write64(static_cast<uint32_t>(sp1 + 0x28ULL), caller_toc);
            ctx->gpr[3] = obj_ea;
            ctx->gpr[4] = arg1;
            ctx->gpr[5] = draw_ctx;
            ctx->gpr[6] = arg2;
            ctx->ctr    = fn_ea;
            ctx->gpr[2] = fn_toc;
            ctx->lr     = 0x001C9BC4u;
            ps3_indirect_call(ctx);
            drain_trampoline_camera(ctx);
            ctx->gpr[2] = vm_read64(static_cast<uint32_t>(sp1 + 0x28ULL));
        }
    } else {
        vm_write32(rq + 0x10u, 0xFFFFFFFFu);
    }

    ctx->gpr[3] = draw_ctx;
    ctx->gpr[4] = 0;
    ctx->lr = 0x001C9BE0u;
    func_001A09A0(ctx);
    drain_trampoline_camera(ctx);

    ctx->crf[4]  = saved_cr4;
    ctx->lr      = saved_lr;
    ctx->gpr[22] = saved_r22;
    ctx->gpr[23] = saved_r23;
    ctx->gpr[24] = saved_r24;
    ctx->gpr[25] = saved_r25;
    ctx->gpr[26] = saved_r26;
    ctx->gpr[27] = saved_r27;
    ctx->gpr[28] = saved_r28;
    ctx->gpr[29] = saved_r29;
    ctx->gpr[30] = saved_r30;
    ctx->gpr[31] = saved_r31;
    ctx->gpr[1]  = sp0;
}

bool try_native_draw_exec_1ca8f8(ppu_context* ctx)
{
    const uint32_t r30 = fast_vm_read32(static_cast<uint32_t>(ctx->gpr[2] - 0x7F78u));
    if (!valid_guest_ptr(r30)) return false;
    const uint32_t r26 = fast_vm_read32(r30 - 0x7FB8u);
    const uint32_t mgr_probe = fast_vm_read32(r30 - 0x7F8Cu);
    const uint32_t dst_probe = fast_vm_read32(r30 - 0x7F80u);
    const uint32_t post_probe = fast_vm_read32(r30 - 0x7FBCu);
    if (!valid_guest_ptr(mgr_probe) || !valid_guest_ptr(dst_probe) || !valid_guest_ptr(post_probe)) {
        return false;
    }

    const uint64_t saved_r26 = ctx->gpr[26];
    const uint64_t saved_r27 = ctx->gpr[27];
    const uint64_t saved_r28 = ctx->gpr[28];
    const uint64_t saved_r29 = ctx->gpr[29];
    const uint64_t saved_r30 = ctx->gpr[30];
    const uint64_t saved_r31 = ctx->gpr[31];
    const uint64_t saved_lr  = ctx->lr;
    const uint64_t sp0       = ctx->gpr[1];
    const uint64_t sp1       = sp0 - 0xA0ULL;
    vm_write64(static_cast<uint32_t>(sp1), sp0);
    vm_write64(static_cast<uint32_t>(sp1 + 0xB0ULL), saved_lr);
    ctx->gpr[1] = sp1;

    ctx->gpr[3] = r26;
    ctx->lr = 0x001CA92Cu;
    func_002349AC(ctx);
    drain_trampoline_camera(ctx);

    ctx->lr = 0x001CA934u;
    func_010A3910(ctx);
    drain_trampoline_camera(ctx);

    const uint32_t r11_mgr = fast_vm_read32(r30 - 0x7F8Cu);
    const uint32_t r10_dst = fast_vm_read32(r30 - 0x7F80u);
    const uint32_t buf_idx = fast_vm_read32(r11_mgr + 0x14u);
    const uint32_t draw_ctx = fast_vm_read32(r11_mgr + 0x0Cu);
    vm_write32(r10_dst, static_cast<uint32_t>(ctx->gpr[3]));
    const int64_t idx_off = static_cast<int32_t>((buf_idx << 2) & 0xFFFFFFFCu);
    const uint32_t buf = fast_vm_read32(static_cast<uint32_t>(idx_off + r11_mgr + 4u));
    if (valid_guest_ptr(buf)) {
        const int32_t n_queues = static_cast<int32_t>(fast_vm_read32(buf + 0x1408u));
        if (n_queues > 0 && n_queues <= 64) {
            uint32_t rq = buf + 8u;
            for (int32_t q = 0; q < n_queues; ++q, rq += 0x50u) {
                const uint32_t cnt = fast_vm_read32(rq + 0x08u);
                if (cnt == 0u) continue;
                const uint32_t owner = fast_vm_read32(rq + 0x14u);
                if (!valid_guest_ptr(owner)) continue;
                vm_write32(owner + 0x37Cu, rq);
                native_exec_render_queue_1c9a38(ctx, rq, draw_ctx, r30);
            }
        }
    }

    const uint32_t post_ea = fast_vm_read32(r30 - 0x7FBCu);
    if (valid_guest_ptr(post_ea) && fast_vm_read32(post_ea + 0x2C0u) != 0u) {
        ctx->gpr[3] = r26;
        ctx->lr = 0x001CA9CCu;
        func_00237370(ctx);
        drain_trampoline_camera(ctx);
    }

    ctx->gpr[3] = r26;
    ctx->lr = 0x001CA9D8u;
    func_00235948(ctx);
    drain_trampoline_camera(ctx);

    ctx->lr      = saved_lr;
    ctx->gpr[26] = saved_r26;
    ctx->gpr[27] = saved_r27;
    ctx->gpr[28] = saved_r28;
    ctx->gpr[29] = saved_r29;
    ctx->gpr[30] = saved_r30;
    ctx->gpr[31] = saved_r31;
    ctx->gpr[1]  = sp0;
    return true;
}

void hook_draw_exec_1ca8f8(ppu_context* ctx)
{
    static const bool s_hist_en = []() {
        const char* e = std::getenv("ACV_DRAWPHASE_HIST");
        return e && e[0] && e[0] != '0';
    }();
    static const bool s_native_en = []() {
        const char* e = std::getenv("ACV_NATIVE_DRAW_EXEC");
        return !e || !e[0] || e[0] != '0';
    }();
    const uint64_t skip_mask = active_acv_skip_phase_mask();
    static int s_last_zfix = -1;
    const int want_zfix = ((skip_mask >> 7u) & 1ULL) ? 1 : 0;
    if (want_zfix != s_last_zfix) {
        s_last_zfix = want_zfix;
        rsx_d3d12_set_skip_zpass_fix(want_zfix);
    }

    uint32_t phase_counts[64]{};
    struct FnBucket { uint32_t fn; uint32_t cnt; uint32_t phase_mask; };
    FnBucket fn_buckets[32]{};
    uint32_t total_in = 0, total_out = 0, active_q = 0;

    if (skip_mask != 0ULL || s_hist_en) {
        const uint32_t r30 = fast_vm_read32(static_cast<uint32_t>(ctx->gpr[2] - 0x7F78u));
        const uint32_t buf_mgr = valid_guest_ptr(r30) ? fast_vm_read32(r30 - 0x7F8Cu) : 0u;
        if (valid_guest_ptr(buf_mgr)) {
            const uint32_t buf_idx = fast_vm_read32(buf_mgr + 0x14u);
            if (buf_idx < 4u) {
                const uint32_t buf = fast_vm_read32(buf_mgr + 4u + buf_idx * 4u);
                if (valid_guest_ptr(buf)) {
                    const uint32_t n_queues = fast_vm_read32(buf + 0x1408u);
                    if (n_queues > 0 && n_queues <= 64u) {
                        for (uint32_t q = 0; q < n_queues; ++q) {
                            const uint32_t rq = buf + 8u + q * 0x50u;
                            const uint32_t cnt = fast_vm_read32(rq + 0x08u);
                            if (cnt == 0 || cnt > 65536u) continue;
                            if (!valid_guest_ptr(fast_vm_read32(rq + 0x14u))) continue;
                            const uint32_t tasks_ea = fast_vm_read32(rq + 0x24u);
                            const uint32_t keys_ea  = fast_vm_read32(rq + 0x28u);
                            if (!valid_guest_ptr(tasks_ea) || !valid_guest_ptr(keys_ea)) continue;
                            ++active_q;
                            total_in += cnt;
                            uint32_t dst = 0;
                            for (uint32_t i = 0; i < cnt; ++i) {
                                const uint32_t key = fast_vm_read32(keys_ea + i * 4u);
                                const uint32_t phase = key >> 26u;
                                const uint32_t sub   = (key >> 24u) & 3u;
                                if (skip_mask != 0ULL && phase < 64u && ((skip_mask >> phase) & 1ULL) && (sub == 1u || sub == 2u)) {
                                    /* Preserve camera / post-FX render-graph state-machine tasks
                                     * enqueued via func_001CA7E8 (sub == 1), notably cam_obj+0xEC
                                     * (fn_ea 0x005E92C8 -> func_005E8158 case 0xF PopColorTarget
                                     * + Hangar reflection composite on phase 32) and phase 4/6
                                     * paired state tasks (0x0107D000..0x01081000). Dropping a
                                     * PopColorTarget task leaves offscreen RTs stuck on Dantelion2's
                                     * 16-slot Color0 stack and freezes display ping-pong output. */
                                    const uint32_t obj_ea  = fast_vm_read32(tasks_ea + i * 12u);
                                    const uint32_t vtbl_ea = valid_guest_ptr(obj_ea)  ? fast_vm_read32(obj_ea) : 0u;
                                    const uint32_t opd_ea  = valid_guest_ptr(vtbl_ea) ? fast_vm_read32(vtbl_ea + 8u) : 0u;
                                    const uint32_t fn_ea   = valid_guest_ptr(opd_ea)  ? fast_vm_read32(opd_ea) : 0u;
                                    const bool is_render_graph_ctrl =
                                        (fn_ea == 0x005E92C8u || fn_ea == 0x005E8158u ||
                                         (fn_ea >= 0x0107D000u && fn_ea < 0x01081000u));
                                    if (!is_render_graph_ctrl) {
                                        continue;
                                    }
                                }
                                if (s_hist_en) {
                                    if (phase < 64u) ++phase_counts[phase];
                                    const uint32_t obj_ea  = fast_vm_read32(tasks_ea + i * 12u);
                                    const uint32_t vtbl_ea = valid_guest_ptr(obj_ea)  ? fast_vm_read32(obj_ea) : 0u;
                                    const uint32_t opd_ea  = valid_guest_ptr(vtbl_ea) ? fast_vm_read32(vtbl_ea + 8u) : 0u;
                                    const uint32_t fn_ea   = valid_guest_ptr(opd_ea)  ? fast_vm_read32(opd_ea) : 0u;
                                    for (auto& b : fn_buckets) {
                                        if (b.fn == fn_ea || b.fn == 0u) {
                                            b.fn = fn_ea;
                                            ++b.cnt;
                                            b.phase_mask |= (1u << (phase & 31u));
                                            break;
                                        }
                                    }
                                }
                                if (skip_mask != 0ULL && dst != i) {
                                    vm_write32(keys_ea + dst * 4u, key);
                                    std::memcpy(vm_base + tasks_ea + dst * 12u,
                                                vm_base + tasks_ea + i * 12u, 12u);
                                }
                                ++dst;
                            }
                            total_out += dst;
                            if (skip_mask != 0ULL && dst != cnt) {
                                vm_write32(rq + 0x08u, dst);
                            }
                        }
                    }
                }
            }
        }
    }
    auto run_exec = [&]() {
        if (!s_native_en || !try_native_draw_exec_1ca8f8(ctx)) {
            func_001CA8F8(ctx);
        }
    };
    if (!s_hist_en) {
        run_exec();
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    run_exec();
    const auto t1 = std::chrono::steady_clock::now();
    const double exec_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    static auto s_last_log = t0;
    static uint32_t s_frames = 0;
    static double s_sum_ms = 0.0, s_max_ms = 0.0;
    ++s_frames;
    s_sum_ms += exec_ms;
    if (exec_ms > s_max_ms) s_max_ms = exec_ms;
    if (std::chrono::duration<double>(t1 - s_last_log).count() >= 1.0) {
        std::fprintf(stderr, "[acv-drawphase] frames=%u avg=%.2fms max=%.2fms last=%.2fms q=%u tasks=%u->%u phases:",
                     s_frames, s_sum_ms / s_frames, s_max_ms, exec_ms, active_q, total_in, total_out);
        for (uint32_t p = 0; p < 64u; ++p) {
            if (phase_counts[p]) std::fprintf(stderr, " %u:%u", p, phase_counts[p]);
        }
        std::fprintf(stderr, " | top_fn:");
        std::sort(std::begin(fn_buckets), std::end(fn_buckets),
                  [](const FnBucket& a, const FnBucket& b) { return a.cnt > b.cnt; });
        for (int k = 0; k < 8 && fn_buckets[k].cnt > 0; ++k) {
            std::fprintf(stderr, " 0x%06X:%u", fn_buckets[k].fn, fn_buckets[k].cnt);
        }
        std::fprintf(stderr, "\n");
        s_last_log = t1;
        s_frames = 0;
        s_sum_ms = 0.0;
        s_max_ms = 0.0;
    }
}

void hook_scene_dispatch_a51a30(ppu_context* ctx)
{
    run_scene_cull_with_aspect(ctx, "A51A30", func_00A51A30);
}

void hook_scene_dispatch_a51bb8(ppu_context* ctx)
{
    ctx->gpr[5] = 0;
    hook_scene_dispatch_a51a30(ctx);
}

void hook_aux_occ_10d3640(ppu_context* ctx)
{
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    const uint32_t this_obj   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = valid_guest_ptr(this_obj) ? vm_read32(this_obj + 0x184u) : 0u;
    {
        ScopedGuestCullWidth sc_occ(valid_guest_ptr(occ_mgr) ? occ_mgr + 0x230u : 0u,
                                    valid_guest_ptr(occ_mgr) ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + 0x44Cu : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + 0x450u : 0u, target_ar);
        func_010D3640(ctx);
    }
}

void hook_occ_update_a2e238(ppu_context* ctx)
{
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    const int32_t  slot_idx   = static_cast<int32_t>(ctx->gpr[4]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t occ_mgr    = resolve_occ_mgr_entry(ctx->gpr[2], slot_idx);
    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                    occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + 0x44Cu : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + 0x450u : 0u, target_ar);
        func_00A2E238(ctx);
    }
    const uint32_t occ_w_new = occ_mgr ? camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar) : 0u;
    trace_cull_hook("A2E238", occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

void hook_world_frustum_a06ed8(ppu_context* ctx)
{
    const uint32_t world_obj = static_cast<uint32_t>(ctx->gpr[3]);
    func_00A06ED8(ctx);

    if (!valid_guest_ptr(world_obj)) return;
    const bool lock_16x9 = any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0);
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire), lock_16x9);
    const int fov_off = (lock_16x9 || g_fov_online_locked.load(std::memory_order_acquire))
        ? 0
        : g_fov_offset.load(std::memory_order_acquire);

    const uint32_t frustum = world_obj + 0x7D0u;
    const uint32_t cur_w   = vm_read32(frustum + 0x4Cu);
    const uint32_t cur_h   = vm_read32(frustum + 0x50u);
    const float cur_ar = bits_to_float(vm_read32(frustum + 0xC0u));
    const float fov    = bits_to_float(vm_read32(frustum + 0x40u));
    const float near_z = bits_to_float(vm_read32(frustum + 0x44u));
    const float far_z  = bits_to_float(vm_read32(frustum + 0x48u));
    if (!std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
        return;
    }

    const WorldFrustumResult wf =
        camera_compute_world_frustum(cur_w, cur_h, cur_ar, fov, target_ar, fov_off);
    if (!wf.modified) return;

    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[3] = frustum;
    sub.gpr[4] = frustum;
    sub.gpr[8] = wf.width;
    sub.gpr[9] = cur_h;
    sub.fpr[1] = static_cast<double>(wf.fov_y_rad);
    sub.fpr[2] = static_cast<double>(near_z);
    sub.fpr[3] = static_cast<double>(far_z);
    sub.fpr[4] = 1.0;
    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
    func_00212EE0(&sub);
    trace_cull_hook("A06ED8", 0u, world_obj, target_ar, cur_ar,
                    bits_to_float(vm_read32(frustum + 0xC0u)), cur_w, wf.width);
}

struct ScopedCsmSplitScale {
    uint32_t base = 0u;
    uint32_t saved[4]{};
    bool     active = false;

    ScopedCsmSplitScale(uint32_t split_base, float scale)
    {
        if (scale <= 1.001f || !valid_guest_ptr(split_base)) return;
        base = split_base;
        for (int i = 0; i < 4; ++i) {
            const uint32_t ea = base + static_cast<uint32_t>(i) * 4u;
            const uint32_t raw = vm_read32(ea);
            saved[i] = raw;
            const float v = bits_to_float(raw);
            if (std::isfinite(v) && v > 0.0f && v < 100000.0f) {
                vm_write32(ea, float_to_bits(v * scale));
            }
        }
        active = true;
    }

    ~ScopedCsmSplitScale()
    {
        if (!active) return;
        for (int i = 0; i < 4; ++i) {
            vm_write32(base + static_cast<uint32_t>(i) * 4u, saved[i]);
        }
    }
};

void hook_combat_csm_a30070(ppu_context* ctx)
{
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + 0x44Cu : 0u,
                                 valid_guest_ptr(render_ctx) ? render_ctx + 0x450u : 0u, target_ar);

    /* Model & Shadow Detail (live): force highest-detail AC LOD0 via g_DebugSetting.lod_all_off
     * (0x01D12F0C) and scale CSM shadow cascade split distances at shadow_mgr + 0xCFA4..+0xCFB0
     * using RAII restore so toggling back to Vanilla restores exact authored values. */
    const uint32_t kAddrDebugLodAllOff = active_acv_camera_table().debug_lod_all_off_ea;
    const int detail = camera_get_detail_level();
    static bool s_detail_lod_owned = false;
    if (detail >= 1) {
        if (vm_read32(kAddrDebugLodAllOff) == 0u) {
            vm_write32(kAddrDebugLodAllOff, 1u);
            s_detail_lod_owned = true;
        }
    } else if (s_detail_lod_owned) {
        vm_write32(kAddrDebugLodAllOff, 0u);
        s_detail_lod_owned = false;
    }

    uint32_t split_base = 0u;
    const float csm_scale = (detail >= 2) ? 2.0f : (detail == 1 ? 1.5f : 1.0f);
    if (csm_scale > 1.001f) {
        const uint32_t r2 = static_cast<uint32_t>(ctx->gpr[2]);
        const uint32_t toc_slot  = valid_guest_ptr(r2 - 0x6D38u) ? vm_read32(r2 - 0x6D38u) : 0u;
        const uint32_t mgr_slot  = valid_guest_ptr(toc_slot - 0x7F10u) ? vm_read32(toc_slot - 0x7F10u) : 0u;
        const uint32_t mgr_outer = valid_guest_ptr(mgr_slot) ? vm_read32(mgr_slot) : 0u;
        if (valid_guest_ptr(mgr_outer)) {
            split_base = mgr_outer + 0x10u + 0xCFA4u;
        }
    }
    ScopedCsmSplitScale sc_csm(split_base, csm_scale);
    func_00A30070(ctx);
}

/* Ingame HUD render pass (pure virtual 0x00A0B950):
 * 1) Detects ACV_SniperMode (vtbl 0x01B22DF0) on MissionFrontend ([hud_ctrl + 0x40]->+0x08)
 *    and enables clean 16:9 letterbox/pillarbox so the full-screen black sniper scope mask
 *    covers the entire display with zero ultrawide edge light leak.
 * 2) Detects ACV's own real-time 3D cutscene black-letterbox-bar state (func_0060D8C8 checks
 *    [hud_ctrl + 0x30] == 0 && [hud_ctrl + 0x2C] > 0.0f before drawing cinema bars via
 *    func_0060D608) so mid-mission / story 3D cutscenes immediately lock to native 16:9 on
 *    frame 0 with zero stretched framing or cut-off cinema bars. */
void hook_hud_pass_draw_a0b950(ppu_context* ctx)
{
    const uint32_t hud_node = static_cast<uint32_t>(ctx->gpr[3]);
    bool sniper_active   = false;
    bool cutscene_active = false;
    if (valid_guest_ptr(hud_node)) {
        const uint32_t hud_ctrl = vm_read32(hud_node + 0x08u);
        if (valid_guest_ptr(hud_ctrl)) {
            const uint32_t fe_mgr    = vm_read32(hud_ctrl + 0x40u);
            const uint32_t active_fe = valid_guest_ptr(fe_mgr) ? vm_read32(fe_mgr + 0x08u) : 0u;
            if (valid_guest_ptr(active_fe) && vm_read32(active_fe) == kVtblSniperModeHud) {
                sniper_active = true;
            }
            const uint32_t hud_mode = vm_read32(hud_ctrl + 0x30u);
            const float    bar_t    = bits_to_float(vm_read32(hud_ctrl + 0x2Cu));
            if (hud_mode == 0u && std::isfinite(bar_t) && bar_t > 0.0f) {
                cutscene_active = true;
            }
        }
    }
    const bool s_changed = (g_sniper_letterbox.exchange(sniper_active, std::memory_order_acq_rel) != sniper_active);
    const bool c_changed = (g_cutscene_letterbox.exchange(cutscene_active, std::memory_order_acq_rel) != cutscene_active);
    if (s_changed || c_changed) {
        sync_backend_ui_letterbox();
    }
    func_00A0B950(ctx);
}

/* World-to-screen 2D HUD marker fix for Co-op (0x0060D238) & Versus (0x0062F928) Friend AC
 * emblems / squad numbers / arrows: both pure virtuals receive render_ctx in r4 and project
 * the teammate's 3D world position via func_005D9080 ([render_ctx + 0x550] VP). Because RSX
 * subsequently squeezes the 2D HUD layer into the centered 16:9 band by ui_rx = (16/9)/ar
 * (on 21:9/32:9) or ui_r = ar/(16/9) (on 16:10), projecting with the stretched 3D VP would
 * double-squeeze the marker position so the emblem floats off the teammate AC. Temporarily
 * rebuilding render_ctx's VP to native 16:9 cancels the RSX squeeze identically to MapScan. */
void run_hud_marker_with_native_aspect(ppu_context* ctx, const char* tag,
                                       void (*orig)(ppu_context*))
{
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    if (std::fabs(target_ar - kNativeAspect) <= 0.01f || !valid_guest_ptr(render_ctx)) {
        orig(ctx);
        return;
    }

    const float cur_ar  = bits_to_float(vm_read32(render_ctx + 0x4C0u));
    const float cur_fov = bits_to_float(vm_read32(render_ctx + 0x440u));
    const float near_z  = bits_to_float(vm_read32(render_ctx + 0x444u));
    const float far_z   = bits_to_float(vm_read32(render_ctx + 0x448u));
    if (!std::isfinite(cur_ar) || std::fabs(cur_ar - kNativeAspect) <= 0.02f ||
        cur_ar < 1.15f || cur_ar > 3.65f ||
        !std::isfinite(cur_fov) || cur_fov < 0.05f || cur_fov > 2.5f ||
        !std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
        orig(ctx);
        return;
    }

    uint8_t saved_frustum[0x260];
    std::memcpy(saved_frustum, vm_base + render_ctx + 0x400u, sizeof(saved_frustum));

    uint32_t cur_h = vm_read32(render_ctx + 0x450u);
    if (cur_h < 180u || cur_h > 4320u) cur_h = 720u;
    const uint32_t native_w = static_cast<uint32_t>(
        std::round(static_cast<double>(cur_h) * static_cast<double>(kNativeAspect)));
    const float native_fov = camera_hud_projection_fov_rad(cur_fov, cur_ar);

    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[3] = render_ctx + 0x400u;
    sub.gpr[4] = render_ctx + 0x400u;
    sub.gpr[8] = native_w;
    sub.gpr[9] = cur_h;
    sub.fpr[1] = static_cast<double>(native_fov);
    sub.fpr[2] = static_cast<double>(near_z);
    sub.fpr[3] = static_cast<double>(far_z);
    sub.fpr[4] = 1.0;
    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
    func_00212EE0(&sub);

    trace_cull_hook(tag, 0u, render_ctx, target_ar, cur_ar,
                    bits_to_float(vm_read32(render_ctx + 0x4C0u)),
                    vm_read32(render_ctx + 0x44Cu), native_w);

    orig(ctx);

    std::memcpy(vm_base + render_ctx + 0x400u, saved_frustum, sizeof(saved_frustum));
}

void hook_friend_emblem_coop_60d238(ppu_context* ctx)
{
    run_hud_marker_with_native_aspect(ctx, "60D238", func_0060D238);
}

void hook_friend_emblem_vs_62f928(ppu_context* ctx)
{
    run_hud_marker_with_native_aspect(ctx, "62F928", func_0062F928);
}

/* func_00A27D7C calls func_00A27BEC immediately before func_00A273E0.
 * func_00A27BEC invokes DLFrustum::BuildPerspective (func_00212EE0) with hardcoded
 * r8=1280, r9=720 on render_ctx+0x400, clobbering the main camera's aspect, 6 frustum
 * planes, projection matrix P (+0x4D0), VP (+0x550), and invVP (+0x590) back to 16:9,
 * and pushes a 0x60-byte (w=1280, h=720) culling packet into [render_ctx+0x37C]->+0x18.
 * func_00A273E0 then calls this virtual GetClearColor right before copying render_ctx
 * +0x400..+0x65F into the active GPU scene camera & frustum culler.
 * Re-running func_00212EE0 here with camera_compute_cull_width(1280, 720, target_ar)
 * restores exact aspect/frustum/P/VP alignment across main geometry, frustum culling,
 * SPU culling, and hardware occlusion on 16:10, 21:9, and 32:9. */
void run_scene_clear_color_with_aspect(ppu_context* ctx, const char* tag, void (*orig)(ppu_context*))
{
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[28]);
    const bool from_a273e0 =
        (ctx->gpr[18] == ctx->gpr[28] &&
         valid_guest_ptr(render_ctx) &&
         static_cast<uint32_t>(ctx->gpr[27]) == static_cast<uint32_t>(render_ctx + 0x4D0u) &&
         static_cast<uint32_t>(ctx->gpr[3])  == static_cast<uint32_t>(ctx->gpr[1] + 0x70u));

    orig(ctx);

    if (!from_a273e0) return;

    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    if (std::fabs(target_ar - kNativeAspect) <= 0.01f) return;

    const uint32_t cur_w = vm_read32(render_ctx + 0x44Cu);
    const uint32_t cur_h = vm_read32(render_ctx + 0x450u);
    const uint32_t new_w = camera_compute_cull_width(cur_w, cur_h, target_ar);
    if (new_w == cur_w) return;

    const float ar_before = bits_to_float(vm_read32(render_ctx + 0x4C0u));
    const uint32_t fov_bits = vm_read32(render_ctx + 0x440u);

    /* Patch the SPU culling camera packet pushed moments earlier by func_00A27BEC. */
    const uint32_t r27_obj = vm_read32(render_ctx + 0x37Cu);
    const uint32_t queue   = valid_guest_ptr(r27_obj) ? vm_read32(r27_obj + 0x18u) : 0u;
    const uint32_t qwords  = valid_guest_ptr(queue) ? vm_read32(queue) : 0u;
    if (qwords >= 6u && qwords < 0x10000u) {
        const uint32_t pkt = queue + 0x10u + ((qwords - 6u) << 4);
        if (valid_guest_ptr(pkt) &&
            vm_read32(pkt + 0x4Cu) == cur_w &&
            vm_read32(pkt + 0x50u) == cur_h &&
            vm_read32(pkt + 0x40u) == fov_bits) {
            vm_write32(pkt + 0x4Cu, new_w);
        }
    }

    /* Rebuild DLFrustum + P + VP + invVP at render_ctx + 0x400 with target aspect. */
    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[3] = render_ctx + 0x400u;
    sub.gpr[4] = render_ctx + 0x400u;
    sub.gpr[8] = new_w;
    sub.gpr[9] = cur_h;
    sub.fpr[1] = static_cast<double>(bits_to_float(fov_bits));
    sub.fpr[2] = static_cast<double>(bits_to_float(vm_read32(render_ctx + 0x444u)));
    sub.fpr[3] = static_cast<double>(bits_to_float(vm_read32(render_ctx + 0x448u)));
    sub.fpr[4] = 1.0;
    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
    func_00212EE0(&sub);

    /* Keep g_aspect_cache in sync with the exact float written to [render_ctx+0x4C0]
     * so subsequent func_0019A738 calls never misread it as a new base aspect. */
    const uint32_t written_ar_bits = vm_read32(render_ctx + 0x4C0u);
    const float ar_after = bits_to_float(written_ar_bits);
    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_aspect_cache.record_write(render_ctx + 0x4C0u, written_ar_bits, kNativeAspect);
    }
    trace_cull_hook(tag, 0u, render_ctx, target_ar, ar_before, ar_after, cur_w, new_w);
}

void hook_scene_clear_combat(ppu_context* ctx)
{
    run_scene_clear_color_with_aspect(ctx, "9FCAD4", func_009FCAD4);
}

void hook_scene_clear_garage(ppu_context* ctx)
{
    run_scene_clear_color_with_aspect(ctx, "5E4B6C", func_005E4B6C);
}

} // namespace

void camera_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready) return;
    ppu_register_function(kAddrCamDescGetView,   hook_cam_desc_get_view);
    ppu_register_function(kAddrDrawExecThunk,    hook_draw_exec_1ca8f8);
    ppu_register_function(kAddrDrawExec,         hook_draw_exec_1ca8f8);
    ppu_register_function(kAddrSceneCullMain,    hook_scene_cull_a3cc1c);
    ppu_register_function(kAddrSceneDispatch,    hook_scene_dispatch_a51a30);
    ppu_register_function(kAddrSceneDispatchT1,  hook_scene_dispatch_a51a30);
    ppu_register_function(kAddrSceneDispatchT2,  hook_scene_dispatch_a51bb8);
    ppu_register_function(kAddrSceneClearCombat, hook_scene_clear_combat);
    ppu_register_function(kAddrSceneClearGarage, hook_scene_clear_garage);
    ppu_register_function(kAddrOccUpdate,        hook_occ_update_a2e238);
    ppu_register_function(kAddrOccUpdateThunk,   hook_occ_update_a2e238);
    ppu_register_function(kAddrWorldFrustum,     hook_world_frustum_a06ed8);
    ppu_register_function(kAddrHudPassDraw,      hook_hud_pass_draw_a0b950);
    ppu_register_function(kAddrFriendEmblemCoop, hook_friend_emblem_coop_60d238);
    ppu_register_function(kAddrFriendEmblemVs,   hook_friend_emblem_vs_62f928);
    ppu_register_function(kAddrCombatCsmSplit,   hook_combat_csm_a30070);
    ppu_register_function(kAddrAuxOccRebuild,    hook_aux_occ_10d3640);
    sync_backend_ui_letterbox();
}

void camera_set_config(AspectMode mode, int fov_offset_deg, bool user_rsx_aspect_override)
{
    const int eff_fov = g_fov_online_locked.load(std::memory_order_acquire)
                            ? 0
                            : clamp_fov_offset(fov_offset_deg);
    g_fov_offset.store(eff_fov, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(g_cam_cfg_mtx);
        g_mode = mode;
        g_user_rsx_override = user_rsx_aspect_override;
        /* Force re-sync of RSX_ASPECT even if config_apply_env just reset it on launch. */
        g_rsx_spec_initialized = false;
        sync_aspect_locked();
    }
    notify_title_camera_sync();
}

void camera_set_online_locked(bool locked)
{
    g_fov_online_locked.store(locked, std::memory_order_release);
    if (locked) {
        g_fov_offset.store(0, std::memory_order_release);
    }
}

bool camera_is_online_locked()
{
    return g_fov_online_locked.load(std::memory_order_acquire);
}

void camera_update_window_size(unsigned win_w, unsigned win_h)
{
    if (win_w == 0u || win_h == 0u) return;
    {
        std::lock_guard<std::mutex> lk(g_cam_cfg_mtx);
        if (win_w == g_win_w && win_h == g_win_h && g_rsx_spec_initialized) return;
        g_win_w = win_w;
        g_win_h = win_h;
        sync_aspect_locked();
    }
    notify_title_camera_sync();
}

float camera_get_last_orig_fov_deg()
{
    return g_last_orig_fov_deg.load(std::memory_order_acquire);
}

bool camera_is_sniper_mode_active()
{
    return g_sniper_letterbox.load(std::memory_order_acquire);
}

void camera_set_menu_letterbox(bool active)
{
    const bool prev = g_menu_letterbox.exchange(active, std::memory_order_acq_rel);
    if (active) {
        g_sniper_letterbox.store(false, std::memory_order_release);
        g_cutscene_letterbox.store(false, std::memory_order_release);
    }
    if (prev == active) return;
    sync_backend_ui_letterbox();
}

bool camera_get_menu_letterbox()
{
    return g_menu_letterbox.load(std::memory_order_acquire);
}

float camera_get_target_aspect()
{
    return g_target_aspect.load(std::memory_order_acquire);
}

int camera_get_fov_offset()
{
    return g_fov_offset.load(std::memory_order_acquire);
}

bool camera_any_16x9_lock_active()
{
    return any_16x9_lock_active();
}

void camera_publish_orig_fov_deg(float fov_deg)
{
    g_last_orig_fov_deg.store(fov_deg, std::memory_order_release);
}

void camera_set_runtime_letterbox(bool sniper_active, bool cutscene_active)
{
    const bool s_changed = (g_sniper_letterbox.exchange(sniper_active, std::memory_order_acq_rel) != sniper_active);
    const bool c_changed = (g_cutscene_letterbox.exchange(cutscene_active, std::memory_order_acq_rel) != cutscene_active);
    if (s_changed || c_changed) {
        sync_backend_ui_letterbox();
    }
}

void camera_sync_backend_ui_letterbox()
{
    sync_backend_ui_letterbox();
}

void camera_register_title_sync(void (*cb)())
{
    g_title_sync_cb.store(cb, std::memory_order_release);
}

void camera_set_performance_mode(int mode)
{
    const int clamped = std::clamp(mode, 0, 2);
    g_performance_mode.store(clamped, std::memory_order_release);
}

int camera_get_performance_mode()
{
    return g_performance_mode.load(std::memory_order_acquire);
}

void camera_set_detail_level(int level)
{
    const int clamped = std::clamp(level, 0, 2);
    g_detail_level.store(clamped, std::memory_order_release);
}

int camera_get_detail_level()
{
    static const int s_env_override = []() {
        const char* env = std::getenv("ACV_DETAIL_LEVEL");
        if (!env || !env[0]) return -1;
        return std::clamp(std::atoi(env), 0, 2);
    }();
    if (s_env_override >= 0) return s_env_override;
    return g_detail_level.load(std::memory_order_acquire);
}

#else

void  camera_install_hooks() {}
void  camera_set_config(AspectMode, int, bool) {}
void  camera_set_online_locked(bool) {}
bool  camera_is_online_locked() { return false; }
void  camera_update_window_size(unsigned, unsigned) {}
float camera_get_last_orig_fov_deg() { return 45.0f; }
bool  camera_is_sniper_mode_active() { return false; }
void  camera_set_menu_letterbox(bool) {}
bool  camera_get_menu_letterbox() { return false; }
float camera_get_target_aspect() { return 16.0f / 9.0f; }
int   camera_get_fov_offset() { return 0; }
bool  camera_any_16x9_lock_active() { return false; }
void  camera_publish_orig_fov_deg(float) {}
void  camera_set_runtime_letterbox(bool, bool) {}
void  camera_sync_backend_ui_letterbox() {}
void  camera_register_title_sync(void (*)()) {}
void  camera_set_performance_mode(int) {}
int   camera_get_performance_mode() { return 0; }
void  camera_set_detail_level(int) {}
int   camera_get_detail_level() { return 0; }

#endif /* ACV_CAMERA_UNIT_TEST */

} // namespace acv
