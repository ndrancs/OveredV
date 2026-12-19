#include "acvd_fps.h"

#ifdef PS3_GAME_SPLIT
#include "acv_fps.h"
#include "acvd_game_calls.h"
#include "ps3emu/ppu_lift.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
}

namespace acvd {
namespace {

constexpr uint32_t kAddrDefaultFlip        = 0x014938A0u;
constexpr uint32_t kAddrDefaultSetFlipMode = 0x01493B68u;
constexpr uint32_t kAddrSkipFlip           = 0x014940A0u;
constexpr uint32_t kAddrSkipSetFlipMode    = 0x0149493Cu;

/* BLUS31194 v01.02 AppPad::Update (func_00F8B268) menu auto-repeat globals:
 *   0x01DF5590 = Pad.Repeat.Start    (stock 15 frames = 533 ms @ 30 FPS -> 31 @ 60 FPS)
 *   0x01DF5594 = Pad.Repeat.Interval (stock  5 frames = 200 ms @ 30 FPS -> 11 @ 60 FPS)
 * Reload math waits (N + 1) frames, so scaling (N + 1) preserves real-time cadence. */
constexpr uint32_t kAddrPadRepeatStart    = 0x01DF5590u;
constexpr uint32_t kAddrPadRepeatInterval = 0x01DF5594u;
constexpr uint32_t kPadRepeatStart30      = 15u;
constexpr uint32_t kPadRepeatInterval30   = 5u;

enum class LiteralPatchKind : uint8_t {
    HavokFixedStep,   /* 1/30.0f (0x3D088889) -> clamp(dt, 1/240, 1/30) */
    FfxParticleFade,  /* -0.35f  (0xBEB33333) -> -(1 - pow(0.65, dt * 30)) */
};

struct LiteralPatchState {
    uint32_t         ea;
    uint32_t         bits_30;
    LiteralPatchKind kind;
    const char*      name;
    bool             armed;
    uint32_t         last_bits;
};

/* Exclusive single-reader literal-pool floats verified in BLUS31194 v01.02 EBOOT.elf:
 *  - 0x01DC1C68 (0x3D088889 = 1/30.0f): exclusive reader func_00934958 (Havok step #1)
 *  - 0x01DD3724 (0x3D088889 = 1/30.0f): exclusive reader func_00EA7F00 (Havok step #2)
 *  - 0x01DC6414 (0xBEB33333 = -0.35f):  exclusive reader func_00AA69A4 (FFX particle fade) */
std::mutex g_patch_mtx;
LiteralPatchState g_literal_patches[] = {
    { 0x01DC1C68u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "vd-havok-934958",   false, 0x3D088889u },
    { 0x01DD3724u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "vd-havok-EA7F00",   false, 0x3D088889u },
    { 0x01DC6414u, 0xBEB33333u, LiteralPatchKind::FfxParticleFade, "vd-ffx-fade-AA69A4", false, 0xBEB33333u },
};

std::mutex              g_dt_mtx;
acv::FpsDtEstimator     g_dt_est{};
std::atomic<float>      g_live_dt{1.0f / 30.0f};
std::atomic<int32_t>    g_native_mode{0};
std::atomic<float>      g_measured_fps{0.0f};
acv::FpsControllerTracker g_default_tracker{};
acv::FpsControllerTracker g_skip_tracker{};
uint64_t g_fps_window_start_us = 0;
uint32_t g_fps_window_frames   = 0;

uint32_t g_pad_last_start = kPadRepeatStart30;
uint32_t g_pad_last_iv    = kPadRepeatInterval30;
bool     g_pad_armed      = false;

constexpr float kDt30Threshold = (1.0f / 30.0f) - 1e-4f;

inline void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xD0000000u && (ea & 3u) == 0u;
}

inline uint32_t f32_to_bits(float f)
{
    uint32_t b = 0u;
    std::memcpy(&b, &f, sizeof(b));
    return b;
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

uint64_t now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

uint32_t compute_literal_bits(const LiteralPatchState& lp, bool compensate, float dt)
{
    if (!compensate || !std::isfinite(dt) || dt <= 0.0f || dt >= kDt30Threshold) {
        return lp.bits_30;
    }
    const float clamped_dt = std::clamp(dt, acv::FpsDtEstimator::kMinDt, 1.0f / 30.0f);
    switch (lp.kind) {
    case LiteralPatchKind::HavokFixedStep:
        return fps_havok_dt_enabled() ? f32_to_bits(clamped_dt) : lp.bits_30;
    case LiteralPatchKind::FfxParticleFade:
        return f32_to_bits(-acv::fps_equivalent_lerp(0.35f, clamped_dt));
    }
    return lp.bits_30;
}

void sync_pad_repeat_locked(bool fps60_active, float live_dt)
{
    if (!vm_base) return;
    const uint32_t cur_start = vm_read32(kAddrPadRepeatStart);
    const uint32_t cur_iv    = vm_read32(kAddrPadRepeatInterval);
    if (!g_pad_armed) {
        if (cur_start != kPadRepeatStart30 || cur_iv != kPadRepeatInterval30) return;
        g_pad_armed = true;
        g_pad_last_start = kPadRepeatStart30;
        g_pad_last_iv = kPadRepeatInterval30;
    } else if ((cur_start != g_pad_last_start && cur_start != kPadRepeatStart30) ||
               (cur_iv != g_pad_last_iv && cur_iv != kPadRepeatInterval30)) {
        return;
    }
    const uint32_t want_start = fps60_active
        ? std::max(kPadRepeatStart30, acv::fps_scale_frame_count(kPadRepeatStart30 + 1u, live_dt, true) - 1u)
        : kPadRepeatStart30;
    const uint32_t want_iv = fps60_active
        ? std::max(kPadRepeatInterval30, acv::fps_scale_frame_count(kPadRepeatInterval30 + 1u, live_dt, true) - 1u)
        : kPadRepeatInterval30;
    if (cur_start != want_start) vm_write32(kAddrPadRepeatStart, want_start);
    if (cur_iv != want_iv)       vm_write32(kAddrPadRepeatInterval, want_iv);
    g_pad_last_start = want_start;
    g_pad_last_iv = want_iv;
}

void sync_runtime_patches(bool compensate_req, float live_dt)
{
    if (!vm_base) return;
    std::lock_guard<std::mutex> lk(g_patch_mtx);
    const bool en60 = acv::fps_is_60fps_active();
    const int32_t nm = g_native_mode.load(std::memory_order_acquire);
    const bool eff_comp = compensate_req && en60 && (nm == 2);
    const float eff_dt = std::clamp(
        std::isfinite(live_dt) && live_dt > 0.0f ? live_dt : (1.0f / 30.0f),
        acv::FpsDtEstimator::kMinDt, 1.0f / 30.0f);

    sync_pad_repeat_locked(en60, eff_dt);

    static bool  s_last_comp = false;
    static float s_last_dt   = 0.0f;
    static bool  s_have_sync = false;
    const bool crossed_30 = s_have_sync &&
                            ((eff_dt >= kDt30Threshold) != (s_last_dt >= kDt30Threshold));
    if (s_have_sync && s_last_comp == eff_comp && !crossed_30 &&
        (!eff_comp || std::fabs(eff_dt - s_last_dt) < 0.0005f)) {
        return;
    }
    s_have_sync = true;
    s_last_comp = eff_comp;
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
        const uint32_t want = compute_literal_bits(lp, eff_comp, eff_dt);
        if (cur != want) {
            vm_write32(lp.ea, want);
            lp.last_bits = want;
            if (fps_trace_enabled()) {
                float wf = 0.0f;
                std::memcpy(&wf, &want, sizeof(wf));
                std::fprintf(stderr, "[acvd-fps] patch %-18s @0x%08X: 0x%08X -> 0x%08X (%.6f, comp=%d dt=%.4f)\n",
                             lp.name, lp.ea, cur, want, wf, eff_comp ? 1 : 0, eff_dt);
            }
        }
    }
}

void on_fps_toggle(bool enabled)
{
    const float snap_dt = enabled ? (1.0f / 60.0f) : (1.0f / 30.0f);
    {
        std::lock_guard<std::mutex> lk(g_dt_mtx);
        g_dt_est.snap(snap_dt);
    }
    g_live_dt.store(snap_dt, std::memory_order_release);
    const int32_t nm = g_native_mode.load(std::memory_order_acquire);
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), nm, snap_dt);
    sync_runtime_patches(enabled && nm == 2, snap_dt);
}

