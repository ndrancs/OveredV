/* acvd_world.cpp: clean-room Verdict War World Mode client hooks for
 * Armored Core: Verdict Day (BLUS31194 v01.02).
 *
 * Hooks & patches verified directly against BLUS31194 v01.02 ELF:
 *   - 0x019B7EA8 (Frpg2ServerClient::Initialize, virtual, direct_callers=0):
 *       RAII-guarded override of LoginConfig (+0x00 host std::string,
 *       +0x20 u16 port, +0x24..+0x30 std::vector<uint8_t> PublicKey.pem).
 *   - 0x019C2B40 (Frpg2Login::Tick, virtual, direct_callers=0):
 *       Optional ACV_WORLD_TRACE=1 state-machine logger (states 0..14).
 *   - 0x00E94318 (Battlefield selector getter, virtual, direct_callers=0):
 *       Defaults unassigned 0xFFFFFFFF -> 1 so Normal Sortie never crashes MatchBriefing.
 *   - 0x01A8E2B0 (72B ASCII .rodata slot): Regulation CDN manifest URL.
 *   - 0x01B6B130 (431B ASCII .rodata slot): Embedded Regulation RSA-2048 PKCS#1 PEM.
 *   - 0x01A8DE58 (56B UTF-16BE .rodata slot): Default ACVGameServer.IP fallback.
 */
#include "acvd_world.h"
#include "acv_world.h"

#ifdef PS3_GAME_SPLIT
#include "acvd_game_calls.h"
#include "overed_title.h"
#include "ps3emu/ppu_lift.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
}

namespace acvd {
namespace {

constexpr uint64_t kGuestAddrLimit      = 0xE0000000ull;
inline const overed::SkuWorldTable& active_acvd_world_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acvd).world;
}
#define kVaHostUTF16Slot     (active_acvd_world_table().host_utf16_slot_ea)
constexpr size_t   kHostUTF16MaxChars   = 27u;
#define kVaRegulationURLSlot (active_acvd_world_table().regulation_url_slot_ea)
constexpr size_t   kRegulationURLMaxLen = 71u;
#define kVaRegulationPemSlot (active_acvd_world_table().regulation_pem_slot_ea)
constexpr size_t   kRegulationPemMaxLen = 430u;

acv::WorldModeConfig g_acvd_world_cfg;
std::atomic<uint32_t> g_last_login_state{0xFFFFFFFFu};

inline bool guest_range(uint64_t ea, size_t len)
{
    return vm_base != nullptr && ea >= 0x00010000ull &&
           len <= kGuestAddrLimit && ea <= kGuestAddrLimit - len;
}

inline void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

std::string read_guest_dinkum_string(uint32_t str_ea)
{
    if (!guest_range(str_ea, 0x1Cu)) return {};
    const uint32_t len = vm_read32(str_ea + 0x14u);
    const uint32_t cap = vm_read32(str_ea + 0x18u);
    if (len == 0u || len > 512u) return {};
    const uint32_t data_ea = (cap > 0xFu) ? vm_read32(str_ea + 0x04u) : (str_ea + 0x04u);
    if (!guest_range(data_ea, len)) return {};
    return std::string(reinterpret_cast<const char*>(vm_base + data_ea), len);
}

/* Virtual Frpg2ServerClient::Initialize (0x019B7EA8, direct_callers=0).
 * Overrides the caller's stack-allocated Frpg2LoginConfig struct at r4:
 *   +0x00 (0x1D): Gate hostname Dinkumware std::string
 *   +0x20 (u16):  Gate TCP port
 *   +0x24 (0x10): PublicKey.pem Dinkumware std::vector<uint8_t> (alloc, first, last, end)
 * Deep-copied by 0x019B7EA8 before returning; RAII guard restores exact original bytes
 * so the caller's destructors release their original guest heap allocations safely. */
