#include "acvd_fps.h"

#ifdef PS3_GAME_SPLIT
#include "acv_entity_safety.h"
#include "acv_fps.h"
#include "acvd_devtools.h"
#include "acvd_game_calls.h"
#include "overed_title.h"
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

inline const overed::SkuFpsTable& active_acvd_fps_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acvd).fps;
}

#define kAddrDefaultFlip          (active_acvd_fps_table().default_flip_ea)
#define kAddrDefaultSetFlipMode   (active_acvd_fps_table().default_set_flip_mode_ea)
#define kAddrSkipFlip             (active_acvd_fps_table().skip_flip_ea)
#define kAddrSkipSetFlipMode      (active_acvd_fps_table().skip_set_flip_mode_ea)
#define kAddrMoveCtrlApproach     (active_acvd_fps_table().move_ctrl_approach_ea)
#define kAddrMoveCtrlPostUpdate   (active_acvd_fps_table().move_ctrl_post_update_ea)
#define kAddrMoveCtrlKickMove     (active_acvd_fps_table().move_ctrl_kick_move_ea)
#define kAddrKickActionUpdate     (active_acvd_fps_table().kick_action_update_ea)
#define kAddrBodyColEntry         (active_acvd_fps_table().body_col_entry_ea)
#define kAddrDamageObjSetXform    (active_acvd_fps_table().damage_obj_set_xform_ea)
#define kAddrDamageObjBaseSetXform (active_acvd_fps_table().damage_obj_base_set_xform_ea)
#define kAddrDamageObjUpdate      (active_acvd_fps_table().damage_obj_update_ea)
#define kAddrOwParamRateGetter    (active_acvd_fps_table().ow_param_rate_getter_ea)
#define kVtOwParam                (active_acvd_fps_table().vt_ow_param)
#define kAddrAcBehaviorTimerSet   (active_acvd_fps_table().ac_behavior_timer_set_ea)
#define kAddrSubMoveCtrlUpdate    (active_acvd_fps_table().sub_move_ctrl_update_ea)
#define kAddrSubMoveWrap1         (active_acvd_fps_table().sub_move_wrap1_ea)
#define kAddrSubMoveWrap2         (active_acvd_fps_table().sub_move_wrap2_ea)
#define kAddrSubMoveWrap3         (active_acvd_fps_table().sub_move_wrap3_ea)
#define kAddrSubMoveWrap4         (active_acvd_fps_table().sub_move_wrap4_ea)
#define kAddrEnemyBehavUpdate     (active_acvd_fps_table().enemy_behav_update_ea)
#define kAddrEnemyWeaponTrig      (active_acvd_fps_table().enemy_weapon_trig_ea)
#define kAddrEnemyBladeUpdate1    (active_acvd_fps_table().enemy_blade_update1_ea)
#define kAddrEnemyBladeWrap0      (active_acvd_fps_table().enemy_blade_wrap0_ea)
#define kAddrBladeHitShape1       (active_acvd_fps_table().blade_hit_shape1_ea)
#define kAddrBladeHitShape2       (active_acvd_fps_table().blade_hit_shape2_ea)
#define kAddrEnemyBladeUpdate2    (active_acvd_fps_table().enemy_blade_update2_ea)
#define kAddrCamFollowUpdate1     (active_acvd_fps_table().cam_follow_update1_ea)
#define kAddrCamFollowUpdate2     (active_acvd_fps_table().cam_follow_update2_ea)
#define kAddrCamFollowUpdate3     (active_acvd_fps_table().cam_follow_update3_ea)
#define kAddrCamCtrlUpdate        (active_acvd_fps_table().cam_ctrl_update_ea)
#define kAddrUnacAiCaller1        (active_acvd_fps_table().unac_ai_caller1_ea)
#define kAddrUnacAiCaller1Thunk   (active_acvd_fps_table().unac_ai_caller1_thunk_ea)
#define kAddrUnacAiCaller2        (active_acvd_fps_table().unac_ai_caller2_ea)
#define kAddrUnacAiCaller3        (active_acvd_fps_table().unac_ai_caller3_ea)
#define kAddrUnacAiCaller3Thunk   (active_acvd_fps_table().unac_ai_caller3_thunk_ea)
#define kAddrUnacTargetUpdate     (active_acvd_fps_table().unac_target_update_ea)
#define kAddrUnacTargetThunk      (active_acvd_fps_table().unac_target_thunk_ea)
#define kAddrAiTacticalVirtual    (active_acvd_fps_table().ai_tactical_virtual_ea)
#define kAddrAiTacticalThunk      (active_acvd_fps_table().ai_tactical_thunk_ea)
#define kAddrAcAiCtrlVirtual1     (active_acvd_fps_table().ac_ai_ctrl_virtual1_ea)
#define kAddrAcAiCtrlVirtual2     (active_acvd_fps_table().ac_ai_ctrl_virtual2_ea)
#define kAddrNetVsSceneThunk      (active_acvd_fps_table().net_vs_scene_thunk_ea)
#define kAddrNetVsSceneUpdate     (active_acvd_fps_table().net_vs_scene_update_ea)
#define kOffAcvdNetVsRateCtrlPtr  (active_acvd_fps_table().net_vs_rate_ctrl_ptr_off)
#define kAddrCamLerp20Const       (active_acvd_fps_table().cam_lerp20_const_ea)
constexpr uint32_t kCamLerp20Bits30    = 0x3E4CCCCDu;
#define kAddrCamLerp90Const       (active_acvd_fps_table().cam_lerp90_const_ea)
constexpr uint32_t kCamLerp90Bits30    = 0x3F666666u;
#define kAddrCamLerp10Const       (active_acvd_fps_table().cam_lerp10_const_ea)
constexpr uint32_t kCamLerp10Bits30    = 0x3DCCCCCDu;
#define kAddrPadRepeatStart       (active_acvd_fps_table().pad_repeat_start_ea)
#define kAddrPadRepeatInterval    (active_acvd_fps_table().pad_repeat_interval_ea)
constexpr uint32_t kPadRepeatStart30      = 15u;
constexpr uint32_t kPadRepeatInterval30   = 5u;

enum class LiteralPatchKind : uint8_t {
    HavokFixedStep,   /* 1/30.0f (0x3D088889) -> clamp(dt, 1/240, 1/30) */
    FfxParticleFade,  /* -0.35f  (0xBEB33333) -> -(1 - pow(0.65, dt * 30)) */
    OwChargeDecay,    /* 0.80f   (0x3F4CCCCD) -> pow(0.80, dt * 30) */
    EnemyVDrag01,     /* 0.01f   (0x3C23D70A) -> 1 - pow(0.99, dt * 30) */
    FfxFmodTeardown,  /* 1/60.0f (0x3C888889) -> dt * 0.5f */
    BodyDirtyEps,     /* 0.01f   (0x3C23D70A) -> 0.01f * (dt * 30) (Body::SetTransform dirty gate) */
};

struct LiteralPatchState {
    uint32_t         ea;
    uint32_t         bits_30;
    LiteralPatchKind kind;
    const char*      name;
    bool             armed;
    uint32_t         last_bits;
};

