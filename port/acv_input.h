#pragma once

#include <cstdint>
#include <string>

namespace acv {

/* Default ACV Type-A Keyboard + Mouse bindings for ps3recomp's PAD_KEYS parser.
 * Zero collisions with Esc / L3+R3 / F1 (in-game overlay) or F2 (mouse-look capture toggle).
 * Every key name matches cellPad.c s_key_names / s_pad_names / s_pad_key_targets (<= 4 alts/target). */
inline constexpr const char* kDefaultPadKeys =
    "ls_up=w,ls_down=s,ls_left=a,ls_right=d,walk=lalt,"
    "rs_up=i,rs_down=k,rs_left=j,rs_right=l,"
    "up=up,down=down,left=left,right=right,"
    "cross=space|enter,circle=c|backspace,square=lshift|f,triangle=r|1,"
    "l1=q|mouse4,r1=e|mouse3|mouse5,l2=mouse1|2,r2=mouse2|3,"
    "l3=lctrl|x,r3=v|g,start=p|f4,select=tab";

/* AC6 Modern KB+M preset for ACV: LShift Quick/Hi-Boost, Q/LCtrl Assault/Glide Boost,
 * V Scan Mode, E/M5 Shoulder, C/M4 Boost On-Off, X/MMB Recon, R Bay Switch. */
inline constexpr const char* kAc6ModernPadKeys =
    "ls_up=w,ls_down=s,ls_left=a,ls_right=d,walk=lalt,"
    "rs_up=i,rs_down=k,rs_left=j,rs_right=l,"
    "up=up,down=down,left=left,right=right,"
    "cross=space|enter,circle=v|backspace,square=lshift|f,triangle=r|1,"
    "l1=c|mouse4,r1=e|mouse5,l2=mouse1|2,r2=mouse2|3,"
    "l3=lctrl|q,r3=x|mouse3,start=p|f4,select=tab";

/* IJKL Left-Handed KB+M preset: mirrored IJKL movement, RShift Hi-Boost, RCtrl/M Glide Boost,
 * U Boost On/Off, O Shoulder, Y Bay Switch, N Scan/Back, B Recon, RAlt Walk, LMB/RMB arms. */
inline constexpr const char* kIjklLeftPadKeys =
    "ls_up=i,ls_down=k,ls_left=j,ls_right=l,walk=ralt,"
    "rs_up=w,rs_down=s,rs_left=a,rs_right=d,"
    "up=up,down=down,left=left,right=right,"
    "cross=space|enter,circle=n|backspace,square=rshift|h,triangle=y|7,"
    "l1=u|mouse4,r1=o|mouse3|mouse5,l2=mouse1|8,r2=mouse2|9,"
    "l3=rctrl|m,r3=b|g,start=p|f4,select=tab";

enum class KbmPreset : int {
    TypeA     = 0,
    Ac6Modern = 1,
    IjklLeft  = 2,
};

enum class GyroAimMode : int {
    Off      = 0,
    AimL2    = 1, /* Active while holding L2 (Left Arm / Sniper Aim) */
    ScanMode = 2, /* Active in Scan Mode or when camera is zoomed */
    AlwaysOn = 3, /* Always active during 3D gameplay (auto-disabled in menus/overlay) */
};

struct RemapActionDesc {
    const char* pad_target;
    const char* label;
};

/* Keep the 10 primary combat actions at indices 0..9, followed by movement/utility binds. */
inline constexpr int kRemapActionCount = 17;
inline constexpr RemapActionDesc kRemapActions[kRemapActionCount] = {
    { "r2",       "Right Arm (R2)"      },
    { "l2",       "Left Arm (L2)"       },
    { "cross",    "Jump / OK (X)"       },
    { "square",   "Hi-Boost / Kick (Sq)"},
    { "l1",       "Boost On/Off (L1)"   },
    { "r1",       "Shoulder Unit (R1)"  },
    { "circle",   "Scan / Back (O)"     },
    { "triangle", "Bay Switch (Tri)"    },
    { "l3",       "Glide Boost (L3)"    },
    { "r3",       "Recon Unit (R3)"     },
    { "ls_up",    "Move Forward"        },
    { "ls_down",  "Move Backward"       },
    { "ls_left",  "Strafe Left"         },
    { "ls_right", "Strafe Right"        },
    { "walk",     "Walk Modifier"       },
    { "start",    "Pause / Menu (Start)"},
    { "select",   "Guide / Map (Select)"},
};

/* All 16 PS3 gamepad buttons supported by cellPad's live PAD_MAP knob (bit 0..15). */
struct GamepadActionDesc {
    const char* pad_button;
    const char* label;
    int         bit_index;
};

inline constexpr int kGamepadActionCount = 16;
inline constexpr GamepadActionDesc kGamepadActions[kGamepadActionCount] = {
    { "r2",       "PS3 R2 (RT)",         9  },
    { "l2",       "PS3 L2 (LT)",         8  },
    { "l1",       "PS3 L1 (LB)",         10 },
    { "r1",       "PS3 R1 (RB)",         11 },
    { "cross",    "PS3 Cross (A)",       14 },
    { "square",   "PS3 Square (X)",      15 },
    { "circle",   "PS3 Circle (B)",      13 },
    { "triangle", "PS3 Triangle (Y)",    12 },
    { "l3",       "PS3 L3 (LS Click)",   1  },
    { "r3",       "PS3 R3 (RS Click)",   2  },
    { "start",    "PS3 Start (Menu)",    3  },
    { "select",   "PS3 Select (View)",   0  },
    { "up",       "D-Pad Up",            4  },
    { "down",     "D-Pad Down",          6  },
    { "left",     "D-Pad Left",          7  },
    { "right",    "D-Pad Right",         5  },
};

/* Canonical 16-entry bit-order lookup table matching CELL_PAD_CTRL_* bit 0..15. */
inline constexpr const char* kPadButtonNamesByBit[16] = {
    "select", "l3", "r3", "start",
    "up", "right", "down", "left",
    "l2", "r2", "l1", "r1",
    "triangle", "circle", "cross", "square"
};

/* Named Control Scheme holding both KB+M bindings and live 16-button Gamepad PAD_MAP. */
struct ControlScheme {
    std::string id;                 /* "builtin:classic", "builtin:ac6", "builtin:ijkl", or slug */
    std::string name;               /* 1..28 printable ASCII display name */
    bool        builtin = false;    /* built-in presets are cloneable templates */
    int         base_preset = 0;    /* KbmPreset baseline (0=Classic, 1=AC6, 2=IJKL) */
    std::string pad_keys_overrides; /* sanitized comma-separated target=key overrides */
    std::string pad_map;            /* sanitized comma-separated game=host gamepad remaps */
};

inline const char* kbm_preset_pad_keys(KbmPreset preset)
{
    if (preset == KbmPreset::Ac6Modern) return kAc6ModernPadKeys;
    if (preset == KbmPreset::IjklLeft)  return kIjklLeftPadKeys;
    return kDefaultPadKeys;
}

inline const char* kbm_preset_label(KbmPreset preset)
{
    if (preset == KbmPreset::Ac6Modern) return "Armored Core VI";
    if (preset == KbmPreset::IjklLeft)  return "IJKL Left-Handed";
    return "ACV Classic (Type-A)";
}

inline const char* gyro_aim_mode_label(GyroAimMode mode)
{
    switch (mode) {
    case GyroAimMode::AimL2:    return "Aim (Hold L2)";
    case GyroAimMode::ScanMode: return "Scan / Zoom";
    case GyroAimMode::AlwaysOn: return "Always ON (3D)";
    case GyroAimMode::Off:
    default:                    return "OFF";
    }
}

inline bool is_valid_pad_key_token(const std::string& tok)
{
    if (tok.empty() || tok.size() > 32) return false;
    for (char c : tok) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '|';
        if (!ok) return false;
    }
    return tok.front() != '|' && tok.back() != '|' && tok.find("||") == std::string::npos;
}