void record_flip_sample(const char* kind, int32_t native_mode, uint32_t eff_interval)
{
    const uint64_t t = now_us();
    float dt = 1.0f / 30.0f;
    {
        std::lock_guard<std::mutex> lk(g_dt_mtx);
        dt = g_dt_est.record(t);
    }
    g_live_dt.store(dt, std::memory_order_release);

    if (g_fps_window_start_us == 0 || t < g_fps_window_start_us) {
        g_fps_window_start_us = t;
        g_fps_window_frames   = 1;
        acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), native_mode, dt);
        return;
    }
    g_fps_window_frames++;
    const uint64_t elapsed = t - g_fps_window_start_us;
    if (elapsed >= 1000000ull) {
        const float fps = static_cast<float>(g_fps_window_frames) * 1000000.0f /
                          static_cast<float>(elapsed);
        g_measured_fps.store(fps, std::memory_order_release);
        if (fps_trace_enabled()) {
            std::fprintf(stderr, "[acvd-fps] %s measured=%.1f fps (native_mode=%d eff_vblanks=%u fps60=%d dt=%.4f)\n",
                         kind, fps, native_mode, eff_interval,
                         acv::fps_is_60fps_active() ? 1 : 0, dt);
        }
        g_fps_window_start_us = t;
        g_fps_window_frames   = 0;
    }
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), native_mode, dt);
}

