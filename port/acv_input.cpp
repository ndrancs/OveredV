#include "acv_input.h"
#include "acv_config.h"
#include "acv_glyphs.h"
#include "acv_menu_nav.h"
#include "acv_ui_mouse.h"
#ifndef ACV_INPUT_UNIT_TEST
#  include "acv_camera.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#ifndef ACV_INPUT_UNIT_TEST
#  ifndef _WIN32
#    include <cerrno>
#    include <fcntl.h>
#    include <poll.h>
#    include <signal.h>
#    include <string_view>
#    include <sys/syscall.h>
#    include <sys/wait.h>
#    include <unistd.h>
#    include <vector>
extern char** environ;
#    if defined(__has_include)
#      if __has_include(<SDL.h>)
#        include <SDL.h>
#      else
#        include <SDL2/SDL.h>
#      endif
#    else
#      include <SDL2/SDL.h>
#    endif
#  else
#    ifndef NOMINMAX
#      define NOMINMAX
#    endif
#    ifndef WIN32_LEAN_AND_MEAN
#      define WIN32_LEAN_AND_MEAN
#    endif
#    include <windows.h>
#  endif

extern "C" {
void cellPad_set_host_hold(int hold);
void cellPad_host_mouse_buttons(unsigned mask);
void cellPad_host_mouse_wheel(int notches);
void cellPad_host_stick(int stick, unsigned char x, unsigned char y, unsigned reads);
int  cellPad_host_keys_out(void);
int  cellPad_host_pads_on(void);
int  cellPad_host_controllers(char* out, int n);
extern unsigned (*g_pad_title_hook)(void);
extern int (*g_pad_key_suppress_hook)(int vk);
extern volatile unsigned g_pad0_buttons;
/* Matches ps3recomp/libs/input/pad_hid_sony.h (raw HID on Windows, SDL open controllers on Linux). */
struct PadHidSonyState {
    uint16_t buttons;
    uint8_t  lx, ly, rx, ry;
    uint8_t  l2, r2;
    uint8_t  slot;
};
int  pad_hid_sony_poll(PadHidSonyState* out, int max);
#ifndef _WIN32
void rsx_d3d12_sdl_sync_pad_now(void);
#endif
}
#endif

namespace acv {

namespace {

enum : unsigned {
    kMsgSize            = 0x0005,
    kMsgSetFocus        = 0x0007,
    kMsgKillFocus       = 0x0008,
    kMsgInput           = 0x00FF, /* WM_INPUT (Win32 Raw Input mouse deltas) */
    kMsgKeyDown         = 0x0100,
    kMsgMouseMove       = 0x0200,
    kMsgLButtonDown     = 0x0201,
    kMsgLButtonUp       = 0x0202,
    kMsgRButtonDown     = 0x0204,
    kMsgRButtonUp       = 0x0205,
    kMsgMButtonDown     = 0x0207,
    kMsgMButtonUp       = 0x0208,
    kMsgMouseWheel      = 0x020A,
    kMsgXButtonDown     = 0x020B,
    kMsgXButtonUp       = 0x020C,
    kMsgCaptureChanged  = 0x0215,
    kMsgMouseLeave      = 0x02A3,
    kMsgRsxMouseMotion  = 0x8053, /* WM_RSX_MOUSE_MOTION = WM_APP + 0x53 */
};

enum : unsigned {
    kVkEscape   = 0x1B,
    kVkLeft     = 0x25,
    kVkUp       = 0x26,
    kVkRight    = 0x27,
    kVkDown     = 0x28,
    kVkKeyE     = 0x45,
    kVkKeyF     = 0x46,
    kVkKeyQ     = 0x51,
    kVkKeyR     = 0x52,
    kVkF2       = 0x71,
    kVkOemPlus  = 0xBB,
    kVkOemMinus = 0xBD,
    kVkOemLBrk  = 0xDB,
    kVkOemRBrk  = 0xDD,
};

constexpr uint64_t kPollMinIntervalUs = 5000;   /* <= 200 Hz cadence; blocks <5ms duplicate drains while clearing 120 Hz (8.33ms) */
#ifdef _WIN32
std::atomic<bool> g_win32_raw_mouse_active{false};
#endif
constexpr uint64_t kPollIdleResetUs   = 60000;  /* treat motion after >60 ms pause as a fresh 30 Hz stroke */
constexpr uint64_t kMicroAccumHoldUs  = 140000; /* preserve slow 1-count/frame micro-aim deltas across polls */
constexpr float    kDirectDecayTauSec = 0.036f; /* short leaky tail so micro-gaps between OS reports never zero stick */
constexpr float    kDirectStopCps     = 14.0f;  /* velocity cutoff (counts/sec) to snap direct stick cleanly to 128 */
constexpr float    kReversalBrake     = 1.35f;  /* extra responsiveness when reversing turn direction */

uint8_t clamp_stick_byte(float v)
{
    if (v <= 0.0f) return 0;
    if (v >= 255.0f) return 255;
    return static_cast<uint8_t>(std::lround(v));
}

float wrap_delta_deg(float d)
{
    if (!std::isfinite(d)) return 0.0f;
    return std::remainderf(d, 360.0f);
}

StickBytePair map_vector_to_stick(float vx, float vy, float mag, float deadzone, float gamma)
{
    StickBytePair out{};
    if (mag < 1e-5f) return out;

    const float dz     = std::clamp(deadzone, 0.0f, 0.50f);
    const float norm   = std::min(1.0f, mag);
    const float curved = std::pow(norm, std::clamp(gamma, 0.35f, 1.50f));

    const float ux  = vx / mag;
    const float uy  = vy / mag;
    const float aux = std::fabs(ux);
    const float auy = std::fabs(uy);

    /* Convex monotonic soft-axial deadzone compensation:
     * 1) Compute minimum deadzone-cleared floor (fx, fy) strictly inside the unit disk,
     *    smoothly lifting active minor axes past ACV's inner axial deadzone.
     * 2) Compute full-deflection circular endpoint (ex, ey) with ex >= fx, ey >= fy,
     *    and hypot(ex, ey) == 1.0 (projecting the major axis cleanly if the minor floor
     *    exceeds |u|).
     * 3) Linearly interpolate (fx, fy) -> (ex, ey) by `curved`: guaranteed monotonically
     *    non-decreasing on BOTH axes for every direction and strictly inside the unit disk
     *    without post-normalization. */
    auto axis_floor = [&](float au) -> float {
        if (au < 1e-6f) return 0.0f;
        const float t  = std::clamp((au - 0.04f) / 0.22f, 0.0f, 1.0f);
        const float st = t * t * (3.0f - 2.0f * t);
        return std::max(dz * au, st * (dz * 0.85f));
    };

    const float fx = axis_floor(aux);
    const float fy = axis_floor(auy);
    float ex = std::max(aux, fx);
    float ey = std::max(auy, fy);
    if (ex > aux && ey <= auy) {
        ey = std::sqrt(std::max(0.0f, 1.0f - ex * ex));
        if (ey < fy) ey = fy;
    } else if (ey > auy && ex <= aux) {
        ex = std::sqrt(std::max(0.0f, 1.0f - ey * ey));
        if (ex < fx) ex = fx;
    }

    const float mag_x = fx + (ex - fx) * curved;
    const float mag_y = fy + (ey - fy) * curved;
    const float ox    = (ux < 0.0f) ? -mag_x : mag_x;
    const float oy    = (uy < 0.0f) ? -mag_y : mag_y;

    out.x = (aux < 1e-6f) ? 128 : clamp_stick_byte(127.5f + ox * 127.5f);
    out.y = (auy < 1e-6f) ? 128 : clamp_stick_byte(127.5f + oy * 127.5f);
    out.active = (out.x != 128 || out.y != 128);
    return out;
}

} // namespace

StickBytePair compute_mouse_stick(int dx, int dy, float dt_sec, const MouseLookConfig& cfg)
{
    StickBytePair out{};
    if (!cfg.enabled || !cfg.mouse_look || (dx == 0 && dy == 0)) {
        return out;
    }

    const float dt    = std::clamp(dt_sec, 0.008f, 0.050f);
    const float sens  = std::clamp(cfg.sensitivity, 25, 300) / 100.0f;
    const float ymul  = std::clamp(cfg.y_scale, 50, 200) / 100.0f;
    const float scale = (sens * cfg.base_gain) / dt;

    const float sx  = static_cast<float>(dx) * scale;
    const float sy  = static_cast<float>(dy) * scale * ymul * (cfg.invert_y ? -1.0f : 1.0f);
    const float mag = std::hypot(sx, sy);
    return map_vector_to_stick(sx, sy, mag, cfg.deadzone, cfg.gamma);
}

StickBytePair compute_chase_stick(float aim_x, float aim_y, const MouseLookConfig& cfg)
{
    StickBytePair out{};
    if (!cfg.enabled || !cfg.mouse_look) {
        return out;
    }

    const float r = std::hypot(aim_x, aim_y);
    const float stop_px = std::max(0.5f, cfg.chase_stop_px);
    if (r < stop_px) {
        return out;
    }

    const float elastic = std::clamp(cfg.chase_elasticity, 25, 200) / 100.0f;
    const float full_px = std::max(stop_px + 4.0f, cfg.chase_full_px * elastic);
    const float norm    = std::min(1.0f, (r - stop_px) / (full_px - stop_px));
    return map_vector_to_stick(aim_x / r * norm, aim_y / r * norm, norm, cfg.deadzone, cfg.gamma);
}

std::string vk_or_mouse_to_pad_key_name(unsigned msg, unsigned long long wp)
{
    /* Mouse button messages */
    if (msg == 0x0201u /* WM_LBUTTONDOWN */) return "mouse1";
    if (msg == 0x0204u /* WM_RBUTTONDOWN */) return "mouse2";
    if (msg == 0x0207u /* WM_MBUTTONDOWN */) return "mouse3";
    if (msg == 0x020Bu /* WM_XBUTTONDOWN */) {
        const unsigned xbtn = static_cast<unsigned>((wp >> 16) & 0xFFFFu);
        if (xbtn == 1u) return "mouse4";
        if (xbtn == 2u) return "mouse5";
        return {};
    }
    if (msg != 0x0100u /* WM_KEYDOWN */) return {};

    /* Reject reserved overlay, capture, & screenshot hotkeys (Esc, F1, F2, F12). */
    const unsigned vk = static_cast<unsigned>(wp & 0xFFFFu);
    if (vk == 0x1Bu || vk == 0x70u || vk == 0x71u || vk == 0x7Bu) return {};

    if (vk >= 'A' && vk <= 'Z') {
        return std::string(1, static_cast<char>(vk - 'A' + 'a'));
    }
    if (vk >= '0' && vk <= '9') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= 0x72u && vk <= 0x7Au) { /* F3..F11 */
        return "f" + std::to_string(static_cast<int>(vk - 0x70u + 1u));
    }
    switch (vk) {
    case 0x08u: return "backspace";
    case 0x09u: return "tab";
    case 0x0Du: return "enter";
    case 0x10u: return "lshift";
    case 0x11u: return "lctrl";
    case 0x12u: return "lalt";
    case 0x14u: return "capslock";
    case 0x20u: return "space";
    case 0x21u: return "pageup";
    case 0x22u: return "pagedown";
    case 0x23u: return "end";
    case 0x24u: return "home";
    case 0x25u: return "left";
    case 0x26u: return "up";
    case 0x27u: return "right";
    case 0x28u: return "down";
    case 0x2Du: return "insert";
    case 0x2Eu: return "delete";
    case 0xA0u: return "lshift";
    case 0xA1u: return "rshift";
    case 0xA2u: return "lctrl";
    case 0xA3u: return "rctrl";
    case 0xA4u: return "lalt";
    case 0xA5u: return "ralt";
    case 0xBAu: return "semicolon";
    case 0xBBu: return "equals";
    case 0xBCu: return "comma";
    case 0xBDu: return "minus";
    case 0xBEu: return "period";
    case 0xBFu: return "slash";
    case 0xC0u: return "grave";
    case 0xDBu: return "lbracket";
    case 0xDCu: return "backslash";
    case 0xDDu: return "rbracket";
    case 0xDEu: return "apostrophe";
    default:    return {};
    }
}

float compute_zoom_sens_scale(const CameraSightSample& cam, const MouseLookConfig& cfg)
{
    const int zs = std::clamp(cfg.zoom_sensitivity, 25, 200);
    if (zs == 100 || !cam.active) return 1.0f;
    float t_fov = 0.0f;
    if (cam.camera_fov_deg > 1.0f && cam.camera_fov_deg < 32.0f) {
        t_fov = std::clamp((32.0f - cam.camera_fov_deg) / 12.0f, 0.0f, 1.0f);
    }
    float t_ppd = 0.0f;
    if (cam.px_per_deg > 20.0f) {
        t_ppd = std::clamp((cam.px_per_deg - 20.0f) / 16.0f, 0.0f, 1.0f);
    }
    const float zt = std::max(t_fov, t_ppd);
    const float target = static_cast<float>(zs) / 100.0f;
    return 1.0f + zt * (target - 1.0f);
}

StickBytePair compute_gyro_stick(float pitch_rad_s, float yaw_rad_s,
                                 float zoom_scale, const MouseLookConfig& cfg)
{
    StickBytePair out{};
    if (cfg.gyro_mode == GyroAimMode::Off) return out;
    if (!std::isfinite(pitch_rad_s) || !std::isfinite(yaw_rad_s)) return out;

    /* SDL_SENSOR_GYRO convention (Steam Deck, DualSense, Switch Pro):
     *   pitch_rad_s > 0 => tilt up (screen Y negative)
     *   yaw_rad_s   > 0 => turn left (screen X negative) */
    const float mag = std::hypot(pitch_rad_s, yaw_rad_s);
    constexpr float kGyroDeadbandRadS = 0.018f; /* ~1.0 deg/s filters stationary IMU noise */
    if (mag <= kGyroDeadbandRadS) return out;

    const float eff_mag = mag - kGyroDeadbandRadS;
    const float scale_d = eff_mag / mag;
    const float sens    = (std::clamp(cfg.gyro_sensitivity, 25, 300) / 100.0f) *
                          std::clamp(zoom_scale, 0.25f, 2.0f);
    /* ~2.2 rad/s (~126 deg/s) wrist flick saturates full stick at 100% gyro sensitivity. */
    constexpr float kFullRadS = 2.2f;
    const float gx = (-yaw_rad_s * scale_d) * (sens / kFullRadS);
    const float gy = (-pitch_rad_s * scale_d) * (sens / kFullRadS) * (cfg.gyro_invert_y ? -1.0f : 1.0f);
    const float norm = std::min(1.0f, std::hypot(gx, gy));
    if (norm < 1e-4f) return out;
    return map_vector_to_stick(gx, gy, norm, cfg.deadzone, cfg.gamma);
}

InputController::InputController(const InputHostOps& ops) : ops_(ops) {}