void hook_acvd_world_client_init(ppu_context* ctx)
{
    if (!g_acvd_world_cfg.enabled) {
        ACVD_LIFTED_FN(019B7EA8)(ctx);
        drain_trampoline(ctx);
        return;
    }

    const uint32_t cfg_ea   = static_cast<uint32_t>(ctx->gpr[4]);
    const uint64_t saved_sp = ctx->gpr[1];
    const size_t   host_len = g_acvd_world_cfg.gate_host.size();
    const size_t   pem_len  = g_acvd_world_cfg.pubkey_pem.size();
    const uint32_t frame_sz = static_cast<uint32_t>((0x70u + 256u + pem_len + 16u + 15u) & ~15u);

    if (!guest_range(cfg_ea, 0x34u) ||
        saved_sp < 0x00020000ull + frame_sz ||
        saved_sp >= kGuestAddrLimit) {
        std::fprintf(stderr,
                     "[acvd-world] cannot override client config (cfg=0x%08x, sp=0x%08llx)\n",
                     cfg_ea, static_cast<unsigned long long>(saved_sp));
        ACVD_LIFTED_FN(019B7EA8)(ctx);
        drain_trampoline(ctx);
        return;
    }

    if (g_acvd_world_cfg.trace) {
        const std::string orig_host = read_guest_dinkum_string(cfg_ea + 0x00u);
        const uint16_t orig_port    = vm_read16(cfg_ea + 0x20u);
        const uint32_t v_first      = vm_read32(cfg_ea + 0x28u);
        const uint32_t v_last       = vm_read32(cfg_ea + 0x2Cu);
        const uint32_t orig_pem_len = (v_last >= v_first) ? (v_last - v_first) : 0u;
        std::fprintf(stderr,
                     "[acvd-world] stock cfg: host=\"%s\" port=%u pem=%uB\n",
                     orig_host.c_str(), static_cast<unsigned>(orig_port), orig_pem_len);
    }

    const uint64_t new_sp = (saved_sp - frame_sz) & ~0xFull;
    if (!guest_range(new_sp, frame_sz)) {
        ACVD_LIFTED_FN(019B7EA8)(ctx);
        drain_trampoline(ctx);
        return;
    }

    uint8_t saved_cfg[0x34u];
    std::memcpy(saved_cfg, vm_base + cfg_ea, sizeof(saved_cfg));

    struct CfgRestoreGuard {
        ppu_context*   ctx;
        uint32_t       cfg_ea;
        uint64_t       saved_sp;
        const uint8_t* saved_cfg;
        size_t         saved_len;
        ~CfgRestoreGuard() {
            std::memcpy(vm_base + cfg_ea, saved_cfg, saved_len);
            ctx->gpr[1] = saved_sp;
        }
    } guard{ctx, cfg_ea, saved_sp, saved_cfg, sizeof(saved_cfg)};

    const uint32_t host_ea = static_cast<uint32_t>(new_sp + 0x70u);
    const uint32_t pem_ea  = static_cast<uint32_t>(new_sp + 0x170u);

    vm_write64(new_sp, saved_sp);
    std::memcpy(vm_base + host_ea, g_acvd_world_cfg.gate_host.data(), host_len);
    vm_base[host_ea + host_len] = 0u;
    std::memcpy(vm_base + pem_ea, g_acvd_world_cfg.pubkey_pem.data(), pem_len);
    vm_base[pem_ea + pem_len] = 0u;

    /* Replace host Dinkumware std::string (preserve allocator at cfg+0x00). */
    if (host_len <= 15u) {
        std::memset(vm_base + cfg_ea + 0x04u, 0, 16u);
        std::memcpy(vm_base + cfg_ea + 0x04u, g_acvd_world_cfg.gate_host.data(), host_len);
        vm_write32(cfg_ea + 0x14u, static_cast<uint32_t>(host_len));
        vm_write32(cfg_ea + 0x18u, 0xFu);
    } else {
        vm_write32(cfg_ea + 0x04u, host_ea);
        vm_write32(cfg_ea + 0x14u, static_cast<uint32_t>(host_len));
        vm_write32(cfg_ea + 0x18u, static_cast<uint32_t>(host_len | 0xFu));
    }
    vm_write8(cfg_ea + 0x1Cu, 0u);
    vm_write16(cfg_ea + 0x20u, g_acvd_world_cfg.gate_port);

    /* Replace PublicKey.pem Dinkumware std::vector<uint8_t> (preserve allocator at cfg+0x24). */
    vm_write32(cfg_ea + 0x28u, pem_ea);
    vm_write32(cfg_ea + 0x2Cu, pem_ea + static_cast<uint32_t>(pem_len));
    vm_write32(cfg_ea + 0x30u, pem_ea + static_cast<uint32_t>(pem_len));

    ctx->gpr[1] = new_sp;
    std::fprintf(stderr,
                 "[acvd-world] redirecting ACVD Verdict War Gate -> %s:%u (PublicKey.pem %zuB)\n",
                 g_acvd_world_cfg.gate_host.c_str(),
                 static_cast<unsigned>(g_acvd_world_cfg.gate_port),
                 pem_len);

    ACVD_LIFTED_FN(019B7EA8)(ctx);
    drain_trampoline(ctx);

    if (g_acvd_world_cfg.trace) {
        std::fprintf(stderr,
                     "[acvd-world] Frpg2ServerClient::Initialize -> %u\n",
                     static_cast<uint32_t>(ctx->gpr[3]));
    }
}