/* Verified exclusive literal-pool floats in BLUS31194 v01.02 EBOOT.elf:
 *  - 0x01DC1C68 (1/30.0f): exclusive reader func_00934958 (Havok step #1)
 *  - 0x01DD3724 (1/30.0f): exclusive reader func_00EA7F00 (Havok step #2)
 *  - 0x01DC6414 (-0.35f):  exclusive reader func_00AA69A4 (FFX particle fade)
 *  - 0x01DC7D64 (0.80f):   exclusive to OW decay funcs 00B213C8/00B21658/00B21870
 *  - 0x01DC5EA0 (0.01f):   exclusive reader func_00A95850 (enemy vertical drag)
 *  - 0x01DC8A60 (1/60.0f): exclusive reader func_00B55018 (FFX/FMOD teardown timer)
 *  - 0x01DD744C (0.01f):   exclusive reader func_00FBB310/00FBB41C (Body::SetTransform dirty gate) */
std::mutex g_patch_mtx;
LiteralPatchState g_literal_patches[] = {
    { 0u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "vd-havok-934958",    false, 0x3D088889u },
    { 0u, 0x3D088889u, LiteralPatchKind::HavokFixedStep,  "vd-havok-EA7F00",    false, 0x3D088889u },
    { 0u, 0xBEB33333u, LiteralPatchKind::FfxParticleFade, "vd-ffx-fade-AA69A4", false, 0xBEB33333u },
    { 0u, 0x3F4CCCCDu, LiteralPatchKind::OwChargeDecay,   "vd-ow-decay",        false, 0x3F4CCCCDu },
    { 0u, 0x3C23D70Au, LiteralPatchKind::EnemyVDrag01,    "vd-enemy-vdrag01",   false, 0x3C23D70Au },
    { 0u, 0x3C888889u, LiteralPatchKind::FfxFmodTeardown, "vd-ffx-fmod-B55018", false, 0x3C888889u },
    { 0u, 0x3C23D70Au, LiteralPatchKind::BodyDirtyEps,    "vd-body-dirty01",    false, 0x3C23D70Au },
};

inline void sync_acvd_literal_patch_eas(const overed::SkuFpsTable& ft)
{
    g_literal_patches[0].ea = ft.lit_havok_step1_ea;
    g_literal_patches[1].ea = ft.lit_havok_step2_ea;
    g_literal_patches[2].ea = ft.lit_ffx_particle_fade_ea;
    g_literal_patches[3].ea = ft.lit_ow_charge_decay_ea;
    g_literal_patches[4].ea = ft.lit_enemy_vdrag01_ea;
    g_literal_patches[5].ea = ft.lit_ffx_fmod_teardown_ea;
    g_literal_patches[6].ea = ft.lit_body_dirty_eps_ea;
}

std::mutex              g_dt_mtx;
acv::FpsDtEstimator     g_dt_est{};
std::atomic<float>      g_live_dt{1.0f / 30.0f};
std::atomic<int32_t>    g_native_mode{0};
std::atomic<float>      g_measured_fps{0.0f};
std::atomic<uint64_t>   g_flip_gen{0};
std::mutex                g_tracker_mtx;
acv::FpsControllerTracker g_default_tracker{};
acv::FpsControllerTracker g_skip_tracker{};
uint64_t g_fps_window_start_us = 0;
uint32_t g_fps_window_frames   = 0;

std::mutex                 g_delay_mtx;
acv::FpsDamageDelayTracker g_delay_tracker{};
std::mutex                 g_net_pacer_mtx;
acv::FpsNetRatePacer       g_net_rate_pacer{};

std::mutex g_cam_lerp_mtx;
int        g_cam_lerp_depth   = 0;
bool       g_cam_lerp20_dirty = false;
bool       g_cam_lerp90_dirty = false;
bool       g_cam_lerp10_dirty = false;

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

inline bool valid_guest_or_stack_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xE0000000u && (ea & 3u) == 0u;
}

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
    uint32_t b = 0u;
    std::memcpy(&b, &f, sizeof(b));
    return b;
}

inline bool is_compensating_30fps()
{
    return acv::fps_is_60fps_active() && (g_native_mode.load(std::memory_order_acquire) == 2);
}

inline float live_frame_dt()
{
    const float dt = g_live_dt.load(std::memory_order_acquire);
    return (std::isfinite(dt) && dt > 0.0f) ? dt : (1.0f / 30.0f);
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
    case LiteralPatchKind::OwChargeDecay:
        return f32_to_bits(acv::fps_equivalent_decay(0.80f, clamped_dt));
    case LiteralPatchKind::EnemyVDrag01:
        return f32_to_bits(acv::fps_equivalent_lerp(0.01f, clamped_dt));
    case LiteralPatchKind::FfxFmodTeardown:
        return f32_to_bits(clamped_dt * 0.5f);
    case LiteralPatchKind::BodyDirtyEps:
        return f32_to_bits(0.01f * (clamped_dt * 30.0f));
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

    sync_pad_repeat_locked(eff_comp, eff_dt);

    static bool  s_last_comp = false;
    static float s_last_dt   = 0.0f;
    static bool  s_have_sync = false;
    const bool crossed_30 = s_have_sync &&
                            ((eff_dt >= kDt30Threshold) != (s_last_dt >= kDt30Threshold));
    if (s_have_sync && s_last_comp == eff_comp && !crossed_30 &&
        (!eff_comp || std::fabs(eff_dt - s_last_dt) < 0.00002f)) {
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
    const int target_mhz = acv::fps_get_target_vblank_mhz();
    const float snap_dt = !enabled ? (1.0f / 30.0f)
                        : (target_mhz >= 90000 ? (1000.0f / static_cast<float>(target_mhz))
                                               : (1.0f / 60.0f));
    {
        std::lock_guard<std::mutex> lk(g_dt_mtx);
        g_dt_est.snap(snap_dt);
    }
    g_live_dt.store(snap_dt, std::memory_order_release);
    if (!enabled) {
        {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.reset();
        }
        {
            std::lock_guard<std::mutex> lk(g_net_pacer_mtx);
            g_net_rate_pacer.reset();
        }
    }
    const int32_t nm = g_native_mode.load(std::memory_order_acquire);
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), nm, snap_dt);
    acv::fps_sync_gameplay_vblank(enabled && nm == 2);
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

    {
        std::lock_guard<std::mutex> tlk(g_tracker_mtx);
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
    }
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), native_mode, dt);
}