void InputController::set_config(const MouseLookConfig& cfg)
{
    const bool mode_changed = (cfg_.chase_reticle != cfg.chase_reticle);
    cfg_ = cfg;
    cfg_.sensitivity      = std::clamp(cfg_.sensitivity, 25, 300);
    cfg_.zoom_sensitivity = std::clamp(cfg_.zoom_sensitivity, 25, 200);
    cfg_.y_scale          = std::clamp(cfg_.y_scale, 50, 200);
    cfg_.chase_elasticity = std::clamp(cfg_.chase_elasticity, 25, 200);
    cfg_.gyro_sensitivity = std::clamp(cfg_.gyro_sensitivity, 25, 300);
    cfg_.deadzone         = std::clamp(cfg_.deadzone, 0.0f, 0.50f);
    cfg_.gamma            = std::clamp(cfg_.gamma, 0.35f, 1.50f);
    if (cfg_.gyro_mode == GyroAimMode::Off) {
        if (ops_.query_gyro) {
            float dummy[3] = {};
            ops_.query_gyro(dummy, false);
        }
        if (gyro_stick_active_) {
            gyro_stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
    }
    if (mode_changed) {
        aim_x_ = 0.0f;
        aim_y_ = 0.0f;
        last_chase_input_us_ = 0;
        cam_valid_ = false;
        cam_dt_ = 0.0f;
        vel_x_ = 0.0f;
        vel_y_ = 0.0f;
        accum_dx_ = 0;
        accum_dy_ = 0;
    }
    if (!cfg_.enabled || !cfg_.mouse_look) {
        restore_capture_after_menu_ = false;
        if (captured_ || os_relative_) {
            clear_mouse_state();
            captured_ = false;
            if (os_relative_) {
                os_relative_ = false;
                if (ops_.set_relative_mouse) ops_.set_relative_mouse(nullptr, 0);
            }
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        } else if (stick_active_) {
            stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
        if (!cfg_.enabled && mouse_mask_ != 0) {
            clear_mouse_state();
        }
    }
    const bool menu_active = ops_.ui_menu_active && ops_.ui_menu_active();
    const bool in_3d       = is_3d_gameplay_active();
    sync_cursor_visibility(nullptr, menu_active, in_3d);
}

bool compute_cursor_should_hide(bool overlay_visible,
                                bool kbm_enabled,
                                bool mouse_look,
                                bool mouse_menus,
                                bool captured,
                                bool menu_active,
                                bool in_3d)
{
    if (overlay_visible) return false;
    if (captured) return true;
    if (!kbm_enabled) return true;
    if (!mouse_look) {
        const bool interactive_menu = mouse_menus && menu_active;
        return in_3d && !interactive_menu;
    }
    return false;
}

void InputController::sync_cursor_visibility(void* hwnd, bool menu_active, bool in_3d)
{
    const bool want_hide = compute_cursor_should_hide(
        overlay_visible_, cfg_.enabled, cfg_.mouse_look, cfg_.mouse_menus,
        captured_, menu_active, in_3d);
    if (want_hide != cursor_hidden_) {
        cursor_hidden_ = want_hide;
        if (ops_.set_cursor_hidden) {
            ops_.set_cursor_hidden(hwnd, want_hide ? 1 : 0);
        }
    }
}

MouseLookConfig InputController::config() const
{
    return cfg_;
}

void InputController::start_orbit_drag(void* hwnd, unsigned btn, int x, int y,
                                       int stick, uint8_t decor_kind)
{
    if (orbit_stick_active_ && orbit_stick_idx_ != stick) {
        orbit_stick_active_ = false;
        if (ops_.set_stick) ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
    }
    orbit_drag_active_     = true;
    orbit_drag_btn_        = btn;
    orbit_drag_stick_      = stick;
    orbit_drag_decor_kind_ = decor_kind;
    orbit_drag_moved_      = false;
    orbit_anchor_x_        = x;
    orbit_anchor_y_        = y;
    orbit_prev_x_          = x;
    orbit_prev_y_          = y;
    orbit_cur_x_           = x;
    orbit_cur_y_           = y;
    if (!orbit_drag_captured_ && ops_.set_drag_capture) {
        orbit_drag_captured_ = true;
        if (ops_.set_drag_capture(hwnd, 1) != 0) {
            orbit_drag_captured_ = false;
        }
    }
}

void InputController::clear_orbit_drag(void* hwnd, bool release_os)
{
    const bool had_capture = orbit_drag_captured_;
    orbit_drag_active_     = false;
    orbit_drag_captured_   = false;
    orbit_drag_btn_        = 0;
    orbit_drag_stick_      = 1;
    orbit_drag_decor_kind_ = 0;
    orbit_drag_moved_      = false;
    orbit_anchor_x_        = 0;
    orbit_anchor_y_        = 0;
    orbit_prev_x_          = 0;
    orbit_prev_y_          = 0;
    orbit_cur_x_           = 0;
    orbit_cur_y_           = 0;
    orbit_last_poll_us_    = 0;
    if (had_capture && release_os && ops_.set_drag_capture) {
        ops_.set_drag_capture(hwnd, 0);
    }
    if (orbit_stick_active_) {
        orbit_stick_active_ = false;
        if (ops_.set_stick) ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
    }
}

unsigned InputController::current_mod_keys() const
{
    return ops_.query_mod_keys ? ops_.query_mod_keys() : 0u;
}

void InputController::clear_mouse_state(void* hwnd)
{
    mouse_mask_          = 0;
    aim_x_               = 0.0f;
    aim_y_               = 0.0f;
    last_chase_input_us_ = 0;
    cam_valid_    = false;
    cam_coupled_  = false;
    scan_mode_    = false;
    cam_dt_       = 0.0f;
    anchor_x_     = 640.0f;
    anchor_y_     = 360.0f;
    reticle_x_    = 640.0f;
    reticle_y_    = 360.0f;
    accum_dx_     = 0;
    accum_dy_     = 0;
    vel_x_        = 0.0f;
    vel_y_        = 0.0f;
    wheel_rem_    = 0;
    stick_active_ = false;
    clear_orbit_drag(hwnd);
#ifdef _WIN32
    have_win_center_ = false;
#endif
    if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
}

void parse_pad_keys_mouse_bindings(const char* pad_keys, unsigned out_masks[5])
{
    for (int i = 0; i < 5; ++i) out_masks[i] = 0u;
    if (!pad_keys || !*pad_keys) return;

    auto ieq = [](const char* s, size_t n, const char* lit) -> bool {
        size_t k = 0;
        while (k < n && lit[k]) {
            char c = s[k];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c | 0x20);
            if (c != lit[k]) return false;
            ++k;
        }
        return k == n && lit[k] == '\0';
    };

    static constexpr const char* kPadNames[16] = {
        "select", "l3", "r3", "start",
        "up", "right", "down", "left",
        "l2", "r2", "l1", "r1",
        "triangle", "circle", "cross", "square",
    };

    uint8_t target_mouse[16]{};
    const char* p = pad_keys;
    while (*p) {
        while (*p == ',' || *p == ' ' || *p == ';') ++p;
        if (!*p) break;
        const char* end = p;
        while (*end && *end != ',' && *end != ' ' && *end != ';') ++end;
        const char* eq = p;
        while (eq < end && *eq != '=') ++eq;
        if (eq < end) {
            int target = -1;
            const size_t tlen = static_cast<size_t>(eq - p);
            for (int t = 0; t < 16; ++t) {
                if (ieq(p, tlen, kPadNames[t])) {
                    target = t;
                    break;
                }
            }
            if (target >= 0) {
                target_mouse[target] = 0u;
                int nbind = 0;
                const char* v = eq + 1;
                while (v < end && nbind < 4) {
                    const char* alt = v;
                    while (alt < end && *alt != '|') ++alt;
                    const size_t alen = static_cast<size_t>(alt - v);
                    /* Plain non-menu, non-chord mouse1..mouse5 bindings only, respecting
                     * cellPad's PAD_BIND_MAX (4) per-target binding cap. */
                    bool has_plus = false;
                    for (const char* q = v; q < alt; ++q) {
                        if (*q == '+') { has_plus = true; break; }
                    }
                    const bool is_menu = (alen > 5 && ieq(v, 5, "menu:"));
                    const bool is_none = (!is_menu && !has_plus && ieq(v, alen, "none"));
                    if (alen > 0 && !is_none) {
                        ++nbind;
                        if (!has_plus && !is_menu && alen == 6 && ieq(v, 5, "mouse") &&
                            v[5] >= '1' && v[5] <= '5') {
                            const unsigned idx = static_cast<unsigned>(v[5] - '1');
                            target_mouse[target] |= static_cast<uint8_t>(1u << idx);
                        }
                    }
                    v = (alt < end) ? (alt + 1) : end;
                }
            }
        }
        p = end;
    }

    for (int t = 0; t < 16; ++t) {
        for (unsigned m = 0; m < 5u; ++m) {
            if (target_mouse[t] & (1u << m)) {
                out_masks[m] |= (1u << t);
            }
        }
    }
}

void InputController::record_mouse_motion(bool has_xy, int x, int y)
{
    if (has_xy) {
        if (!have_mouse_pos_ || x != last_mouse_x_ || y != last_mouse_y_) {
            last_mouse_x_ = x;
            last_mouse_y_ = y;
            have_mouse_pos_ = true;
            mouse_motion_seen_ = true;
        }
    } else {
        mouse_motion_seen_ = true;
    }
}

bool InputController::keys_out_pointer_active(bool has_xy, int x, int y) const
{
    if (!(ops_.keys_out && ops_.keys_out())) return true;
    if (captured_ || orbit_drag_active_) return true;
    if (mouse_motion_seen_) return true;
    if (has_xy && have_mouse_pos_ && (x != last_mouse_x_ || y != last_mouse_y_)) {
        return true;
    }
    return false;
}

unsigned InputController::keys_out_combat_buttons() const
{
    if (!(ops_.keys_out && ops_.keys_out()) || mouse_mask_ == 0u) return 0u;
    if (!ops_.get_pad_keys) return 0u;
    unsigned map[5]{};
    parse_pad_keys_mouse_bindings(ops_.get_pad_keys(), map);
    unsigned bits = 0u;
    for (unsigned m = 0; m < 5u; ++m) {
        if (mouse_mask_ & (1u << m)) bits |= map[m];
    }
    return bits;
}

void InputController::set_capture(void* hwnd, bool on)
{
    if (on) {
        if (overlay_visible_ || !cfg_.enabled || !cfg_.mouse_look) return;
        if (ops_.no_user_input && ops_.no_user_input()) return;
        if (ops_.keys_out && ops_.keys_out() && !keys_out_pointer_active()) {
            return;
        }
        if (captured_) return;
        /* Commit capture flags before calling into OS relative-mouse setup so any
         * synchronous Win32 WM_SETCURSOR fired by SetCursorPos/ClipCursor sees the
         * captured state immediately and hides the cursor without racing or deadlocking. */
        captured_ = true;
        os_relative_ = true;
        if (ops_.set_relative_mouse && ops_.set_relative_mouse(hwnd, 1) != 0) {
            captured_ = false;
            os_relative_ = false;
            return;
        }
        aim_x_ = 0.0f;
        aim_y_ = 0.0f;
        last_chase_input_us_ = 0;
        cam_valid_ = false;
        cam_dt_ = 0.0f;
        accum_dx_ = 0;
        accum_dy_ = 0;
        vel_x_ = 0.0f;
        vel_y_ = 0.0f;
        wheel_rem_ = 0;
#ifdef _WIN32
        have_win_center_ = false;
#endif
        last_poll_us_ = 0;
    } else {
        captured_ = false;
        if (os_relative_) {
            os_relative_ = false;
            if (ops_.set_relative_mouse) ops_.set_relative_mouse(hwnd, 0);
        }
        clear_mouse_state(hwnd);
        if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
    }
    const bool menu_active = ops_.ui_menu_active && ops_.ui_menu_active();
    const bool in_3d       = is_3d_gameplay_active();
    sync_cursor_visibility(hwnd, menu_active, in_3d);
}

void InputController::release_capture(void* hwnd)
{
    restore_capture_after_menu_ = false;
    set_capture(hwnd, false);
}

void InputController::set_overlay_visible(bool visible, void* hwnd)
{
    overlay_visible_ = visible;
    if (visible) {
        restore_capture_after_menu_ = false;
        set_capture(hwnd, false);
        if (ops_.ui_menu_reset_pulses) ops_.ui_menu_reset_pulses();
        if (ops_.set_host_hold) ops_.set_host_hold(1);
    } else {
        clear_mouse_state(hwnd);
        if (ops_.ui_menu_reset_pulses) ops_.ui_menu_reset_pulses();
        if (ops_.set_host_hold) ops_.set_host_hold(0);
    }
    const bool menu_active = ops_.ui_menu_active && ops_.ui_menu_active();
    const bool in_3d       = is_3d_gameplay_active();
    sync_cursor_visibility(hwnd, menu_active, in_3d);
}

bool InputController::overlay_visible() const
{
    return overlay_visible_;
}

bool InputController::mouse_captured() const
{
    return captured_;
}

bool InputController::cursor_hidden() const
{
    return cursor_hidden_;
}

unsigned InputController::mouse_buttons_mask() const
{
    return mouse_mask_;
}

AimReticleState InputController::aim_reticle() const
{
    AimReticleState st{};
    if (!captured_ || overlay_visible_ || !cfg_.enabled || !cfg_.mouse_look) {
        return st;
    }
    if (!cfg_.chase_reticle && !scan_mode_) {
        return st;
    }
    const float r = std::hypot(aim_x_, aim_y_);
    st.x         = cfg_.chase_reticle ? aim_x_ : 0.0f;
    st.y         = cfg_.chase_reticle ? aim_y_ : 0.0f;
    if (cfg_.chase_reticle) {
        st.pull_x = aim_x_;
        st.pull_y = aim_y_;
    } else {
        st.pull_x = vel_x_ * 0.05f;
        st.pull_y = vel_y_ * 0.05f * (cfg_.invert_y ? -1.0f : 1.0f);
    }
    st.anchor_x  = cfg_.chase_reticle ? anchor_x_ : reticle_x_;
    st.anchor_y  = cfg_.chase_reticle ? anchor_y_ : reticle_y_;
    st.reticle_x   = reticle_x_;
    st.reticle_y   = reticle_y_;
    st.coupled     = cam_coupled_;
    st.scan_mode   = scan_mode_;
    st.sniper_mode = sniper_mode_;
    st.zoomed      = zoomed_;
    /* Suppress mouse aim reticle completely during Sniper Mode / zoomed Cannon stance
     * so ACV's native scope/optics stay unobstructed with zero center-aim overlay assist. */
    if (sniper_mode_ || zoomed_) {
        st.visible = false;
    } else {
        st.visible = scan_mode_ || (r >= std::max(3.0f, cfg_.chase_stop_px + 1.0f));
    }
    return st;
}

void InputController::apply_chase_delta(int dx, int dy)
{
    const float sens = (std::clamp(cfg_.sensitivity, 25, 300) / 100.0f) * zoom_scale_;
    const float ymul = std::clamp(cfg_.y_scale, 50, 200) / 100.0f;
    float vx = static_cast<float>(dx) * cfg_.chase_gain_vpx * sens;
    float vy = static_cast<float>(dy) * cfg_.chase_gain_vpx * sens * ymul * (cfg_.invert_y ? -1.0f : 1.0f);

    /* Extra braking gain when pulling back against current turn offset so stopping/reversing is instant. */
    if (aim_x_ * vx < 0.0f) {
        const float boosted = vx * kReversalBrake;
        if (std::fabs(boosted) <= std::fabs(aim_x_)) vx = boosted;
        else vx = -aim_x_ + (vx + aim_x_ / kReversalBrake);
    }
    if (aim_y_ * vy < 0.0f) {
        const float boosted = vy * kReversalBrake;
        if (std::fabs(boosted) <= std::fabs(aim_y_)) vy = boosted;
        else vy = -aim_y_ + (vy + aim_y_ / kReversalBrake);
    }

    if (dx != 0 || dy != 0) {
        last_chase_input_us_ = ops_.now_us ? ops_.now_us() : 0;
    }
    aim_x_ += vx;
    aim_y_ += vy;

    /* Elliptical clamp inside virtual 1280x720 tactical zone, scaled by elasticity */
    const float elastic   = std::clamp(cfg_.chase_elasticity, 25, 200) / 100.0f;
    const float leash_mul = 0.45f + 0.55f * elastic;
    const float rx = std::max(40.0f, cfg_.chase_max_x * leash_mul);
    const float ry = std::max(40.0f, cfg_.chase_max_y * leash_mul);
    const float nx = aim_x_ / rx;
    const float ny = aim_y_ / ry;
    const float nr = std::hypot(nx, ny);
    if (nr > 1.0f) {
        aim_x_ /= nr;
        aim_y_ /= nr;
    }
}

bool InputController::is_3d_gameplay_active(CameraSightSample* out_cam) const
{
    if (!ops_.query_lock_sight) {
        if (out_cam) *out_cam = CameraSightSample{};
        return true; /* unit-test fallback when LockSight probe is not wired */
    }
    CameraSightSample cam{};
    const bool ok = ops_.query_lock_sight(&cam) && cam.active;
    if (out_cam) *out_cam = cam;
    return ok;
}

void InputController::poll_orbit_drag(float /*dt*/)
{
    if (!orbit_drag_active_ && !orbit_stick_active_) return;

    /* Direct Emblem canvas drags mutate guest coordinates on mouse-move, never sticks. */
    if (!orbit_drag_active_ || orbit_drag_stick_ < 0 ||
        (orbit_drag_btn_ == 3u && !orbit_drag_moved_)) {
        if (orbit_stick_active_) {
            orbit_stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
        }
        return;
    }

    /* Continuous displacement-from-click-origin virtual joystick: dragging off the initial
     * click point holds smooth, steady camera/part motion until the mouse button is released. */
    constexpr float kOrbitDeadbandPx = 5.0f;
    const float off_x = static_cast<float>(orbit_cur_x_ - orbit_anchor_x_);
    const float off_y = static_cast<float>(orbit_cur_y_ - orbit_anchor_y_);
    const float dist  = std::hypot(off_x, off_y);

    if (dist < kOrbitDeadbandPx) {
        if (orbit_stick_active_) {
            orbit_stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
        }
        return;
    }

    const int   stick   = (orbit_drag_stick_ == 0) ? 0 : 1;
    const float sens    = std::clamp(cfg_.sensitivity, 25, 300) / 100.0f;
    const float ymul    = (stick == 1) ? (std::clamp(cfg_.y_scale, 50, 200) / 100.0f) : 1.0f;
    const float inv_y   = (stick == 1 && cfg_.invert_y) ? -1.0f : 1.0f;
    const bool  fine    = (stick == 0) && ((current_mod_keys() & 1u /* Shift */) != 0u);
    const float full_px = std::clamp((fine ? 220.0f : 110.0f) / sens, 35.0f, 320.0f);
    const float eff     = (dist - kOrbitDeadbandPx) / full_px;
    const float sx      = (off_x / dist) * eff;
    const float sy      = (off_y / dist) * eff * ymul * inv_y;
    const StickBytePair st = map_vector_to_stick(sx, sy, std::hypot(sx, sy), cfg_.deadzone, cfg_.gamma);
    if (st.active) {
        if (orbit_stick_active_ && orbit_stick_idx_ != stick && ops_.set_stick) {
            ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
        }
        orbit_stick_idx_ = stick;
        if (ops_.set_stick) ops_.set_stick(stick, st.x, st.y, 4);
        orbit_stick_active_ = true;
    } else if (orbit_stick_active_) {
        orbit_stick_active_ = false;
        if (ops_.set_stick) ops_.set_stick(orbit_stick_idx_, 128, 128, 1);
    }
}

void InputController::sync_menu_handoff(void* hwnd, bool menu_active, bool in_3d)
{
    if (!cfg_.enabled) return;
    if (cfg_.mouse_menus && menu_active) {
        if (captured_ || os_relative_) {
            restore_capture_after_menu_ = in_3d;
            set_capture(hwnd, false);
        } else if (mouse_mask_ != 0) {
            mouse_mask_ = 0;
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
        }
        return;
    }
    if (!in_3d) {
        /* Never stay captured, hold combat weapon buttons, or auto-restore capture on
         * logos, loading screens, Welcome Tips, briefing screens, cutscenes, or View Mode. */
        restore_capture_after_menu_ = false;
        if (captured_ || os_relative_) {
            set_capture(hwnd, false);
        } else if (mouse_mask_ != 0) {
            mouse_mask_ = 0;
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
        }
        return;
    }
    clear_orbit_drag(hwnd);
    if (cfg_.mouse_menus && restore_capture_after_menu_) {
        restore_capture_after_menu_ = false;
        if (cfg_.mouse_look) {
            set_capture(hwnd, true);
        }
    }
}

int InputController::handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp)
{
    if (overlay_visible_) {
        if (captured_ || os_relative_) set_capture(hwnd, false);
        return 0;
    }
    if (ops_.no_user_input && ops_.no_user_input()) {
        if (captured_ || os_relative_) set_capture(hwnd, false);
        return 0;
    }
    if (!cfg_.enabled) {
        if (captured_ || os_relative_) set_capture(hwnd, false);
        else if (mouse_mask_ != 0) clear_mouse_state();
        sync_cursor_visibility(hwnd, false, false);
        return 0;
    }
    if (!cfg_.mouse_look && (captured_ || os_relative_)) {
        set_capture(hwnd, false);
    }

    const bool keys_out = (ops_.keys_out && ops_.keys_out() != 0);

    /* Track real pointer activity so Steam Deck Desktop Mode (where cellPad sets
     * keys_out=1 to avoid Steam Desktop Layout double-firing gamepad triggers as
     * mouse clicks) still supports real mice, trackpads, and touchscreens while
     * suppressing lizard-mode R2->LMB / L2->RMB button presses. */
    if (msg == kMsgMouseMove) {
        const int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
        const int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
        record_mouse_motion(true, imx, imy);
    } else if (msg == kMsgRsxMouseMotion) {
        if (wp != 0 || lp != 0) record_mouse_motion(false, 0, 0);
    } else if (msg == kMsgMouseWheel) {
        if (((wp >> 16) & 0xFFFFu) != 0) record_mouse_motion(false, 0, 0);
    } else if (keys_out &&
               (msg == kMsgLButtonDown || msg == kMsgRButtonDown ||
                msg == kMsgMButtonDown || msg == kMsgXButtonDown)) {
        /* Suppress Steam Desktop Layout lizard-mode synthetic clicks (R2->LMB,
         * L2->RMB) whenever the matching physical gamepad trigger is held -- even
         * after recent pointer motion or while captured/dragging. */
        const unsigned trig = ops_.pad_triggers_held ? ops_.pad_triggers_held() : 0u;
        if ((msg == kMsgLButtonDown && (trig & 1u) != 0u) ||
            (msg == kMsgRButtonDown && (trig & 2u) != 0u)) {
            if (!captured_ && !orbit_drag_active_) {
                mouse_motion_seen_ = false;
            }
            return 0;
        }
        const int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
        const int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
        if (!keys_out_pointer_active(true, imx, imy)) {
            return 0;
        }
        if (!have_mouse_pos_ || imx != last_mouse_x_ || imy != last_mouse_y_) {
            last_mouse_x_ = imx;
            last_mouse_y_ = imy;
            have_mouse_pos_ = true;
            mouse_motion_seen_ = true;
        }
    }

    /* Keep Tier-1 UI viewport aligned to logical mouse-event window coordinates
     * (handles HiDPI displays where SDL_GetWindowSize != drawable backbuffer pixels). */
    auto sync_logical_viewport = [&](unsigned fallback_w, unsigned fallback_h) {
        if (!ops_.ui_menu_viewport) return;
        unsigned lw = 0, lh = 0;
        if (ops_.query_window_size && ops_.query_window_size(hwnd, &lw, &lh) && lw > 0 && lh > 0) {
            ops_.ui_menu_viewport(lw, lh);
        } else if (fallback_w > 0 && fallback_h > 0) {
            ops_.ui_menu_viewport(fallback_w, fallback_h);
        }
    };

    if (msg == kMsgSize || msg == 0x0003u /* WM_MOVE */) {
        if (msg == kMsgSize && wp == 1 /* SIZE_MINIMIZED */) {
            restore_capture_after_menu_ = false;
            set_capture(hwnd, false);
        } else {
            if (msg == kMsgSize) {
                const unsigned lw = static_cast<unsigned>(lp & 0xFFFFu);
                const unsigned lh = static_cast<unsigned>((lp >> 16) & 0xFFFFu);
                sync_logical_viewport(lw, lh);
            }
#ifdef _WIN32
            have_win_center_ = false;
            if (captured_ && hwnd && ops_.set_relative_mouse) {
                ops_.set_relative_mouse(hwnd, 1);
            }
#endif
        }
        return 0;
    }

    /* Tier-1 in-game menu & 3D-gameplay auto-handoff: release OS relative capture while
     * an interactive DRB menu OR non-3D screen (logos / loading / Welcome Tips / garage)
     * is showing, and restore capture only when returning to active 3D combat. */
    const bool raw_menu_active = ops_.ui_menu_active && ops_.ui_menu_active();
    const bool menu_active     = cfg_.mouse_menus && raw_menu_active;
    const bool in_3d           = is_3d_gameplay_active();
    sync_menu_handoff(hwnd, menu_active, in_3d);
    sync_cursor_visibility(hwnd, raw_menu_active, in_3d);

    if (menu_active) {
        const uint8_t dmode = ops_.ui_decoration_mode ? ops_.ui_decoration_mode() : 0u;
        const bool in_decor_canvas = (dmode == 1u || dmode == 3u || dmode == 4u);
        switch (msg) {
        case kMsgKillFocus:
            restore_capture_after_menu_ = false;
            set_capture(hwnd, false);
            clear_orbit_drag(hwnd);
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            return 0;
        case kMsgCaptureChanged:
            clear_orbit_drag(hwnd, false);
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            return 0;
        case kMsgMouseLeave:
            if (orbit_drag_active_ && !orbit_drag_captured_) {
                clear_orbit_drag(hwnd);
            }
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            return 0;
        case kMsgKeyDown: {
            const bool repeat = (lp & (1LL << 30)) != 0;
            if (!repeat && (wp == kVkEscape || wp == kVkF2)) {
                restore_capture_after_menu_ = false;
            }
            if ((dmode == 3u || dmode == 4u) && ops_.ui_decoration_nudge) {
                uint8_t act = 0u;
                switch (static_cast<unsigned>(wp)) {
                case kVkLeft:     act = static_cast<uint8_t>(DecorActionId::DecalPanL);    break;
                case kVkRight:    act = static_cast<uint8_t>(DecorActionId::DecalPanR);    break;
                case kVkUp:       act = static_cast<uint8_t>(DecorActionId::DecalPanU);    break;
                case kVkDown:     act = static_cast<uint8_t>(DecorActionId::DecalPanD);    break;
                case kVkKeyQ:     act = static_cast<uint8_t>(DecorActionId::DecalYawL);    break;
                case kVkKeyE:     act = static_cast<uint8_t>(DecorActionId::DecalYawR);    break;
                case kVkKeyR:     act = static_cast<uint8_t>(DecorActionId::DecalPitchU);  break;
                case kVkKeyF:     act = static_cast<uint8_t>(DecorActionId::DecalPitchD);  break;
                case kVkOemLBrk:  act = static_cast<uint8_t>(DecorActionId::DecalRollL);   break;
                case kVkOemRBrk:  act = static_cast<uint8_t>(DecorActionId::DecalRollR);   break;
                case kVkOemPlus:  act = static_cast<uint8_t>(DecorActionId::DecalZoomIn);  break;
                case kVkOemMinus: act = static_cast<uint8_t>(DecorActionId::DecalZoomOut); break;
                default: break;
                }
                if (act != 0u && ops_.ui_decoration_nudge(act, current_mod_keys())) {
                    return 1;
                }
            }
            return 0;
        }
        case kMsgMouseMove: {
            sync_logical_viewport(0, 0);
            int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
            int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
#if defined(_WIN32) && !defined(ACV_INPUT_UNIT_TEST)
            if ((wp & 0x0001u) == 0u && ops_.ui_menu_lbutton_up) {
                ops_.ui_menu_lbutton_up();
            }
            if (orbit_drag_active_ &&
                ((orbit_drag_btn_ == 1u && (wp & 0x0001u) == 0u) ||
                 (orbit_drag_btn_ == 2u && (wp & 0x0010u) == 0u) ||
                 (orbit_drag_btn_ == 3u && (wp & 0x0002u) == 0u))) {
                clear_orbit_drag(hwnd);
            }
#endif
            if (orbit_drag_active_) {
                const float dist = std::hypot(
                    static_cast<float>(imx - orbit_anchor_x_),
                    static_cast<float>(imy - orbit_anchor_y_));
                if (!orbit_drag_moved_ && dist >= 6.0f) {
                    orbit_drag_moved_ = true;
                }
                if (orbit_drag_stick_ < 0) {
                    const float dx = static_cast<float>(imx - orbit_prev_x_);
                    const float dy = static_cast<float>(imy - orbit_prev_y_);
                    orbit_prev_x_ = imx;
                    orbit_prev_y_ = imy;
                    orbit_cur_x_  = imx;
                    orbit_cur_y_  = imy;
                    if (ops_.ui_decoration_drag &&
                        (orbit_drag_btn_ != 3u || orbit_drag_moved_)) {
                        ops_.ui_decoration_drag(orbit_drag_decor_kind_, dx, dy, current_mod_keys());
                    }
                    return 1;
                }
                orbit_cur_x_ = imx;
                orbit_cur_y_ = imy;
                return 1;
            }
            if (ops_.ui_menu_move) ops_.ui_menu_move(static_cast<float>(imx), static_cast<float>(imy));
            return 0;
        }
        case kMsgLButtonDown: {
            sync_logical_viewport(0, 0);
            int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
            int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
            if (ops_.ui_menu_lclick && ops_.ui_menu_lclick(static_cast<float>(imx), static_cast<float>(imy))) {
                return 1;
            }
            /* Clicked empty space / canvas:
             *  - Emblem Edit (1): direct 1:1 Move (or Ctrl+LMB = Scale X/Y)
             *  - Decal Paste / Preview (3 / 4): Left Stick Pan 3D AC part
             *  - Workshop / Paint / Shop: Right Stick Orbit 3D AC preview */
            if (!in_3d) {
                if (dmode == 1u) {
                    const unsigned mods = current_mod_keys();
                    const uint8_t dk = ((mods & 2u /* Ctrl */) != 0u) ? 3u /* ScaleXY */ : 1u /* Move */;
                    start_orbit_drag(hwnd, 1u, imx, imy, -1, dk);
                } else if (dmode == 3u || dmode == 4u) {
                    start_orbit_drag(hwnd, 1u, imx, imy, 0, 0u);
                } else {
                    start_orbit_drag(hwnd, 1u, imx, imy, 1, 0u);
                }
                return 1;
            }
            return 0;
        }
        case kMsgMButtonDown: {
            if (!in_3d) {
                int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
                int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
                if (dmode == 1u) {
                    start_orbit_drag(hwnd, 2u, imx, imy, -1, 3u /* ScaleXY */);
                } else {
                    start_orbit_drag(hwnd, 2u, imx, imy, 1, 0u);
                }
                return 1;
            }
            return 0;
        }
        case kMsgLButtonUp:
            if (orbit_drag_active_ && orbit_drag_btn_ == 1u) {
                clear_orbit_drag(hwnd);
            }
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 1;
        case kMsgMButtonUp:
            if (orbit_drag_active_ && orbit_drag_btn_ == 2u) {
                clear_orbit_drag(hwnd);
            }
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 1;
        case kMsgRButtonUp: {
            bool fire_back = false;
            if (orbit_drag_active_ && orbit_drag_btn_ == 3u) {
                fire_back = !orbit_drag_moved_;
                clear_orbit_drag(hwnd);
            }
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            if (fire_back && ops_.ui_menu_rclick) {
                ops_.ui_menu_rclick();
            }
            return 1;
        }
        case kMsgXButtonUp:
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 1;
        case kMsgRButtonDown:
            if (!in_3d && in_decor_canvas) {
                /* In Emblem Edit / Decal Paste: RMB drag rotates/orbits; short RMB click (<6px) goes Back! */
                int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
                int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
                if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
                if (dmode == 1u) {
                    start_orbit_drag(hwnd, 3u, imx, imy, -1, 2u /* Rotate */);
                } else {
                    start_orbit_drag(hwnd, 3u, imx, imy, 1, 0u);
                }
                return 1;
            }
            clear_orbit_drag(hwnd);
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            if (ops_.ui_menu_rclick && ops_.ui_menu_rclick()) return 1;
            return 0;
        case kMsgMouseWheel: {
            int delta = static_cast<int>(static_cast<int16_t>((wp >> 16) & 0xFFFFu));
            wheel_rem_ += delta;
            int notches = wheel_rem_ / 120;
            if (notches != 0) {
                wheel_rem_ -= notches * 120;
                if (ops_.ui_menu_wheel_ex) {
                    if (ops_.ui_menu_wheel_ex(notches, current_mod_keys())) return 1;
                } else if (ops_.ui_menu_wheel && ops_.ui_menu_wheel(notches)) {
                    return 1;
                }
            }
            return 1;
        }
        default:
            return 0;
        }
    }

    /* Non-3D non-menu screens (FromSoft logo, Title screen, Welcome Tips / Loading screen,
     * Cinematics, Workshop View Mode): NEVER capture cursor into Chase Reticle!
     * Support click-and-drag (LMB or MMB) to rotate the 3D AC in Workshop View Mode without
     * locking or hiding the cursor. */
    if (!in_3d) {
        switch (msg) {
        case kMsgKillFocus:
            clear_orbit_drag(hwnd);
            return 0;
        case kMsgCaptureChanged:
            clear_orbit_drag(hwnd, false);
            return 0;
        case kMsgMouseLeave:
            if (orbit_drag_active_ && !orbit_drag_captured_) {
                clear_orbit_drag(hwnd);
            }
            if (ops_.ui_menu_lbutton_up) ops_.ui_menu_lbutton_up();
            return 0;
        case kMsgLButtonDown:
        case kMsgMButtonDown: {
            int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
            int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
            start_orbit_drag(hwnd, (msg == kMsgLButtonDown) ? 1u : 2u, imx, imy);
            return 1;
        }
        case kMsgLButtonUp:
            if (orbit_drag_active_ && orbit_drag_btn_ == 1u) clear_orbit_drag(hwnd);
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 1;
        case kMsgMButtonUp:
            if (orbit_drag_active_ && orbit_drag_btn_ == 2u) clear_orbit_drag(hwnd);
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 1;
        case kMsgRButtonUp:
        case kMsgXButtonUp:
            if (mouse_mask_ != 0) {
                mouse_mask_ = 0;
                if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
            }
            return 0;
        case kMsgMouseMove: {
            int imx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
            int imy = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
#if defined(_WIN32) && !defined(ACV_INPUT_UNIT_TEST)
            if (orbit_drag_active_ &&
                ((orbit_drag_btn_ == 1u && (wp & 0x0001u) == 0u) ||
                 (orbit_drag_btn_ == 2u && (wp & 0x0010u) == 0u))) {
                clear_orbit_drag(hwnd);
            }
#endif
            if (orbit_drag_active_) {
                orbit_cur_x_ = imx;
                orbit_cur_y_ = imy;
                return 1;
            }
            if (cfg_.mouse_menus && ops_.ui_menu_move) {
                sync_logical_viewport(0, 0);
                ops_.ui_menu_move(static_cast<float>(imx), static_cast<float>(imy));
            }
            return 0;
        }
        default:
            return 0;
        }
    }

    clear_orbit_drag(hwnd);

    /* Mouse buttons and scroll wheel work while captured (mouse-look ON) OR whenever
     * KB+M is enabled with mouse-look OFF so LMB/RMB weapon bindings keep working. */
    const bool buttons_ok = captured_ || !cfg_.mouse_look;

    switch (msg) {
    case kMsgKillFocus:
        restore_capture_after_menu_ = false;
        set_capture(hwnd, false);
        return 0;

    case kMsgKeyDown: {
        const bool repeat = (lp & (1LL << 30)) != 0;
        if (!repeat && wp == kVkF2 && cfg_.mouse_look) {
            if (keys_out && !captured_) {
                return 0;
            }
            restore_capture_after_menu_ = false;
            set_capture(hwnd, !captured_);
            return 1;
        }
        if (!repeat && wp == kVkEscape && captured_) {
            restore_capture_after_menu_ = false;
            set_capture(hwnd, false);
            return 1;
        }
        return 0;
    }

    case kMsgLButtonDown:
        if (cfg_.mouse_look && !captured_) {
            set_capture(hwnd, true);
            return 1; /* swallow initial click-to-capture so we don't fire weapon */
        }
        if (!buttons_ok) return 0;
        mouse_mask_ |= (1u << 0);
        if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        return 1;

    case kMsgLButtonUp:
        if (mouse_mask_ & (1u << 0)) {
            mouse_mask_ &= ~(1u << 0);
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        }
        return buttons_ok ? 1 : 0;

    case kMsgRButtonDown:
        if (!buttons_ok) return 0;
        mouse_mask_ |= (1u << 1);
        if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        return 1;

    case kMsgRButtonUp:
        if (mouse_mask_ & (1u << 1)) {
            mouse_mask_ &= ~(1u << 1);
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        }
        return buttons_ok ? 1 : 0;

    case kMsgMButtonDown:
        if (!buttons_ok) return 0;
        mouse_mask_ |= (1u << 2);
        if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        return 1;

    case kMsgMButtonUp:
        if (mouse_mask_ & (1u << 2)) {
            mouse_mask_ &= ~(1u << 2);
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        }
        return buttons_ok ? 1 : 0;

    case kMsgXButtonDown: {
        if (!buttons_ok) return 0;
        unsigned xb = static_cast<unsigned>((wp >> 16) & 0xFFFFu);
        if (xb == 1) mouse_mask_ |= (1u << 3);
        else if (xb == 2) mouse_mask_ |= (1u << 4);
        if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        return 1;
    }

    case kMsgXButtonUp: {
        unsigned xb = static_cast<unsigned>((wp >> 16) & 0xFFFFu);
        unsigned bit = (xb == 1) ? (1u << 3) : (xb == 2) ? (1u << 4) : 0u;
        if (bit && (mouse_mask_ & bit)) {
            mouse_mask_ &= ~bit;
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(mouse_mask_);
        }
        return buttons_ok ? 1 : 0;
    }

    case kMsgMouseWheel: {
        if (!buttons_ok) return 0;
        int delta = static_cast<int>(static_cast<int16_t>((wp >> 16) & 0xFFFFu));
        wheel_rem_ += delta;
        int notches = wheel_rem_ / 120;
        if (notches != 0) {
            wheel_rem_ -= notches * 120;
            if (ops_.send_mouse_wheel) ops_.send_mouse_wheel(notches);
        }
        return 1;
    }

    case kMsgRsxMouseMotion: {
        if (!captured_ || !cfg_.mouse_look) return 0;
        int dx = static_cast<int>(static_cast<long long>(wp));
        int dy = static_cast<int>(lp);
        /* Clamp pathological spikes (e.g. compositor warp on capture start). */
        dx = std::clamp(dx, -2000, 2000);
        dy = std::clamp(dy, -2000, 2000);
        const bool use_chase = cfg_.chase_reticle && !sniper_mode_;
        if (use_chase) {
            apply_chase_delta(dx, dy);
        } else {
            accum_dx_ = std::clamp(accum_dx_ + dx, -4000, 4000);
            accum_dy_ = std::clamp(accum_dy_ + dy, -4000, 4000);
        }
        return 1;
    }

#if defined(_WIN32) && !defined(ACV_INPUT_UNIT_TEST)
    case kMsgInput: {
        if (!captured_ || !cfg_.mouse_look) return 0;
        RAWINPUT raw{};
        UINT sz = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT,
                            &raw, &sz, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) {
            return 0;
        }
        if (raw.header.dwType != RIM_TYPEMOUSE) return 0;
        if ((raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
            /* RDP, VMs, tablets, and some virtual pointers emit absolute HID events;
             * release the raw-input lock so WM_MOUSEMOVE handles camera deltas cleanly. */
            g_win32_raw_mouse_active.store(false, std::memory_order_release);
            return 0;
        }
        const int dx = std::clamp(static_cast<int>(raw.data.mouse.lLastX), -2000, 2000);
        const int dy = std::clamp(static_cast<int>(raw.data.mouse.lLastY), -2000, 2000);
        if (dx != 0 || dy != 0) {
            record_mouse_motion(false, 0, 0);
            const bool use_chase = cfg_.chase_reticle && !sniper_mode_;
            if (use_chase) {
                apply_chase_delta(dx, dy);
            } else {
                accum_dx_ = std::clamp(accum_dx_ + dx, -4000, 4000);
                accum_dy_ = std::clamp(accum_dy_ + dy, -4000, 4000);
            }
        }
        return 1;
    }
    case kMsgMouseMove: {
        if (!captured_ || !cfg_.mouse_look || !hwnd) {
            if (!captured_ && cfg_.mouse_menus && ops_.ui_menu_move) {
                sync_logical_viewport(0, 0);
                float mx = static_cast<float>(static_cast<int16_t>(lp & 0xFFFF));
                float my = static_cast<float>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
                ops_.ui_menu_move(mx, my);
            }
            return 0;
        }
        /* When Win32 Raw Input is active, WM_INPUT delivers unaccelerated HID
         * deltas directly without SetCursorPos warp feedback; skip WM_MOUSEMOVE
         * deltas to avoid double-counting while keeping ClipCursor confinement. */
        if (g_win32_raw_mouse_active.load(std::memory_order_acquire)) {
            return 1;
        }
        int mx = static_cast<int>(static_cast<int16_t>(lp & 0xFFFF));
        int my = static_cast<int>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
        RECT rc{};
        if (GetClientRect(static_cast<HWND>(hwnd), &rc)) {
            int cx = (rc.right - rc.left) / 2;
            int cy = (rc.bottom - rc.top) / 2;
            if (!have_win_center_) {
                win_center_x_ = cx;
                win_center_y_ = cy;
                have_win_center_ = true;
            } else {
                int dx = std::clamp(mx - win_center_x_, -2000, 2000);
                int dy = std::clamp(my - win_center_y_, -2000, 2000);
                if (dx != 0 || dy != 0) {
                    const bool use_chase = cfg_.chase_reticle && !sniper_mode_;
                    if (use_chase) {
                        apply_chase_delta(dx, dy);
                    } else {
                        accum_dx_ = std::clamp(accum_dx_ + dx, -4000, 4000);
                        accum_dy_ = std::clamp(accum_dy_ + dy, -4000, 4000);
                    }
                    POINT pt{ cx, cy };
                    ClientToScreen(static_cast<HWND>(hwnd), &pt);
                    SetCursorPos(pt.x, pt.y);
                }
            }
        }
        return 1;
    }
#else
    case kMsgMouseMove: {
        /* Track hover coordinates even when not captured (menu open / pre-capture). */
        if (!captured_ && cfg_.mouse_menus && ops_.ui_menu_move) {
            sync_logical_viewport(0, 0);
            float mx = static_cast<float>(static_cast<int16_t>(lp & 0xFFFF));
            float my = static_cast<float>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
            ops_.ui_menu_move(mx, my);
        }
        return 0;
    }
#endif

    default:
        return 0;
    }
}

