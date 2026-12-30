/* acv_game_host.cpp: host-side forwarders for lifted PPU functions in OveredV split builds. */
#ifdef PS3_GAME_SPLIT
#include "ps3emu/ppu_lift.h"
#include "acv_game_calls.h"
#include "acv_particle_sort_fix.h"
#include "overed_title.h"
#include "titles/acvd/acvd_game_host.h"

#include <cstdint>
#include <cstdio>

namespace acv_game_calls {
#define ACV_GAME_CALL_DEF_(HEX)                                                  \
    static void (*p_##HEX)(ppu_context*) = nullptr;                              \
    void f_##HEX(ppu_context* ctx) { p_##HEX(ctx); }
ACV_ALL_GAME_CALLS(ACV_GAME_CALL_DEF_)
#undef ACV_GAME_CALL_DEF_
} // namespace acv_game_calls

namespace {
struct LiftEntry {
    uint64_t addr;
    void (*func)(ppu_context*);
    const char* name;
};

void (*find_lifted(const LiftEntry* t, uint64_t n, uint64_t addr))(ppu_context*)
{
    /* Function table is sorted by guest address; use binary search with linear fallback. */
    uint64_t lo = 0, hi = n;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (t[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < n && t[lo].addr == addr) return t[lo].func;
    for (uint64_t i = 0; i < n; i++) {
        if (t[i].addr == addr) return t[i].func;
    }
    return nullptr;
}

int resolve_acv_lifted(const void* func_table, uint64_t count)
{
    const overed::SkuDescriptor& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready) {
        std::fprintf(stderr,
            "[overedv-host] %s (%s [%s] v%s) PPU/SPU hook table is not lifted yet (Milestone 8 %s).\n",
            sku.display_name, sku.serial, sku.region_label,
            sku.required_update_version, sku.roadmap_issue);
        return 1;
    }
    const auto* t = static_cast<const LiftEntry*>(func_table);
    int missing = 0;
#define ACV_GAME_CALL_RESOLVE_(HEX)                                              \
    if (!(acv_game_calls::p_##HEX = find_lifted(t, count, 0x##HEX##ull))) {      \
        if (missing < 8) {                                                       \
            std::fprintf(stderr, "[overedv-host] func_%s missing from game module\n", #HEX); \
        }                                                                        \
        missing++;                                                               \
    }
    ACV_ALL_GAME_CALLS(ACV_GAME_CALL_RESOLVE_)
#undef ACV_GAME_CALL_RESOLVE_
    if (missing > 0) {
        std::fprintf(stderr,
            "[overedv-host] game module is missing %d required %s v%s function(s).\n"
            "[overedv-host] Ensure you used %s %s (%s) with Update %s and re-run OveredV with --setup.\n",
            missing, sku.serial, sku.required_update_version,
            sku.region_label, sku.display_name, sku.serial, sku.required_update_version);
    } else {
        acv::particle_sort_fix::install_acv(func_table, count);
    }
    return missing;
}
} // namespace

extern "C" int ps3_game_title_loaded(const void* func_table, uint64_t count)
{
    if (!func_table && count > 0) {
        std::fprintf(stderr, "[overedv-host] invalid null function table from game module; re-run Setup (--setup).\n");
        return 1;
    }
    const overed::SkuDescriptor& sku = overed::active_sku_from_env();
    if (!sku.hooks_ready) {
        std::fprintf(stderr,
            "[overedv-host] %s (%s [%s] v%s) is recognized in SkuDescriptor, but its PPU/SPU hooks are not lifted yet (Milestone 8 %s).\n",
            sku.display_name, sku.serial, sku.region_label,
            sku.required_update_version, sku.roadmap_issue);
        return 1;
    }
    if (!overed::find_title_hooks(overed::TitleId::Acv)) {
        overed::register_title_hooks({overed::TitleId::Acv, resolve_acv_lifted, nullptr});
    }
    acvd::register_title_hooks();
    const overed::TitleId tid = overed::title_id_for_sku(sku);
    const overed::TitleHooks* hooks = overed::find_title_hooks(tid);
    if (!hooks || !hooks->resolve_lifted) {
        const auto& desc = overed::title_descriptor(tid);
        std::fprintf(stderr,
            "[overedv-host] %s (%s v%s, %s) runtime hooks are not enabled in this build yet.\n",
            desc.display_name, sku.serial, sku.required_update_version, desc.maturity_badge);
        return 1;
    }
    return hooks->resolve_lifted(func_table, count);
}
#endif /* PS3_GAME_SPLIT */