inline bool is_valid_pad_button_name(const std::string& b)
{
    for (int i = 0; i < 16; ++i) {
        if (b == kPadButtonNamesByBit[i]) return true;
    }
    return false;
}

inline const char* pad_bit_to_button_name(int bit)
{
    if (bit < 0 || bit >= 16) return "";
    return kPadButtonNamesByBit[bit];
}

inline const char* pad_button_display_name(const std::string& b)
{
    if (b == "r2")       return "R2 / RT";
    if (b == "l2")       return "L2 / LT";
    if (b == "r1")       return "R1 / RB";
    if (b == "l1")       return "L1 / LB";
    if (b == "cross")    return "Cross / A";
    if (b == "circle")   return "Circle / B";
    if (b == "square")   return "Square / X";
    if (b == "triangle") return "Tri / Y";
    if (b == "l3")       return "L3 / LS";
    if (b == "r3")       return "R3 / RS";
    if (b == "start")    return "Start / Menu";
    if (b == "select")   return "Select / View";
    if (b == "up")       return "D-Pad Up";
    if (b == "down")     return "D-Pad Down";
    if (b == "left")     return "D-Pad Left";
    if (b == "right")    return "D-Pad Right";
    return "?";
}

inline std::string sanitize_pad_map(const std::string& raw)
{
    std::string mapped[16];
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t comma = raw.find(',', pos);
        if (comma == std::string::npos) comma = raw.size();
        const std::string item = raw.substr(pos, comma - pos);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && eq > 0 && eq + 1 < item.size()) {
            std::string k = item.substr(0, eq);
            std::string v = item.substr(eq + 1);
            for (char& c : k) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            for (char& c : v) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            int kidx = -1;
            for (int i = 0; i < 16; ++i) {
                if (k == kPadButtonNamesByBit[i]) { kidx = i; break; }
            }
            if (kidx >= 0 && is_valid_pad_button_name(v)) {
                mapped[kidx] = (v == k) ? std::string() : v;
            }
        }
        pos = (comma < raw.size()) ? (comma + 1) : raw.size();
    }
    std::string out;
    for (int i = 0; i < 16; ++i) {
        if (!mapped[i].empty()) {
            if (!out.empty()) out.push_back(',');
            out += std::string(kPadButtonNamesByBit[i]) + "=" + mapped[i];
        }
    }
    return out;
}