void InputController::poll_gyro_aim(const CameraSightSample& cam, bool in_3d_active)
{
    if (!ops_.query_gyro) return;
    const bool want_sensor = (cfg_.gyro_mode != GyroAimMode::Off);
    float rad_s[3] = { 0.0f, 0.0f, 0.0f };
    if (!want_sensor) {
        if (gyro_stick_active_) {
            gyro_stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
        return;
    }

    const bool got = ops_.query_gyro(rad_s, true);
    bool active_now = false;
    if (got && in_3d_active) {
        switch (cfg_.gyro_mode) {
        case GyroAimMode::AlwaysOn:
            active_now = true;
            break;
        case GyroAimMode::AimL2: {
            const unsigned trig = ops_.pad_triggers_held ? ops_.pad_triggers_held() : 0u;
            active_now = ((trig & (2u | 4u)) != 0u);
            break;
        }
        case GyroAimMode::ScanMode:
            active_now = cam.scan_mode || (cam.active && cam.camera_fov_deg < 32.0f);
            break;
        case GyroAimMode::Off:
        default:
            active_now = false;
            break;
        }
    }

    if (active_now) {
        const StickBytePair st = compute_gyro_stick(rad_s[0], rad_s[1], zoom_scale_, cfg_);
        if (st.active) {
            if (ops_.set_stick) ops_.set_stick(1, st.x, st.y, 2);
            gyro_stick_active_ = true;
            return;
        }
    }

    if (gyro_stick_active_) {
        gyro_stick_active_ = false;
        if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
    }
}

unsigned InputController::poll_pad_hook()
{
    if (overlay_visible_) {
        if (gyro_stick_active_) {
            gyro_stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
        return 0u;
    }
    if (ops_.no_user_input && ops_.no_user_input()) {
        return 0u;
    }
    if (!cfg_.enabled && cfg_.gyro_mode == GyroAimMode::Off) {
        sync_cursor_visibility(nullptr, false, false);
        return 0u;
    }

    /* Gamepad-only + Gyro Aim path (e.g. Steam Deck where KB+M is disabled by default). */
    if (!cfg_.enabled) {
        const bool in_menu = (ops_.ui_menu_active && ops_.ui_menu_active());
        CameraSightSample cam{};
        const bool in_3d = !in_menu && is_3d_gameplay_active(&cam);
        sync_cursor_visibility(nullptr, in_menu, in_3d);
        zoom_scale_ = in_3d ? compute_zoom_sens_scale(cam, cfg_) : 1.0f;
        poll_gyro_aim(cam, in_3d);
        return 0u;
    }

    const uint64_t now = ops_.now_us ? ops_.now_us() : 0;

    /* Helper to compute a clamped poll dt for garage orbit-drag without colliding with
     * 3D mouse-look's last_poll_us_ cadence. */
    auto step_orbit_if_needed = [&]() {
        if (!orbit_drag_active_ && !orbit_stick_active_) return;
        if (orbit_last_poll_us_ != 0 && now >= orbit_last_poll_us_ &&
            (now - orbit_last_poll_us_) < kPollMinIntervalUs) {
            return;
        }
        float odt = 1.0f / 30.0f;
        if (orbit_last_poll_us_ != 0 && now > orbit_last_poll_us_ &&
            (now - orbit_last_poll_us_) <= kPollIdleResetUs) {
            odt = static_cast<float>(now - orbit_last_poll_us_) * 1e-6f;
        }
        odt = std::clamp(odt, 0.004f, 0.050f);
        orbit_last_poll_us_ = now;
        poll_orbit_drag(odt);
    };

    /* Only emit Tier-1 menu button pulses while an interactive DRB menu is actually active;
     * flush any residual pulses immediately when leaving a menu so none leak into gameplay. */
    const bool raw_menu_active = ops_.ui_menu_active && ops_.ui_menu_active();
    const bool menu_active = cfg_.mouse_menus && raw_menu_active;
    if (menu_active) {
        sync_cursor_visibility(nullptr, raw_menu_active, false);
        menu_was_active_ = true;
        scan_mode_ = false;
        cam_valid_ = false;
        cam_coupled_ = false;
        cam_dt_ = 0.0f;
        if (stick_active_ || aim_x_ != 0.0f || aim_y_ != 0.0f || vel_x_ != 0.0f || vel_y_ != 0.0f) {
            aim_x_ = aim_y_ = 0.0f;
            vel_x_ = vel_y_ = 0.0f;
            accum_dx_ = accum_dy_ = 0;
            stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
        if (mouse_mask_ != 0) {
            mouse_mask_ = 0;
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
        }
        poll_gyro_aim(CameraSightSample{}, false);
        const uint8_t dmode = ops_.ui_decoration_mode ? ops_.ui_decoration_mode() : 0u;
        if (orbit_drag_active_ && (orbit_drag_stick_ != 1 || orbit_drag_btn_ == 3u) && dmode == 0u) {
            clear_orbit_drag(nullptr, false);
        }
        step_orbit_if_needed();
        unsigned pad_bits = ops_.ui_menu_poll_pad ? ops_.ui_menu_poll_pad() : 0u;
        /* In Decal Paste (mode 3), holding Shift during RMB/MMB orbit drag engages L1 (Z-axis roll). */
        if (orbit_drag_active_ && orbit_drag_stick_ == 1 && orbit_stick_active_ &&
            dmode == 3u && (current_mod_keys() & 1u /* Shift */) != 0u) {
            pad_bits |= 0x0400u /* CELL_PAD_CTRL_L1 */;
        }
        return pad_bits;
    }
    if (menu_was_active_) {
        menu_was_active_ = false;
        if (ops_.ui_menu_reset_pulses) ops_.ui_menu_reset_pulses();
    }

    CameraSightSample cam{};
    const bool in_3d = is_3d_gameplay_active(&cam);
    sync_cursor_visibility(nullptr, raw_menu_active, in_3d);
    if (!in_3d) {
        /* Left 3D gameplay (e.g. loading screen / results / Workshop View Mode):
         * immediately hide Chase Reticle & Scan Mode reticle, release combat buttons,
         * and center combat stick; still service View Mode orbit drag. */
        scan_mode_   = false;
        sniper_mode_ = false;
        zoomed_      = false;
        cam_valid_   = false;
        cam_coupled_ = false;
        cam_dt_      = 0.0f;
        if (mouse_mask_ != 0) {
            mouse_mask_ = 0;
            if (ops_.set_mouse_buttons) ops_.set_mouse_buttons(0);
        }
        if (stick_active_ || aim_x_ != 0.0f || aim_y_ != 0.0f || vel_x_ != 0.0f || vel_y_ != 0.0f) {
            aim_x_ = aim_y_ = 0.0f;
            vel_x_ = vel_y_ = 0.0f;
            accum_dx_ = accum_dy_ = 0;
            stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
        poll_gyro_aim(cam, false);
        step_orbit_if_needed();
        return 0u;
    }

    zoom_scale_ = compute_zoom_sens_scale(cam, cfg_);
    const unsigned combat_btn_bits = keys_out_combat_buttons();

    if (!captured_ || !cfg_.mouse_look) {
        poll_gyro_aim(cam, true);
        return combat_btn_bits;
    }

    if (last_poll_us_ != 0 && now >= last_poll_us_ && (now - last_poll_us_) < kPollMinIntervalUs) {
        return combat_btn_bits;
    }

    float dt = 1.0f / 30.0f;
    if (last_poll_us_ != 0 && now > last_poll_us_ && (now - last_poll_us_) <= kPollIdleResetUs) {
        dt = static_cast<float>(now - last_poll_us_) * 1e-6f;
    }
    dt = std::clamp(dt, 0.004f, 0.050f);
    last_poll_us_ = now;

    const bool prev_scan_mode   = scan_mode_;
    const bool prev_sniper_mode = sniper_mode_;
    const bool has_cam_now = (ops_.query_lock_sight != nullptr && cam.active);
    scan_mode_   = has_cam_now && cam.scan_mode;
    sniper_mode_ = has_cam_now && cam.sniper_mode;
    zoomed_      = has_cam_now && (cam.sniper_mode || cam.camera_fov_deg < 32.0f || cam.px_per_deg > 20.0f);
    if (sniper_mode_ != prev_sniper_mode) {
        /* Clear residual chase/direct velocity on Sniper/Scope mode transitions so
         * scoped 1:1 Direct Stick aiming starts dead-steady with zero drift. */
        aim_x_ = aim_y_ = 0.0f;
        vel_x_ = vel_y_ = 0.0f;
        accum_dx_ = accum_dy_ = 0;
    }
    const bool use_chase = cfg_.chase_reticle && !sniper_mode_;
    /* In Scan Mode, ACV's LockSight projection sits high above center (y ~ 241),
     * whereas the Scan Mode optics are centered on screen; pin the cursor anchor to
     * exact screen center (640, 360) in Scan Mode and follow LockSight in Combat Mode. */
    const float target_rx = scan_mode_ ? 640.0f : std::clamp(cam.screen_x, 160.0f, 1120.0f);
    const float target_ry = scan_mode_ ? 360.0f : std::clamp(cam.screen_y, 90.0f, 630.0f);
    if (!use_chase && has_cam_now) {
        reticle_x_   = target_rx;
        reticle_y_   = target_ry;
        cam_coupled_ = true;
    }

    if (use_chase) {
        const bool has_cam = (ops_.query_lock_sight != nullptr && cam.active);
        const StickBytePair st = compute_chase_stick(aim_x_, aim_y_, cfg_);

        if (has_cam) {
            reticle_x_   = target_rx;
            reticle_y_   = target_ry;
            cam_coupled_ = true;
            if (scan_mode_ != prev_scan_mode) {
                anchor_x_ = reticle_x_;
                anchor_y_ = reticle_y_;
            }
        } else {
            cam_valid_   = false;
            cam_coupled_ = false;
            cam_dt_      = 0.0f;
            anchor_x_    = 640.0f;
            anchor_y_    = 360.0f;
            reticle_x_   = 640.0f;
            reticle_y_   = 360.0f;
        }

        if (st.active) {
            /* Hold for 4 packets (constantly refreshed) so back-to-back pad drain calls
             * never drop the stick back to neutral mid-turn. */
            if (ops_.set_stick) ops_.set_stick(1, st.x, st.y, 4);
            stick_active_ = true;

            if (has_cam) {
                if (!cam_valid_) {
                    cam_valid_      = true;
                    prev_cam_yaw_   = cam.yaw_deg;
                    prev_cam_pitch_ = cam.pitch_deg;
                    prev_cam_seq_   = cam.seq;
                    cam_dt_         = 0.0f;
                    anchor_x_       = reticle_x_;
                    anchor_y_       = reticle_y_;
                } else {
                    cam_dt_ += dt;
                    if (cam.seq != prev_cam_seq_) {
                        float d_yaw_right  = -wrap_delta_deg(cam.yaw_deg - prev_cam_yaw_);
                        float d_pitch_down = -(cam.pitch_deg - prev_cam_pitch_);
                        prev_cam_yaw_   = cam.yaw_deg;
                        prev_cam_pitch_ = cam.pitch_deg;
                        prev_cam_seq_   = cam.seq;

                        /* Ignore teleport/cutscene camera jumps. */
                        if (std::fabs(d_yaw_right) > 35.0f || std::fabs(d_pitch_down) > 35.0f) {
                            d_yaw_right  = 0.0f;
                            d_pitch_down = 0.0f;
                        }

                        const float step_dt = std::clamp(cam_dt_, 0.004f, 0.100f);
                        cam_dt_ = 0.0f;

                        const float ppd    = std::clamp(cam.px_per_deg, 4.0f, 350.0f);
                        const float cam_dx = d_yaw_right * ppd;
                        const float cam_dy = d_pitch_down * ppd;

                        const float r = std::hypot(aim_x_, aim_y_);
                        if (r >= cfg_.chase_stop_px) {
                            /* Keep micro-aim floor drain gentle so small 1-3 vpx nudges
                             * persist until ACV's camera inertia executes the turn, while
                             * preserving full floor drain at larger offsets / pitch limits. */
                            const float floor_scale = std::clamp(r / 22.0f, 0.22f, 1.0f);
                            const float eff_floor   = cfg_.chase_floor_drain * floor_scale;
                            const float floor_x = (std::fabs(aim_x_) / r) * eff_floor * step_dt;
                            const float floor_y = (std::fabs(aim_y_) / r) * eff_floor * step_dt;
                            const float sx = std::max((aim_x_ * cam_dx > 0.0f) ? std::fabs(cam_dx) : 0.0f, floor_x);
                            const float sy = std::max((aim_y_ * cam_dy > 0.0f) ? std::fabs(cam_dy) : 0.0f, floor_y);

                            if (sx >= std::fabs(aim_x_)) aim_x_ = 0.0f;
                            else aim_x_ -= (aim_x_ > 0.0f ? sx : -sx);

                            if (sy >= std::fabs(aim_y_)) aim_y_ = 0.0f;
                            else aim_y_ -= (aim_y_ > 0.0f ? sy : -sy);

                            if (std::hypot(aim_x_, aim_y_) < cfg_.chase_stop_px) {
                                aim_x_ = 0.0f;
                                aim_y_ = 0.0f;
                            }
                        }

                        /* Smoothly follow steady pitch/shoulder reticle position while resisting
                         * ACV's dynamic horizontal turn-lead swing so target cursor stays steady. */
                        const float yaw_rate = std::fabs(d_yaw_right) / step_dt;
                        const float tau_x = (yaw_rate > 12.0f) ? 0.40f : 0.08f;
                        const float tau_y = 0.08f;
                        anchor_x_ += (reticle_x_ - anchor_x_) * (1.0f - std::exp(-step_dt / tau_x));
                        anchor_y_ += (reticle_y_ - anchor_y_) * (1.0f - std::exp(-step_dt / tau_y));
                    } else if (cam_dt_ >= 0.060f) {
                        /* Camera seq stalled (e.g. freeze-pause banner or stagger): drain gently via floor. */
                        const float step_dt = std::clamp(cam_dt_, 0.004f, 0.100f);
                        cam_dt_ = 0.0f;
                        const float r = std::hypot(aim_x_, aim_y_);
                        if (r >= cfg_.chase_stop_px) {
                            const float step = cfg_.chase_floor_drain * step_dt;
                            if (step >= r) {
                                aim_x_ = 0.0f;
                                aim_y_ = 0.0f;
                            } else {
                                const float scale = (r - step) / r;
                                aim_x_ *= scale;
                                aim_y_ *= scale;
                            }
                            if (std::hypot(aim_x_, aim_y_) < cfg_.chase_stop_px) {
                                aim_x_ = 0.0f;
                                aim_y_ = 0.0f;
                            }
                        }
                    }
                }
            } else {
                /* Fallback timer drain when live CLockSightManager telemetry is unavailable. */
                const float r = std::hypot(aim_x_, aim_y_);
                if (r >= cfg_.chase_stop_px) {
                    const float dx_norm = (static_cast<float>(st.x) - 127.5f) / 127.5f;
                    const float dy_norm = (static_cast<float>(st.y) - 127.5f) / 127.5f;
                    const float deflect = std::min(1.0f, std::hypot(dx_norm, dy_norm));
                    const float dz = std::clamp(cfg_.deadzone, 0.0f, 0.50f);
                    const float eff = std::clamp((deflect - dz) / std::max(0.05f, 1.0f - dz), 0.0f, 1.0f);
                    const float rate_scale = 0.22f + 0.78f * eff;

                    const float step_x = (aim_x_ / r) * cfg_.chase_drain_x * rate_scale * dt;
                    const float step_y = (aim_y_ / r) * cfg_.chase_drain_y * rate_scale * dt;

                    if (std::fabs(step_x) >= std::fabs(aim_x_)) aim_x_ = 0.0f;
                    else aim_x_ -= step_x;

                    if (std::fabs(step_y) >= std::fabs(aim_y_)) aim_y_ = 0.0f;
                    else aim_y_ -= step_y;

                    if (std::hypot(aim_x_, aim_y_) < cfg_.chase_stop_px) {
                        aim_x_ = 0.0f;
                        aim_y_ = 0.0f;
                    }
                }
            }
        } else {
            const bool keep_micro = (!stick_active_ && last_chase_input_us_ != 0 &&
                                     now >= last_chase_input_us_ &&
                                     (now - last_chase_input_us_) < kMicroAccumHoldUs);
            if (!keep_micro) {
                aim_x_ = 0.0f;
                aim_y_ = 0.0f;
            }
            if (has_cam) {
                /* At rest: glue Chase Reticle anchor directly onto ACV's live targeting reticle
                 * so shoulder switches, strafing, and vertical pitch shifts stay 100% synced. */
                cam_valid_      = true;
                prev_cam_yaw_   = cam.yaw_deg;
                prev_cam_pitch_ = cam.pitch_deg;
                prev_cam_seq_   = cam.seq;
                cam_dt_         = 0.0f;
                anchor_x_       = reticle_x_;
                anchor_y_       = reticle_y_;
            }
            if (stick_active_) {
                stick_active_ = false;
                if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
            }
            if (cfg_.gyro_mode != GyroAimMode::Off) {
                poll_gyro_aim(cam, true);
            }
        }
        return combat_btn_bits;
    }

    /* Fixed Direct Stick mode: short leaky velocity integrator prevents empty sub-frame
     * polls from slamming stick to 128 mid-stroke while preserving instant hand-stop feel. */
    const int dx = accum_dx_;
    const int dy = accum_dy_;
    accum_dx_ = 0;
    accum_dy_ = 0;

    const float decay = std::exp(-dt / kDirectDecayTauSec);
    vel_x_ *= decay;
    vel_y_ *= decay;
    if (dx != 0 || dy != 0) {
        const float inst_x = static_cast<float>(dx) / dt;
        const float inst_y = static_cast<float>(dy) / dt;
        /* Blend aggressively toward new stroke; snap immediately on direction reversal. */
        vel_x_ = (vel_x_ * inst_x < 0.0f) ? inst_x : (vel_x_ * 0.35f + inst_x * 0.65f);
        vel_y_ = (vel_y_ * inst_y < 0.0f) ? inst_y : (vel_y_ * 0.35f + inst_y * 0.65f);
    }

    const float speed = std::hypot(vel_x_, vel_y_);
    if (speed < kDirectStopCps) {
        vel_x_ = 0.0f;
        vel_y_ = 0.0f;
        if (stick_active_) {
            stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
    } else {
        const float sens = (std::clamp(cfg_.sensitivity, 25, 300) / 100.0f) * zoom_scale_;
        const float ymul = std::clamp(cfg_.y_scale, 50, 200) / 100.0f;
        const float sx = vel_x_ * sens * cfg_.base_gain;
        const float sy = vel_y_ * sens * cfg_.base_gain * ymul * (cfg_.invert_y ? -1.0f : 1.0f);
        const StickBytePair st = map_vector_to_stick(sx, sy, std::hypot(sx, sy), cfg_.deadzone, cfg_.gamma);
        if (st.active) {
            if (ops_.set_stick) ops_.set_stick(1, st.x, st.y, 4);
            stick_active_ = true;
        } else if (stick_active_) {
            stick_active_ = false;
            if (ops_.set_stick) ops_.set_stick(1, 128, 128, 1);
        }
    }
    if (stick_active_) {
        gyro_stick_active_ = false;
    } else if (cfg_.gyro_mode != GyroAimMode::Off) {
        poll_gyro_aim(cam, true);
    }
    return combat_btn_bits;
}

/* ===========================================================================
 * Procedural 32x32 ACV Orange Chevron / Caret hardware cursor generator
 * =========================================================================*/
namespace {

float seg_dist(float px, float py, float ax, float ay, float bx, float by)
{
    const float vx = bx - ax, vy = by - ay;
    const float wx = px - ax, wy = py - ay;
    const float denom = vx * vx + vy * vy;
    const float t = (denom > 1e-6f) ? std::clamp((wx * vx + wy * vy) / denom, 0.0f, 1.0f) : 0.0f;
    return std::hypot(px - (ax + t * vx), py - (ay + t * vy));
}

bool point_in_tri(float px, float py,
                  float ax, float ay, float bx, float by, float cx, float cy)
{
    const float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
    const float d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
    const float d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
    const bool has_neg = (d1 < 0.0f) || (d2 < 0.0f) || (d3 < 0.0f);
    const bool has_pos = (d1 > 0.0f) || (d2 > 0.0f) || (d3 > 0.0f);
    return !(has_neg && has_pos);
}

float tri_sdf(float px, float py,
              float ax, float ay, float bx, float by, float cx, float cy)
{
    const float d = std::min(seg_dist(px, py, ax, ay, bx, by),
                    std::min(seg_dist(px, py, bx, by, cx, cy),
                             seg_dist(px, py, cx, cy, ax, ay)));
    return point_in_tri(px, py, ax, ay, bx, by, cx, cy) ? -d : d;
}

} // namespace

void generate_chevron_cursor_rgba(uint8_t* out_rgba, int size)
{
    if (!out_rgba || size <= 0) return;
    const float s = static_cast<float>(size) / 32.0f;
    /* Crisp faceted ACV notched chevron/caret pointing to hotspot (2, 2). */
    const float ax = 2.0f * s,  ay = 2.0f * s;
    const float bx = 24.0f * s, by = 9.5f * s;
    const float cx = 12.0f * s, cy = 12.0f * s;
    const float dx = 9.5f * s,  dy = 24.0f * s;
    const float rim_w = 1.45f * s;

    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float acc_r = 0.0f, acc_g = 0.0f, acc_b = 0.0f, acc_a = 0.0f;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    const float px = static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) * 0.25f;
                    const float py = static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) * 0.25f;
                    const float d_up = tri_sdf(px, py, ax, ay, bx, by, cx, cy);
                    const float d_lo = tri_sdf(px, py, ax, ay, cx, cy, dx, dy);
                    const float d = std::min(d_up, d_lo);
                    if (d <= 0.0f) {
                        /* Faceted ACV orange gradient: brighter amber on top wing, deeper fiery
                         * orange on bottom wing, subtle warm highlight near leading tip. */
                        const float tip_t = std::clamp(std::hypot(px - ax, py - ay) / (22.0f * s), 0.0f, 1.0f);
                        const bool upper = (d_up <= d_lo);
                        float r = upper ? (255.0f - 10.0f * tip_t) : (238.0f - 28.0f * tip_t);
                        float g = upper ? (174.0f - 66.0f * tip_t) : (106.0f - 36.0f * tip_t);
                        float b = upper ? (74.0f  - 44.0f * tip_t) : (32.0f  - 16.0f * tip_t);
                        /* Subtle inner specular ridge along leading edge */
                        const float spine = seg_dist(px, py, ax, ay, cx, cy);
                        if (spine < 0.85f * s) {
                            const float sp = 1.0f - spine / (0.85f * s);
                            r = std::min(255.0f, r + 40.0f * sp);
                            g = std::min(255.0f, g + 58.0f * sp);
                            b = std::min(255.0f, b + 52.0f * sp);
                        }
                        acc_r += r; acc_g += g; acc_b += b; acc_a += 1.0f;
                    } else if (d <= rim_w) {
                        /* Dark gunmetal outline for crisp contrast over bright cyan & white UI. */
                        acc_r += 10.0f; acc_g += 13.0f; acc_b += 18.0f; acc_a += 1.0f;
                    }
                }
            }
            uint8_t* dst = &out_rgba[(static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 4u];
            if (acc_a > 0.0f) {
                dst[0] = static_cast<uint8_t>(std::clamp(std::lround(acc_r / acc_a), 0l, 255l));
                dst[1] = static_cast<uint8_t>(std::clamp(std::lround(acc_g / acc_a), 0l, 255l));
                dst[2] = static_cast<uint8_t>(std::clamp(std::lround(acc_b / acc_a), 0l, 255l));
                dst[3] = static_cast<uint8_t>(std::clamp(std::lround((acc_a / 16.0f) * 255.0f), 0l, 255l));
            } else {
                dst[0] = dst[1] = dst[2] = dst[3] = 0u;
            }
        }
    }
}

