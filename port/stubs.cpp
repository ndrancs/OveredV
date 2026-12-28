/*
 * ps3recomp game project -- game-specific hooks and overrides.
 *
 * main.cpp is the runner and is game-agnostic. This file is where a port puts
 * everything that is not: the PRX loading hook it must answer, overrides for
 * firmware functions the HLE library gets wrong for this title, and patches
 * over recompiled code.
 *
 * It starts out as the empty version of all of that, which is what a game with
 * no lifted PRX and no overrides needs.
 */

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "ps3emu/ppu_lift.h"
#include "vm.h"
#include "acv_camera.h"
#include "acv_decal_fix.h"
#include "acv_devtools.h"
#include "acv_entity_safety.h"
#include "acv_fps.h"
#include "acv_glyphs.h"
#include "acv_jpgenc.h"
#include "acv_menu.h"
#include "acv_mo_sync.h"
#include "acv_ui_mouse.h"
#include "acv_visual_clarity.h"
#include "acv_welcome.h"
#include "acv_world.h"
#include "dl_static_heap.h"
#include "overed_title.h"
#include "titles/acvd/acvd_devtools.h"
#include "titles/acvd/acvd_game_host.h"
#include "titles/acvd/acvd_world.h"

extern "C" {
extern uint8_t* vm_base;
#ifndef PS3_GAME_SPLIT
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
int32_t vm_commit(uint32_t addr, uint32_t size);
int64_t sys_memory_allocate(ppu_context* ctx);
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void (*ppu_lookup_function(uint64_t addr))(ppu_context*);
extern void (*g_ppu_thread_exit_cleanup_hook)(ppu_context* ctx);
}

