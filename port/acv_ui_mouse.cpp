#include "acv_ui_mouse.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifndef ACV_UI_MOUSE_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
#  include "acv_camera.h"
#  include "acv_updater.h"
#  include "acv_visual_clarity.h"
#  include "acv_welcome.h"
extern "C" {
extern uint8_t* vm_base;
#ifndef PS3_GAME_SPLIT
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_indirect_call(ppu_context* ctx);
int  rsx_d3d12_shader_busy(void);
}
static inline void acv_drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}
#include "acv_game_calls.h"
#endif

namespace acv {

/* ===========================================================================
 * Pure geometry & button-pulse logic (unit-tested standalone)
 * =========================================================================*/

namespace {
/* Locale-independent ASCII decimal parser (immune to LC_NUMERIC comma locales). */
bool parse_ascii_double(const char* s, double* out, const char** out_end)
{
    if (!s) return false;
    while (*s == ' ' || *s == '\t') ++s;
    const char* p = s;
    double val = 0.0;
    bool have_digits = false;
    while (*p >= '0' && *p <= '9') {
        val = val * 10.0 + static_cast<double>(*p - '0');
        have_digits = true;
        ++p;
    }
    if (*p == '.') {
        ++p;
        double frac = 0.1;
        while (*p >= '0' && *p <= '9') {
            val += static_cast<double>(*p - '0') * frac;
            frac *= 0.1;
            have_digits = true;
            ++p;
        }
    }
    if (!have_digits) return false;
    if (out) *out = val;
    if (out_end) *out_end = p;
    return true;
}
} // namespace

float parse_rsx_aspect(const char* spec)
{
    if (!spec || !spec[0]) return 0.0f;
    double a = 0.0;
    const char* end = nullptr;
    if (!parse_ascii_double(spec, &a, &end)) return 0.0f;
    if (end && (*end == ':' || *end == 'x' || *end == 'X' || *end == '/')) {
        double b = 0.0;
        if (parse_ascii_double(end + 1, &b, nullptr) && b > 0.0) {
            a = a / b;
        } else {
            a = 0.0;
        }
    }
    return (a >= 0.5 && a <= 8.0) ? static_cast<float>(a) : 0.0f;
}

bool compute_presentation_rect(unsigned win_w, unsigned win_h, float aspect_override,
                               PresentationRect* out_rect)
{
    if (!win_w || !win_h || !out_rect) return false;
    const float ww = static_cast<float>(win_w);
    const float wh = static_cast<float>(win_h);
    const float gh = 720.0f;
    const float gw = (aspect_override >= 0.5f && aspect_override <= 8.0f)
        ? (gh * aspect_override) : 1280.0f;
    const float k  = std::min(ww / gw, wh / gh);
    if (k <= 0.0f) return false;
    const float vw = std::floor(gw * k + 0.5f);
    const float vh = std::floor(gh * k + 0.5f);
    if (vw < 1.0f || vh < 1.0f) return false;
    out_rect->ox = std::floor((ww - vw) * 0.5f);
    out_rect->oy = std::floor((wh - vh) * 0.5f);
    out_rect->vw = vw;
    out_rect->vh = vh;
    return true;
}

bool compute_ui_presentation_rect(unsigned win_w, unsigned win_h, float aspect_override,
                                  PresentationRect* out_rect,
                                  bool ui_letterbox_active,
                                  bool ui_unstretch_active)
{
    if (!out_rect) return false;
    constexpr float kNative = 16.0f / 9.0f;
    const bool tall = ui_unstretch_active && aspect_override > 0.0f && aspect_override < kNative - 0.01f;
    const bool wide = ui_unstretch_active && aspect_override > kNative + 0.01f;
    if ((tall || wide) && ui_letterbox_active) {
        /* Whole-frame 16:9 letterbox (16:10) or pillarbox (21:9 / 32:9):
         * backend blit_to_window presents at native 16:9 (ar = 0). */
        return compute_presentation_rect(win_w, win_h, 0.0f, out_rect);
    }
    PresentationRect pr{};
    if (!compute_presentation_rect(win_w, win_h, aspect_override, &pr)) return false;
    if (tall) {
        /* Combat HUD squeeze on taller-than-16:9 displays: centered 16:9 sub-rect inside pr. */
        const float ui_vh = pr.vh * (aspect_override / kNative);
        pr.oy += (pr.vh - ui_vh) * 0.5f;
        pr.vh  = ui_vh;
    } else if (wide) {
        /* Combat HUD squeeze on wider-than-16:9 displays: centered 16:9 sub-rect inside pr. */
        const float ui_vw = pr.vw * (kNative / aspect_override);
        pr.ox += (pr.vw - ui_vw) * 0.5f;
        pr.vw  = ui_vw;
    }
    if (pr.vw < 1.0f || pr.vh < 1.0f) return false;
    *out_rect = pr;
    return true;
}

bool map_window_to_virtual_1280x720(float wx, float wy, unsigned win_w, unsigned win_h,
                                    float* out_vx, float* out_vy, float aspect_override,
                                    bool ui_letterbox_active, bool ui_unstretch_active)
{
    if (!out_vx || !out_vy) return false;
    PresentationRect pr{};
    if (!compute_ui_presentation_rect(win_w, win_h, aspect_override, &pr,
                                      ui_letterbox_active, ui_unstretch_active)) return false;
    const float vx = (wx - pr.ox) * (1280.0f / pr.vw);
    const float vy = (wy - pr.oy) * (720.0f / pr.vh);
    if (vx < 0.0f || vx > 1280.0f || vy < 0.0f || vy > 720.0f) return false;
    *out_vx = vx;
    *out_vy = vy;
    return true;
}

bool menu_letterbox_policy(bool menu_active, uint64_t menu_active_since_us,
                           uint64_t last_combat_us, uint64_t now_us)
{
    constexpr uint64_t kCombatGraceUs = 500000ull;
    /* Before entering combat (boot/logos, title, loading, FMV/3D cutscenes, Garage/Workshop):
     * always present at native 16:9 letterbox/pillarbox. */
    if (last_combat_us == 0u) return true;
    /* Combat HUD is actively ticking -> edge-to-edge 16:10 Vert+ / 21:9 / 32:9 Hor+. */
    if (now_us >= last_combat_us && (now_us - last_combat_us) <= kCombatGraceUs) return false;
    /* Dialog opened directly during live combat (pause menu, mission result): keep the frozen
     * edge-to-edge 3D combat scene underneath until that menu session ends. */
    if (menu_active && menu_active_since_us != 0u &&
        menu_active_since_us <= last_combat_us + kCombatGraceUs) {
        return false;
    }
    /* Everything outside live combat (FMV & real-time 3D cutscenes, briefings, debriefing,
     * World Menu, Garage, Workshop & View Mode, loading transitions) stays at native 16:9. */
    return true;
}

int hit_test_ui_widgets(const UiWidgetHit* items, int count, float vx, float vy)
{
    if (!items || count <= 0) return -1;
    if (vx < 0.0f || vx > 1280.0f || vy < 0.0f || vy > 720.0f) return -1;

    int   best_idx  = -1;
    float best_area = 1e30f;

    for (int i = 0; i < count; i++) {
        const UiWidgetHit& w = items[i];
        const float rw = w.right - w.left;
        const float rh = w.bottom - w.top;
        if (rw < 4.0f || rh < 4.0f) continue;
        /* Ignore full-screen backdrop containers that would swallow clicks. */
        if (rw > 1180.0f && rh > 640.0f) continue;
        if (vx < w.left || vx > w.right || vy < w.top || vy > w.bottom) continue;
        const float area = rw * rh;
        if (area < best_area) {
            best_area = area;
            best_idx  = i;
        }
    }
    return best_idx;
}

int compute_list_top_index(int cur, int vis, int total, int anchor_mode, int scroll_mode)
{
    if (total <= 0 || vis <= 0 || cur < 0 || cur >= total) return -1;
    if (scroll_mode == 2) {
        return (cur / vis) * vis;
    }
    int offset = 0;
    if (anchor_mode == 0) {
        offset = 0;
    } else if (anchor_mode == 1) {
        offset = -std::min(vis / 2, total / 2);
    } else if (anchor_mode == 2) {
        offset = -std::min(vis - 1, total - 1);
    } else {
        return 0;
    }
    int top = cur + offset;
    if (scroll_mode != 1) {
        const int max_top = std::max(0, total - vis);
        top = std::clamp(top, 0, max_top);
    }
    return top;
}

bool expand_list_cells(uint32_t dlg_va, uint32_t obj_va, int32_t id, bool obj_focused,
                       float sl, float st, float sr, float sb,
                       ListCtrlKind kind, const ListAxisInfo& x_in, const ListAxisInfo& y_axis,
                       int32_t total_items, std::vector<UiWidgetHit>& out,
                       bool is_hcarousel, bool view_locked)
{
    if (kind == ListCtrlKind::None) return false;

    ListAxisInfo x_axis = x_in;
    if (kind == ListCtrlKind::List1D) {
        x_axis = ListAxisInfo{0, 1, 1, 0, 0, 0};
    }

    if (x_axis.vis < 1 || x_axis.vis > 64 || y_axis.vis < 1 || y_axis.vis > 64) return false;
    if (x_axis.total < 1 || y_axis.total < 1) return false;
    if (x_axis.vis == 1 && y_axis.vis == 1 && x_axis.total == 1 && y_axis.total == 1) return false;
    if (x_axis.cur < 0 || x_axis.cur >= x_axis.total) return false;
    if (y_axis.cur < 0 || y_axis.cur >= y_axis.total) return false;

    const float cell_w = (sr - sl) / static_cast<float>(x_axis.vis);
    const float cell_h = (sb - st) / static_cast<float>(y_axis.vis);
    if (!std::isfinite(cell_w) || !std::isfinite(cell_h) || cell_w < 4.0f || cell_h < 4.0f) {
        return false;
    }

    /* List2D::Draw (func_004A3178) lays out visible rows around axis.disp_cur (+0x08),
     * not axis.cur (+0x04), so use disp_cur when valid to match what is drawn on screen. */
    const int draw_col = (x_axis.disp_cur >= 0 && x_axis.disp_cur < x_axis.total)
        ? x_axis.disp_cur : x_axis.cur;
    const int draw_row = (y_axis.disp_cur >= 0 && y_axis.disp_cur < y_axis.total)
        ? y_axis.disp_cur : y_axis.cur;
    const bool any_scrolling = x_axis.scrolling || y_axis.scrolling ||
                               (!view_locked && ((draw_col != x_axis.cur) || (draw_row != y_axis.cur)));

    const int top_col = compute_list_top_index(draw_col, x_axis.vis, x_axis.total,
                                               x_axis.anchor_mode, x_axis.scroll_mode);
    const int top_row = compute_list_top_index(draw_row, y_axis.vis, y_axis.total,
                                               y_axis.anchor_mode, y_axis.scroll_mode);
    if (x_axis.scroll_mode != 1 && top_col < 0) return false;
    if (y_axis.scroll_mode != 1 && top_row < 0) return false;

    const size_t before = out.size();
    for (int vr = 0; vr < y_axis.vis; vr++) {
        int item_row = top_row + vr;
        if (y_axis.scroll_mode == 1) {
            if (vr >= y_axis.total) continue;
            item_row = ((item_row % y_axis.total) + y_axis.total) % y_axis.total;
        } else {
            if (item_row < 0 || item_row >= y_axis.total) continue;
        }

        const int new_top_row = compute_list_top_index(item_row, y_axis.vis, y_axis.total,
                                                       y_axis.anchor_mode, y_axis.scroll_mode);

        for (int vc = 0; vc < x_axis.vis; vc++) {
            int item_col = top_col + vc;
            if (x_axis.scroll_mode == 1) {
                if (vc >= x_axis.total) continue;
                item_col = ((item_col % x_axis.total) + x_axis.total) % x_axis.total;
            } else {
                if (item_col < 0 || item_col >= x_axis.total) continue;
            }

            if (kind == ListCtrlKind::List2D && total_items > 0) {
                const int64_t linear = static_cast<int64_t>(item_row) * x_axis.total + item_col;
                if (linear >= total_items) continue;
            }

            const float cl = sl + static_cast<float>(vc) * cell_w;
            const float ct = st + static_cast<float>(vr) * cell_h;
            const float cr = cl + cell_w;
            const float cb = ct + cell_h;
            if (cr <= 0.0f || cl >= 1280.0f || cb <= 0.0f || ct >= 720.0f) continue;

            const int new_top_col = compute_list_top_index(item_col, x_axis.vis, x_axis.total,
                                                           x_axis.anchor_mode, x_axis.scroll_mode);

            UiWidgetHit h{};
            h.dlg_va      = dlg_va;
            h.obj_va      = obj_va;
            h.id          = id;
            h.left        = cl;
            h.top         = ct;
            h.right       = cr;
            h.bottom      = cb;
            h.focused     = obj_focused && (item_col == x_axis.cur) && (item_row == y_axis.cur);
            h.list_kind   = kind;
            h.cell_col    = item_col;
            h.cell_row    = item_row;
            h.vis_col        = vc;
            h.vis_row        = vr;
            h.shifts_view    = (new_top_col != top_col) || (new_top_row != top_row);
            h.list_scrolling = any_scrolling;
            h.circular_x     = (x_axis.scroll_mode == 1);
            h.circular_y     = (y_axis.scroll_mode == 1);
            h.is_hcarousel   = is_hcarousel;
            out.push_back(h);
        }
    }
    return out.size() > before;
}

bool should_hover_select_list_cell(bool shifts_view, bool list_scrolling)
{
    return !shifts_view && !list_scrolling;
}

bool list_allows_direct_set_cur_policy(uint32_t obj_vt, bool has_scene_msg_map,
                                       bool msg_map_has_selchange)
{
    constexpr uint32_t kVtGridCtrlEx = 0x01B174E0u;
    if (obj_vt == kVtGridCtrlEx && has_scene_msg_map && !msg_map_has_selchange) {
        return false;
    }
    return true;
}

int step_list_disp_for_wheel(int cur_disp, int vis, int total,
                             int anchor_mode, int scroll_mode, int delta_rows)
{
    if (total <= 0 || vis <= 0 || delta_rows == 0) return cur_disp;
    cur_disp = std::clamp(cur_disp, 0, total - 1);

    if (scroll_mode == 1) {
        if (total <= 1) return cur_disp;
        return ((cur_disp + delta_rows) % total + total) % total;
    }

    if (total <= vis) return cur_disp;

    const int cur_top = compute_list_top_index(cur_disp, vis, total, anchor_mode, scroll_mode);
    if (cur_top < 0) return cur_disp;

    if (scroll_mode == 2) {
        const int max_page_top = ((total - 1) / vis) * vis;
        const int step_pages   = (delta_rows > 0) ? 1 : -1;
        return std::clamp(cur_top + step_pages * vis, 0, max_page_top);
    }

    const int max_top    = std::max(0, total - vis);
    const int target_top = std::clamp(cur_top + delta_rows, 0, max_top);
    if (target_top == cur_top) return cur_disp;

    int offset = 0;
    if (anchor_mode == 1) {
        offset = -std::min(vis / 2, total / 2);
    } else if (anchor_mode == 2) {
        offset = -std::min(vis - 1, total - 1);
    }
    return std::clamp(target_top - offset, 0, total - 1);
}

static bool adjust_axis_cursor_slot(const ListAxisInfo& ax, int* out_dslot)
{
    *out_dslot = 0;
    if (ax.total <= 0 || ax.vis <= 0 || ax.cur < 0 || ax.cur >= ax.total) return true;
    const int disp = (ax.disp_cur >= 0 && ax.disp_cur < ax.total) ? ax.disp_cur : ax.cur;
    if (disp == ax.cur) return true;

    const int top_cur  = compute_list_top_index(ax.cur, ax.vis, ax.total, ax.anchor_mode, ax.scroll_mode);
    const int top_disp = compute_list_top_index(disp, ax.vis, ax.total, ax.anchor_mode, ax.scroll_mode);
    if (ax.scroll_mode != 1 && (top_cur < 0 || top_disp < 0)) return true;

    const int slot_cur = ax.cur - top_cur;
    int slot_disp = 0;
    if (ax.scroll_mode == 1) {
        slot_disp = ((ax.cur - top_disp) % ax.total + ax.total) % ax.total;
        if (slot_disp >= ax.vis || slot_disp >= ax.total) return false;
    } else {
        slot_disp = ax.cur - top_disp;
        if (slot_disp < 0 || slot_disp >= ax.vis) return false;
    }
    *out_dslot = slot_disp - slot_cur;
    return true;
}

bool adjust_cursor_rect_for_disp_cur(float* l, float* t, float* r, float* b,
                                     const ListAxisInfo& x_axis, const ListAxisInfo& y_axis,
                                     bool is_2d)
{
    if (!l || !t || !r || !b) return false;
    if (!std::isfinite(*l) || !std::isfinite(*t) || !std::isfinite(*r) || !std::isfinite(*b)) {
        return false;
    }
    const float cw = *r - *l;
    const float ch = *b - *t;
    if (cw <= 0.0f && ch <= 0.0f) return false;

    int dx_slot = 0;
    int dy_slot = 0;
    const bool vis_x = !is_2d || adjust_axis_cursor_slot(x_axis, &dx_slot);
    const bool vis_y = adjust_axis_cursor_slot(y_axis, &dy_slot);
    if (!vis_x || !vis_y) {
        *l = *t = *r = *b = 0.0f;
        return false;
    }
    if (dx_slot != 0 && cw > 0.0f) {
        const float shift_x = static_cast<float>(dx_slot) * cw;
        *l += shift_x;
        *r += shift_x;
    }
    if (dy_slot != 0 && ch > 0.0f) {
        const float shift_y = static_cast<float>(dy_slot) * ch;
        *t += shift_y;
        *b += shift_y;
    }
    return true;
}

int compute_mission_map_cursor(float mouse_vx, float mouse_vy,
                               float area_l, float area_t, float area_r, float area_b,
                               const MissionMapNode* nodes, int node_count,
                               float snap_radius, float* out_x, float* out_y)
{
    if (!std::isfinite(area_l) || !std::isfinite(area_t) ||
        !std::isfinite(area_r) || !std::isfinite(area_b) ||
        area_r <= area_l + 4.0f || area_b <= area_t + 4.0f) {
        area_l = 0.0f;
        area_t = 0.0f;
        area_r = 1280.0f;
        area_b = 720.0f;
    }
    const float cx = std::clamp(std::isfinite(mouse_vx) ? mouse_vx : (area_l + area_r) * 0.5f,
                                area_l, area_r);
    const float cy = std::clamp(std::isfinite(mouse_vy) ? mouse_vy : (area_t + area_b) * 0.5f,
                                area_t, area_b);

    int   best_idx = -1;
    float best_d2  = (snap_radius > 0.0f && std::isfinite(snap_radius))
        ? (snap_radius * snap_radius) : 0.0f;

    if (nodes && node_count > 0 && best_d2 > 0.0f) {
        for (int i = 0; i < node_count; i++) {
            const MissionMapNode& n = nodes[i];
            if (n.mission_id < 0) continue;
            if (!std::isfinite(n.x) || !std::isfinite(n.y)) continue;
            if (n.x < 0.0f || n.x > 1280.0f || n.y < 0.0f || n.y > 720.0f) continue;
            const float dx = n.x - cx;
            const float dy = n.y - cy;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= best_d2) {
                best_d2  = d2;
                best_idx = i;
            }
        }
    }

