#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <map>
#include <string>
#include <vector>

#include "acv_input.h"

namespace acv {

struct ActivePathsInfo {
    std::string data_dir, app_dir, savedata_dir, profiles_dir, config_dir;
    std::string log_path, prev_log_path, shader_cache_dir, portable_mode;
    bool is_portable = false;
    bool is_custom_data_dir = false;
    bool portable_txt_present = false;
    bool portable_dir_writable = false;
    bool portable_fallback = false;
    bool custom_dir_fallback = false;
};

// Pure inputs allow deterministic permission/fallback tests on every platform.
struct DataDirInputs {
    std::string env_override, app_dir, standard_dir, appimage_home_dir, custom_override_dir;
    bool portable_cli = false, portable_txt = false, legacy_sibling = false;
    bool portable_target_writable = true;
    bool custom_target_writable = true;
};
inline ActivePathsInfo resolve_data_dir_precedence(const DataDirInputs& in) {
    ActivePathsInfo out;
    out.app_dir = in.app_dir;
    out.portable_txt_present = in.portable_txt;
    out.portable_dir_writable = in.portable_target_writable;
    out.data_dir = in.standard_dir;
    out.portable_mode = "standard";
    if (!in.env_override.empty()) { out.data_dir = in.env_override; return out; }
    if (in.portable_cli) { out.data_dir = in.app_dir; out.portable_mode = "cli"; }
    else if (in.portable_txt) { out.data_dir = in.app_dir; out.portable_mode = "portable_txt"; }
    else if (!in.appimage_home_dir.empty()) { out.data_dir = in.appimage_home_dir; out.portable_mode = "appimage_home"; }
    else if (in.legacy_sibling) { out.data_dir = in.app_dir; out.portable_mode = "legacy_sibling"; }
    else if (!in.custom_override_dir.empty()) {
        if (in.custom_target_writable) {
            out.data_dir = in.custom_override_dir;
            out.portable_mode = "custom";
            out.is_custom_data_dir = true;
        } else {
            out.data_dir = in.standard_dir;
            out.portable_mode = "standard";
            out.custom_dir_fallback = true;
        }
        return out;
    }
    out.is_portable = out.portable_mode != "standard";
    if (out.is_portable && !in.portable_target_writable) {
        out.data_dir = in.standard_dir; out.portable_mode = "standard";
        out.is_portable = false; out.portable_fallback = true;
    }
    return out;
}
bool is_directory_writable_probe(const std::string& dir);
bool set_portable_mode_sentinel(const std::string& app_dir, bool enable, std::string* err = nullptr);
struct LauncherConfig;
ActivePathsInfo resolve_active_paths(const LauncherConfig& cfg);

enum class NetMode : int {
    Offline     = 0,
    Overed      = 1, // OveredV RPCN server (v.overed.link:31313, TLS, accounts, ranked, RPCS3 crossplay)
    Independent = 2, // OveredV Independent no-account forced-relay server (v.overed.link:36100)
    Custom      = 3, // Self-hosted or LAN custom host:port (RPCN or PSNR)
};

enum class ServerProtocol : int {
    Rpcn = 0, // RPCN v34 TLS + UDP 3657 signaling
    Psnr = 1, // PSNR forced-relay (no account)
};

struct ActiveServerEndpoint {
    NetMode        mode = NetMode::Offline;
    ServerProtocol protocol = ServerProtocol::Psnr;
    std::string    mode_tag;       // "OFFLINE", "OVERED", "INDEPENDENT", "CUSTOM"
    std::string    host;
    int            port = 0;
    bool           insecure_tls = false;
};

enum class MouseAimMode : int {
    ChaseReticle = 0, // Turn-target cursor that pulls the AC reticle smoothly + auto-centers
    DirectStick  = 1, // Fixed low-latency velocity-to-stick (no floating cursor)
};

enum class ButtonGlyphMode : int {
    Auto        = 0, // Dynamically switch between KB+M and controller icons on input
    Kbm         = 1, // Force Keyboard & Mouse button prompts
    PlayStation = 2, // Force original PlayStation button prompts
    Xbox360     = 3, // Force Xbox 360 button prompts
    SteamDeck   = 4, // Force Steam Deck button prompts
};

enum class VirtualKeyboardMode : int {
    Auto     = 0, // Open virtual key grid only when navigating with gamepad (or KB+M disabled)
    AlwaysOn = 1, // Always open virtual key grid in modals and in-game OSK
    Off      = 2, // Never auto-open virtual key grid (manual KEYS toggle still available)
};

enum class ReticleColor : int {
    Cyan   = 0,
    Blue   = 1,
    Green  = 2,
    Orange = 3,
    White  = 4,
};

enum class ReticleStyle : int {
    FcsBox    = 0, // Subtle HUD-themed FCS lock square (approximates pull without pinpoint aim)
    Crosshair = 1, // Classic translucent '+' chase crosshair + tether dots
    Off       = 2, // Hidden (no OveredV mouse aim reticle)
};

enum class OverlayPadShortcut : int {
    HoldStartSelect = 0, // Hold Start+Select (0.4s) — default, zero conflict with Scan/Glide
    Off             = 1, // Disabled on gamepad (Keyboard ESC / F1 only)
    HoldL3R3        = 2, // Hold L3+R3 (0.4s)
    TapL3R3         = 3, // Legacy instant L3+R3 tap
};

struct SaveProfileInfo {
    std::string id;            // "default" or sanitized directory name under <gamedata>/profiles/
    std::string display_name;  // Pilot Name (from GPROG.DAT) or "Default" / id
    std::string pilot_name;    // In-game Pilot Name decoded from GPROG.DAT (0x27728), empty if none
    std::string path;          // Full path passed to PS3_SAVEDATA_ROOT
    bool        is_default = false;
    bool        has_save = false;
    std::string world_account; // Validated bound callsign; empty for legacy markers.
    std::string world_host;    // Lowercase bound World host; empty for legacy markers.
    std::string world_title;   // "acv" or "acvd" (empty for legacy ACV markers).
    bool        world_synced = false; // True if profile has joined World Mode (marker or world_backups/)
    bool        gprog_world_bound = false; // True if GPROG.DAT sync_ts (0x1D028) != 0
    uint32_t    money_au = 0;         // Effective Au shown in UI (online block for bound World saves, else offline)
    float       playtime_sec = 0.0f;  // Effective playtime seconds shown in UI
    std::string online_pilot_name;    // Online pilot name decoded from GPROG.DAT (0x074B0)
    uint32_t    online_money_au = 0;  // Online Au from GPROG.DAT (0x074F0)
    float       online_playtime_sec = 0.0f; // Online playtime seconds from GPROG.DAT (0x074F8)
    uint32_t    file_count = 0;
    uint64_t    total_bytes = 0;
    std::time_t mtime = 0;
    std::string mtime_str;     // "YYYY-MM-DD HH:MM" or "Empty"
};

struct ServerPreset {
    std::string name;
    NetMode     mode = NetMode::Offline;
    std::string host;
    int         port = 0;
    std::string note;
    bool        builtin = false;
};

struct CustomServerBookmark {
    std::string    id;                 // sanitized slug ("lan_dojo", "eu_community", ...)
    std::string    name;               // human display name (<= 28 printable ASCII chars)
    std::string    host = "127.0.0.1";
    int            port = 36100;
    ServerProtocol proto = ServerProtocol::Psnr;
    bool           insecure_tls = false;
    bool           world_mode = false;
    std::string    world_host = "127.0.0.1";
    int            world_port = 50017;
    std::string    world_pubkey_path;  // pinned RSA PublicKey.pem path (strictly isolated; never "builtin:*")
    int            status_port = 0;    // optional HTTP/HTTPS /api/world/status port override (0 = auto)
};

struct LauncherConfig {
    // Resolved paths (derived from PS3_SAVEDATA_ROOT / exe dir at init)
    std::string gamedata_root;
    std::string default_savedata_dir;
    std::string profiles_root;
    std::string ini_path;
    std::string rpcn_ini_path;