/* Virtual Frpg2Login::Tick (0x019C2B40, direct_callers=0). */
void hook_acvd_world_login_tick(ppu_context* ctx)
{
    const uint32_t self_ea = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t pre_state = 0xFFFFFFFFu;
    if (g_acvd_world_cfg.trace && guest_range(self_ea, 0xE0u)) {
        pre_state = vm_read32(self_ea + 0x3Cu);
    }
    ACVD_LIFTED_FN(019C2B40)(ctx);
    drain_trampoline(ctx);
    if (g_acvd_world_cfg.trace && guest_range(self_ea, 0xE0u)) {
        const uint32_t post_state = vm_read32(self_ea + 0x3Cu);
        const uint32_t prev = g_last_login_state.load(std::memory_order_relaxed);
        if (post_state != prev || pre_state != post_state) {
            g_last_login_state.store(post_state, std::memory_order_relaxed);
            const uint32_t ip   = vm_read32(self_ea + 0xD4u);
            const uint16_t port = vm_read16(self_ea + 0xD8u);
            std::fprintf(stderr,
                         "[acvd-world] Login::Tick state %u -> %u (peer=%u.%u.%u.%u:%u)\n",
                         pre_state, post_state,
                         (ip >> 24) & 0xFFu, (ip >> 16) & 0xFFu,
                         (ip >> 8) & 0xFFu, ip & 0xFFu,
                         static_cast<unsigned>(port));
        }
    }
}

/* Virtual Frpg2RpcReply::OnResponse (0x01846CF8, direct_callers=0).
 * Logs parsed RPC opcode, wire payload size, response header result/detail, and
 * parse status (9 = protobuf/converter failure) when ACV_WORLD_TRACE=1. */
void hook_acvd_world_rpc_on_response(ppu_context* ctx)
{
    const uint32_t self_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t len_ptr = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t pre_len = guest_range(len_ptr, 4u) ? vm_read32(len_ptr) : 0u;
    const uint32_t rpc_id  = guest_range(self_ea, 0x1Cu) ? vm_read32(self_ea + 0x14u) : 0u;

    ACVD_LIFTED_FN(01846CF8)(ctx);
    drain_trampoline(ctx);

    if (g_acvd_world_cfg.trace && guest_range(self_ea, 0x1Cu)) {
        const uint32_t res = vm_read32(self_ea + 0x0Cu);
        const uint32_t det = vm_read32(self_ea + 0x10u);
        std::fprintf(stderr,
                     "[acvd-world] OnResponse rpc=0x%04x wire=%uB -> result=%u detail=%u\n",
                     rpc_id, pre_len, res, det);
    }
}

/* Virtual battlefield selector getter (0x00E94318, direct_callers=0).
 * When a newly enrolled pilot enters Normal Sortie with an unassigned battlefield (-1),
 * substitute Area 1 (Far East) so MatchBriefing never dereferences an out-of-range index. */
void hook_acvd_default_battlefield(ppu_context* ctx)
{
    ACVD_LIFTED_FN(00E94318)(ctx);
    drain_trampoline(ctx);
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[3]);
    if (guest_range(out_ea, 4u) && vm_read32(out_ea) == 0xFFFFFFFFu) {
        vm_write32(out_ea, 1u);
    }
}

