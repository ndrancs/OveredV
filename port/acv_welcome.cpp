#include "acv_welcome.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef ACV_WELCOME_UNIT_TEST
#  include "overed_title.h"
#  include "ps3emu/ppu_lift.h"
#  include "acv_game_calls.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
}
#endif

namespace acv {

namespace {

inline uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline uint16_t read_be16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline void write_be16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

/* Decode UTF-8 BMP string into UTF-16 code units. Rejects invalid sequences
 * or non-BMP code points cleanly (returns false). */
bool decode_utf8_bmp(const char* s, std::vector<uint16_t>& out)
{
    out.clear();
    if (!s) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80u) {
            cp = *p++;
        } else if ((*p & 0xE0u) == 0xC0u) {
            if ((p[1] & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<uint32_t>(p[0] & 0x1Fu)) << 6) |
                  static_cast<uint32_t>(p[1] & 0x3Fu);
            if (cp < 0x80u) return false;
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u) {
            if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<uint32_t>(p[0] & 0x0Fu)) << 12) |
                 ((static_cast<uint32_t>(p[1] & 0x3Fu)) << 6)  |
                  static_cast<uint32_t>(p[2] & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            p += 3;
        } else {
            return false;
        }
        out.push_back(static_cast<uint16_t>(cp));
    }
    return true;
}

}  // namespace

BootNagGate::Action BootNagGate::next(uint32_t msg_id, uint32_t btn_mode, bool enabled)
{
    constexpr uint32_t ids[] = {30000, 30023, 30124};
    constexpr uint32_t modes[] = {0, 2, 0};
    if (!enabled || stage_ >= 3 || msg_id != ids[stage_] || btn_mode != modes[stage_]) {
        close();
        return Action::PassThrough;
    }
    return stage_++ == 1 ? Action::SkipCancel : Action::SkipOk;
}

