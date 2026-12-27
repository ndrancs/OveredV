/*
 * Standalone unit tests for port/acv_input.cpp (Chase Reticle + fixed Direct Stick curves,
 * deadzone compensation, capture/release state machine, Tier-1 menu handoff, overlay hold,
 * focus loss, and PAD_KEYS sanity).
 */
#include "acv_input.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {

struct MockHost {
    int      host_hold = 0;
    unsigned mouse_mask = 0;
    int      wheel_total = 0;
    int      stick_calls = 0;
    int      last_stick = -1;
    uint8_t  last_sx = 128;
    uint8_t  last_sy = 128;
    unsigned last_reads = 0;
    int      keys_out = 0;
    int      no_user_input = 0;
    unsigned pad_triggers_held = 0;
    const char* pad_keys = acv::kDefaultPadKeys;
    int      rel_mouse = 0;
    int      rel_mouse_fail = 0;
    int      drag_capture = 0;
    int      drag_capture_calls = 0;
    int      drag_capture_fail = 0;
    uint64_t clock_us = 1000000;

    /* Tier-1 UI menu mock */
    bool     ui_active = false;
    unsigned logical_w = 1280;
    unsigned logical_h = 720;
    unsigned ui_vp_w = 0;
    unsigned ui_vp_h = 0;
    int      ui_moves = 0;
    float    ui_last_x = 0.0f;
    float    ui_last_y = 0.0f;
    int      ui_lclicks = 0;
    int      ui_lbutton_ups = 0;
    int      ui_rclicks = 0;
    int      ui_wheel = 0;
    int      ui_resets = 0;
    unsigned ui_pad_bits = 0;

    /* Live CLockSightManager telemetry mock */
    bool                   wire_lock_sight = false;
    bool                   ui_lclick_hits  = true;
    acv::CameraSightSample cam{};
};

MockHost g_mock;

void mock_set_host_hold(int h) { g_mock.host_hold = h; }
void mock_set_mouse_buttons(unsigned m) { g_mock.mouse_mask = m; }
void mock_send_mouse_wheel(int n) { g_mock.wheel_total += n; }
void mock_set_stick(int stick, uint8_t x, uint8_t y, unsigned reads)
{
    g_mock.stick_calls++;
    g_mock.last_stick = stick;
    g_mock.last_sx = x;
    g_mock.last_sy = y;
    g_mock.last_reads = reads;
}
int mock_keys_out() { return g_mock.keys_out; }
int mock_no_user_input() { return g_mock.no_user_input; }
unsigned mock_pad_triggers_held() { return g_mock.pad_triggers_held; }
const char* mock_get_pad_keys() { return g_mock.pad_keys; }
int mock_set_relative_mouse(void*, int on)
{
    if (on && g_mock.rel_mouse_fail) return -1;
    g_mock.rel_mouse = on;
    return 0;
}
int mock_set_drag_capture(void*, int on)
{
    g_mock.drag_capture_calls++;
    if (on && g_mock.drag_capture_fail) return -1;
    g_mock.drag_capture = on;
    return 0;
}
uint64_t mock_now_us() { return g_mock.clock_us; }

bool mock_ui_active() { return g_mock.ui_active; }
void mock_ui_viewport(unsigned w, unsigned h) { g_mock.ui_vp_w = w; g_mock.ui_vp_h = h; }
bool mock_query_win_size(void*, unsigned* w, unsigned* h)
{
    *w = g_mock.logical_w;
    *h = g_mock.logical_h;
    return true;
}
void mock_ui_move(float x, float y) { g_mock.ui_moves++; g_mock.ui_last_x = x; g_mock.ui_last_y = y; }
bool mock_ui_lclick(float x, float y)
{
    if (!g_mock.ui_active || !g_mock.ui_lclick_hits) return false;
    g_mock.ui_lclicks++;
    g_mock.ui_last_x = x;
    g_mock.ui_last_y = y;
    return true;
}
void mock_ui_lbutton_up() { g_mock.ui_lbutton_ups++; }
bool mock_ui_rclick()
{
    if (!g_mock.ui_active) return false;
    g_mock.ui_rclicks++;
    return true;
}
bool mock_ui_wheel(int n)
{
    if (!g_mock.ui_active) return false;
    g_mock.ui_wheel += n;
    return true;
}
unsigned mock_ui_poll_pad() { return g_mock.ui_pad_bits; }
void mock_ui_reset_pulses() { g_mock.ui_resets++; g_mock.ui_pad_bits = 0; }
bool mock_query_lock_sight(acv::CameraSightSample* out)
{
    if (!out || !g_mock.cam.active) return false;
    *out = g_mock.cam;
    return true;
}

acv::InputHostOps make_ops()
{
    acv::InputHostOps ops{};
    ops.set_host_hold       = mock_set_host_hold;
    ops.set_mouse_buttons   = mock_set_mouse_buttons;
    ops.send_mouse_wheel    = mock_send_mouse_wheel;
    ops.set_stick           = mock_set_stick;
    ops.keys_out            = mock_keys_out;
    ops.no_user_input       = mock_no_user_input;
    ops.pad_triggers_held   = mock_pad_triggers_held;
    ops.get_pad_keys        = mock_get_pad_keys;
    ops.set_relative_mouse  = mock_set_relative_mouse;
    ops.set_drag_capture    = mock_set_drag_capture;
    ops.now_us              = mock_now_us;
    ops.ui_menu_active       = mock_ui_active;
    ops.ui_menu_viewport     = mock_ui_viewport;
    ops.ui_menu_move         = mock_ui_move;
    ops.ui_menu_lclick       = mock_ui_lclick;
    ops.ui_menu_lbutton_up   = mock_ui_lbutton_up;
    ops.ui_menu_rclick       = mock_ui_rclick;
    ops.ui_menu_wheel        = mock_ui_wheel;
    ops.ui_menu_poll_pad     = mock_ui_poll_pad;
    ops.ui_menu_reset_pulses = mock_ui_reset_pulses;
    ops.query_window_size    = mock_query_win_size;
    ops.query_lock_sight     = g_mock.wire_lock_sight ? mock_query_lock_sight : nullptr;
    return ops;
}

void test_mouse_stick_math()
{
    acv::MouseLookConfig cfg{};
    /* Zero motion -> inactive center */
    auto s0 = acv::compute_mouse_stick(0, 0, 1.0f / 60.0f, cfg);
    assert(!s0.active && s0.x == 128 && s0.y == 128);

    /* Disabled -> inactive center */
    acv::MouseLookConfig off = cfg;
    off.mouse_look = false;
    auto s_off = acv::compute_mouse_stick(50, 0, 1.0f / 60.0f, off);
    assert(!s_off.active && s_off.x == 128 && s_off.y == 128);

    /* Small rightward motion lifts immediately past ACV ~27% deadzone (~163+) */
    auto s_tiny = acv::compute_mouse_stick(1, 0, 0.016f, cfg);
    assert(s_tiny.active && s_tiny.x >= 165 && s_tiny.y == 128);

    /* Leftward motion is symmetric */
    auto s_slow = acv::compute_mouse_stick(4, 0, 0.016f, cfg);
    auto s_left = acv::compute_mouse_stick(-4, 0, 0.016f, cfg);
    assert(s_left.active && std::abs((int)(s_slow.x - 128) + (int)(s_left.x - 128)) <= 1 && s_left.y == 128);

    /* Fast flick saturates cleanly to 255 / 0 */
    auto s_fast = acv::compute_mouse_stick(120, 0, 0.016f, cfg);
    assert(s_fast.active && s_fast.x == 255 && s_fast.y == 128);
    auto s_fast_l = acv::compute_mouse_stick(-120, 0, 0.016f, cfg);
    assert(s_fast_l.active && s_fast_l.x == 0 && s_fast_l.y == 128);

    /* Sensitivity scales monotonically */
    acv::MouseLookConfig low = cfg; low.sensitivity = 50;
    acv::MouseLookConfig hi  = cfg; hi.sensitivity  = 200;
    auto sl = acv::compute_mouse_stick(5, 0, 0.016f, low);
    auto sm = acv::compute_mouse_stick(5, 0, 0.016f, cfg);
    auto sh = acv::compute_mouse_stick(5, 0, 0.016f, hi);
    assert(sl.x < sm.x && sm.x < sh.x);

    /* Invert Y flips vertical sign symmetrically */
    auto s_down = acv::compute_mouse_stick(0, 6, 0.016f, cfg);
    acv::MouseLookConfig inv = cfg; inv.invert_y = true;
    auto s_inv  = acv::compute_mouse_stick(0, 6, 0.016f, inv);
    assert(s_down.y > 128 && s_inv.y < 128);
    assert(std::abs((int)(s_down.y - 128) + (int)(s_inv.y - 128)) <= 1);

    /* Diagonal stays circular (not square-clipped) */
    auto s_diag = acv::compute_mouse_stick(100, 100, 0.016f, cfg);
    double r = std::hypot((double)s_diag.x - 128.0, (double)s_diag.y - 128.0);
    assert(r >= 124.0 && r <= 129.0);
    assert(std::abs((int)s_diag.x - (int)s_diag.y) <= 1);

    std::printf("  [PASS] test_mouse_stick_math\n");
}

void test_chase_stick_math()
{
    acv::MouseLookConfig cfg{};

    /* Inside stop deadband (< 2 vpx) -> neutral */
    auto c0 = acv::compute_chase_stick(1.0f, -0.5f, cfg);
    assert(!c0.active && c0.x == 128 && c0.y == 128);

    /* Just outside deadband -> lifts cleanly past ACV deadzone */
    auto c_small = acv::compute_chase_stick(6.0f, 0.0f, cfg);
    assert(c_small.active && c_small.x >= 168 && c_small.x < 220 && c_small.y == 128);

    /* Full turn offset (>= chase_full_px) saturates to 255 / 0 */
    auto c_full = acv::compute_chase_stick(60.0f, 0.0f, cfg);
    assert(c_full.active && c_full.x == 255 && c_full.y == 128);
    auto c_full_l = acv::compute_chase_stick(-60.0f, 0.0f, cfg);
    assert(c_full_l.active && c_full_l.x == 0 && c_full_l.y == 128);

    /* Vertical deflection is symmetric */
    auto c_dn = acv::compute_chase_stick(0.0f, 20.0f, cfg);
    auto c_up = acv::compute_chase_stick(0.0f, -20.0f, cfg);
    assert(c_dn.y > 128 && c_up.y < 128);
    assert(std::abs((int)(c_dn.y - 128) + (int)(c_up.y - 128)) <= 1);

    /* Circular diagonal clamp */
    auto c_diag = acv::compute_chase_stick(100.0f, 100.0f, cfg);
    double r = std::hypot((double)c_diag.x - 128.0, (double)c_diag.y - 128.0);
    assert(r >= 124.0 && r <= 129.0);

    std::printf("  [PASS] test_chase_stick_math\n");
}