/* ===========================================================================
 * Live runtime singleton (skipped in standalone unit test builds)
 * =========================================================================*/
#ifndef ACV_INPUT_UNIT_TEST

namespace {

/* Recursive because Win32 ReleaseCapture()/SetCapture()/ClipCursor()/SetCursorPos()
 * invoked on the window thread synchronously dispatch WM_CAPTURECHANGED / WM_SETCURSOR
 * back into WndProc -> input_handle_window_msg() on the same thread before returning. */
std::recursive_mutex g_input_mtx;
InputController* g_input = nullptr;
std::atomic<bool> g_mouse_captured_fast{false};
std::atomic<bool> g_cursor_hidden_fast{false};
#ifndef _WIN32
SDL_Cursor* g_sdl_custom_cursor = nullptr;
#else
HCURSOR     g_win32_custom_cursor = nullptr;
#endif

uint64_t host_now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

int host_no_user_input()
{
    const char* e = std::getenv("PS3_NO_USER_INPUT");
    return (e && e[0] && e[0] != '0') ? 1 : 0;
}

extern "C" void rsx_d3d12_post_message(unsigned msg, unsigned long long wp, long long lp);

/* Reserve WM_APP + 0x70..0x72 strictly outside rsx_d3d12_backend.c's WM_APP + 0x50..0x5F band
 * (WM_RSX_DISPLAY = WM_APP+0x54, WM_RSX_WINDOW_SIZE = WM_APP+0x55). */
constexpr unsigned kMsgAcvSyncRelativeMouse = 0x8000u + 0x70u; /* WM_APP + 0x70 */
constexpr unsigned kMsgAcvSyncDragCapture   = 0x8000u + 0x71u; /* WM_APP + 0x71 */
constexpr unsigned kMsgAcvSyncCursorVisible = 0x8000u + 0x72u; /* WM_APP + 0x72 */

std::atomic<unsigned long long> g_win_thread_id{0};

unsigned long long current_thread_tag()
{
#ifndef _WIN32
    return static_cast<unsigned long long>(SDL_ThreadID());
#else
    return static_cast<unsigned long long>(GetCurrentThreadId());
#endif
}

bool on_window_thread()
{
    const unsigned long long wt = g_win_thread_id.load(std::memory_order_acquire);
    return wt != 0 && wt == current_thread_tag();
}

int host_set_cursor_hidden_impl(void* hwnd, int hide)
{
#ifndef _WIN32
    (void)hwnd;
    if (SDL_GetRelativeMouseMode()) {
        /* Relative mouse mode already hides the OS cursor; defer reveal until uncaptured. */
        return 0;
    }
    SDL_ShowCursor(hide ? SDL_DISABLE : SDL_ENABLE);
    if (!hide && g_sdl_custom_cursor && SDL_GetCursor() != g_sdl_custom_cursor) {
        SDL_SetCursor(g_sdl_custom_cursor);
    }
    return 0;
#else
    if (!hwnd) return 0;
    HWND w = static_cast<HWND>(hwnd);
    if (GetForegroundWindow() != w) return 0;
    POINT pt{};
    RECT rc{};
    if (GetCursorPos(&pt) && GetClientRect(w, &rc) && ScreenToClient(w, &pt) && PtInRect(&rc, pt)) {
        if (hide || g_mouse_captured_fast.load(std::memory_order_acquire)) {
            SetCursor(NULL);
        } else if (g_win32_custom_cursor) {
            SetCursor(g_win32_custom_cursor);
        } else {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
        }
    }
    return 0;
#endif
}

int host_set_cursor_hidden(void* hwnd, int hide)
{
    g_cursor_hidden_fast.store(hide != 0, std::memory_order_release);
    if (!on_window_thread()) {
        rsx_d3d12_post_message(kMsgAcvSyncCursorVisible, 0ull, hide ? 1LL : 0LL);
        return 0;
    }
    return host_set_cursor_hidden_impl(hwnd, hide);
}

int host_set_relative_mouse_impl(void* hwnd, int on)
{
#ifndef _WIN32
    (void)hwnd;
    int rc = SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
    if (rc != 0) {
        static int s_warned = 0;
        if (!s_warned++) {
            std::fprintf(stderr, "[ACV-Input] SDL_SetRelativeMouseMode(%d) failed: %s\n", on, SDL_GetError());
        }
    }
    if (!on) {
        host_set_cursor_hidden_impl(hwnd, g_cursor_hidden_fast.load(std::memory_order_acquire) ? 1 : 0);
    }
    return rc;
#else
    if (on) {
        if (!hwnd) return -1;
        RECT rc{};
        if (!GetClientRect(static_cast<HWND>(hwnd), &rc)) return -1;
        POINT tl{ rc.left, rc.top };
        POINT br{ rc.right, rc.bottom };
        ClientToScreen(static_cast<HWND>(hwnd), &tl);
        ClientToScreen(static_cast<HWND>(hwnd), &br);
        RECT clip{ tl.x, tl.y, br.x, br.y };
        ClipCursor(&clip);
        SetCursorPos((tl.x + br.x) / 2, (tl.y + br.y) / 2);
        SetCursor(NULL);
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01; /* HID_USAGE_PAGE_GENERIC */
        rid.usUsage     = 0x02; /* HID_USAGE_GENERIC_MOUSE */
        rid.dwFlags     = 0;
        rid.hwndTarget  = static_cast<HWND>(hwnd);
        const BOOL raw_ok = RegisterRawInputDevices(&rid, 1, sizeof(rid));
        g_win32_raw_mouse_active.store(raw_ok != FALSE, std::memory_order_release);
        return 0;
    } else {
        if (g_win32_raw_mouse_active.exchange(false, std::memory_order_acq_rel)) {
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01;
            rid.usUsage     = 0x02;
            rid.dwFlags     = RIDEV_REMOVE;
            rid.hwndTarget  = nullptr;
            RegisterRawInputDevices(&rid, 1, sizeof(rid));
        }
        ClipCursor(NULL);
        host_set_cursor_hidden_impl(hwnd, g_cursor_hidden_fast.load(std::memory_order_acquire) ? 1 : 0);
        return 0;
    }
#endif
}

int host_set_relative_mouse(void* hwnd, int on)
{
    if (on) {
        g_mouse_captured_fast.store(true, std::memory_order_release);
    } else {
        g_mouse_captured_fast.store(false, std::memory_order_release);
    }
    if (!on_window_thread()) {
        rsx_d3d12_post_message(kMsgAcvSyncRelativeMouse, 0ull, on ? 1LL : 0LL);
        return 0;
    }
    const int rc = host_set_relative_mouse_impl(hwnd, on);
    if (on && rc != 0) {
        g_mouse_captured_fast.store(false, std::memory_order_release);
    }
    return rc;
}

int host_set_drag_capture_impl(void* hwnd, int on)
{
#ifndef _WIN32
    (void)hwnd;
    return SDL_CaptureMouse(on ? SDL_TRUE : SDL_FALSE);
#else
    if (on) {
        if (!hwnd) return -1;
        SetCapture(static_cast<HWND>(hwnd));
        return 0;
    }
    if (!hwnd || GetCapture() == static_cast<HWND>(hwnd)) {
        ReleaseCapture();
    }
    return 0;
#endif
}

int host_set_drag_capture(void* hwnd, int on)
{
    if (!on_window_thread()) {
        rsx_d3d12_post_message(kMsgAcvSyncDragCapture, 0ull, on ? 1LL : 0LL);
        return 0;
    }
    return host_set_drag_capture_impl(hwnd, on);
}

bool host_query_window_size(void* hwnd, unsigned* out_w, unsigned* out_h)
{
    if (!hwnd || !out_w || !out_h) return false;
#ifndef _WIN32
    int w = 0, h = 0;
    SDL_GetWindowSize(static_cast<SDL_Window*>(hwnd), &w, &h);
    if (w <= 0 || h <= 0) return false;
    *out_w = static_cast<unsigned>(w);
    *out_h = static_cast<unsigned>(h);
    return true;
#else
    RECT rc{};
    if (!GetClientRect(static_cast<HWND>(hwnd), &rc)) return false;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    *out_w = static_cast<unsigned>(w);
    *out_h = static_cast<unsigned>(h);
    return true;
#endif
}

#ifdef _WIN32
struct XInputGamepadRaw {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct XInputStateRaw {
    DWORD           dwPacketNumber;
    XInputGamepadRaw Gamepad;
};
using FnXInputGetStateRaw = DWORD (WINAPI*)(DWORD, XInputStateRaw*);

FnXInputGetStateRaw get_xinput_get_state()
{
    static FnXInputGetStateRaw s_fn = []() -> FnXInputGetStateRaw {
        const char* dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        for (const char* name : dlls) {
            HMODULE mod = GetModuleHandleA(name);
            if (!mod) mod = LoadLibraryA(name);
            if (mod) {
                auto fn = reinterpret_cast<FnXInputGetStateRaw>(GetProcAddress(mod, "XInputGetState"));
                if (fn) return fn;
            }
        }
        return nullptr;
    }();
    return s_fn;
}
#endif

bool poll_physical_chord_pressed(OverlayPadShortcut mode)
{
    if (mode == OverlayPadShortcut::Off || host_no_user_input() || !cellPad_host_pads_on()) {
        return false;
    }
    const bool use_start_select = (mode == OverlayPadShortcut::HoldStartSelect);
#ifdef _WIN32
    auto fn = get_xinput_get_state();
    if (fn) {
        const WORD want_xi = use_start_select
            ? static_cast<WORD>(0x0010u | 0x0020u) /* XINPUT_GAMEPAD_START | BACK */
            : static_cast<WORD>(0x0040u | 0x0080u); /* XINPUT_GAMEPAD_LEFT_THUMB | RIGHT_THUMB */
        for (DWORD u = 0; u < 4; u++) {
            XInputStateRaw xs{};
            if (fn(u, &xs) == ERROR_SUCCESS && (xs.Gamepad.wButtons & want_xi) == want_xi) {
                return true;
            }
        }
    }
#endif
    /* On Windows: native Sony DS4/DualSense HID. On Linux: cellPad's open SDL
     * controllers read under SDL_LockJoysticks() without calling SDL_NumJoysticks()
     * off the SDL event thread (which races with sdl2-compat's JoystickList). */
    PadHidSonyState hid[4]{};
    const int nhid = pad_hid_sony_poll(hid, 4);
    const uint16_t want_cell = use_start_select
        ? static_cast<uint16_t>(0x0001u | 0x0008u) /* CELL_PAD_CTRL_SELECT | START */
        : static_cast<uint16_t>(0x0002u | 0x0004u); /* CELL_PAD_CTRL_L3 | R3 */
    for (int k = 0; k < nhid; k++) {
        if ((hid[k].buttons & want_cell) == want_cell) {
            return true;
        }
    }
    return false;
}

std::mutex      g_stick_chord_mtx;
StickChordState g_stick_chord;
std::atomic<int> g_overlay_pad_shortcut{static_cast<int>(OverlayPadShortcut::HoldStartSelect)};
std::atomic<void (*)()> g_pad_release_guard_hook{nullptr};

bool poll_physical_gamepad_activity(GlyphScheme* out_scheme)
{
    static std::atomic<uint64_t> s_last_check_us{0};
    const uint64_t t = host_now_us();
    uint64_t prev = s_last_check_us.load(std::memory_order_relaxed);
    if (prev != 0 && t >= prev && (t - prev) < 50000ull) {
        return false;
    }
    if (!s_last_check_us.compare_exchange_strong(prev, t, std::memory_order_acq_rel)) {
        return false;
    }

    char buf[64]{};
    if (cellPad_host_controllers(buf, static_cast<int>(sizeof(buf))) <= 0) {
        return false;
    }
#ifndef _WIN32
    bool active = false;
    GlyphScheme detected = GlyphScheme::PlayStation;
    SDL_LockJoysticks();
    const int njoy = SDL_NumJoysticks();
    for (int i = 0; i < njoy && !active; i++) {
        if (!SDL_IsGameController(i)) continue;
        const SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(i);
        if (jid < 0) continue;
        SDL_GameController* gc = SDL_GameControllerFromInstanceID(jid);
        if (!gc) continue;
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
            if (SDL_GameControllerGetButton(gc, static_cast<SDL_GameControllerButton>(b))) {
                active = true;
                break;
            }
        }
        if (!active) {
            for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
                const int v = SDL_GameControllerGetAxis(gc, static_cast<SDL_GameControllerAxis>(a));
                if (v > 10000 || v < -10000) {
                    active = true;
                    break;
                }
            }
        }
        if (active) {
            const char* cname = SDL_GameControllerName(gc);
            if (!cname || !cname[0]) {
                SDL_Joystick* js = SDL_GameControllerGetJoystick(gc);
                cname = js ? SDL_JoystickName(js) : nullptr;
            }
            detected = glyph_scheme_from_controller_name(cname);
        }
    }
    SDL_UnlockJoysticks();
    if (active && out_scheme) *out_scheme = detected;
    return active;
#else
    auto fn = get_xinput_get_state();
    if (fn) {
        for (DWORD u = 0; u < 4; u++) {
            XInputStateRaw xs{};
            if (fn(u, &xs) != ERROR_SUCCESS) continue;
            if (xs.Gamepad.wButtons != 0 ||
                xs.Gamepad.bLeftTrigger > 60 || xs.Gamepad.bRightTrigger > 60 ||
                xs.Gamepad.sThumbLX > 10000 || xs.Gamepad.sThumbLX < -10000 ||
                xs.Gamepad.sThumbLY > 10000 || xs.Gamepad.sThumbLY < -10000 ||
                xs.Gamepad.sThumbRX > 10000 || xs.Gamepad.sThumbRX < -10000 ||
                xs.Gamepad.sThumbRY > 10000 || xs.Gamepad.sThumbRY < -10000) {
                if (out_scheme) *out_scheme = GlyphScheme::Xbox360;
                return true;
            }
        }
    }
    PadHidSonyState hid[4]{};
    const int nhid = pad_hid_sony_poll(hid, 4);
    for (int k = 0; k < nhid; k++) {
        if (hid[k].buttons != 0 || hid[k].l2 > 60 || hid[k].r2 > 60 ||
            std::abs(static_cast<int>(hid[k].lx) - 128) > 40 ||
            std::abs(static_cast<int>(hid[k].ly) - 128) > 40 ||
            std::abs(static_cast<int>(hid[k].rx) - 128) > 40 ||
            std::abs(static_cast<int>(hid[k].ry) - 128) > 40) {
            if (out_scheme) *out_scheme = GlyphScheme::PlayStation;
            return true;
        }
    }
    return false;
#endif
}