    if (best_idx >= 0) {
        if (out_x) *out_x = std::clamp(nodes[best_idx].x, area_l, area_r);
        if (out_y) *out_y = std::clamp(nodes[best_idx].y, area_t, area_b);
    } else {
        if (out_x) *out_x = cx;
        if (out_y) *out_y = cy;
    }
    return best_idx;
}

unsigned choose_list_step_pad_bit(int cur_col, int cur_row,
                                  int target_col, int target_row,
                                  int total_cols, bool circular_x,
                                  int total_rows, bool circular_y)
{
    if (cur_row != target_row) {
        if (circular_y && total_rows > 1) {
            const int fwd = ((target_row - cur_row) % total_rows + total_rows) % total_rows;
            const int bwd = total_rows - fwd;
            return (fwd <= bwd) ? 0x0040u /* Down */ : 0x0010u /* Up */;
        }
        return (target_row > cur_row) ? 0x0040u /* Down */ : 0x0010u /* Up */;
    }
    if (cur_col != target_col) {
        if (circular_x && total_cols > 1) {
            const int fwd = ((target_col - cur_col) % total_cols + total_cols) % total_cols;
            const int bwd = total_cols - fwd;
            return (fwd <= bwd) ? 0x0020u /* Right */ : 0x0080u /* Left */;
        }
        return (target_col > cur_col) ? 0x0020u /* Right */ : 0x0080u /* Left */;
    }
    return 0u;
}

int32_t compute_slider_value(float vx, float track_l, float track_r, int32_t min_val, int32_t max_val)
{
    if (!std::isfinite(vx) || !std::isfinite(track_l) || !std::isfinite(track_r) ||
        track_r <= track_l + 0.5f || max_val <= min_val) {
        return min_val;
    }
    const float t = std::clamp((vx - track_l) / (track_r - track_l), 0.0f, 1.0f);
    const int64_t span = static_cast<int64_t>(max_val) - static_cast<int64_t>(min_val);
    const int64_t val = static_cast<int64_t>(min_val) +
                        static_cast<int64_t>(std::llround(static_cast<double>(t) * static_cast<double>(span)));
    return static_cast<int32_t>(std::clamp<int64_t>(val, min_val, max_val));
}

bool detect_lr_stepper_arrows(const UiSubRect* rects, int count, float row_h,
                              float* out_left_x, float* out_right_x)
{
    if (!rects || count < 2 || !std::isfinite(row_h) || row_h < 12.0f || row_h > 96.0f) {
        return false;
    }
    int   cands[24]{};
    int   ncand = 0;
    for (int i = 0; i < count && ncand < 24; i++) {
        const UiSubRect& r = rects[i];
        if (!std::isfinite(r.left) || !std::isfinite(r.top) ||
            !std::isfinite(r.right) || !std::isfinite(r.bottom)) {
            continue;
        }
        const float w  = r.right - r.left;
        const float h  = r.bottom - r.top;
        const float cy = 0.5f * (r.top + r.bottom);
        if (w >= 5.0f && w <= 16.0f && h >= 8.0f && h <= 20.0f &&
            cy >= row_h * 0.20f && cy <= row_h * 0.80f) {
            cands[ncand++] = i;
        }
    }
    if (ncand < 2) return false;

    float best_sep = 0.0f;
    float best_l   = 0.0f;
    float best_r   = 0.0f;
    for (int a = 0; a < ncand; a++) {
        const UiSubRect& ra = rects[cands[a]];
        const float wa  = ra.right - ra.left;
        const float cxa = 0.5f * (ra.left + ra.right);
        for (int b = a + 1; b < ncand; b++) {
            const UiSubRect& rb = rects[cands[b]];
            const float wb  = rb.right - rb.left;
            const float cxb = 0.5f * (rb.left + rb.right);
            if (std::fabs(ra.top - rb.top) > 3.0f ||
                std::fabs(ra.bottom - rb.bottom) > 3.0f ||
                std::fabs(wa - wb) > 2.5f) {
                continue;
            }
            const float sep = std::fabs(cxb - cxa);
            if (sep >= 60.0f && sep > best_sep) {
                best_sep = sep;
                best_l   = std::min(cxa, cxb);
                best_r   = std::max(cxa, cxb);
            }
        }
    }
    if (best_sep <= 0.0f) return false;
    if (out_left_x)  *out_left_x  = best_l;
    if (out_right_x) *out_right_x = best_r;
    return true;
}

unsigned choose_lr_stepper_pad_bit(float vx, float left_x, float right_x)
{
    if (!std::isfinite(vx) || !std::isfinite(left_x) || !std::isfinite(right_x) ||
        right_x <= left_x + 20.0f) {
        return 0u;
    }
    const float span = right_x - left_x;
    const float mid  = 0.5f * (left_x + right_x);
    if (vx < left_x - 24.0f) {
        /* Compact ON/OFF / Type toggles flip cleanly when clicking the label;
         * wide volume/brightness bars focus-only when clicking the label. */
        return (span >= 250.0f) ? 0u : 0x0020u /* Right */;
    }
    return (vx < mid) ? 0x0080u /* Left */ : 0x0020u /* Right */;
}

bool is_companion_strip_dialog(float dlg_w, float dlg_h)
{
    return std::isfinite(dlg_w) && std::isfinite(dlg_h) &&
           dlg_w > 0.0f && dlg_h > 0.0f && dlg_w < 600.0f && dlg_h < 60.0f;
}

void filter_contained_orphan_widgets(std::vector<UiWidgetHit>& out, size_t start_count,
                                     const std::vector<bool>& is_orphan_cand,
                                     const std::vector<bool>& has_subdlg)
{
    if (start_count >= out.size()) return;
    const size_t added = out.size() - start_count;
    if (added < 2 || is_orphan_cand.size() != added || has_subdlg.size() != added) return;

    /* Pass 1: compute drop mask against immutable input slice so compaction never alters comparisons. */
    std::vector<bool> drop_mask(added, false);
    for (size_t i = 0; i < added; i++) {
        if (!is_orphan_cand[i]) continue;
        const UiWidgetHit& inner = out[start_count + i];
        const float ia = (inner.right - inner.left) * (inner.bottom - inner.top);
        for (size_t j = 0; j < added; j++) {
            if (i == j || is_orphan_cand[j] || !has_subdlg[j]) continue;
            const UiWidgetHit& outer = out[start_count + j];
            if (outer.dlg_va != inner.dlg_va) continue;
            const float oa = (outer.right - outer.left) * (outer.bottom - outer.top);
            if (inner.left >= outer.left - 1.0f && inner.top >= outer.top - 1.0f &&
                inner.right <= outer.right + 1.0f && inner.bottom <= outer.bottom + 1.0f &&
                ia < oa) {
                drop_mask[i] = true;
                break;
            }
        }
    }

    /* Pass 2: compact surviving entries in order. */
    size_t write_idx = start_count;
    for (size_t i = 0; i < added; i++) {
        if (!drop_mask[i]) {
            if (write_idx != start_count + i) {
                out[write_idx] = out[start_count + i];
            }
            write_idx++;
        }
    }
    out.resize(write_idx);
}

void MenuPulseQueue::clear()
{
    head_ = 0;
    count_ = 0;
    cur_mask_ = 0;
    cur_hold_ = 0;
    cur_gap_ = 0;
}

bool MenuPulseQueue::enqueue(unsigned pad_mask, int hold_polls, int gap_polls)
{
    if (!pad_mask) return false;
    if (count_ >= kCapacity) return false;
    const int tail = (head_ + count_) % kCapacity;
    q_[tail].mask = pad_mask;
    q_[tail].hold = std::max(1, hold_polls);
    q_[tail].gap  = std::max(1, gap_polls);
    count_++;
    return true;
}

unsigned MenuPulseQueue::poll()
{
    if (cur_hold_ > 0) {
        cur_hold_--;
        return cur_mask_;
    }
    if (cur_gap_ > 0) {
        cur_gap_--;
        return 0u;
    }
    if (count_ > 0) {
        const Entry e = q_[head_];
        head_ = (head_ + 1) % kCapacity;
        count_--;
        cur_mask_ = e.mask;
        cur_hold_ = e.hold - 1;
        cur_gap_  = e.gap;
        return cur_mask_;
    }
    cur_mask_ = 0u;
    return 0u;
}

bool MenuPulseQueue::empty() const
{
    return count_ == 0 && cur_hold_ == 0 && cur_gap_ == 0;
}

/* ===========================================================================
 * Live guest DRB UI hook (Armored Core V BLUS30516 v01.03)
 * =========================================================================*/
#ifndef ACV_UI_MOUSE_UNIT_TEST

namespace {

/* Verified BLUS30516 v01.03 guest addresses & struct offsets:
 * - 0x01F433C0: AppMenuSystem* singleton (func_00227FB0)
 * - [AppMenuSystem + 0x3C]: CMenuManager* (func_0082C1D4, func_0022A1AC)
 * - [CMenuManager + 0x20..0x9C]: CMenuDialog* stack[32], [CMenuManager + 0xA0]: count
 * - [CMenuManager + 0x22C]: modal dialog override (when [CMenuManager + 0x216C] > 0)
 * - [CMenuManager + 0x21A8]: per-frame subobject calling virtual 0x011C6BC4 (func_00482228)
 * - [CMenuDialog + 0x18]: CMenuDlgObj** children, [+0x1C]: count, [+0x74]: focused obj
 * - CMenuDialog vtable[+0x30]: SetFocus(dlg, obj) (func_006560F8)
 * - [CMenuDlgObj + 0x04]: id, [+0x0C]: parent dlg, [+0x10]: CMenuShape*, [+0x14]: flags
 *   flags & 0x60000000 == 0x60000000 => visible/enabled && focusable (func_00494C0C)
 * - CMenuDlgObj vtable[+0x3C]: GetRect(float out[4], obj) (func_006597A0)
 */
constexpr uint32_t kAddrAppMenuSystemPtr = 0x01F433C0u;
constexpr uint32_t kAddrMgrTickFunc      = 0x011C6BC4u;
constexpr uint32_t kMgrSubObjOffset      = 0x21A8u;

constexpr unsigned kPadCross  = 0x4000u;
constexpr unsigned kPadCircle = 0x2000u;
constexpr unsigned kPadUp     = 0x0010u;
constexpr unsigned kPadRight  = 0x0020u;
constexpr unsigned kPadDown   = 0x0040u;
constexpr unsigned kPadLeft   = 0x0080u;

constexpr uint64_t kActiveTimeoutUs = 250000ull; /* 250 ms staleness guard */

uint64_t now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xD0000000u && (ea & 3u) == 0u;
}

inline bool valid_guest_out_rect_ptr(uint32_t ea)
{
    /* Covers both heap/static objects (< 0xD0000000) and PS3 thread stacks (0xD0001000..0xDFFFFFFF). */
    return ea >= 0x00010000u && ea <= (0xE0000000u - 16u) && (ea & 3u) == 0u;
}

inline bool valid_vtable_ptr(uint32_t vt)
{
    /* ELF .rodata vtable range in BLUS30516 v01.03 */
    return vt >= 0x01B00000u && vt < 0x01C10000u && (vt & 3u) == 0u;
}

inline bool valid_opd_ptr(uint32_t opd)
{
    return opd >= 0x01C00000u && opd < 0x01D20000u && (opd & 3u) == 0u;
}

inline float vm_read_f32(uint32_t ea)
{
    uint32_t bits = vm_read32(ea);
    float f = 0.0f;
    std::memcpy(&f, &bits, 4);
    return f;
}

void vm_write_f32(uint32_t ea, float f)
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, 4);
    vm_write32(ea, bits);
}

/* Snapshot of all volatile PPC64 + VMX registers around synthetic guest calls. */
struct PpuCallSave {
    uint64_t gpr[14];
    uint64_t lr;
    uint64_t ctr;
    uint32_t xer;
    uint32_t fpscr;
    uint8_t  crf[8];
    double   fpr[14];
    ppu_vr   vr[20];
};

void save_volatiles(const ppu_context* ctx, PpuCallSave* s)
{
    std::memcpy(s->gpr, ctx->gpr, sizeof(s->gpr));
    s->lr    = ctx->lr;
    s->ctr   = ctx->ctr;
    s->xer   = ctx->xer;
    s->fpscr = ctx->fpscr;
    std::memcpy(s->crf, ctx->crf, sizeof(s->crf));
    std::memcpy(s->fpr, ctx->fpr, sizeof(s->fpr));
    std::memcpy(s->vr,  ctx->vr,  sizeof(s->vr));
}

void restore_volatiles(ppu_context* ctx, const PpuCallSave& s)
{
    std::memcpy(ctx->gpr, s.gpr, sizeof(s.gpr));
    ctx->lr    = s.lr;
    ctx->ctr   = s.ctr;
    ctx->xer   = s.xer;
    ctx->fpscr = s.fpscr;
    std::memcpy(ctx->crf, s.crf, sizeof(s.crf));
    std::memcpy(ctx->fpr, s.fpr, sizeof(s.fpr));
    std::memcpy(ctx->vr,  s.vr,  sizeof(s.vr));
}

/* Re-entrancy guard so synthetic guest calls (GetRect/CanFocus/SetFocus) never recurse
 * into hooks. */
thread_local int s_ui_mouse_reentry = 0;

struct ReentryGuard {
    bool entered = false;
    ReentryGuard()
    {
        if (s_ui_mouse_reentry == 0) {
            s_ui_mouse_reentry = 1;
            entered = true;
        }
    }
    ~ReentryGuard()
    {
        if (entered) s_ui_mouse_reentry = 0;
    }
};

bool call_guest_can_focus(ppu_context* ctx, uint32_t obj_va)
{
    if (!valid_guest_ptr(obj_va)) return false;
    const uint32_t vt = vm_read32(obj_va);
    if (!valid_vtable_ptr(vt)) return false;
    const uint32_t opd = vm_read32(vt + 0x40u);
    if (!valid_opd_ptr(opd)) return false;
    const uint32_t fn = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (fn < 0x00010000u || fn >= 0x01B00000u) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    /* Drop below the 288-byte PPC64 red zone + linkage/parameter area. */
    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = obj_va;
    ctx->ctr    = fn;
    ctx->lr     = 0x00010000ull;
    ps3_indirect_call(ctx);
    acv_drain_trampoline(ctx);

    const int32_t ok = static_cast<int32_t>(ctx->gpr[3]);
    restore_volatiles(ctx, saved);
    return ok != 0;
}

uint32_t call_guest_get_subdialog(ppu_context* ctx, uint32_t obj_va)
{
    if (!valid_guest_ptr(obj_va)) return 0u;
    const uint32_t vt = vm_read32(obj_va);
    if (!valid_vtable_ptr(vt)) return 0u;
    const uint32_t opd = vm_read32(vt + 0x50u);
    if (!valid_opd_ptr(opd)) return 0u;
    const uint32_t fn = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (fn < 0x00010000u || fn >= 0x01B00000u) return 0u;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return 0u;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = obj_va;
    ctx->ctr    = fn;
    ctx->lr     = 0x00010000ull;
    ps3_indirect_call(ctx);
    acv_drain_trampoline(ctx);

    const uint32_t sub = static_cast<uint32_t>(ctx->gpr[3]);
    restore_volatiles(ctx, saved);
    return valid_guest_ptr(sub) ? sub : 0u;
}

bool call_guest_get_rect(ppu_context* ctx, uint32_t obj_va,
                         float* out_l, float* out_t, float* out_r, float* out_b)
{
    if (!valid_guest_ptr(obj_va)) return false;
    const uint32_t vt = vm_read32(obj_va);
    if (!valid_vtable_ptr(vt)) return false;
    const uint32_t opd = vm_read32(vt + 0x3Cu);
    if (!valid_opd_ptr(opd)) return false;
    const uint32_t fn = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (fn < 0x00010000u || fn >= 0x01B00000u) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp  = (old_sp - 0x140ull) & ~0xFull;
    const uint32_t rect_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, old_sp);
    vm_write32(rect_ea + 0u, 0u);
    vm_write32(rect_ea + 4u, 0u);
    vm_write32(rect_ea + 8u, 0u);
    vm_write32(rect_ea + 12u, 0u);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = rect_ea;
    ctx->gpr[4] = obj_va;
    ctx->ctr    = fn;
    ctx->lr     = 0x00010000ull; /* sentinel LR; callee returns directly in C++ */
    ps3_indirect_call(ctx);
    acv_drain_trampoline(ctx);

    const float l = vm_read_f32(rect_ea + 0u);
    const float t = vm_read_f32(rect_ea + 4u);
    const float r = vm_read_f32(rect_ea + 8u);
    const float b = vm_read_f32(rect_ea + 12u);

    restore_volatiles(ctx, saved);

    if (!std::isfinite(l) || !std::isfinite(t) || !std::isfinite(r) || !std::isfinite(b)) {
        return false;
    }
    *out_l = l;
    *out_t = t;
    *out_r = r;
    *out_b = b;
    return true;
}

bool call_guest_set_focus(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va)
{
    if (!valid_guest_ptr(dlg_va) || !valid_guest_ptr(obj_va)) return false;
    const uint32_t vt = vm_read32(dlg_va);
    if (!valid_vtable_ptr(vt)) return false;
    const uint32_t opd = vm_read32(vt + 0x30u);
    if (!valid_opd_ptr(opd)) return false;
    const uint32_t fn = vm_read32(opd);
    const uint32_t toc = vm_read32(opd + 4u);
    if (fn < 0x00010000u || fn >= 0x01B00000u) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = dlg_va;
    ctx->gpr[4] = obj_va;
    ctx->ctr    = fn;
    ctx->lr     = 0x00010000ull;
    ps3_indirect_call(ctx);
    acv_drain_trampoline(ctx);

    const int32_t ok = static_cast<int32_t>(ctx->gpr[3]);
    restore_volatiles(ctx, saved);
    return ok != 0;
}