void test_chase_reticle_lifecycle()
{
    g_mock = MockHost{};
    acv::InputController ic(make_ops());
    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* Capture via F2 */
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1);
    assert(ic.mouse_captured() && ic.config().chase_reticle);
    assert(!ic.aim_reticle().visible);

    /* Big rightward flick (~150 counts -> 90 vpx) moves reticle immediately */
    ic.handle_window_msg(fake_hwnd, 0x8053, 150, 0);
    auto r1 = ic.aim_reticle();
    assert(r1.visible && r1.x > 80.0f && std::fabs(r1.y) < 0.01f);

    /* Poll 1 drives full right turn with reads=4 */
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 1 && g_mock.last_stick == 1);
    assert(g_mock.last_sx == 255 && g_mock.last_sy == 128 && g_mock.last_reads == 4);

    /* Subsequent 33ms frames keep turning smoothly while auto-centering drains aim_x_ */
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    auto r2 = ic.aim_reticle();
    assert(r2.visible && r2.x < r1.x && r2.x > 50.0f);
    assert(g_mock.last_sx == 255 && g_mock.last_reads == 4);

    /* Reversing direction applies braking and immediately shifts target left */
    ic.handle_window_msg(fake_hwnd, 0x8053, -150, 0);
    auto r3 = ic.aim_reticle();
    assert(r3.x < 0.0f);
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(g_mock.last_sx < 128);

    /* Letting catch-up finish drains back to neutral (128,128) and stops spamming writes */
    for (int i = 0; i < 30; i++) {
        g_mock.clock_us += 33333;
        ic.poll_pad_hook();
    }
    assert(!ic.aim_reticle().visible);
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128 && g_mock.last_reads == 1);
    const int calls_settled = g_mock.stick_calls;
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == calls_settled);

    /* Invert Y in Chase Reticle mode flips both visual aim_reticle().y and stick Y */
    acv::MouseLookConfig inv_cfg = ic.config();
    inv_cfg.invert_y = true;
    ic.set_config(inv_cfg);
    ic.handle_window_msg(fake_hwnd, 0x8053, 0, 40);
    auto r_inv = ic.aim_reticle();
    assert(r_inv.visible && r_inv.y < -15.0f);
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(g_mock.last_sy < 128);

    std::printf("  [PASS] test_chase_reticle_lifecycle\n");
}

void test_direct_stick_and_capture_buttons()
{
    g_mock = MockHost{};
    acv::InputController ic(make_ops());
    acv::MouseLookConfig direct_cfg = ic.config();
    direct_cfg.chase_reticle = false;
    ic.set_config(direct_cfg);

    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* Uncaptured mouse motion does nothing */
    assert(ic.handle_window_msg(fake_hwnd, 0x8053, 50, 0) == 0);
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 0);

    /* Uncaptured Escape passes through (not consumed) */
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x1B, 0) == 0);

    /* First LMB click captures mouse and swallows click (does NOT fire weapon) */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, 0) == 1);
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);
    assert(g_mock.mouse_mask == 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, 0) == 1);
    assert(g_mock.mouse_mask == 0);

    /* Captured clicks map to mouse1..mouse5 bits */
    ic.handle_window_msg(fake_hwnd, 0x0201, 0, 0); /* LMB */
    assert(g_mock.mouse_mask == 0x01u);
    ic.handle_window_msg(fake_hwnd, 0x0204, 0, 0); /* RMB */
    assert(g_mock.mouse_mask == 0x03u);
    ic.handle_window_msg(fake_hwnd, 0x0207, 0, 0); /* MMB */
    assert(g_mock.mouse_mask == 0x07u);
    ic.handle_window_msg(fake_hwnd, 0x020B, 1ull << 16, 0); /* X1 */
    assert(g_mock.mouse_mask == 0x0Fu);
    ic.handle_window_msg(fake_hwnd, 0x020B, 2ull << 16, 0); /* X2 */
    assert(g_mock.mouse_mask == 0x1Fu);

    /* Wheel accumulation */
    ic.handle_window_msg(fake_hwnd, 0x020A, static_cast<unsigned long long>(static_cast<uint16_t>(60)) << 16, 0);
    assert(g_mock.wheel_total == 0);
    ic.handle_window_msg(fake_hwnd, 0x020A, static_cast<unsigned long long>(static_cast<uint16_t>(60)) << 16, 0);
    assert(g_mock.wheel_total == 1);

    /* Direct stick motion accumulates and outputs with reads=4 */
    ic.handle_window_msg(fake_hwnd, 0x8053, 8, -4);
    ic.handle_window_msg(fake_hwnd, 0x8053, 8, -4);
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 1 && g_mock.last_stick == 1);
    assert(g_mock.last_sx > 165 && g_mock.last_sy < 128 && g_mock.last_reads == 4);
    assert(!ic.aim_reticle().visible); /* never shows reticle in direct mode */

    /* Sub-5ms duplicate drain does not drop stick mid-motion */
    g_mock.clock_us += 4000;
    ic.handle_window_msg(fake_hwnd, 0x8053, 10, 0);
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 1);

    /* Slightly jittered 120 FPS frame (+3.5ms -> 7.5ms total < 8.33ms) flushes cleanly without beat aliasing */
    g_mock.clock_us += 3500;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 2 && g_mock.last_sx > 165 && g_mock.last_reads == 4);

    /* Leaky velocity tail decays cleanly back to neutral (128,128) after idle interval */
    for (int i = 0; i < 15; i++) {
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
    }
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128 && g_mock.last_reads == 1);
    const int settled = g_mock.stick_calls;
    g_mock.clock_us += 20000;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == settled);

    /* Focus loss releases capture, zeroes buttons, and re-centers stick */
    ic.handle_window_msg(fake_hwnd, 0x0008, 0, 0); /* WM_KILLFOCUS */
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);
    assert(g_mock.mouse_mask == 0);
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* F2 toggles capture on and Esc releases it */
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1); /* VK_F2 */
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x1B, 0) == 1); /* VK_ESCAPE */
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);

    /* Disabling mouse-look while keeping KB+M enabled MUST still forward mouse buttons */
    const acv::MouseLookConfig base_cfg = ic.config();
    acv::MouseLookConfig no_ml = base_cfg;
    no_ml.enabled = true;
    no_ml.mouse_look = false;
    ic.set_config(no_ml);
    assert(!ic.mouse_captured());
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, 0) == 1);
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0 && g_mock.mouse_mask == 0x01u);
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, 0) == 1);
    assert(g_mock.mouse_mask == 0x03u);
    int wheel_before = g_mock.wheel_total;
    assert(ic.handle_window_msg(fake_hwnd, 0x020A, static_cast<unsigned long long>(static_cast<uint16_t>(120)) << 16, 0) == 1);
    assert(g_mock.wheel_total == wheel_before + 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x8053, 50, 50) == 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, 0) == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0205, 0, 0) == 1);
    assert(g_mock.mouse_mask == 0x00u);

    /* Disabling KB+M completely ignores mouse buttons */
    acv::MouseLookConfig off_cfg = base_cfg;
    off_cfg.enabled = false;
    ic.set_config(off_cfg);
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, 0) == 0);
    assert(g_mock.mouse_mask == 0x00u);
    ic.set_config(base_cfg);

    /* Overlay open forces host_hold=1 and releases capture; close restores host_hold=0 */
    ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0);
    assert(ic.mouse_captured());
    ic.set_overlay_visible(true, fake_hwnd);
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0 && g_mock.host_hold == 1);
    ic.set_overlay_visible(false, fake_hwnd);
    assert(!ic.mouse_captured() && g_mock.host_hold == 0);

    /* PS3_NO_USER_INPUT / keys_out prevent capture */
    g_mock.no_user_input = 1;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, 0) == 0);
    assert(!ic.mouse_captured());
    g_mock.no_user_input = 0;
    g_mock.keys_out = 1;
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 0);
    assert(!ic.mouse_captured());

    std::printf("  [PASS] test_direct_stick_and_capture_buttons\n");
}

void test_tier1_menu_handoff()
{
    g_mock = MockHost{};
    acv::InputController ic(make_ops());
    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* Capture mouse in 3D combat */
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1);
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);

    /* Pause / DRB menu opens -> window event auto-releases OS capture & syncs logical viewport */
    g_mock.ui_active = true;
    g_mock.logical_w = 1280;
    g_mock.logical_h = 720;
    const long long pos_lp = (static_cast<long long>(300) << 16) | 450;
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, pos_lp); /* WM_MOUSEMOVE */
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);
    assert(g_mock.ui_vp_w == 1280 && g_mock.ui_vp_h == 720);
    assert(g_mock.ui_moves == 1 && g_mock.ui_last_x == 450.0f && g_mock.ui_last_y == 300.0f);

    /* WM_SIZE updates logical viewport while menu is open */
    g_mock.logical_w = 1600;
    g_mock.logical_h = 900;
    ic.handle_window_msg(fake_hwnd, 0x0005, 0, (static_cast<long long>(900) << 16) | 1600);
    assert(g_mock.ui_vp_w == 1600 && g_mock.ui_vp_h == 900);

    /* LMB, RMB, and wheel route to UI menu (NOT weapon buttons); LMB up releases slider drag */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, pos_lp) == 1);
    assert(g_mock.ui_lclicks == 1 && g_mock.mouse_mask == 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, pos_lp) == 1);
    assert(g_mock.ui_lbutton_ups == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, pos_lp) == 1);
    assert(g_mock.ui_rclicks == 1 && g_mock.ui_lbutton_ups == 2 && g_mock.mouse_mask == 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x020A, static_cast<unsigned long long>(static_cast<uint16_t>(120)) << 16, 0) == 1);
    assert(g_mock.ui_wheel == 1 && g_mock.wheel_total == 0);

    /* poll_pad_hook returns pending UI menu pulse bits ONLY while menu is active */
    g_mock.ui_pad_bits = 0x4000u;
    assert(ic.poll_pad_hook() == 0x4000u);

    /* Menu closes while a stale pulse is still queued -> poll_pad_hook returns 0 and resets pulses */
    const int resets_before = g_mock.ui_resets;
    g_mock.ui_active = false;
    assert(ic.poll_pad_hook() == 0u);
    assert(g_mock.ui_resets == resets_before + 1 && g_mock.ui_pad_bits == 0u);

    /* Returning to 3D combat automatically restores mouse capture */
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, pos_lp);
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);

    std::printf("  [PASS] test_tier1_menu_handoff\n");
}

