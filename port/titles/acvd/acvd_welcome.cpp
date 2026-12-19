#include "acvd_welcome.h"

#ifdef PS3_GAME_SPLIT
#include "ps3emu/ppu_lift.h"
#include "acvd_game_calls.h"

#include <atomic>
#include <chrono>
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

constexpr uint32_t kAddrBootMsgStart    = 0x00928D9Cu;
constexpr uint32_t kAddrWelcomeTipsInit = 0x007B5EFCu;
constexpr uint32_t kAddrWelcomeTipsUpd  = 0x007B7AF0u;
constexpr uint32_t kVtBootMsgTask       = 0x01CBE600u;
constexpr uint32_t kVtBootMsgDesc       = 0x01CBE728u;
constexpr uint32_t kVtWelcomeOwner      = 0x01CA8D08u;
constexpr uint32_t kVtWelcomeNotice     = 0x01CA8DA0u;
constexpr uint32_t kGuestAddrLimit      = 0xD0000000u;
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
    if (guest_range(owner, 0xDCu) && vm_read32(owner) == kVtWelcomeOwner) {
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
    ppu_register_function(kAddrBootMsgStart,    hook_boot_message_start);
    ppu_register_function(kAddrWelcomeTipsUpd,  hook_welcome_tips_update);
    ppu_register_function(kAddrWelcomeTipsInit, hook_welcome_tips_init);
}

} // namespace acvd
#endif /* PS3_GAME_SPLIT */