bool call_guest_slider_set_pos(ppu_context* ctx, uint32_t obj_va, int32_t new_pos)
{
    if (!valid_guest_ptr(obj_va)) return false;
    const uint32_t vt = vm_read32(obj_va);
    if (vt != 0x01B17918u) return false;
    const int32_t min_v = static_cast<int32_t>(vm_read32(obj_va + 0x34u));
    const int32_t max_v = static_cast<int32_t>(vm_read32(obj_va + 0x38u));
    const int32_t cur_v = static_cast<int32_t>(vm_read32(obj_va + 0x3Cu));
    if (max_v <= min_v) return false;
    const int32_t target = std::clamp(new_pos, min_v, max_v);
    if (target == cur_v) return true;

    const uint32_t opd18 = vm_read32(vt + 0x18u);
    if (!valid_opd_ptr(opd18)) return false;
    const uint32_t toc = vm_read32(opd18 + 4u);
    if (toc < 0x01C00000u || toc >= 0x02000000u) return false;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = obj_va;
    ctx->gpr[4] = static_cast<int64_t>(target);
    ctx->lr     = 0x00010000ull;
    func_004987A0(ctx);
    acv_drain_trampoline(ctx);

    restore_volatiles(ctx, saved);
    return static_cast<int32_t>(vm_read32(obj_va + 0x3Cu)) == target;
}

constexpr uint32_t kVtWorldMissionMapDialog = 0x01B1ED98u;
constexpr uint32_t kVtGridCtrlEx            = 0x01B174E0u;
constexpr uint32_t kVtSceneScriptMessageMap = 0x01B37490u;
constexpr uint32_t kFnList2DGetCursorRect   = 0x0049F978u;
constexpr uint32_t kFnList1DGetCursorRect   = 0x0049FC78u;

bool list_allows_direct_set_cur(uint32_t dlg_va, uint32_t obj_va)
{
    if (!valid_guest_ptr(obj_va)) return false;
    const uint32_t ovt = vm_read32(obj_va);
    if (ovt != kVtGridCtrlEx) {
        return list_allows_direct_set_cur_policy(ovt, false, false);
    }
    const uint32_t parent_dlg = dlg_va ? dlg_va : vm_read32(obj_va + 0x0Cu);
    if (!valid_guest_ptr(parent_dlg)) return true;
    const uint32_t scene_va = vm_read32(parent_dlg + 0x164u);
    if (!valid_guest_ptr(scene_va)) return true;
    const uint32_t msg_map = vm_read32(scene_va + 0x38u);
    if (!valid_guest_ptr(msg_map) || vm_read32(msg_map) != kVtSceneScriptMessageMap) {
        return true;
    }
    const uint32_t begin = vm_read32(msg_map + 0x18u);
    const uint32_t end   = vm_read32(msg_map + 0x1Cu);
    bool has_selchange = false;
    if (begin <= end && (end - begin) <= 512u * 0xC4u) {
        for (uint32_t p = begin; p + 0xC4u <= end; p += 0xC4u) {
            if (!valid_guest_ptr(p)) break;
            if (vm_read32(p + 0x00u) == 0u && vm_read32(p + 0x04u) == 0x0104u) {
                has_selchange = true;
                break;
            }
        }
    }
    return list_allows_direct_set_cur_policy(ovt, true, has_selchange);
}

ListCtrlKind detect_list_ctrl_kind(uint32_t obj_va)
{
    const uint32_t ovt = vm_read32(obj_va);
    if (!valid_vtable_ptr(ovt)) return ListCtrlKind::None;
    const uint32_t opd44 = vm_read32(ovt + 0x44u);
    if (!valid_opd_ptr(opd44)) return ListCtrlKind::None;
    const uint32_t fn44 = vm_read32(opd44);
    if (fn44 == kFnList2DGetCursorRect) return ListCtrlKind::List2D;
    if (fn44 == kFnList1DGetCursorRect) return ListCtrlKind::List1D;
    return ListCtrlKind::None;
}

void apply_guest_axis_disp_cur(uint32_t axis_va, int32_t disp_cur)
{
    const int32_t vis         = static_cast<int32_t>(vm_read32(axis_va + 0x0Cu));
    const int32_t total       = static_cast<int32_t>(vm_read32(axis_va + 0x10u));
    const int32_t anchor_mode = static_cast<int32_t>(vm_read32(axis_va + 0x20u));
    const int32_t scroll_mode = static_cast<int32_t>(vm_read32(axis_va + 0x24u));
    if (total <= 0 || vis <= 0) return;
    disp_cur = std::clamp(disp_cur, 0, total - 1);
    const int32_t top = compute_list_top_index(disp_cur, vis, total, anchor_mode, scroll_mode);
    vm_write32(axis_va + 0x08u, static_cast<uint32_t>(disp_cur));
    if (scroll_mode == 1 || top >= 0) {
        vm_write32(axis_va + 0x14u, static_cast<uint32_t>(top));
    }
    vm_write32(axis_va + 0x18u, 0u); /* scroll_anim_dir = 0.0f */
    vm_write32(axis_va + 0x1Cu, 0u); /* scroll_anim_timer = 0.0f */
}

void apply_guest_list_disp_cur(uint32_t obj_va, ListCtrlKind kind, int32_t disp_x, int32_t disp_y)
{
    if (!valid_guest_ptr(obj_va)) return;
    if (kind == ListCtrlKind::List2D) {
        apply_guest_axis_disp_cur(obj_va + 0x40u, disp_x);
        apply_guest_axis_disp_cur(obj_va + 0x68u, disp_y);
    } else if (kind == ListCtrlKind::List1D) {
        apply_guest_axis_disp_cur(obj_va + 0x30u, disp_y);
    }
}

void call_guest_notify_scrollbar(ppu_context* ctx, uint32_t obj_va,
                                 int32_t total, int32_t vis, int32_t top)
{
    if (!valid_guest_ptr(obj_va)) return;
    const uint32_t parent_dlg = vm_read32(obj_va + 0x0Cu);
    if (!valid_guest_ptr(parent_dlg)) return;
    const uint32_t pvt = vm_read32(parent_dlg);
    if (!valid_vtable_ptr(pvt)) return;
    const uint32_t opd0c = vm_read32(pvt + 0x0Cu);
    if (!valid_opd_ptr(opd0c)) return;
    const uint32_t fn  = vm_read32(opd0c);
    const uint32_t toc = vm_read32(opd0c + 4u);
    if (fn < 0x00010000u || fn >= 0x01B00000u) return;
    if (toc < 0x01C00000u || toc >= 0x02000000u) return;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    const uint32_t msg_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, old_sp);
    vm_write32(msg_ea + 0u,  0u);
    vm_write32(msg_ea + 4u,  static_cast<uint32_t>(total));
    vm_write32(msg_ea + 8u,  static_cast<uint32_t>(vis));
    vm_write32(msg_ea + 12u, static_cast<uint32_t>(std::max<int32_t>(0, top)));

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = parent_dlg;
    ctx->gpr[4] = 0ull;
    ctx->gpr[5] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(0x80090000u)));
    ctx->gpr[6] = msg_ea;
    ctx->gpr[7] = 0ull;
    ctx->ctr    = fn;
    ctx->lr     = 0x00010000ull;
    ps3_indirect_call(ctx);
    acv_drain_trampoline(ctx);

    restore_volatiles(ctx, saved);
}

bool call_guest_list_set_cur(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va,
                             ListCtrlKind kind, int32_t target_col, int32_t target_row)
{
    if (!valid_guest_ptr(obj_va)) return false;
    if (dlg_va != 0u && vm_read32(obj_va + 0x0Cu) != dlg_va) return false;
    if (detect_list_ctrl_kind(obj_va) != kind) return false;
    if (!list_allows_direct_set_cur(dlg_va, obj_va)) return false;

    const uint32_t vt = vm_read32(obj_va);
    if (!valid_vtable_ptr(vt)) return false;
    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;

    if (kind == ListCtrlKind::List1D) {
        const int32_t cur_r = static_cast<int32_t>(vm_read32(obj_va + 0x34u));
        const int32_t tot_r = static_cast<int32_t>(vm_read32(obj_va + 0x40u));
        if (tot_r <= 0 || target_row < 0 || target_row >= tot_r) return false;
        if (cur_r == target_row) return true;

        const uint32_t opd18 = vm_read32(vt + 0x18u);
        if (!valid_opd_ptr(opd18)) return false;
        const uint32_t toc = vm_read32(opd18 + 4u);
        if (toc < 0x01C00000u || toc >= 0x02000000u) return false;

        PpuCallSave saved{};
        save_volatiles(ctx, &saved);

        const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
        vm_write64(new_sp, old_sp);

        ctx->gpr[1] = new_sp;
        ctx->gpr[2] = toc;
        ctx->gpr[3] = obj_va;
        ctx->gpr[4] = static_cast<uint64_t>(static_cast<int64_t>(target_row));
        ctx->lr     = 0x00010000ull;
        func_004A0CD0(ctx);
        acv_drain_trampoline(ctx);

        restore_volatiles(ctx, saved);
        return static_cast<int32_t>(vm_read32(obj_va + 0x34u)) == target_row;
    }

    if (kind == ListCtrlKind::List2D) {
        const int32_t tot_c = static_cast<int32_t>(vm_read32(obj_va + 0x50u));
        const int32_t tot_r = static_cast<int32_t>(vm_read32(obj_va + 0x78u));
        const int32_t tot_i = static_cast<int32_t>(vm_read32(obj_va + 0x30u));
        if (tot_c <= 0 || tot_r <= 0) return false;
        if (target_col < 0 || target_col >= tot_c || target_row < 0 || target_row >= tot_r) return false;
        if (tot_i > 0 && static_cast<int64_t>(target_row) * tot_c + target_col >= tot_i) return false;

        const uint32_t opd5c = vm_read32(vt + 0x5Cu);
        if (!valid_opd_ptr(opd5c)) return false;
        const uint32_t fn5c = vm_read32(opd5c);
        const uint32_t toc  = vm_read32(opd5c + 4u);
        if (fn5c < 0x00010000u || fn5c >= 0x01B00000u) return false;
        if (toc < 0x01C00000u || toc >= 0x02000000u) return false;

        for (int attempt = 0; attempt < 24; attempt++) {
            const int32_t cur_c = static_cast<int32_t>(vm_read32(obj_va + 0x44u));
            const int32_t cur_r = static_cast<int32_t>(vm_read32(obj_va + 0x6Cu));
            if (cur_c == target_col && cur_r == target_row) return true;

            const int32_t dx = target_col - cur_c;
            const int32_t dy = target_row - cur_r;

            PpuCallSave saved{};
            save_volatiles(ctx, &saved);

            const uint64_t new_sp      = (old_sp - 0x160ull) & ~0xFull;
            const uint32_t out_xy_ea   = static_cast<uint32_t>(new_sp + 0x80ull);
            const uint32_t cur_xy_ea   = static_cast<uint32_t>(new_sp + 0x90ull);
            const uint32_t delta_xy_ea = static_cast<uint32_t>(new_sp + 0xA0ull);
            vm_write64(new_sp, old_sp);
            vm_write32(out_xy_ea + 0u,   0u);
            vm_write32(out_xy_ea + 4u,   0u);
            vm_write32(cur_xy_ea + 0u,   static_cast<uint32_t>(cur_c));
            vm_write32(cur_xy_ea + 4u,   static_cast<uint32_t>(cur_r));
            vm_write32(delta_xy_ea + 0u, static_cast<uint32_t>(dx));
            vm_write32(delta_xy_ea + 4u, static_cast<uint32_t>(dy));

            ctx->gpr[1] = new_sp;
            ctx->gpr[2] = toc;
            ctx->gpr[3] = out_xy_ea;
            ctx->gpr[4] = obj_va;
            ctx->gpr[5] = cur_xy_ea;
            ctx->gpr[6] = delta_xy_ea;
            ctx->ctr    = fn5c;
            ctx->lr     = 0x00010000ull;
            ps3_indirect_call(ctx);
            acv_drain_trampoline(ctx);

            restore_volatiles(ctx, saved);

            const int32_t new_c = static_cast<int32_t>(vm_read32(obj_va + 0x44u));
            const int32_t new_r = static_cast<int32_t>(vm_read32(obj_va + 0x6Cu));
            if (new_c == target_col && new_r == target_row) return true;
            if (new_c == cur_c && new_r == cur_r) return false;
        }
        return false;
    }

    return false;
}

struct UiMouseState {
    std::mutex mtx;

    std::atomic<bool>     enabled{true};
    std::atomic<bool>     menu_active{false};
    std::atomic<uint64_t> last_tick_us{0};
    std::atomic<uint64_t> last_widget_us{0};
    std::atomic<uint64_t> last_modal_us{0};

    unsigned win_w = 1280;
    unsigned win_h = 720;

    float    mouse_vx       = -1.0f;
    float    mouse_vy       = -1.0f;
    bool     mouse_valid    = false;
    uint64_t move_seq       = 0;
    uint64_t last_move_seq  = 0;

    float    lclick_vx      = -1.0f;
    float    lclick_vy      = -1.0f;
    uint64_t lclick_seq     = 0;
    uint64_t last_lclick_seq = 0;

    uint64_t rclick_seq     = 0;
    uint64_t last_rclick_seq = 0;

    int      wheel_pending  = 0;

    MenuPulseQueue pulses;
    unsigned       held_pad_bits   = 0;
    uint64_t       last_pulse_us   = 0;

    /* Closed-loop D-Pad stepper for ALL CMenuListCtrl dialogs (both Lua-scripted
     * Assembly/Shop/Paint and custom C++ subclasses like Workshop Cust., Emblem Settings,
     * AC Data, and Mission Select) plus companion horizontal carousels so custom highlight
     * bars, Lua previews, and dialog state stay 100% synchronized with native input. */
    struct LuaListNav {
        bool         active             = false;
        uint32_t     dlg_va             = 0;
        uint32_t     focus_dlg_va       = 0;
        uint32_t     obj_va             = 0;
        uint32_t     expected_focus_obj = 0;
        ListCtrlKind kind               = ListCtrlKind::None;
        int32_t      target_col         = 0;
        int32_t      target_row         = 0;
        bool         circular_x         = false;
        bool         circular_y         = false;
        bool         then_cross         = false;
        int          steps_left         = 0;
        int32_t      last_cur_col       = -1;
        int32_t      last_cur_row       = -1;
        int32_t      last_disp_col      = -1;
        int32_t      last_disp_row      = -1;
        int          stall_count        = 0;
    };
    LuaListNav nav{};

    /* In-flight left-click confirmation target (prevents wheel pulses or subsequent
     * mouse hover from moving focus to a different widget before Cross reaches ACV). */
    bool           confirm_active    = false;
    uint32_t       confirm_dlg       = 0;
    uint32_t       confirm_obj       = 0;

    /* Active real-time drag on a horizontal CMenuSliderCtrl (e.g. Paint RGB sliders). */
    bool           lbutton_held       = false;
    uint64_t       lbutton_up_seq     = 0;
    bool           slider_drag_active = false;
    uint32_t       slider_drag_dlg    = 0;
    uint32_t       slider_drag_obj    = 0;

    /* Decoupled mouse viewport anchors (disp_cur locks) for CMenuListCtrl / CMenuGridCtrl.
     * Lets hovering or scrolling a list preserve visual viewport position without scroll-fighting
     * while immediately dropping the lock if the user switches to keyboard/gamepad D-Pad. */
    struct ListViewLock {
        bool         active         = false;
        uint32_t     dlg_va         = 0;
        uint32_t     obj_va         = 0;
        ListCtrlKind kind           = ListCtrlKind::None;
        int32_t      disp_x         = 0;
        int32_t      disp_y         = 0;
        int32_t      expected_cur_x = 0;
        int32_t      expected_cur_y = 0;
        int32_t      total_x        = 0;
        int32_t      total_y        = 0;
        uint64_t     last_seen_us   = 0;
    };
    static constexpr int kMaxViewLocks = 16;
    ListViewLock view_locks[kMaxViewLocks]{};

    /* Active Mission Select tactical map (WorldMissionMapDialog, vt=0x01B1ED98). */
    std::atomic<uint64_t> last_mission_map_us{0};
    std::atomic<uint64_t> last_combat_us{0};     /* last CLockSightManager::Update (live 3D combat) */
    std::atomic<uint64_t> menu_since_us{0};      /* start of the current menu_active session, 0 = none */
    uint32_t              mission_map_dlg = 0;

    /* Snapshot for optional HUD debug/hover highlight + cached rects for click hit-testing */
    UiHoverOverlay           hover{};
    std::vector<UiWidgetHit> cached_widgets;

    /* Cross-thread arbitration & diagnostics (protected by mtx).
     * We NEVER dereference a pointer from a previous frame: last_active_dlg / owner_dlg
     * are only compared by value! */
    uint32_t last_active_dlg = 0;
    uint32_t owner_dlg       = 0;
    uint64_t owner_last_us   = 0;
    bool     owner_is_modal  = false;
    uint32_t last_trace_dlg  = 0;
    int      last_trace_cnt  = -1;
};

struct ThreadSweepState {
    uint32_t active_dlg_va  = 0;
    uint64_t sweep_start_us = 0;
    uint32_t prev_top_dlg   = 0;
    uint32_t cur_top_dlg    = 0;
    uint32_t seen_dlgs[64]{};
    int      seen_cnt       = 0;
};

thread_local ThreadSweepState t_sweep;

UiMouseState g_ui_mouse;

/* Keeps the 16:9 menu letterbox for taller-than-16:9 displays in step with the menu state
 * (see menu_letterbox_policy). ACV_MENU_LETTERBOX=0 leaves it to other callers. */
void update_menu_letterbox(uint64_t t_now)
{
    static int s_auto = -1;
    if (s_auto < 0) {
        const char* e = std::getenv("ACV_MENU_LETTERBOX");
        s_auto = (e && e[0] == '0') ? 0 : 1;
    }
    if (!s_auto) return;
    const bool active = g_ui_mouse.menu_active.load(std::memory_order_acquire);
    uint64_t since = g_ui_mouse.menu_since_us.load(std::memory_order_acquire);
    if (!active) {
        if (since != 0u) g_ui_mouse.menu_since_us.store(0u, std::memory_order_release);
        since = 0u;
    } else if (since == 0u) {
        since = t_now ? t_now : 1u;
        g_ui_mouse.menu_since_us.store(since, std::memory_order_release);
    }
    acv::camera_set_menu_letterbox(menu_letterbox_policy(
        active, since, g_ui_mouse.last_combat_us.load(std::memory_order_acquire), t_now));
}

void clear_all_view_locks_locked()
{
    for (int i = 0; i < UiMouseState::kMaxViewLocks; i++) {
        g_ui_mouse.view_locks[i] = UiMouseState::ListViewLock{};
    }
}

UiMouseState::ListViewLock* find_view_lock_locked(uint32_t obj_va)
{
    if (obj_va == 0u) return nullptr;
    for (int i = 0; i < UiMouseState::kMaxViewLocks; i++) {
        if (g_ui_mouse.view_locks[i].active && g_ui_mouse.view_locks[i].obj_va == obj_va) {
            return &g_ui_mouse.view_locks[i];
        }
    }
    return nullptr;
}

