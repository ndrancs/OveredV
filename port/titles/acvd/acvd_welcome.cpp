#include "acvd_welcome.h"

#ifdef PS3_GAME_SPLIT
#include "overed_title.h"
#include "ps3emu/ppu_lift.h"
#include "acvd_game_calls.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_indirect_call(ppu_context* ctx);
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
}

namespace acvd {

BootNagGate::Action BootNagGate::next(uint32_t msg_id, uint32_t btn_mode, bool enabled)
{
    /* BLUS31194 v01.02 offline boot nag sequence:
     *   0: 30000 (mode 0) -> SkipOk (1)
     *   1: 30023 (mode 2) -> SkipCancel (2)
     *   2: 30124 (mode 1) -> SkipCancel (2) */
    constexpr uint32_t ids[] = {30000u, 30023u, 30124u};
    constexpr uint32_t modes[] = {0u, 2u, 1u};
    if (!enabled || stage_ >= 3u || msg_id != ids[stage_] || btn_mode != modes[stage_]) {
        close();
        return Action::PassThrough;
    }
    return stage_++ == 0u ? Action::SkipOk : Action::SkipCancel;
}

int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes)
{
    int patched = 0;
    if (acv::patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                       kWelcomeNoticeHeaderId, kWelcomeNoticeHeaderText)) {
        patched++;
    }
    if (acv::patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                       kWelcomeNoticeBodyId, kWelcomeNoticeBodyText)) {
        patched++;
    }
    return patched;
}

namespace {

std::atomic<bool> skip_boot_nags{true};
std::mutex welcome_mutex;
acv::WelcomeSnapshot welcome_snapshot;
BootNagGate boot_nag_gate;
std::mutex boot_nag_mutex;
uint32_t snapshot_owner = 0;

uint64_t monotonic_us()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

inline const overed::SkuWelcomeTable& active_acvd_welcome_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acvd).welcome;
}

#define kAddrBootMsgStart    (active_acvd_welcome_table().boot_msg_start_ea)
#define kAddrWelcomeTipsInit (active_acvd_welcome_table().welcome_tips_init_ea)
#define kAddrWelcomeTipsUpd  (active_acvd_welcome_table().welcome_tips_update_ea)
#define kVtBootMsgTask       (active_acvd_welcome_table().vt_boot_msg_task)
#define kVtBootMsgDesc       (active_acvd_welcome_table().vt_boot_msg_desc)
#define kVtWelcomeOwner      (active_acvd_welcome_table().vt_welcome_owner)
#define kVtWelcomeNotice     (active_acvd_welcome_table().vt_welcome_notice)
constexpr float    kLineGuideCenterDx   = -153.5f;     /* shifts [SPC] Start Game center 793.5 -> 640.0 */
constexpr float    kPhaseMsgCenterDx    = -270.0f;     /* shifts right-aligned @PhaseMessage ("Loading...") center 910.0 -> 640.0 */
constexpr float    kPhaseMsgCenteredL   = 705.0f + kPhaseMsgCenterDx; /* 435.0 */
constexpr uint32_t kGuestAddrLimit      = 0xD0000000u;
constexpr uint64_t kStackAddrLimit      = 0xE0000000ull; /* PS3 PPU stack lives in 0xD0000000..0xDFFFFFFF */
constexpr size_t   kMaxWelcomeFmgScan   = 1024u * 1024u;

bool guest_range(uint64_t addr, uint32_t bytes)
{
    return vm_base && addr >= 0x00010000u && (addr & 3u) == 0u &&
           addr < kGuestAddrLimit && bytes <= kGuestAddrLimit - addr;
}

bool env_is_one(const char* name)
{
    const char* value = std::getenv(name);
    return value && std::strcmp(value, "1") == 0;
}

bool strictly_offline()
{
    const char* mode = std::getenv("ACV_NET_MODE");
    const char* server = std::getenv("PSNR_SERVER");
    return (!mode || std::strcmp(mode, "offline") == 0) &&
           (!server || !*server) && !env_is_one("PS3_NET_ONLINE") &&
           !env_is_one("ACV_BOOT_NAGS_STOCK");
}

void close_boot_gate()
{
    std::lock_guard<std::mutex> lock(boot_nag_mutex);
    boot_nag_gate.close();
}

inline bool valid_opd_range(uint32_t ea)
{
    return guest_range(ea, 8u) && ea >= 0x01C00000u && ea < 0x01F00000u;
}