namespace {

/* ---------------------------------------------------------------------------
 * Dedicated 16 MB guest slab pool [0x4F000000, 0x50000000) for per-thread
 * Dantelion2 DLTemporaryHeap slabs (GitHub Issue #27 Crash 2).
 *
 * ACV (func_001E5F08) and ACVD (func_001DF848) create a fixed 4 MB (0x400000)
 * DLSystemHeap shared between FMOD (FMOD_NONBLOCKING stream threads), CRT
 * allocations, and every thread's DLTemporaryHeap ([r13 - 28140] in ACV,
 * [r13 - 28256] in ACVD). Under heavy mid-mission audio streaming + worker
 * churn, DLSystemHeap fragments/fills and DLTemporaryHeap.cpp(243) panics.
 *
 * DLTemporaryHeap constructs a self-contained in-place DLBiHeap inside the
 * raw slab returned by DLSystemHeap::Allocate and only ever hands that slab
 * back to DLSystemHeap::Free. Routing those slab allocations to a coalescing
 * 16 MB pool inside < 0x50000000 (and reclaiming any leaked per-thread slab
 * on PPU/callback thread exit before TLS slot recycling) keeps the full 4 MB
 * DLSystemHeap free for FMOD/CRT and eliminates TLS-recycle slab leaks.
 * -----------------------------------------------------------------------*/
constexpr uint32_t kDlTempPoolBase  = 0x4F000000u;
constexpr uint32_t kDlTempPoolSize  = 0x01000000u; // 16 MB
constexpr uint32_t kDlTempPoolEnd   = kDlTempPoolBase + kDlTempPoolSize;
constexpr uint32_t kDlTempChunkStep = 0x00100000u; // 1 MB lazy commit granularity
constexpr uint32_t kDlTempAlign     = 128u;

struct DlTempSpan {
    uint32_t addr = 0u;
    uint32_t size = 0u;
    bool     used = false;
};

std::mutex              s_dl_temp_mtx;
std::vector<DlTempSpan> s_dl_temp_spans;
uint32_t                s_dl_temp_committed_end = kDlTempPoolBase;

void (*s_orig_dl_sys_alloc)(ppu_context*) = nullptr;
void (*s_orig_dl_sys_free)(ppu_context*)  = nullptr;
uint32_t s_dl_temp_alloc_lr_lo = 0u;
uint32_t s_dl_temp_alloc_lr_hi = 0u;
uint32_t s_dl_temp_tls_neg_off = 0u;

inline bool dl_temp_slab_owns(uint32_t ea)
{
    return ea >= kDlTempPoolBase && ea < kDlTempPoolEnd;
}

uint32_t dl_temp_slab_alloc(uint32_t req_size)
{
    if (!vm_base || req_size == 0u || req_size > kDlTempPoolSize) return 0u;
    const uint32_t aligned = (req_size + (kDlTempAlign - 1u)) & ~(kDlTempAlign - 1u);
    if (aligned == 0u || aligned > kDlTempPoolSize) return 0u;

    std::lock_guard<std::mutex> lk(s_dl_temp_mtx);
    if (s_dl_temp_spans.empty()) {
        s_dl_temp_spans.push_back(DlTempSpan{kDlTempPoolBase, kDlTempPoolSize, false});
    }

    size_t pick = s_dl_temp_spans.size();
    for (size_t i = 0; i < s_dl_temp_spans.size(); ++i) {
        if (!s_dl_temp_spans[i].used && s_dl_temp_spans[i].size >= aligned) {
            pick = i;
            break;
        }
    }
    if (pick >= s_dl_temp_spans.size()) return 0u;

    const uint32_t addr = s_dl_temp_spans[pick].addr;
    const uint32_t need_end = addr + aligned;
    if (need_end > s_dl_temp_committed_end) {
        uint32_t target_end = s_dl_temp_committed_end;
        while (target_end < need_end) {
            target_end = std::min(kDlTempPoolEnd, target_end + kDlTempChunkStep);
        }
        const uint32_t delta = target_end - s_dl_temp_committed_end;
        if (delta > 0u && vm_commit(s_dl_temp_committed_end, delta) != CELL_OK) {
            return 0u;
        }
        s_dl_temp_committed_end = target_end;
    }

    const uint32_t rem = s_dl_temp_spans[pick].size - aligned;
    s_dl_temp_spans[pick].size = aligned;
    s_dl_temp_spans[pick].used = true;
    if (rem > 0u) {
        s_dl_temp_spans.insert(
            s_dl_temp_spans.begin() + static_cast<std::ptrdiff_t>(pick + 1u),
            DlTempSpan{addr + aligned, rem, false});
    }

    std::memset(vm_base + addr, 0, std::min<uint32_t>(aligned, 64u));
    return addr;
}

bool dl_temp_slab_free(uint32_t addr)
{
    if (!dl_temp_slab_owns(addr)) return false;
    std::lock_guard<std::mutex> lk(s_dl_temp_mtx);
    for (size_t i = 0; i < s_dl_temp_spans.size(); ++i) {
        if (s_dl_temp_spans[i].addr != addr) continue;
        if (!s_dl_temp_spans[i].used) return true;
        if (vm_base && addr + 16u <= s_dl_temp_committed_end) {
            std::memset(vm_base + addr, 0, 16u);
        }
        s_dl_temp_spans[i].used = false;
        if (i + 1u < s_dl_temp_spans.size() && !s_dl_temp_spans[i + 1u].used) {
            s_dl_temp_spans[i].size += s_dl_temp_spans[i + 1u].size;
            s_dl_temp_spans.erase(s_dl_temp_spans.begin() + static_cast<std::ptrdiff_t>(i + 1u));
        }
        if (i > 0u && !s_dl_temp_spans[i - 1u].used) {
            s_dl_temp_spans[i - 1u].size += s_dl_temp_spans[i].size;
            s_dl_temp_spans.erase(s_dl_temp_spans.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return true;
    }
    return false;
}

inline void drain_trampoline_stubs(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}

void hook_dl_sys_heap_alloc(ppu_context* ctx)
{
    const uint32_t lr = static_cast<uint32_t>(ctx->lr);
    if (lr >= s_dl_temp_alloc_lr_lo && lr < s_dl_temp_alloc_lr_hi) {
        const uint32_t req = static_cast<uint32_t>(ctx->gpr[4]);
        if (const uint32_t slab = dl_temp_slab_alloc(req)) {
            ctx->gpr[3] = slab;
            return;
        }
    }
    if (s_orig_dl_sys_alloc) {
        s_orig_dl_sys_alloc(ctx);
        drain_trampoline_stubs(ctx);
    }
}

void hook_dl_sys_heap_free(ppu_context* ctx)
{
    const uint32_t ptr = static_cast<uint32_t>(ctx->gpr[4]);
    if (dl_temp_slab_owns(ptr)) {
        dl_temp_slab_free(ptr);
        return;
    }
    if (s_orig_dl_sys_free) {
        s_orig_dl_sys_free(ctx);
        drain_trampoline_stubs(ctx);
    }
}

void dl_temp_thread_exit_cleanup(ppu_context* ctx)
{
    if (!ctx || !vm_base || s_dl_temp_tls_neg_off == 0u) return;
    const uint32_t r13 = static_cast<uint32_t>(ctx->gpr[13]);
    /* PPU TLS blocks occupy [0x10000000, 0x11000000) with TP at block + 0x7000. */
    if (r13 < 0x10007000u || r13 >= 0x11007000u || r13 < s_dl_temp_tls_neg_off + 0x10000u) {
        return;
    }
    const uint32_t slot_ea = r13 - s_dl_temp_tls_neg_off;
    const uint32_t ptr = vm_read32(slot_ea);
    if (ptr != 0u && dl_temp_slab_owns(ptr)) {
        dl_temp_slab_free(ptr);
        vm_write32(slot_ea, 0u);
    }
}

void install_dl_temp_heap_hooks(overed::TitleId tid)
{
    uint32_t alloc_fn_ea = 0u;
    uint32_t free_fn_ea  = 0u;
    if (tid == overed::TitleId::Acv) {
        /* BLUS30516 v01.03: DLSystemHeap::Allocate=0x001E83F0, Free=0x001E8210,
         * DLTemporaryHeap::GetOrCreate=[0x01260D8C, 0x01260EE8), TLS=[r13 - 28140]. */
        alloc_fn_ea           = 0x001E83F0u;
        free_fn_ea            = 0x001E8210u;
        s_dl_temp_alloc_lr_lo = 0x01260D8Cu;
        s_dl_temp_alloc_lr_hi = 0x01260EE8u;
        s_dl_temp_tls_neg_off = 28140u;
    } else if (tid == overed::TitleId::Acvd) {
        /* BLUS31194 v01.02: DLSystemHeap::Allocate=0x001E2350, Free=0x001E1E14,
         * DLTemporaryHeap::GetOrCreate=[0x012B8554, 0x012B86A8), TLS=[r13 - 28256]. */
        alloc_fn_ea           = 0x001E2350u;
        free_fn_ea            = 0x001E1E14u;
        s_dl_temp_alloc_lr_lo = 0x012B8554u;
        s_dl_temp_alloc_lr_hi = 0x012B86A8u;
        s_dl_temp_tls_neg_off = 28256u;
    } else {
        return;
    }

    auto* orig_alloc = ppu_lookup_function(alloc_fn_ea);
    auto* orig_free  = ppu_lookup_function(free_fn_ea);
    if (!orig_alloc || !orig_free) return;

    s_orig_dl_sys_alloc = orig_alloc;
    s_orig_dl_sys_free  = orig_free;
    ppu_register_function(alloc_fn_ea, hook_dl_sys_heap_alloc);
    ppu_register_function(free_fn_ea,  hook_dl_sys_heap_free);
    g_ppu_thread_exit_cleanup_hook = dl_temp_thread_exit_cleanup;
}

/* ---------------------------------------------------------------------------
 * Zero-relift enlargement of AppMemoryManager's 4 MB g_DLStaticHeap to 32 MB
 * across ACV (BLUS30516 v01.03) and ACVD (BLUS31194 v01.02) (Issue #27).
 * -----------------------------------------------------------------------*/
acv::DlStaticHeapLayout s_dl_static_cfg{};
bool                    s_dl_static_resized = false;
void (*s_orig_dl_heap_mgr_reg)(ppu_context*)  = nullptr;
void (*s_fn_dl_unreg_adapter)(ppu_context*)   = nullptr;
void (*s_fn_dl_heap_ctor)(ppu_context*)       = nullptr;
void (*s_fn_dl_heap_init)(ppu_context*)       = nullptr;
void (*s_fn_dl_reg_range)(ppu_context*)       = nullptr;

void hook_dl_heap_mgr_register_name(ppu_context* ctx)
{
    if (ctx && vm_base &&
        !s_dl_static_resized &&
        s_dl_static_cfg.reg_hook_fn_ea != 0u &&
        acv::should_resize_dl_static_heap(
            s_dl_static_cfg,
            s_dl_static_resized,
            static_cast<uint32_t>(ctx->gpr[4]),
            static_cast<uint32_t>(ctx->gpr[5]),
            vm_read32(s_dl_static_cfg.ptr_global_ea))) {
        s_dl_static_resized = true;
        const uint32_t want_bytes =
            acv::parse_dl_static_heap_bytes(std::getenv("OVEREDV_STATIC_HEAP_MB"));
        if (want_bytes > s_dl_static_cfg.old_size_bytes &&
            s_fn_dl_unreg_adapter && s_fn_dl_heap_ctor &&
            s_fn_dl_heap_init && s_fn_dl_reg_range) {
            uint64_t saved_gpr[32];
            uint8_t  saved_crf[8];
            std::memcpy(saved_gpr, ctx->gpr, sizeof(saved_gpr));
            std::memcpy(saved_crf, ctx->crf, sizeof(saved_crf));
            const uint64_t saved_lr  = ctx->lr;
            const uint64_t saved_ctr = ctx->ctr;
            const uint32_t saved_xer = ctx->xer;

            const uint32_t saved_sp   = static_cast<uint32_t>(saved_gpr[1]);
            const uint32_t scratch_sp = (saved_sp - 0x80u) & ~0xFu;
            const uint32_t scratch_ea = scratch_sp + 0x50u;
            vm_write64(scratch_sp, saved_sp);

            const uint32_t old_buf =
                vm_read32(s_dl_static_cfg.adapter_ea + s_dl_static_cfg.adapter_buf_off);

            /* Commit dedicated guest slab [0x4CC00000, 0x4CC00000 + want_bytes)
             * directly via vm_commit instead of sys_memory_allocate so
             * g_sys_mem_bump_ptr (and deterministic SPURS_ROUND_NOTIFY_SKIP
             * EventFlag addresses 0x40459180 / 0x48859180) never shifts (#34). */
            uint32_t new_buf = 0u;
            if (acv::kDlStaticHeapPoolBase + want_bytes <= acv::kDlStaticHeapPoolLimit &&
                vm_commit(acv::kDlStaticHeapPoolBase, want_bytes) == CELL_OK) {
                new_buf = acv::kDlStaticHeapPoolBase;
                std::memset(vm_base + new_buf, 0, want_bytes);
            }

            if (new_buf != 0u) {
                /* 1. Remove retail 4 MB interval from DLAllocatorRegistry. */
                ctx->gpr[1] = scratch_sp;
                ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                ctx->gpr[3] = s_dl_static_cfg.adapter_ea;
                ctx->lr     = 0u;
                s_fn_dl_unreg_adapter(ctx);
                drain_trampoline_stubs(ctx);

                /* 2. Reset DLSegregatedHeap header (preserves mutex & adapter). */
                ctx->gpr[1] = scratch_sp;
                ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                ctx->gpr[3] = s_dl_static_cfg.heap_ea;
                ctx->lr     = 0u;
                s_fn_dl_heap_ctor(ctx);
                drain_trampoline_stubs(ctx);

                /* 3. Re-initialize DLSegregatedHeap over the 32 MB sys_memory block. */
                ctx->gpr[1] = scratch_sp;
                ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                ctx->gpr[3] = s_dl_static_cfg.heap_ea;
                ctx->gpr[4] = new_buf;
                ctx->gpr[5] = want_bytes;
                ctx->gpr[6] = 0u;
                ctx->lr     = 0u;
                s_fn_dl_heap_init(ctx);
                drain_trampoline_stubs(ctx);

                uint32_t active_buf  = new_buf;
                uint32_t active_size = want_bytes;
                if ((ctx->gpr[3] & 0xFFu) == 0u && old_buf != 0u) {
                    /* Defensive rollback to retail 4 MB buffer if Init ever rejected new_buf. */
                    ctx->gpr[1] = scratch_sp;
                    ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                    ctx->gpr[3] = s_dl_static_cfg.heap_ea;
                    ctx->lr     = 0u;
                    s_fn_dl_heap_ctor(ctx);
                    drain_trampoline_stubs(ctx);

                    ctx->gpr[1] = scratch_sp;
                    ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                    ctx->gpr[3] = s_dl_static_cfg.heap_ea;
                    ctx->gpr[4] = old_buf;
                    ctx->gpr[5] = s_dl_static_cfg.old_size_bytes;
                    ctx->gpr[6] = 0u;
                    ctx->lr     = 0u;
                    s_fn_dl_heap_init(ctx);
                    drain_trampoline_stubs(ctx);
                    active_buf  = old_buf;
                    active_size = s_dl_static_cfg.old_size_bytes;
                }

                vm_write32(s_dl_static_cfg.adapter_ea + s_dl_static_cfg.adapter_buf_off,
                           active_buf);

                /* 4. Register [active_buf, active_buf + active_size) in DLAllocatorRegistry. */
                std::memset(vm_base + scratch_ea, 0, 16u);
                ctx->gpr[1] = scratch_sp;
                ctx->gpr[2] = s_dl_static_cfg.helper_toc;
                ctx->gpr[3] = s_dl_static_cfg.adapter_ea;
                ctx->gpr[4] = active_buf;
                ctx->gpr[5] = active_size;
                ctx->gpr[6] = 0u;
                ctx->gpr[7] = scratch_ea;
                ctx->lr     = 0u;
                s_fn_dl_reg_range(ctx);
                drain_trampoline_stubs(ctx);

                if (active_buf == new_buf) {
                    acv::entity_safety_set_static_heap_range(active_buf, active_buf + active_size);
                    std::fprintf(stderr,
                        "[DLStaticHeap] enlarged AppMemoryManager static heap from 4 MB to %u MB @ 0x%08X\n",
                        active_size / (1024u * 1024u), active_buf);
                }
            }

            std::memcpy(ctx->gpr, saved_gpr, sizeof(saved_gpr));
            std::memcpy(ctx->crf, saved_crf, sizeof(saved_crf));
            ctx->lr  = saved_lr;
            ctx->ctr = saved_ctr;
            ctx->xer = saved_xer;
        }
    }

    if (s_orig_dl_heap_mgr_reg) {
        s_orig_dl_heap_mgr_reg(ctx);
        drain_trampoline_stubs(ctx);
    }
}

void install_dl_static_heap_hooks(overed::TitleId tid)
{
    acv::entity_safety_set_static_heap_range(0u, 0u);
    acv::DlStaticHeapLayout cfg{};
    if (tid == overed::TitleId::Acv) {
        cfg = acv::dl_static_heap_layout_acv();
    } else if (tid == overed::TitleId::Acvd) {
        cfg = acv::dl_static_heap_layout_acvd();
    } else {
        return;
    }

    auto* orig_reg  = ppu_lookup_function(cfg.reg_hook_fn_ea);
    auto* fn_unreg  = ppu_lookup_function(cfg.unreg_adapter_fn_ea);
    auto* fn_ctor   = ppu_lookup_function(cfg.heap_ctor_fn_ea);
    auto* fn_init   = ppu_lookup_function(cfg.heap_init_fn_ea);
    auto* fn_regrng = ppu_lookup_function(cfg.reg_range_fn_ea);
    if (!orig_reg || !fn_unreg || !fn_ctor || !fn_init || !fn_regrng) return;

    s_dl_static_cfg        = cfg;
    s_dl_static_resized    = false;
    s_orig_dl_heap_mgr_reg = orig_reg;
    s_fn_dl_unreg_adapter  = fn_unreg;
    s_fn_dl_heap_ctor      = fn_ctor;
    s_fn_dl_heap_init      = fn_init;
    s_fn_dl_reg_range      = fn_regrng;
    ppu_register_function(cfg.reg_hook_fn_ea, hook_dl_heap_mgr_register_name);
}

} // namespace

/* ---------------------------------------------------------------------------
 * PRX loading
 *
 * main.cpp calls this once, after the lifted function table is registered and
 * vm_base is live, before the game runs. A title that lifts a real system PRX
 * -- libsre, which is cellSpurs and cellSync -- loads its image into guest RAM
 * here and registers its exports. Most ports never need to: the HLE library
 * answers those modules instead.
 * -----------------------------------------------------------------------*/
/* ps3_load_prx_modules: provided by work/gen/prx_glue.c (firmware LLE); boot_main has a weak no-op. */

/* ---------------------------------------------------------------------------
 * Shadow stack storage (the lift was made with --shadow-stack).
 * ppu_recomp.h defines DS_SHADOW_STACK and each lifted function pushes its guest
 * address here for the length of the call, so a crash can print a guest
 * backtrace. ps3emu/ppu_lift.h declares the two and says the title defines them.
 * -----------------------------------------------------------------------*/
extern "C" {
#ifdef _MSC_VER
__declspec(thread) unsigned g_ds_sp = 0;
__declspec(thread) unsigned g_ds_stk[8192];
#else
__thread unsigned g_ds_sp = 0;
__thread unsigned g_ds_stk[8192];
#endif

int ps3_title_launch(int* /*argc*/, char*** /*argv*/)
{
    /* Pre-load acv_launcher.ini graphics/display/audio env BEFORE vblank_ticker opens
     * D3D12/vkd3d in Deferred Hub Mode (RSX_GPU_ADAPTER, RSX_SCALE, RSX_SHADOW_SCALE, etc.). */
    acv_launcher_options_init();
    return -1; /* PS3_LAUNCH_BOOT */
}

int ps3_title_hub_setup_boot(char* elf_out, size_t elf_cap)
{
    return acv_launcher_hub_setup_boot(elf_out, elf_cap);
}

void ps3_title_options_init(void)
{
    acv_launcher_options_init();
    acvd::register_title_hooks();
    const overed::TitleId tid = overed::active_title_from_env();
    install_dl_temp_heap_hooks(tid);
    install_dl_static_heap_hooks(tid);
    if (tid == overed::TitleId::Acv) {
        acv::camera_install_hooks();
        acv::decal_fix_install_hooks();
        acv::devtools_install_hooks();
        acv::entity_safety_install_hooks();
        acv::fps_install_hooks();
        acv::mo_sync_install_hooks();
        acv::ui_mouse_install_hooks();
        acv::welcome_install_hooks();
        acv::visual_clarity_install_hooks();
        acv::glyphs_install_hooks();
    } else if (const auto* h = overed::find_title_hooks(tid); h && h->install_hooks) {
        h->install_hooks();
    }
}

void ps3_title_prework(void)
{
    acv_launcher_prework();
    acv::jpgenc_install_hle();
    const overed::TitleId tid = overed::active_title_from_env();
    if (tid == overed::TitleId::Acv) {
        acv::world_install_hooks();
        acv::devtools_prework();
    } else if (tid == overed::TitleId::Acvd) {
        acvd::world_install_hooks();
        acvd::devtools_prework();
    }
}
}