void handle_set_flip_mode(ppu_context* ctx, acv::FpsControllerTracker& tracker, const char* kind,
                          void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const int32_t  req    = static_cast<int32_t>(ctx->gpr[4]);
    const bool     en60   = acv::fps_is_60fps_active();
    int32_t        eff    = req;
    {
        std::lock_guard<std::mutex> tlk(g_tracker_mtx);
        eff = tracker.on_set_flip_mode(obj_va, req, en60);
    }

    g_native_mode.store(req, std::memory_order_release);
    const float dt = g_live_dt.load(std::memory_order_acquire);
    acv::fps_publish_title_state(g_measured_fps.load(std::memory_order_acquire), req, dt);
    acv::fps_sync_gameplay_vblank(en60 && req == 2);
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
                 const char* kind, void (*orig)(ppu_context*), bool is_skip_flip = false)
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t cur_iv = 0u;
    int32_t  native_mode = 0;
    const bool en60 = acv::fps_is_60fps_active();
    const uint64_t flip_gen = g_flip_gen.fetch_add(1ull, std::memory_order_relaxed) + 1ull;
    const bool valid_obj = valid_guest_ptr(obj_va);
    if (valid_obj) {
        cur_iv = vm_read32(obj_va + interval_off);
        uint32_t want_iv = 0u;
        {
            std::lock_guard<std::mutex> tlk(g_tracker_mtx);
            want_iv = tracker.on_flip(obj_va, cur_iv, en60, &native_mode);
        }
        g_native_mode.store(native_mode, std::memory_order_release);
        if (want_iv != 0u && cur_iv != want_iv) {
            vm_write32(obj_va + interval_off, want_iv);
            cur_iv = want_iv;
            if (fps_trace_enabled()) {
                std::fprintf(stderr, "[acvd-fps] %s::Flip live-switched vblanks -> %u (obj=0x%08X native_mode=%d fps60=%d)\n",
                             kind, want_iv, obj_va, native_mode, en60 ? 1 : 0);
            }
        }
        if (is_skip_flip && acv::fps_should_suppress_frameskip(native_mode, en60)) {
            vm_write8(obj_va + 0x2Cu, 0u);
            vm_write8(obj_va + 0x2Du, 0u);
        }
    }
    record_flip_sample(kind, native_mode, cur_iv);
    acv::fps_sync_gameplay_vblank(en60 && native_mode == 2);
    sync_runtime_patches(en60 && native_mode == 2, g_live_dt.load(std::memory_order_acquire));
    acvd::devtools_on_flip(acv::fps_is_online_locked(), en60,
                           g_measured_fps.load(std::memory_order_acquire), flip_gen);
    orig(ctx);
    drain_trampoline(ctx);
    if (is_skip_flip && valid_obj && acv::fps_should_suppress_frameskip(native_mode, en60)) {
        vm_write8(obj_va + 0x2Cu, 0u);
        vm_write8(obj_va + 0x2Du, 0u);
        ctx->gpr[3] = acv::fps_sanitize_skip_flip_return(ctx->gpr[3], native_mode, en60);
    }
}

void hook_default_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_default_tracker, "DefaultFlip", ACVD_LIFTED_FN(01493B68));
}

void hook_default_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_default_tracker, 0x14u, "DefaultFlip", ACVD_LIFTED_FN(014938A0), false);
}

void hook_skip_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_skip_tracker, "FrameSkipFlip", ACVD_LIFTED_FN(0149493C));
}

void hook_skip_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_skip_tracker, 0x10u, "FrameSkipFlip", ACVD_LIFTED_FN(014940A0), true);
}

/* Generic 30 Hz int32 countdown pacer: suppresses decrement on fractional sub-ticks and
 * rolls back automatically if the guest took an early-exit path without decrementing. */
void pace_i32_countdown_hook(ppu_context* ctx, uint32_t field_ea, float dt, void (*orig)(ppu_context*))
{
    if (!is_compensating_30fps() || !vm_base || !valid_guest_ptr(field_ea)) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }
    const int32_t pre = static_cast<int32_t>(vm_read32(field_ea));
    if (pre <= 0 || pre >= 0x7FFFFFFE) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }
    bool suppress = false;
    float prev_accum = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        suppress = g_delay_tracker.should_suppress_decrement(field_ea, pre, dt, true, &prev_accum);
    }
    if (suppress) {
        vm_write32(field_ea, static_cast<uint32_t>(pre + 1));
    }
    orig(ctx);
    drain_trampoline(ctx);
    const int32_t post = static_cast<int32_t>(vm_read32(field_ea));
    if (suppress && post == pre + 1) {
        vm_write32(field_ea, static_cast<uint32_t>(pre));
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        g_delay_tracker.rollback_last(field_ea, prev_accum);
    } else if ((!suppress && post <= 0) ||
               (post != pre && post != pre - 1 && post != pre + 1)) {
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        g_delay_tracker.on_completed(field_ea);
    }
}

thread_local acv::FpsActiveKickTracker t_active_kick;

void hook_move_ctrl_approach(ppu_context* ctx)
{
    /* AcMoveCtrl::vt[+0x80] (0x00A8EFE0) computes denom = (*(this+0x38) * 60) / dt,
     * halving lateral approach/homing stick gain at 60 FPS. */
    const uint32_t mc_va = static_cast<uint32_t>(ctx->gpr[4]);
    bool patched = false;
    uint32_t saved_dt_bits = 0u;
    if (is_compensating_30fps() && vm_base && valid_guest_ptr(mc_va)) {
        saved_dt_bits = vm_read32(mc_va + 0x1ECu);
        float dt = 0.0f;
        std::memcpy(&dt, &saved_dt_bits, sizeof(dt));
        if (std::isfinite(dt) && dt > 0.0f && dt < kDt30Threshold) {
            vm_write_f32(mc_va + 0x1ECu, 1.0f / 30.0f);
            patched = true;
        }
    }
    ACVD_LIFTED_FN(00A8EFE0)(ctx);
    drain_trampoline(ctx);
    if (patched) {
        vm_write32(mc_va + 0x1ECu, saved_dt_bits);
    }
}

void hook_move_ctrl_kick_move(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    ACVD_LIFTED_FN(00A93020)(ctx);
    drain_trampoline(ctx);
    if (!vm_base || !valid_guest_ptr(this_va)) return;
    const float dt = vm_read_f32(this_va + 0x1ECu);
    const float vx = vm_read_f32(this_va + 0x260u);
    const float vy = vm_read_f32(this_va + 0x264u);
    const float vz = vm_read_f32(this_va + 0x268u);
    t_active_kick.on_kick_move(this_va, g_flip_gen.load(std::memory_order_relaxed),
                               dt, vx, vy, vz);
    if (fps_trace_enabled()) {
        static uint32_t s_log_n = 0u;
        if (++s_log_n <= 120u || (s_log_n % 30u) == 0u) {
            std::fprintf(stderr,
                "[acvd-fps-kick] #%u 60=%d dt=%.4f st=%u pos=(%.1f,%.1f,%.1f) ay=%.4f v=(%.2f,%.2f,%.2f) drag=%.4f\n",
                s_log_n, acv::fps_is_60fps_active() ? 1 : 0, dt,
                vm_read32(this_va + 0x1B8u),
                vm_read_f32(this_va + 0x230u), vm_read_f32(this_va + 0x234u), vm_read_f32(this_va + 0x238u),
                vm_read_f32(this_va + 0x1E8u), vx, vy, vz,
                vm_read_f32(this_va + 0x1A4u));
        }
    }
}

void hook_move_ctrl_post_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[4]);
    bool patched = false;
    uint32_t saved_drag_bits = 0u;
    if (is_compensating_30fps() && vm_base && valid_guest_ptr(this_va)) {
        const float ay = vm_read_f32(this_va + 0x1E8u);
        const float dt = vm_read_f32(this_va + 0x1ECu);
        if (ay < 0.0f && dt > 0.0f && dt < kDt30Threshold) {
            saved_drag_bits = vm_read32(this_va + 0x1A4u);
            float c = 0.0f;
            std::memcpy(&c, &saved_drag_bits, sizeof(c));
            if (c > 0.0f) {
                const float c_eff = acv::fps_equivalent_euler_drag_60(c, dt);
                vm_write_f32(this_va + 0x1A4u, c_eff);
                patched = true;
            }
        }
    }
    ACVD_LIFTED_FN(00A9227C)(ctx);
    drain_trampoline(ctx);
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
        acvd::devtools_record_move_ctrl(
            this_va,
            dt, vx, vy, vz,
            vm_read_f32(this_va + 0x1E8u),
            vm_read_f32(this_va + 0x21Cu),
            vm_read_f32(this_va + 0x284u),
            vm_read_f32(this_va + 0x1A4u),
            vm_read_f32(this_va + 0x1CCu));
    }
}