namespace {
std::atomic<bool> skip_boot_nags{true};
std::mutex welcome_mutex;
WelcomeSnapshot welcome_snapshot;

uint64_t monotonic_us()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

void welcome_set_skip_boot_nags(bool enabled)
{
    skip_boot_nags.store(enabled);
}

WelcomeSnapshot welcome_get_snapshot()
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

bool patch_fmg_utf16be_inplace(uint8_t* fmg_buf, size_t max_buf_bytes,
                               uint32_t target_id, const char* replacement_utf8)
{
    constexpr size_t kFmgHeaderSize = 0x1Cu;
    constexpr size_t kMaxFmgBytes   = 16u * 1024u * 1024u;

    if (!fmg_buf || !replacement_utf8 || max_buf_bytes < kFmgHeaderSize) {
        return false;
    }

    const uint32_t version      = read_be32(fmg_buf + 0x00);
    const uint32_t file_size    = read_be32(fmg_buf + 0x04);
    const uint8_t  format_ver   = fmg_buf[0x08];
    const uint8_t  big_endian   = fmg_buf[0x09];
    const uint32_t range_count  = read_be32(fmg_buf + 0x0C);
    const uint32_t string_count = read_be32(fmg_buf + 0x10);
    const uint32_t offsets_off  = read_be32(fmg_buf + 0x14);

    if (version != 0x00010000u || format_ver != 0x01u || big_endian == 0u) return false;
    if (file_size < kFmgHeaderSize || file_size > max_buf_bytes || file_size > kMaxFmgBytes) {
        return false;
    }
    if (range_count > (file_size - kFmgHeaderSize) / 12u) return false;
    const size_t ranges_end = kFmgHeaderSize + static_cast<size_t>(range_count) * 12u;
    if (offsets_off < ranges_end || offsets_off > file_size) return false;
    if (string_count > (file_size - offsets_off) / 4u) return false;
    const size_t min_str_off = static_cast<size_t>(offsets_off) +
                               static_cast<size_t>(string_count) * 4u;

    /* Find string index via range table (mirrors func_0026B520). */
    bool found = false;
    uint32_t str_index = 0;
    for (uint32_t i = 0; i < range_count; i++) {
        const uint8_t* r = fmg_buf + kFmgHeaderSize + static_cast<size_t>(i) * 12u;
        const uint32_t first_index = read_be32(r + 0);
        const uint32_t first_id    = read_be32(r + 4);
        const uint32_t last_id     = read_be32(r + 8);
        if (first_id <= last_id && target_id >= first_id && target_id <= last_id) {
            const uint32_t delta = target_id - first_id;
            if (delta > string_count || first_index > string_count - delta) {
                return false;
            }
            str_index = first_index + delta;
            found = true;
            break;
        }
    }
    if (!found || str_index >= string_count) return false;

    const uint32_t str_off = read_be32(fmg_buf + offsets_off + static_cast<size_t>(str_index) * 4u);
    if (str_off < min_str_off || (str_off & 1u) != 0u ||
        str_off >= file_size || file_size - str_off < 2u) {
        return false;
    }

    /* Measure existing UTF-16BE string capacity up to its NUL terminator. */
    size_t existing_units = 0;
    bool has_nul = false;
    for (size_t pos = str_off; pos + 2u <= file_size; pos += 2u) {
        if (read_be16(fmg_buf + pos) == 0u) {
            has_nul = true;
            break;
        }
        existing_units++;
    }
    if (!has_nul) return false;

    std::vector<uint16_t> units;
    if (!decode_utf8_bmp(replacement_utf8, units)) return false;
    if (units.size() > existing_units) return false;

    /* Overwrite in-place and zero-fill trailing unused code units up to the
     * original NUL terminator so no stale tail bytes remain in memory. */
    uint8_t* dst = fmg_buf + str_off;
    for (size_t i = 0; i < units.size(); i++) {
        write_be16(dst + i * 2u, units[i]);
    }
    for (size_t i = units.size(); i <= existing_units; i++) {
        write_be16(dst + i * 2u, 0u);
    }
    return true;
}

int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes)
{
    int patched = 0;
    if (patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                  kWelcomeNoticeHeaderId, kWelcomeNoticeHeaderText)) {
        patched++;
    }
    if (patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                  kWelcomeNoticeBodyId, kWelcomeNoticeBodyText)) {
        patched++;
    }
    return patched;
}

#ifndef ACV_WELCOME_UNIT_TEST

namespace {

inline const overed::SkuWelcomeTable& active_acv_welcome_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acv).welcome;
}