inline std::string extract_pad_map_binding(const std::string& pad_map, const char* game_btn)
{
    if (!game_btn || !is_valid_pad_button_name(game_btn)) return {};
    const std::string clean = sanitize_pad_map(pad_map);
    const std::string want(game_btn);
    size_t pos = 0;
    while (pos < clean.size()) {
        size_t comma = clean.find(',', pos);
        if (comma == std::string::npos) comma = clean.size();
        const size_t eq = clean.find('=', pos);
        if (eq != std::string::npos && eq < comma && clean.compare(pos, eq - pos, want) == 0) {
            return clean.substr(eq + 1, comma - (eq + 1));
        }
        pos = (comma < clean.size()) ? (comma + 1) : clean.size();
    }
    return want;
}

inline std::string set_pad_map_binding(const std::string& existing_map,
                                       const char* game_btn,
                                       const std::string& host_btn)
{
    if (!game_btn || !is_valid_pad_button_name(game_btn) || !is_valid_pad_button_name(host_btn)) {
        return sanitize_pad_map(existing_map);
    }
    std::string combined = sanitize_pad_map(existing_map);
    if (!combined.empty()) combined.push_back(',');
    combined += std::string(game_btn) + "=" + host_btn;
    return sanitize_pad_map(combined);
}

inline bool is_valid_pad_target_name(const std::string& t)
{
    for (int i = 0; i < kRemapActionCount; ++i) {
        if (t == kRemapActions[i].pad_target) return true;
    }
    return t == "ls_up" || t == "ls_down" || t == "ls_left" || t == "ls_right" ||
           t == "rs_up" || t == "rs_down" || t == "rs_left" || t == "rs_right" ||
           t == "up" || t == "down" || t == "left" || t == "right" ||
           t == "walk" || t == "start" || t == "select";
}

inline std::string sanitize_pad_keys_custom(const std::string& raw)
{
    std::string out;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t comma = raw.find(',', pos);
        if (comma == std::string::npos) comma = raw.size();
        const std::string item = raw.substr(pos, comma - pos);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && eq > 0 && eq + 1 < item.size()) {
            std::string k = item.substr(0, eq);
            std::string v = item.substr(eq + 1);
            for (char& c : k) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            for (char& c : v) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (is_valid_pad_target_name(k) && is_valid_pad_key_token(v)) {
                if (!out.empty()) out.push_back(',');
                out += k + "=" + v;
            }
        }
        pos = (comma < raw.size()) ? (comma + 1) : raw.size();
    }
    return out;
}