void set_view_lock_locked(uint32_t dlg_va, uint32_t obj_va, ListCtrlKind kind,
                          int32_t disp_x, int32_t disp_y,
                          int32_t expected_cur_x, int32_t expected_cur_y,
                          int32_t total_x, int32_t total_y, uint64_t t_now)
{
    UiMouseState::ListViewLock* slot = find_view_lock_locked(obj_va);
    if (!slot) {
        int oldest_idx = 0;
        for (int i = 0; i < UiMouseState::kMaxViewLocks; i++) {
            if (!g_ui_mouse.view_locks[i].active) {
                slot = &g_ui_mouse.view_locks[i];
                break;
            }
            if (g_ui_mouse.view_locks[i].last_seen_us < g_ui_mouse.view_locks[oldest_idx].last_seen_us) {
                oldest_idx = i;
            }
        }
        if (!slot) slot = &g_ui_mouse.view_locks[oldest_idx];
    }
    slot->active         = true;
    slot->dlg_va         = dlg_va;
    slot->obj_va         = obj_va;
    slot->kind           = kind;
    slot->disp_x         = disp_x;
    slot->disp_y         = disp_y;
    slot->expected_cur_x = expected_cur_x;
    slot->expected_cur_y = expected_cur_y;
    slot->total_x        = total_x;
    slot->total_y        = total_y;
    slot->last_seen_us   = t_now;
}

void prune_stale_view_locks_locked(uint64_t t_now)
{
    constexpr uint64_t kViewLockStaleUs = 250000ull;
    for (int i = 0; i < UiMouseState::kMaxViewLocks; i++) {
        auto& l = g_ui_mouse.view_locks[i];
        if (l.active && (t_now < l.last_seen_us || (t_now - l.last_seen_us) > kViewLockStaleUs)) {
            l = UiMouseState::ListViewLock{};
        }
    }
}

bool has_active_view_lock(uint32_t obj_va, int32_t* out_disp_x = nullptr, int32_t* out_disp_y = nullptr)
{
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    const auto* l = find_view_lock_locked(obj_va);
    if (!l) return false;
    if (out_disp_x) *out_disp_x = l->disp_x;
    if (out_disp_y) *out_disp_y = l->disp_y;
    return true;
}

void clear_pulses_locked()
{
    g_ui_mouse.pulses.clear();
    g_ui_mouse.held_pad_bits  = 0u;
    g_ui_mouse.last_pulse_us  = 0;
    g_ui_mouse.wheel_pending  = 0;
    g_ui_mouse.nav = UiMouseState::LuaListNav{};
    g_ui_mouse.confirm_active    = false;
    g_ui_mouse.confirm_dlg       = 0u;
    g_ui_mouse.confirm_obj       = 0u;
    g_ui_mouse.slider_drag_active = false;
    g_ui_mouse.slider_drag_dlg    = 0u;
    g_ui_mouse.slider_drag_obj    = 0u;
}

int trace_level()
{
    static int s_tr = -1;
    if (s_tr < 0) {
        const char* e = std::getenv("ACV_UI_MOUSE_TRACE");
        s_tr = (e && e[0]) ? std::atoi(e) : 0;
    }
    return s_tr;
}

bool trace_enabled()
{
    return trace_level() > 0;
}

struct DialogAffine {
    float tx = 0.0f;
    float ty = 0.0f;
    float sx = 1.0f;
    float sy = 1.0f;
};

constexpr uint32_t kVtMessageBoxDialog     = 0x01B1C8C0u;
constexpr uint32_t kVtOptionDialog         = 0x01B23B18u;
constexpr uint32_t kVtSliderCtrl           = 0x01B17918u;
constexpr uint32_t kVtSubDialogContainer   = 0x01B179E0u;
constexpr uint32_t kVtSubButton            = 0x01B17A48u;

ListAxisInfo read_guest_list_axis(uint32_t axis_va, bool has_view_lock = false)
{
    ListAxisInfo a{};
    a.cur         = static_cast<int32_t>(vm_read32(axis_va + 0x04u));
    a.disp_cur    = static_cast<int32_t>(vm_read32(axis_va + 0x08u));
    a.vis         = static_cast<int32_t>(vm_read32(axis_va + 0x0Cu));
    a.total       = static_cast<int32_t>(vm_read32(axis_va + 0x10u));
    a.top_cached  = static_cast<int32_t>(vm_read32(axis_va + 0x14u));
    const float anim = vm_read_f32(axis_va + 0x18u);
    a.anchor_mode = static_cast<int32_t>(vm_read32(axis_va + 0x20u));
    a.scroll_mode = static_cast<int32_t>(vm_read32(axis_va + 0x24u));
    a.scrolling   = (!has_view_lock && (a.disp_cur != a.cur)) ||
                    (std::isfinite(anim) && std::fabs(anim) > 0.001f);
    return a;
}

DialogAffine dialog_local_to_parent(uint32_t dlg_va)
{
    DialogAffine a{};
    const uint32_t vt = vm_read32(dlg_va);
    const float cl = vm_read_f32(dlg_va + 0x7Cu);
    const float ct = vm_read_f32(dlg_va + 0x80u);
    const float cr = vm_read_f32(dlg_va + 0x84u);
    const float cb = vm_read_f32(dlg_va + 0x88u);
    const float bl = vm_read_f32(dlg_va + 0x8Cu);
    const float bt = vm_read_f32(dlg_va + 0x90u);
    const float br = vm_read_f32(dlg_va + 0x94u);
    const float bb = vm_read_f32(dlg_va + 0x98u);
    if (!std::isfinite(cl) || !std::isfinite(ct) || !std::isfinite(cr) || !std::isfinite(cb) ||
        !std::isfinite(bl) || !std::isfinite(bt) || !std::isfinite(br) || !std::isfinite(bb)) {
        return a;
    }
    /* CMessageBoxDialog::Draw (func_00524FB0, vt=0x01B1C8C0) pushes a 4x4 translation
     * by (+cl, +ct) before delegating to CMenuDialog::Draw with local bounds (0,0,w,h). */
    if (vt == kVtMessageBoxDialog) {
        a.tx = cl;
        a.ty = ct;
        return a;
    }
    const float bw = br - bl;
    const float bh = bb - bt;
    const float cw = cr - cl;
    const float ch = cb - ct;
    if (bw > 0.5f && cw > 0.5f) a.sx = cw / bw;
    if (bh > 0.5f && ch > 0.5f) a.sy = ch / bh;
    a.tx = cl - bl * a.sx;
    a.ty = ct - bt * a.sy;
    return a;
}

DialogAffine compose_affine(const DialogAffine& parent, const DialogAffine& local)
{
    DialogAffine r{};
    r.sx = parent.sx * local.sx;
    r.sy = parent.sy * local.sy;
    r.tx = parent.tx + parent.sx * local.tx;
    r.ty = parent.ty + parent.sy * local.ty;
    return r;
}

bool inspect_subdlg_lr_stepper(ppu_context* ctx, uint32_t sub_dlg, const DialogAffine& parent_xf,
                               float row_h, float* out_left_x, float* out_right_x)
{
    if (!valid_guest_ptr(sub_dlg) || vm_read32(sub_dlg + 0x9Cu) == 0u) return false;
    if (vm_read32(sub_dlg + 0x74u) != 0u) return false; /* interactive sub-dialog, not stepper decoration */
    const uint32_t sc_ptr = vm_read32(sub_dlg + 0x18u);
    const int32_t  sc_cnt = static_cast<int32_t>(vm_read32(sub_dlg + 0x1Cu));
    if (sc_cnt < 2 || sc_cnt > 24 || !valid_guest_ptr(sc_ptr)) return false;

    UiSubRect rects[24]{};
    int n = 0;
    for (int32_t j = 0; j < sc_cnt && n < 24; j++) {
        const uint32_t co = vm_read32(sc_ptr + static_cast<uint32_t>(j) * 4u);
        if (!valid_guest_ptr(co)) continue;
        float rl = 0.0f, rt = 0.0f, rr = 0.0f, rb = 0.0f;
        if (!call_guest_get_rect(ctx, co, &rl, &rt, &rr, &rb)) continue;
        rects[n++] = UiSubRect{ rl, rt, rr, rb };
    }
    float local_l = 0.0f, local_r = 0.0f;
    if (!detect_lr_stepper_arrows(rects, n, row_h, &local_l, &local_r)) return false;
    const DialogAffine sxf = compose_affine(parent_xf, dialog_local_to_parent(sub_dlg));
    if (out_left_x)  *out_left_x  = sxf.tx + local_l * sxf.sx;
    if (out_right_x) *out_right_x = sxf.tx + local_r * sxf.sx;
    return true;
}

void collect_dialog_widgets_rec(ppu_context* ctx, uint32_t dlg_va, const DialogAffine& parent_xf,
                                int depth, std::vector<UiWidgetHit>& out)
{
    if (depth > 4 || !valid_guest_ptr(dlg_va)) return;
    const uint32_t vt = vm_read32(dlg_va);
    if (!valid_vtable_ptr(vt)) return;

    /* [dlg + 0x9C] == 0 means CMenuDialog::Draw skips this dialog (hidden). */
    if (vm_read32(dlg_va + 0x9Cu) == 0u) return;

    /* CMessageBoxDialog starts at (0,0) before its first Draw/layout pass centers it on screen;
     * skip that 1-frame pre-layout template rect so placeholder buttons never flash at (0,0). */
    if (vt == kVtMessageBoxDialog) {
        const float cl = vm_read_f32(dlg_va + 0x7Cu);
        const float ct = vm_read_f32(dlg_va + 0x80u);
        if (!std::isfinite(cl) || !std::isfinite(ct) || (cl == 0.0f && ct == 0.0f)) {
            return;
        }
    }

    const DialogAffine xf = compose_affine(parent_xf, dialog_local_to_parent(dlg_va));

    const uint32_t children_ptr = vm_read32(dlg_va + 0x18u);
    const int32_t  children_cnt = static_cast<int32_t>(vm_read32(dlg_va + 0x1Cu));
    if (children_cnt <= 0 || children_cnt > 512 || !valid_guest_ptr(children_ptr)) {
        return;
    }
    const uint32_t focused_obj = vm_read32(dlg_va + 0x74u);
    const size_t   start_count = out.size();

    /* Pass 1: collect direct focusable children of this dialog first. */
    std::vector<uint32_t> sub_dialogs;
    std::vector<bool>     direct_orphan_cand;
    std::vector<bool>     direct_has_subdlg;
    for (int32_t i = 0; i < children_cnt; i++) {
        const uint32_t obj_va = vm_read32(children_ptr + static_cast<uint32_t>(i) * 4u);
        if (!valid_guest_ptr(obj_va)) continue;
        if (vm_read32(obj_va + 0x0Cu) != dlg_va) continue;

        const uint32_t ovt     = vm_read32(obj_va);
        const uint32_t sub_dlg = call_guest_get_subdialog(ctx, obj_va);
        if (sub_dlg != 0u && sub_dlg != dlg_va) {
            sub_dialogs.push_back(sub_dlg);
        }

        /* Ask the object itself via vtable[+0x40] (CanFocus — same check SetFocus uses). */
        if (!call_guest_can_focus(ctx, obj_va)) continue;

        const int32_t obj_id     = static_cast<int32_t>(vm_read32(obj_va + 0x04u));
        const bool    is_focused = (obj_va == focused_obj);

        /* Composite sub-dialog containers (0x01B179E0, e.g. Paint RGB / Material / Palette tabs):
         * forward directly into the active visible tab's child controls instead of emitting one
         * opaque box (skipping inactive sibling tabs when another tab holds focus). */
        if (ovt == kVtSubDialogContainer && sub_dlg != 0u && sub_dlg != dlg_va) {
            if (is_focused || focused_obj == 0u) {
                const size_t before_sub = out.size();
                collect_dialog_widgets_rec(ctx, sub_dlg, xf, depth + 1, out);
                if (out.size() > before_sub) {
                    direct_orphan_cand.resize(out.size() - start_count, false);
                    direct_has_subdlg.resize(out.size() - start_count, false);
                    continue;
                }
            }
            continue;
        }

        /* Horizontal CMenuSliderCtrl (0x01B17918, e.g. Paint RGB / Material sliders): expose using
         * its full track rect at [obj+0x44..0x53]. Skip vertical scrollbars (ori != 0), sliders
         * inside CMessageBoxDialog popups, and decorative gauge bars (id == 0 && !is_focused, e.g.
         * Options Volume bars which are driven by their parent LR stepper row id=22000..22003). */
        if (ovt == kVtSliderCtrl) {
            if (vt == kVtMessageBoxDialog) continue;
            if (obj_id == 0 && !is_focused) continue;
            const uint32_t scfg = vm_read32(obj_va + 0x30u);
            if (!valid_guest_ptr(scfg) || vm_read32(scfg + 0x18u) != 0u) continue;
            const int32_t min_v = static_cast<int32_t>(vm_read32(obj_va + 0x34u));
            const int32_t max_v = static_cast<int32_t>(vm_read32(obj_va + 0x38u));
            if (max_v <= min_v) continue;
            const float tl = vm_read_f32(obj_va + 0x44u);
            const float tt = vm_read_f32(obj_va + 0x48u);
            const float tr = vm_read_f32(obj_va + 0x4Cu);
            const float tb = vm_read_f32(obj_va + 0x50u);
            if (!std::isfinite(tl) || !std::isfinite(tt) ||
                !std::isfinite(tr) || !std::isfinite(tb) || (tr - tl) < 16.0f) {
                continue;
            }
            const float stl = xf.tx + tl * xf.sx;
            const float stt = xf.ty + tt * xf.sy;
            const float str = xf.tx + tr * xf.sx;
            const float stb = xf.ty + tb * xf.sy;
            if (str <= 0.0f || stl >= 1280.0f || stb <= 0.0f || stt >= 720.0f) continue;
            const float pad_y = std::max(0.0f, (32.0f - (stb - stt)) * 0.5f);
            UiWidgetHit h{};
            h.dlg_va         = dlg_va;
            h.obj_va         = obj_va;
            h.id             = obj_id;
            h.left           = std::max(0.0f, stl - 8.0f);
            h.top            = std::max(0.0f, stt - pad_y);
            h.right          = std::min(1280.0f, str + 8.0f);
            h.bottom         = std::min(720.0f, stb + pad_y);
            h.focused        = is_focused;
            h.is_slider      = true;
            h.slider_min     = min_v;
            h.slider_max     = max_v;
            h.slider_track_l = stl;
            h.slider_track_r = str;
            out.push_back(h);
            direct_orphan_cand.push_back(false);
            direct_has_subdlg.push_back(false);
            continue;
        }

        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        if (!call_guest_get_rect(ctx, obj_va, &l, &t, &r, &b)) continue;

        /* Fallback to raw CMenuShape int16 bounds if GetRect returned zero (e.g. base shape). */
        if ((r - l) < 1.0f || (b - t) < 1.0f) {
            const uint32_t shape = vm_read32(obj_va + 0x10u);
            if (valid_guest_ptr(shape)) {
                l = static_cast<float>(static_cast<int16_t>(vm_read16(shape + 0x04u)));
                t = static_cast<float>(static_cast<int16_t>(vm_read16(shape + 0x06u)));
                r = static_cast<float>(static_cast<int16_t>(vm_read16(shape + 0x08u)));
                b = static_cast<float>(static_cast<int16_t>(vm_read16(shape + 0x0Au)));
            }
        }

        /* Transform dialog-local rect to 1280x720 virtual screen coordinates. */
        const float sl = xf.tx + l * xf.sx;
        const float st = xf.ty + t * xf.sy;
        const float sr = xf.tx + r * xf.sx;
        const float sb = xf.ty + b * xf.sy;

        const float rw = sr - sl;
        const float rh = sb - st;
        if (rw < 4.0f || rh < 4.0f) continue;
        if (sr <= 0.0f || sl >= 1280.0f || sb <= 0.0f || st >= 720.0f) continue;
        if (rw > 1180.0f && rh > 640.0f) continue;

        /* Expand 2D and 1D CMenuListCtrl containers into individual clickable visible
         * cells matching ACV's exact GetCursorRect layout. */
        const ListCtrlKind list_kind = detect_list_ctrl_kind(obj_va);
        if (list_kind != ListCtrlKind::None) {
            ListAxisInfo x_axis{};
            ListAxisInfo y_axis{};
            int32_t total_items = 0;
            bool is_hcarousel = false;
            int32_t lock_dx = 0, lock_dy = 0;
            const bool view_locked = has_active_view_lock(obj_va, &lock_dx, &lock_dy);
            if (list_kind == ListCtrlKind::List2D) {
                x_axis      = read_guest_list_axis(obj_va + 0x40u, view_locked);
                y_axis      = read_guest_list_axis(obj_va + 0x68u, view_locked);
                if (view_locked) {
                    x_axis.disp_cur = std::clamp(lock_dx, 0, std::max<int32_t>(0, x_axis.total - 1));
                    y_axis.disp_cur = std::clamp(lock_dy, 0, std::max<int32_t>(0, y_axis.total - 1));
                }
                total_items = static_cast<int32_t>(vm_read32(obj_va + 0x30u));
                /* Companion unfocused circular horizontal bar (e.g. Assembly/Shop top part
                 * slot strip): do not steal focus from the active vertical parts list; clicks
                 * advance it cleanly via D-Pad Right pulses so ACV's dialog state stays synced. */
                is_hcarousel = (!is_focused && focused_obj != 0u &&
                                y_axis.total == 1 && x_axis.total > 1 && x_axis.vis > 1 &&
                                x_axis.scroll_mode == 1 && x_axis.anchor_mode == 0);
            } else {
                y_axis      = read_guest_list_axis(obj_va + 0x30u, view_locked);
                if (view_locked) {
                    y_axis.disp_cur = std::clamp(lock_dy, 0, std::max<int32_t>(0, y_axis.total - 1));
                }
                total_items = y_axis.total;
            }
            if (expand_list_cells(dlg_va, obj_va, obj_id, is_focused, sl, st, sr, sb,
                                  list_kind, x_axis, y_axis, total_items, out,
                                  is_hcarousel, view_locked)) {
                direct_orphan_cand.resize(out.size() - start_count, false);
                direct_has_subdlg.resize(out.size() - start_count, false);
                continue;
            }
        }

        UiWidgetHit h{};
        h.dlg_va  = dlg_va;
        h.obj_va  = obj_va;
        h.id      = obj_id;
        h.left    = sl;
        h.top     = st;
        h.right   = sr;
        h.bottom  = sb;
        h.focused = is_focused;
        if (ovt == kVtSubButton) {
            float alx = 0.0f, arx = 0.0f;
            if (sub_dlg != 0u && sub_dlg != dlg_va &&
                inspect_subdlg_lr_stepper(ctx, sub_dlg, xf, rh, &alx, &arx)) {
                h.is_lr_stepper = true;
                h.lr_left_x     = alx;
                h.lr_right_x    = arx;
            } else if (vt == kVtOptionDialog && sub_dlg == 0u &&
                       rw >= 900.0f && rh >= 24.0f && rh <= 42.0f) {
                /* Screen Settings (Brightness / Gauge Shading / HUD Coloring) uses identical
                 * 1077x33 bar geometry with arrow graphics rendered by a sibling layer. */
                h.is_lr_stepper = true;
                h.lr_left_x     = sl + 488.0f * xf.sx;
                h.lr_right_x    = sl + 963.0f * xf.sx;
            }
        }
        const bool has_sd      = (sub_dlg != 0u && sub_dlg != dlg_va);
        const bool orphan_cand = (ovt == kVtSubButton && !has_sd && !is_focused);
        out.push_back(h);
        direct_orphan_cand.push_back(orphan_cand);
        direct_has_subdlg.push_back(has_sd);
    }

    /* Filter unlinked decorative labels that sit strictly inside a real sub_dlg-backed button
     * of the same dialog (e.g. Paint Coloring's orphan id=1008 inside Pattern button id=8121). */
    filter_contained_orphan_widgets(out, start_count, direct_orphan_cand, direct_has_subdlg);

    /* Pass 2: only descend into nested sub-dialogs when this dialog has no direct
     * focusable controls of its own (prevents popup body text boxes from stealing focus
     * from YES/NO buttons while still supporting container dialogs). */
    if (out.size() == start_count) {
        for (uint32_t sub_dlg : sub_dialogs) {
            collect_dialog_widgets_rec(ctx, sub_dlg, xf, depth + 1, out);
        }
    }
}