void handle_set_flip_mode(ppu_context* ctx, acv::FpsControllerTracker& tracker, const char* kind,
                          void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const int32_t  req    = static_cast<int32_t>(ctx->gpr[4]);
    const bool     en60   = acv::fps_is_60fps_active();
    const int32_t  eff    = tracker.on_set_flip_mode(obj_va, req, en60);

    g_native_mode.store(req, std::memory_order_release);
    const float dt = g_live_dt.load(std::memory_order_acquire);
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), req, dt);
    sync_runtime_patches(en60 && req == 2, dt);

    if (fps_trace_enabled()) {
        std::fprintf(stderr, "[acvd-fps] %s::SetFlipMode(obj=0x%08X) req=%d -> eff=%d (fps60=%d)\n",
                     kind, obj_va, req, eff, en60 ? 1 : 0);
    }
    ctx->gpr[4] = static_cast<uint64_t>(static_cast<int64_t>(eff));
    orig(ctx);
    drain_trampoline(ctx);
}

void handle_flip(ppu_context* ctx, acv::FpsControllerTracker& tracker, uint32_t interval_off,
                 const char* kind, void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t cur_iv = 0u;
    int32_t  native_mode = 0;
    const bool en60 = acv::fps_is_60fps_active();
    if (valid_guest_ptr(obj_va)) {
        cur_iv = vm_read32(obj_va + interval_off);
        const uint32_t want_iv = tracker.on_flip(obj_va, cur_iv, en60, &native_mode);
        g_native_mode.store(native_mode, std::memory_order_release);
        if (want_iv != 0u && cur_iv != want_iv) {
            vm_write32(obj_va + interval_off, want_iv);
            cur_iv = want_iv;
            if (fps_trace_enabled()) {
                std::fprintf(stderr, "[acvd-fps] %s::Flip live-switched vblanks -> %u (obj=0x%08X native_mode=%d fps60=%d)\n",
                             kind, want_iv, obj_va, native_mode, en60 ? 1 : 0);
            }
        }
    }
    record_flip_sample(kind, native_mode, cur_iv);
    sync_runtime_patches(en60 && native_mode == 2, g_live_dt.load(std::memory_order_acquire));
    orig(ctx);
    drain_trampoline(ctx);
}

void hook_default_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_default_tracker, "DefaultFlip", ACVD_LIFTED_FN(01493B68));
}

void hook_default_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_default_tracker, 0x14u, "DefaultFlip", ACVD_LIFTED_FN(014938A0));
}

void hook_skip_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_skip_tracker, "FrameSkipFlip", ACVD_LIFTED_FN(0149493C));
}

void hook_skip_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_skip_tracker, 0x10u, "FrameSkipFlip", ACVD_LIFTED_FN(014940A0));
}

} // namespace

void fps_install_hooks()
{
    acv::fps_register_title_sync(on_fps_toggle);
    ppu_register_function(kAddrDefaultFlip,        hook_default_flip);
    ppu_register_function(kAddrDefaultSetFlipMode, hook_default_set_flip_mode);
    ppu_register_function(kAddrSkipFlip,           hook_skip_flip);
    ppu_register_function(kAddrSkipSetFlipMode,    hook_skip_set_flip_mode);
}

} // namespace acvd
#endif /* PS3_GAME_SPLIT */