inline std::string extract_pad_key_binding(const std::string& pad_keys, const char* target)
{
    if (!target || !*target) return {};
    const std::string want(target);
    std::string found;
    size_t pos = 0;
    while (pos < pad_keys.size()) {
        size_t comma = pad_keys.find(',', pos);
        if (comma == std::string::npos) comma = pad_keys.size();
        const size_t eq = pad_keys.find('=', pos);
        if (eq != std::string::npos && eq < comma) {
            if (pad_keys.compare(pos, eq - pos, want) == 0) {
                found = pad_keys.substr(eq + 1, comma - (eq + 1));
            }
        }
        pos = (comma < pad_keys.size()) ? (comma + 1) : pad_keys.size();
    }
    return found;
}

inline std::string set_custom_pad_key(const std::string& existing_custom,
                                      const char* target,
                                      const std::string& new_bind)
{
    if (!target || !is_valid_pad_target_name(target) || !is_valid_pad_key_token(new_bind)) {
        return sanitize_pad_keys_custom(existing_custom);
    }
    const std::string clean = sanitize_pad_keys_custom(existing_custom);
    const std::string want(target);
    std::string out;
    bool replaced = false;
    size_t pos = 0;
    while (pos < clean.size()) {
        size_t comma = clean.find(',', pos);
        if (comma == std::string::npos) comma = clean.size();
        const size_t eq = clean.find('=', pos);
        if (eq != std::string::npos && eq < comma) {
            const std::string k = clean.substr(pos, eq - pos);
            const std::string v = clean.substr(eq + 1, comma - (eq + 1));
            if (!out.empty()) out.push_back(',');
            if (k == want) {
                out += k + "=" + new_bind;
                replaced = true;
            } else {
                out += k + "=" + v;
            }
        }
        pos = (comma < clean.size()) ? (comma + 1) : clean.size();
    }
    if (!replaced) {
        if (!out.empty()) out.push_back(',');
        out += want + "=" + new_bind;
    }
    return out;
}

inline std::string build_effective_pad_keys(KbmPreset preset, const std::string& custom_overrides)
{
    std::string base = kbm_preset_pad_keys(preset);
    const std::string clean = sanitize_pad_keys_custom(custom_overrides);
    if (clean.empty()) return base;
    /* cellPad's pad_parse_keys replaces target bindings in order, so appending validated
     * target=bind pairs overrides only the customized targets cleanly. */
    return base + "," + clean;
}

/* Convert a Win32/SDL overlay key/mouse message into a cellPad PAD_KEYS token name,
 * or empty string if unsupported or reserved (Esc / F1 / F2). */
std::string vk_or_mouse_to_pad_key_name(unsigned msg, unsigned long long wp);

struct MouseLookConfig {
    bool  enabled        = true;
    bool  mouse_look     = true;
    bool  chase_reticle  = true;      /* true = turn-target pull cursor, false = fixed direct stick */
    bool  mouse_menus    = true;      /* true = Tier-1 in-game DRB menu hover/click/scroll */
    int   sensitivity    = 100;       /* 25..300 percent (100 = 1.0x) */
    int   zoom_sensitivity = 100;     /* 25..200 percent Sniper/Zoom sensitivity multiplier (100 = match normal) */
    int   y_scale        = 100;       /* 50..200 percent independent vertical aim scale */
    int   chase_elasticity = 100;     /* 25..200 percent Chase Reticle pull band & leash */
    bool  invert_y       = false;
    GyroAimMode gyro_mode = GyroAimMode::Off;
    int   gyro_sensitivity = 100;     /* 25..300 percent IMU gyro aim sensitivity */
    bool  gyro_invert_y  = false;
    float deadzone       = 0.30f;     /* ACV right-stick inner deadzone compensation (0.15..0.45) */
    float base_gain      = 0.00115f;  /* counts/sec -> normalized deflection at 100% (direct mode) */
    float gamma          = 0.62f;     /* sub-linear curve (0.40..1.00) for crisp fine aim + turns */

    /* Chase-reticle (turn-target cursor) tuning in virtual 1280x720 pixels */
    float chase_gain_vpx    = 0.85f;  /* virtual pixels per raw mouse count at 100% sensitivity */
    float chase_max_x       = 260.0f; /* horizontal turn-target clamp radius at 100% elasticity */
    float chase_max_y       = 165.0f; /* vertical turn-target clamp radius at 100% elasticity */
    float chase_stop_px     = 1.25f;  /* snap-to-center deadband (vpx; tight for micro-aim) */
    float chase_full_px     = 38.0f;  /* offset (vpx) reaching 100% stick at 100% elasticity */
    float chase_drain_x     = 340.0f; /* fallback horizontal drain when camera telemetry inactive */
    float chase_drain_y     = 420.0f; /* fallback vertical drain when camera telemetry inactive */
    float chase_floor_drain = 115.0f; /* safety floor drain (vpx/sec) at pitch limits / stalls */
};