inline bool valid_code_range(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0x01C00000u && (ea & 3u) == 0u;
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

inline bool widget_is_visible(uint32_t obj_va)
{
    return guest_range(obj_va, 0x18u) && ((vm_read32(obj_va + 0x14u) & 0x40000000u) != 0u);
}

bool get_widget_rect(ppu_context* ctx, uint32_t obj_va,
                     float* out_l, float* out_t, float* out_r, float* out_b)
{
    if (!guest_range(obj_va, 0x20u)) return false;
    const uint32_t vt = vm_read32(obj_va);
    if (!guest_range(vt, 0x64u)) return false;
    const uint32_t opd = vm_read32(vt + 0x4Cu);
    if (!valid_opd_range(opd)) return false;
    const uint32_t fn  = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (!valid_code_range(fn)) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp >= kStackAddrLimit) return false;

    ppu_context sub = *ctx;
    sub.gpr[1] = (old_sp - 0x200ull) & ~0xFull;
    const uint32_t rect_ea = static_cast<uint32_t>(sub.gpr[1] + 0x80ull);
    vm_write64(sub.gpr[1], old_sp);
    vm_write32(rect_ea + 0u, 0u);
    vm_write32(rect_ea + 4u, 0u);
    vm_write32(rect_ea + 8u, 0u);
    vm_write32(rect_ea + 12u, 0u);
    sub.gpr[2] = toc;
    sub.gpr[3] = rect_ea;
    sub.gpr[4] = obj_va;
    sub.ctr    = fn;
    sub.lr     = 0x00010000ull;
    ps3_indirect_call(&sub);
    drain_trampoline(&sub);

    const float l = vm_read_f32(rect_ea + 0u);
    const float t = vm_read_f32(rect_ea + 4u);
    const float r = vm_read_f32(rect_ea + 8u);
    const float b = vm_read_f32(rect_ea + 12u);
    if (!std::isfinite(l) || !std::isfinite(t) || !std::isfinite(r) || !std::isfinite(b)) {
        return false;
    }
    *out_l = l; *out_t = t; *out_r = r; *out_b = b;
    return true;
}

bool set_widget_rect(ppu_context* ctx, uint32_t obj_va, float l, float t, float r, float b)
{
    if (!guest_range(obj_va, 0x20u)) return false;
    const uint32_t vt = vm_read32(obj_va);
    if (!guest_range(vt, 0x64u)) return false;
    const uint32_t opd = vm_read32(vt + 0x30u);
    if (!valid_opd_range(opd)) return false;
    const uint32_t fn  = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (!valid_code_range(fn)) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp >= kStackAddrLimit) return false;

    ppu_context sub = *ctx;
    sub.gpr[1] = (old_sp - 0x200ull) & ~0xFull;
    const uint32_t rect_ea = static_cast<uint32_t>(sub.gpr[1] + 0x80ull);
    vm_write64(sub.gpr[1], old_sp);
    vm_write_f32(rect_ea + 0u, l);
    vm_write_f32(rect_ea + 4u, t);
    vm_write_f32(rect_ea + 8u, r);
    vm_write_f32(rect_ea + 12u, b);
    sub.gpr[2] = toc;
    sub.gpr[3] = obj_va;
    sub.gpr[4] = rect_ea;
    sub.ctr    = fn;
    sub.lr     = 0x00010000ull;
    ps3_indirect_call(&sub);
    drain_trampoline(&sub);
    return true;
}

/* Center pilot.drb.dcx's bottom-bar "@PhaseMessage" ("Loading...") and "@LineGuide"
 * ("[SPC] Start Game") in strictly-offline mode. Stock layout puts both in the right
 * column (705..985 and 703..983) to leave room for the left-column PSN login step
 * ("@Step", 337..528), which stays blank offline:
 *   - "@PhaseMessage" (DLG[13] -> child "@Message" 43..237, align 0x902 = right-aligned
 *     to x=705+237=942 -> measured "Loading." bbox [879..941], center 910.0)
 *     shifts by -270.0 px to (435.0..715.0, visual center ~640.0).
 *   - "@LineGuide" (DLG[7] -> "[SPC] Start Game", visual center 793.5)
 *     shifts by -153.5 px to (549.5..829.5, visual center 640.0) once loading finishes. */