    // Dual-title save scope (ACV vs ACVD; shared acv_launcher.ini)
    bool        save_title_is_acvd = false;
    std::string acv_gamedata_root;
    std::string acv_default_savedata_dir;
    std::string acv_profiles_root;
    std::string acv_active_profile = "default";
    std::string acvd_active_profile = "default";
    // Selected ACV profile ID to expose read-only via PS3_SAVEDATA_IMPORT_ROOT when launching ACVD.
    // "" = auto (follow acv_active_profile, falling back to first valid ACV save), "none" = disable.
    std::string acvd_carryover_profile;

    // Active selections (persisted in acv_launcher.ini)
    std::string    active_profile = "default";
    int            active_server_idx = 0; // 0=Offline, 1=OVERED, 2=INDEPENDENT, 3=CUSTOM/LAN
    std::string    custom_server_host = "127.0.0.1";
    int            custom_server_port = 36100;
    ServerProtocol custom_server_proto = ServerProtocol::Psnr;
    bool           custom_insecure_tls = false;
    int            custom_status_port = 0; // optional /api/world/status port override (0 = auto)
    std::string    active_custom_bookmark; // active saved bookmark slug (if matching)
    std::vector<CustomServerBookmark> custom_server_bookmarks; // up to 16 named custom server profiles
    int            p2p_port = 3658;
    std::string    online_id = "PS3Player";

    // Opt-in Experimental ACVSV World Mode (default OFF; auto-backs up GPROG.DAT before connecting).
    bool           world_mode = false;
    std::string    world_server_host = "127.0.0.1";
    int            world_server_port = 50017;
    std::string    world_pubkey_path;
    bool           user_world_override = false; // runtime-only: preserve explicit ACV_WORLD_SERVER env var
    // Explicit account@host -> profile_id binding persisted in acv_launcher.ini (S4) so restored
    // World backup profiles are never silently shadowed by "default".
    std::map<std::string, std::string> world_profile_bindings;

    // Private RPCN account credentials (persisted separately in chmod-0600 rpcn_account.ini,
    // NEVER written to acv_launcher.ini, logged, or exported via OS process environment).
    std::string    rpcn_username;
    std::string    rpcn_password;
    std::string    rpcn_email;
    std::string    rpcn_token;
    std::string    rpcn_cred_host = "v.overed.link"; // server host these credentials belong to
    bool           rpcn_verified = false;            // true after sign-in succeeded on rpcn_cred_host
    bool           rpcn_env_creds = false;           // runtime-only: credentials came from CLI env (never persist to disk)