bool collect_dialog_widgets(ppu_context* ctx, uint32_t dlg_va, std::vector<UiWidgetHit>& out)
{
    out.clear();
    DialogAffine ident{};
    collect_dialog_widgets_rec(ctx, dlg_va, ident, 0, out);
    return !out.empty();
}

void process_active_dialog(ppu_context* ctx, uint32_t tag, uint32_t active_dlg,
                           const std::vector<UiWidgetHit>& widgets, bool is_modal = false)
{
    const uint64_t t_now = now_us();

    /* Global single-owner arbitration across PPU threads:
     * - Modal popups always take immediate ownership over scene dialogs.
     * - While a scene owner updated within the last 80 ms on another thread,
     *   a different dialog on a competing thread cannot steal focus or clear pulses.
     *   (Same-thread foreground submenus still win via t_sweep.prev_top_dlg.) */
    {
        constexpr uint64_t kOwnerHoldUs = 80000ull;
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        const bool owner_fresh = (g_ui_mouse.owner_dlg != 0u &&
                                  t_now >= g_ui_mouse.owner_last_us &&
                                  (t_now - g_ui_mouse.owner_last_us) < kOwnerHoldUs);
        if (!is_modal && owner_fresh && g_ui_mouse.owner_dlg != active_dlg) {
            if (g_ui_mouse.owner_is_modal || t_sweep.prev_top_dlg != active_dlg) {
                return;
            }
        }
        g_ui_mouse.owner_dlg      = active_dlg;
        g_ui_mouse.owner_last_us  = t_now;
        g_ui_mouse.owner_is_modal = is_modal;
    }

    g_ui_mouse.last_widget_us.store(t_now, std::memory_order_release);
    g_ui_mouse.last_tick_us.store(t_now, std::memory_order_release);
    g_ui_mouse.menu_active.store(true, std::memory_order_release);

    if (trace_enabled()) {
        bool do_log = false;
        {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            if (active_dlg != g_ui_mouse.last_trace_dlg ||
                static_cast<int>(widgets.size()) != g_ui_mouse.last_trace_cnt) {
                g_ui_mouse.last_trace_dlg = active_dlg;
                g_ui_mouse.last_trace_cnt = static_cast<int>(widgets.size());
                do_log = true;
            }
        }
        if (do_log) {
            const float cl = vm_read_f32(active_dlg + 0x7Cu);
            const float ct = vm_read_f32(active_dlg + 0x80u);
            const float cr = vm_read_f32(active_dlg + 0x84u);
            const float cb = vm_read_f32(active_dlg + 0x88u);
            const float bl = vm_read_f32(active_dlg + 0x8Cu);
            const float bt = vm_read_f32(active_dlg + 0x90u);
            const float br = vm_read_f32(active_dlg + 0x94u);
            const float bb = vm_read_f32(active_dlg + 0x98u);
            std::printf("[ACV-UiMouse] src=0x%08X dlg=0x%08X vt=0x%08X cur=(%.0f,%.0f)-(%.0f,%.0f) base=(%.0f,%.0f)-(%.0f,%.0f) widgets=%zu\n",
                        tag, active_dlg, vm_read32(active_dlg),
                        cl, ct, cr, cb, bl, bt, br, bb, widgets.size());
            for (size_t i = 0; i < std::min<size_t>(widgets.size(), 24); i++) {
                const auto& w = widgets[i];
                const uint32_t ovt = vm_read32(w.obj_va);
                if (w.list_kind != ListCtrlKind::None) {
                    const ListAxisInfo xa = (w.list_kind == ListCtrlKind::List2D)
                        ? read_guest_list_axis(w.obj_va + 0x40u)
                        : ListAxisInfo{};
                    const ListAxisInfo ya = read_guest_list_axis(
                        w.obj_va + (w.list_kind == ListCtrlKind::List2D ? 0x68u : 0x30u));
                    std::printf("  [%zu] dlg=0x%08X obj=0x%08X vt=0x%08X id=%d %s cell=(%d,%d) vis=(%d,%d) x=(cur=%d d=%d vis=%d tot=%d anc=%d scr=%d) y=(cur=%d d=%d vis=%d tot=%d anc=%d scr=%d) shift=%d rect=(%.0f,%.0f)-(%.0f,%.0f)%s\n",
                                i, w.dlg_va, w.obj_va, ovt, w.id,
                                w.list_kind == ListCtrlKind::List2D ? "L2D" : "L1D",
                                w.cell_col, w.cell_row, w.vis_col, w.vis_row,
                                xa.cur, xa.disp_cur, xa.vis, xa.total, xa.anchor_mode, xa.scroll_mode,
                                ya.cur, ya.disp_cur, ya.vis, ya.total, ya.anchor_mode, ya.scroll_mode,
                                w.shifts_view ? 1 : 0,
                                w.left, w.top, w.right, w.bottom,
                                w.focused ? " [FOCUS]" : "");
                } else if (w.is_slider) {
                    std::printf("  [%zu] dlg=0x%08X obj=0x%08X vt=0x%08X id=%d SLIDER([%d..%d] trk=%.0f..%.0f) rect=(%.0f,%.0f)-(%.0f,%.0f)%s\n",
                                i, w.dlg_va, w.obj_va, ovt, w.id, w.slider_min, w.slider_max,
                                w.slider_track_l, w.slider_track_r,
                                w.left, w.top, w.right, w.bottom, w.focused ? " [FOCUS]" : "");
                } else if (w.is_lr_stepper) {
                    std::printf("  [%zu] dlg=0x%08X obj=0x%08X vt=0x%08X id=%d LR(%.0f..%.0f) rect=(%.0f,%.0f)-(%.0f,%.0f)%s\n",
                                i, w.dlg_va, w.obj_va, ovt, w.id, w.lr_left_x, w.lr_right_x,
                                w.left, w.top, w.right, w.bottom, w.focused ? " [FOCUS]" : "");
                } else {
                    std::printf("  [%zu] dlg=0x%08X obj=0x%08X vt=0x%08X id=%d rect=(%.0f,%.0f)-(%.0f,%.0f)%s\n",
                                i, w.dlg_va, w.obj_va, ovt, w.id, w.left, w.top, w.right, w.bottom,
                                w.focused ? " [FOCUS]" : "");
                }
            }
            std::fflush(stdout);
        }
    }

    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.last_active_dlg = active_dlg;
        g_ui_mouse.hover.active    = false;
        g_ui_mouse.hover.has_hit   = false;
        g_ui_mouse.last_move_seq   = g_ui_mouse.move_seq;
        g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
        g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
        clear_pulses_locked();
        return;
    }

    /* Pull pending mouse events under lock, then perform PPU SetFocus outside lock. */
    float    mv_x = -1.0f, mv_y = -1.0f;
    bool     mv_valid = false;
    bool     did_move = false;
    bool     did_lclick = false;
    float    lc_x = -1.0f, lc_y = -1.0f;
    bool     did_rclick = false;
    int      wheel = 0;
    bool         confirm_in_flight   = false;
    bool         nav_click_in_flight = false;
    bool         slider_dragging     = false;
    uint64_t     click_up_seq        = 0;
    uint32_t     slider_drag_dlg     = 0u;
    uint32_t     slider_drag_obj     = 0u;
    uint32_t     confirm_dlg_va      = 0u;
    uint32_t     confirm_obj_va      = 0u;
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        const bool dialog_changed = (g_ui_mouse.last_active_dlg != 0u &&
                                     g_ui_mouse.last_active_dlg != active_dlg);
        g_ui_mouse.last_active_dlg = active_dlg;
        /* Drop any queued button/scroll pulses from a previous dialog so confirmations or
         * wheel ticks never leak into a newly opened screen or popup. */
        if (dialog_changed) {
            clear_pulses_locked();
            clear_all_view_locks_locked();
        }
        /* Expire confirm focus lock once the Cross pulse has finished draining. */
        if (g_ui_mouse.confirm_active &&
            g_ui_mouse.pulses.empty() && g_ui_mouse.held_pad_bits == 0u) {
            g_ui_mouse.confirm_active = false;
            g_ui_mouse.confirm_dlg    = 0u;
            g_ui_mouse.confirm_obj    = 0u;
        }
        confirm_in_flight   = g_ui_mouse.confirm_active;
        nav_click_in_flight = g_ui_mouse.nav.active && g_ui_mouse.nav.then_cross;
        slider_dragging     = g_ui_mouse.slider_drag_active && g_ui_mouse.lbutton_held;
        click_up_seq        = g_ui_mouse.lbutton_up_seq;
        slider_drag_dlg     = g_ui_mouse.slider_drag_dlg;
        slider_drag_obj     = g_ui_mouse.slider_drag_obj;
        confirm_dlg_va      = g_ui_mouse.confirm_dlg;
        confirm_obj_va      = g_ui_mouse.confirm_obj;

        mv_x     = g_ui_mouse.mouse_vx;
        mv_y     = g_ui_mouse.mouse_vy;
        mv_valid = g_ui_mouse.mouse_valid;
        if (g_ui_mouse.move_seq != g_ui_mouse.last_move_seq) {
            g_ui_mouse.last_move_seq = g_ui_mouse.move_seq;
            did_move = mv_valid;
        }
        if (g_ui_mouse.lclick_seq != g_ui_mouse.last_lclick_seq) {
            g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
            did_lclick = true;
            lc_x = g_ui_mouse.lclick_vx;
            lc_y = g_ui_mouse.lclick_vy;
        }
        if (g_ui_mouse.rclick_seq != g_ui_mouse.last_rclick_seq) {
            g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
            did_rclick = true;
        }
        wheel = g_ui_mouse.wheel_pending;
        g_ui_mouse.wheel_pending = 0;
    }

    const float qx = did_lclick ? lc_x : mv_x;
    const float qy = did_lclick ? lc_y : mv_y;
    const int hit_idx = (mv_valid || did_lclick)
        ? hit_test_ui_widgets(widgets.data(), static_cast<int>(widgets.size()), qx, qy)
        : -1;

    auto read_live_list_pos = [](uint32_t obj_va, ListCtrlKind kind,
                                 int32_t* out_col, int32_t* out_row,
                                 int32_t* out_tot_cols, int32_t* out_tot_rows,
                                 int32_t* out_disp_col, int32_t* out_disp_row) {
        if (kind == ListCtrlKind::List2D) {
            *out_col      = static_cast<int32_t>(vm_read32(obj_va + 0x44u));
            *out_disp_col = static_cast<int32_t>(vm_read32(obj_va + 0x48u));
            *out_tot_cols = static_cast<int32_t>(vm_read32(obj_va + 0x50u));
            *out_row      = static_cast<int32_t>(vm_read32(obj_va + 0x6Cu));
            *out_disp_row = static_cast<int32_t>(vm_read32(obj_va + 0x70u));
            *out_tot_rows = static_cast<int32_t>(vm_read32(obj_va + 0x78u));
        } else if (kind == ListCtrlKind::List1D) {
            *out_col      = 0;
            *out_disp_col = 0;
            *out_tot_cols = 1;
            *out_row      = static_cast<int32_t>(vm_read32(obj_va + 0x34u));
            *out_disp_row = static_cast<int32_t>(vm_read32(obj_va + 0x38u));
            *out_tot_rows = static_cast<int32_t>(vm_read32(obj_va + 0x40u));
        } else {
            *out_col = *out_row = *out_disp_col = *out_disp_row = 0;
            *out_tot_cols = *out_tot_rows = 1;
        }
    };

    uint32_t     clicked_dlg_va    = 0u;
    uint32_t     clicked_obj_va    = 0u;
    ListCtrlKind clicked_list_kind = ListCtrlKind::None;
    int32_t      clicked_col       = 0;
    int32_t      clicked_row       = 0;
    bool         start_nav         = false;
    bool         cancel_hover_nav  = false;
    UiMouseState::LuaListNav new_nav{};
    unsigned     direct_pad_bit    = 0u;
    bool         start_slider_drag = false;
    bool         stop_slider_drag  = false;
    bool         wheel_consumed    = false;
    bool         wheel_is_lr       = false;
    uint32_t     wheel_lr_dlg      = 0u;
    uint32_t     wheel_lr_obj      = 0u;

    if (did_lclick && hit_idx >= 0) {
        const UiWidgetHit& target = widgets[static_cast<size_t>(hit_idx)];
        clicked_dlg_va    = target.dlg_va ? target.dlg_va : active_dlg;
        clicked_obj_va    = target.obj_va;
        clicked_list_kind = target.list_kind;
        clicked_col       = target.cell_col;
        clicked_row       = target.cell_row;

        if (target.is_slider) {
            /* Direct horizontal CMenuSliderCtrl (e.g. Paint RGB): focus slider, jump to
             * clicked value immediately, and track live drag until LMB release. */
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            const int32_t val = compute_slider_value(
                lc_x, target.slider_track_l, target.slider_track_r,
                target.slider_min, target.slider_max);
            call_guest_slider_set_pos(ctx, clicked_obj_va, val);
            start_slider_drag = true;
        } else if (target.is_lr_stepper) {
            /* Options / Screen Settings < value/bar > row: focus row and send Left/Right. */
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            direct_pad_bit = choose_lr_stepper_pad_bit(lc_x, target.lr_left_x, target.lr_right_x);
        } else if (target.is_hcarousel) {
            /* Companion horizontal carousel (Assembly/Shop/Paint top strip): step ACV
             * via closed-loop D-Pad Right/Left pulses without stealing focus or sending Cross. */
            if (target.vis_col > 0) {
                start_nav                  = true;
                new_nav.active             = true;
                new_nav.dlg_va             = active_dlg;
                new_nav.focus_dlg_va       = active_dlg;
                new_nav.obj_va             = clicked_obj_va;
                new_nav.expected_focus_obj = vm_read32(active_dlg + 0x74u);
                new_nav.kind               = clicked_list_kind;
                new_nav.target_col         = clicked_col;
                new_nav.target_row         = clicked_row;
                new_nav.circular_x         = true;
                new_nav.circular_y         = false;
                new_nav.then_cross         = false;
                new_nav.steps_left         = std::clamp(target.vis_col + 2, 3, 10);
            }
        } else if (clicked_list_kind != ListCtrlKind::None) {
            /* Direct single-frame jump (func_004A0CD0 / vt[+0x5C]) preserving the current visual
             * viewport anchor so clicking any visible row confirms immediately with zero D-Pad
             * stepping delay. Falls back to closed-loop LuaListNav if a subclass rejects multi-step. */
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            int32_t cur_c = 0, cur_r = 0, tot_c = 1, tot_r = 1, disp_c = 0, disp_r = 0;
            read_live_list_pos(clicked_obj_va, clicked_list_kind,
                               &cur_c, &cur_r, &tot_c, &tot_r, &disp_c, &disp_r);
            int32_t anchor_c = disp_c;
            int32_t anchor_r = disp_r;
            has_active_view_lock(clicked_obj_va, &anchor_c, &anchor_r);
            if (cur_c == clicked_col && cur_r == clicked_row) {
                direct_pad_bit = kPadCross;
            } else if (call_guest_list_set_cur(ctx, clicked_dlg_va, clicked_obj_va,
                                               clicked_list_kind, clicked_col, clicked_row)) {
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    set_view_lock_locked(clicked_dlg_va, clicked_obj_va, clicked_list_kind,
                                         anchor_c, anchor_r, clicked_col, clicked_row,
                                         tot_c, tot_r, t_now);
                }
                apply_guest_list_disp_cur(clicked_obj_va, clicked_list_kind, anchor_c, anchor_r);
                direct_pad_bit = kPadCross;
            } else {
                start_nav                  = true;
                new_nav.active             = true;
                new_nav.dlg_va             = active_dlg;
                new_nav.focus_dlg_va       = clicked_dlg_va;
                new_nav.obj_va             = clicked_obj_va;
                new_nav.expected_focus_obj = clicked_obj_va;
                new_nav.kind               = clicked_list_kind;
                new_nav.target_col         = clicked_col;
                new_nav.target_row         = clicked_row;
                new_nav.circular_x         = target.circular_x;
                new_nav.circular_y         = target.circular_y;
                new_nav.then_cross         = true;
                new_nav.steps_left         = 24;
            }
        } else {
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            direct_pad_bit = kPadCross;
        }
    } else if (slider_dragging && !did_rclick) {
        bool found = false;
        for (const auto& w : widgets) {
            const uint32_t wdlg = w.dlg_va ? w.dlg_va : active_dlg;
            if (w.is_slider && wdlg == slider_drag_dlg && w.obj_va == slider_drag_obj) {
                found = true;
                /* Only update slider value on fresh pointer movement so wheel/keyboard nudges
                 * while LMB is stationary are never overwritten on subsequent frames. */
                if (did_move && mv_valid) {
                    if (vm_read32(wdlg + 0x74u) != w.obj_va) {
                        call_guest_set_focus(ctx, wdlg, w.obj_va);
                    }
                    const int32_t val = compute_slider_value(
                        mv_x, w.slider_track_l, w.slider_track_r, w.slider_min, w.slider_max);
                    call_guest_slider_set_pos(ctx, w.obj_va, val);
                }
                break;
            }
        }
        if (!found) stop_slider_drag = true;
    } else if (confirm_in_flight && !did_rclick) {
        /* While a left-click pulse is still pending for a widget on this dialog,
         * keep focus pinned to that exact target. */
        for (const auto& w : widgets) {
            const uint32_t wdlg = w.dlg_va ? w.dlg_va : active_dlg;
            if (wdlg == confirm_dlg_va && w.obj_va == confirm_obj_va) {
                if (vm_read32(confirm_dlg_va + 0x74u) != confirm_obj_va) {
                    call_guest_set_focus(ctx, confirm_dlg_va, confirm_obj_va);
                }
                break;
            }
        }
    } else if (did_move && hit_idx >= 0 && !nav_click_in_flight) {
        /* Move native ACV focus ONLY when the mouse actually moved on a widget,
         * so keyboard / D-Pad / controller navigation never fights a stationary mouse. */
        const UiWidgetHit& target = widgets[static_cast<size_t>(hit_idx)];
        if (!target.is_hcarousel) {
            const uint32_t target_dlg = target.dlg_va ? target.dlg_va : active_dlg;
            const uint32_t cur_focus  = vm_read32(target_dlg + 0x74u);
            if (cur_focus != target.obj_va) {
                call_guest_set_focus(ctx, target_dlg, target.obj_va);
                cancel_hover_nav = true;
            }
            /* Direct PC-style list hover: jump logical selection directly to the hovered cell
             * (firing native 0x104 callbacks for instant AC/stat/area previews) while locking the
             * visual viewport anchor (disp_cur) so rows never scroll out from under the cursor,
             * even on center-anchored or circular lists (Workshop, WorldAreaList, Assembly, Shop). */
            if (target.list_kind != ListCtrlKind::None) {
                int32_t cur_c = 0, cur_r = 0, tot_c = 1, tot_r = 1, disp_c = 0, disp_r = 0;
                read_live_list_pos(target.obj_va, target.list_kind,
                                   &cur_c, &cur_r, &tot_c, &tot_r, &disp_c, &disp_r);
                int32_t anchor_c = disp_c;
                int32_t anchor_r = disp_r;
                has_active_view_lock(target.obj_va, &anchor_c, &anchor_r);

                if (cur_c != target.cell_col || cur_r != target.cell_row) {
                    if (!target.list_scrolling &&
                        call_guest_list_set_cur(ctx, target_dlg, target.obj_va,
                                                target.list_kind, target.cell_col, target.cell_row)) {
                        {
                            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                            set_view_lock_locked(target_dlg, target.obj_va, target.list_kind,
                                                 anchor_c, anchor_r,
                                                 target.cell_col, target.cell_row,
                                                 tot_c, tot_r, t_now);
                        }
                        apply_guest_list_disp_cur(target.obj_va, target.list_kind, anchor_c, anchor_r);
                        cancel_hover_nav = true;
                    } else if (should_hover_select_list_cell(target.shifts_view, target.list_scrolling)) {
                        start_nav                  = true;
                        new_nav.active             = true;
                        new_nav.dlg_va             = active_dlg;
                        new_nav.focus_dlg_va       = target_dlg;
                        new_nav.obj_va             = target.obj_va;
                        new_nav.expected_focus_obj = target.obj_va;
                        new_nav.kind               = target.list_kind;
                        new_nav.target_col         = target.cell_col;
                        new_nav.target_row         = target.cell_row;
                        new_nav.circular_x         = target.circular_x;
                        new_nav.circular_y         = target.circular_y;
                        new_nav.then_cross         = false;
                        new_nav.steps_left         = 16;
                    } else {
                        cancel_hover_nav = true;
                    }
                } else {
                    cancel_hover_nav = true;
                }
            } else {
                cancel_hover_nav = true;
            }
        } else {
            cancel_hover_nav = true;
        }
    } else if (did_move && hit_idx < 0 && !nav_click_in_flight) {
        cancel_hover_nav = true;
    }

    /* Scroll wheel over a horizontal slider, < value > stepper, or CMenuListCtrl scrolls cleanly
     * without injecting synthetic D-Pad ticks that fight selection focus. */
    if (wheel != 0 && !did_rclick && !did_lclick && !confirm_in_flight && !nav_click_in_flight) {
        if (hit_idx >= 0) {
            const UiWidgetHit& target = widgets[static_cast<size_t>(hit_idx)];
            const uint32_t target_dlg = target.dlg_va ? target.dlg_va : active_dlg;
            if (target.is_slider) {
                if (vm_read32(target_dlg + 0x74u) != target.obj_va) {
                    call_guest_set_focus(ctx, target_dlg, target.obj_va);
                }
                const int32_t cur_v = static_cast<int32_t>(vm_read32(target.obj_va + 0x3Cu));
                const int32_t step  = std::max<int32_t>(1, (target.slider_max - target.slider_min) / 32);
                call_guest_slider_set_pos(ctx, target.obj_va, cur_v + wheel * step);
                wheel_consumed   = true;
                stop_slider_drag = true;
            } else if (target.is_lr_stepper) {
                if (vm_read32(target_dlg + 0x74u) != target.obj_va) {
                    call_guest_set_focus(ctx, target_dlg, target.obj_va);
                }
                wheel_is_lr  = true;
                wheel_lr_dlg = target_dlg;
                wheel_lr_obj = target.obj_va;
            }
        }

        if (!wheel_consumed && !wheel_is_lr) {
            /* Pick the hovered scrollable list if any, else fall back to a focused/visible
             * non-carousel list that actually has vertical scroll range. Lists with no
             * vertical scroll range never swallow the wheel. */
            auto list_can_scroll_v = [&](uint32_t obj_va, ListCtrlKind kind) -> bool {
                const uint32_t y_va = obj_va + (kind == ListCtrlKind::List2D ? 0x68u : 0x30u);
                const bool locked = has_active_view_lock(obj_va, nullptr, nullptr);
                const ListAxisInfo y_ax = read_guest_list_axis(y_va, locked);
                return (y_ax.total > y_ax.vis && y_ax.vis > 0) ||
                       (y_ax.scroll_mode == 1 && y_ax.total > 1);
            };
            uint32_t     scroll_dlg  = 0u;
            uint32_t     scroll_obj  = 0u;
            ListCtrlKind scroll_kind = ListCtrlKind::None;
            if (hit_idx >= 0) {
                const UiWidgetHit& hw = widgets[static_cast<size_t>(hit_idx)];
                if (hw.list_kind != ListCtrlKind::None && !hw.is_hcarousel &&
                    list_can_scroll_v(hw.obj_va, hw.list_kind)) {
                    scroll_dlg  = hw.dlg_va ? hw.dlg_va : active_dlg;
                    scroll_obj  = hw.obj_va;
                    scroll_kind = hw.list_kind;
                }
            }
            if (scroll_obj == 0u) {
                for (const auto& w : widgets) {
                    if (w.list_kind != ListCtrlKind::None && !w.is_hcarousel && w.focused &&
                        list_can_scroll_v(w.obj_va, w.list_kind)) {
                        scroll_dlg  = w.dlg_va ? w.dlg_va : active_dlg;
                        scroll_obj  = w.obj_va;
                        scroll_kind = w.list_kind;
                        break;
                    }
                }
            }
            if (scroll_obj == 0u) {
                for (const auto& w : widgets) {
                    if (w.list_kind != ListCtrlKind::None && !w.is_hcarousel &&
                        list_can_scroll_v(w.obj_va, w.list_kind)) {
                        scroll_dlg  = w.dlg_va ? w.dlg_va : active_dlg;
                        scroll_obj  = w.obj_va;
                        scroll_kind = w.list_kind;
                        break;
                    }
                }
            }
            if (scroll_obj != 0u && list_allows_direct_set_cur(scroll_dlg, scroll_obj)) {
                int32_t cur_c = 0, cur_r = 0, tot_c = 1, tot_r = 1, disp_c = 0, disp_r = 0;
                read_live_list_pos(scroll_obj, scroll_kind,
                                   &cur_c, &cur_r, &tot_c, &tot_r, &disp_c, &disp_r);
                int32_t anchor_c = disp_c;
                int32_t anchor_r = disp_r;
                const bool was_locked = has_active_view_lock(scroll_obj, &anchor_c, &anchor_r);
                const uint32_t y_va = scroll_obj + (scroll_kind == ListCtrlKind::List2D ? 0x68u : 0x30u);
                const ListAxisInfo y_ax = read_guest_list_axis(y_va, was_locked);
                const int32_t delta_rows = -std::clamp(wheel, -6, 6);
                const int32_t new_disp_r = step_list_disp_for_wheel(
                    anchor_r, y_ax.vis, y_ax.total, y_ax.anchor_mode, y_ax.scroll_mode, delta_rows);
                if (new_disp_r != anchor_r) {
                    {
                        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                        set_view_lock_locked(scroll_dlg, scroll_obj, scroll_kind,
                                             anchor_c, new_disp_r, cur_c, cur_r,
                                             tot_c, tot_r, t_now);
                    }
                    apply_guest_list_disp_cur(scroll_obj, scroll_kind, anchor_c, new_disp_r);
                    const int32_t new_top = compute_list_top_index(
                        new_disp_r, y_ax.vis, y_ax.total, y_ax.anchor_mode, y_ax.scroll_mode);
                    call_guest_notify_scrollbar(ctx, scroll_obj, y_ax.total, y_ax.vis, new_top);
                }
                wheel_consumed = true;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        /* Revalidate ownership after SetFocus in case a modal popup took ownership mid-call. */
        if (g_ui_mouse.owner_dlg != active_dlg) {
            return;
        }
        if (stop_slider_drag) {
            g_ui_mouse.slider_drag_active = false;
            g_ui_mouse.slider_drag_dlg    = 0u;
            g_ui_mouse.slider_drag_obj    = 0u;
        }
        g_ui_mouse.hover.active   = true;
        g_ui_mouse.hover.mouse_vx = mv_x;
        g_ui_mouse.hover.mouse_vy = mv_y;
        g_ui_mouse.cached_widgets = widgets;
        if (hit_idx >= 0) {
            const UiWidgetHit& hw = widgets[static_cast<size_t>(hit_idx)];
            g_ui_mouse.hover.has_hit = true;
            g_ui_mouse.hover.left    = std::clamp(hw.left, 0.0f, 1280.0f);
            g_ui_mouse.hover.top     = std::clamp(hw.top, 0.0f, 720.0f);
            g_ui_mouse.hover.right   = std::clamp(hw.right, 0.0f, 1280.0f);
            g_ui_mouse.hover.bottom  = std::clamp(hw.bottom, 0.0f, 720.0f);
        } else {
            g_ui_mouse.hover.has_hit = false;
        }

        if (did_rclick) {
            /* Cancel any queued wheel/nav/confirm pulses so Back fires immediately. */
            clear_pulses_locked();
            g_ui_mouse.pulses.enqueue(kPadCircle, 2, 2);
        } else if (did_lclick && hit_idx >= 0) {
            if (start_slider_drag) {
                clear_pulses_locked();
                /* Only arm continuous drag if LMB is still physically held since this click
                 * (prevents down+up within a single frame from starting a stuck drag). */
                if (g_ui_mouse.lbutton_held && g_ui_mouse.lbutton_up_seq == click_up_seq) {
                    g_ui_mouse.slider_drag_active = true;
                    g_ui_mouse.slider_drag_dlg    = clicked_dlg_va;
                    g_ui_mouse.slider_drag_obj    = clicked_obj_va;
                }
            } else if (direct_pad_bit != 0u) {
                clear_pulses_locked();
                g_ui_mouse.confirm_active = true;
                g_ui_mouse.confirm_dlg    = clicked_dlg_va;
                g_ui_mouse.confirm_obj    = clicked_obj_va;
                g_ui_mouse.pulses.enqueue(direct_pad_bit, 2, 2);
            } else if (start_nav) {
                /* Keep any in-flight step pulse if already walking the same list; else flush. */
                if (!g_ui_mouse.nav.active || g_ui_mouse.nav.obj_va != new_nav.obj_va) {
                    clear_pulses_locked();
                }
                g_ui_mouse.nav = new_nav;
            }
        } else if (wheel != 0 && !wheel_consumed && !g_ui_mouse.confirm_active &&
                   !(g_ui_mouse.nav.active && g_ui_mouse.nav.then_cross)) {
            if (g_ui_mouse.nav.active || wheel_is_lr) {
                clear_pulses_locked();
            }
            if (wheel_is_lr) {
                /* Pin focus to the scrolled Options row until all LR pulses drain so moving
                 * the mouse onto another row mid-scroll never edits the wrong setting. */
                g_ui_mouse.confirm_active = true;
                g_ui_mouse.confirm_dlg    = wheel_lr_dlg;
                g_ui_mouse.confirm_obj    = wheel_lr_obj;
            }
            const int steps = std::min(4, std::abs(wheel));
            const unsigned bit = wheel_is_lr
                ? ((wheel > 0) ? kPadRight : kPadLeft)
                : ((wheel > 0) ? kPadUp : kPadDown);
            for (int s = 0; s < steps; s++) {
                g_ui_mouse.pulses.enqueue(bit, 2, 2);
            }
        } else if (start_nav && !g_ui_mouse.confirm_active &&
                   !(g_ui_mouse.nav.active && g_ui_mouse.nav.then_cross)) {
            /* Hover retarget on a non-shifting list: flush pulses if switching to a different
             * list; otherwise seamlessly update goal without dropping an in-flight step. */
            if (!g_ui_mouse.nav.active || g_ui_mouse.nav.obj_va != new_nav.obj_va) {
                if (cancel_hover_nav) clear_pulses_locked();
                g_ui_mouse.nav = new_nav;
            } else {
                g_ui_mouse.nav.target_col    = new_nav.target_col;
                g_ui_mouse.nav.target_row    = new_nav.target_row;
                g_ui_mouse.nav.circular_x    = new_nav.circular_x;
                g_ui_mouse.nav.circular_y    = new_nav.circular_y;
                g_ui_mouse.nav.steps_left    = new_nav.steps_left;
                g_ui_mouse.nav.last_cur_col  = -1;
                g_ui_mouse.nav.last_cur_row  = -1;
                g_ui_mouse.nav.last_disp_col = -1;
                g_ui_mouse.nav.last_disp_row = -1;
                g_ui_mouse.nav.stall_count   = 0;
            }
        } else if (cancel_hover_nav && g_ui_mouse.nav.active && !g_ui_mouse.nav.then_cross &&
                   !g_ui_mouse.confirm_active) {
            /* Focus moved onto another control while hover nav was in flight: cancel nav
             * and pending pulses immediately so no D-Pad ticks leak into the new widget. */
            clear_pulses_locked();
        }

        /* Service active closed-loop list navigation one verified pulse at a time. */
        if (g_ui_mouse.nav.active) {
            bool obj_alive       = false;
            bool focus_dlg_alive = (g_ui_mouse.nav.focus_dlg_va == active_dlg);
            for (const auto& w : widgets) {
                const uint32_t wdlg = w.dlg_va ? w.dlg_va : active_dlg;
                if (wdlg == g_ui_mouse.nav.focus_dlg_va) {
                    focus_dlg_alive = true;
                }
                if (w.obj_va == g_ui_mouse.nav.obj_va && w.list_kind == g_ui_mouse.nav.kind) {
                    obj_alive = true;
                }
            }
            const uint32_t cur_dlg_focus = focus_dlg_alive
                ? vm_read32(g_ui_mouse.nav.focus_dlg_va + 0x74u)
                : 0u;
            const bool focus_matches = focus_dlg_alive &&
                                       (g_ui_mouse.nav.expected_focus_obj == 0u ||
                                        cur_dlg_focus == g_ui_mouse.nav.expected_focus_obj);
            if (!obj_alive || g_ui_mouse.nav.dlg_va != active_dlg || !focus_matches) {
                clear_pulses_locked();
            } else if (g_ui_mouse.pulses.empty() && g_ui_mouse.held_pad_bits == 0u) {
                int32_t cur_c = 0, cur_r = 0, tot_c = 1, tot_r = 1, disp_c = 0, disp_r = 0;
                read_live_list_pos(g_ui_mouse.nav.obj_va, g_ui_mouse.nav.kind,
                                   &cur_c, &cur_r, &tot_c, &tot_r, &disp_c, &disp_r);
                const unsigned step_bit = choose_list_step_pad_bit(
                    cur_c, cur_r, g_ui_mouse.nav.target_col, g_ui_mouse.nav.target_row,
                    tot_c, g_ui_mouse.nav.circular_x, tot_r, g_ui_mouse.nav.circular_y);
                if (step_bit == 0u) {
                    const bool fire_cross = g_ui_mouse.nav.then_cross;
                    const uint32_t c_dlg  = g_ui_mouse.nav.focus_dlg_va;
                    const uint32_t c_obj  = g_ui_mouse.nav.obj_va;
                    g_ui_mouse.nav = UiMouseState::LuaListNav{};
                    if (fire_cross) {
                        g_ui_mouse.confirm_active = true;
                        g_ui_mouse.confirm_dlg    = c_dlg;
                        g_ui_mouse.confirm_obj    = c_obj;
                        g_ui_mouse.pulses.enqueue(kPadCross, 2, 2);
                    }
                } else {
                    if (g_ui_mouse.nav.last_cur_col == cur_c &&
                        g_ui_mouse.nav.last_cur_row == cur_r &&
                        g_ui_mouse.nav.last_disp_col == disp_c &&
                        g_ui_mouse.nav.last_disp_row == disp_r) {
                        g_ui_mouse.nav.stall_count++;
                    } else {
                        g_ui_mouse.nav.stall_count = 0;
                    }
                    if (g_ui_mouse.nav.steps_left <= 0 || g_ui_mouse.nav.stall_count >= 5) {
                        g_ui_mouse.nav = UiMouseState::LuaListNav{};
                    } else {
                        g_ui_mouse.nav.last_cur_col  = cur_c;
                        g_ui_mouse.nav.last_cur_row  = cur_r;
                        g_ui_mouse.nav.last_disp_col = disp_c;
                        g_ui_mouse.nav.last_disp_row = disp_r;
                        g_ui_mouse.nav.steps_left--;
                        g_ui_mouse.pulses.enqueue(step_bit, 2, 2);
                    }
                }
            }
        }
    }
}

bool stack_dialog_is_open(uint32_t stack_va, uint32_t dlg_va)
{
    int32_t tbl_cnt = static_cast<int32_t>(vm_read32(stack_va + 0x20Cu));
    if (tbl_cnt <= 0 || tbl_cnt > 32) return false;
    for (int32_t j = 0; j < tbl_cnt; j++) {
        const uint32_t entry = stack_va + 0x10Cu + static_cast<uint32_t>(j) * 8u;
        if (vm_read32(entry + 4u) == dlg_va) {
            return vm_read32(entry + 0u) == 1u;
        }
    }
    return false;
}

bool try_claim_stack(ppu_context* ctx, uint32_t stack_va)
{
    if (!valid_guest_ptr(stack_va)) return false;
    int32_t cnt = static_cast<int32_t>(vm_read32(stack_va + 0x84u));
    if (cnt <= 0) return false;
    if (cnt > 32) cnt = 32;

    std::vector<UiWidgetHit> widgets;
    for (int32_t i = cnt - 1; i >= 0; --i) {
        const uint32_t dlg_va = vm_read32(stack_va + 0x04u + static_cast<uint32_t>(i) * 4u);
        if (!valid_guest_ptr(dlg_va)) continue;
        if (!stack_dialog_is_open(stack_va, dlg_va)) continue;
        if (collect_dialog_widgets(ctx, dlg_va, widgets)) {
            process_active_dialog(ctx, stack_va, dlg_va, widgets, true);
            return true;
        }
    }
    return false;
}

void on_scene_dialog_seen(ppu_context* ctx, uint32_t dlg_va)
{
    if (!valid_guest_ptr(dlg_va)) return;

    /* Global modal popups (Yes/No, Save, Errors) handled by CMenuManager always have
     * priority over underlying scene dialogs. */
    const uint64_t t_now = now_us();
    const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
    if (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull) {
        return;
    }

    /* WorldMissionMapDialog is owned exclusively by process_mission_map_pre_update() while its
     * tactical cursor is active, so scene-dialog sweep must not overwrite its node cache or pulses. */
    if (vm_read32(dlg_va) == kVtWorldMissionMapDialog) {
        const uint64_t map_us = g_ui_mouse.last_mission_map_us.load(std::memory_order_acquire);
        if (map_us != 0u && t_now >= map_us && (t_now - map_us) < 120000ull) {
            return;
        }
    }

    /* Fast reject invisible dialogs. */
    if (vm_read32(dlg_va + 0x9Cu) == 0u) return;

    /* Track per-thread bottom-to-top frame sweeps: when a dialog address repeats after
     * >= 6 ms (next frame), promote the previous sweep's last interactive dialog to
     * top-most (prev_top_dlg) so foreground submenus cleanly own focus over background
     * scene panels. */
    constexpr uint64_t kMinSweepWrapUs  = 6000ull;
    constexpr uint64_t kStaleSweepUs    = 120000ull;
    if (t_sweep.seen_cnt > 0 &&
        (t_now < t_sweep.sweep_start_us || (t_now - t_sweep.sweep_start_us) >= kStaleSweepUs)) {
        t_sweep.prev_top_dlg   = 0u;
        t_sweep.cur_top_dlg    = 0u;
        t_sweep.seen_cnt       = 0;
        t_sweep.sweep_start_us = t_now;
    }

    bool already_seen = false;
    for (int i = 0; i < t_sweep.seen_cnt; i++) {
        if (t_sweep.seen_dlgs[i] == dlg_va) {
            already_seen = true;
            break;
        }
    }
    if (already_seen) {
        if (t_now >= t_sweep.sweep_start_us && (t_now - t_sweep.sweep_start_us) >= kMinSweepWrapUs) {
            if (t_sweep.cur_top_dlg != 0u) {
                t_sweep.prev_top_dlg = t_sweep.cur_top_dlg;
            } else {
                t_sweep.prev_top_dlg = 0u;
            }
            t_sweep.cur_top_dlg    = 0u;
            t_sweep.seen_cnt       = 0;
            t_sweep.sweep_start_us = t_now;
        } else {
            return;
        }
    }
    if (t_sweep.seen_cnt == 0) {
        t_sweep.sweep_start_us = t_now;
    }
    if (t_sweep.seen_cnt < 64) {
        t_sweep.seen_dlgs[t_sweep.seen_cnt++] = dlg_va;
    }

    /* Tiny decorative/companion strip dialogs (such as Paint button label sub-dialogs
     * 228x41 or Screen Settings' 6 HUD color swatches 462x27) must not steal sweep ownership
     * when nested inside an active parent dialog update or alongside another dialog. */
    const float dlg_w = vm_read_f32(dlg_va + 0x84u) - vm_read_f32(dlg_va + 0x7Cu);
    const float dlg_h = vm_read_f32(dlg_va + 0x88u) - vm_read_f32(dlg_va + 0x80u);
    if (is_companion_strip_dialog(dlg_w, dlg_h) &&
        (t_sweep.active_dlg_va != 0u ||
         (t_sweep.cur_top_dlg != 0u && t_sweep.cur_top_dlg != dlg_va))) {
        return;
    }

    std::vector<UiWidgetHit> widgets;
    if (!collect_dialog_widgets(ctx, dlg_va, widgets)) {
        return;
    }

    t_sweep.cur_top_dlg = dlg_va;
    g_ui_mouse.last_widget_us.store(t_now, std::memory_order_release);
    g_ui_mouse.last_tick_us.store(t_now, std::memory_order_release);
    g_ui_mouse.menu_active.store(true, std::memory_order_release);

    if (t_sweep.prev_top_dlg == 0u || dlg_va == t_sweep.prev_top_dlg) {
        process_active_dialog(ctx, 0x5CE1E000u, dlg_va, widgets);
    }
}

void on_menu_mgr_tick(ppu_context* ctx, uint32_t mgr_va)
{
    const uint64_t t_now = now_us();

    update_menu_letterbox(t_now);

    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        prune_stale_view_locks_locked(t_now);
    }

    /* Priority 1: modal override dialog at [mgr + 0x22C] when [mgr + 0x216C] > 0. */
    const int32_t modal_prio = static_cast<int32_t>(vm_read32(mgr_va + 0x216Cu));
    if (modal_prio > 0) {
        const uint32_t modal_dlg = vm_read32(mgr_va + 0x22Cu);
        std::vector<UiWidgetHit> widgets;
        if (collect_dialog_widgets(ctx, modal_dlg, widgets)) {
            g_ui_mouse.last_modal_us.store(t_now, std::memory_order_release);
            process_active_dialog(ctx, mgr_va + 0x22Cu, modal_dlg, widgets, true);
            return;
        }
    }

    /* Priority 2: global modal/popup stack at [mgr + 0x1C] (Yes/No, Save, Errors). */
    if (try_claim_stack(ctx, mgr_va + 0x1Cu)) {
        g_ui_mouse.last_modal_us.store(t_now, std::memory_order_release);
        return;
    }

    /* Expire menu_active using wall-clock grace (180 ms) since the last modal OR scene
     * dialog with focusable widgets updated on any PPU thread. */
    constexpr uint64_t kInactiveGraceUs = 180000ull;
    const uint64_t last_w = g_ui_mouse.last_widget_us.load(std::memory_order_acquire);
    if (last_w == 0u || t_now < last_w || (t_now - last_w) >= kInactiveGraceUs) {
        g_ui_mouse.menu_active.store(false, std::memory_order_release);
        bool do_log = false;
        {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            g_ui_mouse.last_active_dlg = 0u;
            g_ui_mouse.owner_dlg       = 0u;
            g_ui_mouse.owner_last_us   = 0u;
            g_ui_mouse.owner_is_modal  = false;
            g_ui_mouse.hover.active    = false;
            g_ui_mouse.hover.has_hit   = false;
            g_ui_mouse.cached_widgets.clear();
            g_ui_mouse.last_move_seq   = g_ui_mouse.move_seq;
            g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
            g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
            g_ui_mouse.lbutton_held    = false;
            g_ui_mouse.lbutton_up_seq++;
            g_ui_mouse.last_mission_map_us.store(0u, std::memory_order_release);
            g_ui_mouse.mission_map_dlg = 0u;
            clear_pulses_locked();
            clear_all_view_locks_locked();
            if (trace_enabled() && (g_ui_mouse.last_trace_dlg != 0u || g_ui_mouse.last_trace_cnt != 0)) {
                g_ui_mouse.last_trace_dlg = 0u;
                g_ui_mouse.last_trace_cnt = 0;
                do_log = true;
            }
        }
        if (do_log) {
            std::printf("[ACV-UiMouse] inactive (no open focusable menu)\n");
            std::fflush(stdout);
        }
    }
}

