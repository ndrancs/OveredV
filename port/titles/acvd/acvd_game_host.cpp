/* acvd_game_host.cpp: host-side forwarders & hook registration for
 * Armored Core: Verdict Day (BLUS31194 v01.02) in OveredV split builds. */
#ifdef PS3_GAME_SPLIT
#include "acvd_game_host.h"
#include "acvd_camera.h"
#include "acvd_devtools.h"
#include "acvd_fps.h"
#include "acvd_game_calls.h"
#include "acvd_ui_mouse.h"
#include "acvd_welcome.h"
#include "acv_entity_safety.h"
#include "acv_glyphs.h"
#include "acv_mo_sync.h"
#include "acv_particle_sort_fix.h"
#include "acv_visual_clarity.h"
#include "overed_title.h"
#include "ps3emu/ppu_lift.h"

#include <cstdint>
#include <cstdio>

namespace acvd_game_calls {
#define ACVD_GAME_CALL_DEF_(HEX)                                                 \
    static void (*p_##HEX)(ppu_context*) = nullptr;                              \
    void f_##HEX(ppu_context* ctx) { p_##HEX(ctx); }
ACVD_ALL_GAME_CALLS(ACVD_GAME_CALL_DEF_)
#undef ACVD_GAME_CALL_DEF_
} // namespace acvd_game_calls

namespace {
struct LiftEntry {
    uint64_t addr;
    void (*func)(ppu_context*);
    const char* name;
};

void (*find_lifted(const LiftEntry* t, uint64_t n, uint64_t addr))(ppu_context*)
{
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

int resolve_acvd_lifted(const void* func_table, uint64_t count)
{
    const overed::SkuDescriptor& sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    if (!sku.hooks_ready) {
        std::fprintf(stderr,
            "[overedv-acvd] %s (%s [%s] v%s) PPU/SPU hook table is not lifted yet (Milestone 8 %s).\n",
            sku.display_name, sku.serial, sku.region_label,
            sku.required_update_version, sku.roadmap_issue);
        return 1;
    }
    const auto* t = static_cast<const LiftEntry*>(func_table);
    int missing = 0;
#define ACVD_GAME_CALL_RESOLVE_(HEX)                                             \
    if (!(acvd_game_calls::p_##HEX = find_lifted(t, count, 0x##HEX##ull))) {     \
        if (missing < 8) {                                                       \
            std::fprintf(stderr, "[overedv-acvd] func_%s missing from game module\n", #HEX); \
        }                                                                        \
        missing++;                                                               \
    }
    ACVD_ALL_GAME_CALLS(ACVD_GAME_CALL_RESOLVE_)
#undef ACVD_GAME_CALL_RESOLVE_
    if (missing > 0) {
        std::fprintf(stderr,
            "[overedv-acvd] game module is missing %d required %s v%s function(s).\n"
            "[overedv-acvd] Ensure you used %s %s (%s) with Update %s and re-run ACVD Setup.\n",
            missing, sku.serial, sku.required_update_version,
            sku.region_label, sku.display_name, sku.serial, sku.required_update_version);
    } else {
        acv::particle_sort_fix::install_acvd(func_table, count);
    }
    return missing;
}

void install_acvd_hooks()
{
    const overed::SkuDescriptor& sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    if (!sku.hooks_ready) return;
    acvd::welcome_install_hooks();
    acvd::devtools_install_hooks();
    acv::entity_safety_acvd_install_hooks();
    acvd::fps_install_hooks();
    acvd::camera_install_hooks();
    acv::visual_clarity_install_hooks();
    acv::glyphs_install_hooks();
    acv::mo_sync_install_hooks();
    acvd::ui_mouse_install_hooks();
    std::fprintf(stderr,
        "[overedv-acvd] installed %s v%s Alpha hooks "
        "(FPS+UNAC/Camera/DevTools/Clarity/Glyphs/MO/UI-Mouse)\n",
        sku.serial, sku.required_update_version);
}
} // namespace

namespace acvd {
void register_title_hooks()
{
    if (!overed::find_title_hooks(overed::TitleId::Acvd)) {
        overed::register_title_hooks({
            overed::TitleId::Acvd,
            resolve_acvd_lifted,
            install_acvd_hooks,
        });
    }
}
} // namespace acvd
#endif /* PS3_GAME_SPLIT */