    // Display & runtime settings
    int         rsx_scale = 100;         // 100 (720p), 150 (1080p), 200 (1440p), 300 (4K)
    int         rsx_aa = 0;              // 0=OFF, 1=FXAA, 2=SMAA
    int         rsx_outfilter = 0;       // 0=Bilinear, 1=Sharp (Bicubic), 2=FSR 1.0, 3=CAS
    int         rsx_aniso = 0;           // 0=Auto, 4=4x, 8=8x, 16=16x
    int         aspect_mode = 0;         // 0=Auto(Window), 1=16:9, 2=16:10(Deck), 3=21:9, 4=32:9
    int         fov_offset = 0;          // -10..+25 degrees (step 5, 0=Vanilla)
    bool        borderless = false;      // legacy mirror of window_mode != 0 (see config_window_mode)
    int         window_mode = 0;         // 0=Windowed, 1=Borderless, 2=Fullscreen (exclusive)
    int         window_res = 0;          // 0=Auto (1280x720), 1=1600x900, 2=1920x1080, 3=2560x1440
    int         display_index = -1;      // -1=Auto (primary), 0..15=specific monitor
    std::string gpu_adapter;             // "" = Auto (discrete default), else DXGI/Vulkan adapter name/index
    int         ui_scale = 100;          // 90, 100, 115, 125 percent Hub/Overlay UI scale
    std::string ui_language = "en";      // "en" or "zh-CN" (host UI & overlay localization; INI/logs stay English)
    int         vsync = 1;               // 0=Off, 1=On
    int         graphics_preset = 3;     // 0=Steam Deck, 1=Balanced, 2=High, 3=Custom (config_init picks Deck/Balanced)
    int         shadow_scale = 100;      // shadow atlas resolution percent: 50, 100, 200
    int         mip_bias = 0;            // texture LOD bias in hundredths: -100..+100 step 25 (+ = blurrier)
    int         perf_overlay = 0;        // 0=Off, 1=FPS, 2=Compact, 3=Detailed
    bool        fps_60 = false;          // 60+ FPS gameplay mode (togglable; dynamic-dt physics parity active)
    bool        fps_90 = false;          // 90 FPS gameplay mode (offline + online max, requires fps_60)
    bool        fps_120 = false;         // 120 FPS gameplay mode (offline singleplayer only, requires fps_60)
    int         master_volume = 100;     // 0..100 percent live host master volume
    std::string audio_device;            // "" = System Default, else SDL2/WASAPI device name
    int         audio_lag_blocks = 2;    // 1..4
    bool        mute_unfocused = false;  // Mute audio when game window loses focus
    std::string preferred_controller;    // "" = Auto, else PAD_CONTROLLER token ("controller1".."playstation4")
    bool        rumble_enabled = true;   // Live gamepad vibration toggle (PAD_RUMBLE)
    int         stick_deadzone = 15;     // 5..40 percent live analog stick radial deadzone
    bool        safe_mode_active = false; // runtime-only: --safe-mode / OVEREDV_SAFE_MODE=1 session active
    int         spurs_boost = 4;         // 0 or 4
    int         geometry_threads = -1;   // host threads for geometry jobs: -1 auto, 0 off, 1..8
    bool        user_jq_native_override = false; // runtime-only: preserve explicit ACV_JQ_NATIVE env var
    bool        skip_menu_on_boot = false;
    bool        skip_boot_nags = true;   // skip 3 offline PSN boot pop-ups straight to FromSoft logo
    bool        check_updates = true;    // non-blocking GitHub releases/latest update notice
    int         scan_tint = 0;           // 0=Vanilla, 1=Subtle (35%), 2=Clean (Neutral), 3=Monochrome (UAV)
    int         screen_distortion = 0;   // 0=Vanilla, 1=Reduced (35%), 2=Off
    int         performance_mode = 0;    // 0=Off (Vanilla), 1=Balanced, 2=Max (live Dantelion2 draw budgeting)
    int         detail_level = 0;        // 0=Vanilla, 1=High (LOD0 + 1.5x CSM), 2=Max (LOD0 + 2.0x CSM)
    bool        discord_rpc = true;      // optional local Discord IPC Rich Presence (silent no-op if absent)
    bool        share_map_region = true; // opt-in coarse regional dot on live server tactical map
    bool        vfs_mods_enabled = false; // opt-in sandboxed VFS mods/ loader (Offline & Custom/LAN only; locked out on OVERED)
    std::vector<std::string> enabled_mods_acv;  // ordered ACV mod pack directory names under <data_dir>/mods/
    std::vector<std::string> enabled_mods_acvd; // ordered ACVD mod pack directory names under <data_dir>/acvd/mods/
    std::string acv_voice_language = "auto";    // "auto", "en", "jp" (#66 per-title voice dubbing selector)
    std::string acv_text_language = "auto";     // "auto", "en", "jp", "cn", "kr", "fr", "sp", "ge", "it" (#66)
    std::string acv_secondary_disc_path;        // optional secondary regional PS3_GAME/disc root for ACV cross-SKU voice/FMG
    std::string acvd_voice_language = "auto";   // "auto", "en", "jp" (#66 per-title voice dubbing selector)
    std::string acvd_text_language = "auto";    // "auto", "en", "jp", "cn", "kr", "fr", "sp", "ge", "it" (#66)
    std::string acvd_secondary_disc_path;       // optional secondary regional PS3_GAME/disc root for ACVD cross-SKU voice/FMG
    bool        user_vfs_lang_override = false; // runtime-only: preserve explicit PS3_VFS_VOICE_ROOT / PS3_VFS_TEXT_LANG env vars
    bool        online_without_psnr = false; // runtime-only: preserve PS3_NET_ONLINE=1 without PSNR_SERVER
    bool        competitive_rules_locked = false; // runtime-only: active server/room competitive ruleset lock
    uint8_t     competitive_fps_mask = 0; // runtime-only: 0=any online tier (30/60/90), else OVCP bitmask (0x01=30,0x02=60,0x04=90)
    uint8_t     competitive_rule_flags = 0; // runtime-only: 0=lock all (FOV/Scan/Reticle), else explicit OVCP rule_flags
    bool        user_rsx_aspect_override = false; // runtime-only: preserve explicit RSX_ASPECT env var

    // Keyboard, mouse & gyro controls (persisted in acv_launcher.ini)
    bool         kbm_enabled = true;      // apply ACV KB+M PAD_KEYS preset (unless user passed PAD_KEYS)
    int          kbm_preset = 0;          // 0=Type-A (Classic), 1=AC6 Modern, 2=IJKL Left-Handed (synced with active scheme)
    std::string  pad_keys_custom;         // synced with active scheme's KB+M overrides (comma-separated)
    std::string  active_control_scheme = "builtin:classic"; // active scheme id ("builtin:*" or custom slug)
    std::vector<ControlScheme> control_schemes;             // 3 built-in presets + up to 16 custom schemes
    bool         mouse_look = true;       // relative mouse -> right analog stick (click or F2 to capture)
    MouseAimMode mouse_aim_mode = MouseAimMode::ChaseReticle;
    ReticleStyle reticle_style = ReticleStyle::FcsBox;
    ReticleColor reticle_color = ReticleColor::Cyan;
    int          reticle_opacity = 65;    // 0 (OFF) or 25..100 percent HUD mouse aim reticle opacity
    int          chase_elasticity = 100;  // 25..200 percent Chase Reticle pull band / leash elasticity
    int          mouse_deadzone = 30;     // 15..45 percent right-stick inner deadzone compensation
    int          mouse_gamma = 62;        // 40..100 (0.40..1.00) aim response curve exponent
    bool         mouse_menus = true;      // Tier-1 hover/click/scroll navigation for ACV in-game menus
    int          mouse_sensitivity = 100; // 25..300 percent
    int          zoom_sensitivity = 100;  // 25..200 percent Sniper/Zoom sensitivity multiplier (100 = match normal)
    int          mouse_y_scale = 100;     // 50..200 percent vertical sensitivity scale
    bool         mouse_invert_y = false;
    int          gyro_mode = 0;           // 0=Off, 1=Aim (L2), 2=Scan/Zoom, 3=Always On
    int          gyro_sensitivity = 100;  // 25..300 percent IMU gyro aim sensitivity
    bool         gyro_invert_y = false;
    ButtonGlyphMode     button_glyphs = ButtonGlyphMode::Auto;
    VirtualKeyboardMode virtual_keyboard = VirtualKeyboardMode::Auto;
    OverlayPadShortcut  overlay_pad_shortcut = OverlayPadShortcut::HoldStartSelect;
    bool                user_pad_keys_override = false; // runtime-only: preserve explicit PAD_KEYS env var
    bool                user_pad_map_override  = false; // runtime-only: preserve explicit PAD_MAP env var