void test_camera_coupled_chase_reticle()
{
    g_mock = MockHost{};
    g_mock.wire_lock_sight = true;
    g_mock.cam.active     = true;
    g_mock.cam.screen_x   = 618.0f;
    g_mock.cam.screen_y   = 418.0f;
    g_mock.cam.px_per_deg = 12.62f;
    g_mock.cam.pitch_deg  = -50.0f;
    g_mock.cam.yaw_deg    = 2.0f;
    g_mock.cam.seq        = 1;

    acv::InputController ic(make_ops());
    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* Capture via F2 and poll at rest: anchor snaps directly to ACV targeting reticle with zero spin. */
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1);
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 0);
    auto r0 = ic.aim_reticle();
    assert(!r0.visible && r0.coupled);
    assert(std::fabs(r0.anchor_x - 618.0f) < 0.01f && std::fabs(r0.anchor_y - 418.0f) < 0.01f);
    assert(std::fabs(r0.reticle_x - 618.0f) < 0.01f && std::fabs(r0.reticle_y - 418.0f) < 0.01f);

    /* Shoulder switch at rest shifts live reticle -> anchor follows with zero spurious stick output. */
    g_mock.cam.screen_x = 664.0f;
    g_mock.cam.screen_y = 362.0f;
    g_mock.cam.seq++;
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 0);
    r0 = ic.aim_reticle();
    assert(std::fabs(r0.anchor_x - 664.0f) < 0.01f && std::fabs(r0.anchor_y - 362.0f) < 0.01f);

    /* Flick right by ~10 deg (~148 raw counts * 0.85 = 125.8 vpx) -> full right stick. */
    ic.handle_window_msg(fake_hwnd, 0x8053, 148, 0);
    const float start_x = ic.aim_reticle().x;
    assert(start_x > 120.0f && start_x < 130.0f);

    /* Same-frame inter-poll (seq unchanged) sends stick without prematurely draining. */
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(g_mock.last_sx == 255 && std::fabs(ic.aim_reticle().x - start_x) < 0.01f);

    /* Next 30 Hz game frame: AC yaws 5 deg RIGHT across the 0/360 wrap (2.0 -> 357.0) and
     * ACV's green reticle swings +100 px right in turn-lead (764). Aim drains 1:1 by 5*12.62 = 63.1 vpx,
     * while anchor_x resists jumping all the way to 764. */
    g_mock.cam.yaw_deg  = 357.0f;
    g_mock.cam.screen_x = 764.0f;
    g_mock.cam.seq++;
    g_mock.clock_us += 17333;
    ic.poll_pad_hook();
    auto r_mid = ic.aim_reticle();
    assert(r_mid.visible && std::fabs(r_mid.x - (start_x - 63.1f)) < 1.0f);
    assert(std::fabs(r_mid.reticle_x - 764.0f) < 0.01f);
    assert(r_mid.anchor_x < 680.0f); /* resisted full +100px turn-lead jump */

    /* Another 5.0 deg RIGHT (357.0 -> 352.0) finishes the exact 10 deg turn cleanly to zero. */
    g_mock.cam.yaw_deg  = 352.0f;
    g_mock.cam.screen_x = 664.0f;
    g_mock.cam.seq++;
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(!ic.aim_reticle().visible);
    g_mock.clock_us += 33333;
    ic.poll_pad_hook();
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* Pitch-clamp safety floor: if camera pitch is stuck at -70 deg, downward flick still drains cleanly. */
    g_mock.cam.pitch_deg = -70.0f;
    ic.handle_window_msg(fake_hwnd, 0x8053, 0, 50);
    assert(ic.aim_reticle().visible && ic.aim_reticle().y > 35.0f);
    for (int i = 0; i < 20; i++) {
        g_mock.cam.seq++;
        g_mock.clock_us += 33333;
        ic.poll_pad_hook();
    }
    assert(!ic.aim_reticle().visible);
    assert(g_mock.last_sy == 128);

    std::printf("  [PASS] test_camera_coupled_chase_reticle\n");
}

void test_non_3d_logo_loading_and_workshop_orbit()
{
    g_mock = MockHost{};
    g_mock.wire_lock_sight = true;
    g_mock.cam.active      = false; /* FromSoft logo / Welcome Tips / Loading / Garage */
    acv::InputController ic(make_ops());
    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* 1. Clicking LMB or pressing F2 on FromSoft logo / Loading screen MUST NOT capture or show Chase Reticle. */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (100LL << 16) | 200) == 1);
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0 && !ic.aim_reticle().visible);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, (100LL << 16) | 200) == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 0); /* F2 ignored on logo/loading */
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 0);

    /* 2. Workshop menu active: clicking empty space (3D AC preview) starts orbit drag; dragging rotates right stick! */
    g_mock.ui_active      = true;
    g_mock.ui_lclick_hits = false; /* clicked 3D AC area, not a button */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 800) == 1);
    assert(g_mock.ui_lclicks == 0 && !ic.mouse_captured());
    assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 840) == 1); /* drag +40px right */
    g_mock.clock_us += 20000;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls > 0 && g_mock.last_stick == 1 && g_mock.last_sx > 180 && g_mock.last_reads == 4);
    assert(!ic.aim_reticle().visible);
    /* Releasing LMB centers right stick cleanly */
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, (300LL << 16) | 840) == 1);
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* 3. Workshop View Mode (!ui_active, !cam.active): MMB drag also rotates 3D AC without capture */
    g_mock.ui_active = false;
    const int calls_before = g_mock.stick_calls;
    assert(ic.handle_window_msg(fake_hwnd, 0x0207, 0, (300LL << 16) | 600) == 1); /* MMB down */
    assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (260LL << 16) | 600) == 1); /* drag -40px up */
    g_mock.clock_us += 20000;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls > calls_before && g_mock.last_sy < 90 && !ic.mouse_captured());
    assert(ic.handle_window_msg(fake_hwnd, 0x0208, 0, (260LL << 16) | 600) == 1); /* MMB up */
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* 4. Entering 3D combat enables click-to-capture; Pause -> Quit into Loading screen does NOT re-capture! */
    g_mock.cam.active = true;
    g_mock.cam.seq    = 1;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 640) == 1);
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);
    /* Open Pause Menu (in_3d still true) */
    g_mock.ui_active      = true;
    g_mock.ui_lclick_hits = true;
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, (220LL << 16) | 150);
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);
    /* Quit mission -> Loading screen (ui_active=false, cam.active=false) -> MUST stay unlocked! */
    g_mock.ui_active  = false;
    g_mock.cam.active = false;
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, (220LL << 16) | 150);
    assert(!ic.mouse_captured() && g_mock.rel_mouse == 0);

    /* 5. Independent Mouse Y Scale scales vertical Chase Reticle and Direct Stick output cleanly */
    g_mock.cam.active = true;
    acv::MouseLookConfig ycfg = ic.config();
    ycfg.y_scale = 100;
    ic.set_config(ycfg);
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1); /* F2 capture in 3D */
    ic.handle_window_msg(fake_hwnd, 0x8053, 0, 20);
    const float y100 = ic.aim_reticle().y;
    ic.release_capture(fake_hwnd);

    ycfg.y_scale = 200;
    ic.set_config(ycfg);
    assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1);
    ic.handle_window_msg(fake_hwnd, 0x8053, 0, 20);
    const float y200 = ic.aim_reticle().y;
    assert(std::fabs(y200 - y100 * 2.0f) < 0.05f);

    auto sd100 = acv::compute_mouse_stick(0, 4, 0.016f, [&]() { auto c = ycfg; c.y_scale = 100; return c; }());
    auto sd200 = acv::compute_mouse_stick(0, 4, 0.016f, ycfg);
    assert(sd200.y > sd100.y);

    std::printf("  [PASS] test_non_3d_logo_loading_and_workshop_orbit\n");
}

void test_codex_p2_weapon_release_and_drag_capture()
{
    /* Codex P2 #1: With Mouse-Look OFF, held weapon buttons (mouse_mask) in 3D MUST
     * clear immediately on 3D -> non-3D transition (poll_pad_hook and window msgs). */
    {
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = true;
        acv::InputController ic(make_ops());
        acv::MouseLookConfig cfg = ic.config();
        cfg.mouse_look = false;
        ic.set_config(cfg);
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);

        /* Hold LMB + RMB in 3D combat with mouse-look OFF */
        ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 640);
        ic.handle_window_msg(fake_hwnd, 0x0204, 0, (300LL << 16) | 640);
        assert(ic.mouse_buttons_mask() == 3u && g_mock.mouse_mask == 3u);

        /* Scene transitions to non-3D loading screen before any mouse-up arrives */
        g_mock.cam.active = false;
        ic.poll_pad_hook();
        assert(ic.mouse_buttons_mask() == 0u && g_mock.mouse_mask == 0u);

        /* Repeat via menu transition (handle_window_msg path) */
        g_mock.cam.active = true;
        ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 640);
        assert(ic.mouse_buttons_mask() == 1u && g_mock.mouse_mask == 1u);
        g_mock.ui_active = true;
        ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 640);
        assert(ic.mouse_buttons_mask() == 0u && g_mock.mouse_mask == 0u);
    }

    /* Codex P2 #3: Workshop / View Mode orbit drag acquires OS drag capture, clears cleanly
     * on WM_CAPTURECHANGED without double-release, and falls back to WM_MOUSELEAVE when
     * OS drag capture is unavailable. */
    {
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = false;
        g_mock.ui_active       = true;
        g_mock.ui_lclick_hits  = false;
        acv::InputController ic(make_ops());
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);

        /* Start LMB orbit drag -> acquires drag capture */
        assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 700) == 1);
        assert(g_mock.drag_capture == 1 && g_mock.drag_capture_calls == 1);
        assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 750) == 1);
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(g_mock.last_sx > 180);

        /* OS steals capture (WM_CAPTURECHANGED 0x0215): drag stops & stick centers WITHOUT
         * calling set_drag_capture(..., 0) redundantly. */
        const int cap_calls_before = g_mock.drag_capture_calls;
        ic.handle_window_msg(fake_hwnd, 0x0215, 0, 0);
        assert(g_mock.drag_capture_calls == cap_calls_before);
        assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);
        /* Subsequent mouse moves route back to UI hover, NOT stuck orbit drag! */
        const int moves_before = g_mock.ui_moves;
        ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 760);
        assert(g_mock.ui_moves == moves_before + 1);

        /* When OS drag capture fails, WM_MOUSELEAVE (0x02A3) cancels drag so release outside
         * the window never leaves orbit drag stuck! */
        g_mock.drag_capture = 0;
        g_mock.drag_capture_fail = 1;
        assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 700) == 1);
        assert(g_mock.drag_capture == 0);
        assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 740) == 1);
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(g_mock.last_sx > 180);
        ic.handle_window_msg(fake_hwnd, 0x02A3, 0, 0); /* WM_MOUSELEAVE */
        assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);
        const int moves_after_leave = g_mock.ui_moves;
        ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 745);
        assert(g_mock.ui_moves == moves_after_leave + 1);
    }

    std::printf("  [PASS] test_codex_p2_weapon_release_and_drag_capture\n");
}