void center_welcome_line_guide(ppu_context* ctx, uint32_t owner_va)
{
    if (env_is_one("ACV_WELCOME_STOCK") || !guest_range(owner_va, 0xE0u)) return;
    const uint32_t dlg = vm_read32(owner_va + 0xDCu);
    if (!guest_range(dlg, 0xA0u)) return;

    const uint32_t children_ptr = vm_read32(dlg + 0x18u);
    const int32_t  children_cnt = static_cast<int32_t>(vm_read32(dlg + 0x1Cu));
    if (children_cnt <= 0 || children_cnt > 128 || !guest_range(children_ptr, static_cast<uint32_t>(children_cnt) * 4u)) {
        return;
    }

    uint32_t lg_va = 0u;
    float lg_l = 0.0f, lg_t = 0.0f, lg_r = 0.0f, lg_b = 0.0f;
    uint32_t pm_va = 0u;
    float pm_l = 0.0f, pm_t = 0.0f, pm_r = 0.0f, pm_b = 0.0f;
    bool phase_msg_visible = false;

    for (int32_t i = 0; i < children_cnt; ++i) {
        const uint32_t obj = vm_read32(children_ptr + static_cast<uint32_t>(i) * 4u);
        if (!guest_range(obj, 0x20u)) continue;
        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        if (!get_widget_rect(ctx, obj, &l, &t, &r, &b)) continue;
        const bool vis = widget_is_visible(obj);
        const float w = r - l;
        const float h = b - t;
        /* Stock pilot.drb.dcx DLG[6] children:
         *   child[1] "@LineGuide"    = (703, 609, 983, 659) -> "[SPC] Start Game"
         *   child[2] "@PhaseMessage" = (705, 609, 985, 659) -> "Loading..." / PSN login status
         *   child[4] "@Step"         = (337, 622, 528, 644) -> stays vis=1 with blank text offline */
        if (std::fabs(l - 703.0f) < 0.5f && std::fabs(t - 609.0f) < 0.5f &&
            std::fabs(w - 280.0f) < 1.0f && std::fabs(h - 50.0f) < 1.0f) {
            lg_va = obj;
            lg_l = l; lg_t = t; lg_r = r; lg_b = b;
        } else if ((std::fabs(l - 705.0f) < 0.5f || std::fabs(l - kPhaseMsgCenteredL) < 0.5f) &&
                   std::fabs(t - 609.0f) < 0.5f &&
                   std::fabs(w - 280.0f) < 1.0f && std::fabs(h - 50.0f) < 1.0f) {
            if (vis) phase_msg_visible = true;
            if (std::fabs(l - 705.0f) < 0.5f) {
                pm_va = obj;
                pm_l = l; pm_t = t; pm_r = r; pm_b = b;
            }
        }
    }

    if (pm_va && phase_msg_visible && strictly_offline()) {
        const float nl = pm_l + kPhaseMsgCenterDx;
        const float nr = pm_r + kPhaseMsgCenterDx;
        if (set_widget_rect(ctx, pm_va, nl, pm_t, nr, pm_b)) {
            static uint32_t s_last_logged_pm = 0u;
            if (s_last_logged_pm != pm_va) {
                s_last_logged_pm = pm_va;
                std::fprintf(stderr,
                             "[acvd-welcome] centered @PhaseMessage rect (%.1f..%.1f -> %.1f..%.1f)\n",
                             static_cast<double>(pm_l), static_cast<double>(pm_r),
                             static_cast<double>(nl), static_cast<double>(nr));
            }
        }
    }

    if (!lg_va || phase_msg_visible) return;
    if (!widget_is_visible(lg_va)) return;

    const float nl = lg_l + kLineGuideCenterDx;
    const float nr = lg_r + kLineGuideCenterDx;
    if (set_widget_rect(ctx, lg_va, nl, lg_t, nr, lg_b)) {
        static uint32_t s_last_logged_lg = 0u;
        if (s_last_logged_lg != lg_va) {
            s_last_logged_lg = lg_va;
            std::fprintf(stderr,
                         "[acvd-welcome] centered @LineGuide rect (%.1f..%.1f -> %.1f..%.1f)\n",
                         static_cast<double>(lg_l), static_cast<double>(lg_r),
                         static_cast<double>(nl), static_cast<double>(nr));
        }
    }
}

void hook_boot_message_start(ppu_context* ctx)
{
    const uint64_t task = ctx->gpr[3];
    auto action = BootNagGate::Action::PassThrough;
    {
        std::lock_guard<std::mutex> lock(boot_nag_mutex);
        if (!skip_boot_nags.load() || !strictly_offline() ||
            !guest_range(task, 0x20u) || vm_read32(task) != kVtBootMsgTask) {
            boot_nag_gate.close();
        } else {
            const uint32_t desc = vm_read32(task + 0x1Cu);
            if (!guest_range(desc, 0x10u) || vm_read32(desc) != kVtBootMsgDesc) {
                boot_nag_gate.close();
            } else {
                action = boot_nag_gate.next(vm_read32(desc + 4u), vm_read32(desc + 0x0Cu));
            }
        }
    }
    if (action != BootNagGate::Action::PassThrough) {
        const uint32_t desc = vm_read32(task + 0x1Cu);
        const uint32_t msg_id = vm_read32(desc + 4u);
        /* BLUS31194 v01.02: BootMsgTask completion status lives at +0x08 (shifted -4 vs ACV). */
        vm_write32(task + 0x04u, 0u);
        vm_write32(task + 0x0Cu, 0u);
        vm_write32(task + 0x10u, 0u);
        vm_write32(task + 0x14u, 0u);
        vm_write32(task + 0x08u, action == BootNagGate::Action::SkipCancel ? 2u : 1u);
        std::fprintf(stderr, "[acvd-welcome] skipped offline boot popup (msg_id=%u, result=%s)\n",
                     msg_id, action == BootNagGate::Action::SkipCancel ? "Cancel" : "OK");
        return;
    }
    ACVD_LIFTED_FN(00928D9C)(ctx);
    drain_trampoline(ctx);
}