void dispatch_damage_obj_set_transform(ppu_context* ctx, void (*orig)(ppu_context*), const char* tag)
{
    const uint32_t dmg_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t xf_va  = static_cast<uint32_t>(ctx->gpr[4]);
    bool shifted = false;
    uint32_t saved_xyz[3]{};
    const uint64_t fgen = g_flip_gen.load(std::memory_order_relaxed);
    if (is_compensating_30fps() && vm_base && valid_guest_or_stack_ptr(xf_va) && valid_guest_ptr(dmg_va)) {
        float dx = 0.0f, dy = 0.0f, dz = 0.0f;
        if (t_active_kick.query_reach(fgen, &dx, &dy, &dz)) {
            const uint32_t bullet_id = vm_read32(dmg_va + 0x274u);
            const float life         = vm_read_f32(dmg_va + 0x290u);
            const uint32_t mc_va     = t_active_kick.kick_mc_va;
            saved_xyz[0] = vm_read32(xf_va + 0x00u);
            saved_xyz[1] = vm_read32(xf_va + 0x04u);
            saved_xyz[2] = vm_read32(xf_va + 0x08u);
            float px = 0.0f, py = 0.0f, pz = 0.0f;
            std::memcpy(&px, &saved_xyz[0], 4);
            std::memcpy(&py, &saved_xyz[1], 4);
            std::memcpy(&pz, &saved_xyz[2], 4);
            if (valid_guest_ptr(mc_va) &&
                acv::fps_kick_damage_obj_matches(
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
                            "[acvd-fps-kick-dmg] #%u (%s vt=0x%08X id=%u) shift=(%+.2f,%+.2f,%+.2f) dt=%.4f\n",
                            s_kd_n, tag, vt, bullet_id, dx, dy, dz, t_active_kick.kick_dt);
                    }
                }
            }
        }
    }
    orig(ctx);
    drain_trampoline(ctx);
    if (shifted) {
        vm_write32(xf_va + 0x00u, saved_xyz[0]);
        vm_write32(xf_va + 0x04u, saved_xyz[1]);
        vm_write32(xf_va + 0x08u, saved_xyz[2]);
    }
}

void hook_damage_obj_set_transform(ppu_context* ctx)
{
    dispatch_damage_obj_set_transform(ctx, ACVD_LIFTED_FN(002E3790), "sub");
}

void hook_damage_obj_base_set_transform(ppu_context* ctx)
{
    dispatch_damage_obj_set_transform(ctx, ACVD_LIFTED_FN(00C983A8), "base");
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

    const float dt = live_frame_dt();
    const float deficit = (is_compensating_30fps() && valid_this)
                              ? acv::fps_kick_action_dt_deficit(dt)
                              : 0.0f;

    /* 60 FPS KickAction State 1 exit parity: at 30 FPS el steps by dt30, so
     * el <= min_dur + max_dur stays alive through dur and exits at dur + dt30.
     * At 60 FPS el exits at dur + dt60 (~16.7ms early), truncating the TAE #00
     * Kick DamageObj window. Bracket max_dur (+0x34) by +deficit. */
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

    ACVD_LIFTED_FN(00AC06E0)(ctx);
    drain_trampoline(ctx);

    if (patched_dur) {
        vm_write32(this_va + 0x34u, saved_d1_bits);
    }

    /* 60 FPS KickAction State 0 -> State 1 TAE phase parity:
     * At 30 FPS the 1-frame State 0 early-return and State 1 frame-0 pre-increment
     * each advance TAE time by dt30*60 (~2.0) while State 1's el stays 0, giving
     * tae_t = 4.0 + 60*el. At 60 FPS they advance only dt60*60 (~1.0), leaving
     * tae_t = 2.0 + 60*el so TAE #00 (40.0..46.0) misses the KickAction window
     * completely (0 active DamageObj frames). Restore the exact 30 FPS TAE lead
     * safely (only when no TAE event starts in the nudged interval). */
    if (tae_in != 0u && deficit > 0.0f) {
        const uint32_t post_st = vm_read32(this_va + 0x10u);
        const bool is_st0_exit  = (pre_st == 0u && post_st == 1u);
        const bool is_st1_entry = (pre_st == 1u && post_st == 1u && pre_el == 0.0f);
        if (is_st0_exit || is_st1_entry) {
            const float cur_t = vm_read_f32(tae_in + 0x0Cu);
            const float add_t = acv::fps_kick_tae_phase_nudge(cur_t, dt);
            if (add_t > 0.0f && !tae_has_event_start_in_range(tae_in, cur_t, cur_t + add_t)) {
                vm_write_f32(tae_in + 0x0Cu, cur_t + add_t);
                if (fps_trace_enabled()) {
                    static uint32_t s_kt_n = 0u;
                    if (++s_kt_n <= 40u || (s_kt_n % 30u) == 0u) {
                        std::fprintf(stderr,
                            "[acvd-fps-kick-tae] #%u %s tae_t=%.3f->%.3f dt=%.4f\n",
                            s_kt_n, is_st0_exit ? "st0->1" : "st1[0]",
                            cur_t, cur_t + add_t, dt);
                    }
                }
            }
        }
    }
}

void hook_body_col_entry(ppu_context* ctx)
{
    const uint32_t col_va = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t body_va = 0u;
    float vx0 = 0.0f, vy0 = 0.0f, vz0 = 0.0f;
    if (is_compensating_30fps() && vm_base && valid_guest_ptr(col_va)) {
        const uint32_t b = vm_read32(col_va + 0x8u);
        if (valid_guest_ptr(b)) {
            body_va = b;
            vx0 = vm_read_f32(body_va + 0x60u);
            vy0 = vm_read_f32(body_va + 0x64u);
            vz0 = vm_read_f32(body_va + 0x68u);
        }
    }
    ACVD_LIFTED_FN(00AF68D0)(ctx);
    drain_trampoline(ctx);
    if (body_va != 0u) {
        const float vx1 = vm_read_f32(body_va + 0x60u);
        const float vy1 = vm_read_f32(body_va + 0x64u);
        const float vz1 = vm_read_f32(body_va + 0x68u);
        const float s = acv::fps_bodycol_tangential_scale(
            vx0, vy0, vz0, vx1, vy1, vz1, live_frame_dt());
        if (s > 1.0001f) {
            vm_write_f32(body_va + 0x60u, vx1 * s);
            vm_write_f32(body_va + 0x64u, vy1 * s);
            vm_write_f32(body_va + 0x68u, vz1 * s);
            if (fps_trace_enabled()) {
                static uint32_t s_bc_n = 0u;
                if (++s_bc_n <= 40u || (s_bc_n % 30u) == 0u) {
                    std::fprintf(stderr,
                        "[acvd-fps-col-brake] #%u body=0x%08X scale=%.3f\n",
                        s_bc_n, body_va, s);
                }
            }
        }
    }
}