void test_continuous_orbit_scan_mode_and_chevron_cursor()
{
    /* 1. Continuous Workshop/View Mode orbit drag: holding mouse button past deadband
     * keeps rotating across multiple polls with zero new mouse moves until button up! */
    {
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = false;
        g_mock.ui_active       = true;
        g_mock.ui_lclick_hits  = false;
        acv::InputController ic(make_ops());
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);

        /* Click at (700, 300), move 2px (inside 5px deadband) -> stays neutral */
        assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, (300LL << 16) | 700) == 1);
        assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 702) == 1);
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);

        /* Drag 90px right and STOP moving mouse: MUST keep spinning continuously over 10+ polls! */
        assert(ic.handle_window_msg(fake_hwnd, 0x0200, 0, (300LL << 16) | 790) == 1);
        for (int i = 0; i < 12; i++) {
            g_mock.clock_us += 25000;
            ic.poll_pad_hook();
            assert(g_mock.last_sx > 200);
        }
        /* Release LMB -> stops rotating immediately */
        assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, (300LL << 16) | 790) == 1);
        assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);
    }

    /* 2. Scan Mode reticle visibility & centering: visible even at rest (r == 0) in both
     * Chase & Direct modes, and pinned to exact screen center (640, 360) regardless of
     * ACV's upward-offset LockSight projection (e.g. y=241). */
    {
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = true;
        g_mock.cam.scan_mode   = true;
        g_mock.cam.screen_x    = 612.0f;
        g_mock.cam.screen_y    = 241.0f;
        acv::InputController ic(make_ops());
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);
        assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1); /* F2 capture */
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        const auto ret_chase = ic.aim_reticle();
        assert(ret_chase.visible && ret_chase.scan_mode);
        assert(std::fabs(ret_chase.anchor_x - 640.0f) < 0.5f);
        assert(std::fabs(ret_chase.anchor_y - 360.0f) < 0.5f);
        assert(std::fabs(ret_chase.reticle_x - 640.0f) < 0.5f);
        assert(std::fabs(ret_chase.reticle_y - 360.0f) < 0.5f);

        /* Pulling right/down in Chase Scan Mode exposes matching pull vector for caret rotation. */
        ic.handle_window_msg(fake_hwnd, 0x8053, 30, 15);
        const auto ret_chase_pull = ic.aim_reticle();
        assert(ret_chase_pull.scan_mode && ret_chase_pull.pull_x > 10.0f && ret_chase_pull.pull_y > 5.0f);

        auto cfg = ic.config();
        cfg.chase_reticle = false;
        ic.set_config(cfg);
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        const auto ret_direct = ic.aim_reticle();
        assert(ret_direct.visible && ret_direct.scan_mode);
        assert(std::fabs(ret_direct.anchor_x - 640.0f) < 0.5f);
        assert(std::fabs(ret_direct.anchor_y - 360.0f) < 0.5f);

        /* Pulling left/up in Direct Stick Scan Mode keeps caret centered while exposing pull direction. */
        ic.handle_window_msg(fake_hwnd, 0x8053, -12, -6);
        g_mock.clock_us += 16000;
        ic.poll_pad_hook();
        const auto ret_direct_pull = ic.aim_reticle();
        assert(ret_direct_pull.visible && ret_direct_pull.scan_mode);
        assert(std::fabs(ret_direct_pull.x) < 0.01f && std::fabs(ret_direct_pull.y) < 0.01f);
        assert(ret_direct_pull.pull_x < -10.0f && ret_direct_pull.pull_y < -5.0f);

        /* Returning to Combat Mode snaps anchor back to live CLockSightManager sight. */
        cfg.chase_reticle = true;
        ic.set_config(cfg);
        g_mock.cam.scan_mode = false;
        g_mock.cam.screen_x  = 650.0f;
        g_mock.cam.screen_y  = 372.0f;
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        const auto ret_combat = ic.aim_reticle();
        assert(!ret_combat.scan_mode);
        assert(std::fabs(ret_combat.anchor_x - 650.0f) < 0.5f);
        assert(std::fabs(ret_combat.anchor_y - 372.0f) < 0.5f);

        /* Codex P1 #3: Leaving 3D gameplay (e.g., results/loading screen) MUST clear scan_mode_
         * immediately so no stale Scan Mode reticle lingers when !in_3d. */
        g_mock.cam.scan_mode = true;
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(ic.aim_reticle().visible && ic.aim_reticle().scan_mode);
        g_mock.cam.active = false;
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        const auto ret_after = ic.aim_reticle();
        assert(!ret_after.visible && !ret_after.scan_mode);

        /* Re-enter 3D Scan Mode, then open Pause Menu -> must also clear scan_mode_. */
        g_mock.cam.active = true;
        g_mock.cam.scan_mode = true;
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(ic.aim_reticle().visible && ic.aim_reticle().scan_mode);
        g_mock.ui_active = true;
        g_mock.clock_us += 20000;
        ic.poll_pad_hook();
        assert(!ic.aim_reticle().visible && !ic.aim_reticle().scan_mode);
    }

    /* 2b. Codex P1 #4: Sniper high-zoom px_per_deg (e.g. 120 px/deg) must NOT clip at 40 px/deg */
    {
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = true;
        g_mock.cam.yaw_deg     = 10.0f;
        g_mock.cam.pitch_deg   = 0.0f;
        g_mock.cam.screen_x    = 640.0f;
        g_mock.cam.screen_y    = 360.0f;
        g_mock.cam.px_per_deg  = 120.0f;
        g_mock.cam.seq         = 1;
        acv::InputController ic(make_ops());
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);
        assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1); /* F2 capture */
        g_mock.clock_us += 33333;
        ic.poll_pad_hook();

        /* Flick +120 vpx right (141 raw * 0.85 ~= 119.85 vpx), then yaw 0.8 deg right (= 96 vpx at 120 ppd).
         * At old 40 ppd clamp it would only drain 32 vpx (leaving ~88); at 120 ppd it drains ~96 (leaving ~24). */
        ic.handle_window_msg(fake_hwnd, 0x8053, 141, 0);
        g_mock.clock_us += 33333;
        ic.poll_pad_hook(); /* latches prev_cam_yaw_ = 10.0 */
        g_mock.cam.yaw_deg = 9.2f; /* 0.8 deg right */
        g_mock.cam.seq++;
        g_mock.clock_us += 33333;
        ic.poll_pad_hook();
        const float rem = ic.aim_reticle().x;
        assert(rem > 15.0f && rem < 32.0f);
    }

    /* 3. Procedural 32x32 ACV orange chevron/caret cursor bitmap sanity */
    {
        uint8_t rgba[32 * 32 * 4]{};
        acv::generate_chevron_cursor_rgba(rgba, 32);
        int orange_px = 0, dark_rim_px = 0, transp_px = 0;
        for (int i = 0; i < 32 * 32; i++) {
            const uint8_t r = rgba[i * 4 + 0];
            const uint8_t g = rgba[i * 4 + 1];
            const uint8_t b = rgba[i * 4 + 2];
            const uint8_t a = rgba[i * 4 + 3];
            if (a == 0) transp_px++;
            else if (a >= 200 && r >= 180 && g >= 60 && b <= 130) orange_px++;
            else if (a >= 200 && r <= 30 && g <= 30 && b <= 35) dark_rim_px++;
        }
        assert(orange_px >= 90);
        assert(dark_rim_px >= 35);
        assert(transp_px >= 600);
        /* Leading tip near (3,3) must be opaque, far corner (31,31) fully transparent */
        assert(rgba[(3 * 32 + 3) * 4 + 3] >= 128);
        assert(rgba[(31 * 32 + 31) * 4 + 3] == 0);
    }

    /* 4. Soft-axial diagonal micro-aim, slow 1-count accumulation, and Chase Elasticity scaling */
    {
        acv::MouseLookConfig cfg{};
        /* Diagonal micro-aim (aim_x=12, aim_y=3): minor Y axis MUST clear ACV's axial deadzone
         * (>= 159) instead of getting swallowed at ~140, while staying clearly X-dominant. */
        const auto d_micro = acv::compute_chase_stick(12.0f, 3.0f, cfg);
        assert(d_micro.active && d_micro.x > 190 && d_micro.y >= 159 && d_micro.x > d_micro.y);

        /* Codex Round 5 P2 regression: for ANY fixed diagonal ray, increasing input magnitude
         * MUST be strictly non-decreasing on BOTH axes (including (27,15) -> (36,20)) and stay
         * inside the unit circle (r <= 129). */
        const auto m_lo = acv::compute_chase_stick(27.0f, 15.0f, cfg);
        const auto m_hi = acv::compute_chase_stick(36.0f, 20.0f, cfg);
        assert(m_hi.x >= m_lo.x && m_hi.y >= m_lo.y);
        for (int ang = 5; ang <= 85; ang += 10) {
            const float rad = static_cast<float>(ang) * (3.14159265f / 180.0f);
            uint8_t prev_x = 128, prev_y = 128;
            for (float dist = 3.0f; dist <= 50.0f; dist += 3.0f) {
                const auto s = acv::compute_chase_stick(std::cos(rad) * dist, std::sin(rad) * dist, cfg);
                assert(s.x >= prev_x && s.y >= prev_y);
                const double sr = std::hypot(static_cast<double>(s.x) - 127.5, static_cast<double>(s.y) - 127.5);
                assert(sr <= 129.0);
                prev_x = s.x;
                prev_y = s.y;
            }
        }

        /* Chase Elasticity monotonically scales turn deflection (50% Tight > 100% > 175% Elastic) */
        acv::MouseLookConfig tight = cfg; tight.chase_elasticity = 50;
        acv::MouseLookConfig loose = cfg; loose.chase_elasticity = 175;
        const auto st_tight = acv::compute_chase_stick(14.0f, 0.0f, tight);
        const auto st_bal   = acv::compute_chase_stick(14.0f, 0.0f, cfg);
        const auto st_loose = acv::compute_chase_stick(14.0f, 0.0f, loose);
        assert(st_tight.x > st_bal.x && st_bal.x > st_loose.x);

        /* Slow 1-count-per-frame precision nudge MUST accumulate across polls instead of getting
         * wiped to 0 every 16 ms before clearing chase_stop_px. */
        g_mock = MockHost{};
        g_mock.wire_lock_sight = true;
        g_mock.cam.active      = true;
        g_mock.cam.seq         = 1;
        acv::InputController ic(make_ops());
        void* fake_hwnd = reinterpret_cast<void*>(0x1234);
        assert(ic.handle_window_msg(fake_hwnd, 0x0100, 0x71, 0) == 1); /* F2 capture */
        ic.handle_window_msg(fake_hwnd, 0x8053, 1, 0); /* 0.85 vpx < 1.25 stop_px */
        g_mock.clock_us += 16000;
        ic.poll_pad_hook();
        assert(g_mock.stick_calls == 0);
        ic.handle_window_msg(fake_hwnd, 0x8053, 1, 0); /* accumulates to 1.70 vpx >= 1.25! */
        g_mock.clock_us += 16000;
        ic.poll_pad_hook();
        assert(g_mock.stick_calls == 1 && g_mock.last_sx >= 166);
    }

    std::printf("  [PASS] test_continuous_orbit_scan_mode_and_chevron_cursor\n");
}