void DRAIN_TRAMPOLINE(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

constexpr uint32_t kGuestAddrLimit      = 0xD0000000u;
constexpr size_t   kMaxWelcomeFmgScan   = 1024u * 1024u;

BootNagGate boot_nag_gate;
std::mutex boot_nag_mutex;
uint32_t snapshot_owner = 0; // protected by welcome_mutex

bool guest_range(uint64_t addr, uint32_t bytes)
{
    return vm_base && addr >= 0x00010000u && (addr & 3u) == 0 &&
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
    const auto& wt = active_acv_welcome_table();
    const uint64_t task = ctx->gpr[3];
    auto action = BootNagGate::Action::PassThrough;
    {
        std::lock_guard<std::mutex> lock(boot_nag_mutex);
        if (!skip_boot_nags.load() || !strictly_offline() ||
            !guest_range(task, 0x20u) || vm_read32(task) != wt.vt_boot_msg_task) {
            boot_nag_gate.close();
        } else {
            const uint32_t desc = vm_read32(task + 0x1Cu);
            if (!guest_range(desc, 0x10u) || vm_read32(desc) != wt.vt_boot_msg_desc) {
                boot_nag_gate.close();
            } else {
                action = boot_nag_gate.next(vm_read32(desc + 4u), vm_read32(desc + 0x0Cu));
            }
        }
    }
    if (action != BootNagGate::Action::PassThrough) {
        const uint32_t desc = vm_read32(task + 0x1Cu);
        const uint32_t msg_id = vm_read32(desc + 4u);
        vm_write32(task + 0x04u, 0);
        vm_write32(task + 0x08u, 0);
        vm_write32(task + 0x10u, 0);
        vm_write32(task + 0x14u, 0);
        vm_write32(task + 0x0Cu, action == BootNagGate::Action::SkipCancel ? 2 : 1);
        std::fprintf(stderr, "[acv-welcome] skipped offline boot popup (msg_id=%u, result=%s)\n",
                     msg_id, action == BootNagGate::Action::SkipCancel ? "Cancel" : "OK");
        return;
    }
    ACV_LIFTED_FN(00986250)(ctx);
    DRAIN_TRAMPOLINE(ctx);
}

void hook_welcome_tips_update(ppu_context* ctx)
{
    close_boot_gate();
    const uint64_t owner = ctx->gpr[3];
    ACV_LIFTED_FN(00827E50)(ctx);
    DRAIN_TRAMPOLINE(ctx);

    const auto& wt = active_acv_welcome_table();
    WelcomeSnapshot next;
    if (guest_range(owner, 0xB4u) && vm_read32(owner) == wt.vt_welcome_owner) {
        const uint32_t notice = vm_read32(owner + 0xB0u);
        if (guest_range(notice, 0x3098u) && vm_read32(notice) == wt.vt_welcome_notice) {
            const uint32_t state = vm_read32(notice + 0x3088u);
            next.page_count = vm_read32(notice + 0x2E70u);
            next.current_page = vm_read32(notice + 0x3094u);
            next.active = vm_read32(notice + 0x3090u) != 0 &&
                          next.page_count > 0 && next.current_page < next.page_count &&
                          state >= 1 && state <= 3;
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
        snapshot_owner = 0;
    }
    welcome_snapshot = next;
}

void hook_welcome_tips_init(ppu_context* ctx)
{
    close_boot_gate();
    {
        std::lock_guard<std::mutex> lock(welcome_mutex);
        welcome_snapshot.active = false;
        snapshot_owner = 0;
    }
    const uint64_t self_va = ctx->gpr[3];
    ACV_LIFTED_FN(00825E48)(ctx);
    DRAIN_TRAMPOLINE(ctx);
    if (env_is_one("ACV_WELCOME_STOCK")) return;

    if (!guest_range(self_va, 0x2E8u)) {
        return;
    }

    const uint32_t fmg_va     = vm_read32(self_va + 0x2D0u);
    const uint32_t res_ptr    = vm_read32(self_va + 0x2DCu);
    const uint32_t res_size   = vm_read32(self_va + 0x2E0u);
    if (fmg_va < 0x00010000u || fmg_va >= kGuestAddrLimit - 0x1Cu || fmg_va != res_ptr) {
        return;
    }
    if (res_size < 0x1Cu || res_size > kMaxWelcomeFmgScan || res_size > kGuestAddrLimit - fmg_va) {
        return;
    }

    const int n = patch_welcome_tips_fmg(vm_base + fmg_va, static_cast<size_t>(res_size));
    if (n > 0) {
        std::fprintf(stderr,
                     "[acv-welcome] patched %d Welcome Screen notice string(s) at fmg=0x%08x\n",
                     n, fmg_va);
    }
}

}  // namespace

void welcome_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready) return;
    const auto& wt = sku.welcome;
    if (wt.boot_msg_start_ea)      ppu_register_function(wt.boot_msg_start_ea,      hook_boot_message_start);
    if (wt.welcome_tips_update_ea) ppu_register_function(wt.welcome_tips_update_ea, hook_welcome_tips_update);
    if (wt.welcome_tips_init_ea)   ppu_register_function(wt.welcome_tips_init_ea,   hook_welcome_tips_init);
}

#endif

}  // namespace acv