void hook_damage_obj_update(ppu_context* ctx)
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    uint32_t prev_owner_ref = 0u;
    if (vm_base && valid_guest_ptr(obj_va)) {
        acv::entity_safety_acvd_damage_pre(obj_va, &prev_owner_ref);
        const uint64_t dmg_flags = vm_read64(obj_va + 0x2A8u);
        const uint32_t hit_sfx   = vm_read32(obj_va + 0x274u);
        if (acv::fps_should_restore_prox_hit_sfx(dmg_flags, hit_sfx)) {
            vm_write64(obj_va + 0x2A8u, dmg_flags | acv::kDmgFlagBulletHitSfx);
            if (fps_trace_enabled()) {
                std::fprintf(stderr,
                    "[acvd-fps-gigamissile] restored BulletHitSFX=%u on prox-terminate dmg=0x%08X\n",
                    hit_sfx, obj_va);
            }
        }
    }
    if (!is_compensating_30fps() || !vm_base || !valid_guest_ptr(obj_va)) {
        ACVD_LIFTED_FN(00C948C8)(ctx);
        drain_trampoline(ctx);
        if (prev_owner_ref != 0u) {
            acv::entity_safety_acvd_damage_post(obj_va, prev_owner_ref);
        }
        return;
    }
    const int8_t pre_delay = static_cast<int8_t>(vm_read8(obj_va + 0x2AAu));
    if (pre_delay <= 0 || pre_delay >= 127) {
        ACVD_LIFTED_FN(00C948C8)(ctx);
        drain_trampoline(ctx);
        if (prev_owner_ref != 0u) {
            acv::entity_safety_acvd_damage_post(obj_va, prev_owner_ref);
        }
        return;
    }
    bool suppress = false;
    float prev_accum = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        suppress = g_delay_tracker.should_suppress_decrement(obj_va, pre_delay, dt, true, &prev_accum);
    }
    if (suppress) {
        vm_write8(obj_va + 0x2AAu, static_cast<uint8_t>(pre_delay + 1));
    }
    ACVD_LIFTED_FN(00C948C8)(ctx);
    drain_trampoline(ctx);
    if (prev_owner_ref != 0u) {
        acv::entity_safety_acvd_damage_post(obj_va, prev_owner_ref);
    }
    const int8_t post_delay = static_cast<int8_t>(vm_read8(obj_va + 0x2AAu));
    if (suppress && post_delay == pre_delay + 1) {
        vm_write8(obj_va + 0x2AAu, static_cast<uint8_t>(pre_delay));
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        g_delay_tracker.rollback_last(obj_va, prev_accum);
    } else if ((!suppress && post_delay <= 0) ||
               (post_delay != pre_delay && post_delay != pre_delay - 1 && post_delay != pre_delay + 1)) {
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        g_delay_tracker.on_completed(obj_va);
    }
}

thread_local acv::FpsOwChargeTracker t_ow_tracker;

void hook_ow_param_rate_getter(ppu_context* ctx)
{
    const uint32_t param_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t ow_ctrl  = static_cast<uint32_t>(ctx->gpr[31]);
    const uint32_t sp       = static_cast<uint32_t>(ctx->gpr[1]);
    const float    dt       = static_cast<float>(ctx->fpr[31]);
    const bool is_ow_param  = is_compensating_30fps() && vm_base &&
                              valid_guest_ptr(param_va) && valid_guest_ptr(ow_ctrl) &&
                              vm_read32(param_va) == kVtOwParam;
    ACVD_LIFTED_FN(003363F4)(ctx);
    drain_trampoline(ctx);
    if (!is_ow_param) return;
    const uint32_t ow_state = vm_read32(ow_ctrl + 0x44u);
    const bool will_charge  = (vm_read32(ow_ctrl + 0x54u) != 0u) &&
                              (vm_read32(ow_ctrl + 0x30u) == 0u) &&
                              (vm_read_f32(ow_ctrl + 0x38u) == 0.0f);
    const int32_t cur_ap    = static_cast<int32_t>(vm_read32(ow_ctrl + 0x3Cu));
    const bool have_stk_ap  = valid_guest_or_stack_ptr(sp + 0x80u);
    const uint64_t stk_ap   = have_stk_ap ? vm_read64(sp + 0x80u) : 0ull;
    const float scale       = t_ow_tracker.scale_for_ow_state(
        ow_ctrl, param_va, sp, ow_state, will_charge, cur_ap, have_stk_ap, stk_ap, dt, true);
    if (scale < 0.999f) {
        ctx->fpr[1] = static_cast<double>(static_cast<float>(ctx->fpr[1]) * scale);
    }
}

void hook_ac_behavior_timer_set(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg_va  = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t in_val  = (vm_base && valid_guest_or_stack_ptr(arg_va)) ? vm_read32(arg_va) : 0u;
    ACVD_LIFTED_FN(00B61FB0)(ctx);
    drain_trampoline(ctx);
    if (in_val != 0u && is_compensating_30fps() && vm_base && valid_guest_ptr(this_va) &&
        vm_read32(this_va + 0xDA8u) == 3u) {
        vm_write32(this_va + 0xDA8u, acv::fps_scale_frame_count(3u, live_frame_dt(), true));
    }
}

void hook_sub_move_ctrl_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0xC0u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00A9C0FC));
}

void hook_sub_move_wrap1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0xC0u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00F0BB18));
}

void hook_sub_move_wrap2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0xC0u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00F0BD1C));
}

void hook_sub_move_wrap3(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0xC0u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00A946F0));
}

void hook_sub_move_wrap4(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0xC0u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00A943C0));
}

void hook_enemy_behav_update(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt = static_cast<float>(ctx->fpr[1]);
    const float dt = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                         ? guest_dt : live_frame_dt();
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x4F0u) : 0u,
                            dt, ACVD_LIFTED_FN(00BA1888));
}

void hook_enemy_weapon_trig(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    if (vm_base && valid_guest_ptr(this_va) &&
        vm_read32(this_va + 0x8u) != 0u && vm_read32(this_va + 0x14u) == 0u) {
        pace_i32_countdown_hook(ctx, this_va + 0x10u, dt, ACVD_LIFTED_FN(00BECC20));
    } else {
        ACVD_LIFTED_FN(00BECC20)(ctx);
        drain_trampoline(ctx);
    }
}

void hook_enemy_blade_update1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x540u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00B97610));
}

void hook_enemy_blade_wrap0(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x540u) : 0u,
                            static_cast<float>(ctx->fpr[1]), ACVD_LIFTED_FN(00B979C8));
}

void hook_enemy_blade_update2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float dt = static_cast<float>(ctx->fpr[1]);
    const bool valid_this = vm_base && valid_guest_ptr(this_va);
    const int32_t pre_0c = valid_this ? static_cast<int32_t>(vm_read32(this_va + 0xCu))  : -1;
    const int32_t pre_14 = valid_this ? static_cast<int32_t>(vm_read32(this_va + 0x14u)) : -1;
    pace_i32_countdown_hook(ctx, valid_this ? (this_va + 0xCu) : 0u, dt, ACVD_LIFTED_FN(00C6F4F8));
    if (valid_this && is_compensating_30fps() && pre_0c == 0 && pre_14 == 0 &&
        vm_read32(this_va + 0x14u) == 1u && vm_read32(this_va + 0xCu) == 0u) {
        const float eff_dt = (std::isfinite(dt) && dt > 0.0f) ? dt : live_frame_dt();
        bool suppress = false;
        {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            suppress = g_delay_tracker.should_suppress_decrement(this_va + 0xCu, 1, eff_dt, true);
        }
        if (suppress) {
            vm_write32(this_va + 0xCu, 1u);
        }
    }
}