void test_default_pad_keys_format()
{
    const std::string pk(acv::kDefaultPadKeys);
    assert(pk.find("ls_up=w") != std::string::npos);
    assert(pk.find("l2=mouse1|2") != std::string::npos);
    assert(pk.find("r2=mouse2|3") != std::string::npos);
    assert(pk.find("cross=space|enter") != std::string::npos);
    assert(pk.find("circle=c|backspace") != std::string::npos);
    assert(pk.find("f1") == std::string::npos);
    assert(pk.find("f2") == std::string::npos);
    assert(pk.find("esc") == std::string::npos);
    std::printf("  [PASS] test_default_pad_keys_format\n");
}

void test_stick_chord_detector()
{
    acv::StickChordState st{};
    /* Idle / single stick never triggers */
    assert(!st.update(false, 100000));
    assert(!st.update(false, 200000));
    /* First press of both sticks triggers once */
    assert(st.update(true, 300000));
    /* Holding both sticks stays latched (no flicker) */
    assert(!st.update(true, 316000));
    assert(!st.update(true, 600000));
    /* Quick release + re-press within 250 ms debounce window is ignored */
    assert(!st.update(false, 650000));
    assert(!st.update(true, 450000)); /* < 250ms from 300000 */
    assert(!st.update(false, 460000));
    /* After >= 250 ms and release, second press triggers cleanly (closes overlay) */
    assert(st.update(true, 700000));
    assert(!st.update(true, 750000));
    assert(!st.update(false, 800000));

    /* Hold-duration mode (default 400ms Hold Start+Select): short taps never trigger,
     * holding >= 400ms triggers once and stays latched until released. */
    acv::StickChordState hst{};
    assert(!hst.update(true,  1000000, 400000)); /* press starts */
    assert(!hst.update(true,  1390000, 400000)); /* 390ms -> not yet */
    assert(!hst.update(false, 1395000, 400000)); /* released early -> reset */
    assert(!hst.update(true,  1500000, 400000)); /* new hold starts */
    assert(!hst.update(true,  1899999, 400000)); /* 399.999ms -> not yet */
    assert(hst.update(true,   1900000, 400000)); /* 400ms -> fires once */
    assert(!hst.update(true,  2500000, 400000)); /* stays latched while held */
    assert(!hst.update(false, 2600000, 400000)); /* release clears latch */
    assert(!st.update(false, 780000));
    /* Third press after another >= 250 ms triggers cleanly */
    assert(st.update(true, 1000000));
    std::printf("  [PASS] test_stick_chord_detector\n");
}

void test_steam_deck_keys_out_mouse()
{
    g_mock = MockHost{};
    g_mock.keys_out = 1;
    g_mock.ui_active = true;
    g_mock.logical_w = 1280;
    g_mock.logical_h = 720;
    acv::InputController ic(make_ops());
    void* fake_hwnd = reinterpret_cast<void*>(0x1234);

    /* 0. Verify PAD_KEYS mouse binding parser (defaults, empty, overrides, chords/menu). */
    {
        unsigned m[5]{};
        acv::parse_pad_keys_mouse_bindings(acv::kDefaultPadKeys, m);
        assert(m[0] == (1u << 8));  /* mouse1 -> L2 (Left Arm) */
        assert(m[1] == (1u << 9));  /* mouse2 -> R2 (Right Arm) */
        assert(m[2] == (1u << 11)); /* mouse3 -> R1 */
        assert(m[3] == (1u << 10)); /* mouse4 -> L1 */
        assert(m[4] == (1u << 11)); /* mouse5 -> R1 */

        acv::parse_pad_keys_mouse_bindings("", m);
        for (int i = 0; i < 5; ++i) assert(m[i] == 0u);

        acv::parse_pad_keys_mouse_bindings(nullptr, m);
        for (int i = 0; i < 5; ++i) assert(m[i] == 0u);

        acv::parse_pad_keys_mouse_bindings("r2=mouse1,r2=none,r1=mouse1|shift+mouse2,l1=menu:mouse2|mouse2", m);
        assert(m[0] == (1u << 11)); /* mouse1 -> R1 (R2 cleared by none) */
        assert(m[1] == (1u << 10)); /* mouse2 -> L1 (chord/menu ignored) */
        assert(m[2] == 0u && m[3] == 0u && m[4] == 0u);

        /* Respects cellPad's PAD_BIND_MAX (4) cap per target. */
        acv::parse_pad_keys_mouse_bindings("r2=a|b|c|d|mouse1,l2=a|b|c|mouse2", m);
        assert(m[0] == 0u);
        assert(m[1] == (1u << 8));
    }

    /* 1. Before any pointer motion, static lizard-mode R2->LMB / L2->RMB clicks are suppressed. */
    const long long p1 = (static_cast<long long>(300) << 16) | 450;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, p1) == 0);
    assert(g_mock.ui_lclicks == 0 && g_mock.ui_rclicks == 0);

    /* 2. Genuine mouse/trackpad movement activates hover, click, wheel, and menu pad pulses. */
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, p1);
    assert(g_mock.ui_moves == 1 && g_mock.ui_last_x == 450.0f && g_mock.ui_last_y == 300.0f);
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 1);
    assert(g_mock.ui_lclicks == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, p1) == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, p1) == 1);
    assert(g_mock.ui_rclicks == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x020A, static_cast<unsigned long long>(static_cast<uint16_t>(120)) << 16, 0) == 1);
    assert(g_mock.ui_wheel == 1);
    g_mock.ui_pad_bits = 0x4000u;
    assert(ic.poll_pad_hook() == 0x4000u);
    g_mock.ui_pad_bits = 0u;

    /* 3. Stationary genuine-mouse clicks keep working indefinitely (>10s later, no motion needed). */
    g_mock.clock_us += 15000000ull;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 1);
    assert(g_mock.ui_lclicks == 2);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, p1) == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 1);
    assert(g_mock.ui_lclicks == 3);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, p1) == 1);

    /* 4. Lizard-mode trigger clicks (R2->LMB, L2->RMB) are suppressed EVEN right after pointer motion
     *    and reset the pointer latch so follow-up synthetic clicks stay blocked until real motion. */
    g_mock.pad_triggers_held = 1u; /* physical R2 pressed */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 0);
    assert(g_mock.ui_lclicks == 3);
    g_mock.pad_triggers_held = 0u;
    /* Follow-up click at same coords stays blocked until pointer moves or taps a new coordinate. */
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 0);
    assert(g_mock.ui_lclicks == 3);

    /* Tap/click at a DIFFERENT coordinate re-activates immediately (e.g. touchscreen tap). */
    const long long p2 = (static_cast<long long>(360) << 16) | 520;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p2) == 1);
    assert(g_mock.ui_lclicks == 4);
    assert(ic.handle_window_msg(fake_hwnd, 0x0202, 0, p2) == 1);

    /* L2->RMB lizard-mode suppression right after active pointer. */
    g_mock.pad_triggers_held = 2u; /* physical L2 pressed */
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, p2) == 0);
    assert(g_mock.ui_rclicks == 1);
    g_mock.pad_triggers_held = 0u;

    /* 5. In 3D combat after real motion, click captures mouse-look, drives stick, and respects PAD_KEYS. */
    g_mock.ui_active = false;
    g_mock.wire_lock_sight = true;
    g_mock.cam.active = true;
    g_mock.cam.seq = 1;
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, p1);
    /* Physical R2 trigger cannot accidentally capture mouse-look even right after trackpad motion. */
    g_mock.pad_triggers_held = 1u;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p1) == 0);
    assert(!ic.mouse_captured());
    g_mock.pad_triggers_held = 0u;

    /* Real mouse motion + click captures cleanly. */
    ic.handle_window_msg(fake_hwnd, 0x0200, 0, p2);
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p2) == 1);
    assert(ic.mouse_captured() && g_mock.rel_mouse == 1);
    ic.handle_window_msg(fake_hwnd, 0x0202, 0, p2);

    /* Even while captured, physical R2/L2 trigger clicks do not leak into mouse_mask_. */
    g_mock.pad_triggers_held = 1u;
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p2) == 0);
    assert(ic.mouse_buttons_mask() == 0u);
    g_mock.pad_triggers_held = 0u;

    /* Default PAD_KEYS: LMB -> R2 (0x0200), RMB -> L2 (0x0100). */
    ic.handle_window_msg(fake_hwnd, 0x8053, 25, 0);
    assert(ic.handle_window_msg(fake_hwnd, 0x0201, 0, p2) == 1);
    assert(ic.handle_window_msg(fake_hwnd, 0x0204, 0, p2) == 1);
    g_mock.clock_us += 16000;
    const unsigned combat_bits = ic.poll_pad_hook();
    assert((combat_bits & 0x0200u) != 0u && (combat_bits & 0x0100u) != 0u);
    assert(g_mock.stick_calls >= 1 && g_mock.last_sx > 128);

    /* Explicit empty PAD_KEYS suppresses combat mouse fallback cleanly. */
    g_mock.pad_keys = "";
    g_mock.clock_us += 16000;
    assert(ic.poll_pad_hook() == 0u);

    /* Custom PAD_KEYS remaps combat mouse fallback cleanly (LMB->R1, RMB->L1). */
    g_mock.pad_keys = "r1=mouse1,l1=mouse2";
    g_mock.clock_us += 16000;
    assert(ic.poll_pad_hook() == ((1u << 11) | (1u << 10)));

    g_mock.pad_keys = acv::kDefaultPadKeys;
    ic.handle_window_msg(fake_hwnd, 0x0202, 0, p2);
    ic.handle_window_msg(fake_hwnd, 0x0205, 0, p2);
    g_mock.clock_us += 16000;
    assert(ic.poll_pad_hook() == 0u);

    std::printf("  [PASS] test_steam_deck_keys_out_mouse\n");
}

