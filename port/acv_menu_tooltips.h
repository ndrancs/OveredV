/*
 * acv_menu_tooltips.h - Shared menu action IDs and controller/mouse-friendly
 *                       contextual help descriptions for OveredV's Pre-Boot
 *                       Launcher and Running Game Overlay.
 *
 * Pure C++20 header so standalone unit tests can verify coverage and length
 * bounds without linking D3D12/SDL2/Win32.
 */
#pragma once

#include <cstddef>

namespace acv {

enum OverlayPage : int {
    kOverlayPageDisplay  = 0,
    kOverlayPageControls = 1,
    kOverlayPageAim      = 2,
    kOverlayPageOnline   = 3,
    kOverlayPageCount    = 4,
};

enum MenuActionId : int {
    ACT_NONE = 0,
    ACT_TAB,
    ACT_LAUNCH,
    ACT_QUIT,
    ACT_SELECT_PROFILE,
    ACT_USE_PROFILE,
    ACT_NEW_PROFILE,
    ACT_CLONE_PROFILE,
    ACT_NEW_PVP_PROFILE,
    ACT_DELETE_PROFILE,
    ACT_SELECT_SERVER,
    ACT_EDIT_ONLINE_ID,
    ACT_EDIT_HOST,
    ACT_EDIT_PORT,
    ACT_EDIT_P2P_PORT,
    ACT_EDIT_RPCN_USER,
    ACT_EDIT_RPCN_PASS,
    ACT_EDIT_RPCN_NEW_PASS,
    ACT_EDIT_RPCN_EMAIL,
    ACT_EDIT_RPCN_TOKEN,
    ACT_RPCN_VIEW,
    ACT_RPCN_SWITCH_ACCOUNT,
    ACT_TOGGLE_SERVER_PROTO,
    ACT_TOGGLE_INSECURE_TLS,
    ACT_TOGGLE_WORLD_MODE,
    ACT_EDIT_WORLD_HOST,
    ACT_EDIT_WORLD_PORT,
    ACT_EDIT_WORLD_PUBKEY,
    ACT_RPCN_CREATE_ACCOUNT,
    ACT_RPCN_TEST_LOGIN,
    ACT_RPCN_SEND_RESET,
    ACT_RPCN_RESET_PASS,
    ACT_CYCLE_SCALE,
    ACT_CYCLE_ASPECT_MODE,
    ACT_CYCLE_FOV_OFFSET,
    ACT_CYCLE_AA,
    ACT_CYCLE_OUTFILTER,
    ACT_CYCLE_ANISO,
    ACT_TOGGLE_60FPS,
    ACT_TOGGLE_BORDERLESS,
    ACT_CYCLE_AUDIO_LAG,
    ACT_TOGGLE_MUTE_UNFOCUSED,
    ACT_TOGGLE_SPURS,
    ACT_CYCLE_GEOMETRY_THREADS,
    ACT_TOGGLE_SKIP_MENU,
    ACT_TOGGLE_SKIP_BOOT_NAGS,
    ACT_TOGGLE_CHECK_UPDATES,
    ACT_CYCLE_SCAN_TINT,
    ACT_CYCLE_DISTORTION,
    ACT_CYCLE_PERF_OVERLAY,
    ACT_TOGGLE_DISCORD_RPC,
    ACT_COPY_BUG_REPORT,
    ACT_OPEN_GITHUB_ISSUES,
    ACT_OPEN_UPDATE_URL,
    ACT_TOGGLE_KBM,
    ACT_TOGGLE_MOUSE_LOOK,
    ACT_TOGGLE_MOUSE_AIM_MODE,
    ACT_CYCLE_RETICLE_STYLE,
    ACT_CYCLE_RETICLE_COLOR,
    ACT_CYCLE_RETICLE_OPACITY,
    ACT_CYCLE_CHASE_ELASTICITY,
    ACT_CYCLE_MOUSE_DEADZONE,
    ACT_CYCLE_MOUSE_GAMMA,
    ACT_RESET_AIM_DEFAULTS,
    ACT_CYCLE_BUTTON_GLYPHS,
    ACT_CYCLE_VIRTUAL_KEYBOARD,
    ACT_CYCLE_OVERLAY_PAD_SHORTCUT,
    ACT_TOGGLE_MOUSE_MENUS,
    ACT_CYCLE_MOUSE_SENS,
    ACT_CYCLE_ZOOM_SENS,
    ACT_CYCLE_MOUSE_Y_SCALE,
    ACT_TOGGLE_MOUSE_INVERT_Y,
    ACT_CYCLE_GYRO_MODE,
    ACT_CYCLE_GYRO_SENS,
    ACT_TOGGLE_GYRO_INVERT_Y,
    ACT_REBIND_KEY,
    ACT_RESET_KEYBINDS,
    ACT_OVERLAY_PAGE,
    ACT_MODAL_OK,
    ACT_MODAL_WORLD_CLONE_LAUNCH,
    ACT_MODAL_PASTE,
    ACT_MODAL_CLEAR,
    ACT_MODAL_CANCEL,
    ACT_MODAL_TOGGLE_MASK,
    ACT_MODAL_TOGGLE_VKB,
    ACT_MODAL_KEY,
    ACT_MODAL_BACKSPACE,
    ACT_MODAL_SHIFT,
    ACT_INGAME_RESUME,
    ACT_INGAME_RESTART_MENU,
    ACT_OSK_OK,
    ACT_OSK_PASTE,
    ACT_OSK_CLEAR,
    ACT_OSK_CANCEL,
    ACT_OSK_TOGGLE_VKB,
    ACT_OSK_KEY,
    ACT_OSK_BACKSPACE,
    ACT_OSK_SHIFT,
    ACT_SOCIAL_SUBTAB,
    ACT_SOCIAL_ADD_FRIEND,
    ACT_SOCIAL_SELECT_PILOT,
    ACT_SOCIAL_INVITE_ROW,
    ACT_SOCIAL_SCROLL,
    ACT_SOCIAL_CARD_TOGGLE_FRIEND,
    ACT_SOCIAL_CARD_INVITE,
    ACT_SOCIAL_CARD_TOGGLE_BLOCK,
    ACT_SOCIAL_CARD_CLOSE,
    ACT_SOCIAL_ROOM_MEMBER,
    ACT_SOCIAL_COPY_ROOM,
    ACT_SOCIAL_JOIN_INVITE,
    ACT_SOCIAL_VIEW_INVITE,
    ACT_SOCIAL_DISMISS_INVITE,
    ACT_SOCIAL_ACCEPT_FRIEND_REQ,
    ACT_SOCIAL_DECLINE_FRIEND_REQ,
    ACT_SOCIAL_REFRESH,
    ACT_BLADE,
    ACT_SETTINGS_TAB,
    ACT_INDEP_SUBMODE,
    ACT_TOGGLE_INDEP_MAP,
    ACT_TOGGLE_PORTABLE,
    ACT_OPEN_FOLDER,
    ACT_UPDATE_ACTION,
    ACT_REPORT_BUG,
    ACT_DISMISS_CRASH,
    ACT_OPEN_MOTD,
    ACT_DISMISS_MOTD,
    ACT_OPEN_MOTD_URL,
    ACT_MODAL_WORLD_SWITCH_SAVE,
    ACT_MODAL_WORLD_OFF,
    ACT_MODAL_WORLD_SWITCH_ACCOUNT,
    ACT_MODAL_WORLD_CLONE_INDEP,
    ACT_MODAL_WORLD_FRESH_SLOT,
    ACT_MODAL_WORLD_PROCEED,
    ACT_PILOT_TAB,
    ACT_VERIFY_CODE,
    ACT_CONTROL_SCROLL,
    ACT_PROFILE_SCROLL,
    ACT_CYCLE_CONTROL_SCHEME,
    ACT_CONTROLS_SUBTAB,
    ACT_NEW_CONTROL_SCHEME,
    ACT_CLONE_CONTROL_SCHEME,
    ACT_RENAME_CONTROL_SCHEME,
    ACT_DELETE_CONTROL_SCHEME,
    ACT_REBIND_GAMEPAD,
    ACT_RESET_GAMEPAD_BINDS,
    ACT_CYCLE_WINDOW_MODE,
    ACT_CYCLE_DISPLAY,
    ACT_TOGGLE_VSYNC,
    ACT_CYCLE_GFX_PRESET,
    ACT_CYCLE_SHADOW_SCALE,
    ACT_CYCLE_MIP_BIAS,
    ACT_CYCLE_PERF_MODE,
    ACT_CYCLE_DETAIL_LEVEL,
    ACT_EXPORT_SAVE_ZIP,
    ACT_IMPORT_SAVE_ZIP,
    ACT_COPY_AC_CODE,
    ACT_PASTE_AC_CODE,
    ACT_COPY_EMBLEM_CODE,
    ACT_PASTE_EMBLEM_CODE,
    ACT_CYCLE_UNAC_SLOT,
    ACT_COPY_UNAC_CODE,
    ACT_COPY_UNAC_CHIPS_CODE,
    ACT_PASTE_UNAC_CODE,
    ACT_IMPORT_ACV_TO_ACVD,
    ACT_HUB_SELECT_GAME,
    ACT_PREBOOT_SCREEN,
    ACT_PLAY_OVERED,
    ACT_PLAY_INDEP_SAVE,
    ACT_PLAY_ACVD_SINGLEPLAYER,
    ACT_CYCLE_INDEP_NET,
    ACT_RPCN_LOGOUT,
    ACT_RUN_SETUP_WIZARD,
    ACT_IMPORT_RPCS3_SAVE,
    ACT_INDEP_SCROLL,
    ACT_OPEN_RPCN_AUTH,
    ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN,
    ACT_MODAL_WORLD_FORCE_UPLOAD_RUN,
    ACT_SAVE_FORCE_UPLOAD_WORLD,
    ACT_PLAY_FREE_BATTLE,
    ACT_OPEN_BACKUPS_MODAL,
    ACT_RESTORE_BACKUP_ITEM,
    ACT_BACKUPS_SCROLL,
    ACT_TOGGLE_PAD_SWAP_UNLOCK,
    ACT_SETUP_BROWSE_DISC,
    ACT_SETUP_BROWSE_ISO,
    ACT_SETUP_BROWSE_UPDATE,
    ACT_SETUP_BROWSE_RPCS3,
    ACT_SETUP_CYCLE_RPCS3_USER,
    ACT_SETUP_IMPORT_RPCS3_NOW,
    ACT_SETUP_BROWSE_FW,
    ACT_SETUP_RESCAN,
    ACT_SETUP_START_BUILD,
    ACT_SETUP_CANCEL_BUILD,
    ACT_SETUP_LOG_SCROLL,
    ACT_SETUP_COPY_LOG,
    ACT_SETUP_OPEN_LOG,
    ACT_SETUP_GOTO_OVERED,
    ACT_SETUP_GOTO_INDEP,
    ACT_SETUP_CHANGE_DATA_DIR,
    ACT_OPEN_MAINTENANCE_MODAL,
    ACT_MAINT_CLEAR_SHADER_CACHE,
    ACT_MAINT_RECLAIM_SCRATCH,
    ACT_MAINT_CLEAN_REBUILD,
    ACT_MAINT_MOVE_DATA_DIR,
    ACT_MAINT_RESET_DATA_DIR,
    ACT_EXPORT_SUPPORT_ZIP,
    ACT_MAINT_TOGGLE_UNINSTALL_SAVES,
    ACT_MAINT_TOGGLE_UNINSTALL_BACKUP,
    ACT_MAINT_UNINSTALL_RUN,
    ACT_CYCLE_WINDOW_RES,
    ACT_CYCLE_GPU_ADAPTER,
    ACT_CYCLE_UI_SCALE,
    ACT_CYCLE_MASTER_VOLUME,
    ACT_CYCLE_AUDIO_DEVICE,
    ACT_CYCLE_PREFERRED_CONTROLLER,
    ACT_TOGGLE_RUMBLE,
    ACT_CYCLE_STICK_DEADZONE,
    ACT_NET_SELF_TEST,
    ACT_MAINT_VERIFY_INSTALL,
    ACT_MAINT_INSTALL_SHORTCUTS,
    ACT_MAINT_REMOVE_SHORTCUTS,
    ACT_MAINT_EXPORT_SETTINGS,
    ACT_MAINT_IMPORT_SETTINGS,
    ACT_MAINT_RESET_ALL_SETTINGS,
    ACT_MAINT_ROLLBACK_UPDATE,
    ACT_DISPLAY_REVERT_KEEP,
    ACT_DISPLAY_REVERT_NOW,
    ACT_SKIP_SHADER_PREWORK,
    ACT_MAINT_VERIFY_REPAIR,
    ACT_OPEN_SERVER_BOOKMARKS,
    ACT_SELECT_SERVER_BOOKMARK,
    ACT_SAVE_SERVER_BOOKMARK,
    ACT_DELETE_SERVER_BOOKMARK,
    ACT_REFRESH_SERVER_BOOKMARKS,
    ACT_SERVER_BOOKMARKS_SCROLL,
    ACT_OPEN_VFS_MODS_MODAL,
    ACT_TOGGLE_VFS_MODS,
    ACT_TOGGLE_VFS_MOD_PACK,
    ACT_MOVE_VFS_MOD_PACK_UP,
    ACT_MOVE_VFS_MOD_PACK_DOWN,
    ACT_RESCAN_VFS_MODS,
    ACT_VFS_MODS_SCROLL,
    ACT_CYCLE_UI_LANGUAGE,
    ACT_OPEN_DUAL_AUDIO_MODAL,
    ACT_CYCLE_VOICE_LANG,
    ACT_CYCLE_TEXT_LANG,
    ACT_EDIT_SECONDARY_DISC,
    ACT_CLEAR_SECONDARY_DISC,
};

struct MenuTooltip {
    const char* badge      = "";    /* "LIVE", "NEXT LAUNCH", "RESTART", "REBIND", "ACTION", "TAB" */
    const char* title      = "";    /* Concise uppercase setting/action name */
    const char* line1      = "";    /* What this setting/action does */
    const char* line2      = "";    /* Tradeoff, detail, or secondary behavior */
    bool        is_restart = false; /* Highlight badge in ACV amber when not live */
    bool        is_stepper = false; /* True when A/Enter steps forward & X/Bksp steps back */