struct StickBytePair {
    uint8_t x = 128;
    uint8_t y = 128;
    bool    active = false;
};

struct AimReticleState {
    float x         = 0.0f;   /* turn-target offset X (vpx) from anchor */
    float y         = 0.0f;   /* turn-target offset Y (vpx) from anchor */
    float pull_x    = 0.0f;   /* active mouse pull vector X (aim_x in Chase, scaled vel_x in Direct) */
    float pull_y    = 0.0f;   /* active mouse pull vector Y (aim_y in Chase, scaled vel_y in Direct) */
    float anchor_x  = 640.0f; /* target-cursor base X in 1280x720 virtual space */
    float anchor_y  = 360.0f; /* target-cursor base Y in 1280x720 virtual space */
    float reticle_x = 640.0f; /* live ACV targeting reticle X in 1280x720 */
    float reticle_y = 360.0f; /* live ACV targeting reticle Y in 1280x720 */
    bool  coupled     = false;  /* true when coupled to live CLockSightManager telemetry */
    bool  scan_mode   = false;  /* true when ACV Scan Mode HUD is active */
    bool  sniper_mode = false;  /* true when ACV_SniperMode scope HUD is active */
    bool  zoomed      = false;  /* true when camera FOV/magnification is zoomed (Sniper/Ready Cannon) */
    bool  visible     = false;
};

/* Live 3D camera & targeting-reticle telemetry passed through InputHostOps. */
struct CameraSightSample {
    bool     active         = false;
    bool     scan_mode      = false;
    bool     sniper_mode    = false;
    float    screen_x       = 640.0f;
    float    screen_y       = 360.0f;
    float    px_per_deg     = 12.62f;
    float    camera_fov_deg = 45.0f;
    float    pitch_deg      = 0.0f;
    float    yaw_deg        = 0.0f;
    uint64_t seq            = 0;
};

/* Pure math: smooth Sniper/Zoom sensitivity multiplier based on live FOV & px_per_deg. */
float compute_zoom_sens_scale(const CameraSightSample& cam, const MouseLookConfig& cfg);

/* Pure math (SDL2 IMU Gyro Aim): convert gyro angular rate (rad/s: pitch, yaw) into
 * deadzone-compensated PS3 right-stick coordinates (returns active=false within deadband). */
StickBytePair compute_gyro_stick(float pitch_rad_s, float yaw_rad_s,
                                 float zoom_scale, const MouseLookConfig& cfg);

/* Pure math (Direct Stick mode): convert velocity (dx, dy) over dt_sec into
 * deadzone-compensated PS3 right-stick byte coordinates (0..255, 128 = center). */
StickBytePair compute_mouse_stick(int dx, int dy, float dt_sec, const MouseLookConfig& cfg);

/* Pure math (Chase Reticle mode): convert turn-target offset (aim_x, aim_y) in virtual
 * 1280x720 pixels into deadzone-compensated PS3 right-stick byte coordinates. */
StickBytePair compute_chase_stick(float aim_x, float aim_y, const MouseLookConfig& cfg);

/* Parse plain (non-chord, non-menu:) mouse1..mouse5 bindings from a cellPad PAD_KEYS
 * string into per-button PS3 digital masks (CELL_PAD_CTRL_*). */
void parse_pad_keys_mouse_bindings(const char* pad_keys, unsigned out_masks[5]);

/* Dependency-injection hooks so the input controller state machine can be unit-tested
 * without linking SDL2, ps3recomp's cellPad runtime, or guest RAM. */
struct InputHostOps {
    void (*set_host_hold)(int hold) = nullptr;
    void (*set_mouse_buttons)(unsigned mask) = nullptr;
    void (*send_mouse_wheel)(int notches) = nullptr;
    void (*set_stick)(int stick, uint8_t x, uint8_t y, unsigned reads) = nullptr;
    int  (*keys_out)(void) = nullptr;
    int  (*no_user_input)(void) = nullptr;
    unsigned (*pad_triggers_held)(void) = nullptr;
    const char* (*get_pad_keys)(void) = nullptr;
    int  (*set_relative_mouse)(void* hwnd, int on) = nullptr;
    int  (*set_drag_capture)(void* hwnd, int on) = nullptr;
    int  (*set_cursor_hidden)(void* hwnd, int hide) = nullptr;
    uint64_t (*now_us)(void) = nullptr;