void acv_menu_mgr_tick_hook(ppu_context* ctx)
{
    const uint32_t arg_this = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg_mode = static_cast<uint32_t>(ctx->gpr[4]);

    /* Call original lifted method first so guest behavior is 100% preserved. */
    func_011C6BC4(ctx);
    acv_drain_trampoline(ctx);

    if (!vm_base || arg_mode != 0u) return;
    ReentryGuard guard;
    if (!guard.entered) return;

    const uint32_t app = vm_read32(kAddrAppMenuSystemPtr);
    if (!valid_guest_ptr(app)) return;
    const uint32_t mgr = vm_read32(app + 0x3Cu);
    if (!valid_guest_ptr(mgr)) return;
    if (arg_this != mgr + kMgrSubObjOffset) return;

    on_menu_mgr_tick(ctx, mgr);
}

void process_mission_map_pre_update(uint32_t dlg_va)
{
    if (!vm_base || !valid_guest_ptr(dlg_va)) return;
    if (vm_read32(dlg_va) != kVtWorldMissionMapDialog) return;

    const uint64_t t_now    = now_us();
    const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
    const bool modal_active = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);
    const bool visible      = (vm_read32(dlg_va + 0x9Cu) != 0u);
    const bool cur_enabled  = (vm_read32(dlg_va + 0x188u) != 0u);
    const bool cur_visible  = (vm_read32(dlg_va + 0x18Cu) != 0u);

    if (!visible || !cur_enabled || !cur_visible || modal_active) {
        if (g_ui_mouse.last_mission_map_us.load(std::memory_order_acquire) != 0u) {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            if (g_ui_mouse.mission_map_dlg == dlg_va) {
                g_ui_mouse.mission_map_dlg = 0u;
                g_ui_mouse.last_mission_map_us.store(0u, std::memory_order_release);
            }
        }
        return;
    }

    const float area_l = vm_read_f32(dlg_va + 0x178u);
    const float area_t = vm_read_f32(dlg_va + 0x17Cu);
    const float area_r = vm_read_f32(dlg_va + 0x180u);
    const float area_b = vm_read_f32(dlg_va + 0x184u);

    MissionMapNode nodes[160]{};
    int valid_nodes = 0;
    const int32_t raw_cnt       = static_cast<int32_t>(vm_read32(dlg_va + 0xE5Cu));
    const int32_t nodes_enabled = static_cast<int32_t>(vm_read32(dlg_va + 0xE60u));
    if (nodes_enabled != 0 && raw_cnt > 0 && raw_cnt <= 160) {
        for (int i = 0; i < raw_cnt; i++) {
            const uint32_t base = dlg_va + 0x45Cu + static_cast<uint32_t>(i) * 0x10u;
            const int32_t  mid  = static_cast<int32_t>(vm_read32(base + 0x00u));
            const float    nx   = vm_read_f32(base + 0x04u);
            const float    ny   = vm_read_f32(base + 0x08u);
            if (mid < 0 || !std::isfinite(nx) || !std::isfinite(ny)) continue;
            if (nx < 0.0f || nx > 1280.0f || ny < 0.0f || ny > 720.0f) continue;
            nodes[valid_nodes++] = MissionMapNode{ mid, nx, ny };
        }
    }

    g_ui_mouse.last_widget_us.store(t_now, std::memory_order_release);
    g_ui_mouse.last_tick_us.store(t_now, std::memory_order_release);
    g_ui_mouse.last_mission_map_us.store(t_now, std::memory_order_release);
    g_ui_mouse.menu_active.store(true, std::memory_order_release);

    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.mission_map_dlg = dlg_va;
        g_ui_mouse.last_move_seq   = g_ui_mouse.move_seq;
        g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
        g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
        clear_pulses_locked();
        return;
    }

    constexpr float kMapSnapRadiusPx = 24.0f;
    float    mv_x = -1.0f, mv_y = -1.0f;
    bool     mv_valid   = false;
    bool     did_move   = false;
    bool     did_lclick = false;
    float    lc_x = -1.0f, lc_y = -1.0f;
    bool     did_rclick = false;
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        const bool dialog_changed = (g_ui_mouse.last_active_dlg != 0u &&
                                     g_ui_mouse.last_active_dlg != dlg_va);
        g_ui_mouse.last_active_dlg = dlg_va;
        g_ui_mouse.owner_dlg       = dlg_va;
        g_ui_mouse.owner_last_us   = t_now;
        g_ui_mouse.owner_is_modal  = false;
        g_ui_mouse.mission_map_dlg = dlg_va;
        if (dialog_changed) {
            clear_pulses_locked();
            clear_all_view_locks_locked();
        }
        mv_x     = g_ui_mouse.mouse_vx;
        mv_y     = g_ui_mouse.mouse_vy;
        mv_valid = g_ui_mouse.mouse_valid;
        if (g_ui_mouse.move_seq != g_ui_mouse.last_move_seq) {
            g_ui_mouse.last_move_seq = g_ui_mouse.move_seq;
            did_move = mv_valid;
        }
        if (g_ui_mouse.lclick_seq != g_ui_mouse.last_lclick_seq) {
            g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
            did_lclick = true;
            lc_x = g_ui_mouse.lclick_vx;
            lc_y = g_ui_mouse.lclick_vy;
        }
        if (g_ui_mouse.rclick_seq != g_ui_mouse.last_rclick_seq) {
            g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
            did_rclick = true;
        }
        g_ui_mouse.wheel_pending = 0;

        /* Expose mission nodes for hover overlay diagnostics. */
        g_ui_mouse.cached_widgets.clear();
        g_ui_mouse.cached_widgets.reserve(static_cast<size_t>(valid_nodes));
        for (int i = 0; i < valid_nodes; i++) {
            UiWidgetHit h{};
            h.dlg_va = dlg_va;
            h.obj_va = dlg_va + 0x45Cu + static_cast<uint32_t>(i) * 0x10u;
            h.id     = nodes[i].mission_id;
            h.left   = std::max(0.0f, nodes[i].x - kMapSnapRadiusPx);
            h.top    = std::max(0.0f, nodes[i].y - kMapSnapRadiusPx);
            h.right  = std::min(1280.0f, nodes[i].x + kMapSnapRadiusPx);
            h.bottom = std::min(720.0f, nodes[i].y + kMapSnapRadiusPx);
            g_ui_mouse.cached_widgets.push_back(h);
        }
        g_ui_mouse.hover.active   = true;
        g_ui_mouse.hover.mouse_vx = mv_x;
        g_ui_mouse.hover.mouse_vy = mv_y;
        float htx = 0.0f, hty = 0.0f;
        const int hov_node = mv_valid
            ? compute_mission_map_cursor(mv_x, mv_y, area_l, area_t, area_r, area_b,
                                         nodes, valid_nodes, kMapSnapRadiusPx, &htx, &hty)
            : -1;
        if (hov_node >= 0) {
            g_ui_mouse.hover.has_hit = true;
            g_ui_mouse.hover.left    = std::max(0.0f, nodes[hov_node].x - kMapSnapRadiusPx);
            g_ui_mouse.hover.top     = std::max(0.0f, nodes[hov_node].y - kMapSnapRadiusPx);
            g_ui_mouse.hover.right   = std::min(1280.0f, nodes[hov_node].x + kMapSnapRadiusPx);
            g_ui_mouse.hover.bottom  = std::min(720.0f, nodes[hov_node].y + kMapSnapRadiusPx);
        } else {
            g_ui_mouse.hover.has_hit = false;
        }
    }

    if (did_rclick) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        clear_pulses_locked();
        g_ui_mouse.pulses.enqueue(kPadCircle, 2, 2);
        return;
    }

    if (did_lclick) {
        /* Reject clicks outside the tactical map bounds so clicking an empty border near an
         * edge node never moves the reticle or accidentally launches a mission. */
        const bool valid_rect = std::isfinite(area_l) && std::isfinite(area_t) &&
                                std::isfinite(area_r) && std::isfinite(area_b) &&
                                area_r > area_l + 16.0f && area_b > area_t + 16.0f;
        const float eff_l = valid_rect ? area_l : 0.0f;
        const float eff_t = valid_rect ? area_t : 0.0f;
        const float eff_r = valid_rect ? area_r : 1280.0f;
        const float eff_b = valid_rect ? area_b : 720.0f;
        if (lc_x < eff_l || lc_x > eff_r || lc_y < eff_t || lc_y > eff_b) {
            return;
        }
        float tx = 0.0f, ty = 0.0f;
        const int hit_node = compute_mission_map_cursor(
            lc_x, lc_y, area_l, area_t, area_r, area_b,
            nodes, valid_nodes, kMapSnapRadiusPx, &tx, &ty);
        vm_write_f32(dlg_va + 0x170u, tx);
        vm_write_f32(dlg_va + 0x174u, ty);
        if (hit_node >= 0) {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            clear_pulses_locked();
            g_ui_mouse.pulses.enqueue(kPadCross, 2, 2);
        }
        return;
    }

    /* Update reticle ONLY on fresh mouse movement so controller Left Stick stays usable
     * whenever the mouse is stationary. */
    if (did_move) {
        float tx = 0.0f, ty = 0.0f;
        compute_mission_map_cursor(mv_x, mv_y, area_l, area_t, area_r, area_b,
                                   nodes, valid_nodes, kMapSnapRadiusPx, &tx, &ty);
        vm_write_f32(dlg_va + 0x170u, tx);
        vm_write_f32(dlg_va + 0x174u, ty);
    }
}