    // Runtime-scanned profiles and presets
    std::vector<SaveProfileInfo> profiles;
    std::vector<ServerPreset>    servers;
};

enum class WorldSaveGuardKind : int {
    Allow = 0,
    SwitchToExistingWorldSave = 1,
    ForeignWorldSave = 2,
    NewMachineServerOverwrite = 3,
    FirstBindFromIndep = 4,
};

struct WorldSaveGuardResult {
    WorldSaveGuardKind kind = WorldSaveGuardKind::Allow;
    std::string active_account;
    std::string active_world_host;
    std::string save_bound_account;
    std::string existing_world_profile_id;
    std::string existing_world_profile_name;
    bool active_profile_has_save = false;
    bool existing_world_has_save = false;
    bool server_record_known_found = false;
};

// Display-only badge and atomic, validated marker persistence (empty fields preserve bindings).
std::string format_profile_save_badge(const SaveProfileInfo& prof);
bool write_profile_world_marker(const std::string& profile_dir, const std::string& account,
                                const std::string& host, const std::string& title = "");
// Resolve validated World identity and host independently of the World opt-in switch.
std::string active_world_account(const LauncherConfig& cfg);
std::string active_world_host(const LauncherConfig& cfg);
// Explicitly bind (account, host) -> profile_id in cfg.world_profile_bindings (S4).
void bind_world_profile_for_account(LauncherConfig& cfg, const std::string& account,
                                    const std::string& host, const std::string& profile_id);
// Case-insensitive identity/host lookup; honors explicit bindings first, then prefers
// newer/non-default World slots over legacy "default" shadowing.
int find_world_profile_for_account(const LauncherConfig& cfg, const std::string& account,
                                   const std::string& host = "");
// Only switches profiles while World Mode is armed in OVERED or Custom.
bool auto_select_world_profile_for_account(LauncherConfig& cfg);
// Deterministic sanitized profile id for an isolated World Mode save slot (never "default").
std::string world_profile_id_for(const std::string& account, const std::string& host = "");
// Select existing bound World profile for (account, host), or create an isolated profile
// (empty if seed_profile_id is empty, or cloned from seed_profile_id) and bind its marker
// without mutating "default" or any existing local save.
bool ensure_isolated_world_profile(LauncherConfig& cfg, const std::string& seed_profile_id = "",
                                   std::string* out_id = nullptr, std::string* err = nullptr);
// Pre-flight validation before wiping server World state: verifies src_profile_id exists
// and contains a readable, structurally valid GPROG.DAT (no symlinks, valid bounds/WORG).
bool validate_profile_gprog_for_force_upload(const LauncherConfig& cfg,
                                             const std::string& src_profile_id,
                                             std::string* err = nullptr);
// Prepare an isolated World slot seeded from src_profile_id for a clean offline->online upload
// after the user has explicitly reset their server World record. Never mutates src_profile_id;
// backs up any existing World slot first, clears GPROG.DAT sync_ts (0x1D028) ONLY on the new
// World slot copy, and mirrors online pilot/Au into the offline block if offline is blank.
bool prepare_world_slot_for_force_upload(LauncherConfig& cfg, const std::string& src_profile_id,
                                         std::string* out_id = nullptr, std::string* err = nullptr);
// Pure launch decision: foreign, bound, duplicate, legacy, server overwrite, first bind.
WorldSaveGuardResult evaluate_world_save_launch_guard(const LauncherConfig& cfg,
                                                      bool server_record_known_found = false);

// Strict validation for custom profile names:
// 1..32 chars, [A-Za-z0-9_-], cannot start with '-' or '_', cannot be "default"
// or reserved Windows device names, no path separators or dots.
bool validate_profile_name(const std::string& name, std::string* err = nullptr);

// Strict validation for online ID / RPCN username: 3..16 chars, starts with letter, [A-Za-z0-9_-].
bool validate_online_id(const std::string& id, std::string* err = nullptr);

// Strict validation for RPCN password: 4..64 printable ASCII chars (no CR/LF/NUL/control chars).
bool validate_rpcn_password(const std::string& pass, std::string* err = nullptr);

// Strict validation for RPCN token: <=64 printable non-whitespace ASCII chars (no CR/LF/NUL).
bool validate_rpcn_token(const std::string& tok, std::string* err = nullptr);

// True only for loopback / RFC1918 LAN literal addresses or "localhost".
bool is_local_or_rfc1918_host(const std::string& host);

// Basic syntax check for email address (used for RPCN verification & password recovery).
bool validate_email_basic(const std::string& email, std::string* err = nullptr);

// Strict validation for hostname / IP: 1..128 chars, printable ASCII without whitespace/control chars.
bool validate_server_host(const std::string& host, std::string* err = nullptr);

// Basic path validation for custom World Mode PublicKey.pem (0..512 printable chars, no control chars).
bool validate_world_pubkey_path(const std::string& path, std::string* err = nullptr);

// Resolve the active server endpoint (mode, protocol, host, port, TLS verification) from cfg.
ActiveServerEndpoint active_server_endpoint(const LauncherConfig& cfg);

const char* server_protocol_label(ServerProtocol proto);

// Strict decimal integer port parser: rejects whitespace, signs, trailing junk, and overflow.
bool parse_port_strict(const std::string& s, int min_port, int max_port, int& out);

// Display label helpers for clean UI rendering.
const char* rsx_scale_label(int scale);
const char* rsx_aa_label(int aa);
const char* rsx_outfilter_label(int filter);
const char* rsx_aniso_label(int aniso);
const char* window_mode_label(int mode);          // "Windowed" / "Borderless" / "Fullscreen"
const char* window_mode_to_ini(int mode);         // "windowed" / "borderless" / "fullscreen"
const char* graphics_preset_label(int preset);    // "Steam Deck" / "Balanced" / "High" / "Custom"
const char* shadow_scale_label(int scale);        // "50%" / "100%" / "200%"
const char* performance_mode_label(int mode, bool is_acvd = false); // "Full (Shadows + VFX)" / "Fast (...)" / "Max FPS (Minimal VFX)"
const char* detail_level_label(int level);        // "VANILLA" / "HIGH (1.5x)" / "MAX (2.0x)"
std::string mip_bias_label(int bias);             // "-1.00" .. "0.00" .. "+1.00"
std::string display_index_label(int index);       // "Auto" / "1" .. "16"
const char* perf_overlay_label(int level);        // "Off" / "FPS" / "Compact" / "Detailed"
const char* perf_overlay_to_ini(int level);       // "off" / "fps" / "compact" / "detailed"
int         perf_overlay_from_ini(const char* s); // accepts label or "0".."3"
int         resolve_auto_geometry_threads(unsigned hw_threads = 0);
std::string geometry_threads_label(int threads, unsigned hw_threads = 0); // "Auto (6)" / "Off" / "1".."8"

// Display / graphics validators (INI + env).
bool valid_window_mode(int mode);                 // 0..2
bool valid_window_res(int res);                   // 0..3
bool valid_ui_scale(int scale);                   // 90, 100, 115, 125
bool valid_display_index(int index);              // -1..15
bool valid_shadow_scale(int scale);               // 50, 100, 200
bool valid_mip_bias(int bias);                    // -100..+100 in steps of 25
bool valid_graphics_preset(int preset);           // 0..3
bool valid_perf_overlay(int level);               // 0..3
bool valid_geometry_threads(int threads);         // -1 (auto), 0 (off), 1..8
const char* window_res_label(int res);
void window_res_dimensions(int res, int& out_w, int& out_h);
std::string sanitize_single_line_device_name(const std::string& raw, size_t max_len = 120);
// Reset all Display, Graphics, Audio, Controls, Aim, and System settings back to clean defaults
// while preserving save profiles, active_profile, World bindings, online_id, and RPCN credentials.
void config_reset_all_settings(LauncherConfig& cfg);
// Apply temporary Safe Mode overrides for this session (Windowed 1280x720, primary monitor,
// Balanced preset, 30 FPS, VSync ON, Auto GPU/audio, 100% UI scale) without wiping saved INI.
void apply_safe_mode_overrides(LauncherConfig& cfg);

inline constexpr int kPerfOverlayOff      = 0;
inline constexpr int kPerfOverlayFps      = 1;
inline constexpr int kPerfOverlayCompact  = 2;
inline constexpr int kPerfOverlayDetailed = 3;

inline constexpr int kGraphicsPresetSteamDeck = 0;
inline constexpr int kGraphicsPresetBalanced  = 1;
inline constexpr int kGraphicsPresetHigh      = 2;
inline constexpr int kGraphicsPresetCustom    = 3;

// Window mode with the legacy `borderless` bool reconciled: code that still toggles
// cfg.borderless directly (without touching window_mode) wins and maps to 1 / 0.
int  config_window_mode(const LauncherConfig& cfg);
// Set window_mode (clamped to 0..2) and keep the legacy `borderless` mirror in sync.
void config_set_window_mode(LauncherConfig& cfg, int mode);
// Mode to hand to rsx_d3d12_set_window_mode: config_window_mode(), with exclusive
// fullscreen mapped to borderless on Steam Deck / Gamescope (already the compositor).
int  runtime_window_mode(const LauncherConfig& cfg);

// Apply a graphics preset (Steam Deck: aniso 4, shadow 100, mip +50; Balanced: aniso 8,
// shadow 100, mip 0; High: aniso 16, shadow 200, mip -50). Custom (or an invalid value)
// only sets cfg.graphics_preset = Custom and leaves the individual values alone.
void apply_graphics_preset(LauncherConfig& cfg, int preset);
// Preset whose values match cfg's aniso / shadow scale / mip bias exactly, else Custom.
int  detect_graphics_preset(const LauncherConfig& cfg);
const char* reticle_color_label(ReticleColor c);
const char* reticle_style_label(ReticleStyle s);
const char* overlay_pad_shortcut_label(OverlayPadShortcut mode);
const char* overlay_pad_shortcut_short_hint(OverlayPadShortcut mode, bool ps_glyphs);
const char* virtual_keyboard_mode_label(VirtualKeyboardMode mode);
const char* chase_elasticity_desc(int pct);
const char* mouse_gamma_desc(int gamma_100);
// Step cleanly to the next sorted preset strictly above (dir > 0) or below (dir < 0) `cur`,
// wrapping only at the endpoints (handles arbitrary persisted non-preset INI values safely).
int step_preset_int(int cur, const int* steps, int count, int dir);
// Competitive Online Ruleset gate: currently false unless cfg.competitive_rules_locked is armed
// (all options remain user-togglable until formal community/server rulesets are introduced).
// True whenever any online session is active (World, OVERED, Independent, Custom, or PS3_NET_ONLINE).
// Always locks offline-only DevTools anti-cheat gates regardless of competitive_rules_locked.
bool is_online_session(const LauncherConfig& cfg);
bool is_competitive_online(const LauncherConfig& cfg);
// Effective gameplay frame rate tiers (30, 60, 90 online/offline; 120 offline-only).
int  effective_target_fps(const LauncherConfig& cfg);
int  effective_vblank_mhz(const LauncherConfig& cfg);
bool effective_60fps(const LauncherConfig& cfg);
bool effective_90fps(const LauncherConfig& cfg);
bool effective_120fps(const LauncherConfig& cfg);
// Effective 3D FOV offset (-10..+25 deg; locked to 0 deg only under competitive rules).
int effective_fov_offset(const LauncherConfig& cfg);
// Effective Scan Mode filter (0..3 incl. Monochrome UAV; locked to 0 only under competitive rules).
int effective_scan_tint(const LauncherConfig& cfg);
// Effective mouse aim reticle opacity (0 when Off or under competitive rules, else 25..100).
int effective_reticle_opacity(const LauncherConfig& cfg);

// OveredLink Competitive Room Ruleset & Attestation wire codec v1 (OVCP 0x4F56 / OVCA 0x4F57, 28 bytes).
constexpr uint32_t kCompetitiveRoomFlag            = 0x20000000u;
constexpr uint16_t kAttrCompetitiveRuleset         = 0x4F56u;
constexpr uint16_t kAttrCompetitiveAttest          = 0x4F57u;
constexpr size_t   kCompetitiveWireBlobLen         = 28;
constexpr uint8_t  kCompetitiveFps30               = 0x01u;
constexpr uint8_t  kCompetitiveFps60               = 0x02u;
constexpr uint8_t  kCompetitiveFps90               = 0x04u;
constexpr uint8_t  kCompetitiveFpsOnlineAll        = 0x07u;
constexpr uint8_t  kCompetitiveRuleVanillaFov      = 0x01u;
constexpr uint8_t  kCompetitiveRuleVanillaScan     = 0x02u;
constexpr uint8_t  kCompetitiveRuleReticleOff      = 0x04u;
constexpr uint8_t  kCompetitiveRuleRequireRegHash  = 0x08u;
constexpr uint8_t  kCompetitiveRuleAllowStockRpcs3 = 0x10u;
constexpr uint8_t  kCompetitiveDefaultRules        = 0x0Fu;

struct CompetitiveRoomRuleset {
    uint8_t allowed_fps_tiers = kCompetitiveFpsOnlineAll;
    uint8_t rule_flags = kCompetitiveDefaultRules;
    uint8_t regulation_sha1[20] = {};
};

struct CompetitiveMemberAttestation {
    uint8_t active_fps = 30;
    int8_t  fov_offset = 0;
    uint8_t scan_tint = 0;
    bool    reticle_visible = false;
    bool    modded_or_devtools = false;
    uint8_t regulation_sha1[20] = {};
};

bool encode_competitive_ruleset(const CompetitiveRoomRuleset& rs, uint8_t out_blob[kCompetitiveWireBlobLen]);
bool decode_competitive_ruleset(const uint8_t* data, size_t len, CompetitiveRoomRuleset& out);
void apply_competitive_room_ruleset(LauncherConfig& cfg, const CompetitiveRoomRuleset* rs);
CompetitiveMemberAttestation build_competitive_attestation(
    const LauncherConfig& cfg, const uint8_t reg_sha1[20] = nullptr, bool modded_or_devtools = false);
void encode_competitive_attestation(const CompetitiveMemberAttestation& ca, uint8_t out_blob[kCompetitiveWireBlobLen]);
bool decode_competitive_attestation(const uint8_t* data, size_t len, CompetitiveMemberAttestation& out);

// Sandboxed Offline / Custom-LAN VFS Mod Loader & OVERED Competitive Lockout (#57).
struct ModPackInfo {
    std::string id;            // validated directory slug under active_mods_root_dir(cfg)
    std::string display_name;  // human label (from optional mod.ini name= or id)
    std::string path;          // resolved host directory path
    uint32_t    file_count = 0;
    bool        has_regulation = false; // true if pack overrides regulation.bnd / patch.bnd / acvparts.bin
    bool        enabled = false;
};

bool is_valid_mod_pack_slug(const std::string& slug);
std::string active_mods_root_dir(const LauncherConfig& cfg);
bool are_vfs_mods_permitted(const LauncherConfig& cfg);
std::vector<ModPackInfo> scan_mod_packs(const LauncherConfig& cfg);
std::vector<ModPackInfo> list_ordered_mod_packs(const LauncherConfig& cfg);
bool set_mod_pack_enabled(LauncherConfig& cfg, const std::string& pack_id, bool enabled);
bool move_mod_pack_priority(LauncherConfig& cfg, const std::string& pack_id, int delta);
std::vector<std::string> resolve_active_mod_overlay_dirs(const LauncherConfig& cfg);
bool are_vfs_mods_active(const LauncherConfig& cfg);

// Multi-SKU Independent Voice-Dub vs Text-Subtitle VFS Selector (#66).
struct SecondaryDiscValidation {
    bool        configured = false;        // raw path non-empty
    bool        valid = false;             // non-symlink directory + matching title + voice/FMG verified
    bool        wrong_title = false;       // e.g. ACVD disc supplied for ACV
    bool        has_voice_banks = false;   // title sentinel FEV1 + FSB4 verified
    bool        has_text_fmgs = false;     // USRDIR/lang/<lg>/text/*.fmg verified
    std::string root_dir;                  // validated disc / USRDIR root directory
    std::string usrdir_path;               // resolved USRDIR directory inside root_dir
    std::string detected_serial;           // e.g. "BLJM60378", "BLJM61014", "BLAS50448"
    std::string detected_region;           // e.g. "JP", "US", "EU", "ASIA"
    std::string inferred_voice_lang;       // "jp" (JP/JP-PSN), "en" (US/EU), "any" (ASIA / bare USRDIR)
    std::string status_summary;            // concise English status / fallback reason
};

struct DualAudioMountPlan {
    bool        is_acvd = false;
    std::string primary_serial;            // e.g. "BLUS30516" or "BLUS31194"
    std::string primary_voice_lang;        // "en" on US/EU, "jp" on JP
    std::string primary_base_lang;         // "en" on US/EU/ASIA, "jp" on JP
    std::string requested_voice_lang;      // "auto", "en", "jp"
    std::string requested_text_lang;       // "auto", "en", "jp", "cn", "kr", "fr", "sp", "ge", "it"
    std::string effective_sysutil_lang;    // exported to PS3_SYSUTIL_LANG
    std::string effective_vfs_base_lang;   // exported to PS3_VFS_BASE_LANG
    std::string effective_vfs_text_lang;   // exported to PS3_VFS_TEXT_LANG ("" when native/auto)
    std::string effective_vfs_text_root;   // exported to PS3_VFS_TEXT_ROOT
    std::string effective_vfs_voice_root;  // exported to PS3_VFS_VOICE_ROOT
    bool        voice_routed = false;      // true when PS3_VFS_VOICE_ROOT is mounted
    bool        voice_fell_back = false;   // true when cross-SKU voice fell back to primary disc
    bool        text_routed = false;       // true when PS3_VFS_TEXT_LANG is active
    bool        text_fell_back = false;    // true when requested text lang fell back to primary disc
    std::string fallback_reason;           // non-empty reason when voice_fell_back or text_fell_back
    SecondaryDiscValidation secondary;
};

std::string normalize_voice_language_code(const std::string& raw);
std::string normalize_text_language_code(const std::string& raw);
const char* voice_language_label(const std::string& code);
const char* text_language_label(const std::string& code);
std::string cycle_voice_language_code(const std::string& cur, int dir = 1);
std::string cycle_text_language_code(const std::string& cur, int dir = 1);
bool validate_secondary_disc_path_syntax(const std::string& path, std::string* err = nullptr);
SecondaryDiscValidation validate_secondary_disc_for_title(bool is_acvd, const std::string& raw_path);
DualAudioMountPlan resolve_dual_audio_mount_plan(const LauncherConfig& cfg,
                                                 const std::string& primary_disc_override = "");

// Initialize config paths from base_savedata_dir (e.g. getenv("PS3_SAVEDATA_ROOT")).
// Loads acv_launcher.ini if present and scans save profiles.
void config_init(LauncherConfig& cfg, const char* base_savedata_dir);

// Switch active save/profile/backup roots between ACV (<data>/gamedata) and ACVD (<data>/acvd/gamedata)
// while keeping the shared acv_launcher.ini and per-title active_profile selections intact.
void config_set_save_title(LauncherConfig& cfg, bool is_acvd);

// Return the resolved filesystem path for the currently active profile (default or custom).
std::string active_profile_savedata_dir(const LauncherConfig& cfg);

struct AcvToAcvdImportSummary {
    int         folders_copied = 0;
    int         files_copied = 0;
    std::string pilot_name;
};

struct AcvCarryoverStatus {
    bool        acvd_has_gprog = false;      // BLUS31194GAME20C8/GPROG.DAT exists
    bool        acvd_registered = false;     // GPROG.DAT +0x0C (offline) or +0x04 (online) != 0
    bool        disabled = false;            // cfg.acvd_carryover_profile == "none"
    bool        has_acv_source = false;      // resolved ACV profile has valid BLUS30516GAMEDAT0C8/GPROG.DAT
    bool        has_acv_designs = false;     // BLUS30516ASSMBLY064/DESDOC.DAT present
    bool        has_acv_paint = false;       // BLUS30516PAINT014/PAINT.DAT present
    std::string source_profile_id;           // "default" or custom ACV profile name
    std::string source_display_name;         // Pilot/profile display label
    std::string source_dir;                  // Host path passed to PS3_SAVEDATA_IMPORT_ROOT
};

// Enumerate ACV profiles (<data>/gamedata) that hold a valid BLUS30516GAMEDAT0C8/GPROG.DAT
// suitable for ACVD's native Save Transfer / Carryover.
std::vector<SaveProfileInfo> list_acv_carryover_profiles(const LauncherConfig& cfg);

// True if <acvd_profile_dir>/BLUS31194GAME20C8/GPROG.DAT has already completed pilot
// registration (+0x0C offline or +0x04 online timestamp != 0). BLUS31194 only prompts
// for ACV Save Transfer once on a fresh unregistered profile.
bool is_acvd_profile_registered(const std::string& acvd_profile_dir, bool* out_has_gprog = nullptr);

// Resolve the active ACV -> ACVD read-only virtual import source and check whether the
// target ACVD profile is fresh or already registered.
AcvCarryoverStatus inspect_acv_carryover_status(const LauncherConfig& cfg,
                                                const std::string& acvd_profile_dir);

// Ensure each existing BLUS30516* slot folder (GAMEDAT0C8, ASSMBLY064, PAINT014) inside an
// ACV profile has a PARAM.SFO so cellSaveData's dir_has_save() detects imported/restored saves.
// Never overwrites an existing PARAM.SFO.
bool ensure_acv_import_slot_metadata(const std::string& acv_profile_dir);

// Create a brand-new empty ACVD profile (strictly pure — no BLUS30516* files copied into it),
// switch active ACVD profile to it, and link cfg.acvd_carryover_profile to acv_profile_id so
// launching ACVD triggers BLUS31194's native V -> VD Save Transfer prompt via PS3_SAVEDATA_IMPORT_ROOT.
bool create_acvd_profile_for_carryover(LauncherConfig& cfg,
                                       const std::string& acv_profile_id,
                                       std::string* created_id_out = nullptr,
                                       std::string* err = nullptr);

// Copy BLUS30516GAMEDAT0C8 (+ sibling BLUS30516ASSMBLY064 / BLUS30516PAINT014) from an ACV
// profile directory into an ACVD save profile directory without touching any BLUS31194*
// folders (legacy copy path; prefer read-only virtual mount via PS3_SAVEDATA_IMPORT_ROOT).
bool import_acv_save_into_acvd_profile(const std::string& acv_profile_dir,
                                       const std::string& acvd_profile_dir,
                                       AcvToAcvdImportSummary* out_summary = nullptr,
                                       std::string* err = nullptr);

struct GprogSaveSummary {
    bool        valid = false;
    bool        world_bound = false;     // sync_ts @ 0x1D028 != 0
    uint64_t    sync_ts = 0;
    std::string offline_pilot;           // 0x27728 (UTF-16BE)
    uint32_t    offline_au = 0;          // 0x27768 (BE u32)
    float       offline_playtime = 0.0f; // 0x27770 (BE f32)
    std::string online_pilot;            // 0x074B0 (UTF-16BE)
    uint32_t    online_au = 0;           // 0x074F0 (BE u32)
    float       online_playtime = 0.0f;  // 0x074F8 (BE f32)
};

// Decode both offline (0x27728) and online (0x074B0) pilot blocks + World sync timestamp (0x1D028)
// from <profile_dir>/BLUS30516GAMEDAT0C8/GPROG.DAT without following symlinks.
bool read_gprog_save_summary(const std::string& profile_dir, GprogSaveSummary& out);

// Decode ACV pilot name, Au, and playtime from GPROG.DAT (prefers online block when World-bound
// and offline block is blank or behind online playtime).
bool read_gprog_pilot_info(const std::string& profile_dir, std::string& pilot_name,
                           uint32_t& money_au, float& playtime_sec);

// ACVD does not store playtime inside GPROG.DAT; OveredV tracks elapsed ACVD session seconds
// in a per-profile sidecar file (<profile_dir>/overedv_playtime.txt) outside PS3 save folders.
float read_acvd_playtime_sidecar(const std::string& profile_dir);
bool  add_acvd_playtime_sidecar(const std::string& profile_dir, double delta_sec);

// True when running on Steam Deck hardware or inside SteamOS Gaming Mode.
bool is_steam_deck_env();

// Build a valid, unique profile directory name derived from a pilot/profile base name and suffix.
std::string make_unique_profile_name(const LauncherConfig& cfg, const std::string& base_name,
                                     const std::string& suffix);

// Re-scan default + custom profiles and ensure active_profile points to a valid entry.
void profiles_refresh(LauncherConfig& cfg);

// Find active profile index in cfg.profiles (always returns valid index >= 0 if non-empty).
int active_profile_index(const LauncherConfig& cfg);

// Profile management operations. Return true on success, false with message in *err.
bool profile_create(LauncherConfig& cfg, const std::string& name, std::string* err = nullptr);
bool profile_clone(LauncherConfig& cfg, const std::string& src_id, const std::string& dst_name,
                   std::string* err = nullptr);
bool profile_delete(LauncherConfig& cfg, const std::string& id, std::string* err = nullptr,
                    std::string* trash_path_out = nullptr);
// Safely clear the "default" savedata directory (backing up existing save files into
// <gamedata>/backups/default_pre_reset_<timestamp>/ first when backup_first is true).
bool profile_reset_default(LauncherConfig& cfg, bool backup_first = true,
                           std::string* backup_path_out = nullptr, std::string* err = nullptr);

struct Rpcs3SaveCandidate {
    std::string savedata_root; // directory containing BLUS30516GAMEDAT0C8/
    std::string user_id;       // e.g. "00000001", "00000002"
    std::string pilot_name;
    uint32_t    money_au = 0;
    float       playtime_sec = 0.0f;
    bool        has_paint = false;
};

// Discover existing ACV (BLUS30516GAMEDAT0C8) saves in RPCS3 installations
// (RPCS3_DIR, acv_paths.env, standard Linux/Flatpak/EmuDeck/Windows paths, plus optional hint).
std::vector<Rpcs3SaveCandidate> discover_rpcs3_saves(const LauncherConfig& cfg,
                                                     const std::string& extra_rpcs3_dir = "");

enum class RestoreBackupKind : uint8_t {
    ZipArchive       = 0, // backups/*.zip
    WorldAutoBackup  = 1, // <profile>/world_backups/GPROG_<ts>.DAT (+ companion PAINT/DESDOC)
    PreForceUpload   = 2, // <profile>/world_backups/pre_force_upload_* or backups/pre_force_upload_*
    TrashedProfile   = 3, // profiles/.trash/<id>_<ts>/
    DefaultPreReset  = 4, // backups/default_pre_reset_<ts>/
};

struct RestoreBackupEntry {
    RestoreBackupKind kind = RestoreBackupKind::ZipArchive;
    std::string       label;        /* concise display title */
    std::string       detail;       /* source slot / timestamp / size */
    std::string       path;         /* full path to .zip, GPROG_*.DAT, or backup directory */
    std::string       source_slot;  /* originating profile id if applicable */
    std::time_t       mtime = 0;
};

// Enumerate all recoverable local backups (ZIPs, world_backups, pre_force_upload, .trash, default_pre_reset)
// sorted newest-first for the unified Backups & Restore modal.
std::vector<RestoreBackupEntry> enumerate_restore_backups(const LauncherConfig& cfg);

// Restore a directory-based or world_backups GPROG snapshot into a brand-new named Independent
// profile (never overwriting any existing profile or World slot in place).
// ZIP archives are restored via the existing save_backup_import_zip() path.
bool restore_backup_as_new_profile(LauncherConfig& cfg,
                                   const RestoreBackupEntry& entry,
                                   std::string* created_id_out = nullptr,
                                   std::string* err = nullptr);

// Import an RPCS3 save (both BLUS30516GAMEDAT0C8 and sibling BLUS30516PAINT014 if present)
// into a fresh isolated profile (never overwrites existing profiles).
bool import_rpcs3_save_profile(LauncherConfig& cfg,
                               const std::string& src_savedata_root,
                               const std::string& dst_name,
                               std::string* created_id_out = nullptr,
                               std::string* err = nullptr);

// Custom Control Scheme management (3 built-in presets + up to 16 user schemes).
bool validate_control_scheme_name(const std::string& name, std::string* err = nullptr);
void control_schemes_init_builtins(LauncherConfig& cfg);
int  active_control_scheme_index(const LauncherConfig& cfg);
const ControlScheme& active_control_scheme_const(const LauncherConfig& cfg);
void control_scheme_sync_legacy_fields(LauncherConfig& cfg);
bool control_scheme_select(LauncherConfig& cfg, const std::string& id);
bool control_scheme_create(LauncherConfig& cfg, const std::string& name, int base_preset,
                           std::string* err = nullptr);
bool control_scheme_clone(LauncherConfig& cfg, const std::string& src_id, const std::string& new_name,
                          std::string* err = nullptr);
bool control_scheme_rename(LauncherConfig& cfg, const std::string& id, const std::string& new_name,
                           std::string* err = nullptr);
bool control_scheme_delete(LauncherConfig& cfg, const std::string& id, std::string* err = nullptr);
// Returns mutable index of active custom scheme; if active scheme is a built-in preset,
// automatically clones it into a new custom scheme so edits never mutate built-in presets.
int  control_scheme_ensure_editable(LauncherConfig& cfg, std::string* err = nullptr);
std::string effective_pad_keys_for_config(const LauncherConfig& cfg);
std::string effective_pad_map_for_config(const LauncherConfig& cfg);

// Named Custom / Community Server Bookmarks (up to 16 user profiles, strict endpoint + RSA pubkey isolation).
bool validate_server_bookmark_name(const std::string& name, std::string* err = nullptr);
int  find_server_bookmark_index(const LauncherConfig& cfg, const std::string& id);
int  active_server_bookmark_index(const LauncherConfig& cfg);
bool server_bookmark_save_current(LauncherConfig& cfg, const std::string& name,
                                  std::string* out_id = nullptr, std::string* err = nullptr);
bool server_bookmark_select(LauncherConfig& cfg, const std::string& id, std::string* err = nullptr);
bool server_bookmark_delete(LauncherConfig& cfg, const std::string& id, std::string* err = nullptr);

// Load/save INI atomically (.tmp + rename).
bool config_load(LauncherConfig& cfg);
bool config_save(const LauncherConfig& cfg, std::string* err = nullptr);

// Export active profile, server, and runtime knobs into process environment via ps3_setenv.
void config_apply_env(const LauncherConfig& cfg);

// Build a sanitized, privacy-safe, pure-ASCII diagnostic summary for GitHub/Discord bug reports.
// Never includes IPs, hostnames, credentials, Online IDs, pilot names, or local filesystem paths.
std::string build_bug_report_summary(const LauncherConfig& cfg,
                                     const char* version_str,
                                     const char* platform_override = nullptr);

// Helper: should the pre-boot launcher menu be skipped automatically?
// True if ACV_SKIP_MENU=1, PAD_FILE is non-empty, or cfg.skip_menu_on_boot (unless ACV_SKIP_MENU=0).
bool should_skip_boot_menu(const LauncherConfig& cfg);

} // namespace acv