    /* Optional Tier-1 in-game menu mouse bridge */
    bool     (*ui_menu_active)(void) = nullptr;
    void     (*ui_menu_viewport)(unsigned w, unsigned h) = nullptr;
    void     (*ui_menu_move)(float wx, float wy) = nullptr;
    bool     (*ui_menu_lclick)(float wx, float wy) = nullptr;
    void     (*ui_menu_lbutton_up)(void) = nullptr;
    bool     (*ui_menu_rclick)(void) = nullptr;
    bool     (*ui_menu_wheel)(int notches) = nullptr;
    bool     (*ui_menu_wheel_ex)(int notches, unsigned mods) = nullptr;
    uint8_t  (*ui_decoration_mode)(void) = nullptr;
    void     (*ui_decoration_drag)(uint8_t kind, float dx, float dy, unsigned mods) = nullptr;
    bool     (*ui_decoration_nudge)(uint8_t action, unsigned mods) = nullptr;
    unsigned (*query_mod_keys)(void) = nullptr;
    unsigned (*ui_menu_poll_pad)(void) = nullptr;
    void     (*ui_menu_reset_pulses)(void) = nullptr;
    bool     (*query_window_size)(void* hwnd, unsigned* out_w, unsigned* out_h) = nullptr;
    bool     (*query_lock_sight)(CameraSightSample* out) = nullptr;
    bool     (*query_gyro)(float out_rad_s[3], bool want_enabled) = nullptr;
};

/* Pure cursor-visibility policy (unit-tested standalone):
 *  - Always SHOW cursor when the Overed Hub or in-game ESC/F1 overlay is open.
 *  - Always HIDE cursor when relative mouse-look capture is active.
 *  - When KB+M Controls are OFF: HIDE cursor in-game (shown only in Hub/Overlay).
 *  - When KB+M Controls are ON and Mouse-Look Camera is OFF: HIDE cursor during
 *    active 3D gameplay (when not in an interactive menu), SHOW in Garage/menus.
 *  - When KB+M Controls are ON and Mouse-Look Camera is ON: SHOW when uncaptured. */
bool compute_cursor_should_hide(bool overlay_visible,
                                bool kbm_enabled,
                                bool mouse_look,
                                bool mouse_menus,
                                bool captured,
                                bool menu_active,
                                bool in_3d);

/* Core controller state machine (owned as a singleton by OveredV, or instantiated in tests). */
class InputController {
public:
    explicit InputController(const InputHostOps& ops);

    void set_config(const MouseLookConfig& cfg);
    MouseLookConfig config() const;

    /* Called when the pre-boot launcher or in-game overlay (Esc / L3+R3) opens or closes.
     * Window thread passes hwnd != nullptr so OS mouse capture is released synchronously. */
    void set_overlay_visible(bool visible, void* hwnd = nullptr);
    bool overlay_visible() const;
    bool mouse_captured() const;
    bool cursor_hidden() const;
    unsigned mouse_buttons_mask() const;
    AimReticleState aim_reticle() const;

    /* Called from overlay_wndproc on the window thread ONLY while overlay is hidden.
     * Returns 1 if the message was consumed (F2 capture toggle, Esc capture release,
     * capture click, weapon mouse buttons, or Tier-1 menu clicks). */
    int handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp);

    /* Called from cellPadGetData(0) via g_pad_title_hook. Drives right-stick output
     * (Chase Reticle or fixed Direct Stick) and returns any pending Tier-1 menu
     * button pulse mask to OR into port 0 digital buttons. */
    unsigned poll_pad_hook();

    /* Force-release mouse capture and clear all held buttons/deltas (window thread). */
    void release_capture(void* hwnd);