bool patch_blus31194_rodata_slots(const acv::WorldModeConfig& cfg)
{
    if (!vm_base) return false;
    bool ok = true;

    /* 1. Default Gate hostname UTF-16BE fallback at 0x01A8DE58 (<= 27 chars). */
    if (!cfg.gate_host.empty()) {
        if (cfg.gate_host.size() > kHostUTF16MaxChars) {
            std::fprintf(stderr,
                         "[acvd-world] ERROR: gate host '%s' (%zu chars) exceeds BLUS31194 .rodata slot (%zu chars)\n",
                         cfg.gate_host.c_str(), cfg.gate_host.size(), kHostUTF16MaxChars);
            ok = false;
        } else if (guest_range(kVaHostUTF16Slot, (kHostUTF16MaxChars + 1u) * 2u)) {
            uint8_t* dst = vm_base + kVaHostUTF16Slot;
            std::memset(dst, 0, (kHostUTF16MaxChars + 1u) * 2u);
            for (size_t i = 0; i < cfg.gate_host.size(); ++i) {
                dst[i * 2u]      = 0u;
                dst[i * 2u + 1u] = static_cast<uint8_t>(cfg.gate_host[i]);
            }
        }
    }

    /* 2. Regulation CDN manifest URL ASCII slot at 0x01A8E2B0 (<= 71 chars). */
    std::string reg_url = cfg.regulation_url;
    if (reg_url.empty() && !cfg.gate_host.empty()) {
        reg_url = "http://" + cfg.gate_host + "/regulation/contents_101.bin";
    }
    if (!reg_url.empty()) {
        if (reg_url.size() > kRegulationURLMaxLen) {
            std::fprintf(stderr,
                         "[acvd-world] ERROR: Regulation URL '%s' (%zu chars) exceeds BLUS31194 .rodata slot (%zu chars)\n",
                         reg_url.c_str(), reg_url.size(), kRegulationURLMaxLen);
            ok = false;
        } else if (guest_range(kVaRegulationURLSlot, kRegulationURLMaxLen + 1u)) {
            uint8_t* dst = vm_base + kVaRegulationURLSlot;
            std::memset(dst, 0, kRegulationURLMaxLen + 1u);
            std::memcpy(dst, reg_url.data(), reg_url.size());
            std::fprintf(stderr, "[acvd-world] patched Regulation CDN URL -> %s\n", reg_url.c_str());
        }
    }

    /* 3. Embedded Regulation RSA-2048 PKCS#1 public key PEM at 0x01B6B130 (<= 430B + NUL). */
    if (!cfg.pubkey_pem.empty()) {
        if (cfg.pubkey_pem.size() > kRegulationPemMaxLen) {
            std::fprintf(stderr,
                         "[acvd-world] ERROR: World RSA PEM (%zuB) exceeds BLUS31194 .rodata slot (%zuB; use PKCS#1 RSA PUBLIC KEY)\n",
                         cfg.pubkey_pem.size(), kRegulationPemMaxLen);
            ok = false;
        } else if (guest_range(kVaRegulationPemSlot, kRegulationPemMaxLen + 1u)) {
            uint8_t* dst = vm_base + kVaRegulationPemSlot;
            std::memset(dst, 0, kRegulationPemMaxLen + 1u);
            std::memcpy(dst, cfg.pubkey_pem.data(), cfg.pubkey_pem.size());
            std::fprintf(stderr, "[acvd-world] patched embedded Regulation RSA PEM (%zuB)\n",
                         cfg.pubkey_pem.size());
        }
    }
    return ok;
}

} // namespace

void world_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    if (!sku.hooks_ready) return;
    const auto& wt = sku.world;
    g_acvd_world_cfg = acv::load_world_config_from_env();

    /* Always install the unassigned-battlefield safety guard in ACVD. */
    if (wt.default_battlefield_ea) {
        ppu_register_function(wt.default_battlefield_ea, hook_acvd_default_battlefield);
    }

    if (!g_acvd_world_cfg.enabled) {
        return;
    }

    /* Enforce foreign-title/account/host marker guard + pre-session rolling backup (fail-closed). */
    if (!acv::world_guard_and_backup_savedata(g_acvd_world_cfg, /*active_acvd=*/true)) {
        return;
    }

    if (!patch_blus31194_rodata_slots(g_acvd_world_cfg)) {
        std::fprintf(stderr,
                     "[acvd-world] ERROR: .rodata slot patching failed; disabling World Mode (fail-closed)\n");
        g_acvd_world_cfg.enabled = false;
        return;
    }
    if (wt.server_client_init_ea) {
        ppu_register_function(wt.server_client_init_ea, hook_acvd_world_client_init);
    }
    if (wt.login_tick_ea) {
        ppu_register_function(wt.login_tick_ea, hook_acvd_world_login_tick);
    }
    if (g_acvd_world_cfg.trace && wt.rpc_on_response_ea) {
        ppu_register_function(wt.rpc_on_response_ea, hook_acvd_world_rpc_on_response);
    }
    std::fprintf(stderr,
                 "[acvd-world] Verdict War World Mode armed (%s:%u)\n",
                 g_acvd_world_cfg.gate_host.c_str(),
                 static_cast<unsigned>(g_acvd_world_cfg.gate_port));
}

} // namespace acvd
#else
namespace acvd {
void world_install_hooks() {}
} // namespace acvd
#endif
