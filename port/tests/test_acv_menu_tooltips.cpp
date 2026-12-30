#include "acv_menu_tooltips.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

static void check_tip(int act, int param, bool in_game, const char* expect_badge = nullptr)
{
    const auto tip = acv::menu_action_tooltip(act, param, in_game);
    assert(tip.valid());
    assert(std::strlen(tip.badge) >= 3 && std::strlen(tip.badge) <= 14);
    assert(std::strlen(tip.title) >= 3 && std::strlen(tip.title) <= 36);
    assert(std::strlen(tip.line1) >= 12 && std::strlen(tip.line1) <= 104);
    assert(std::strlen(tip.line2) <= 104);
    if (expect_badge) {
        assert(std::string(tip.badge) == expect_badge);
    }
}

int main()
{
    using namespace acv;

    /* Every In-Game Display & Audio setting has a LIVE stepper tooltip. */
    const int live_display_actions[] = {
        ACT_CYCLE_WINDOW_MODE, ACT_CYCLE_WINDOW_RES, ACT_CYCLE_DISPLAY,
        ACT_CYCLE_SCALE, ACT_CYCLE_ASPECT_MODE, ACT_CYCLE_FOV_OFFSET,
        ACT_TOGGLE_60FPS, ACT_CYCLE_PERF_MODE, ACT_TOGGLE_VSYNC, ACT_CYCLE_GFX_PRESET,
        ACT_CYCLE_AA, ACT_CYCLE_OUTFILTER, ACT_CYCLE_ANISO,
        ACT_CYCLE_SHADOW_SCALE, ACT_CYCLE_DETAIL_LEVEL, ACT_CYCLE_MIP_BIAS, ACT_CYCLE_SCAN_TINT,
        ACT_CYCLE_DISTORTION, ACT_CYCLE_PERF_OVERLAY, ACT_CYCLE_UI_SCALE,
        ACT_CYCLE_MASTER_VOLUME, ACT_CYCLE_AUDIO_DEVICE, ACT_CYCLE_AUDIO_LAG,
        ACT_TOGGLE_MUTE_UNFOCUSED, ACT_CYCLE_PREFERRED_CONTROLLER,
        ACT_TOGGLE_RUMBLE, ACT_CYCLE_STICK_DEADZONE,
    };
    for (int a : live_display_actions) {
        check_tip(a, 0, true, "LIVE");
        assert(menu_action_tooltip(a, 0, true).is_stepper);
    }

    /* Every Controls & Aim setting has a valid tooltip. */
    const int controls_and_aim[] = {
        ACT_CYCLE_CONTROL_SCHEME, ACT_NEW_CONTROL_SCHEME, ACT_CLONE_CONTROL_SCHEME,
        ACT_RENAME_CONTROL_SCHEME, ACT_DELETE_CONTROL_SCHEME,
        ACT_TOGGLE_KBM, ACT_TOGGLE_MOUSE_LOOK, ACT_TOGGLE_MOUSE_MENUS,
        ACT_CYCLE_GYRO_MODE, ACT_CYCLE_GYRO_SENS, ACT_TOGGLE_GYRO_INVERT_Y,
        ACT_CYCLE_BUTTON_GLYPHS, ACT_CYCLE_VIRTUAL_KEYBOARD, ACT_CYCLE_OVERLAY_PAD_SHORTCUT,
        ACT_REBIND_KEY, ACT_RESET_KEYBINDS, ACT_REBIND_GAMEPAD, ACT_RESET_GAMEPAD_BINDS,
        ACT_TOGGLE_MOUSE_AIM_MODE, ACT_CYCLE_RETICLE_STYLE, ACT_CYCLE_RETICLE_COLOR, ACT_CYCLE_RETICLE_OPACITY,
        ACT_CYCLE_MOUSE_SENS, ACT_CYCLE_ZOOM_SENS, ACT_CYCLE_MOUSE_Y_SCALE,
        ACT_CYCLE_CHASE_ELASTICITY, ACT_CYCLE_MOUSE_DEADZONE, ACT_CYCLE_MOUSE_GAMMA,
        ACT_TOGGLE_MOUSE_INVERT_Y, ACT_RESET_AIM_DEFAULTS,
    };
    for (int a : controls_and_aim) {
        check_tip(a, 0, true);
    }

    /* All 4 Overlay pages & 3 Controls sub-tabs have distinct tab tooltips. */
    for (int p = 0; p < kOverlayPageCount; ++p) {
        check_tip(ACT_OVERLAY_PAGE, p, true, "TAB");
    }
    for (int s = 0; s < 3; ++s) {
        check_tip(ACT_CONTROLS_SUBTAB, s, true, "TAB");
    }

    /* System settings distinguish Pre-Boot ("NEXT LAUNCH") vs In-Game ("RESTART"). */
    check_tip(ACT_CYCLE_GEOMETRY_THREADS, 0, false, "NEXT LAUNCH");
    check_tip(ACT_CYCLE_GEOMETRY_THREADS, 0, true,  "RESTART");
    assert(menu_action_tooltip(ACT_CYCLE_GEOMETRY_THREADS, 0, false).is_restart);
    assert(menu_action_tooltip(ACT_CYCLE_GEOMETRY_THREADS, 0, false).is_stepper);
    check_tip(ACT_TOGGLE_SPURS, 0, false, "NEXT LAUNCH");
    check_tip(ACT_TOGGLE_SPURS, 0, true,  "RESTART");
    check_tip(ACT_TOGGLE_PORTABLE, 0, false, "RESTART");

    /* Bottom bar, Social, Saves, and Launcher actions. */
    const int other_actions[] = {
        ACT_INGAME_RESUME, ACT_INGAME_RESTART_MENU, ACT_REPORT_BUG, ACT_QUIT,
        ACT_SOCIAL_SUBTAB, ACT_SOCIAL_ADD_FRIEND, ACT_SOCIAL_COPY_ROOM,
        ACT_SOCIAL_REFRESH, ACT_SOCIAL_JOIN_INVITE,
        ACT_SOCIAL_ACCEPT_FRIEND_REQ, ACT_SOCIAL_DECLINE_FRIEND_REQ,
        ACT_TOGGLE_WORLD_MODE, ACT_LAUNCH, ACT_OPEN_MOTD, ACT_DISMISS_MOTD,
        ACT_EXPORT_SAVE_ZIP, ACT_IMPORT_SAVE_ZIP, ACT_COPY_AC_CODE, ACT_PASTE_AC_CODE,
        ACT_COPY_EMBLEM_CODE, ACT_PASTE_EMBLEM_CODE,
        ACT_CYCLE_UNAC_SLOT, ACT_COPY_UNAC_CODE, ACT_COPY_UNAC_CHIPS_CODE, ACT_PASTE_UNAC_CODE,
        ACT_TOGGLE_INDEP_MAP,
        ACT_TOGGLE_SKIP_MENU, ACT_TOGGLE_SKIP_BOOT_NAGS, ACT_TOGGLE_DISCORD_RPC,
        ACT_TOGGLE_CHECK_UPDATES, ACT_OPEN_FOLDER, ACT_UPDATE_ACTION,
        ACT_HUB_SELECT_GAME, ACT_PREBOOT_SCREEN, ACT_PLAY_OVERED,
        ACT_PLAY_INDEP_SAVE, ACT_PLAY_ACVD_SINGLEPLAYER, ACT_CYCLE_INDEP_NET, ACT_RPCN_LOGOUT,
        ACT_RUN_SETUP_WIZARD, ACT_IMPORT_RPCS3_SAVE, ACT_INDEP_SCROLL,
        ACT_OPEN_RPCN_AUTH,
        ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN, ACT_MODAL_WORLD_FORCE_UPLOAD_RUN,
        ACT_SAVE_FORCE_UPLOAD_WORLD,
        ACT_PLAY_FREE_BATTLE, ACT_OPEN_BACKUPS_MODAL, ACT_RESTORE_BACKUP_ITEM,
        ACT_BACKUPS_SCROLL, ACT_TOGGLE_PAD_SWAP_UNLOCK,
        ACT_SETUP_BROWSE_DISC, ACT_SETUP_BROWSE_ISO, ACT_SETUP_BROWSE_UPDATE,
        ACT_SETUP_BROWSE_RPCS3, ACT_SETUP_CYCLE_RPCS3_USER, ACT_SETUP_IMPORT_RPCS3_NOW,
        ACT_SETUP_BROWSE_FW, ACT_SETUP_RESCAN, ACT_SETUP_START_BUILD,
        ACT_SETUP_CANCEL_BUILD, ACT_SETUP_LOG_SCROLL, ACT_SETUP_COPY_LOG,
        ACT_SETUP_OPEN_LOG, ACT_SETUP_GOTO_OVERED, ACT_SETUP_GOTO_INDEP,
        ACT_SETUP_CHANGE_DATA_DIR, ACT_OPEN_MAINTENANCE_MODAL,
        ACT_MAINT_CLEAR_SHADER_CACHE, ACT_MAINT_RECLAIM_SCRATCH,
        ACT_MAINT_CLEAN_REBUILD, ACT_MAINT_MOVE_DATA_DIR,
        ACT_MAINT_RESET_DATA_DIR, ACT_EXPORT_SUPPORT_ZIP,
        ACT_MAINT_TOGGLE_UNINSTALL_SAVES, ACT_MAINT_TOGGLE_UNINSTALL_BACKUP,
        ACT_MAINT_UNINSTALL_RUN,
        ACT_CYCLE_GPU_ADAPTER, ACT_NET_SELF_TEST,
        ACT_MAINT_VERIFY_INSTALL, ACT_MAINT_VERIFY_REPAIR, ACT_MAINT_INSTALL_SHORTCUTS,
        ACT_MAINT_REMOVE_SHORTCUTS, ACT_MAINT_EXPORT_SETTINGS,
        ACT_MAINT_IMPORT_SETTINGS, ACT_MAINT_RESET_ALL_SETTINGS,
        ACT_MAINT_ROLLBACK_UPDATE, ACT_DISPLAY_REVERT_KEEP,
        ACT_DISPLAY_REVERT_NOW, ACT_SKIP_SHADER_PREWORK,
        ACT_OPEN_SERVER_BOOKMARKS, ACT_SELECT_SERVER_BOOKMARK,
        ACT_SAVE_SERVER_BOOKMARK, ACT_DELETE_SERVER_BOOKMARK,
        ACT_REFRESH_SERVER_BOOKMARKS, ACT_SERVER_BOOKMARKS_SCROLL,
        ACT_OPEN_VFS_MODS_MODAL, ACT_TOGGLE_VFS_MODS,
        ACT_TOGGLE_VFS_MOD_PACK, ACT_MOVE_VFS_MOD_PACK_UP,
        ACT_MOVE_VFS_MOD_PACK_DOWN, ACT_RESCAN_VFS_MODS,
        ACT_VFS_MODS_SCROLL, ACT_CYCLE_UI_LANGUAGE,
        ACT_OPEN_DUAL_AUDIO_MODAL, ACT_CYCLE_VOICE_LANG,
        ACT_CYCLE_TEXT_LANG, ACT_EDIT_SECONDARY_DISC,
        ACT_CLEAR_SECONDARY_DISC,
    };
    for (int a : other_actions) {
        check_tip(a, 0, false);
    }
    check_tip(ACT_CYCLE_GPU_ADAPTER, 0, false, "NEXT LAUNCH");
    check_tip(ACT_CYCLE_GPU_ADAPTER, 0, true,  "RESTART");
    check_tip(ACT_MAINT_RESET_ALL_SETTINGS, 0, false, "DANGER");
    check_tip(ACT_MAINT_ROLLBACK_UPDATE, 0, false, "DANGER");
    check_tip(ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN, 0, false, "DANGER");
    check_tip(ACT_MODAL_WORLD_FORCE_UPLOAD_RUN, 0, false, "DANGER");
    check_tip(ACT_SAVE_FORCE_UPLOAD_WORLD, 0, false, "DANGER");
    check_tip(ACT_HUB_SELECT_GAME, 0, false, "BETA");
    check_tip(ACT_HUB_SELECT_GAME, 1, false, "BETA");
    for (int ps = 0; ps <= 6; ++ps) {
        check_tip(ACT_PREBOOT_SCREEN, ps, false, "NAV");
    }
    for (int st = 0; st < 5; ++st) {
        check_tip(ACT_SETTINGS_TAB, st, false, "TAB");
    }
    for (int bl = 0; bl < 4; ++bl) {
        check_tip(ACT_BLADE, bl, false, "MODE");
    }

    /* Unknown / ACT_NONE returns invalid (empty) tooltip cleanly. */
    assert(!menu_action_tooltip(ACT_NONE, 0, true).valid());
    assert(!menu_action_tooltip(-999, 0, false).valid());

    std::printf("ALL ACV MENU TOOLTIP TESTS PASSED!\n");
    return 0;
}