private:
    void set_capture(void* hwnd, bool on);
    void clear_mouse_state(void* hwnd = nullptr);
    void start_orbit_drag(void* hwnd, unsigned btn, int x, int y,
                          int stick = 1, uint8_t decor_kind = 0);
    void clear_orbit_drag(void* hwnd = nullptr, bool release_os = true);
    unsigned current_mod_keys() const;
    void apply_chase_delta(int dx, int dy);
    bool is_3d_gameplay_active(CameraSightSample* out_cam = nullptr) const;
    void poll_orbit_drag(float dt);
    void poll_gyro_aim(const CameraSightSample& cam, bool in_3d_active);
    void sync_menu_handoff(void* hwnd, bool menu_active, bool in_3d);
    void sync_cursor_visibility(void* hwnd, bool menu_active, bool in_3d);
    void record_mouse_motion(bool has_xy, int x, int y);
    bool keys_out_pointer_active(bool has_xy = false, int x = 0, int y = 0) const;
    unsigned keys_out_combat_buttons() const;

    InputHostOps    ops_;
    MouseLookConfig cfg_;
    bool            overlay_visible_            = false;
    bool            captured_                   = false;
    bool            os_relative_                = false;
    bool            cursor_hidden_              = false;
    bool            restore_capture_after_menu_ = false;
    bool            menu_was_active_            = false;
    bool            stick_active_               = false;
    unsigned        mouse_mask_                 = 0;

    /* Non-combat (Workshop / Garage / View Mode / Decoration Canvas) click-drag state */
    bool            orbit_drag_active_          = false;
    bool            orbit_drag_captured_        = false;
    unsigned        orbit_drag_btn_             = 0; /* 1=LMB, 2=MMB, 3=RMB */
    int             orbit_drag_stick_           = 1; /* 0=L-Stick, 1=R-Stick, -1=Emblem direct */
    uint8_t         orbit_drag_decor_kind_      = 0; /* DecorDragKind when stick == -1 */
    bool            orbit_drag_moved_           = false;
    int             orbit_anchor_x_             = 0;
    int             orbit_anchor_y_             = 0;
    int             orbit_prev_x_               = 0;
    int             orbit_prev_y_               = 0;
    int             orbit_cur_x_                = 0;
    int             orbit_cur_y_                = 0;
    bool            orbit_stick_active_         = false;
    int             orbit_stick_idx_            = 1;
    uint64_t        orbit_last_poll_us_         = 0;

    /* Chase Reticle turn-target offset (virtual 1280x720 px relative to anchor) */
    float           aim_x_                      = 0.0f;
    float           aim_y_                      = 0.0f;
    uint64_t        last_chase_input_us_        = 0;

    /* Live CLockSightManager coupling state */
    bool            cam_valid_                  = false;
    bool            cam_coupled_                = false;
    bool            scan_mode_                  = false;
    bool            sniper_mode_                = false;
    bool            zoomed_                     = false;
    float           prev_cam_yaw_               = 0.0f;
    float           prev_cam_pitch_             = 0.0f;
    uint64_t        prev_cam_seq_               = 0;
    float           cam_dt_                     = 0.0f;
    float           anchor_x_                   = 640.0f;
    float           anchor_y_                   = 360.0f;
    float           reticle_x_                  = 640.0f;
    float           reticle_y_                  = 360.0f;

    /* Direct Stick leaky velocity accumulator (counts & counts/sec) */
    int             accum_dx_                   = 0;
    int             accum_dy_                   = 0;
    float           vel_x_                      = 0.0f;
    float           vel_y_                      = 0.0f;
    float           zoom_scale_                 = 1.0f;
    bool            gyro_stick_active_          = false;

    uint64_t        last_poll_us_               = 0;
    int             wheel_rem_                  = 0;

    /* Steam Deck / keys_out real-pointer activity tracking (distinguishes genuine
     * mouse/trackpad/touch input from Steam Desktop Layout lizard-mode R2->LMB). */
    bool            have_mouse_pos_             = false;
    bool            mouse_motion_seen_          = false;
    int             last_mouse_x_               = 0;
    int             last_mouse_y_               = 0;
#ifdef _WIN32
    int             win_center_x_               = 0;
    int             win_center_y_               = 0;
    bool            have_win_center_            = false;
#endif
};

/* Pure procedural 32x32 RGBA bitmap generator for the ACV orange chevron/caret
 * hardware mouse cursor (hotspot at (2, 2), RGBA byte order). */
void generate_chevron_cursor_rgba(uint8_t* out_rgba, int size = 32);

/* Edge-triggered gamepad overlay chord detector with optional hold duration and debounce. */
struct StickChordState {
    bool     latched = false;
    bool     holding = false;
    uint64_t press_start_us = 0;
    uint64_t last_toggle_us = 0;

