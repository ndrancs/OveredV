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

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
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
#include "overed_title.h"
#include "titles/acvd/acvd_devtools.h"
#include "titles/acvd/acvd_game_host.h"
#include "titles/acvd/acvd_world.h"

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