unsigned acv_pad_title_hook_cb()
{
    unsigned bits = 0u;
    {
        std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
        bits = g_input ? g_input->poll_pad_hook() : 0u;
        g_mouse_captured_fast.store(g_input ? g_input->mouse_captured() : false,
                                    std::memory_order_release);
    }
    if (auto cb = g_pad_release_guard_hook.load(std::memory_order_acquire)) {
        cb();
    }
    GlyphScheme pad_scheme = GlyphScheme::PlayStation;
    if (!host_no_user_input() && poll_physical_gamepad_activity(&pad_scheme)) {
        glyphs_notify_gamepad_activity(pad_scheme);
    }
    glyphs_tick(cellPad_host_keys_out() != 0);
    return bits;
}

MouseLookConfig make_mouselook_cfg(const LauncherConfig& cfg)
{
    MouseLookConfig mc{};
    mc.enabled          = cfg.kbm_enabled;
    mc.mouse_look       = cfg.mouse_look;
    mc.chase_reticle    = (cfg.mouse_aim_mode == MouseAimMode::ChaseReticle);
    mc.mouse_menus      = cfg.mouse_menus;
    mc.sensitivity      = cfg.mouse_sensitivity;
    mc.zoom_sensitivity = cfg.zoom_sensitivity;
    mc.y_scale          = cfg.mouse_y_scale;
    mc.chase_elasticity = cfg.chase_elasticity;
    mc.invert_y         = cfg.mouse_invert_y;
    mc.gyro_mode        = static_cast<GyroAimMode>(std::clamp(cfg.gyro_mode, 0, 3));
    mc.gyro_sensitivity = cfg.gyro_sensitivity;
    mc.gyro_invert_y    = cfg.gyro_invert_y;
    mc.deadzone         = std::clamp(cfg.mouse_deadzone, 15, 45) / 100.0f;
    mc.gamma            = std::clamp(cfg.mouse_gamma, 40, 100) / 100.0f;
    return mc;
}