void bracket_cam_lerp_hook(ppu_context* ctx, void (*orig)(ppu_context*))
{
    bool entered = false;
    if (is_compensating_30fps() && vm_base) {
        const float dt = live_frame_dt();
        const uint32_t want20 = f32_to_bits(acv::fps_equivalent_lerp(0.20f, dt));
        const float decay90   = acv::fps_equivalent_decay(0.90f, dt);
        const uint32_t want90 = f32_to_bits(decay90);
        const uint32_t want10 = f32_to_bits(1.0f - decay90);
        if (want20 != kCamLerp20Bits30 || want90 != kCamLerp90Bits30) {
            std::lock_guard<std::mutex> lk(g_cam_lerp_mtx);
            if (g_cam_lerp_depth == 0) {
                if (vm_read32(kAddrCamLerp20Const) == kCamLerp20Bits30) {
                    vm_write32(kAddrCamLerp20Const, want20);
                    g_cam_lerp20_dirty = true;
                }
                if (vm_read32(kAddrCamLerp90Const) == kCamLerp90Bits30) {
                    vm_write32(kAddrCamLerp90Const, want90);
                    g_cam_lerp90_dirty = true;
                }
                if (vm_read32(kAddrCamLerp10Const) == kCamLerp10Bits30) {
                    vm_write32(kAddrCamLerp10Const, want10);
                    g_cam_lerp10_dirty = true;
                }
                if (g_cam_lerp20_dirty || g_cam_lerp90_dirty || g_cam_lerp10_dirty) {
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
    drain_trampoline(ctx);
    if (entered) {
        std::lock_guard<std::mutex> lk(g_cam_lerp_mtx);
        if (g_cam_lerp_depth > 0 && --g_cam_lerp_depth == 0) {
            if (g_cam_lerp20_dirty) {
                vm_write32(kAddrCamLerp20Const, kCamLerp20Bits30);
                g_cam_lerp20_dirty = false;
            }
            if (g_cam_lerp90_dirty) {
                vm_write32(kAddrCamLerp90Const, kCamLerp90Bits30);
                g_cam_lerp90_dirty = false;
            }
            if (g_cam_lerp10_dirty) {
                vm_write32(kAddrCamLerp10Const, kCamLerp10Bits30);
                g_cam_lerp10_dirty = false;
            }
        }
    }
}

void hook_cam_follow_update1(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, ACVD_LIFTED_FN(011487C8)); }
void hook_cam_follow_update2(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, ACVD_LIFTED_FN(011489A0)); }
void hook_cam_follow_update3(ppu_context* ctx) { bracket_cam_lerp_hook(ctx, ACVD_LIFTED_FN(01148BE4)); }
void hook_cam_ctrl_update(ppu_context* ctx)    { bracket_cam_lerp_hook(ctx, ACVD_LIFTED_FN(00A18408)); }

/* ---- BLUS31194 UNAC, AI, & P2P netcode virtual hooks ---- */

void dispatch_unac_custom_ai_caller(ppu_context* ctx, uint32_t unac_ai_va, void (*orig)(ppu_context*))
{
    const uint32_t list_base = (vm_base && valid_guest_ptr(unac_ai_va)) ? (unac_ai_va + 8u) : 0u;
    const uint32_t old_cnt   = (list_base && valid_guest_ptr(list_base + 0x500u))
                                   ? vm_read32(list_base + 0x500u) : 0u;
    orig(ctx);
    drain_trampoline(ctx);
    if (!is_compensating_30fps() || !vm_base || !list_base || !valid_guest_ptr(list_base + 0x500u)) return;
    const uint32_t new_cnt = vm_read32(list_base + 0x500u);
    if (new_cnt > old_cnt && new_cnt <= 64u) {
        const uint32_t scaled_ttl = acv::fps_scale_frame_count(3u, live_frame_dt(), true);
        for (uint32_t idx = old_cnt; idx < new_cnt; ++idx) {
            const uint32_t ttl_ea = list_base + idx * 0x14u + 0x10u;
            if (vm_read32(ttl_ea) == 3u) {
                vm_write32(ttl_ea, scaled_ttl);
            }
        }
    }
}

void hook_unac_ai_caller1(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t unac_ai = (vm_base && valid_guest_ptr(this_va) && valid_guest_ptr(this_va + 0x46C0u))
                                 ? vm_read32(this_va + 0x46C0u) : 0u;
    dispatch_unac_custom_ai_caller(ctx, unac_ai, ACVD_LIFTED_FN(002F4AD0));
}

void hook_unac_ai_caller1_thunk(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t unac_ai = (vm_base && valid_guest_ptr(this_va) && valid_guest_ptr(this_va + 0x46C0u))
                                 ? vm_read32(this_va + 0x46C0u) : 0u;
    dispatch_unac_custom_ai_caller(ctx, unac_ai, ACVD_LIFTED_FN(01A6B7D4));
}

void hook_unac_ai_caller2(ppu_context* ctx)
{
    /* func_002F8BD4 forwards incoming r4 (saved in r27 -> r25) to func_003FA8A0. */
    dispatch_unac_custom_ai_caller(ctx, static_cast<uint32_t>(ctx->gpr[4]), ACVD_LIFTED_FN(002F8BD4));
}

void hook_unac_ai_caller3(ppu_context* ctx)
{
    dispatch_unac_custom_ai_caller(ctx, static_cast<uint32_t>(ctx->gpr[3]), ACVD_LIFTED_FN(002F9FC0));
}

void hook_unac_ai_caller3_thunk(ppu_context* ctx)
{
    dispatch_unac_custom_ai_caller(ctx, static_cast<uint32_t>(ctx->gpr[3]), ACVD_LIFTED_FN(002FA4E8));
}

void dispatch_unac_target_container_update(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt   = static_cast<float>(ctx->fpr[1]);
    const float dt         = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                                 ? guest_dt : live_frame_dt();
    if (!is_compensating_30fps() || !vm_base || !valid_guest_ptr(this_va)) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }
    const uint32_t begin_pre = vm_read32(this_va + 0x14u);
    const uint32_t end_pre   = vm_read32(this_va + 0x18u);
    if (!valid_guest_ptr(begin_pre) || end_pre <= begin_pre ||
        ((end_pre - begin_pre) & 0x3Fu) != 0u || ((end_pre - begin_pre) >> 6) > 64u) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }
    struct TargetPreState {
        uint32_t target_id;
        uint32_t key34;
        uint32_t key38;
        int32_t  pre34;
        int32_t  pre38;
        float    prev34;
        float    prev38;
        bool     sup34;
        bool     sup38;
    };
    TargetPreState saved[64]{};
    uint32_t n_saved = 0u;
    for (uint32_t ea = begin_pre; ea < end_pre && n_saved < 64u; ea += 0x40u) {
        const uint32_t tid = vm_read32(ea + 0x00u);
        if (tid == 0u) continue;
        TargetPreState& s = saved[n_saved++];
        s.target_id = tid;
        s.key34     = (tid ^ (this_va * 2654435761u)) + 0x34u;
        s.key38     = (tid ^ (this_va * 2654435761u)) + 0x38u;
        s.pre34     = static_cast<int32_t>(vm_read32(ea + 0x34u));
        s.pre38     = static_cast<int32_t>(vm_read32(ea + 0x38u));
        {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            if (s.pre34 > 0 && s.pre34 < 0x7FFFFFFE) {
                s.sup34 = g_delay_tracker.should_suppress_decrement(s.key34, s.pre34, dt, true, &s.prev34);
            }
            if (s.pre38 > 0 && s.pre38 < 0x7FFFFFFE) {
                s.sup38 = g_delay_tracker.should_suppress_decrement(s.key38, s.pre38, dt, true, &s.prev38);
            }
        }
        if (s.sup34) vm_write32(ea + 0x34u, static_cast<uint32_t>(s.pre34 + 1));
        if (s.sup38) vm_write32(ea + 0x38u, static_cast<uint32_t>(s.pre38 + 1));
    }

    orig(ctx);
    drain_trampoline(ctx);

    if (!vm_base || !valid_guest_ptr(this_va)) return;
    const uint32_t begin_post = vm_read32(this_va + 0x14u);
    const uint32_t end_post   = vm_read32(this_va + 0x18u);
    if (!valid_guest_ptr(begin_post) || end_post < begin_post ||
        ((end_post - begin_post) & 0x3Fu) != 0u || ((end_post - begin_post) >> 6) > 64u) {
        return;
    }
    auto reconcile_field = [](uint32_t field_ea, uint32_t key, int32_t pre, bool sup, float prev_acc) {
        if (pre <= 0 || pre >= 0x7FFFFFFE) return;
        const int32_t post = static_cast<int32_t>(vm_read32(field_ea));
        if (sup && post == pre + 1) {
            vm_write32(field_ea, static_cast<uint32_t>(pre));
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.rollback_last(key, prev_acc);
        } else if ((!sup && post <= 0) ||
                   (post != pre && post != pre - 1 && post != pre + 1)) {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.on_completed(key);
        }
    };
    for (uint32_t i = 0u; i < n_saved; ++i) {
        const TargetPreState& s = saved[i];
        bool found = false;
        for (uint32_t ea = begin_post; ea < end_post; ea += 0x40u) {
            if (vm_read32(ea + 0x00u) == s.target_id) {
                reconcile_field(ea + 0x34u, s.key34, s.pre34, s.sup34, s.prev34);
                reconcile_field(ea + 0x38u, s.key38, s.pre38, s.sup38, s.prev38);
                found = true;
                break;
            }
        }
        if (!found) {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.on_completed(s.key34);
            g_delay_tracker.on_completed(s.key38);
        }
    }
}