static void test_kbm_presets_remapping_zoom_and_gyro()
{
    /* 1. AC6 Modern preset & custom keybind overrides */
    const std::string ac6 = acv::build_effective_pad_keys(acv::KbmPreset::Ac6Modern, "");
    assert(acv::extract_pad_key_binding(ac6, "circle") == "v|backspace");
    assert(acv::extract_pad_key_binding(ac6, "l3") == "lctrl|q");
    assert(acv::extract_pad_key_binding(ac6, "l1") == "c|mouse4");

    /* Custom override replaces only the targeted action and strips invalid tokens */
    std::string cust = acv::set_custom_pad_key("", "l1", "q");
    cust = acv::set_custom_pad_key(cust, "r1", "mouse5");
    assert(cust == "l1=q,r1=mouse5");
    cust = acv::set_custom_pad_key(cust, "l1", "f");
    assert(cust == "l1=f,r1=mouse5");
    assert(acv::sanitize_pad_keys_custom("l1=q,bad;key=1,r2=mouse1") == "l1=q,r2=mouse1");
    const std::string eff = acv::build_effective_pad_keys(acv::KbmPreset::Ac6Modern, cust);
    assert(acv::extract_pad_key_binding(eff, "l1") == "f");
    assert(acv::extract_pad_key_binding(eff, "r1") == "mouse5");

    /* Reserved hotkeys (Esc, F1, F2) are rejected by vk_or_mouse_to_pad_key_name */
    assert(acv::vk_or_mouse_to_pad_key_name(0x0100u, 0x1Bu).empty()); /* ESC */
    assert(acv::vk_or_mouse_to_pad_key_name(0x0100u, 0x70u).empty()); /* F1 */
    assert(acv::vk_or_mouse_to_pad_key_name(0x0100u, 0x71u).empty()); /* F2 */
    assert(acv::vk_or_mouse_to_pad_key_name(0x0100u, 'Q') == "q");
    assert(acv::vk_or_mouse_to_pad_key_name(0x0100u, 0x20u) == "space");
    assert(acv::vk_or_mouse_to_pad_key_name(0x0201u, 0) == "mouse1");
    assert(acv::vk_or_mouse_to_pad_key_name(0x0204u, 0) == "mouse2");
    assert(acv::vk_or_mouse_to_pad_key_name(0x0207u, 0) == "mouse3");
    assert(acv::vk_or_mouse_to_pad_key_name(0x020Bu, 1u << 16) == "mouse4");
    assert(acv::vk_or_mouse_to_pad_key_name(0x020Bu, 2u << 16) == "mouse5");

    /* 2. Sniper / Zoom sensitivity smooth scaling */
    acv::MouseLookConfig zcfg{};
    zcfg.zoom_sensitivity = 50;
    acv::CameraSightSample cam{};
    cam.active = true;
    cam.camera_fov_deg = 45.0f;
    cam.px_per_deg = 12.6f;
    assert(std::fabs(acv::compute_zoom_sens_scale(cam, zcfg) - 1.0f) < 1e-4f);
    cam.camera_fov_deg = 14.0f; /* Sniper zoom! */
    assert(std::fabs(acv::compute_zoom_sens_scale(cam, zcfg) - 0.50f) < 1e-4f);
    cam.camera_fov_deg = 45.0f;
    cam.px_per_deg = 40.0f;     /* High magnification via px_per_deg */
    assert(std::fabs(acv::compute_zoom_sens_scale(cam, zcfg) - 0.50f) < 1e-4f);

    /* 3. IMU Gyro Aim pure math (deadband + polarity + invert Y) */
    acv::MouseLookConfig gcfg{};
    gcfg.gyro_mode = acv::GyroAimMode::AlwaysOn;
    gcfg.gyro_sensitivity = 100;
    gcfg.gyro_invert_y = false;
    assert(!acv::compute_gyro_stick(0.005f, 0.005f, 1.0f, gcfg).active); /* within IMU noise deadband */
    const auto g_right = acv::compute_gyro_stick(0.0f, -1.0f, 1.0f, gcfg); /* yaw < 0 -> turn right */
    assert(g_right.active && g_right.x > 160 && std::abs(int(g_right.y) - 128) <= 2);
    const auto g_up = acv::compute_gyro_stick(1.0f, 0.0f, 1.0f, gcfg); /* pitch > 0 -> tilt up (stick Y < 128) */
    assert(g_up.active && g_up.y < 100);
    gcfg.gyro_invert_y = true;
    const auto g_up_inv = acv::compute_gyro_stick(1.0f, 0.0f, 1.0f, gcfg);
    assert(g_up_inv.active && g_up_inv.y > 156);

    /* 4. Full InputController Steam Deck (KB+M disabled) + Gyro Aim lifecycle */
    static float s_gyro[3] = { 0.0f, -1.2f, 0.0f };
    static bool  s_gyro_sensor_enabled = false;
    g_mock = MockHost{};
    g_mock.clock_us = 2000000;
    g_mock.wire_lock_sight = true;
    g_mock.cam.active = true;
    g_mock.cam.camera_fov_deg = 45.0f;
    acv::InputHostOps ops = make_ops();
    ops.query_gyro = [](float out[3], bool want_en) -> bool {
        s_gyro_sensor_enabled = want_en;
        if (!want_en) return false;
        out[0] = s_gyro[0];
        out[1] = s_gyro[1];
        out[2] = s_gyro[2];
        return true;
    };
    acv::InputController ic(ops);
    acv::MouseLookConfig deck_cfg{};
    deck_cfg.enabled = false; /* Steam Deck gamepad-only! */
    deck_cfg.gyro_mode = acv::GyroAimMode::AimL2;
    deck_cfg.gyro_sensitivity = 100;
    ic.set_config(deck_cfg);

    /* L2 not held -> gyro does not deflect stick */
    g_mock.pad_triggers_held = 0u;
    ic.poll_pad_hook();
    assert(s_gyro_sensor_enabled);
    assert(g_mock.stick_calls == 0);

    /* Hold L2 -> gyro deflects right stick cleanly */
    g_mock.pad_triggers_held = 2u;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls == 1 && g_mock.last_sx > 160);

    /* Open menu -> gyro centers and stops deflecting */
    g_mock.ui_active = true;
    ic.poll_pad_hook();
    assert(g_mock.last_sx == 128 && g_mock.last_sy == 128);
    g_mock.ui_active = false;

    /* Turning gyro OFF disables hardware sensor to save battery */
    deck_cfg.gyro_mode = acv::GyroAimMode::Off;
    ic.set_config(deck_cfg);
    assert(!s_gyro_sensor_enabled);

    /* IJKL Left-Handed preset & PAD_MAP helpers */
    {
        const std::string ijkl = acv::kbm_preset_pad_keys(acv::KbmPreset::IjklLeft);
        assert(acv::extract_pad_key_binding(ijkl, "ls_up") == "i");
        assert(acv::extract_pad_key_binding(ijkl, "ls_left") == "j");
        assert(acv::extract_pad_key_binding(ijkl, "ls_down") == "k");
        assert(acv::extract_pad_key_binding(ijkl, "ls_right") == "l");
        assert(acv::extract_pad_key_binding(ijkl, "walk") == "ralt");
        assert(acv::extract_pad_key_binding(ijkl, "l2") == "mouse1|8");
        assert(acv::extract_pad_key_binding(ijkl, "r2") == "mouse2|9");
        assert(acv::kRemapActionCount == 17);
        assert(acv::kGamepadActionCount == 16);

        /* PAD_MAP sanitization strips identity, invalid entries, and deduplicates last-wins */
        assert(acv::sanitize_pad_map("L1=L2,l2=l1,cross=cross,bogus=r1,r1=evil;rm").compare("l2=l1,l1=l2") == 0);
        std::string pm;
        pm = acv::set_pad_map_binding(pm, "l2", "l1");
        pm = acv::set_pad_map_binding(pm, "l1", "l2");
        assert(acv::extract_pad_map_binding(pm, "l2") == "l1");
        assert(acv::extract_pad_map_binding(pm, "l1") == "l2");
        assert(acv::extract_pad_map_binding(pm, "cross") == "cross");
        pm = acv::set_pad_map_binding(pm, "l2", "l2"); /* back to identity removes entry */
        assert(pm == "l1=l2");

        /* Gyro AimL2 also responds to post-PAD_MAP L2 bit (4u) */
        deck_cfg.gyro_mode = acv::GyroAimMode::AimL2;
        ic.set_config(deck_cfg);
        g_mock.stick_calls = 0;
        g_mock.pad_triggers_held = 4u;
        ic.poll_pad_hook();
        assert(g_mock.stick_calls == 1 && g_mock.last_sx > 160);
    }

    std::printf("  [PASS] test_kbm_presets_remapping_zoom_and_gyro\n");
}