    bool update(bool chord_pressed, uint64_t now_us, uint64_t hold_us = 0)
    {
        if (!chord_pressed) {
            latched = false;
            holding = false;
            press_start_us = 0;
            return false;
        }
        if (latched) return false;
        if (hold_us > 0) {
            if (!holding) {
                holding = true;
                press_start_us = now_us;
                return false;
            }
            if (now_us < press_start_us || (now_us - press_start_us) < hold_us) {
                return false;
            }
        }
        latched = true;
        holding = false;
        if (last_toggle_us != 0 && now_us >= last_toggle_us && (now_us - last_toggle_us) < 250000ull) {
            return false;
        }
        last_toggle_us = now_us;
        return true;
    }

    void reset()
    {
        latched = false;
        holding = false;
        press_start_us = 0;
    }
};

/* Global runtime API used by acv_config.cpp and acv_menu.cpp. */
struct LauncherConfig;
void            input_init(const LauncherConfig& cfg);
void            input_apply_config(const LauncherConfig& cfg);
void            input_set_overlay_visible(bool visible, void* hwnd = nullptr);
bool            input_is_mouse_captured();
AimReticleState input_get_aim_reticle();
int             input_handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp);
bool            input_query_window_size(void* hwnd, unsigned* out_w, unsigned* out_h);
/* Poll physical gamepads for the configured overlay shortcut chord; returns true once per trigger. */
bool            input_poll_stick_chord_toggle();
/* Enable/disable pre-boot SDL2 game controller polling (before cellPadInit runs on Linux). */
void            input_set_preboot_gamepad_active(bool active);
/* Returns true if at least one physical gamepad is currently attached/connected. */
bool            input_has_connected_gamepad(bool is_preboot);
/* Poll physical gamepads (SDL2 on Linux/Deck; XInput + Sony HID on Windows) into MenuPadBits. */
uint32_t        input_poll_menu_gamepad_raw(bool is_preboot);
/* Poll all 16 raw physical gamepad buttons (CELL_PAD_CTRL_* bits 0..15, pre-PAD_MAP)
 * for interactive gamepad button remapping in the Controls menu. */
uint16_t        input_poll_raw_gamepad_buttons(bool is_preboot);
/* Monotonic host microsecond clock for menu input repeaters. */
uint64_t        input_now_us();
/* Register a lightweight callback polled from cellPadGetData(0) so menu pad-release
 * guards still clear promptly even if the game pauses rendering while waiting on input. */
void            input_set_pad_release_guard_hook(void (*cb)());
/* Post an overlay toggle event safely onto the window thread (Linux SDL / Windows Win32). */
void            input_post_overlay_toggle(void* hwnd);
/* Install / apply the custom ACV orange chevron cursor on the window thread.
 * Returns 1 if a WM_SETCURSOR message was handled (Windows), 0 otherwise. */
int             input_apply_custom_cursor(void* hwnd, unsigned msg, long long lp, long long* result);
/* Copy / paste UTF-8 text via the OS clipboard (SDL2 + Wayland/X11 fallback on Linux, Win32 on Windows). */
void            input_note_window_thread();
bool            input_set_clipboard_text(const char* text);
std::string     input_get_clipboard_text();
/* Modifier state helpers for keyboard shortcuts (Ctrl+V / Ctrl+C / Shift+Insert / Decoration canvas). */
bool            input_ctrl_held();
bool            input_shift_held();
bool            input_alt_held();

/* Returns true when cellPad keyboard polling should suppress a Win32 VK because the
 * active decoration canvas (dmode: 1=EmblemEdit, 3=DecalPaste, 4=DecalPreview) consumes
 * that key for direct incremental stepping or modifier+wheel/drag gestures. */
inline bool should_suppress_pad_key_for_decor(uint8_t dmode, int vk)
{
    if (dmode == 0u) return false;
    const bool is_mod = (vk == 0x10 || vk == 0xA0 || vk == 0xA1 || /* Shift */
                         vk == 0x11 || vk == 0xA2 || vk == 0xA3 || /* Ctrl  */
                         vk == 0x12 || vk == 0xA4 || vk == 0xA5);  /* Alt   */
    if (dmode == 1u /* EmblemEdit */) {
        return is_mod;
    }
    if (dmode == 3u /* DecalPaste */ || dmode == 4u /* DecalPreview */) {
        if (is_mod) return true;
        switch (vk) {
        case 0x25: /* VK_LEFT */
        case 0x26: /* VK_UP */
        case 0x27: /* VK_RIGHT */
        case 0x28: /* VK_DOWN */
        case 'Q':
        case 'E':
        case 'R':
        case 'F':
            return true;
        default:
            return false;
        }
    }
    return false;
}

} // namespace acv