void hook_unac_target_update(ppu_context* ctx) { dispatch_unac_target_container_update(ctx, ACVD_LIFTED_FN(00303B60)); }
void hook_unac_target_thunk(ppu_context* ctx)  { dispatch_unac_target_container_update(ctx, ACVD_LIFTED_FN(01A6FFB4)); }

void dispatch_ai_tactical_virtual(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt   = static_cast<float>(ctx->fpr[1]);
    const float dt         = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                                 ? guest_dt : live_frame_dt();
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x30u) : 0u, dt, orig);
}

void hook_ai_tactical_virtual(ppu_context* ctx) { dispatch_ai_tactical_virtual(ctx, ACVD_LIFTED_FN(003EA740)); }
void hook_ai_tactical_thunk(ppu_context* ctx)   { dispatch_ai_tactical_virtual(ctx, ACVD_LIFTED_FN(003EA73C)); }

void hook_ac_ai_ctrl_virtual1(ppu_context* ctx)
{
    /* func_0030D5C0(r3=this, r4=float* dt_ptr) direct-calls BOTH func_0031DAE8(this) (+0x2C0)
     * and func_0033465C(this + 0x2058) (+0x2158). Pace both fields around the virtual call. */
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dt_ptr  = static_cast<uint32_t>(ctx->gpr[4]);
    float dt = (vm_base && valid_guest_or_stack_ptr(dt_ptr)) ? vm_read_f32(dt_ptr) : 0.0f;
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.25f) dt = live_frame_dt();
    if (!is_compensating_30fps() || !vm_base || !valid_guest_ptr(this_va) ||
        !valid_guest_ptr(this_va + 0x2158u)) {
        ACVD_LIFTED_FN(0030D5C0)(ctx);
        drain_trampoline(ctx);
        return;
    }
    const uint32_t ea1 = this_va + 0x2C0u;
    const uint32_t ea2 = this_va + 0x2158u;
    const int32_t pre1 = static_cast<int32_t>(vm_read32(ea1));
    const int32_t pre2 = static_cast<int32_t>(vm_read32(ea2));
    bool sup1 = false, sup2 = false;
    float prev1 = 0.0f, prev2 = 0.0f;
    {
        std::lock_guard<std::mutex> lk(g_delay_mtx);
        if (pre1 > 0 && pre1 < 0x7FFFFFFE) {
            sup1 = g_delay_tracker.should_suppress_decrement(ea1, pre1, dt, true, &prev1);
        }
        if (pre2 > 0 && pre2 < 0x7FFFFFFE) {
            sup2 = g_delay_tracker.should_suppress_decrement(ea2, pre2, dt, true, &prev2);
        }
    }
    if (sup1) vm_write32(ea1, static_cast<uint32_t>(pre1 + 1));
    if (sup2) vm_write32(ea2, static_cast<uint32_t>(pre2 + 1));

    ACVD_LIFTED_FN(0030D5C0)(ctx);
    drain_trampoline(ctx);

    auto reconcile = [](uint32_t ea, int32_t pre, bool sup, float prev_acc) {
        if (pre <= 0 || pre >= 0x7FFFFFFE) return;
        const int32_t post = static_cast<int32_t>(vm_read32(ea));
        if (sup && post == pre + 1) {
            vm_write32(ea, static_cast<uint32_t>(pre));
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.rollback_last(ea, prev_acc);
        } else if ((!sup && post <= 0) ||
                   (post != pre && post != pre - 1 && post != pre + 1)) {
            std::lock_guard<std::mutex> lk(g_delay_mtx);
            g_delay_tracker.on_completed(ea);
        }
    };
    reconcile(ea1, pre1, sup1, prev1);
    reconcile(ea2, pre2, sup2, prev2);
}

void hook_ac_ai_ctrl_virtual2(ppu_context* ctx)
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dt_ptr  = static_cast<uint32_t>(ctx->gpr[4]);
    float dt = (vm_base && valid_guest_or_stack_ptr(dt_ptr)) ? vm_read_f32(dt_ptr) : 0.0f;
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 0.25f) dt = live_frame_dt();
    pace_i32_countdown_hook(ctx, valid_guest_ptr(this_va) ? (this_va + 0x2C0u) : 0u,
                            dt, ACVD_LIFTED_FN(003163D4));
}