bool host_query_lock_sight(CameraSightSample* out)
{
    if (!out) return false;
    const LockSightState ls = ui_get_lock_sight_state();
    out->active         = ls.active;
    out->scan_mode      = ls.scan_mode;
    out->sniper_mode    = camera_is_sniper_mode_active();
    out->screen_x       = ls.screen_x;
    out->screen_y       = ls.screen_y;
    out->px_per_deg     = ls.px_per_deg;
    out->camera_fov_deg = camera_get_last_orig_fov_deg();
    out->pitch_deg      = ls.pitch_deg;
    out->yaw_deg        = ls.yaw_deg;
    out->seq            = ls.seq;
    return ls.active;
}

bool host_query_gyro(float out_rad_s[3], bool want_enabled)
{
    if (!out_rad_s || host_no_user_input()) return false;
    out_rad_s[0] = out_rad_s[1] = out_rad_s[2] = 0.0f;
#ifndef _WIN32
#  if defined(SDL_VERSION_ATLEAST)
#    if SDL_VERSION_ATLEAST(2, 0, 14)
#      define ACV_HAS_SDL_GYRO 1
#    endif
#  endif
#endif
#ifdef ACV_HAS_SDL_GYRO
    if (!(SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER)) {
        return false;
    }
    SDL_LockJoysticks();
    bool got = false;
    const int njoy = SDL_NumJoysticks();
    for (int i = 0; i < njoy; ++i) {
        if (!SDL_IsGameController(i)) continue;
        const SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(i);
        if (jid < 0) continue;
        SDL_GameController* gc = SDL_GameControllerFromInstanceID(jid);
        if (!gc) continue;
        if (!SDL_GameControllerHasSensor(gc, SDL_SENSOR_GYRO)) continue;
        const SDL_bool cur_en = SDL_GameControllerIsSensorEnabled(gc, SDL_SENSOR_GYRO);
        if (want_enabled && !cur_en) {
            SDL_GameControllerSetSensorEnabled(gc, SDL_SENSOR_GYRO, SDL_TRUE);
        } else if (!want_enabled && cur_en) {
            SDL_GameControllerSetSensorEnabled(gc, SDL_SENSOR_GYRO, SDL_FALSE);
            continue;
        }
        if (want_enabled && SDL_GameControllerGetSensorData(gc, SDL_SENSOR_GYRO, out_rad_s, 3) == 0) {
            got = true;
            break;
        }
    }
    SDL_UnlockJoysticks();
    return got;
#else
    (void)want_enabled;
    return false;
#endif
}