void maintain_list_view_lock_after_update(uint32_t obj_va)
{
    if (!vm_base || !valid_guest_ptr(obj_va)) return;

    UiMouseState::ListViewLock snap{};
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        const auto* l = find_view_lock_locked(obj_va);
        if (!l) return;
        snap = *l;
    }

    if (detect_list_ctrl_kind(obj_va) != snap.kind) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        if (auto* l = find_view_lock_locked(obj_va)) *l = UiMouseState::ListViewLock{};
        return;
    }

    int32_t cur_x = 0, cur_y = 0, tot_x = 1, tot_y = 1;
    if (snap.kind == ListCtrlKind::List2D) {
        cur_x = static_cast<int32_t>(vm_read32(obj_va + 0x44u));
        tot_x = static_cast<int32_t>(vm_read32(obj_va + 0x50u));
        cur_y = static_cast<int32_t>(vm_read32(obj_va + 0x6Cu));
        tot_y = static_cast<int32_t>(vm_read32(obj_va + 0x78u));
    } else {
        cur_y = static_cast<int32_t>(vm_read32(obj_va + 0x34u));
        tot_y = static_cast<int32_t>(vm_read32(obj_va + 0x40u));
    }

    /* If logical selection changed outside our mouse hook (e.g. D-Pad/stick) or list size
     * changed, release the mouse viewport lock immediately so native scrolling resumes. */
    if (cur_x != snap.expected_cur_x || cur_y != snap.expected_cur_y ||
        tot_x != snap.total_x || tot_y != snap.total_y) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        if (auto* l = find_view_lock_locked(obj_va)) *l = UiMouseState::ListViewLock{};
        return;
    }

    apply_guest_list_disp_cur(obj_va, snap.kind, snap.disp_x, snap.disp_y);
    const uint64_t t_now = now_us();
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    if (auto* l = find_view_lock_locked(obj_va)) {
        l->last_seen_us = t_now;
    }
}