void test_win32_synchronous_capture_reentrancy()
{
    /* Regression test for GitHub Issues #1 and #2 (Windows CTD 0xE06D7363):
     * Win32 ReleaseCapture() / SetCapture() / SetCursorPos() invoked from inside
     * InputController::handle_window_msg() synchronously dispatch WM_CAPTURECHANGED
     * and WM_SETCURSOR back into WndProc on the same thread before returning. */
    static std::recursive_mutex s_reent_mtx;
    static acv::InputController* s_ic = nullptr;
    static int s_capture_changed_reentries = 0;
    static bool s_saw_captured_during_rel_enable = false;
    static bool s_steal_capture_on_acquire = false;
    static void* const kHwnd = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234));

    g_mock = MockHost{};
    g_mock.clock_us = 3000000;
    g_mock.wire_lock_sight = true;
    g_mock.cam.active = false; /* non-3D / Workshop orbit drag screen */
    g_mock.ui_active = false;

    acv::InputHostOps ops = make_ops();
    ops.set_drag_capture = [](void* hwnd, int on) -> int {
        g_mock.drag_capture_calls++;
        g_mock.drag_capture = on;
        if (on == 0 || s_steal_capture_on_acquire) {
            /* Simulate Win32 ReleaseCapture() synchronously firing WM_CAPTURECHANGED (0x0215). */
            s_capture_changed_reentries++;
            std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
            s_ic->handle_window_msg(hwnd, 0x0215u, 0, 0);
        }
        return 0;
    };
    ops.set_relative_mouse = [](void* hwnd, int on) -> int {
        if (on && g_mock.rel_mouse_fail) return -1;
        g_mock.rel_mouse = on;
        if (on) {
            /* Simulate Win32 SetCursorPos() synchronously firing WM_SETCURSOR while
             * set_capture(true) is still on the stack. */
            std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
            s_saw_captured_during_rel_enable = s_ic->mouse_captured();
            s_ic->handle_window_msg(hwnd, 0x0020u /* WM_SETCURSOR */, 0, 1);
        }
        return 0;
    };

    acv::InputController ic(ops);
    s_ic = &ic;
    s_capture_changed_reentries = 0;
    s_saw_captured_during_rel_enable = false;
    s_steal_capture_on_acquire = false;

    acv::MouseLookConfig cfg{};
    cfg.enabled = true;
    cfg.mouse_look = true;
    ic.set_config(cfg);

    /* 1. Start orbit drag on title/workshop screen, drag, then release LMB:
     *    ReleaseCapture() synchronously re-enters WM_CAPTURECHANGED without deadlocking
     *    and without recursing back into set_drag_capture(0). */
    {
        std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
        assert(ic.handle_window_msg(kHwnd, 0x0201u /* WM_LBUTTONDOWN */, 1, (200LL << 16) | 300LL) == 1);
        assert(g_mock.drag_capture == 1);
        assert(ic.handle_window_msg(kHwnd, 0x0200u /* WM_MOUSEMOVE */, 1, (200LL << 16) | 420LL) == 1);
        assert(ic.handle_window_msg(kHwnd, 0x0202u /* WM_LBUTTONUP */, 0, (200LL << 16) | 420LL) == 1);
    }
    assert(g_mock.drag_capture == 0);
    assert(s_capture_changed_reentries == 1);
    assert(g_mock.drag_capture_calls == 2); /* exactly 1 acquire + 1 release (no re-entrant double-release) */

    /* 2. Even if capture is stolen synchronously during SetCapture(hwnd), orbit_drag_captured_
     *    must stay false so a subsequent LButtonUp does NOT call ReleaseCapture(). */
    s_steal_capture_on_acquire = true;
    g_mock.drag_capture_calls = 0;
    s_capture_changed_reentries = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
        ic.handle_window_msg(kHwnd, 0x0201u, 1, (200LL << 16) | 300LL);
        ic.handle_window_msg(kHwnd, 0x0202u, 0, (200LL << 16) | 300LL);
    }
    assert(s_capture_changed_reentries == 1);
    assert(g_mock.drag_capture_calls == 1); /* only the initial acquire; LButtonUp did not release */
    s_steal_capture_on_acquire = false;

    /* 3. Entering relative mouse in 3D combat commits captured_ BEFORE set_relative_mouse(1)
     *    so synchronous WM_SETCURSOR hides the cursor, and rolls back cleanly on failure. */
    g_mock.cam.active = true;
    {
        std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
        assert(ic.handle_window_msg(kHwnd, 0x0201u, 1, (360LL << 16) | 640LL) == 1);
    }
    assert(s_saw_captured_during_rel_enable);
    assert(ic.mouse_captured());

    /* Release capture, then verify failure rollback. */
    {
        std::lock_guard<std::recursive_mutex> lk(s_reent_mtx);
        ic.set_overlay_visible(true, kHwnd);
        ic.set_overlay_visible(false, kHwnd);
        g_mock.rel_mouse_fail = 1;
        ic.handle_window_msg(kHwnd, 0x0201u, 1, (360LL << 16) | 640LL);
    }
    assert(!ic.mouse_captured());
    s_ic = nullptr;

    std::printf("  [PASS] test_win32_synchronous_capture_reentrancy\n");
}