unsigned host_pad_triggers_held()
{
    if (host_no_user_input() || !cellPad_host_pads_on()) {
        return 0u;
    }
    unsigned mask = 0u;
#ifndef _WIN32
    if (!(SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER)) {
        return 0u;
    }
    SDL_LockJoysticks();
    const int njoy = SDL_NumJoysticks();
    for (int i = 0; i < njoy; i++) {
        if (!SDL_IsGameController(i)) continue;
        const SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(i);
        if (jid < 0) continue;
        SDL_GameController* gc = SDL_GameControllerFromInstanceID(jid);
        if (!gc) continue;
        if (SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 2000) {
            mask |= 1u;
        }
        if (SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 2000) {
            mask |= 2u;
        }
    }
    SDL_UnlockJoysticks();
#else
    auto fn = get_xinput_get_state();
    if (fn) {
        for (DWORD u = 0; u < 4; u++) {
            XInputStateRaw xs{};
            if (fn(u, &xs) == ERROR_SUCCESS) {
                if (xs.Gamepad.bRightTrigger > 25) mask |= 1u;
                if (xs.Gamepad.bLeftTrigger  > 25) mask |= 2u;
            }
        }
    }
    PadHidSonyState hid[4]{};
    const int nhid = pad_hid_sony_poll(hid, 4);
    for (int k = 0; k < nhid; k++) {
        if (hid[k].r2 > 25 || (hid[k].buttons & 0x0200u)) mask |= 1u;
        if (hid[k].l2 > 25 || (hid[k].buttons & 0x0100u)) mask |= 2u;
    }
#endif
    /* Bit 4u exposes post-PAD_MAP L2 for GyroAimMode::AimL2 without affecting
     * the physical LT/RT (bits 1u/2u) lizard-mode click guard on Steam Deck. */
    if ((g_pad0_buttons & 0x0100u) != 0u) mask |= 4u;
    return mask;
}

const char* host_get_pad_keys()
{
    return std::getenv("PAD_KEYS");
}

static uint8_t host_ui_decoration_mode()
{
    return static_cast<uint8_t>(ui_mouse_get_decoration_mode());
}

static void host_ui_decoration_drag(uint8_t kind, float dx, float dy, unsigned mods)
{
    ui_mouse_on_decoration_drag(static_cast<DecorDragKind>(kind), dx, dy, mods);
}

static bool host_ui_decoration_nudge(uint8_t action, unsigned mods)
{
    return ui_mouse_on_decoration_nudge(static_cast<DecorActionId>(action), mods);
}

static unsigned host_query_mod_keys()
{
    unsigned m = 0u;
    if (input_shift_held()) m |= kModShift;
    if (input_ctrl_held())  m |= kModCtrl;
    if (input_alt_held())   m |= kModAlt;
    return m;
}

static int acv_pad_key_suppress_cb(int vk)
{
    const uint8_t dmode = static_cast<uint8_t>(ui_mouse_get_decoration_mode());
    if (dmode == 0u) return 0;
    return should_suppress_pad_key_for_decor(dmode, vk) ? 1 : 0;
}

void ensure_input_locked()
{
    if (!g_input) {
        InputHostOps ops{};
        ops.set_host_hold        = cellPad_set_host_hold;
        ops.set_mouse_buttons    = cellPad_host_mouse_buttons;
        ops.send_mouse_wheel     = cellPad_host_mouse_wheel;
        ops.set_stick            = cellPad_host_stick;
        ops.keys_out             = cellPad_host_keys_out;
        ops.no_user_input        = host_no_user_input;
        ops.pad_triggers_held    = host_pad_triggers_held;
        ops.get_pad_keys         = host_get_pad_keys;
        ops.set_relative_mouse   = host_set_relative_mouse;
        ops.set_drag_capture     = host_set_drag_capture;
        ops.set_cursor_hidden    = host_set_cursor_hidden;
        ops.now_us               = host_now_us;
        ops.ui_menu_active       = ui_mouse_is_active;
        ops.ui_menu_viewport     = ui_mouse_update_viewport;
        ops.ui_menu_move         = ui_mouse_on_move;
        ops.ui_menu_lclick       = ui_mouse_on_lclick;
        ops.ui_menu_lbutton_up   = ui_mouse_on_lbutton_up;
        ops.ui_menu_rclick       = ui_mouse_on_rclick;
        ops.ui_menu_wheel        = ui_mouse_on_wheel;
        ops.ui_menu_wheel_ex     = ui_mouse_on_wheel_ex;
        ops.ui_decoration_mode   = host_ui_decoration_mode;
        ops.ui_decoration_drag   = host_ui_decoration_drag;
        ops.ui_decoration_nudge  = host_ui_decoration_nudge;
        ops.query_mod_keys       = host_query_mod_keys;
        ops.ui_menu_poll_pad     = ui_mouse_poll_pad_bits;
        ops.ui_menu_reset_pulses = ui_mouse_reset_pulses;
        ops.query_window_size    = host_query_window_size;
        ops.query_lock_sight     = host_query_lock_sight;
        ops.query_gyro           = host_query_gyro;
        g_input = new InputController(ops);
        g_pad_title_hook = acv_pad_title_hook_cb;
        g_pad_key_suppress_hook = acv_pad_key_suppress_cb;
    }
}

} // namespace

GlyphMode to_glyph_mode(ButtonGlyphMode m)
{
    if (m == ButtonGlyphMode::Kbm) return GlyphMode::Kbm;
    if (m == ButtonGlyphMode::PlayStation) return GlyphMode::PlayStation;
    if (m == ButtonGlyphMode::Xbox360) return GlyphMode::Xbox360;
    if (m == ButtonGlyphMode::SteamDeck) return GlyphMode::SteamDeck;
    return GlyphMode::Auto;
}

static void sync_glyphs_from_config(const LauncherConfig& cfg)
{
    glyphs_set_kbm_enabled(cfg.kbm_enabled);
    glyphs_set_mode(to_glyph_mode(cfg.button_glyphs));
    std::string keys = effective_pad_keys_for_config(cfg);
    if (cfg.user_pad_keys_override) {
        if (const char* env_keys = std::getenv("PAD_KEYS"); env_keys && env_keys[0]) {
            /* Match cellPad.c s_pad_keys_default for any omitted targets in partial env overrides. */
            static constexpr const char* kCellPadNativeDefaults =
                "select=tab,start=enter,up=up,right=right,down=down,left=left,"
                "l2=1,r2=2,l1=q,r1=w,triangle=s,circle=x,cross=z,square=a,"
                "l3=-,r3=-,ls_up=up,ls_down=down,ls_left=left,ls_right=right";
            keys = std::string(kCellPadNativeDefaults) + "," + env_keys;
        }
    }
    std::string map = effective_pad_map_for_config(cfg);
    if (cfg.user_pad_map_override) {
        if (const char* env_map = std::getenv("PAD_MAP"); env_map && env_map[0]) {
            map = env_map;
        }
    }
    glyphs_set_bindings(keys.c_str(), map.c_str(), cfg.kbm_enabled && cfg.mouse_look);
}

void input_init(const LauncherConfig& cfg)
{
    std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
    ensure_input_locked();
    ui_mouse_set_enabled(cfg.kbm_enabled && cfg.mouse_menus);
    sync_glyphs_from_config(cfg);
    g_overlay_pad_shortcut.store(static_cast<int>(cfg.overlay_pad_shortcut), std::memory_order_release);
    g_input->set_config(make_mouselook_cfg(cfg));
    g_mouse_captured_fast.store(g_input->mouse_captured(), std::memory_order_release);
}

void input_apply_config(const LauncherConfig& cfg)
{
    std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
    ensure_input_locked();
    ui_mouse_set_enabled(cfg.kbm_enabled && cfg.mouse_menus);
    sync_glyphs_from_config(cfg);
    g_overlay_pad_shortcut.store(static_cast<int>(cfg.overlay_pad_shortcut), std::memory_order_release);
    g_input->set_config(make_mouselook_cfg(cfg));
    g_mouse_captured_fast.store(g_input->mouse_captured(), std::memory_order_release);
}

void input_set_overlay_visible(bool visible, void* hwnd)
{
    std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
    ensure_input_locked();
    g_input->set_overlay_visible(visible, hwnd);
    g_mouse_captured_fast.store(g_input->mouse_captured(), std::memory_order_release);
}

bool input_is_mouse_captured()
{
    return g_mouse_captured_fast.load(std::memory_order_acquire);
}

AimReticleState input_get_aim_reticle()
{
    std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
    return g_input ? g_input->aim_reticle() : AimReticleState{};
}

int input_handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp)
{
    bool notify_kbm = false;
    int rc = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(g_input_mtx);
        ensure_input_locked();
        if (!g_input->overlay_visible() && !host_no_user_input()) {
            if (msg == kMsgKeyDown || msg == kMsgLButtonDown || msg == kMsgRButtonDown ||
                msg == kMsgMButtonDown || msg == kMsgMouseWheel || msg == kMsgRsxMouseMotion) {
                notify_kbm = true;
            }
        }
        rc = g_input->handle_window_msg(hwnd, msg, wp, lp);
        g_mouse_captured_fast.store(g_input->mouse_captured(), std::memory_order_release);
    }
    if (notify_kbm) {
        glyphs_notify_kbm_activity();
    }
    return rc;
}

bool input_query_window_size(void* hwnd, unsigned* out_w, unsigned* out_h)
{
    return host_query_window_size(hwnd, out_w, out_h);
}

bool input_poll_stick_chord_toggle()
{
    const auto mode = static_cast<OverlayPadShortcut>(
        std::clamp(g_overlay_pad_shortcut.load(std::memory_order_acquire), 0, 3));
    if (mode == OverlayPadShortcut::Off) {
        std::lock_guard<std::mutex> lk(g_stick_chord_mtx);
        g_stick_chord.reset();
        return false;
    }
    /* Throttle physical pad polling on the RSX Submit thread to 25 Hz (40 ms) so
     * SDL_LockJoysticks() does not contend every frame with window_thread / cellPad
     * while still sampling 10x faster than the 400 ms Start+Select hold threshold. */
    static std::atomic<uint64_t> s_last_chord_poll_us{0};
    const uint64_t now_us = host_now_us();
    uint64_t prev_us = s_last_chord_poll_us.load(std::memory_order_relaxed);
    if (prev_us != 0 && now_us >= prev_us && (now_us - prev_us) < 40000ull) {
        return false;
    }
    if (!s_last_chord_poll_us.compare_exchange_strong(prev_us, now_us, std::memory_order_acq_rel)) {
        return false;
    }
    const bool pressed = poll_physical_chord_pressed(mode);
    const uint64_t hold_us = (mode == OverlayPadShortcut::TapL3R3) ? 0ull : 400000ull;
    std::lock_guard<std::mutex> lk(g_stick_chord_mtx);
    return g_stick_chord.update(pressed, now_us, hold_us);
}

void input_set_preboot_gamepad_active(bool active)
{
#ifndef _WIN32
    /* On Linux, window_thread owns SDL_INIT_GAMECONTROLLER and cellPad's open
     * controller table from window creation; a synchronous pad sync ensures
     * PrebootMenu sees connected controllers immediately without calling
     * SDL_NumJoysticks() off the SDL event thread. */
    if (active && !host_no_user_input()) {
        rsx_d3d12_sdl_sync_pad_now();
    }
#else
    (void)active;
#endif
}

bool input_has_connected_gamepad(bool is_preboot)
{
    (void)is_preboot;
    if (host_no_user_input() || !cellPad_host_pads_on()) {
        return false;
    }
#ifdef _WIN32
    auto fn = get_xinput_get_state();
    if (fn) {
        for (DWORD u = 0; u < 4; ++u) {
            XInputStateRaw xs{};
            if (fn(u, &xs) == ERROR_SUCCESS) return true;
        }
    }
#endif
    PadHidSonyState hid[4]{};
    return pad_hid_sony_poll(hid, 4) > 0;
}

uint32_t input_poll_menu_gamepad_raw(bool is_preboot)
{
    (void)is_preboot;
    if (host_no_user_input() || !cellPad_host_pads_on()) {
        return kMenuPadNone;
    }
    uint32_t bits = kMenuPadNone;
#ifdef _WIN32
    auto fn = get_xinput_get_state();
    if (fn) {
        for (DWORD u = 0; u < 4; ++u) {
            XInputStateRaw xs{};
            if (fn(u, &xs) != ERROR_SUCCESS) continue;
            const WORD w = xs.Gamepad.wButtons;
            if (w & 0x0001u) bits |= kMenuPadUp;
            if (w & 0x0002u) bits |= kMenuPadDown;
            if (w & 0x0004u) bits |= kMenuPadLeft;
            if (w & 0x0008u) bits |= kMenuPadRight;
            if (w & 0x0010u) bits |= kMenuPadStart;
            if (w & 0x0100u) bits |= kMenuPadPrevTab;
            if (w & 0x0200u) bits |= kMenuPadNextTab;
            if (w & 0x1000u) bits |= kMenuPadAccept;
            if (w & 0x2000u) bits |= kMenuPadCancel;
            if (w & 0x4000u) bits |= kMenuPadStepBack;
            bits |= menu_stick_to_dir_bits(
                static_cast<int32_t>(xs.Gamepad.sThumbLX),
                -static_cast<int32_t>(xs.Gamepad.sThumbLY));
        }
    }
#endif
    PadHidSonyState hid[4]{};
    const int nhid = pad_hid_sony_poll(hid, 4);
    for (int k = 0; k < nhid; ++k) {
        const uint16_t b = hid[k].buttons;
        if (b & 0x0010u) bits |= kMenuPadUp;
        if (b & 0x0040u) bits |= kMenuPadDown;
        if (b & 0x0080u) bits |= kMenuPadLeft;
        if (b & 0x0020u) bits |= kMenuPadRight;
        if (b & 0x4000u) bits |= kMenuPadAccept;
        if (b & 0x2000u) bits |= kMenuPadCancel;
        if (b & 0x8000u) bits |= kMenuPadStepBack;
        if (b & 0x0400u) bits |= kMenuPadPrevTab;
        if (b & 0x0800u) bits |= kMenuPadNextTab;
        if (b & 0x0008u) bits |= kMenuPadStart;
        bits |= menu_stick_u8_to_dir_bits(hid[k].lx, hid[k].ly);
    }
    return bits;
}

uint16_t input_poll_raw_gamepad_buttons(bool is_preboot)
{
    (void)is_preboot;
    if (host_no_user_input() || !cellPad_host_pads_on()) {
        return 0u;
    }
    uint16_t b = 0u;
#ifdef _WIN32
    auto fn = get_xinput_get_state();
    if (fn) {
        for (DWORD u = 0; u < 4; ++u) {
            XInputStateRaw xs{};
            if (fn(u, &xs) != ERROR_SUCCESS) continue;
            const WORD w = xs.Gamepad.wButtons;
            if (w & 0x0020u) b |= 0x0001u; /* Back -> select */
            if (w & 0x0040u) b |= 0x0002u; /* LThumb -> l3 */
            if (w & 0x0080u) b |= 0x0004u; /* RThumb -> r3 */
            if (w & 0x0010u) b |= 0x0008u; /* Start -> start */
            if (w & 0x0001u) b |= 0x0010u; /* D-Up -> up */
            if (w & 0x0008u) b |= 0x0020u; /* D-Right -> right */
            if (w & 0x0002u) b |= 0x0040u; /* D-Down -> down */
            if (w & 0x0004u) b |= 0x0080u; /* D-Left -> left */
            if (xs.Gamepad.bLeftTrigger > 64)  b |= 0x0100u; /* LT -> l2 */
            if (xs.Gamepad.bRightTrigger > 64) b |= 0x0200u; /* RT -> r2 */
            if (w & 0x0100u) b |= 0x0400u; /* LB -> l1 */
            if (w & 0x0200u) b |= 0x0800u; /* RB -> r1 */
            if (w & 0x8000u) b |= 0x1000u; /* Y -> triangle */
            if (w & 0x2000u) b |= 0x2000u; /* B -> circle */
            if (w & 0x1000u) b |= 0x4000u; /* A -> cross */
            if (w & 0x4000u) b |= 0x8000u; /* X -> square */
        }
    }
#endif
    PadHidSonyState hid[4]{};
    const int nhid = pad_hid_sony_poll(hid, 4);
    for (int k = 0; k < nhid; ++k) {
        b |= hid[k].buttons;
    }
    return b;
}