void dispatch_net_vs_scene_update(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t scene_va = static_cast<uint32_t>(ctx->gpr[3]);
    const float guest_dt    = static_cast<float>(ctx->fpr[1]);
    const float dt          = (std::isfinite(guest_dt) && guest_dt > 0.0f && guest_dt <= 0.25f)
                                  ? guest_dt : live_frame_dt();
    uint32_t rc_va = 0u;
    if (is_compensating_30fps() && vm_base && valid_guest_ptr(scene_va) &&
        valid_guest_ptr(scene_va + kOffAcvdNetVsRateCtrlPtr)) {
        const uint32_t cand = vm_read32(scene_va + kOffAcvdNetVsRateCtrlPtr);
        if (valid_guest_ptr(cand)) rc_va = cand;
    }
    bool suppress_p2p_step = false;
    if (rc_va != 0u) {
        std::lock_guard<std::mutex> lk(g_net_pacer_mtx);
        suppress_p2p_step = !g_net_rate_pacer.should_step(rc_va, dt, true);
    }
    if (!suppress_p2p_step) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }
    const uint32_t saved_rate_num = vm_read32(rc_va + 0x04u);
    const uint32_t saved_accum    = vm_read32(rc_va + 0x0Cu);
    const uint32_t saved_bytes    = vm_read32(rc_va + 0x208u);
    const float    saved_timer    = vm_read_f32(rc_va + 0x210u);
    vm_write32(rc_va + 0x208u, 0u);

    orig(ctx);
    drain_trampoline(ctx);

    if (vm_base && valid_guest_ptr(scene_va) &&
        vm_read32(scene_va + kOffAcvdNetVsRateCtrlPtr) == rc_va) {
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

void hook_net_vs_scene_thunk(ppu_context* ctx)  { dispatch_net_vs_scene_update(ctx, ACVD_LIFTED_FN(00EA9014)); }
void hook_net_vs_scene_update(ppu_context* ctx) { dispatch_net_vs_scene_update(ctx, ACVD_LIFTED_FN(00EA9018)); }

void guard_blade_hitshape_substep(ppu_context* ctx, void (*orig)(ppu_context*))
{
    const uint32_t this_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg_va  = static_cast<uint32_t>(ctx->gpr[4]);
    bool bumped = false;
    float accum_pre = 0.0f;
    float dt = 0.0f;
    if (is_compensating_30fps() && vm_base && valid_guest_ptr(this_va) && valid_guest_or_stack_ptr(arg_va) &&
        vm_read32(this_va + 0x28u) == 0u) {
        accum_pre = vm_read_f32(this_va + 0x38u);
        dt = vm_read_f32(arg_va + 0xE0u);
        float accum_bumped = accum_pre;
        if (acv::fps_blade_substep_bump(accum_pre, dt, &accum_bumped)) {
            vm_write_f32(this_va + 0x38u, accum_bumped);
            bumped = true;
        }
    }
    orig(ctx);
    drain_trampoline(ctx);
    if (bumped) {
        const float accum_post = vm_read_f32(this_va + 0x38u);
        vm_write_f32(this_va + 0x38u, acv::fps_blade_substep_reconcile(accum_pre, dt, accum_post));
    }
}

void hook_blade_hitshape1(ppu_context* ctx) { guard_blade_hitshape_substep(ctx, ACVD_LIFTED_FN(00B9F0D8)); }
void hook_blade_hitshape2(ppu_context* ctx) { guard_blade_hitshape_substep(ctx, ACVD_LIFTED_FN(00B9F920)); }

} // namespace

void fps_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    if (!sku.hooks_ready) return;
    {
        std::lock_guard<std::mutex> lk(g_patch_mtx);
        sync_acvd_literal_patch_eas(sku.fps);
    }
    acv::fps_register_title_sync(on_fps_toggle);
    ppu_register_function(kAddrDefaultFlip,        hook_default_flip);
    ppu_register_function(kAddrDefaultSetFlipMode, hook_default_set_flip_mode);
    ppu_register_function(kAddrSkipFlip,           hook_skip_flip);
    ppu_register_function(kAddrSkipSetFlipMode,    hook_skip_set_flip_mode);
    ppu_register_function(kAddrMoveCtrlApproach,   hook_move_ctrl_approach);
    ppu_register_function(kAddrMoveCtrlPostUpdate, hook_move_ctrl_post_update);
    ppu_register_function(kAddrMoveCtrlKickMove,   hook_move_ctrl_kick_move);
    ppu_register_function(kAddrKickActionUpdate,   hook_kick_action_update);
    ppu_register_function(kAddrBodyColEntry,       hook_body_col_entry);
    ppu_register_function(kAddrDamageObjSetXform,     hook_damage_obj_set_transform);
    ppu_register_function(kAddrDamageObjBaseSetXform, hook_damage_obj_base_set_transform);
    ppu_register_function(kAddrDamageObjUpdate,       hook_damage_obj_update);
    ppu_register_function(kAddrOwParamRateGetter,  hook_ow_param_rate_getter);
    ppu_register_function(kAddrAcBehaviorTimerSet, hook_ac_behavior_timer_set);
    ppu_register_function(kAddrSubMoveCtrlUpdate,  hook_sub_move_ctrl_update);
    ppu_register_function(kAddrSubMoveWrap1,       hook_sub_move_wrap1);
    ppu_register_function(kAddrSubMoveWrap2,       hook_sub_move_wrap2);
    ppu_register_function(kAddrSubMoveWrap3,       hook_sub_move_wrap3);
    ppu_register_function(kAddrSubMoveWrap4,       hook_sub_move_wrap4);
    ppu_register_function(kAddrEnemyBehavUpdate,   hook_enemy_behav_update);
    ppu_register_function(kAddrEnemyWeaponTrig,    hook_enemy_weapon_trig);
    ppu_register_function(kAddrEnemyBladeUpdate1,  hook_enemy_blade_update1);
    ppu_register_function(kAddrEnemyBladeWrap0,    hook_enemy_blade_wrap0);
    ppu_register_function(kAddrBladeHitShape1,     hook_blade_hitshape1);
    ppu_register_function(kAddrBladeHitShape2,     hook_blade_hitshape2);
    ppu_register_function(kAddrEnemyBladeUpdate2,  hook_enemy_blade_update2);
    ppu_register_function(kAddrCamFollowUpdate1,   hook_cam_follow_update1);
    ppu_register_function(kAddrCamFollowUpdate2,   hook_cam_follow_update2);
    ppu_register_function(kAddrCamFollowUpdate3,   hook_cam_follow_update3);
    ppu_register_function(kAddrCamCtrlUpdate,      hook_cam_ctrl_update);
    ppu_register_function(kAddrUnacAiCaller1,      hook_unac_ai_caller1);
    ppu_register_function(kAddrUnacAiCaller1Thunk, hook_unac_ai_caller1_thunk);
    ppu_register_function(kAddrUnacAiCaller2,      hook_unac_ai_caller2);
    ppu_register_function(kAddrUnacAiCaller3,      hook_unac_ai_caller3);
    ppu_register_function(kAddrUnacAiCaller3Thunk, hook_unac_ai_caller3_thunk);
    ppu_register_function(kAddrUnacTargetUpdate,   hook_unac_target_update);
    ppu_register_function(kAddrUnacTargetThunk,    hook_unac_target_thunk);
    ppu_register_function(kAddrAiTacticalVirtual,  hook_ai_tactical_virtual);
    ppu_register_function(kAddrAiTacticalThunk,    hook_ai_tactical_thunk);
    ppu_register_function(kAddrAcAiCtrlVirtual1,   hook_ac_ai_ctrl_virtual1);
    ppu_register_function(kAddrAcAiCtrlVirtual2,   hook_ac_ai_ctrl_virtual2);
    ppu_register_function(kAddrNetVsSceneThunk,    hook_net_vs_scene_thunk);
    ppu_register_function(kAddrNetVsSceneUpdate,   hook_net_vs_scene_update);
}

} // namespace acvd
#endif /* PS3_GAME_SPLIT */