void hook_welcome_tips_update(ppu_context* ctx)
{
    close_boot_gate();
    const uint64_t owner = ctx->gpr[3];
    ACVD_LIFTED_FN(007B7AF0)(ctx);
    drain_trampoline(ctx);

    acv::WelcomeSnapshot next;
    if (guest_range(owner, 0xE0u) && vm_read32(owner) == kVtWelcomeOwner) {
        center_welcome_line_guide(ctx, static_cast<uint32_t>(owner));
        const uint32_t notice = vm_read32(owner + 0xD8u);
        if (guest_range(notice, 0xAD64u) && vm_read32(notice) == kVtWelcomeNotice) {
            const uint32_t state = vm_read32(notice + 0xAD54u);
            next.page_count = vm_read32(notice + 0xAAB8u);
            next.current_page = vm_read32(notice + 0xAD60u);
            next.active = vm_read32(notice + 0xAD5Cu) != 0u &&
                          next.page_count > 0u && next.current_page < next.page_count &&
                          state >= 1u && state <= 3u;
        }
    }
    std::lock_guard<std::mutex> lock(welcome_mutex);
    next.generation = welcome_snapshot.generation;
    if (next.active) {
        const auto now = monotonic_us();
        if (!welcome_snapshot.active || snapshot_owner != owner ||
            now - welcome_snapshot.last_seen_us > 400000u) {
            ++next.generation;
        }
        next.last_seen_us = now;
        snapshot_owner = static_cast<uint32_t>(owner);
    } else {
        snapshot_owner = 0u;
    }
    welcome_snapshot = next;
}

void hook_welcome_tips_init(ppu_context* ctx)
{
    close_boot_gate();
    {
        std::lock_guard<std::mutex> lock(welcome_mutex);
        welcome_snapshot.active = false;
        snapshot_owner = 0u;
    }
    const uint64_t self_va = ctx->gpr[3];
    ACVD_LIFTED_FN(007B5EFC)(ctx);
    drain_trampoline(ctx);
    if (env_is_one("ACV_WELCOME_STOCK")) return;

    if (!guest_range(self_va, 0x394u)) {
        return;
    }

    const uint32_t fmg_va   = vm_read32(self_va + 0x380u);
    const uint32_t res_ptr  = vm_read32(self_va + 0x38Cu);
    const uint32_t res_size = vm_read32(self_va + 0x390u);
    if (fmg_va < 0x00010000u || fmg_va >= kGuestAddrLimit - 0x1Cu || fmg_va != res_ptr) {
        return;
    }
    if (res_size < 0x1Cu || res_size > kMaxWelcomeFmgScan || res_size > kGuestAddrLimit - fmg_va) {
        return;
    }

    const int n = patch_welcome_tips_fmg(vm_base + fmg_va, static_cast<size_t>(res_size));
    if (n > 0) {
        std::fprintf(stderr,
                     "[acvd-welcome] patched %d Welcome Screen notice string(s) at fmg=0x%08x\n",
                     n, fmg_va);
    }
}

} // namespace

void welcome_set_skip_boot_nags(bool enabled)
{
    skip_boot_nags.store(enabled);
}

acv::WelcomeSnapshot welcome_get_snapshot()
{
    std::lock_guard<std::mutex> lock(welcome_mutex);
    return welcome_snapshot;
}

bool welcome_is_active_now()
{
    const auto snapshot = welcome_get_snapshot();
    const auto now = monotonic_us();
    return snapshot.active && now >= snapshot.last_seen_us &&
           now - snapshot.last_seen_us <= 400000u;
}

void welcome_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    if (!sku.hooks_ready) return;
    if (kAddrBootMsgStart)    ppu_register_function(kAddrBootMsgStart,    hook_boot_message_start);
    if (kAddrWelcomeTipsUpd)  ppu_register_function(kAddrWelcomeTipsUpd,  hook_welcome_tips_update);
    if (kAddrWelcomeTipsInit) ppu_register_function(kAddrWelcomeTipsInit, hook_welcome_tips_init);
}

} // namespace acvd
#endif /* PS3_GAME_SPLIT */