uint64_t input_now_us()
{
    return host_now_us();
}

void input_set_pad_release_guard_hook(void (*cb)())
{
    g_pad_release_guard_hook.store(cb, std::memory_order_release);
}

void input_post_overlay_toggle(void* hwnd)
{
    if (host_no_user_input()) return;
#ifndef _WIN32
    SDL_Event ev{};
    ev.type = SDL_KEYDOWN;
    ev.key.windowID = hwnd ? SDL_GetWindowID(static_cast<SDL_Window*>(hwnd)) : 0u;
    ev.key.state = SDL_PRESSED;
    ev.key.repeat = 0;
    ev.key.keysym.scancode = SDL_SCANCODE_F1;
    ev.key.keysym.sym = SDLK_F1;
    ev.key.keysym.mod = KMOD_NONE;
    SDL_PushEvent(&ev);
#else
    if (hwnd) {
        PostMessageW(static_cast<HWND>(hwnd), WM_KEYDOWN, 0x70u /* VK_F1 */, 1);
    }
#endif
}

int input_apply_custom_cursor(void* hwnd, unsigned msg, long long lp, long long* result)
{
    g_win_thread_id.store(current_thread_tag(), std::memory_order_release);
    if (msg == kMsgAcvSyncRelativeMouse) {
        host_set_relative_mouse_impl(hwnd, lp != 0 ? 1 : 0);
        return 1;
    }
    if (msg == kMsgAcvSyncDragCapture) {
        host_set_drag_capture_impl(hwnd, lp != 0 ? 1 : 0);
        return 1;
    }
    if (msg == kMsgAcvSyncCursorVisible) {
        (void)lp;
        host_set_cursor_hidden_impl(hwnd, g_cursor_hidden_fast.load(std::memory_order_acquire) ? 1 : 0);
        return 1;
    }
    if (host_no_user_input()) return 0;
#ifndef _WIN32
    (void)lp;
    (void)result;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        uint8_t rgba[32 * 32 * 4];
        generate_chevron_cursor_rgba(rgba, 32);
        SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormatFrom(
            rgba, 32, 32, 32, 32 * 4, SDL_PIXELFORMAT_ABGR8888);
        if (surf) {
            g_sdl_custom_cursor = SDL_CreateColorCursor(surf, 2, 2);
            SDL_FreeSurface(surf);
            if (g_sdl_custom_cursor) {
                SDL_SetCursor(g_sdl_custom_cursor);
            }
        }
        if (g_cursor_hidden_fast.load(std::memory_order_acquire) && !SDL_GetRelativeMouseMode()) {
            SDL_ShowCursor(SDL_DISABLE);
        }
    } else if ((msg == kMsgSetFocus || msg == kMsgMouseMove) && !SDL_GetRelativeMouseMode()) {
        const bool want_hide = g_cursor_hidden_fast.load(std::memory_order_acquire);
        const int want_vis = want_hide ? SDL_DISABLE : SDL_ENABLE;
        if (SDL_ShowCursor(SDL_QUERY) != want_vis) {
            SDL_ShowCursor(want_vis);
        }
        if (!want_hide && g_sdl_custom_cursor && SDL_GetCursor() != g_sdl_custom_cursor) {
            SDL_SetCursor(g_sdl_custom_cursor);
        }
    }
    return 0;
#else
    (void)hwnd;
    static bool s_tried = false;
    if (!s_tried) {
        s_tried = true;
        uint8_t rgba[32 * 32 * 4];
        generate_chevron_cursor_rgba(rgba, 32);
        BITMAPV5HEADER bi{};
        bi.bV5Size        = sizeof(bi);
        bi.bV5Width       = 32;
        bi.bV5Height      = -32; /* top-down DIB */
        bi.bV5Planes      = 1;
        bi.bV5BitCount    = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask     = 0x00FF0000u;
        bi.bV5GreenMask   = 0x0000FF00u;
        bi.bV5BlueMask    = 0x000000FFu;
        bi.bV5AlphaMask   = 0xFF000000u;
        void* bits = nullptr;
        HDC hdc = GetDC(NULL);
        HBITMAP hcolor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi),
                                          DIB_RGB_COLORS, &bits, NULL, 0);
        if (hdc) ReleaseDC(NULL, hdc);
        if (hcolor && bits) {
            uint8_t* dst = static_cast<uint8_t*>(bits);
            for (int i = 0; i < 32 * 32; i++) {
                dst[i * 4 + 0] = rgba[i * 4 + 2]; /* B */
                dst[i * 4 + 1] = rgba[i * 4 + 1]; /* G */
                dst[i * 4 + 2] = rgba[i * 4 + 0]; /* R */
                dst[i * 4 + 3] = rgba[i * 4 + 3]; /* A */
            }
            uint8_t mask_bits[32 * 4]{};
            HBITMAP hmask = CreateBitmap(32, 32, 1, 1, mask_bits);
            if (hmask) {
                ICONINFO ii{};
                ii.fIcon    = FALSE;
                ii.xHotspot = 2;
                ii.yHotspot = 2;
                ii.hbmMask  = hmask;
                ii.hbmColor = hcolor;
                g_win32_custom_cursor = reinterpret_cast<HCURSOR>(CreateIconIndirect(&ii));
                DeleteObject(hmask);
            }
        }
        if (hcolor) DeleteObject(hcolor);
        if (g_win32_custom_cursor && !g_cursor_hidden_fast.load(std::memory_order_acquire)) {
            SetCursor(g_win32_custom_cursor);
        }
    }
    if (msg == 0x0020u /* WM_SETCURSOR */ && (lp & 0xFFFFLL) == 1 /* HTCLIENT */) {
        if (input_is_mouse_captured() || g_cursor_hidden_fast.load(std::memory_order_acquire)) {
            SetCursor(NULL);
            if (result) *result = 1;
            return 1;
        }
        if (g_win32_custom_cursor) {
            SetCursor(g_win32_custom_cursor);
            if (result) *result = 1;
            return 1;
        }
    }
    return 0;
#endif
}

#ifndef _WIN32
namespace {

std::atomic<bool> g_window_thread_known{false};
std::thread::id   g_window_thread_id{};

bool on_sdl_window_thread()
{
    if (!g_window_thread_known.load(std::memory_order_acquire)) return false;
    return std::this_thread::get_id() == g_window_thread_id;
}

std::string resolve_safe_tool(const char* name)
{
    static const char* const kDirs[] = {"/usr/bin/", "/usr/local/bin/", "/bin/"};
    for (const char* d : kDirs) {
        std::string full = std::string(d) + name;
        if (access(full.c_str(), X_OK) == 0) return full;
    }
    return {};
}

struct CleanChildEnv {
    std::vector<std::string> entries;
    std::vector<char*> ptrs;
    CleanChildEnv() {
        const char* marker = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
        const char* orig_ld = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
        if (environ) {
            for (char** e = environ; *e; ++e) {
                std::string_view sv(*e);
                if (marker && sv.starts_with("LD_LIBRARY_PATH=")) continue;
                if (sv.starts_with("RPCN_PASSWORD=") || sv.starts_with("RPCN_TOKEN=")) continue;
                entries.emplace_back(*e);
            }
        }
        if (marker && std::strcmp(marker, "1") == 0 && orig_ld && *orig_ld) {
            entries.emplace_back(std::string("LD_LIBRARY_PATH=") + orig_ld);
        }
        for (auto& s : entries) ptrs.push_back(s.data());
        ptrs.push_back(nullptr);
    }
};

bool make_private_pipe(int (&fds)[2])
{
#ifdef __linux__
    if (pipe2(fds, O_CLOEXEC) != 0) return false;
#else
    if (pipe(fds) != 0) return false;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#endif
    for (int i = 0; i < 2; ++i) {
        if (fds[i] <= STDERR_FILENO) {
            int moved = fcntl(fds[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            close(fds[i]);
            fds[i] = moved;
        }
    }
    if (fds[0] < 0 || fds[1] < 0) {
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        return false;
    }
    return true;
}

void close_fds_above_stderr()
{
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, 3u, ~0u, 0u) == 0) return;
#endif
    int max_fd = 1024;
    long sc = sysconf(_SC_OPEN_MAX);
    if (sc > 3 && sc < 4096) max_fd = static_cast<int>(sc);
    for (int fd = 3; fd < max_fd; ++fd) close(fd);
}

bool reap_bounded(pid_t pid, int max_wait_ms, int& out_st)
{
    out_st = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_wait_ms);
    for (;;) {
        pid_t r = waitpid(pid, &out_st, WNOHANG);
        if (r == pid) return true;
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) break;
        usleep(5000);
    }
    kill(pid, SIGTERM);
    auto kill_dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
    for (;;) {
        pid_t r = waitpid(pid, &out_st, WNOHANG);
        if (r == pid) return false;
        if (r < 0 && errno != EINTR) return false;
        if (std::chrono::steady_clock::now() >= kill_dl) break;
        usleep(5000);
    }
    kill(pid, SIGKILL);
    for (;;) {
        pid_t r = waitpid(pid, &out_st, 0);
        if (r == pid || (r < 0 && errno != EINTR)) break;
    }
    return false;
}

bool linux_exec_clipboard_write(const char* const argv[], const char* text, size_t len)
{
    std::string tool = resolve_safe_tool(argv[0]);
    if (tool.empty()) return false;
    CleanChildEnv env;

    if (len > 4096) len = 4096;
    int pfd[2] = {-1, -1};
    if (!make_private_pipe(pfd)) return false;
    /* Write into kernel pipe buffer while both ends are open: never blocks (<=4KB < 64KB) and never SIGPIPEs. */
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(pfd[1], text + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(pfd[0]);
            close(pfd[1]);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    close(pfd[1]);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        return false;
    }
    if (pid == 0) {
        dup2(pfd[0], STDIN_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        close_fds_above_stderr();
        execve(tool.c_str(), const_cast<char* const*>(argv), env.ptrs.data());
        _exit(127);
    }
    close(pfd[0]);
    int st = 0;
    return reap_bounded(pid, 300, st) && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool linux_exec_clipboard_read(const char* const argv[], std::string& out)
{
    out.clear();
    std::string tool = resolve_safe_tool(argv[0]);
    if (tool.empty()) return false;
    CleanChildEnv env;

    int pfd[2] = {-1, -1};
    if (!make_private_pipe(pfd)) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        close_fds_above_stderr();
        execve(tool.c_str(), const_cast<char* const*>(argv), env.ptrs.data());
        _exit(127);
    }
    close(pfd[1]);

    constexpr size_t kMaxClipboardRead = 65536;
    char buf[1024];
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (out.size() < kMaxClipboardRead) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd fds{pfd[0], POLLIN, 0};
        int pr = poll(&fds, 1, ms > 0 ? ms : 1);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) break;
        ssize_t n = read(pfd[0], buf, std::min(sizeof(buf), kMaxClipboardRead - out.size()));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    close(pfd[0]);

    int st = 0;
    return reap_bounded(pid, 100, st) && WIFEXITED(st) && WEXITSTATUS(st) == 0 && !out.empty();
}

} // namespace
#endif

void input_note_window_thread()
{
#ifndef _WIN32
    if (!g_window_thread_known.load(std::memory_order_relaxed)) {
        g_window_thread_id = std::this_thread::get_id();
        g_window_thread_known.store(true, std::memory_order_release);
    }
#endif
}

bool input_set_clipboard_text(const char* text)
{
    if (!text) return false;
#if !defined(_WIN32)
    bool ok = false;
    if (on_sdl_window_thread()) {
        ok = (SDL_SetClipboardText(text) == 0);
    }
    const size_t len = std::strlen(text);
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    if (wayland && wayland[0]) {
        static const char* const kWlCopy[] = {"wl-copy", "--type", "text/plain;charset=utf-8", nullptr};
        if (linux_exec_clipboard_write(kWlCopy, text, len)) ok = true;
    }
    if (!ok) {
        static const char* const kXclip[] = {"xclip", "-i", "-selection", "clipboard", nullptr};
        static const char* const kXsel[]  = {"xsel", "-i", "-b", nullptr};
        if (linux_exec_clipboard_write(kXclip, text, len) ||
            linux_exec_clipboard_write(kXsel, text, len)) {
            ok = true;
        }
    }
    return ok;
#else
    int wlen = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (wlen <= 0) return false;
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wlen) * sizeof(wchar_t));
    if (!hmem) { CloseClipboard(); return false; }
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hmem));
    if (!dst) { GlobalFree(hmem); CloseClipboard(); return false; }
    MultiByteToWideChar(CP_UTF8, 0, text, -1, dst, wlen);
    GlobalUnlock(hmem);
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        GlobalFree(hmem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
#endif
}

std::string input_get_clipboard_text()
{
#if !defined(_WIN32)
    if (on_sdl_window_thread()) {
        char* raw = SDL_GetClipboardText();
        if (raw) {
            size_t n = strnlen(raw, 65536);
            std::string out(raw, n);
            SDL_free(raw);
            if (!out.empty()) return out;
        }
    }
    std::string out;
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    if (wayland && wayland[0]) {
        static const char* const kWlPaste[] = {"wl-paste", "--no-newline", "--type", "text/plain;charset=utf-8", nullptr};
        static const char* const kWlPastePlain[] = {"wl-paste", "--no-newline", nullptr};
        if (linux_exec_clipboard_read(kWlPaste, out) ||
            linux_exec_clipboard_read(kWlPastePlain, out)) {
            return out;
        }
    }
    static const char* const kXclipOut[] = {"xclip", "-o", "-selection", "clipboard", nullptr};
    static const char* const kXselOut[]  = {"xsel", "-o", "-b", nullptr};
    if (linux_exec_clipboard_read(kXclipOut, out) ||
        linux_exec_clipboard_read(kXselOut, out)) {
        return out;
    }
    return {};
#else
    if (!OpenClipboard(nullptr)) return {};
    std::string out;
    HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
    if (hdata) {
        const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(hdata));
        if (wstr) {
            size_t wlen = wcsnlen(wstr, 65536);
            if (wlen > 0) {
                int n = WideCharToMultiByte(CP_UTF8, 0, wstr, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
                if (n > 0) {
                    out.resize(static_cast<size_t>(n));
                    WideCharToMultiByte(CP_UTF8, 0, wstr, static_cast<int>(wlen), out.data(), n, nullptr, nullptr);
                    if (out.size() > 65536) out.resize(65536);
                }
            }
            GlobalUnlock(hdata);
        }
    }
    CloseClipboard();
    return out;
#endif
}

bool input_ctrl_held()
{
#if !defined(_WIN32)
    if ((SDL_GetModState() & KMOD_CTRL) != 0) return true;
    int num = 0;
    const Uint8* ks = SDL_GetKeyboardState(&num);
    return ks && num > SDL_SCANCODE_RCTRL &&
           (ks[SDL_SCANCODE_LCTRL] != 0 || ks[SDL_SCANCODE_RCTRL] != 0);
#else
    return (GetKeyState(VK_CONTROL) & 0x8000) != 0;
#endif
}

bool input_shift_held()
{
#if !defined(_WIN32)
    if ((SDL_GetModState() & KMOD_SHIFT) != 0) return true;
    int num = 0;
    const Uint8* ks = SDL_GetKeyboardState(&num);
    return ks && num > SDL_SCANCODE_RSHIFT &&
           (ks[SDL_SCANCODE_LSHIFT] != 0 || ks[SDL_SCANCODE_RSHIFT] != 0);
#else
    return (GetKeyState(VK_SHIFT) & 0x8000) != 0;
#endif
}

bool input_alt_held()
{
#if !defined(_WIN32)
    if ((SDL_GetModState() & KMOD_ALT) != 0) return true;
    int num = 0;
    const Uint8* ks = SDL_GetKeyboardState(&num);
    return ks && num > SDL_SCANCODE_RALT &&
           (ks[SDL_SCANCODE_LALT] != 0 || ks[SDL_SCANCODE_RALT] != 0);
#else
    return (GetKeyState(VK_MENU) & 0x8000) != 0;
#endif
}

#endif /* ACV_INPUT_UNIT_TEST */

} // namespace acv