void test_decoration_canvas_mouse_gestures()
{
    g_mock = MockHost{};
    g_mock.ui_active = true;
    g_mock.ui_lclick_hits = false; /* clicks land on canvas */
    g_mock.wire_lock_sight = true;
    g_mock.cam.active = false;     /* non-3D menu screen */

    static uint8_t  s_dmode = 0;
    static unsigned s_mods  = 0;
    static int      s_drag_calls = 0;
    static uint8_t  s_drag_kind  = 0;
    static float    s_drag_dx    = 0.0f;
    static float    s_drag_dy    = 0.0f;
    static unsigned s_drag_mods  = 0;
    static int      s_wheel_ex    = 0;
    static unsigned s_wheel_mods  = 0;
    static int      s_nudge_calls = 0;
    static uint8_t  s_nudge_act   = 0;
    static unsigned s_nudge_mods  = 0;
    s_dmode = 1u; /* EmblemEdit */
    s_mods = 0u;
    s_drag_calls = 0;
    s_drag_kind = 0;
    s_drag_dx = s_drag_dy = 0.0f;
    s_drag_mods = 0u;
    s_wheel_ex = 0;
    s_wheel_mods = 0u;
    s_nudge_calls = 0;
    s_nudge_act   = 0;
    s_nudge_mods  = 0u;

    acv::InputHostOps ops = make_ops();
    ops.ui_decoration_mode = []() -> uint8_t { return s_dmode; };
    ops.query_mod_keys     = []() -> unsigned { return s_mods; };
    ops.ui_decoration_drag = [](uint8_t k, float dx, float dy, unsigned m) {
        s_drag_calls++;
        s_drag_kind = k;
        s_drag_dx  += dx;
        s_drag_dy  += dy;
        s_drag_mods = m;
    };
    ops.ui_decoration_nudge = [](uint8_t act, unsigned m) -> bool {
        s_nudge_calls++;
        s_nudge_act  = act;
        s_nudge_mods = m;
        return true;
    };
    ops.ui_menu_wheel_ex   = [](int n, unsigned m) -> bool {
        s_wheel_ex += n;
        s_wheel_mods = m;
        return true;
    };

    acv::InputController ic(ops);
    acv::MouseLookConfig cfg{};
    cfg.invert_y = true; /* verify DecalPaste Left-Stick Pan does NOT invert Y */
    ic.set_config(cfg);
    void* hwnd = reinterpret_cast<void*>(0x2468);

    auto pack = [](int x, int y) -> long long {
        return (static_cast<long long>(y & 0xFFFF) << 16) | static_cast<long long>(x & 0xFFFF);
    };

    /* 1. EmblemEdit: LMB drag -> Move (kind=1), zero stick injection. */
    assert(ic.handle_window_msg(hwnd, 0x0201u, 1, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 1, pack(925, 370)) == 1);
    assert(s_drag_calls == 1 && s_drag_kind == 1u);
    assert(std::fabs(s_drag_dx - 25.0f) < 0.01f && std::fabs(s_drag_dy - 20.0f) < 0.01f);
    assert(ic.handle_window_msg(hwnd, 0x0202u, 0, pack(925, 370)) == 1);
    assert(g_mock.stick_calls == 0);

    /* 2. EmblemEdit: Ctrl+LMB drag -> ScaleXY (kind=3). */
    s_mods = 2u; /* Ctrl */
    s_drag_calls = 0; s_drag_dx = s_drag_dy = 0.0f;
    assert(ic.handle_window_msg(hwnd, 0x0201u, 1, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 1, pack(915, 340)) == 1);
    assert(s_drag_calls == 1 && s_drag_kind == 3u && s_drag_mods == 2u);
    assert(ic.handle_window_msg(hwnd, 0x0202u, 0, pack(915, 340)) == 1);
    s_mods = 0u;

    /* 3. EmblemEdit: short RMB click (<6px) fires Back (ui_rclicks==1), zero Rotate drag. */
    s_drag_calls = 0;
    assert(ic.handle_window_msg(hwnd, 0x0204u, 2, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 2, pack(902, 351)) == 1);
    assert(g_mock.ui_rclicks == 0 && s_drag_calls == 0);
    assert(ic.handle_window_msg(hwnd, 0x0205u, 0, pack(902, 351)) == 1);
    assert(g_mock.ui_rclicks == 1 && s_drag_calls == 0);

    /* 4. EmblemEdit: RMB drag (>=6px) emits Rotate (kind=2) and suppresses Back on release! */
    assert(ic.handle_window_msg(hwnd, 0x0204u, 2, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 2, pack(920, 350)) == 1);
    assert(s_drag_calls == 1 && s_drag_kind == 2u);
    assert(ic.handle_window_msg(hwnd, 0x0205u, 0, pack(920, 350)) == 1);
    assert(g_mock.ui_rclicks == 1); /* unchanged: drag did NOT cancel! */

    /* 5. Wheel forwards Shift modifier to ui_menu_wheel_ex. */
    s_mods = 1u; /* Shift */
    assert(ic.handle_window_msg(hwnd, 0x020Au, static_cast<unsigned long long>(static_cast<uint16_t>(120)) << 16, 0) == 1);
    assert(s_wheel_ex == 1 && s_wheel_mods == 1u);
    s_mods = 0u;

    /* 6. DecalPaste (dmode=3): LMB drag -> Left Stick (stick 0) Pan, non-inverted Y! */
    s_dmode = 3u;
    g_mock.stick_calls = 0;
    assert(ic.handle_window_msg(hwnd, 0x0201u, 1, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 1, pack(960, 410)) == 1); /* down-right */
    g_mock.clock_us += 25000;
    ic.poll_pad_hook();
    assert(g_mock.stick_calls >= 1 && g_mock.last_stick == 0);
    assert(g_mock.last_sx > 160 && g_mock.last_sy > 160); /* +Y downward, NOT inverted! */
    assert(ic.handle_window_msg(hwnd, 0x0202u, 0, pack(960, 410)) == 1);
    assert(g_mock.last_stick == 0 && g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* 7. DecalPaste: Shift + RMB drag -> Right Stick (stick 1) Orbit + kPadL1 (0x0400) Z-Roll! */
    s_mods = 1u; /* Shift */
    assert(ic.handle_window_msg(hwnd, 0x0204u, 2, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 2, pack(960, 350)) == 1);
    g_mock.clock_us += 25000;
    const unsigned roll_bits = ic.poll_pad_hook();
    assert(g_mock.last_stick == 1 && g_mock.last_sx > 160);
    assert((roll_bits & 0x0400u) != 0u); /* L1 held for Z-axis roll */
    assert(ic.handle_window_msg(hwnd, 0x0205u, 0, pack(960, 350)) == 1);
    assert(g_mock.ui_rclicks == 1); /* drag did NOT fire Back */
    assert(g_mock.last_stick == 1 && g_mock.last_sx == 128 && g_mock.last_sy == 128);

    /* 8. DecalPaste: short RMB click fires Back (ui_rclicks==2). */
    s_mods = 0u;
    assert(ic.handle_window_msg(hwnd, 0x0204u, 2, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0205u, 0, pack(900, 350)) == 1);
    assert(g_mock.ui_rclicks == 2);

    /* 9. DecalPaste keyboard incremental nudging (Arrows / Q,E / R,F / [,] / -,= + Shift). */
    s_mods = 1u; /* Shift = fine step */
    assert(ic.handle_window_msg(hwnd, 0x0100u, 0x27u /* VK_RIGHT */, 0) == 1);
    assert(s_nudge_calls == 1 && s_nudge_act == 15u /* DecalPanR */ && s_nudge_mods == 1u);
    assert(ic.handle_window_msg(hwnd, 0x0100u, 'E', 0) == 1);
    assert(s_nudge_calls == 2 && s_nudge_act == 19u /* DecalYawR */ && s_nudge_mods == 1u);
    s_mods = 0u;
    assert(ic.handle_window_msg(hwnd, 0x0100u, 0xDBu /* '[' */, 0) == 1);
    assert(s_nudge_calls == 3 && s_nudge_act == 22u /* DecalRollL */ && s_nudge_mods == 0u);
    assert(ic.handle_window_msg(hwnd, 0x0100u, 0xBBu /* '=' */, 0) == 1);
    assert(s_nudge_calls == 4 && s_nudge_act == 24u /* DecalZoomIn */ && s_nudge_mods == 0u);

    /* 9b. Decoration canvas cellPad keyboard suppression prevents double-firing D-Pad/L1/R1/L3/Square. */
    assert(!acv::should_suppress_pad_key_for_decor(0u, 0x25));
    assert(!acv::should_suppress_pad_key_for_decor(0u, 'Q'));
    assert(!acv::should_suppress_pad_key_for_decor(0u, 0xA0));
    assert(acv::should_suppress_pad_key_for_decor(1u, 0xA0));   /* EmblemEdit suppresses LShift */
    assert(!acv::should_suppress_pad_key_for_decor(1u, 0x25));  /* EmblemEdit keeps Arrow keys */
    assert(acv::should_suppress_pad_key_for_decor(3u, 0x25));   /* DecalPaste suppresses Left Arrow */
    assert(acv::should_suppress_pad_key_for_decor(3u, 'Q'));    /* DecalPaste suppresses Q (Yaw) */
    assert(acv::should_suppress_pad_key_for_decor(3u, 'E'));    /* DecalPaste suppresses E (Yaw) */
    assert(acv::should_suppress_pad_key_for_decor(3u, 'R'));    /* DecalPaste suppresses R (Pitch) */
    assert(acv::should_suppress_pad_key_for_decor(3u, 'F'));    /* DecalPaste suppresses F (Pitch) */
    assert(acv::should_suppress_pad_key_for_decor(3u, 0xA0));   /* DecalPaste suppresses LShift (Fine Step) */
    assert(acv::should_suppress_pad_key_for_decor(3u, 0xA2));   /* DecalPaste suppresses LCtrl (Ctrl+Wheel) */
    assert(!acv::should_suppress_pad_key_for_decor(3u, 0x20));  /* DecalPaste keeps Space (Confirm) */
    assert(!acv::should_suppress_pad_key_for_decor(3u, 'W'));   /* DecalPaste keeps WASD smooth pan */
    assert(!acv::should_suppress_pad_key_for_decor(3u, 0x08));  /* DecalPaste keeps Backspace (Back) */

    /* 10. Leaving canvas mid-drag (dmode -> 0) auto-clears Left Stick cleanly. */
    assert(ic.handle_window_msg(hwnd, 0x0201u, 1, pack(900, 350)) == 1);
    assert(ic.handle_window_msg(hwnd, 0x0200u, 1, pack(970, 350)) == 1);
    g_mock.clock_us += 25000;
    ic.poll_pad_hook();
    assert(g_mock.last_stick == 0 && g_mock.last_sx > 160);
    s_dmode = 0u;
    g_mock.clock_us += 25000;
    ic.poll_pad_hook();
    assert(g_mock.last_stick == 0 && g_mock.last_sx == 128 && g_mock.last_sy == 128);

    std::printf("  [PASS] test_decoration_canvas_mouse_gestures\n");
}

void test_smart_cursor_hiding()
{
    /* 1. Pure truth-table checks for compute_cursor_should_hide().
     *    Args: (overlay_visible, kbm_enabled, mouse_look, mouse_menus, captured, menu_active, in_3d) */
    /* Hub / ESC / F1 overlay ALWAYS shows cursor regardless of KB+M or mouse-look settings. */
    assert(!acv::compute_cursor_should_hide(true, false, false, false, false, false, false));
    assert(!acv::compute_cursor_should_hide(true, false, true,  true,  true,  false, true));
    assert(!acv::compute_cursor_should_hide(true, true,  false, true,  false, false, true));
    assert(!acv::compute_cursor_should_hide(true, true,  true,  true,  true,  false, true));

    /* KB+M Controls OFF -> hide cursor everywhere in-game (menus, garage, 3D gameplay). */
    assert(acv::compute_cursor_should_hide(false, false, false, false, false, false, false));
    assert(acv::compute_cursor_should_hide(false, false, false, true,  false, true,  false));
    assert(acv::compute_cursor_should_hide(false, false, true,  true,  false, false, true));

    /* KB+M ON + Mouse-Look OFF -> hide in active 3D gameplay, show in Garage/menus/Pause. */
    assert(!acv::compute_cursor_should_hide(false, true, false, true,  false, false, false)); /* Garage / loading */
    assert(!acv::compute_cursor_should_hide(false, true, false, true,  false, true,  false)); /* Garage DRB menu */
    assert(!acv::compute_cursor_should_hide(false, true, false, true,  false, true,  true));  /* In-game Pause menu */
    assert( acv::compute_cursor_should_hide(false, true, false, true,  false, false, true));  /* Active 3D combat */
    /* Even if mouse_menus is OFF, 3D gameplay hides cursor while non-3D screens show it. */
    assert( acv::compute_cursor_should_hide(false, true, false, false, false, true,  true));
    assert(!acv::compute_cursor_should_hide(false, true, false, false, false, false, false));

    /* KB+M ON + Mouse-Look ON -> show when uncaptured, hide when captured. */
    assert(!acv::compute_cursor_should_hide(false, true, true,  true,  false, false, false));
    assert(!acv::compute_cursor_should_hide(false, true, true,  true,  false, false, true));
    assert( acv::compute_cursor_should_hide(false, true, true,  true,  true,  false, true));

    /* 2. Stateful InputController integration with edge-triggered ops.set_cursor_hidden. */
    g_mock = MockHost{};
    static int s_hide_calls = 0;
    static int s_last_hidden = -1;
    static bool s_menu_active = false;
    static bool s_in_3d = false;
    s_hide_calls = 0;
    s_last_hidden = -1;
    s_menu_active = false;
    s_in_3d = false;

    acv::InputHostOps ops = make_ops();
    ops.set_cursor_hidden = [](void*, int hide) -> int {
        s_hide_calls++;
        s_last_hidden = hide;
        return 0;
    };
    ops.ui_menu_active = []() -> bool { return s_menu_active; };
    ops.query_lock_sight = [](acv::CameraSightSample* out) -> bool {
        if (!s_in_3d) return false;
        if (out) {
            out->active = true;
        }
        return true;
    };

    void* hwnd = reinterpret_cast<void*>(0x4444);
    acv::InputController ic(ops);

    /* Case A: KB+M Controls = OFF -> hidden in-game, visible in Hub/Overlay, hidden again on resume. */
    acv::MouseLookConfig cfg{};
    cfg.enabled = false;
    cfg.mouse_look = false;
    cfg.mouse_menus = true;
    ic.set_config(cfg);
    assert(ic.cursor_hidden() && s_last_hidden == 1 && s_hide_calls == 1);

    /* Repeated poll ticks with unchanged state do not spam set_cursor_hidden. */
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(ic.cursor_hidden() && s_hide_calls == 1);

    /* Opening Hub / ESC / F1 menu reveals the cursor immediately. */
    ic.set_overlay_visible(true, hwnd);
    assert(!ic.cursor_hidden() && s_last_hidden == 0 && s_hide_calls == 2);

    /* Closing Hub / ESC / F1 menu hides it again immediately. */
    ic.set_overlay_visible(false, hwnd);
    assert(ic.cursor_hidden() && s_last_hidden == 1 && s_hide_calls == 3);

    /* Case B: KB+M ON + Mouse-Look OFF -> visible in Garage, hidden in 3D combat, visible in Pause. */
    cfg.enabled = true;
    cfg.mouse_look = false;
    cfg.mouse_menus = true;
    s_in_3d = false;
    s_menu_active = true;
    ic.set_config(cfg);
    assert(!ic.cursor_hidden() && s_last_hidden == 0 && s_hide_calls == 4);

    /* Enter 3D combat (no DRB menu open) -> cursor hides automatically on poll. */
    s_in_3d = true;
    s_menu_active = false;
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(ic.cursor_hidden() && s_last_hidden == 1 && s_hide_calls == 5);

    /* Open in-game Pause / DRB menu while in 3D -> cursor reappears. */
    s_menu_active = true;
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(!ic.cursor_hidden() && s_last_hidden == 0 && s_hide_calls == 6);

    /* Close in-game Pause menu -> cursor hides again. */
    s_menu_active = false;
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(ic.cursor_hidden() && s_last_hidden == 1 && s_hide_calls == 7);

    /* Open F1 / ESC OveredV overlay mid-sortie -> cursor reappears, then re-hides on close. */
    ic.set_overlay_visible(true, hwnd);
    assert(!ic.cursor_hidden() && s_last_hidden == 0 && s_hide_calls == 8);
    ic.set_overlay_visible(false, hwnd);
    assert(ic.cursor_hidden() && s_last_hidden == 1 && s_hide_calls == 9);

    /* Return to Garage / loading screen (!in_3d) -> cursor reappears. */
    s_in_3d = false;
    g_mock.clock_us += 16000;
    ic.poll_pad_hook();
    assert(!ic.cursor_hidden() && s_last_hidden == 0 && s_hide_calls == 10);

    /* Case C: KB+M ON + Mouse-Look ON -> visible when uncaptured, hidden on LMB capture, visible on release. */
    cfg.mouse_look = true;
    s_in_3d = true;
    s_menu_active = false;
    ic.set_config(cfg);
    assert(!ic.cursor_hidden());
    assert(ic.handle_window_msg(hwnd, 0x0201u /* WM_LBUTTONDOWN */, 1, 0) == 1);
    assert(ic.mouse_captured() && ic.cursor_hidden() && s_last_hidden == 1);
    ic.release_capture(hwnd);
    assert(!ic.mouse_captured() && !ic.cursor_hidden() && s_last_hidden == 0);

    std::printf("  [PASS] test_smart_cursor_hiding\n");
}

} // namespace

int main()
{
    std::printf("=== acv_input unit tests ===\n");
    test_mouse_stick_math();
    test_chase_stick_math();
    test_chase_reticle_lifecycle();
    test_camera_coupled_chase_reticle();
    test_non_3d_logo_loading_and_workshop_orbit();
    test_codex_p2_weapon_release_and_drag_capture();
    test_continuous_orbit_scan_mode_and_chevron_cursor();
    test_direct_stick_and_capture_buttons();
    test_tier1_menu_handoff();
    test_default_pad_keys_format();
    test_stick_chord_detector();
    test_steam_deck_keys_out_mouse();
    test_kbm_presets_remapping_zoom_and_gyro();
    test_win32_synchronous_capture_reentrancy();
    test_decoration_canvas_mouse_gestures();
    test_smart_cursor_hiding();
    std::printf("ALL acv_input TESTS PASSED\n");
    return 0;
}