    bool valid() const { return title && title[0] != '\0' && line1 && line1[0] != '\0'; }
};

inline MenuTooltip menu_action_tooltip(int action, int param = 0, bool in_game = false)
{
    switch (action) {
    /* ---- Display, Camera, Graphics & Audio ---- */
    case ACT_CYCLE_WINDOW_MODE:
        return { "LIVE", "WINDOW MODE",
                 "Switch between Windowed, Borderless Fullscreen, and Exclusive Fullscreen.",
                 "Alt+Enter also toggles Borderless. Steam Deck / Gamescope uses Borderless.", false, true };
    case ACT_CYCLE_DISPLAY:
        return { "LIVE", "MONITOR",
                 "Choose which display OveredV opens on, or Auto for your primary monitor.",
                 "Moves the active window immediately on multi-monitor setups.", false, true };
    case ACT_CYCLE_SCALE:
        return { "LIVE", "RENDER RESOLUTION",
                 "Scales internal 3D render resolution from native 720p (100%) up to 4K (300%).",
                 "Higher scales sharpen edges & distant ACs; mostly GPU-bound on modern PCs.", false, true };
    case ACT_CYCLE_ASPECT_MODE:
        return { "LIVE", "ASPECT RATIO",
                 "Sets 3D Hor+/Vert+ projection (Auto, 16:9, 16:10 Deck, 21:9, or 32:9).",
                 "Menus, HUD, Sniper scope, and cutscenes stay unstretched at native 16:9.", false, true };
    case ACT_CYCLE_FOV_OFFSET:
        return { "LIVE", "FIELD OF VIEW (FOV)",
                 "Adjusts 3D gameplay camera FOV (-10 to +25 deg; 0 = vanilla PS3).",
                 "Applied live across all modes; sniper zoom FOV is always preserved.", false, true };
    case ACT_TOGGLE_60FPS:
        return { "LIVE", "FRAME RATE",
                 "Cycles 30 FPS (PS3 Native), 60 FPS (Recommended), 90 FPS, and 120 FPS (Unstable).",
                 "Online modes support up to 90 FPS (3x physics tick); 120 FPS is Offline Singleplayer only.", false, true };
    case ACT_CYCLE_PERF_MODE:
        return { "LIVE", "COMBAT PASS BUDGET",
                 "Controls heavy CPU render passes in combat: Full, Fast, or Max FPS (live).",
                 "ACV Fast skips cast shadows & velocity (velocity in VD); Max FPS skips rain, trails & distortion.", false, true };
    case ACT_CYCLE_DETAIL_LEVEL:
        return { "LIVE", "MODEL & SHADOW DETAIL",
                 "Locks AC models to full LOD0 detail and extends CSM shadow cascade draw distances (live).",
                 "HIGH = LOD0 + 1.5x shadow range; MAX = LOD0 + 2.0x shadow range; VANILLA = stock PS3.", false, true };
    case ACT_TOGGLE_VSYNC:
        return { "LIVE", "VSYNC",
                 "Locks frame presentation to display refresh to eliminate screen tearing.",
                 "Turn OFF for lowest input latency on VRR / FreeSync / G-Sync displays.", false, true };
    case ACT_CYCLE_GFX_PRESET:
        return { "LIVE", "QUALITY PRESET",
                 "Sets Anisotropic Filtering, Shadow/LOD Quality, and mipmap sharpness together.",
                 "Steam Deck (fast/clean), Balanced (default), or High (crispest textures & shadows).", false, true };
    case ACT_CYCLE_AA:
        return { "LIVE", "ANTI-ALIASING",
                 "Applies post-process FXAA or SMAA to the 3D scene before HUD draws.",
                 "SMAA gives cleaner edges with less blur; OFF saves GPU time on handhelds.", false, true };
    case ACT_CYCLE_OUTFILTER:
        return { "LIVE", "UPSCALER / SHARPENING",
                 "Selects presentation filter: Bilinear, Sharp Bicubic, FSR 1.0, or CAS Sharpen.",
                 "FSR 1.0 or CAS adds crispness when upscaling 720p/1080p to higher-res screens.", false, true };
    case ACT_CYCLE_ANISO:
        return { "LIVE", "ANISOTROPIC FILTERING",
                 "Improves ground, wall, and hangar texture clarity at oblique viewing angles.",
                 "Auto lets ACV decide; 8x or 16x looks much crisper at minimal GPU cost.", false, true };
    case ACT_CYCLE_SHADOW_SCALE:
        return { "LIVE", "SHADOW & LOD QUALITY",
                 "Sets dynamic shadow map resolution and AC/cascade draw distance (live).",
                 "Inactive when Combat Pass Budget is Fast or Max FPS (cast shadows skipped).", false, true };
    case ACT_CYCLE_MIP_BIAS:
        return { "LIVE", "TEXTURE LOD BIAS",
                 "Offsets mipmap sharpness (-1.00 sharpest .. 0.00 native .. +1.00 softer).",
                 "Negative values increase detail; positive values reduce shimmer on 800p screens.", false, true };
    case ACT_CYCLE_SCAN_TINT:
        return { "LIVE", "SCAN MODE FILTER",
                 "Scan Mode grading: Vanilla, Subtle (35%), Clean (Neutral), or Monochrome (Beta UAV).",
                 "Applied live; preserves enemy scan outlines & Recon rings.", false, true };
    case ACT_CYCLE_DISTORTION:
        return { "LIVE", "BOOST SCREEN DISTORTION",
                 "Controls High-Boost / Overed Weapon screen-edge warp: Vanilla, Reduced, or Off.",
                 "Helpful if heavy boost distortion causes blur or motion discomfort.", false, true };
    case ACT_CYCLE_PERF_OVERLAY:
        return { "LIVE", "PERFORMANCE MONITOR",
                 "Displays a corner overlay: Off, FPS only, Compact (FPS/frame/net), or Detailed.",
                 "Compact & Detailed also show live ping and Relay/P2P status while online.", false, true };
    case ACT_CYCLE_AUDIO_LAG:
        return { "LIVE", "AUDIO BUFFER LAG",
                 "Sets audio mixer buffering depth (1..4 blocks; lower = less audio latency).",
                 "Raise to 3 or 4 if BGM or SFX crackle under heavy CPU load.", false, true };
    case ACT_TOGGLE_MUTE_UNFOCUSED:
        return { "LIVE", "MUTE WHEN UNFOCUSED",
                 "Automatically silences game audio when OveredV loses window focus (Alt+Tab).",
                 "Leave OFF if you want lobby alerts or music to keep playing in the background.", false, true };

    /* ---- Controls, Schemes, Gyro & Rebinding ---- */
    case ACT_CYCLE_CONTROL_SCHEME:
        return { "LIVE", "KB+M CONTROL SCHEME",
                 "Switches KB+M presets (Classic, AC6, IJKL) & custom layouts. Expects ACV Type A.",
                 "For gamepad combat controls, use ACV's in-game Options -> Key Assign.", false, true };
    case ACT_NEW_CONTROL_SCHEME:
        return { "ACTION", "NEW CONTROL SCHEME",
                 "Creates a fresh editable custom control scheme based on the active preset.",
                 "Stores custom KB+M keybindings and optional raw gamepad button swaps.", false, false };
    case ACT_CLONE_CONTROL_SCHEME:
        return { "ACTION", "CLONE CONTROL SCHEME",
                 "Duplicates the active preset or custom scheme under a new name.",
                 "Built-in presets are read-only; cloning lets you customize freely.", false, false };
    case ACT_RENAME_CONTROL_SCHEME:
        return { "ACTION", "RENAME CONTROL SCHEME",
                 "Renames the currently active custom control scheme.",
                 "Disabled for read-only built-in presets (clone them first).", false, false };
    case ACT_DELETE_CONTROL_SCHEME:
        return { "ACTION", "DELETE CONTROL SCHEME",
                 "Permanently deletes the active custom control scheme (asks confirmation).",
                 "Built-in presets are never deleted; active scheme returns to ACV Classic.", false, false };
    case ACT_CONTROLS_SUBTAB:
        if (param == 0) {
            return { "TAB", "GENERAL & GYRO CONTROLS",
                     "Configure KB+M enable, Mouse-Look, Mouse Menus, IMU Gyro, Glyphs, and OSK.",
                     "All switches here apply live without restarting gameplay.", false, false };
        }
        if (param == 1) {
            return { "TAB", "KB+M KEYBINDINGS",
                     "Remap all 17 keyboard & mouse actions live (expects ACV in-game Control Type A).",
                     "Editing a built-in preset automatically clones it into a custom scheme.", false, false };
        }
        return { "TAB", "HARDWARE PAD SWAP (RAW)",
                 "Raw physical-to-virtual PS3 controller button swapper (accessibility remap).",
                 "For normal ACV combat controls, use ACV's in-game Options -> Key Assign instead.", false, false };
    case ACT_TOGGLE_KBM:
        return { "LIVE", "KB+M CONTROLS",
                 "Enables or disables keyboard & mouse gameplay input (OFF = Gamepad Only).",
                 "Applies immediately; gamepad input always stays active even when ON.", false, true };
    case ACT_TOGGLE_MOUSE_LOOK:
        return { "LIVE", "MOUSE-LOOK CAMERA",
                 "Maps relative mouse movement to right-stick camera turning (click or F2 captures).",
                 "Turn OFF if you prefer keyboard camera keys or controller right stick.", false, true };
    case ACT_TOGGLE_MOUSE_MENUS:
        return { "LIVE", "MOUSE IN-GAME MENUS",
                 "Enables hover, click, and wheel scrolling inside ACV's Workshop, Shop & Map menus.",
                 "Cursor automatically hands off between menus and captured combat camera.", false, true };
    case ACT_CYCLE_GYRO_MODE:
        return { "LIVE", "IMU GYRO AIM",
                 "Uses Steam Deck / DualSense gyro for fine aim: Off, Aim (L2), Scan/Zoom, Always.",
                 "Blends cleanly with right stick. Active on SDL2 Linux/SteamOS controllers.", false, true };
    case ACT_CYCLE_GYRO_SENS:
        return { "LIVE", "GYRO SENSITIVITY",
                 "Scales IMU gyro aiming speed from 50% (fine sniper) up to 300% (fast flick).",
                 "Also scaled by Sniper / Zoom Sensitivity while zoomed in.", false, true };
    case ACT_TOGGLE_GYRO_INVERT_Y:
        return { "LIVE", "GYRO INVERT Y",
                 "Inverts vertical pitch axis for IMU gyro aiming.",
                 "Independent from Mouse Invert Y and ACV's in-game controller invert.", false, true };
    case ACT_CYCLE_BUTTON_GLYPHS:
        return { "LIVE", "BUTTON PROMPTS",
                 "Selects on-screen button icons: Auto, KB+M, PlayStation, Xbox 360, or Steam Deck.",
                 "Auto switches instantaneously when you touch keyboard/mouse or a gamepad.", false, true };
    case ACT_CYCLE_VIRTUAL_KEYBOARD:
        return { "LIVE", "ON-SCREEN KEYBOARD",
                 "Controls built-in virtual key grid in text prompts: Auto, Always On, or Off.",
                 "Auto opens for gamepad/Steam Deck and stays hidden for PC keyboard users.", false, true };
    case ACT_CYCLE_OVERLAY_PAD_SHORTCUT:
        return { "LIVE", "OVERLAY GAMEPAD SHORTCUT",
                 "Controller chord to open the in-game overlay (Hold Start+Select default).",
                 "Set to Off (ESC / F1 Only) or Hold L3+R3 to avoid Scan/Glide collisions.", false, true };
    case ACT_REBIND_KEY:
        return { "REBIND", "REBIND KB+M ACTION",
                 "Select to capture any keyboard key or Mouse button for this ACV action.",
                 "Esc, F1, and F2 stay reserved. Rebinding a preset auto-clones a custom scheme.", false, false };
    case ACT_RESET_KEYBINDS:
        return { "LIVE", "RESET KB+M BINDS",
                 "Clears custom keyboard/mouse overrides back to the active scheme's base preset.",
                 "Leaves gamepad button remaps untouched.", false, false };
    case ACT_REBIND_GAMEPAD:
        return { "REBIND", "SWAP PHYSICAL PAD BUTTON",
                 "Rewires which physical controller button drives this virtual PS3 button.",
                 "For combat actions (Boost/Scan/Fire), use ACV's in-game Options -> Key Assign.", false, false };
    case ACT_RESET_GAMEPAD_BINDS:
        return { "LIVE", "RESET HARDWARE PAD SWAPS",
                 "Clears all raw hardware button swaps back to 1:1 PS3 controller mapping.",
                 "Leaves KB+M keybindings and ACV in-game Key Assign untouched.", false, false };
    case ACT_CONTROL_SCROLL:
        return { "ACTION", "SCROLL BINDINGS",
                 "Page through the binding list (mouse wheel and D-pad also scroll directly).",
                 "", false, false };

    /* ---- Aim & Reticle Calibration ---- */
    case ACT_TOGGLE_MOUSE_AIM_MODE:
        return { "LIVE", "MOUSE AIM MODE",
                 "Chase Reticle pulls the AC smoothly toward a cursor; Direct Stick is raw velocity.",
                 "Scan Mode automatically switches to a centered pull-directional caret.", false, true };
    case ACT_CYCLE_RETICLE_STYLE:
        return { "LIVE", "RETICLE STYLE",
                 "FCS Box (subtle HUD lock square), Crosshair ('+' with tether dots), or Off.",
                 "FCS Box approximates mouse pull direction without a pinpoint sniper predictor.", false, true };
    case ACT_CYCLE_RETICLE_COLOR:
        return { "LIVE", "RETICLE COLOR",
                 "Changes the OveredV mouse aim reticle & Scan caret color (Cyan/Blue/Green/Orange/White).",
                 "Preview updates live in the FCS Optics panel on the right.", false, true };
    case ACT_CYCLE_RETICLE_OPACITY:
        return { "LIVE", "RETICLE OPACITY",
                 "Sets mouse aim reticle transparency: OFF (0%) or 25%..100%.",
                 "Always auto-hidden in Sniper/Zoom mode. Lower keeps the native FCS HUD clean.", false, true };
    case ACT_CYCLE_MOUSE_SENS:
        return { "LIVE", "MOUSE SENSITIVITY",
                 "Scales overall mouse-look turning speed from 50% to 300%.",
                 "Note: AC turning speed is still physically bounded by your AC's leg turn rate.", false, true };
    case ACT_CYCLE_ZOOM_SENS:
        return { "LIVE", "SNIPER / ZOOM SENSITIVITY",
                 "Multiplies mouse & gyro sensitivity while zoomed in with sniper/ready weapons.",
                 "100% matches normal sensitivity; 50%-75% gives steadier long-range shots.", false, true };
    case ACT_CYCLE_MOUSE_Y_SCALE:
        return { "LIVE", "MOUSE VERTICAL (Y) SCALE",
                 "Adjusts vertical pitch speed relative to horizontal yaw (50% to 200%).",
                 "Useful for matching vertical aim feel on wide/ultrawide screens.", false, true };
    case ACT_CYCLE_CHASE_ELASTICITY:
        return { "LIVE", "CHASE ELASTICITY",
                 "Sets how far the Chase Reticle stretches before commanding 100% turn speed.",
                 "Lower = tighter snap & quicker turns; higher = wider fine-aim zone.", false, true };
    case ACT_CYCLE_MOUSE_DEADZONE:
        return { "LIVE", "STICK DEADZONE COMPENSATION",
                 "Cancels ACV's internal right-stick deadzone (15%..45%) for crisp micro-aim.",
                 "Raise if small mouse movements feel sluggish; lower if aim drifts or jitters.", false, true };
    case ACT_CYCLE_MOUSE_GAMMA:
        return { "LIVE", "AIM RESPONSE CURVE",
                 "Shapes mouse-to-stick response exponent (0.45 snappy .. 1.00 linear).",
                 "Lower values boost slow micro-tracking while keeping fast flicks intact.", false, true };
    case ACT_TOGGLE_MOUSE_INVERT_Y:
        return { "LIVE", "INVERT MOUSE Y",
                 "Inverts vertical pitch for Mouse-Look camera movement.",
                 "Independent from controller stick invert in ACV's Options menu.", false, true };
    case ACT_RESET_AIM_DEFAULTS:
        return { "LIVE", "RESET AIM DEFAULTS",
                 "Restores Mouse Aim Mode, Reticle, Sensitivity, Elasticity, Deadzone, and Curve.",
                 "Applied immediately and saved to acv_launcher.ini.", false, false };

    /* ---- System, Performance Engine & Launcher ---- */
    case ACT_CYCLE_GEOMETRY_THREADS:
        return { in_game ? "RESTART" : "NEXT LAUNCH", "GEOMETRY JOB THREADS",
                 "Native host thread pool running ACV Edge geometry jobs (Auto, Off, or 1..8).",
                 "Auto scales to your CPU (6 on 16t, 5 on 12t, 3 on 8t, 2 on 6t). Off uses SPURS.", true, true };
    case ACT_TOGGLE_SPURS:
        return { in_game ? "RESTART" : "NEXT LAUNCH", "SPU MULTI-CORE BOOST",
                 "Runs PS3 SPURS worker threads across 4 host cores instead of single-threaded.",
                 "Strongly recommended ON for full framerate; disable only for debugging.", true, true };
    case ACT_TOGGLE_PORTABLE:
        return { "RESTART", "PORTABLE MODE",
                 "Stores config, logs, and new data beside OveredV via portable.txt sentinel.",
                 "Requires restart. Never moves or deletes existing saves automatically.", true, false };
    case ACT_TOGGLE_SKIP_MENU:
        return { "NEXT LAUNCH", "SKIP LAUNCHER ON BOOT",
                 "Boots straight into ACV using your saved mode and profile next launch.",
                 "World Mode save safety guards still prompt if needed. Open overlay via ESC/F1 or pad chord.", true, true };
    case ACT_TOGGLE_SKIP_BOOT_NAGS:
        return { "LIVE", "SKIP BOOT NAGS",
                 "Skips the 3 offline PS3 PSN sign-in pop-ups straight to the FromSoftware logo.",
                 "Turn OFF only if you want vanilla PS3 boot dialogs.", false, true };
    case ACT_TOGGLE_DISCORD_RPC:
        return { "LIVE", "DISCORD RICH PRESENCE",
                 "Optional local Discord IPC status (mode/sortie). Silent no-op if Discord is absent.",
                 "Never transmits credentials or private server addresses.", false, true };
    case ACT_TOGGLE_CHECK_UPDATES:
        return { "LIVE", "CHECK UPDATES",
                 "Non-blocking check against GitHub Releases on launch (paused in Offline mode).",
                 "Updates are SHA-256 verified and only install when you click the Update button.", false, true };
    case ACT_OPEN_FOLDER:
        return { "ACTION", "OPEN FOLDER",
                 "Opens this directory in your file manager (copies path in SteamOS Gaming Mode).",
                 "Useful for backing up saves, checking logs, or inspecting shader cache.", false, false };
    case ACT_UPDATE_ACTION:
        return { "ACTION", "OVEREDV UPDATER",
                 "Downloads, SHA-256 verifies, and stages the latest OveredV release automatically.",
                 "Click twice to confirm restart once staged. Paused while Offline is selected.", false, false };

    /* ---- Overlay Tabs, Bottom Bar & Social ---- */
    case ACT_OVERLAY_PAGE:
        if (param == kOverlayPageDisplay) {
            return { "TAB", "DISPLAY & AUDIO",
                     "Live resolution, aspect ratio, FOV, graphics presets, VSync, perf monitor & audio.",
                     "Press A / Down to enter settings, or LB/RB (Tab) to switch pages.", false, false };
        }
        if (param == kOverlayPageControls) {
            return { "TAB", "CONTROLS & KEYBINDS",
                     "Full Control Schemes, KB+M toggle, Gyro, Button Glyphs, and live key/pad rebinding.",
                     "All 17 KB+M and 16 Gamepad bindings apply immediately without restarting.", false, false };
        }
        if (param == kOverlayPageAim) {
            return { "TAB", "AIM & RETICLE CALIBRATION",
                     "Tune Chase Reticle vs Direct Stick, sensitivity, zoom, deadzone & optics preview.",
                     "Test changes live right behind the overlay.", false, false };
        }
        return { "TAB", "ONLINE & FRIENDS (MINI-XMB)",
                 "Manage friends, recent pilots, RPCS3/OveredV friend requests, and room invites.",
                 "Invites never pause gameplay; click JOIN to enter a friend's lobby directly.", false, false };
    case ACT_INGAME_RESUME:
        return { "ACTION", "RESUME GAME",
                 "Closes the OveredV overlay and returns control immediately to Armored Core V.",
                 "Shortcut: B / Circle / ESC / F1 (or your configured pad chord).", false, false };
    case ACT_INGAME_RESTART_MENU:
        return { "RESTART", "RETURN TO LAUNCHER MENU",
                 "Saves settings and restarts OveredV into the Pre-Boot Launcher (switch mode/save).",
                 "Two-tap guard: select twice within 4s to confirm.", true, false };
    case ACT_REPORT_BUG:
    case ACT_COPY_BUG_REPORT:
    case ACT_OPEN_GITHUB_ISSUES:
        return { "ACTION", "REPORT A BUG",
                 "Copies scrubbed diagnostics (hardware/settings/crash tail) and opens GitHub Issues.",
                 "Callsigns, emails, and private hosts are automatically redacted.", false, false };
    case ACT_QUIT:
        return { "ACTION", "QUIT OVEREDV",
                 "Saves launcher settings and exits OveredV cleanly.",
                 "Two-tap guard: select twice within 4s so stray presses never quit mid-sortie.", false, false };
    case ACT_SOCIAL_SUBTAB:
        return { "TAB", param == 0 ? "FRIENDS LIST" : "RECENT PILOTS",
                 param == 0 ? "Shows your saved OveredLink RPCN friends and live online/lobby status."
                            : "Shows pilots you recently met in Free Battle or Team lobbies.",
                 "Select any pilot to view their Pilot Card, add/remove friend, or invite.", false, false };
    case ACT_SOCIAL_ADD_FRIEND:
        return { "ACTION", "ADD FRIEND BY CALLSIGN",
                 "Send a mutual friend request to any OveredV or RPCS3 pilot on the server.",
                 "Enter their exact callsign (3..16 chars).", false, false };
    case ACT_SOCIAL_COPY_ROOM:
        return { "ACTION", "COPY ROOM DETAILS",
                 "Copies your active lobby Room ID & server details to the clipboard for sharing.",
                 "Join or create a Free Battle lobby first.", false, false };
    case ACT_SOCIAL_REFRESH:
        return { "ACTION", "REFRESH ONLINE PRESENCE",
                 "Polls live friend presence, pending invites, and the global pilot radar now.",
                 "", false, false };
    case ACT_SOCIAL_JOIN_INVITE:
        return { "ACTION", "JOIN ROOM INVITE",
                 "Closes the overlay and joins the sender's active ACV lobby immediately.",
                 "", false, false };
    case ACT_SOCIAL_ACCEPT_FRIEND_REQ:
        return { "ACTION", "ACCEPT FRIEND REQUEST",
                 "Accepts this OveredLink RPCN mutual friend request (works with RPCS3 too).",
                 "", false, false };
    case ACT_SOCIAL_DECLINE_FRIEND_REQ:
        return { "ACTION", "DECLINE FRIEND REQUEST",
                 "Dismisses this incoming friend request.",
                 "", false, false };

    /* ---- Launcher Play Modes, MOTD & Saves ---- */
    case ACT_BLADE:
        if (param == 0) {
            return { "MODE", "OVERED (ACCOUNT + 1 WORLD SAVE)",
                     "Sign in for RPCS3 crossplay, Friends & World Mode. World Mode binds 1 save/account.",
                     "Don't mix local saves across PCs; clone to [INDEP] before testing builds.", true, false };
        }
        if (param == 1) {
            return { "MODE", "INDEPENDENT (NO LOGIN, MULTI-SAVE)",
                     "Zero-account IP-masked Free Battle lobbies with unlimited local saves & PvP clones.",
                     "Independent saves never sync to World Mode and cannot overwrite server progress.", false, false };
        }
        if (param == 2) {
            return { "MODE", "OFFLINE (NO LOGIN, MULTI-SAVE)",
                     "Zero network traffic. Freely create, switch, or clone multiple local save profiles.",
                     "World saves can be played or cloned offline without touching server progress.", false, false };
        }
        return { "MODE", "SETTINGS & SAVE PROFILES",
                 "Configure Display, Controls, Aim/Reticle, Save Profiles (.zip/share codes) & System.",
                 "Select to expand full launcher settings.", false, false };
    case ACT_TOGGLE_WORLD_MODE:
        return { "NEXT LAUNCH", "WORLD MODE",
                 "Teams, Conquest & World Bosses (1 server-synced [WORLD] save per account).",
                 "Local GPROG keeps Story/ACs/Emblems; Server owns Online Au, Grown stats & Team.", true, false };
    case ACT_LAUNCH:
        return { "ACTION", "LAUNCH ARMORED CORE V",
                 "Saves all settings and boots Armored Core V in the selected network mode.",
                 "Press ESC, F1, or your gamepad shortcut anytime in-game for Live Settings.", false, false };
    case ACT_OPEN_MOTD:
        return { "ACTION", "SERVER ANNOUNCEMENT",
                 "Opens the full server notice from OveredLink (events, boss surges, maintenance).",
                 "Click X on the right to dismiss this announcement until the next update.", false, false };
    case ACT_DISMISS_MOTD:
        return { "ACTION", "DISMISS ANNOUNCEMENT",
                 "Hides this server announcement for the rest of this session.",
                 "", false, false };
    case ACT_EXPORT_SAVE_ZIP:
        return { "ACTION", "BACKUP SAVE (.ZIP)",
                 "Creates a SHA-256 verified .zip snapshot of the selected profile in backups/.",
                 "Copies the backup path to your clipboard automatically.", false, false };
    case ACT_IMPORT_SAVE_ZIP:
        return { "ACTION", "IMPORT SAVE (.ZIP)",
                 "Restores a .zip backup from clipboard path (or newest in backups/) as a new profile.",
                 "Never overwrites your existing profiles.", false, false };
    case ACT_COPY_AC_CODE:
        return { "ACTION", "COPY AC BUILD CODE",
                 "Exports the selected profile's AC schematic as a shareable OVAC1-... clipboard code.",
                 "", false, false };
    case ACT_PASTE_AC_CODE:
        return { "ACTION", "PASTE AC BUILD CODE",
                 "Imports an OVAC1-... AC schematic from clipboard into the selected profile.",
                 "Automatically writes a .bak safety backup before modifying GPROG.DAT.", false, false };
    case ACT_COPY_EMBLEM_CODE:
        return { "ACTION", "COPY EMBLEM CODE",
                 "Exports an up-to-128-layer emblem as a shareable OVEM1-... clipboard code.",
                 "", false, false };
    case ACT_PASTE_EMBLEM_CODE:
        return { "ACTION", "PASTE EMBLEM CODE",
                 "Imports an OVEM1-... emblem from clipboard into the first free PAINT slot.",
                 "Automatically writes a .bak safety backup before modifying save data.", false, false };
    case ACT_TOGGLE_INDEP_MAP:
        return { "LIVE", "AMBIENT PILOT MAP",
                 "Toggles the live regional pilot dot radar in Independent mode.",
                 "No region names or IPs are shown; pauses immediately when switched OFF.", false, true };
    case ACT_SETTINGS_TAB:
        if (param == 0) return { "TAB", "DISPLAY SETTINGS", "Window mode, monitor, resolution, aspect, FOV, graphics presets, VSync & audio.", "", false, false };
        if (param == 1) return { "TAB", "CONTROLS SETTINGS", "KB+M schemes, Gyro, Button Glyphs, and optional raw gamepad hardware swaps.", "", false, false };
        if (param == 2) return { "TAB", "AIM & RETICLE", "Mouse aim mode, reticle style, sensitivity, zoom, elasticity, deadzone & curve.", "", false, false };
        if (param == 3) return { "TAB", "SAVE PROFILES", "OVERED World = 1 synced save/account. Independent & Offline = unlimited local saves.", "Clone, backup (.zip), RPCS3 import, PvP saves, and AC/Emblem share codes.", false, false };
        return { "TAB", "SYSTEM SETTINGS", "Setup/Install wizard, Portable mode, Geometry threads, SPURS, folders & updates.", "", false, false };
    case ACT_HUB_SELECT_GAME:
        if (param == 1) {
            return { "BETA", "ARMORED CORE: VERDICT DAY",
                     "Setup or play Armored Core: Verdict Day (BLUS31194 v01.02) online or offline.",
                     "Verdict War World Mode, Free Battle, Co-op, UNACs & RPCS3 crossplay ready.", false, false };
        }
        return { "BETA", "ARMORED CORE V [BETA]",
                 "Open Armored Core V play modes: OveredV Online/World or Independent multi-save.",
                 "Supports RPCS3 crossplay, World Mode, and unlimited local save profiles.", false, false };
    case ACT_PREBOOT_SCREEN:
        if (param == 0) return { "NAV", "BACK TO GAMES", "Return to the main Overed game hub screen.", "", false, false };
        if (param == 1) return { "NAV", "PLAY MODES", "Choose World Mode, Free Battle, or Independent local saves.", "", false, false };
        if (param == 2) return { "NAV", "OPTIONS", "Configure Display, Controls, Aim/Reticle, Saves, Setup & System settings.", "", false, false };
        if (param == 3) return { "NAV", "NEWS & PATCH NOTES", "View live OveredLink server notices, 5 weekend bosses, and patch notes.", "", false, false };
        if (param == 4) return { "NAV", "FRIENDS & ONLINE HUB", "View your Overed account friends list, invites, and live server status.", "", false, false };
        if (param == 6) return { "NAV", "SETUP & GAME FILES", "Install disc/ISO, update 01.03, RPCS3 saves, PS3 firmware, or rebuild.", "", false, false };
        return { "NAV", "MANAGE SAVES", "Create, clone, backup (.zip), import RPCS3 saves, or share AC & Emblem codes.", "", false, false };
    case ACT_PLAY_OVERED:
        return { "PLAY", "PLAY WORLD MODE",
                 "Launch Armored Core V into World Mode (Conquest, Teams, Mercs, 5 Bosses).",
                 "Uses your isolated [WORLD] slot; Independent local saves are untouched.", false, false };
    case ACT_PLAY_FREE_BATTLE:
        return { "PLAY", "PLAY FREE BATTLE",
                 "Launch with your Overed account for Friends & RPCS3 crossplay (World OFF).",
                 "Uses a local Independent save slot without syncing to World Mode.", false, false };
    case ACT_OPEN_BACKUPS_MODAL:
        return { "ACTION", "BACKUPS & RESTORE",
                 "Restore .zip backups, pre-session World snapshots, trash, or pre-reset saves.",
                 "Always restores into a new Independent profile; never overwrites in place.", false, false };
    case ACT_RESTORE_BACKUP_ITEM:
        return { "ACTION", "RESTORE BACKUP",
                 "Restores this snapshot or archive as a brand-new Independent save profile.",
                 "Your existing World and Independent save slots remain untouched.", false, false };
    case ACT_BACKUPS_SCROLL:
        return { "ACTION", "SCROLL BACKUPS",
                 "Page through available local save backups and snapshots.", "", false, false };
    case ACT_TOGGLE_PAD_SWAP_UNLOCK:
        return { "ACCESSIBILITY", "ENABLE HARDWARE PAD SWAP",
                 "Opt-in raw physical-to-PS3 button swap (OFF by default).",
                 "For normal controller combat layouts, use ACV's in-game Options -> Key Assign.", false, true };
    case ACT_SETUP_BROWSE_DISC:
        return { "SETUP", "BROWSE GAME DISC FOLDER",
                 "Select your BLUS30516 Armored Core V folder containing PS3_GAME/.",
                 "Extensible layout ready for future disc regions.", false, false };
    case ACT_SETUP_BROWSE_ISO:
        return { "SETUP", "BROWSE DECRYPTED ISO",
                 "Select a decrypted Armored Core V (.dec.iso / .iso) disc image.",
                 "OveredV extracts PS3_GAME/ automatically into your data directory.", false, false };
    case ACT_SETUP_BROWSE_UPDATE:
        return { "SETUP", "BROWSE UPDATE 01.03",
                 "Select local BLUS30516 v01.03 .pkg, EBOOT.BIN, or decrypted EBOOT.elf.",
                 "Leave untouched to download and verify official v01.03 automatically.", false, false };
    case ACT_SETUP_BROWSE_RPCS3:
        return { "SETUP", "BROWSE RPCS3",
                 "Locate your RPCS3 executable or config directory for decryption & saves.",
                 "Optional if EBOOT.elf and firmware PRXs are already decrypted.", false, false };
    case ACT_SETUP_CYCLE_RPCS3_USER:
        return { "SETUP", "SELECT RPCS3 USER ID",
                 "Switch between detected RPCS3 dev_hdd0/home/<user> accounts.",
                 "Choose which RPCS3 user's ACV save to import.", false, true };
    case ACT_SETUP_IMPORT_RPCS3_NOW:
        return { "SETUP", "IMPORT RPCS3 SAVE NOW",
                 "Imports the selected RPCS3 save (GPROG + emblems) as a new named profile.",
                 "Never overwrites existing saves or silently skips when default exists.", false, false };
    case ACT_SETUP_BROWSE_FW:
        return { "SETUP", "BROWSE PS3 FIRMWARE",
                 "Select RPCS3 dev_flash/ or folder with libsre.sprx & libspurs_jq.sprx.",
                 "Install official PS3 firmware in RPCS3 first if not auto-detected.", false, false };
    case ACT_SETUP_RESCAN:
        return { "SETUP", "RE-SCAN FILES",
                 "Re-scan disc, Update 01.03, RPCS3, firmware, and compiler readiness.", "", false, false };
    case ACT_SETUP_START_BUILD:
        return { "SETUP", "BUILD GAME FILES",
                 "Lift & compile your local BLUS30516 v01.03 files into overedv_game.",
                 "Runs locally once; takes a few minutes depending on CPU cores.", false, false };
    case ACT_SETUP_CANCEL_BUILD:
        return { "SETUP", "CANCEL BUILD",
                 "Click twice to stop the running build and clean temporary extract dirs.", "", true, false };
    case ACT_SETUP_LOG_SCROLL:
        return { "SETUP", "SCROLL BUILD LOG",
                 "Scroll up or down through the live recompiler output log.", "", false, false };
    case ACT_SETUP_COPY_LOG:
        return { "SETUP", "COPY BUILD LOG",
                 "Copy the setup error and recent build log to the system clipboard.", "", false, false };
    case ACT_SETUP_OPEN_LOG:
        return { "SETUP", "OPEN BUILD.LOG",
                 "Open the full setup/build.log file in your desktop text viewer.", "", false, false };
    case ACT_SETUP_GOTO_OVERED:
        return { "PLAY", "LOG INTO OVEREDV",
                 "Continue to Play Modes and sign into your Overed account for World Mode.", "", false, false };
    case ACT_SETUP_GOTO_INDEP:
        return { "PLAY", "LAUNCH INDEPENDENT",
                 "Continue to Independent Mode (multiple local saves, no login required).", "", false, false };
    case ACT_SETUP_CHANGE_DATA_DIR:
        return { "SETUP", "CHANGE INSTALL / DATA FOLDER",
                 "Pick an alternate drive or directory (e.g. D:\\Games\\OveredV or SD card).",
                 "Saves a persistent path pointer; overrides default OS data folder.", false, false };
    case ACT_OPEN_MAINTENANCE_MODAL:
        return { "ACTION", "MAINTENANCE, STORAGE & UNINSTALL",
                 "Clear shader cache, reclaim build space, move data folder, export logs, or uninstall.",
                 "Safe built-in tools with pre-uninstall save preservation and .zip backups.", false, false };
    case ACT_MAINT_CLEAR_SHADER_CACHE:
        return { "ACTION", "CLEAR SHADER / PIPELINE CACHE",
                 "Removes cached D3D12/Vulkan PSO files so shaders rebuild cleanly on next launch.",
                 "Helpful after GPU driver updates; saves and game files are untouched.", false, false };
    case ACT_MAINT_RECLAIM_SCRATCH:
        return { "ACTION", "RECLAIM BUILD SCRATCH SPACE",
                 "Deletes intermediate lifted .cpp/.obj build files after overedv_game is linked.",
                 "Preserves game module, runtime EBOOT/PRX images, and all save profiles.", false, false };
    case ACT_MAINT_CLEAN_REBUILD:
        return { "DANGER", "FORCE CLEAN REBUILD",
                 "Click twice to wipe compiled game module & build stamps, then re-open Setup.",
                 "All save profiles, configs, and downloaded tools remain untouched.", true, false };
    case ACT_MAINT_MOVE_DATA_DIR:
        return { "RESTART", "MOVE DATA FOLDER",
                 "Copy OveredV data (saves, game module, caches) to an empty folder on another drive.",
                 "Updates install path pointer; original folder is kept as backup until you remove it.", true, false };
    case ACT_MAINT_RESET_DATA_DIR:
        return { "RESTART", "RESET TO DEFAULT DATA FOLDER",
                 "Clears the custom install folder override and returns to the standard OS location.",
                 "Takes effect on next launch; files in the custom folder are not deleted.", true, false };
    case ACT_EXPORT_SUPPORT_ZIP:
        return { "ACTION", "EXPORT SUPPORT BUNDLE (.ZIP)",
                 "Creates a privacy-scrubbed .zip with summary, overedv.log, build.log & config.",
                 "Never includes rpcn_account.ini, passwords, tokens, or save files.", false, false };
    case ACT_MAINT_TOGGLE_UNINSTALL_SAVES:
        return { "OPTION", "UNINSTALL: KEEP SAVES",
                 "When YES (recommended), preserves gamedata/savedata and gamedata/profiles.",
                 "Set to NO only if you want uninstall to delete all local save profiles.", false, true };
    case ACT_MAINT_TOGGLE_UNINSTALL_BACKUP:
        return { "OPTION", "UNINSTALL: EXPORT SAVE BACKUP .ZIP",
                 "Saves a timestamped backup .zip of all profiles before removing anything.",
                 "If the backup fails, uninstall aborts safely without deleting any files.", false, true };
    case ACT_MAINT_UNINSTALL_RUN:
        return { "DANGER", "UNINSTALL OVEREDV DATA",
                 "Click twice to remove OveredV build files, tools, caches, and config safely.",
                 "Never deletes unrelated files in custom/portable folders.", true, false };
    case ACT_CYCLE_WINDOW_RES:
        return { "LIVE", "WINDOWED RESOLUTION",
                 "Sets the Windowed-mode size (720p, 900p, 1080p, or 1440p) cleanly.",
                 "Independent from Internal Resolution; ignored while Borderless/Fullscreen.", false, true };
    case ACT_CYCLE_GPU_ADAPTER:
        return { in_game ? "RESTART" : "NEXT LAUNCH", "GPU ADAPTER",
                 "Choose Auto (discrete default) or pin a specific detected GPU adapter.",
                 "Useful on dual-GPU laptops; takes effect on the next launch.", true, true };
    case ACT_CYCLE_UI_SCALE:
        return { "LIVE", "UI TEXT SCALE",
                 "Scales Hub and Overlay text readability (90%, 100%, 115%, or 125%).",
                 "Helpful on Steam Deck, handhelds, and living-room 4K TVs.", false, true };
    case ACT_CYCLE_MASTER_VOLUME:
        return { "LIVE", "MASTER VOLUME",
                 "Adjusts OveredV host output volume (0% to 100%) without touching mixer pacing.",
                 "Takes effect immediately on both Linux (SDL2) and Windows (WASAPI).", false, true };
    case ACT_CYCLE_AUDIO_DEVICE:
        return { "LIVE", "AUDIO OUTPUT DEVICE",
                 "Selects System Default or switches live to a specific speaker/headset output.",
                 "Falls back cleanly to System Default if the selected device is unplugged.", false, true };
    case ACT_CYCLE_PREFERRED_CONTROLLER:
        return { "LIVE", "PREFERRED CONTROLLER",
                 "Pins which connected gamepad owns Player 1 (or Auto for first detected).",
                 "Prevents flight sticks, pedals, or wheels from stealing Player 1.", false, true };
    case ACT_TOGGLE_RUMBLE:
        return { "LIVE", "CONTROLLER RUMBLE",
                 "Enables or disables controller vibration motors immediately.",
                 "Applies across XInput, DualShock/DualSense HID, and SDL2 controllers.", false, true };
    case ACT_CYCLE_STICK_DEADZONE:
        return { "LIVE", "ANALOG STICK DEADZONE",
                 "Sets radial controller stick deadzone (5% to 40%, default 15%).",
                 "Increase if your controller has slight stick drift at rest.", false, true };
    case ACT_NET_SELF_TEST:
        return { "ACTION", "TEST OVEREDLINK CONNECTION",
                 "Checks OveredLink API HTTPS/TLS latency, RPCN TCP :31313, and UDP :36100.",
                 "Use to verify firewall, router, or VPN reachability before launching.", false, false };
    case ACT_MAINT_VERIFY_INSTALL:
        return { "ACTION", "INSPECT BUILD & CACHE HEALTH",
                 "Checks ACV & ACVD module ABI, spu_schema, PRX images, disc/update & PSO cache.",
                 "Reports stale schemas, interrupted builds, or corrupt cache files safely.", false, false };
    case ACT_MAINT_VERIFY_REPAIR:
        return { "ACTION", "VERIFY & REPAIR",
                 "Purges corrupt/stale PSO shader caches and cleans interrupted or stale builds.",
                 "Preserves all save profiles, World backups, EBOOTs, and firmware PRX images.", false, false };
    case ACT_MAINT_INSTALL_SHORTCUTS:
        return { "ACTION", "CREATE OS SHORTCUTS",
                 "Creates Applications / Start Menu shortcuts (includes a Safe Mode entry).",
                 "Right-click (Linux) or Start Menu (Windows) lets you boot --safe-mode anytime.", false, false };
    case ACT_MAINT_REMOVE_SHORTCUTS:
        return { "ACTION", "REMOVE OS SHORTCUTS",
                 "Deletes OveredV Applications / Start Menu and Desktop shortcuts cleanly.",
                 "Does not touch your game data or save profiles.", false, false };
    case ACT_MAINT_EXPORT_SETTINGS:
        return { "ACTION", "EXPORT SETTINGS & SCHEMES",
                 "Saves a sanitized .ini copy of display, audio, and custom control schemes.",
                 "Automatically strips RPCN credentials, callsigns, and World bindings.", false, false };
    case ACT_MAINT_IMPORT_SETTINGS:
        return { "ACTION", "IMPORT SETTINGS & SCHEMES",
                 "Loads display, audio, and control schemes from a previously exported .ini.",
                 "Preserves your active save profile and World bindings; saves a .bak backup.", false, false };
    case ACT_MAINT_RESET_ALL_SETTINGS:
        return { "DANGER", "RESET ALL SETTINGS",
                 "Click twice to restore all Display, Audio, Controls & System defaults.",
                 "Your save profiles, World bindings, and RPCN account login are preserved.", true, false };
    case ACT_MAINT_ROLLBACK_UPDATE:
        return { "DANGER", "ROLLBACK PREVIOUS UPDATE",
                 "Click twice to restore the previous OveredV binary backup (.old / rollback).",
                 "Restart OveredV afterward to boot the restored version.", true, false };
    case ACT_DISPLAY_REVERT_KEEP:
        return { "ACTION", "KEEP DISPLAY CHANGES",
                 "Confirms the new monitor or Exclusive Fullscreen mode and stops the timer.",
                 "", false, false };
    case ACT_DISPLAY_REVERT_NOW:
        return { "ACTION", "REVERT DISPLAY CHANGES",
                 "Immediately restores your previous working display mode and monitor.",
                 "", false, false };
    case ACT_SKIP_SHADER_PREWORK:
        return { "ACTION", "SKIP SHADER PRECOMPILATION",
                 "Proceeds into the game immediately; remaining shaders compile on demand.",
                 "Completed shaders stay saved in your cache for future launches.", false, false };
    case ACT_PLAY_INDEP_SAVE:
        return { "PLAY", "PLAY THIS SAVE",
                 "Launch immediately with this save (no account login required).",
                 "Independent & Offline saves never sync to or overwrite your Overed World save.", false, false };
    case ACT_PLAY_ACVD_SINGLEPLAYER:
        return { "PLAY", "PLAY ARMORED CORE: VERDICT DAY",
                 "Launch Armored Core: Verdict Day (BLUS31194 v01.02) in the selected mode.",
                 "Saves stay isolated under acvd/gamedata/savedata (ACV untouched).", false, false };
    case ACT_CYCLE_UNAC_SLOT:
        return { "UNAC", "SELECT UNAC SLOT (1 - 9)",
                 "Choose which Verdict Day UNAC slot (AI000.DAT - AI008.DAT) to export or import.",
                 "Cycles across all 9 UNAC slots in the selected Verdict Day profile.", false, true };
    case ACT_COPY_UNAC_CODE:
        return { "UNAC", "COPY UNAC SHARE CODE (OVUN1-)",
                 "Exports the selected Verdict Day UNAC (assembly, paint & AI chip tree) to clipboard.",
                 "Share OVUN1-... codes with friends or back up tuned UNACs in plain text.", false, false };
    case ACT_COPY_UNAC_CHIPS_CODE:
        return { "UNAC", "COPY UNAC AI CHIPS (OVUC1-)",
                 "Exports only the selected UNAC's AI behavior chips and operation tree to clipboard.",
                 "Share OVUC1-... logic without overwriting another UNAC's AC frame, weapons, or paint.", false, false };
    case ACT_PASTE_UNAC_CODE:
        return { "UNAC", "PASTE UNAC / AI CHIPS",
                 "Imports OVUN1- (full UNAC), OVUC1- (AI chips only), or OVAC2- (AC frame) into this slot.",
                 "Automatically saves an AI00X.DAT.bak backup before overwriting.", false, false };
    case ACT_IMPORT_ACV_TO_ACVD:
        return { "TRANSFER", "MOUNT ACV SAVE -> VERDICT DAY (READ-ONLY)",
                 "Mounts your Armored Core V save (BLUS30516*) read-only for ACVD Transfer Data.",
                 "Never copies or modifies BLUS30516* or existing BLUS31194* files.", false, false };
    case ACT_CYCLE_INDEP_NET:
        return { "MODE", "INDEPENDENT NETWORK MODE",
                 "Switch between Official Relay (no login), Offline (zero network), or Custom/LAN.",
                 "All three modes let you freely switch between unlimited local save slots.", false, true };
    case ACT_RPCN_LOGOUT:
        return { "ACTION", "LOG OUT OF OVEREDV",
                 "Signs out of the current OveredLink account so you can sign in with another.",
                 "Your local save files are never deleted when logging out.", false, false };
    case ACT_RUN_SETUP_WIZARD:
        return { "ACTION", "SETUP & INSTALL MANAGER",
                 "Opens the OveredV Setup screen (ISO install, 01.03 update, RPCS3 & PS3 firmware).",
                 "Use anytime to reinstall, switch disc files, or import RPCS3 data.", true, false };
    case ACT_IMPORT_RPCS3_SAVE:
        return { "ACTION", "IMPORT RPCS3 SAVE",
                 "Imports your existing ACV save (GPROG + PAINT emblems) from RPCS3 as a new slot.",
                 "Creates an isolated profile and never overwrites your existing OveredV saves.", false, false };
    case ACT_INDEP_SCROLL:
        return { "ACTION", "SCROLL SAVE SLOTS",
                 "Scroll through your local save slots (mouse wheel and D-pad also scroll directly).",
                 "", false, false };
    case ACT_OPEN_RPCN_AUTH:
        if (param == 1) {
            return { "ACCOUNT", "CREATE OVEREDLINK ACCOUNT",
                     "Register a free OveredLink account for World Mode, Friends & RPCS3 crossplay.",
                     "Your Independent saves remain separate and require no account.", false, false };
        }
        if (param == 2) {
            return { "ACCOUNT", "RECOVER ACCOUNT PASSWORD",
                     "Reset your OveredLink password using your registered email address.",
                     "", false, false };
        }
        return { "ACCOUNT", "SIGN IN TO OVEREDV",
                 "Open the OveredLink Sign In / Account dialog (World Mode, Friends & Crossplay).",
                 "Automatically switches your connection mode to OVERED.", false, false };
    case ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN:
    case ACT_SAVE_FORCE_UPLOAD_WORLD:
        return { "DANGER", "FORCE UPLOAD LOCAL SAVE -> WORLD",
                 "Wipes your server World record (Au, grown weapon stats, team) and uploads a copy.",
                 "Creates an automatic server backup first; your local source save is never altered.", true, false };
    case ACT_MODAL_WORLD_FORCE_UPLOAD_RUN:
        return { "DANGER", "CONFIRM SERVER WIPE & UPLOAD",
                 "Authenticates with OveredLink, clears server World data, and uploads your local copy.",
                 "Server-side grown/tuned weapon stats and team progress will be replaced.", true, false };
    case ACT_OPEN_SERVER_BOOKMARKS:
        return { "SERVERS", "COMMUNITY SERVER BOOKMARKS & BROWSER",
                 "Browse saved self-hosted OveredLink servers with live ping, pilots, and World Mode.",
                 "Save custom server profiles (host, ports, RSA PublicKey.pem) and switch in 1 click.", false, false };
    case ACT_SELECT_SERVER_BOOKMARK:
        return { "1-CLICK", "SWITCH TO SAVED SERVER PROFILE",
                 "Switches Custom/LAN host, ports, protocol, and isolated World RSA public key.",
                 "Never leaks credentials or pinned World Mode keys across different servers.", false, false };
    case ACT_SAVE_SERVER_BOOKMARK:
        return { "ACTION", "SAVE CURRENT SERVER AS BOOKMARK",
                 "Saves the current Custom/LAN host, ports, protocol, and World RSA key as a profile.",
                 "Re-saving an existing name updates that server bookmark in place.", false, false };
    case ACT_DELETE_SERVER_BOOKMARK:
        return { "ACTION", "DELETE SERVER BOOKMARK",
                 "Removes this saved community server profile from your bookmark list.",
                 "Your save files and other server bookmarks remain untouched.", false, false };
    case ACT_REFRESH_SERVER_BOOKMARKS:
        return { "LIVE", "REFRESH LIVE SERVER STATUS",
                 "Probes live ping (ms), online pilot count, and World Mode status before launching.",
                 "Runs asynchronously in the background without stalling the launcher UI.", false, false };
    case ACT_SERVER_BOOKMARKS_SCROLL:
        return { "ACTION", "SCROLL SERVER BOOKMARKS",
                 "Scroll through your saved self-hosted community server bookmarks.",
                 "", false, false };
    case ACT_OPEN_VFS_MODS_MODAL:
        return { "MODS", "SANDBOXED VFS MOD LOADER",
                 "Manage layered mods/<pack>/ asset and regulation overrides without touching base game files.",
                 "Automatically unmounted and locked out whenever connected to OVERED or Public Relay.", false, false };
    case ACT_TOGGLE_VFS_MODS:
        return { "NEXT LAUNCH", "TOGGLE SANDBOXED VFS MOD LOADER",
                 "Mounts enabled mods/<pack>/ folders read-only in Offline and Custom/LAN modes.",
                 "Hard-disabled on OVERED matchmaking & World Mode to protect competitive parity.", false, false };
    case ACT_TOGGLE_VFS_MOD_PACK:
        return { "NEXT LAUNCH", "TOGGLE MOD PACK",
                 "Enables or disables this mod pack in your layered Offline / Custom-LAN load order.",
                 "Base PS3_GAME and 01.03/01.02 update files remain unmodified on disk.", false, false };
    case ACT_MOVE_VFS_MOD_PACK_UP:
        return { "PRIORITY", "RAISE MOD PACK PRIORITY",
                 "Moves this enabled mod pack higher in the VFS overlay stack (#1 wins conflicts).",
                 "", false, false };
    case ACT_MOVE_VFS_MOD_PACK_DOWN:
        return { "PRIORITY", "LOWER MOD PACK PRIORITY",
                 "Moves this enabled mod pack lower in the VFS overlay stack.",
                 "", false, false };
    case ACT_RESCAN_VFS_MODS:
        return { "ACTION", "RESCAN MODS FOLDER",
                 "Scans your active title's mods/ folder for newly added or updated mod packs.",
                 "", false, false };
    case ACT_VFS_MODS_SCROLL:
        return { "ACTION", "SCROLL MOD PACKS",
                 "Scroll through discovered mod packs in your active title's mods/ directory.",
                 "", false, false };
    case ACT_CYCLE_UI_LANGUAGE:
        return { "LIVE", "UI LANGUAGE",
                 "Switches Overed Hub, Setup Wizard, tooltips, and in-game overlay language live.",
                 "INI keys, CLI flags, and diagnostic logs remain locale-invariant English.", false, false };
    case ACT_OPEN_DUAL_AUDIO_MODAL:
        return { "AUDIO / TEXT", "VOICE DUBBING & SUBTITLES (VFS)",
                 "Mix voice dubbing (English/Japanese) and in-game subtitle FMGs across installed regional discs.",
                 "Automatically falls back to native disc audio or text if secondary SKU files are absent.", false, false };
    case ACT_CYCLE_VOICE_LANG:
        return { "NEXT LAUNCH", "IN-GAME VOICE DUBBING",
                 "Selects spoken voice and cutscene audio: Auto (Disc Default), English, or Japanese.",
                 "Cross-region voice dubbing mounts FEV1/FSB4 banks from your secondary regional PS3 disc.", true, true };
    case ACT_CYCLE_TEXT_LANG:
        return { "NEXT LAUNCH", "IN-GAME TEXT & SUBTITLES",
                 "Routes in-game menu, part, and Story subtitle FMGs + CJK/Hangul fonts on next launch.",
                 "Supports Auto, English, Japanese, Traditional Chinese, Korean, French, Spanish, German & Italian.", true, true };
    case ACT_EDIT_SECONDARY_DISC:
        return { "ACTION", "SET SECONDARY REGIONAL DISC PATH",
                 "Point to a second regional PS3 dump (e.g. JP BLJM60378 / BLJM61014) for dual-audio VFS routing.",
                 "Validates PARAM.SFO title ID and FEV1/FSB4 voice headers; base files are never modified.", false, false };
    case ACT_CLEAR_SECONDARY_DISC:
        return { "ACTION", "CLEAR SECONDARY DISC PATH",
                 "Clears the secondary regional disc path for the active title and uses primary disc audio.",
                 "", false, false };
    default:
        return {};
    }
}

} // namespace acv
