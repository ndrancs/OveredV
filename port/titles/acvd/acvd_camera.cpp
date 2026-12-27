#include "acvd_camera.h"

#ifdef PS3_GAME_SPLIT
#include "acv_camera.h"
#include "acvd_devtools.h"
#include "acvd_game_calls.h"
#include "ps3emu/ppu_lift.h"
#include "rsx_d3d12_backend.h"
#include "vm.h"

#include <algorithm>
#include <atomic>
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

constexpr float kNativeAspect = 16.0f / 9.0f;

/* Verified BLUS31194 v01.02 guest addresses & struct offsets.
 * Note: render_ctx's embedded DLFrustum shifted -0x30 relative to ACV
 * (+0x3D0 instead of +0x400): fov=+0x410, near=+0x414, far=+0x418,
 * w=+0x41C, h=+0x420, aspect=+0x490, P=+0x4A0, VP=+0x520. */
constexpr uint32_t kAddrCamDescGetView   = 0x01141F18u; /* CamDesc::GetViewMatrix inside SetCamera 0x00F68C04 */
constexpr uint32_t kAddrDrawExecThunk    = 0x00F76C14u; /* tail-jump thunk -> func_00F76C18 */
constexpr uint32_t kAddrDrawExec         = 0x00F76C18u; /* virtual: DrawThread render queue executor */
constexpr uint32_t kAddrSceneCullMain    = 0x00A47A58u; /* pure virtual: scene frustum + occ cull + pass setup */
constexpr uint32_t kAddrSceneDispatch    = 0x00A5B7C0u; /* pure virtual: combat dispatch -> scene cull */
constexpr uint32_t kAddrSceneDispatchT1  = 0x00A5B934u; /* tail-jump thunk -> func_00A5B7C0 */
constexpr uint32_t kAddrSceneDispatchT2  = 0x00A5B938u; /* r5=0 + tail-jump thunk -> func_00A5B7C0 */
constexpr uint32_t kAddrSceneClearCombat = 0x00A06B40u; /* pure virtual: combat GetClearColor inside func_00A31C50 */
constexpr uint32_t kAddrSceneClearGarage = 0x0065CCB0u; /* pure virtual: garage GetClearColor inside func_00A31C50 */
constexpr uint32_t kAddrDeferredCamSetup = 0x00A321F0u; /* pure virtual: deferred render-thread camera/viewport setup */
constexpr uint32_t kAddrOccBuild         = 0x00A37D78u; /* pure virtual: occlusion depth-pass frustum build (01183ECC+01183C38) */
constexpr uint32_t kAddrOccUpdate        = 0x00A38350u; /* pure virtual: occlusion query buffer rebuild */
constexpr uint32_t kAddrOccUpdateThunk   = 0x00A3834Cu;
constexpr uint32_t kAddrOccUpdate2       = 0x00A39510u; /* pure virtual: occlusion query buffer rebuild #2 */
constexpr uint32_t kAddrOccBase          = 0x01FDAA30u; /* static OccMgr array base (4 slots, stride 0x350) */
constexpr uint32_t kAddrOccIdx           = 0x01FDB7D8u; /* active OccMgr slot index global */
constexpr uint32_t kAddrWorldFrustum     = 0x00A13424u; /* pure virtual: IngameWorldImpl + 0x1150 frustum sync */
constexpr uint32_t kAddrHudPassDraw      = 0x00A17E10u; /* pure virtual: Ingame HUD & MapScan render pass */
constexpr uint32_t kAddrFriendEmblemCoop = 0x00681440u; /* pure virtual: MissionFrontend Friend AC Emblem/Arrow */
constexpr uint32_t kAddrFriendEmblemVs   = 0x006A2408u; /* pure virtual: VsFE_Player Friend AC Emblem/Arrow */
constexpr uint32_t kAddrCombatCsmSplit   = 0x00A3A580u; /* pure virtual: combat CSM shadow cascade splitter */
constexpr uint32_t kVtblSniperModeHud    = 0x01C9ACA0u; /* ACV_SniperMode: full-screen black scope mask */
constexpr uint32_t kAddrAuxOccRestore    = 0x011E4214u; /* pure virtual: auxiliary caller of func_01183C38 */
constexpr uint32_t kAddrAuxOccBuild      = 0x011E4830u; /* pure virtual: auxiliary caller of func_01183ECC */
constexpr uint32_t kAddrAuxOccRebuild    = 0x011E4F20u; /* pure virtual: auxiliary caller of func_011840E4 */
constexpr uint32_t kAddrWorldVisUpdate   = 0x00A81EC0u; /* pure virtual: WorldVisibilityTester::Update (vtbl 0x01CC9460 +0x08) */
constexpr uint32_t kAddrWorldVisThunk    = 0x00A81EBCu; /* tail-jump thunk -> func_00A81EC0 */
constexpr uint32_t kLrSetNearFarCaller   = 0x00F69264u; /* SetNearFar (0x00F69214) -> SetCamera (0x00F68C04) */
constexpr uint32_t kLrSetViewportCaller  = 0x010CD21Cu; /* Viewport/Scissor pass (func_00F696C8 -> SetCamera) */
constexpr uint32_t kTocFrustumBuild      = 0x01DDCDF0u; /* TOC (r2) of func_00F91088 (DLFrustum::BuildPerspective) */
constexpr uint32_t kRctxFrustumOff       = 0x3D0u;
constexpr uint32_t kRctxFovOff           = 0x410u;
constexpr uint32_t kRctxNearOff          = 0x414u;
constexpr uint32_t kRctxFarOff           = 0x418u;
constexpr uint32_t kRctxWidthOff         = 0x41Cu;
constexpr uint32_t kRctxHeightOff        = 0x420u;
constexpr uint32_t kRctxAspectOff        = 0x490u;
constexpr uint32_t kCamScratchOffset     = 0x70000u;    /* unused 4 KB page under VM_HLE_INJECT_BASE */
constexpr uint32_t kCamScratchPageBytes  = 0x1000u;     /* 4 KB total committed scratch page */
constexpr uint32_t kCamScratchSlotCount  = 16u;         /* slots 0..15 occupy 0x000..0x7FF */
constexpr uint32_t kCamScratchSlotBytes  = 128u;        /* 16 * 128 = 2048 bytes */
constexpr uint32_t kCamAspectMailboxOff  = 0xFC0u;      /* 0x70FC0: { magic=0x41435644, target_ar_bits } for acvd_ppu_hooks.c */
constexpr uint32_t kCamAspectMailboxMagic = 0x41435644u;

std::mutex             g_cache_mtx;
acv::CameraFloatCache  g_aspect_cache{};
acv::RenderCtxFovCache g_rctx_fov_cache{};
std::once_flag         g_scratch_once;
uint32_t               g_scratch_base = 0u;
std::atomic<uint32_t>  g_scratch_slot{0u};

inline void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

