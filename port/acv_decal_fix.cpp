#include "acv_decal_fix.h"

#ifndef ACV_DECAL_FIX_UNIT_TEST
#include <cstring>
#include "overed_title.h"
#include "ps3emu/ppu_lift.h"
#include "acv_game_calls.h"

extern "C" {
extern uint8_t* vm_base;
#ifndef PS3_GAME_SPLIT
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
#endif

namespace acv {

int32_t decal_part_for_widget_id(uint32_t widget_id)
{
    const uint32_t idx = widget_id - 11001u;
    switch (idx) {
        case 0u: return 1;
        case 1u: return 2;
        case 2u: return 3;
        case 3u: return 4;
        case 4u: return -1;
        default: return 0;
    }
}

#ifndef ACV_DECAL_FIX_UNIT_TEST

namespace {

static inline void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}

static inline uint32_t rd_be32(uint32_t ea)
{
    const uint8_t* p = vm_base + ea;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8)  |  uint32_t(p[3]);
}

static inline void wr_be32(uint32_t ea, uint32_t v)
{
    uint8_t* p = vm_base + ea;
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

static inline void wr_be64(uint32_t ea, uint64_t v)
{
    wr_be32(ea,      uint32_t(v >> 32));
    wr_be32(ea + 4u, uint32_t(v));
}

/* Exact re-implementation of BLUS30516 v01.03 func_0092CE50 (Decal Parts Select
 * scene update). In earlier overedv_game.so/.dll lifts, discover_jump_tables()
 * missed the inline jump table at 0x0092CF04 because the default branch's
 * tail-call epilogue at 0x0092CEC8 restored r30 before `b func_0092CBF4`. The
 * resulting bare `ps3_indirect_call(ctx); return;` skipped the epilogue,
 * leaking the 0x90-byte frame and freezing the main thread whenever a decal
 * part widget (11001..11005) was focused or applied. */
void hook_decal_part_select_update(ppu_context* ctx)
{
    const uint64_t saved_sp  = ctx->gpr[1];
    const uint64_t saved_lr  = ctx->lr;
    const uint64_t saved_r29 = ctx->gpr[29];
    const uint64_t saved_r30 = ctx->gpr[30];
    const uint64_t saved_r31 = ctx->gpr[31];
    const double   saved_f31 = ctx->fpr[31];

    const uint32_t self = static_cast<uint32_t>(ctx->gpr[3]);
    const double   dt   = ctx->fpr[1];

    /* Push ABI-exact 0x90-byte stack frame for nested guest calls. */
    const uint64_t frame_sp = saved_sp - 0x90ULL;
    wr_be64(static_cast<uint32_t>(frame_sp), saved_sp);
    wr_be64(static_cast<uint32_t>(frame_sp + 0xA0ULL), saved_lr);
    ctx->gpr[1] = frame_sp;

    ctx->gpr[3] = static_cast<uint64_t>(self);
    ctx->lr     = 0x0092CE80ULL;
    ACV_LIFTED_FN(006F1538)(ctx);
    drain_trampoline(ctx);

    ctx->gpr[3] = static_cast<uint64_t>(self + 0x3Cu);
    ctx->fpr[1] = dt;
    ctx->lr     = 0x0092CE94ULL;
    ACV_LIFTED_FN(0046B6A8)(ctx);
    drain_trampoline(ctx);

    uint32_t prev_id = self ? rd_be32(self + 0x140u) : 0u;
    uint32_t dlg     = self ? rd_be32(self + 0x38u)  : 0u;
    uint32_t focused = dlg  ? rd_be32(dlg + 0x74u)   : 0u;
    uint32_t cur_id  = focused ? rd_be32(focused + 0x4u) : prev_id;

    bool do_tail_call = false;
    uint32_t target_obj = 0u;
    int32_t  part_arg   = 0;

    if (static_cast<int32_t>(prev_id) != static_cast<int32_t>(cur_id)) {
        wr_be32(self + 0x140u, cur_id);
        part_arg = decal_part_for_widget_id(cur_id);
        if (part_arg >= 0) {
            target_obj   = rd_be32(self + 0x30u);
            do_tail_call = true;
        }
    }

    /* Restore callee-saved state and pop frame before return or tail call. */
    ctx->gpr[29] = saved_r29;
    ctx->gpr[30] = saved_r30;
    ctx->gpr[31] = saved_r31;
    ctx->fpr[31] = saved_f31;
    ctx->lr      = saved_lr;
    ctx->gpr[1]  = saved_sp;

    if (do_tail_call) {
        ctx->gpr[3] = static_cast<uint64_t>(target_obj);
        ctx->gpr[4] = static_cast<uint64_t>(static_cast<int64_t>(part_arg));
        ACV_LIFTED_FN(0092CBF4)(ctx);
        drain_trampoline(ctx);
    }
}

} // namespace

void decal_fix_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready || sku.decal_fix.decal_part_select_update_ea == 0u) return;
    ppu_register_function(sku.decal_fix.decal_part_select_update_ea, hook_decal_part_select_update);
}

#else /* ACV_DECAL_FIX_UNIT_TEST */

void decal_fix_install_hooks() {}

#endif /* ACV_DECAL_FIX_UNIT_TEST */

} // namespace acv