void acv_list2d_get_cursor_rect_hook(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[4]);
    func_0049F978(ctx);
    acv_drain_trampoline(ctx);

    if (!vm_base || !valid_guest_out_rect_ptr(out_ea) || !valid_guest_ptr(obj_va)) return;
    int32_t lock_dx = 0, lock_dy = 0;
    if (!has_active_view_lock(obj_va, &lock_dx, &lock_dy)) return;

    ListAxisInfo xa = read_guest_list_axis(obj_va + 0x40u, true);
    ListAxisInfo ya = read_guest_list_axis(obj_va + 0x68u, true);
    xa.disp_cur = lock_dx;
    ya.disp_cur = lock_dy;
    float l = vm_read_f32(out_ea + 0u);
    float t = vm_read_f32(out_ea + 4u);
    float r = vm_read_f32(out_ea + 8u);
    float b = vm_read_f32(out_ea + 12u);
    adjust_cursor_rect_for_disp_cur(&l, &t, &r, &b, xa, ya, true);
    vm_write_f32(out_ea + 0u,  l);
    vm_write_f32(out_ea + 4u,  t);
    vm_write_f32(out_ea + 8u,  r);
    vm_write_f32(out_ea + 12u, b);
}

void acv_list1d_get_cursor_rect_hook(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[4]);
    func_0049FC78(ctx);
    acv_drain_trampoline(ctx);

    if (!vm_base || !valid_guest_out_rect_ptr(out_ea) || !valid_guest_ptr(obj_va)) return;
    int32_t lock_dx = 0, lock_dy = 0;
    if (!has_active_view_lock(obj_va, &lock_dx, &lock_dy)) return;

    ListAxisInfo xa{};
    ListAxisInfo ya = read_guest_list_axis(obj_va + 0x30u, true);
    ya.disp_cur = lock_dy;
    float l = vm_read_f32(out_ea + 0u);
    float t = vm_read_f32(out_ea + 4u);
    float r = vm_read_f32(out_ea + 8u);
    float b = vm_read_f32(out_ea + 12u);
    adjust_cursor_rect_for_disp_cur(&l, &t, &r, &b, xa, ya, false);
    vm_write_f32(out_ea + 0u,  l);
    vm_write_f32(out_ea + 4u,  t);
    vm_write_f32(out_ea + 8u,  r);
    vm_write_f32(out_ea + 12u, b);
}

template <void (*OrigFn)(ppu_context*)>
void acv_dlg_update_hook(ppu_context* ctx)
{
    const uint32_t dlg_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t prev_active = t_sweep.active_dlg_va;
    const bool is_same_super = (prev_active != 0u && prev_active == dlg_va);
    t_sweep.active_dlg_va = dlg_va;

    /* Mission Select tactical map (WorldMissionMapDialog): write mouse reticle coords BEFORE
     * func_0056F9E8 so node hover-scale, selected reticle, and mission tooltip update same-frame. */
    if (!is_same_super && vm_base && valid_guest_ptr(dlg_va) &&
        vm_read32(dlg_va) == kVtWorldMissionMapDialog) {
        ReentryGuard pre_guard;
        if (pre_guard.entered) {
            process_mission_map_pre_update(dlg_va);
        }
    }

    OrigFn(ctx);
    acv_drain_trampoline(ctx);

    t_sweep.active_dlg_va = prev_active;

    if (is_same_super || !vm_base || !valid_guest_ptr(dlg_va)) return;
    ReentryGuard guard;
    if (!guard.entered) return;
    on_scene_dialog_seen(ctx, dlg_va);
}

template <void (*OrigFn)(ppu_context*)>
void acv_dlgobj_update_hook(ppu_context* ctx)
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    OrigFn(ctx);
    acv_drain_trampoline(ctx);

    if (!vm_base || !valid_guest_ptr(obj_va)) return;

    /* Preserve active mouse viewport anchor after List1D::Update / List2D::Update overwrite
     * disp_cur = cur (must run even when parent dialog is already in active_dlg_va). */
    maintain_list_view_lock_after_update(obj_va);

    const uint32_t parent_dlg = vm_read32(obj_va + 0x0Cu);
    if (!valid_guest_ptr(parent_dlg)) return;
    /* Skip if this widget's own parent dialog is already being tracked by acv_dlg_update_hook. */
    if (t_sweep.active_dlg_va == parent_dlg) return;
    ReentryGuard guard;
    if (!guard.entered) return;
    on_scene_dialog_seen(ctx, parent_dlg);
}

struct LockSightShared {
    std::mutex     mtx;
    LockSightState state{};
    uint64_t       last_us = 0;
};

LockSightShared g_lock_sight;

constexpr uint64_t kLockSightTimeoutUs           = 600000ull;  /* 600 ms 3D freshness guard (tolerates streaming hitches) */
constexpr uint64_t kLockSightShaderBusyTimeoutUs = 5000000ull; /* 5 s grace while shaders/PSOs are compiling */

void acv_locksight_mgr_update_hook(ppu_context* ctx)
{
    const uint32_t mgr_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t r5_va  = static_cast<uint32_t>(ctx->gpr[5]);
    func_00CF16D0(ctx);
    acv_drain_trampoline(ctx);

    if (!vm_base || !valid_guest_ptr(mgr_va) || !valid_guest_ptr(r5_va)) return;

    /* [mgr + 0xA0..0xDF] is the exact 4x4 clip/projection matrix used by func_00CF12FC
     * to project ACV's targeting reticle center (0,0,0,1) to 1280x720 virtual screen coords.
     * [r5 + 0x20] = camera/AC pitch (deg), [r5 + 0x24] = camera/AC yaw (deg). */
    const float m00       = vm_read_f32(mgr_va + 0xA0u);
    const float m3x       = vm_read_f32(mgr_va + 0xD0u);
    const float m3y       = vm_read_f32(mgr_va + 0xD4u);
    const float m3w       = vm_read_f32(mgr_va + 0xDCu);
    const float pitch_deg = vm_read_f32(r5_va + 0x20u);
    const float yaw_deg   = vm_read_f32(r5_va + 0x24u);

    const float abs_m00 = std::fabs(m00);
    if (!std::isfinite(abs_m00) || abs_m00 < 0.3f || abs_m00 > 30.0f) return;
    if (!std::isfinite(m3x) || !std::isfinite(m3y) || !std::isfinite(m3w)) return;
    if (m3w <= 1.0f || m3w >= 1.0e7f) return;
    if (!std::isfinite(pitch_deg) || !std::isfinite(yaw_deg)) return;
    if (std::fabs(pitch_deg) > 180.0f || std::fabs(yaw_deg) > 720.0f) return;

    const float ndc_x = m3x / m3w;
    const float ndc_y = m3y / m3w;
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) return;

    const float sx = std::clamp((ndc_x + 1.0f) * 640.0f, 160.0f, 1120.0f);
    const float sy = std::clamp((1.0f - ndc_y) * 360.0f, 90.0f, 630.0f);
    const float ppd = std::clamp(640.0f * abs_m00 * (3.14159265358979323846f / 180.0f), 4.0f, 350.0f);
    const uint64_t t_now = now_us();

    g_ui_mouse.last_combat_us.store(t_now, std::memory_order_release);
    update_menu_letterbox(t_now);

    const bool scan_now = acv::visual_clarity_is_scan_mode_active();
    {
        std::lock_guard<std::mutex> lk(g_lock_sight.mtx);
        g_lock_sight.state.active     = true;
        g_lock_sight.state.scan_mode  = scan_now;
        g_lock_sight.state.screen_x   = sx;
        g_lock_sight.state.screen_y   = sy;
        g_lock_sight.state.px_per_deg = ppd;
        g_lock_sight.state.pitch_deg  = pitch_deg;
        g_lock_sight.state.yaw_deg    = yaw_deg;
        g_lock_sight.state.seq++;
        g_lock_sight.last_us          = t_now;
    }

    if (trace_level() >= 2) {
        static uint64_t s_last = 0;
        if (t_now >= s_last && (t_now - s_last) >= 250000ull) {
            s_last = t_now;
            uint64_t cur_seq = 0;
            {
                std::lock_guard<std::mutex> lk(g_lock_sight.mtx);
                cur_seq = g_lock_sight.state.seq;
            }
            std::printf("[ACV-LockSight] seq=%llu scan=%d screen=(%.1f,%.1f) ppd=%.2f pitch=%.2f yaw=%.2f\n",
                        static_cast<unsigned long long>(cur_seq), scan_now ? 1 : 0, sx, sy, ppd, pitch_deg, yaw_deg);
            std::fflush(stdout);
        }
    }
}

} // namespace

void ui_mouse_install_hooks()
{
    ppu_register_function(kAddrMgrTickFunc, acv_menu_mgr_tick_hook);
    ppu_register_function(0x00CF16D0u, acv_locksight_mgr_update_hook);
    ppu_register_function(kFnList2DGetCursorRect, acv_list2d_get_cursor_rect_hook);
    ppu_register_function(kFnList1DGetCursorRect, acv_list1d_get_cursor_rect_hook);
#define ACV_REG_DLG_UPDATE(HEX) ppu_register_function(0x##HEX##u, acv_dlg_update_hook<ACV_LIFTED_FN(HEX)>);
    ACV_CMENUDIALOG_UPDATES(ACV_REG_DLG_UPDATE)
#undef ACV_REG_DLG_UPDATE
#define ACV_REG_DLGOBJ_UPDATE(HEX) ppu_register_function(0x##HEX##u, acv_dlgobj_update_hook<ACV_LIFTED_FN(HEX)>);
    ACV_CMENUDLGOBJ_UPDATES(ACV_REG_DLGOBJ_UPDATE)
#undef ACV_REG_DLGOBJ_UPDATE
}

void ui_mouse_set_enabled(bool enabled)
{
    g_ui_mouse.enabled.store(enabled, std::memory_order_release);
    if (!enabled) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.lbutton_held = false;
        g_ui_mouse.lbutton_up_seq++;
        g_ui_mouse.last_mission_map_us.store(0u, std::memory_order_release);
        g_ui_mouse.mission_map_dlg = 0u;
        clear_pulses_locked();
        clear_all_view_locks_locked();
        g_ui_mouse.hover.active = false;
        g_ui_mouse.hover.has_hit = false;
        g_ui_mouse.cached_widgets.clear();
    }
}

bool ui_mouse_is_active()
{
    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) return false;
    if (acv::welcome_is_active_now()) return true;
    if (!g_ui_mouse.menu_active.load(std::memory_order_acquire)) return false;
    const uint64_t last = g_ui_mouse.last_widget_us.load(std::memory_order_acquire);
    const uint64_t now  = now_us();
    return (last != 0 && now >= last && (now - last) <= kActiveTimeoutUs);
}

void ui_mouse_update_viewport(unsigned win_w, unsigned win_h)
{
    if (!win_w || !win_h) return;
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.win_w = win_w;
    g_ui_mouse.win_h = win_h;
}

extern "C" int rsx_d3d12_ui_letterbox_active(void);
extern "C" int rsx_d3d12_ui_unstretch_active(void);

void ui_mouse_on_move(float wx, float wy)
{
    const float ar = parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    const bool lb = (rsx_d3d12_ui_letterbox_active() != 0);
    const bool un = (rsx_d3d12_ui_unstretch_active() != 0);
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    float vx = 0.0f, vy = 0.0f;
    if (map_window_to_virtual_1280x720(wx, wy, g_ui_mouse.win_w, g_ui_mouse.win_h, &vx, &vy, ar, lb, un)) {
        g_ui_mouse.mouse_vx    = vx;
        g_ui_mouse.mouse_vy    = vy;
        g_ui_mouse.mouse_valid = true;
        g_ui_mouse.move_seq++;
    } else {
        g_ui_mouse.mouse_valid = false;
    }
}

bool ui_mouse_on_lclick(float wx, float wy)
{
    if (!ui_mouse_is_active()) return false;
    const float ar = parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    const bool lb = (rsx_d3d12_ui_letterbox_active() != 0);
    const bool un = (rsx_d3d12_ui_unstretch_active() != 0);
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        float vx = 0.0f, vy = 0.0f;
        if (!map_window_to_virtual_1280x720(wx, wy, g_ui_mouse.win_w, g_ui_mouse.win_h, &vx, &vy, ar, lb, un)) {
            return false;
        }
        g_ui_mouse.mouse_vx    = vx;
        g_ui_mouse.mouse_vy    = vy;
        g_ui_mouse.mouse_valid = true;

        /* Click anywhere on Welcome enqueues a debounced Cross pulse. */
        if (acv::welcome_is_active_now() &&
            hit_test_ui_widgets(g_ui_mouse.cached_widgets.data(),
                                static_cast<int>(g_ui_mouse.cached_widgets.size()), vx, vy) < 0) {
                const auto wsnap = acv::welcome_get_snapshot();
                static uint64_t s_last_wgen = 0;
                static uint32_t s_last_wpage = UINT32_MAX;
                static uint64_t s_last_wclick_us = 0;
                const uint64_t now = now_us();
                const bool same_page = (wsnap.generation == s_last_wgen && wsnap.current_page == s_last_wpage);
                if (!same_page || now < s_last_wclick_us || (now - s_last_wclick_us) >= 350000ull) {
                    s_last_wgen      = wsnap.generation;
                    s_last_wpage     = wsnap.current_page;
                    s_last_wclick_us = now;
                    g_ui_mouse.pulses.enqueue(0x4000u, 2, 2);
                }
                return true;
        } else {
            /* Claim clicks inside the active Mission Select tactical map (so clicking empty map
             * moves the reticle without falling through to Workshop orbit-drag). Elsewhere, only
             * claim clicks on actual focusable widgets so 3D AC orbit-drag still works. */
            const uint64_t map_us  = g_ui_mouse.last_mission_map_us.load(std::memory_order_acquire);
            const uint64_t now_clk = now_us();
            const bool map_active  = (map_us != 0u && now_clk >= map_us && (now_clk - map_us) <= kActiveTimeoutUs);
            if (!map_active &&
                hit_test_ui_widgets(g_ui_mouse.cached_widgets.data(),
                                    static_cast<int>(g_ui_mouse.cached_widgets.size()), vx, vy) < 0) {
                return false;
            }
            g_ui_mouse.lbutton_held = true;
            g_ui_mouse.lclick_vx    = vx;
            g_ui_mouse.lclick_vy    = vy;
            g_ui_mouse.lclick_seq++;
            return true;
        }
    }
    return false;
}

void ui_mouse_on_lbutton_up()
{
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.lbutton_held       = false;
    g_ui_mouse.lbutton_up_seq++;
    g_ui_mouse.slider_drag_active = false;
    g_ui_mouse.slider_drag_dlg    = 0u;
    g_ui_mouse.slider_drag_obj    = 0u;
}

bool ui_mouse_on_rclick()
{
    if (!ui_mouse_is_active()) return false;
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.rclick_seq++;
    return true;
}

bool ui_mouse_on_wheel(int notches)
{
    if (!ui_mouse_is_active() || notches == 0) return false;
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.wheel_pending = std::clamp(g_ui_mouse.wheel_pending + notches, -8, 8);
    return true;
}

unsigned ui_mouse_poll_pad_bits()
{
    if (!ui_mouse_is_active()) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        if (!g_ui_mouse.pulses.empty() || g_ui_mouse.held_pad_bits != 0u) {
            clear_pulses_locked();
        }
        return 0u;
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    const uint64_t now = now_us();
    /* Advance pulse state machine at <= 50 Hz (~20 ms/step) so duplicate cellPadGetData
     * reads within a single 30 Hz game frame never eat a button pulse before ACV sees it. */
    constexpr uint64_t kPulseStepUs = 20000ull;
    if (g_ui_mouse.last_pulse_us == 0 || now < g_ui_mouse.last_pulse_us ||
        (now - g_ui_mouse.last_pulse_us) >= kPulseStepUs) {
        g_ui_mouse.held_pad_bits = g_ui_mouse.pulses.poll();
        g_ui_mouse.last_pulse_us = now;
        if (g_ui_mouse.confirm_active &&
            g_ui_mouse.pulses.empty() && g_ui_mouse.held_pad_bits == 0u) {
            g_ui_mouse.confirm_active = false;
            g_ui_mouse.confirm_dlg    = 0u;
            g_ui_mouse.confirm_obj    = 0u;
        }
    }
    return g_ui_mouse.held_pad_bits;
}

void ui_mouse_reset_pulses()
{
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    clear_pulses_locked();
}

bool ui_mouse_get_virtual_pos(float* out_vx, float* out_vy)
{
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    if (!g_ui_mouse.mouse_valid) return false;
    if (out_vx) *out_vx = g_ui_mouse.mouse_vx;
    if (out_vy) *out_vy = g_ui_mouse.mouse_vy;
    return true;
}

UiHoverOverlay ui_mouse_get_hover_overlay()
{
    if (!ui_mouse_is_active()) return UiHoverOverlay{};
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    return g_ui_mouse.hover;
}

LockSightState ui_get_lock_sight_state()
{
    const uint64_t t_now = now_us();
    const uint64_t timeout_us = rsx_d3d12_shader_busy()
        ? kLockSightShaderBusyTimeoutUs
        : kLockSightTimeoutUs;
    std::lock_guard<std::mutex> lk(g_lock_sight.mtx);
    if (g_lock_sight.last_us == 0u || t_now < g_lock_sight.last_us ||
        (t_now - g_lock_sight.last_us) > timeout_us) {
        return LockSightState{};
    }
    return g_lock_sight.state;
}

#else /* ACV_UI_MOUSE_UNIT_TEST */

void ui_mouse_install_hooks() {}
void ui_mouse_set_enabled(bool) {}
bool ui_mouse_is_active() { return false; }
void ui_mouse_update_viewport(unsigned, unsigned) {}
void ui_mouse_on_move(float, float) {}
bool ui_mouse_on_lclick(float, float) { return false; }
void ui_mouse_on_lbutton_up() {}
bool ui_mouse_on_rclick() { return false; }
bool ui_mouse_on_wheel(int) { return false; }
unsigned ui_mouse_poll_pad_bits() { return 0u; }
void ui_mouse_reset_pulses() {}
bool ui_mouse_get_virtual_pos(float*, float*) { return false; }
UiHoverOverlay ui_mouse_get_hover_overlay() { return UiHoverOverlay{}; }
LockSightState ui_get_lock_sight_state() { return LockSightState{}; }

#endif /* ACV_UI_MOUSE_UNIT_TEST */

} // namespace acv