inline uint32_t float_to_bits(float v)
{
    uint32_t b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

inline float bits_to_float(uint32_t b)
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return vm_base && ea >= 0x00010000u && ea < 0xE0000000u && (ea & 3u) == 0u;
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

uint32_t ensure_cam_scratch_base()
{
    std::call_once(g_scratch_once, []() {
        const uint32_t ea = VM_HLE_INJECT_BASE + kCamScratchOffset;
        if (vm_commit(ea, kCamScratchPageBytes) == CELL_OK) {
            std::memset(vm_base + ea, 0, kCamScratchPageBytes);
            g_scratch_base = ea;
            /* Trigger one guest read so ppu_loader initializes g_vm_inl_rd_hole
             * (= VM_HLE_INJECT_BASE + 0x2008) before freestanding PPU hooks run. */
            (void)vm_read32(ea + kCamAspectMailboxOff);
        }
    });
    return g_scratch_base;
}

inline uint32_t bswap32_u(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

void publish_aspect_mailbox(float target_ar)
{
    const uint32_t base = ensure_cam_scratch_base();
    if (!base || !vm_base) return;
    const uint32_t mbox = base + kCamAspectMailboxOff;
    /* Pack BE(magic) in low 32 bits [mbox+0..3] and BE(ar_bits) in high 32 bits [mbox+4..7]
     * and publish with a single 8-byte aligned atomic store so freestanding PPU hooks on
     * concurrent threads never observe torn magic/aspect reads. */
    const uint64_t packed =
        static_cast<uint64_t>(bswap32_u(kCamAspectMailboxMagic)) |
        (static_cast<uint64_t>(bswap32_u(float_to_bits(target_ar))) << 32);
    auto* dst = reinterpret_cast<std::atomic<uint64_t>*>(vm_base + mbox);
    dst->store(packed, std::memory_order_release);
}

inline float effective_target_aspect()
{
    const float ar = acv::camera_effective_target_aspect(
        acv::camera_get_target_aspect(),
        acv::camera_any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0));
    publish_aspect_mailbox(ar);
    return ar;
}

void sync_aspect_mailbox_from_host()
{
    (void)effective_target_aspect();
}

bool world_zpass_occlusion_enabled()
{
    static int s_zpass = -1;
    if (s_zpass < 0) {
        const char* e = std::getenv("ACVD_WORLD_ZPASS_OCCLUSION");
        s_zpass = (e && std::strcmp(e, "1") == 0) ? 1 : 0;
    }
    return s_zpass != 0;
}

void trace_cull_hook(const char* name, uint32_t occ_mgr, uint32_t render_ctx,
                     float target_ar, float ar_before, float ar_after,
                     uint32_t occ_w_orig, uint32_t occ_w_new)
{
    if (!camera_trace_enabled()) return;
    static std::mutex s_mtx;
    static const char* s_names[16]{};
    static int s_counts[16]{};
    static int s_num = 0;
    std::lock_guard<std::mutex> lk(s_mtx);
    int slot = -1;
    for (int i = 0; i < s_num; ++i) {
        if (s_names[i] == name) { slot = i; break; }
    }
    if (slot < 0 && s_num < 16) {
        slot = s_num++;
        s_names[slot] = name;
        s_counts[slot] = 0;
    }
    const int c = (slot >= 0) ? s_counts[slot]++ : 0;
    if (c < 12 || (c % 1000) == 0) {
        std::fprintf(stderr, "[ACVD-Camera-Cull] %s #%05d occ=0x%08X rctx=0x%08X target=%.4f occ_w=%u->%u rctx_ar=%.4f->%.4f\n",
                     name, c, occ_mgr, render_ctx,
                     static_cast<double>(target_ar), occ_w_orig, occ_w_new,
                     static_cast<double>(ar_before), static_cast<double>(ar_after));
    }
}

void hook_cam_desc_get_view(ppu_context* ctx)
{
    const uint32_t cam_desc    = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r31         = static_cast<uint32_t>(ctx->gpr[31]);
    const uint32_t render_ctx  = static_cast<uint32_t>(ctx->gpr[21]);
    const uint32_t r28         = static_cast<uint32_t>(ctx->gpr[28]);
    const uint32_t r3          = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t expected_r3 = static_cast<uint32_t>(ctx->gpr[1] + 0x130u);
    const bool from_set_camera =
        (cam_desc == r31 &&
         r3 == expected_r3 &&
         valid_guest_ptr(cam_desc) &&
         valid_guest_ptr(render_ctx) &&
         r28 == static_cast<uint32_t>(render_ctx + 0xA00u));
    const uint32_t caller_lr = from_set_camera
        ? static_cast<uint32_t>(vm_read64(ctx->gpr[1] + 0x530u))
        : 0u;

    ACVD_LIFTED_FN(01141F18)(ctx);
    drain_trampoline(ctx);

    if (!from_set_camera) {
        if (camera_trace_enabled()) {
            static std::atomic<int> s_miss{0};
            const int m = s_miss.fetch_add(1, std::memory_order_relaxed);
            if (m < 8) {
                std::fprintf(stderr,
                    "[ACVD-Camera] miss #%d r4=0x%08X r31=0x%08X r21=0x%08X r28=0x%08X r3=0x%08X exp_r3=0x%08X\n",
                    m, cam_desc, r31, render_ctx, r28, r3, expected_r3);
            }
        }
        return;
    }

    const uint32_t is_ortho    = vm_read32(cam_desc + 0x48u);
    const uint32_t cur_fv_bits = vm_read32(cam_desc + 0x40u);
    const float    cur_fv      = bits_to_float(cur_fv_bits);

    if (is_ortho != 0u) {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_rctx_fov_cache.record(render_ctx, cur_fv, cur_fv);
        return;
    }

    const uint32_t aspect_ea   = render_ctx + kRctxAspectOff;
    const uint32_t cur_ar_bits = vm_read32(aspect_ea);
    const float    cur_ar      = bits_to_float(cur_ar_bits);

    float orig_ar = cur_ar;
    float orig_fv = cur_fv;
    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        orig_ar = g_aspect_cache.resolve_original(aspect_ea, cur_ar_bits, cur_ar);
        if (caller_lr == kLrSetNearFarCaller || caller_lr == kLrSetViewportCaller) {
            orig_fv = g_rctx_fov_cache.resolve_from_render_ctx(render_ctx, cur_fv);
        }
    }

    if (orig_ar >= 1.55f && orig_ar <= 1.95f && orig_fv >= 3.0f && orig_fv <= 140.0f) {
        acv::camera_publish_orig_fov_deg(orig_fv);
    }

    const bool  lock_16x9 = acv::camera_any_16x9_lock_active() || (rsx_d3d12_ui_letterbox_active() != 0);
    const float target_ar = acv::camera_effective_target_aspect(acv::camera_get_target_aspect(), lock_16x9);
    publish_aspect_mailbox(target_ar);
    const bool  lock_fov  = lock_16x9 || acv::camera_is_online_locked();
    const int   fov_off   = lock_fov ? 0 : acv::camera_get_fov_offset();
    const auto  res       = acv::camera_compute_projection(orig_ar, orig_fv, target_ar, fov_off);

    const uint32_t new_ar_bits = float_to_bits(res.aspect);
    const uint32_t new_fv_bits = float_to_bits(res.fov_y_deg);
    if (new_ar_bits != cur_ar_bits) {
        vm_write32(aspect_ea, new_ar_bits);
    }

    float recorded_written_fv = cur_fv;
    if (new_fv_bits != cur_fv_bits) {
        const uint32_t scratch_base = ensure_cam_scratch_base();
        if (scratch_base != 0u) {
            const uint32_t slot = g_scratch_slot.fetch_add(1u, std::memory_order_relaxed) &
                                  (kCamScratchSlotCount - 1u);
            const uint32_t scratch_ea = scratch_base + slot * kCamScratchSlotBytes;
            std::memcpy(vm_base + scratch_ea, vm_base + cam_desc, kCamScratchSlotBytes);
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

    if (caller_lr == 0x00A134FCu || caller_lr == 0x00A17EF0u) {
        acvd::devtools_record_camera(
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
        const bool print_it = (slot >= 0 && s_seen_cnt[slot] < 6) || (s_log_count % 500 == 0);
        if (slot >= 0) s_seen_cnt[slot]++;
        if (print_it) {
            std::fprintf(stderr,
                "[ACVD-Camera] #%06d lr=0x%08X rctx=0x%08X ar=%.4f->%.4f target=%.4f lb=%d(m=%d,rsx=%d) cur_fv=%.2f->%.2f off=%+d\n",
                s_log_count, caller_lr, render_ctx,
                static_cast<double>(orig_ar), static_cast<double>(res.aspect),
                static_cast<double>(target_ar), lock_16x9 ? 1 : 0,
                acv::camera_any_16x9_lock_active() ? 1 : 0,
                rsx_d3d12_ui_letterbox_active(),
                static_cast<double>(cur_fv), static_cast<double>(recorded_written_fv), fov_off);
        }
        s_log_count++;
    }
}

uint32_t resolve_occ_mgr_entry(int32_t explicit_idx)
{
    const uint32_t idx = (explicit_idx >= 0) ? static_cast<uint32_t>(explicit_idx) : vm_read32(kAddrOccIdx);
    /* Static OccMgr .bss array at 0x01FDAA30 holds exactly 4 slots (stride 0x350 -> 0x01FDB770). */
    if (idx >= 4u) return 0u;
    const uint32_t occ_mgr = kAddrOccBase + idx * 0x350u;
    return valid_guest_ptr(occ_mgr) ? occ_mgr : 0u;
}

/* Refcounted & mutex-serialized cull-width guard so nested/cross-thread guards on
 * render_ctx+0x41C or occ_mgr+{0x30C,0x230,0x2D0} capture orig_w only on depth 0->1
 * and restore orig_w only on depth 1->0 (never leaking a scaled 1152/2560 width). */
struct CullWidthEntry {
    uint32_t ea     = 0u;
    uint32_t orig_w = 0u;
    int      depth  = 0;
};
std::mutex g_cull_width_mtx;
std::mutex g_rctx_frustum_mtx;
constexpr size_t kCullWidthTableCap = 32u;
CullWidthEntry g_cull_width_table[kCullWidthTableCap]{};

uint32_t read_unscaled_guest_width(uint32_t w_ea)
{
    std::lock_guard<std::mutex> lk(g_cull_width_mtx);
    for (const auto& e : g_cull_width_table) {
        if (e.depth > 0 && e.ea == w_ea) {
            return e.orig_w;
        }
    }
    return vm_read32(w_ea);
}

struct ScopedGuestCullWidth {
    uint32_t ea     = 0u;
    bool     active = false;

    ScopedGuestCullWidth(uint32_t w_ea, uint32_t h_ea, float target_ar)
    {
        if (!valid_guest_ptr(w_ea) || !valid_guest_ptr(h_ea)) return;
        std::lock_guard<std::mutex> lk(g_cull_width_mtx);
        CullWidthEntry* slot = nullptr;
        CullWidthEntry* free_slot = nullptr;
        for (auto& e : g_cull_width_table) {
            if (e.depth > 0 && e.ea == w_ea) {
                slot = &e;
                break;
            }
            if (e.depth == 0 && !free_slot) {
                free_slot = &e;
            }
        }
        const uint32_t orig_w = slot ? slot->orig_w : vm_read32(w_ea);
        const uint32_t oh     = vm_read32(h_ea);
        const uint32_t nw     = acv::camera_compute_cull_width(orig_w, oh, target_ar);
        if (nw == orig_w) return;
        if (!slot) {
            if (!free_slot) return;
            slot = free_slot;
            slot->ea     = w_ea;
            slot->orig_w = orig_w;
            slot->depth  = 0;
        }
        slot->depth++;
        ea     = w_ea;
        active = true;
        vm_write32(w_ea, nw);
    }

    ~ScopedGuestCullWidth()
    {
        if (!active) return;
        std::lock_guard<std::mutex> lk(g_cull_width_mtx);
        for (auto& e : g_cull_width_table) {
            if (e.depth > 0 && e.ea == ea) {
                if (--e.depth == 0) {
                    vm_write32(ea, e.orig_w);
                    e.ea = 0u;
                    e.orig_w = 0u;
                }
                break;
            }
        }
    }
};

void run_scene_cull_with_aspect(ppu_context* ctx, const char* tag, void (*orig)(ppu_context*))
{
    const float target_ar     = effective_target_aspect();
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = resolve_occ_mgr_entry(-1);

    const bool has_rctx = valid_guest_ptr(render_ctx);
    const float ar_before = has_rctx ? bits_to_float(vm_read32(render_ctx + kRctxAspectOff)) : 0.0f;
    const uint32_t fov_before = has_rctx ? vm_read32(render_ctx + kRctxFovOff) : 0u;
    const bool need_aspect_fix = (std::fabs(target_ar - kNativeAspect) > 0.01f);

    uint8_t saved_proj_block[0x1A0]{};
    const bool restore_proj = need_aspect_fix && has_rctx &&
                              std::fabs(ar_before - target_ar) < 0.05f;
    if (restore_proj) {
        std::memcpy(saved_proj_block, vm_base + render_ctx + kRctxAspectOff, sizeof(saved_proj_block));
    }

    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        /* Scale occ_mgr+0x30C (512 -> target_ar*288) across ALL occlusion frustum builders
         * (func_01183ECC depth raster pass AND func_011840E4 query/cull test pass). Both
         * functions only feed +0x30C/+0x310 to DLFrustum::BuildPerspective while the RSX
         * 512x288 occlusion surface stays fixed, so NDC [-1,+1] matches 1:1 with target_ar
         * on 16:10, 21:9, and 32:9 with zero ultrawide edge flicker and zero 16:10 seam. */
        ScopedGuestCullWidth sc_occ30c(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                       occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(occ_mgr ? occ_mgr + 0x230u : 0u,
                                       occ_mgr ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(occ_mgr ? occ_mgr + 0x2D0u : 0u,
                                       occ_mgr ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(has_rctx ? render_ctx + kRctxWidthOff : 0u,
                                     has_rctx ? render_ctx + kRctxHeightOff : 0u, target_ar);
        orig(ctx);
        drain_trampoline(ctx);
    }

    const float ar_after = has_rctx ? bits_to_float(vm_read32(render_ctx + kRctxAspectOff)) : 0.0f;
    if (restore_proj && vm_read32(render_ctx + kRctxFovOff) == fov_before &&
        std::fabs(ar_after - target_ar) > 0.02f) {
        std::memcpy(vm_base + render_ctx + kRctxAspectOff, saved_proj_block, sizeof(saved_proj_block));
    }
    const uint32_t occ_w_new = occ_mgr
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook(tag, occ_mgr, render_ctx, target_ar, ar_before, ar_after, occ_w_orig, occ_w_new);
}

/* ACVD (BLUS31194) Performance Mode draw-phase skip masks:
 * ACVD already removed ACV's Z-prepass; Balanced skips velocity map (phase 31),
 * and Max additionally skips far shadow cascades (phases 2..4) and SFX distortion /
 * radial blur (phases 39..40). */
constexpr uint64_t kAcvdPerfMaskBalanced = (1ULL << 31u);
constexpr uint64_t kAcvdPerfMaskMax      = kAcvdPerfMaskBalanced |
                                           (1ULL << 2u) | (1ULL << 3u) | (1ULL << 4u) |
                                           (1ULL << 39u) | (1ULL << 40u);

void hook_draw_exec_f76c18(ppu_context* ctx)
{
    const int mode = acv::camera_get_performance_mode();
    const uint64_t skip_mask = (mode >= 2) ? kAcvdPerfMaskMax
                             : (mode == 1) ? kAcvdPerfMaskBalanced : 0ULL;
    if (skip_mask != 0ULL) {
        const uint32_t buf_mgr = vm_read32(static_cast<uint32_t>(ctx->gpr[2] - 0x6CD0u));
        if (valid_guest_ptr(buf_mgr)) {
            const uint32_t buf_idx = vm_read32(buf_mgr + 0x14u);
            if (buf_idx < 4u) {
                const uint32_t buf = vm_read32(buf_mgr + 4u + buf_idx * 4u);
                if (valid_guest_ptr(buf)) {
                    const uint32_t n_queues = vm_read32(buf + 0x1408u);
                    if (n_queues > 0 && n_queues <= 64u) {
                        for (uint32_t q = 0; q < n_queues; ++q) {
                            const uint32_t rq = buf + 8u + q * 0x50u;
                            const uint32_t cnt = vm_read32(rq + 0x08u);
                            if (cnt == 0 || cnt > 65536u) continue;
                            if (!valid_guest_ptr(vm_read32(rq + 0x14u))) continue;
                            const uint32_t tasks_ea = vm_read32(rq + 0x24u);
                            const uint32_t keys_ea  = vm_read32(rq + 0x28u);
                            if (!valid_guest_ptr(tasks_ea) || !valid_guest_ptr(keys_ea)) continue;
                            uint32_t dst = 0;
                            for (uint32_t i = 0; i < cnt; ++i) {
                                const uint32_t key   = vm_read32(keys_ea + i * 4u);
                                const uint32_t phase = key >> 26u;
                                const uint32_t sub   = (key >> 24u) & 3u;
                                if (phase < 64u && ((skip_mask >> phase) & 1ULL) && (sub == 1u || sub == 2u)) {
                                    /* Symmetric guard with ACV: preserve camera render-graph
                                     * state-machine tasks (cam_obj+0x478 -> 0x0065E688 / 0x0065DD38)
                                     * enqueued with sub == 1 so PopColorTarget / viewport transitions
                                     * can never be stripped from skipped phases. */
                                    const uint32_t obj_ea  = vm_read32(tasks_ea + i * 12u);
                                    const uint32_t vtbl_ea = valid_guest_ptr(obj_ea)  ? vm_read32(obj_ea) : 0u;
                                    const uint32_t opd_ea  = valid_guest_ptr(vtbl_ea) ? vm_read32(vtbl_ea + 8u) : 0u;
                                    const uint32_t fn_ea   = valid_guest_ptr(opd_ea)  ? vm_read32(opd_ea) : 0u;
                                    const bool is_render_graph_ctrl =
                                        (fn_ea == 0x0065E688u || fn_ea == 0x0065DD38u ||
                                         (fn_ea >= 0x0065D000u && fn_ea < 0x00665000u));
                                    if (!is_render_graph_ctrl) {
                                        continue;
                                    }
                                }
                                if (dst != i) {
                                    vm_write32(keys_ea + dst * 4u, key);
                                    std::memcpy(vm_base + tasks_ea + dst * 12u,
                                                vm_base + tasks_ea + i * 12u, 12u);
                                }
                                ++dst;
                            }
                            if (dst != cnt) {
                                vm_write32(rq + 0x08u, dst);
                            }
                        }
                    }
                }
            }
        }
    }
    ACVD_LIFTED_FN(00F76C18)(ctx);
    drain_trampoline(ctx);
}

void hook_scene_cull_a47a58(ppu_context* ctx)
{
    run_scene_cull_with_aspect(ctx, "A47A58", ACVD_LIFTED_FN(00A47A58));
}

void hook_scene_dispatch_a5b7c0(ppu_context* ctx)
{
    run_scene_cull_with_aspect(ctx, "A5B7C0", ACVD_LIFTED_FN(00A5B7C0));
}

void hook_scene_dispatch_a5b938(ppu_context* ctx)
{
    ctx->gpr[5] = 0;
    run_scene_cull_with_aspect(ctx, "A5B938", ACVD_LIFTED_FN(00A5B7C0));
}

void hook_aux_occ_11e4f20(ppu_context* ctx)
{
    const float target_ar     = effective_target_aspect();
    const uint32_t this_obj   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = valid_guest_ptr(this_obj) ? vm_read32(this_obj + 0xB40u) : 0u;
    const uint32_t occ_w_orig = valid_guest_ptr(occ_mgr) ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ30c(valid_guest_ptr(occ_mgr) ? occ_mgr + 0x30Cu : 0u,
                                       valid_guest_ptr(occ_mgr) ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(valid_guest_ptr(occ_mgr) ? occ_mgr + 0x230u : 0u,
                                       valid_guest_ptr(occ_mgr) ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(valid_guest_ptr(occ_mgr) ? occ_mgr + 0x2D0u : 0u,
                                       valid_guest_ptr(occ_mgr) ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);
        ACVD_LIFTED_FN(011E4F20)(ctx);
        drain_trampoline(ctx);
    }
    const uint32_t occ_w_new = valid_guest_ptr(occ_mgr)
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook("11E4F20", occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

uint32_t resolve_aux_occ_mgr(uint32_t this_obj)
{
    if (!valid_guest_ptr(this_obj)) return 0u;
    const uint32_t idx = vm_read32(this_obj + 0x19Cu);
    /* Pointer array at +0x194 has exactly 2 slots (+0x194, +0x198); +0x19C holds idx itself. */
    if (idx >= 2u) return 0u;
    const uint32_t occ_mgr = vm_read32(this_obj + 0x194u + idx * 4u);
    return valid_guest_ptr(occ_mgr) ? occ_mgr : 0u;
}

void hook_aux_occ_11e4830(ppu_context* ctx)
{
    const float target_ar     = effective_target_aspect();
    const uint32_t this_obj   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = resolve_aux_occ_mgr(this_obj);
    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ30c(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                       occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(occ_mgr ? occ_mgr + 0x230u : 0u,
                                       occ_mgr ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(occ_mgr ? occ_mgr + 0x2D0u : 0u,
                                       occ_mgr ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);
        ACVD_LIFTED_FN(011E4830)(ctx);
        drain_trampoline(ctx);
    }
    const uint32_t occ_w_new = occ_mgr
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook("11E4830", occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

void hook_aux_occ_11e4214(ppu_context* ctx)
{
    const float target_ar     = effective_target_aspect();
    const uint32_t this_obj   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = resolve_aux_occ_mgr(this_obj);
    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ30c(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                       occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(occ_mgr ? occ_mgr + 0x230u : 0u,
                                       occ_mgr ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(occ_mgr ? occ_mgr + 0x2D0u : 0u,
                                       occ_mgr ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);
        ACVD_LIFTED_FN(011E4214)(ctx);
        drain_trampoline(ctx);
    }
    const uint32_t occ_w_new = occ_mgr
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook("11E4214", occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

void hook_occ_build_a37d78(ppu_context* ctx)
{
    const float target_ar     = effective_target_aspect();
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t occ_mgr    = resolve_occ_mgr_entry(-1);
    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ30c(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                       occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(occ_mgr ? occ_mgr + 0x230u : 0u,
                                       occ_mgr ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(occ_mgr ? occ_mgr + 0x2D0u : 0u,
                                       occ_mgr ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);
        ACVD_LIFTED_FN(00A37D78)(ctx);
        drain_trampoline(ctx);
    }
    const uint32_t occ_w_new = occ_mgr
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook("A37D78", occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

void run_occ_update_with_aspect(ppu_context* ctx, const char* tag, void (*orig)(ppu_context*))
{
    const float target_ar     = effective_target_aspect();
    const int32_t  slot_idx   = static_cast<int32_t>(ctx->gpr[4]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t occ_mgr    = resolve_occ_mgr_entry(slot_idx);
    const uint32_t occ_w_orig = occ_mgr ? vm_read32(occ_mgr + 0x30Cu) : 0u;
    {
        ScopedGuestCullWidth sc_occ30c(occ_mgr ? occ_mgr + 0x30Cu : 0u,
                                       occ_mgr ? occ_mgr + 0x310u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ230(occ_mgr ? occ_mgr + 0x230u : 0u,
                                       occ_mgr ? occ_mgr + 0x234u : 0u, target_ar);
        ScopedGuestCullWidth sc_occ2d0(occ_mgr ? occ_mgr + 0x2D0u : 0u,
                                       occ_mgr ? occ_mgr + 0x2D4u : 0u, target_ar);
        ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                     valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);
        orig(ctx);
        drain_trampoline(ctx);
    }
    const uint32_t occ_w_new = occ_mgr
        ? acv::camera_compute_cull_width(occ_w_orig, vm_read32(occ_mgr + 0x310u), target_ar)
        : 0u;
    trace_cull_hook(tag, occ_mgr, render_ctx, target_ar, 0.0f, 0.0f, occ_w_orig, occ_w_new);
}

void hook_occ_update_a38350(ppu_context* ctx)
{
    run_occ_update_with_aspect(ctx, "A38350", ACVD_LIFTED_FN(00A38350));
}

void hook_occ_update_a39510(ppu_context* ctx)
{
    run_occ_update_with_aspect(ctx, "A39510", ACVD_LIFTED_FN(00A39510));
}

void hook_world_frustum_a13424(ppu_context* ctx)
{
    const uint32_t world_obj = static_cast<uint32_t>(ctx->gpr[3]);
    /* Publish target_ar BEFORE func_00A13424 so the native PPU hook on 0x01A5AD34
     * inside func_00A0F60C rebuilds world_obj+0x1150 at target_ar (preserving the
     * already-patched FOV from SetCamera + world-cull margin) BEFORE
     * world_scene->vtable[+0x44] executes at 0x00A1357C. */
    const float target_ar = effective_target_aspect();
    ACVD_LIFTED_FN(00A13424)(ctx);
    drain_trampoline(ctx);

    if (!valid_guest_ptr(world_obj)) return;

    const uint32_t frustum = world_obj + 0x1150u;
    const uint32_t cur_w   = vm_read32(frustum + 0x4Cu);
    const uint32_t cur_h   = vm_read32(frustum + 0x50u);
    const float    cur_ar  = bits_to_float(vm_read32(frustum + 0xC0u));
    const float    fov     = bits_to_float(vm_read32(frustum + 0x40u));
    const float    near_z  = bits_to_float(vm_read32(frustum + 0x44u));
    const float    far_z   = bits_to_float(vm_read32(frustum + 0x48u));
    if (cur_w < 160u || cur_w > 16384u || cur_h < 120u || cur_h > 4320u ||
        !std::isfinite(fov) || fov <= 0.01f || fov > 3.1f ||
        !std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
        return;
    }

    /* Aspect-only safety net: func_00A0F60C already copied render_ctx+0x410 (which
     * has both 16:10 Vert+ and custom fov_offset applied once by hook_cam_desc_get_view)
     * plus the game's world-cull margin. Never re-apply fov_offset or Vert+ here, or
     * +25 deg FOV compounds twice (70->95->120 deg) and causes world culling flicker. */
    const float buf_ar = static_cast<float>(cur_w) / static_cast<float>(cur_h);
    if (buf_ar < 1.15f || buf_ar > 3.70f) return;
    if (std::isfinite(cur_ar) && std::fabs(cur_ar - target_ar) <= 0.02f) return;

    const uint32_t new_w = static_cast<uint32_t>(
        std::clamp(std::round(static_cast<double>(cur_h) * static_cast<double>(target_ar)),
                   16.0, 16384.0));

    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[2] = kTocFrustumBuild;
    sub.gpr[3] = frustum;
    sub.gpr[4] = frustum;
    sub.gpr[8] = new_w;
    sub.gpr[9] = cur_h;
    sub.fpr[1] = static_cast<double>(fov);
    sub.fpr[2] = static_cast<double>(near_z);
    sub.fpr[3] = static_cast<double>(far_z);
    sub.fpr[4] = 1.0;
    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
    ACVD_LIFTED_FN(00F91088)(&sub);
    drain_trampoline(&sub);
    trace_cull_hook("A13424", 0u, world_obj, target_ar, cur_ar,
                    bits_to_float(vm_read32(frustum + 0xC0u)), cur_w, new_w);
}

/* WorldVisibilityTester::Update (vtbl 0x01CC9460 +0x08, DRAWPHASE_OCCLUSION_QUERY 0x1B):
 * Runs BVH frustum culling (func_00A81500) followed by ~133-box hardware RSX ZPASS
 * occlusion queries (func_00A81D70 -> cellGcmGetReport + label 0x52).
 * At 60 FPS, wide aspect ratios (21:9/32:9), and high FOV (+25 deg), multi-frame ZPASS
 * latency causes two geometry-flicker bugs:
 *   1) func_00A819FC / func_00A7FEFC time out after wait_frames > 5 and force 0 pixels
 *      -> VISB_OCCLUDED (1) / VISB_PARENT_OCCLUDED (2), popping buildings/terrain out.
 *   2) Stale depth-buffer ZPASS results from 1-3 frames earlier arrive after rapid 60 FPS
 *      camera turns and cull now-visible world BVH chunks for several frames.
 * Keeping exact BVH frustum culling against the target-aspect/FOV render_ctx+0x3D0 and
 * marking frustum-visible nodes VISB_VISIBLE (3) eliminates all temporal occlusion
 * flicker and removes 133 ZPASS draw+readback stalls per frame while leaving sun-flare
 * ZPASS probes (report 7) untouched. Set ACVD_WORLD_ZPASS_OCCLUSION=1 to restore stock. */
void hook_world_vis_a81ec0(ppu_context* ctx)
{
    const uint32_t this_obj   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    const float    target_ar  = effective_target_aspect();

    if (!valid_guest_ptr(this_obj) || !valid_guest_ptr(render_ctx)) {
        ACVD_LIFTED_FN(00A81EC0)(ctx);
        drain_trampoline(ctx);
        return;
    }

    /* Ensure render_ctx+0x3D0 has target_ar (preserving framebuffer width 1280) so
     * BVH frustum culling (func_00A81500) covers the full 16:10 / 21:9 / 32:9 view. */
    float ar_before = 0.0f;
    {
        std::lock_guard<std::mutex> flk(g_rctx_frustum_mtx);
        const uint32_t cur_w = read_unscaled_guest_width(render_ctx + kRctxWidthOff);
        const uint32_t cur_h = vm_read32(render_ctx + kRctxHeightOff);
        ar_before = bits_to_float(vm_read32(render_ctx + kRctxAspectOff));
        if (cur_w >= 160u && cur_w <= 16384u && cur_h >= 120u && cur_h <= 4320u) {
            const float buf_ar = static_cast<float>(cur_w) / static_cast<float>(cur_h);
            if (buf_ar >= 1.15f && buf_ar <= 3.70f &&
                (!std::isfinite(ar_before) || std::fabs(ar_before - target_ar) > 0.01f)) {
                const float fov    = bits_to_float(vm_read32(render_ctx + kRctxFovOff));
                const float near_z = bits_to_float(vm_read32(render_ctx + kRctxNearOff));
                const float far_z  = bits_to_float(vm_read32(render_ctx + kRctxFarOff));
                if (std::isfinite(fov) && fov > 0.01f && fov < 3.1f &&
                    std::isfinite(near_z) && std::isfinite(far_z) && far_z > near_z) {
                    const uint32_t new_w = static_cast<uint32_t>(
                        std::clamp(std::round(static_cast<double>(cur_h) * static_cast<double>(target_ar)),
                                   16.0, 16384.0));
                    ppu_context sub = *ctx;
                    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
                    sub.gpr[2] = kTocFrustumBuild;
                    sub.gpr[3] = render_ctx + kRctxFrustumOff;
                    sub.gpr[4] = render_ctx + kRctxFrustumOff;
                    sub.gpr[8] = new_w;
                    sub.gpr[9] = cur_h;
                    sub.fpr[1] = static_cast<double>(fov);
                    sub.fpr[2] = static_cast<double>(near_z);
                    sub.fpr[3] = static_cast<double>(far_z);
                    sub.fpr[4] = 1.0;
                    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
                    ACVD_LIFTED_FN(00F91088)(&sub);
                    drain_trampoline(&sub);
                    vm_write32(render_ctx + kRctxWidthOff, cur_w);
                }
            }
        }
    }

    if (world_zpass_occlusion_enabled()) {
        ACVD_LIFTED_FN(00A81EC0)(ctx);
        drain_trampoline(ctx);
        return;
    }

    /* Keep prev_cam_pos (+0x20..+0x2C) updated identically to func_00A81EC0. */
    vm_write32(this_obj + 0x20u, vm_read32(render_ctx + 0x510u));
    vm_write32(this_obj + 0x24u, vm_read32(render_ctx + 0x514u));
    vm_write32(this_obj + 0x28u, vm_read32(render_ctx + 0x518u));
    vm_write32(this_obj + 0x2Cu, float_to_bits(1.0f));

    const uint32_t root = vm_read32(this_obj + 0x0Cu);
    if (!valid_guest_ptr(root)) return;

    /* Run exact game BVH frustum culling against render_ctx + 0x3D0. */
    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[3] = root;
    sub.gpr[4] = render_ctx + kRctxFrustumOff;
    sub.gpr[5] = 1ull;
    ACVD_LIFTED_FN(00A81500)(&sub);
    drain_trampoline(&sub);

    /* Promote all frustum-visible BVH nodes (state != VISB_OUT_OF_SIGHT) to
     * VISB_VISIBLE (3) without issuing temporal ZPASS occlusion queries. */
    constexpr uint32_t kStackCap = 4096u;
    constexpr uint32_t kMaxNodes = 16384u;
    uint32_t stack[kStackCap];
    uint32_t sp = 0u;
    stack[sp++] = root;
    uint32_t visited = 0u;
    uint32_t visible = 0u;
    uint32_t culled  = 0u;

    while (sp > 0u && visited < kMaxNodes) {
        const uint32_t node = stack[--sp];
        visited++;
        const uint32_t state = vm_read32(node + 0x1Cu);
        if (state == 0u) {
            culled++;
            continue;
        }
        visible++;
        if (state != 3u) {
            vm_write32(node + 0x1Cu, 3u);
        }
        const int16_t child_cnt = static_cast<int16_t>(vm_read16(node + 0x04u));
        const uint32_t child_arr = vm_read32(node + 0x00u);
        if (child_cnt > 0 && child_cnt <= 256 && valid_guest_ptr(child_arr)) {
            for (int32_t i = 0; i < child_cnt && sp < kStackCap; ++i) {
                const uint32_t child = vm_read32(child_arr + static_cast<uint32_t>(i) * 4u);
                if (valid_guest_ptr(child)) {
                    stack[sp++] = child;
                }
            }
        }
    }

    if (camera_trace_enabled()) {
        static std::atomic<int> s_vis_log{0};
        const int n = s_vis_log.fetch_add(1, std::memory_order_relaxed);
        if (n < 12 || (n % 1000) == 0) {
            std::fprintf(stderr,
                "[ACVD-Camera-Vis] #%05d rctx=0x%08X ar=%.4f->%.4f target=%.4f nodes=%u vis=%u culled=%u\n",
                n, render_ctx,
                static_cast<double>(ar_before),
                static_cast<double>(bits_to_float(vm_read32(render_ctx + kRctxAspectOff))),
                static_cast<double>(target_ar), visited, visible, culled);
        }
    }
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

void hook_combat_csm_a3a580(ppu_context* ctx)
{
    const float target_ar     = effective_target_aspect();
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    ScopedGuestCullWidth sc_rctx(valid_guest_ptr(render_ctx) ? render_ctx + kRctxWidthOff : 0u,
                                 valid_guest_ptr(render_ctx) ? render_ctx + kRctxHeightOff : 0u, target_ar);

    /* Model & Shadow Detail (live): force highest-detail AC LOD0 via g_DebugSetting.lod_all_off
     * (0x01DF59B8) and scale CSM shadow cascade split distances at shadow_mgr + 0xD174..+0xD180. */
    constexpr uint32_t kAddrDebugLodAllOff = 0x01DF59B8u;
    const int detail = acv::camera_get_detail_level();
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
        const uint32_t mgr_slot  = valid_guest_ptr(r2 - 0x7F4Cu) ? vm_read32(r2 - 0x7F4Cu) : 0u;
        const uint32_t mgr_outer = valid_guest_ptr(mgr_slot) ? vm_read32(mgr_slot) : 0u;
        if (valid_guest_ptr(mgr_outer)) {
            split_base = mgr_outer + 0x10u + 0xD174u;
        }
    }
    ScopedCsmSplitScale sc_csm(split_base, csm_scale);
    ACVD_LIFTED_FN(00A3A580)(ctx);
    drain_trampoline(ctx);
}

void hook_hud_pass_draw_a17e10(ppu_context* ctx)
{
    const uint32_t hud_node = static_cast<uint32_t>(ctx->gpr[3]);
    bool sniper_active   = false;
    bool cutscene_active = false;
    if (valid_guest_ptr(hud_node)) {
        const uint32_t hud_ctrl = vm_read32(hud_node + 0x08u);
        if (valid_guest_ptr(hud_ctrl)) {
            const uint32_t fe_mgr    = vm_read32(hud_ctrl + 0x54u);
            const uint32_t active_fe = valid_guest_ptr(fe_mgr) ? vm_read32(fe_mgr + 0x08u) : 0u;
            if (valid_guest_ptr(active_fe) && vm_read32(active_fe) == kVtblSniperModeHud) {
                sniper_active = true;
            }
            const uint32_t hud_mode   = vm_read32(hud_ctrl + 0x44u);
            const int32_t  fade_state = static_cast<int32_t>(vm_read32(hud_ctrl + 0x3Cu));
            const uint8_t  bars_vis   = vm_read8(hud_ctrl + 0x3Bu);
            if (hud_mode == 0u && (fade_state <= 1 || bars_vis != 0u)) {
                cutscene_active = true;
            }
        }
    }
    acv::camera_set_runtime_letterbox(sniper_active, cutscene_active);
    ACVD_LIFTED_FN(00A17E10)(ctx);
    drain_trampoline(ctx);
}

void run_hud_marker_with_native_aspect(ppu_context* ctx, const char* tag,
                                       void (*orig)(ppu_context*))
{
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[4]);
    const float target_ar     = effective_target_aspect();
    if (std::fabs(target_ar - kNativeAspect) <= 0.01f || !valid_guest_ptr(render_ctx)) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }

    const float cur_ar  = bits_to_float(vm_read32(render_ctx + kRctxAspectOff));
    const float cur_fov = bits_to_float(vm_read32(render_ctx + kRctxFovOff));
    const float near_z  = bits_to_float(vm_read32(render_ctx + kRctxNearOff));
    const float far_z   = bits_to_float(vm_read32(render_ctx + kRctxFarOff));
    if (!std::isfinite(cur_ar) || std::fabs(cur_ar - kNativeAspect) <= 0.02f ||
        cur_ar < 1.15f || cur_ar > 3.65f ||
        !std::isfinite(cur_fov) || cur_fov < 0.05f || cur_fov > 2.5f ||
        !std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
        orig(ctx);
        drain_trampoline(ctx);
        return;
    }

    uint8_t saved_frustum[0x260];
    std::memcpy(saved_frustum, vm_base + render_ctx + kRctxFrustumOff, sizeof(saved_frustum));

    uint32_t cur_h = vm_read32(render_ctx + kRctxHeightOff);
    if (cur_h < 180u || cur_h > 4320u) cur_h = 720u;
    const uint32_t native_w = static_cast<uint32_t>(
        std::round(static_cast<double>(cur_h) * static_cast<double>(kNativeAspect)));
    const float native_fov = acv::camera_hud_projection_fov_rad(cur_fov, cur_ar);

    ppu_context sub = *ctx;
    sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
    sub.gpr[2] = kTocFrustumBuild;
    sub.gpr[3] = render_ctx + kRctxFrustumOff;
    sub.gpr[4] = render_ctx + kRctxFrustumOff;
    sub.gpr[8] = native_w;
    sub.gpr[9] = cur_h;
    sub.fpr[1] = static_cast<double>(native_fov);
    sub.fpr[2] = static_cast<double>(near_z);
    sub.fpr[3] = static_cast<double>(far_z);
    sub.fpr[4] = 1.0;
    vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
    ACVD_LIFTED_FN(00F91088)(&sub);
    drain_trampoline(&sub);

    trace_cull_hook(tag, 0u, render_ctx, target_ar, cur_ar,
                    bits_to_float(vm_read32(render_ctx + kRctxAspectOff)),
                    vm_read32(render_ctx + kRctxWidthOff), native_w);

    orig(ctx);
    drain_trampoline(ctx);

    std::memcpy(vm_base + render_ctx + kRctxFrustumOff, saved_frustum, sizeof(saved_frustum));
}

void hook_friend_emblem_coop_681440(ppu_context* ctx)
{
    run_hud_marker_with_native_aspect(ctx, "681440", ACVD_LIFTED_FN(00681440));
}

void hook_friend_emblem_vs_6a2408(ppu_context* ctx)
{
    run_hud_marker_with_native_aspect(ctx, "6A2408", ACVD_LIFTED_FN(006A2408));
}

/* BLUS31194 invokes scene->vtable[+0x20] (GetClearColor: 0x00A06B40 combat / 0x0065CCB0 garage)
 * from TWO main scene render entry points right after func_00A31FB4 / scene setup clobbers
 * render_ctx+0x3D0 (DLFrustum) back to hardcoded 1280x720 (16:9):
 *   1) func_00A059B8 (main GPU scene camera upload — twin of ACV's func_00A273E0):
 *        r29 == r16 == render_ctx, r27 == render_ctx + 0x4A0 (P matrix),
 *        r3 == r1 + 0x70, r23 == queue_holder (from func_01A534B4).
 *   2) func_00A31C50 (secondary scene pass after func_00A31FB4):
 *        r30 == render_ctx, r31 == queue_holder (from func_01A534B4),
 *        r4 == r25 == r26 == scene, r3 == r1 + 0x80, r29 == r1 + 0x70.
 * Rebuilding DLFrustum + P + invP + VP + invVP at render_ctx+0x3D0 (and patching the
 * SPU culling camera packet pushed into [queue_holder+0x18]) before func_00A059B8 copies
 * render_ctx+0x3D0..+0x62F into the GPU constant buffer aligns 3D projection & culling with
 * the RSX display aspect across 16:9, 16:10, 21:9, and 32:9 (including live F10 switches). */
void run_scene_clear_color_with_aspect(ppu_context* ctx, const char* tag, void (*orig)(ppu_context*))
{
    const uint32_t r29_ctx   = static_cast<uint32_t>(ctx->gpr[29]);
    const bool from_a059b8 =
        (valid_guest_ptr(r29_ctx) &&
         static_cast<uint32_t>(ctx->gpr[16]) == r29_ctx &&
         static_cast<uint32_t>(ctx->gpr[27]) == static_cast<uint32_t>(r29_ctx + 0x4A0u) &&
         static_cast<uint32_t>(ctx->gpr[3])  == static_cast<uint32_t>(ctx->gpr[1] + 0x70u));

    const uint32_t r30_ctx   = static_cast<uint32_t>(ctx->gpr[30]);
    const uint32_t scene     = static_cast<uint32_t>(ctx->gpr[4]);
    const bool from_a31c50 =
        (!from_a059b8 &&
         valid_guest_ptr(r30_ctx) &&
         scene == static_cast<uint32_t>(ctx->gpr[25]) &&
         scene == static_cast<uint32_t>(ctx->gpr[26]) &&
         static_cast<uint32_t>(ctx->gpr[3])  == static_cast<uint32_t>(ctx->gpr[1] + 0x80u) &&
         static_cast<uint32_t>(ctx->gpr[29]) == static_cast<uint32_t>(ctx->gpr[1] + 0x70u));

    const uint32_t render_ctx   = from_a059b8 ? r29_ctx : r30_ctx;
    const uint32_t queue_holder = from_a059b8
        ? static_cast<uint32_t>(ctx->gpr[23])
        : static_cast<uint32_t>(ctx->gpr[31]);

    orig(ctx);
    drain_trampoline(ctx);

    if (!from_a059b8 && !from_a31c50) return;

    const float target_ar = effective_target_aspect();
    (void)queue_holder;

    float ar_before = 0.0f;
    float ar_after = 0.0f;
    uint32_t cur_w = 0u;
    uint32_t new_w = 0u;
    {
        std::lock_guard<std::mutex> flk(g_rctx_frustum_mtx);
        cur_w = read_unscaled_guest_width(render_ctx + kRctxWidthOff);
        const uint32_t cur_h = vm_read32(render_ctx + kRctxHeightOff);
        if (cur_w < 160u || cur_w > 16384u || cur_h < 120u || cur_h > 4320u) return;

        const float buf_ar = static_cast<float>(cur_w) / static_cast<float>(cur_h);
        /* Only touch viewport-shaped camera frustums (16:10..32:9), never 1:1 shadow/cubemap passes. */
        if (buf_ar < 1.15f || buf_ar > 3.70f) return;

        ar_before = bits_to_float(vm_read32(render_ctx + kRctxAspectOff));
        new_w = static_cast<uint32_t>(
            std::clamp(std::round(static_cast<double>(cur_h) * static_cast<double>(target_ar)),
                       16.0, 16384.0));
        if (std::isfinite(ar_before) && std::fabs(ar_before - target_ar) <= 0.01f) {
            return;
        }

        const float fov    = bits_to_float(vm_read32(render_ctx + kRctxFovOff));
        const float near_z = bits_to_float(vm_read32(render_ctx + kRctxNearOff));
        const float far_z  = bits_to_float(vm_read32(render_ctx + kRctxFarOff));
        if (!std::isfinite(fov) || fov <= 0.01f || fov > 3.1f ||
            !std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
            return;
        }

        ppu_context sub = *ctx;
        sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
        sub.gpr[2] = kTocFrustumBuild;
        sub.gpr[3] = render_ctx + kRctxFrustumOff;
        sub.gpr[4] = render_ctx + kRctxFrustumOff;
        sub.gpr[8] = new_w;
        sub.gpr[9] = cur_h;
        sub.fpr[1] = static_cast<double>(fov);
        sub.fpr[2] = static_cast<double>(near_z);
        sub.fpr[3] = static_cast<double>(far_z);
        sub.fpr[4] = 1.0;
        vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
        ACVD_LIFTED_FN(00F91088)(&sub);
        drain_trampoline(&sub);

        vm_write32(render_ctx + kRctxWidthOff, cur_w);

        const uint32_t written_ar_bits = vm_read32(render_ctx + kRctxAspectOff);
        ar_after = bits_to_float(written_ar_bits);
        {
            std::lock_guard<std::mutex> lk(g_cache_mtx);
            g_aspect_cache.record_write(render_ctx + kRctxAspectOff, written_ar_bits, kNativeAspect);
        }
    }
    trace_cull_hook(from_a059b8 ? "A059B8" : tag, 0u, render_ctx, target_ar, ar_before, ar_after, cur_w, new_w);
}

void hook_scene_clear_combat(ppu_context* ctx)
{
    run_scene_clear_color_with_aspect(ctx, "A06B40", ACVD_LIFTED_FN(00A06B40));
}

void hook_scene_clear_garage(ppu_context* ctx)
{
    run_scene_clear_color_with_aspect(ctx, "65CCB0", ACVD_LIFTED_FN(0065CCB0));
}

/* Deferred render-thread camera setup (vtbl 0x01CC8298 +0x08, consumes func_00A31FB4's
 * 0x60-byte camera packet): when [render_ctx + 0x99C] == 0, it first binds the 1280x720
 * RSX hardware viewport via func_01A53514({0,0,pkt+0x4C,pkt+0x50}) and immediately calls
 * DLFrustum::BuildPerspective(render_ctx+0x3D0, pkt, 1280, 720, fov, near, far, lod) —
 * clobbering render_ctx+0x3D0's 3D projection matrix back to 16:9 on the deferred render
 * thread right before the main opaque/transparent scene draws!
 * Letting the original run preserves the exact 1280x720 hardware viewport (zero 16:10 clip),
 * and rebuilding render_ctx+0x3D0 afterwards aligns the actual GPU 3D projection matrix to
 * target_ar (16:10 / 21:9 / 32:9, including live F10 aspect switches). */
void hook_deferred_cam_a321f0(ppu_context* ctx)
{
    const uint32_t render_ctx = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t pkt        = static_cast<uint32_t>(ctx->gpr[6]);
    const bool took_cam_branch =
        valid_guest_ptr(render_ctx) &&
        (vm_read32(render_ctx + 0x99Cu) == 0u) &&
        valid_guest_ptr(pkt);

    ACVD_LIFTED_FN(00A321F0)(ctx);
    drain_trampoline(ctx);

    if (!took_cam_branch) return;

    const float target_ar = effective_target_aspect();
    const uint32_t cur_w  = vm_read32(pkt + 0x4Cu);
    const uint32_t cur_h  = vm_read32(pkt + 0x50u);
    if (cur_w < 160u || cur_w > 16384u || cur_h < 120u || cur_h > 4320u) return;

    const float buf_ar = static_cast<float>(cur_w) / static_cast<float>(cur_h);
    if (buf_ar < 1.15f || buf_ar > 3.70f) return;

    const float ar_before = bits_to_float(vm_read32(render_ctx + kRctxAspectOff));
    if (std::isfinite(ar_before) && std::fabs(ar_before - target_ar) <= 0.01f) {
        return;
    }

    const float fov    = bits_to_float(vm_read32(pkt + 0x40u));
    const float near_z = bits_to_float(vm_read32(pkt + 0x44u));
    const float far_z  = bits_to_float(vm_read32(pkt + 0x48u));
    const float lod_s  = bits_to_float(vm_read32(pkt + 0x54u));
    if (!std::isfinite(fov) || fov <= 0.01f || fov > 3.1f ||
        !std::isfinite(near_z) || !std::isfinite(far_z) || far_z <= near_z) {
        return;
    }

    const uint32_t new_w = static_cast<uint32_t>(
        std::clamp(std::round(static_cast<double>(cur_h) * static_cast<double>(target_ar)),
                   16.0, 16384.0));

    float ar_after = ar_before;
    {
        std::lock_guard<std::mutex> flk(g_rctx_frustum_mtx);
        ppu_context sub = *ctx;
        sub.gpr[1] = (ctx->gpr[1] - 0x100ull) & ~0xFull;
        sub.gpr[2] = kTocFrustumBuild;
        sub.gpr[3] = render_ctx + kRctxFrustumOff;
        sub.gpr[4] = pkt;
        sub.gpr[8] = new_w;
        sub.gpr[9] = cur_h;
        sub.fpr[1] = static_cast<double>(fov);
        sub.fpr[2] = static_cast<double>(near_z);
        sub.fpr[3] = static_cast<double>(far_z);
        sub.fpr[4] = std::isfinite(lod_s) && lod_s > 0.0f ? static_cast<double>(lod_s) : 1.0;
        vm_write64(static_cast<uint32_t>(sub.gpr[1] + 0x70u), 0ull);
        ACVD_LIFTED_FN(00F91088)(&sub);
        drain_trampoline(&sub);

        /* Keep hardware framebuffer pixel width (1280) at render_ctx+0x41C while retaining
         * the rebuilt target-aspect P/invP/VP/invVP/frustum planes and +0x490 aspect. */
        vm_write32(render_ctx + kRctxWidthOff, cur_w);

        const uint32_t written_ar_bits = vm_read32(render_ctx + kRctxAspectOff);
        ar_after = bits_to_float(written_ar_bits);
        {
            std::lock_guard<std::mutex> lk(g_cache_mtx);
            g_aspect_cache.record_write(render_ctx + kRctxAspectOff, written_ar_bits, kNativeAspect);
        }
    }
    trace_cull_hook("A321F0", 0u, render_ctx, target_ar, ar_before, ar_after, cur_w, new_w);
}

} // namespace

void camera_install_hooks()
{
    /* Pre-commit and zero the shared aspect mailbox page BEFORE PPU threads run so
     * freestanding hooks (acvd_ppu_hooks.c) can never read an uncommitted page. */
    (void)ensure_cam_scratch_base();
    (void)effective_target_aspect();
    acv::camera_register_title_sync(sync_aspect_mailbox_from_host);

    ppu_register_function(kAddrCamDescGetView,   hook_cam_desc_get_view);
    ppu_register_function(kAddrDrawExecThunk,    hook_draw_exec_f76c18);
    ppu_register_function(kAddrDrawExec,         hook_draw_exec_f76c18);
    ppu_register_function(kAddrSceneCullMain,    hook_scene_cull_a47a58);
    ppu_register_function(kAddrSceneDispatch,    hook_scene_dispatch_a5b7c0);
    ppu_register_function(kAddrSceneDispatchT1,  hook_scene_dispatch_a5b7c0);
    ppu_register_function(kAddrSceneDispatchT2,  hook_scene_dispatch_a5b938);
    ppu_register_function(kAddrSceneClearCombat, hook_scene_clear_combat);
    ppu_register_function(kAddrSceneClearGarage, hook_scene_clear_garage);
    ppu_register_function(kAddrDeferredCamSetup, hook_deferred_cam_a321f0);
    ppu_register_function(kAddrOccBuild,         hook_occ_build_a37d78);
    ppu_register_function(kAddrOccUpdate,        hook_occ_update_a38350);
    ppu_register_function(kAddrOccUpdateThunk,   hook_occ_update_a38350);
    ppu_register_function(kAddrOccUpdate2,       hook_occ_update_a39510);
    ppu_register_function(kAddrWorldFrustum,     hook_world_frustum_a13424);
    ppu_register_function(kAddrHudPassDraw,      hook_hud_pass_draw_a17e10);
    ppu_register_function(kAddrFriendEmblemCoop, hook_friend_emblem_coop_681440);
    ppu_register_function(kAddrFriendEmblemVs,   hook_friend_emblem_vs_6a2408);
    ppu_register_function(kAddrCombatCsmSplit,   hook_combat_csm_a3a580);
    ppu_register_function(kAddrAuxOccRestore,    hook_aux_occ_11e4214);
    ppu_register_function(kAddrAuxOccBuild,      hook_aux_occ_11e4830);
    ppu_register_function(kAddrAuxOccRebuild,    hook_aux_occ_11e4f20);
    ppu_register_function(kAddrWorldVisUpdate,   hook_world_vis_a81ec0);
    ppu_register_function(kAddrWorldVisThunk,    hook_world_vis_a81ec0);
    acv::camera_sync_backend_ui_letterbox();
    (void)effective_target_aspect();
}

} // namespace acvd
#endif /* PS3_GAME_SPLIT */
