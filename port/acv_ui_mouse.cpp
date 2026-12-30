#include "acv_ui_mouse.h"
#include "overed_title.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifndef ACV_UI_MOUSE_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
#  include "acv_camera.h"
#  include "acv_glyphs.h"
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

int compute_list_top_index(int cur, int vis, int total, int anchor_mode, int scroll_mode,
                           int anchor_slot)
{
    if (total <= 0 || vis <= 0 || cur < 0 || cur >= total) return -1;
    if (scroll_mode == 3) {
        /* ACVD guest scroll_mode == 1 (fixed-slot clamped): clamp(cur - slot, 0, max(0, total - slot - 1)). */
        const int slot    = (anchor_slot >= 0) ? anchor_slot : 0;
        const int max_top = (total - slot > 0) ? (total - slot - 1) : 0;
        return std::clamp(cur - slot, 0, max_top);
    }
    if (scroll_mode == 1 && anchor_slot >= 0) {
        /* ACVD guest scroll_mode == 2 (circular with explicit anchor_slot): cur - slot (unclamped). */
        return cur - anchor_slot;
    }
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
                                               x_axis.anchor_mode, x_axis.scroll_mode,
                                               x_axis.anchor_slot);
    const int top_row = compute_list_top_index(draw_row, y_axis.vis, y_axis.total,
                                               y_axis.anchor_mode, y_axis.scroll_mode,
                                               y_axis.anchor_slot);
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
                                                       y_axis.anchor_mode, y_axis.scroll_mode,
                                                       y_axis.anchor_slot);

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
                                                           x_axis.anchor_mode, x_axis.scroll_mode,
                                                           x_axis.anchor_slot);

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
    const uint32_t vt_grid = overed::active_sku_for_title(overed::TitleId::Acv).ui_mouse.vt_grid_ctrl_ex;
    if (obj_vt == vt_grid && has_scene_msg_map && !msg_map_has_selchange) {
        return false;
    }
    return true;
}

int step_list_disp_for_wheel(int cur_disp, int vis, int total,
                             int anchor_mode, int scroll_mode, int delta_rows,
                             int anchor_slot)
{
    if (total <= 0 || vis <= 0 || delta_rows == 0) return cur_disp;
    cur_disp = std::clamp(cur_disp, 0, total - 1);

    if (scroll_mode == 3) {
        const int slot       = (anchor_slot >= 0) ? anchor_slot : 0;
        const int cur_top    = compute_list_top_index(cur_disp, vis, total, anchor_mode, scroll_mode, anchor_slot);
        const int max_top    = (total - slot > 0) ? (total - slot - 1) : 0;
        const int target_top = std::clamp(cur_top + delta_rows, 0, max_top);
        if (target_top == cur_top) return cur_disp;
        return std::clamp(target_top + slot, 0, total - 1);
    }

    if (scroll_mode == 1) {
        if (total <= 1) return cur_disp;
        return ((cur_disp + delta_rows) % total + total) % total;
    }

    if (total <= vis) return cur_disp;

    const int cur_top = compute_list_top_index(cur_disp, vis, total, anchor_mode, scroll_mode, anchor_slot);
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

    const int top_cur  = compute_list_top_index(ax.cur, ax.vis, ax.total, ax.anchor_mode, ax.scroll_mode, ax.anchor_slot);
    const int top_disp = compute_list_top_index(disp, ax.vis, ax.total, ax.anchor_mode, ax.scroll_mode, ax.anchor_slot);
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

bool compute_list_prestep_pos(int cur_col, int cur_row,
                              int target_col, int target_row,
                              int total_cols, bool circular_x,
                              int total_rows, bool circular_y,
                              int* out_pre_col, int* out_pre_row)
{
    if (!out_pre_col || !out_pre_row || total_cols <= 0 || total_rows <= 0) return false;
    if (cur_col < 0 || cur_col >= total_cols || target_col < 0 || target_col >= total_cols) return false;
    if (cur_row < 0 || cur_row >= total_rows || target_row < 0 || target_row >= total_rows) return false;

    auto axis_dist = [](int c, int t, int n, bool circ) -> int {
        if (c == t) return 0;
        if (circ && n > 1) {
            const int fwd = ((t - c) % n + n) % n;
            return std::min(fwd, n - fwd);
        }
        return std::abs(t - c);
    };

    const int dx = axis_dist(cur_col, target_col, total_cols, circular_x);
    const int dy = axis_dist(cur_row, target_row, total_rows, circular_y);
    if (dx + dy <= 1) return false;

    int pre_c = target_col;
    int pre_r = target_row;
    if (cur_row != target_row) {
        bool move_down = (target_row > cur_row);
        if (circular_y && total_rows > 1) {
            const int fwd = ((target_row - cur_row) % total_rows + total_rows) % total_rows;
            move_down = (fwd <= total_rows - fwd);
        }
        if (circular_y && total_rows > 1) {
            pre_r = ((target_row + (move_down ? -1 : 1)) % total_rows + total_rows) % total_rows;
        } else {
            pre_r = std::clamp(target_row + (move_down ? -1 : 1), 0, total_rows - 1);
        }
    } else {
        bool move_right = (target_col > cur_col);
        if (circular_x && total_cols > 1) {
            const int fwd = ((target_col - cur_col) % total_cols + total_cols) % total_cols;
            move_right = (fwd <= total_cols - fwd);
        }
        if (circular_x && total_cols > 1) {
            pre_c = ((target_col + (move_right ? -1 : 1)) % total_cols + total_cols) % total_cols;
        } else {
            pre_c = std::clamp(target_col + (move_right ? -1 : 1), 0, total_cols - 1);
        }
    }

    if (pre_c == cur_col && pre_r == cur_row) return false;
    if (choose_list_step_pad_bit(pre_c, pre_r, target_col, target_row,
                                 total_cols, circular_x, total_rows, circular_y) == 0u) {
        return false;
    }
    *out_pre_col = pre_c;
    *out_pre_row = pre_r;
    return true;
}

unsigned dialog_confirm_pad_bit(uint32_t dlg_vt)
{
    const uint32_t vt_team_chat = overed::active_sku_for_title(overed::TitleId::Acv).ui_mouse.vt_team_chat;
    if (dlg_vt == vt_team_chat) return 0x0020u; /* D-Pad Right = Transmit */
    return 0x4000u; /* Cross = Confirm */
}

unsigned dialog_cancel_pad_bit(uint32_t dlg_vt)
{
    const uint32_t vt_team_chat = overed::active_sku_for_title(overed::TitleId::Acv).ui_mouse.vt_team_chat;
    if (dlg_vt == vt_team_chat) return 0x0080u; /* D-Pad Left = Close */
    return 0x2000u; /* Circle = Cancel / Back */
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
         * wide volume/brightness bars (>= 400 px span) focus-only when clicking the label,
         * while text-enum steppers (e.g. ACV Setting 229 px, ACVD Setting2 326 px) cycle Right. */
        return (span >= 400.0f) ? 0u : 0x0020u /* Right */;
    }
    return (vx < mid) ? 0x0080u /* Left */ : 0x0020u /* Right */;
}

bool match_sibling_lr_subdlg(float btn_l, float btn_t, float btn_r, float btn_b,
                             const SiblingLrSubdlg* sibs, int count,
                             float* out_left_x, float* out_right_x)
{
    if (!sibs || count <= 0) return false;
    if (!std::isfinite(btn_l) || !std::isfinite(btn_t) ||
        !std::isfinite(btn_r) || !std::isfinite(btn_b)) {
        return false;
    }
    const float bcx = 0.5f * (btn_l + btn_r);
    const float bcy = 0.5f * (btn_t + btn_b);
    for (int i = 0; i < count; ++i) {
        const SiblingLrSubdlg& s = sibs[i];
        const float sh = s.bottom - s.top;
        if (sh <= 0.0f || sh > 64.0f) continue;
        if (bcx < s.left - 4.0f || bcx > s.right + 4.0f) continue;
        if (bcy < s.top  - 4.0f || bcy > s.bottom + 4.0f) continue;
        if (std::fabs(btn_l - s.left)  > 24.0f) continue;
        if (std::fabs(btn_r - s.right) > 24.0f) continue;
        if (out_left_x)  *out_left_x  = s.arrow_left_x;
        if (out_right_x) *out_right_x = s.arrow_right_x;
        return true;
    }
    return false;
}

bool match_sibling_lr_arrows(float btn_l, float btn_t, float btn_r, float btn_b,
                             const UiSubRect* arrows, int count,
                             float* out_left_x, float* out_right_x)
{
    if (!arrows || count < 2) return false;
    const float row_h = btn_b - btn_t;
    if (!std::isfinite(row_h) || row_h < 10.0f || row_h > 64.0f) return false;
    UiSubRect local[24]{};
    int n = 0;
    for (int i = 0; i < count && n < 24; ++i) {
        const UiSubRect& a = arrows[i];
        const float acx = 0.5f * (a.left + a.right);
        const float acy = 0.5f * (a.top + a.bottom);
        if (acx < btn_l - 12.0f || acx > btn_r + 12.0f) continue;
        if (acy < btn_t - 6.0f  || acy > btn_b + 6.0f)  continue;
        local[n++] = UiSubRect{ a.left - btn_l, a.top - btn_t, a.right - btn_l, a.bottom - btn_t };
    }
    float local_l = 0.0f, local_r = 0.0f;
    if (!detect_lr_stepper_arrows(local, n, row_h, &local_l, &local_r)) return false;
    if (out_left_x)  *out_left_x  = btn_l + local_l;
    if (out_right_x) *out_right_x = btn_l + local_r;
    return true;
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

bool point_in_subrect(const UiSubRect& r, float vx, float vy)
{
    return std::isfinite(vx) && std::isfinite(vy) &&
           r.right > r.left && r.bottom > r.top &&
           vx >= r.left && vx <= r.right &&
           vy >= r.top  && vy <= r.bottom;
}

bool compute_top_bar_back_rect(float leftmost_slot_x, float bar_top, float bar_bottom,
                               UiSubRect* out_rect)
{
    if (!out_rect || !std::isfinite(leftmost_slot_x)) return false;
    const float top = (std::isfinite(bar_top) && std::isfinite(bar_bottom) &&
                       bar_bottom > bar_top + 6.0f && bar_top >= 20.0f && bar_bottom <= 120.0f)
        ? bar_top : 57.0f;
    const float bot = (std::isfinite(bar_top) && std::isfinite(bar_bottom) &&
                       bar_bottom > bar_top + 6.0f && bar_top >= 20.0f && bar_bottom <= 120.0f)
        ? bar_bottom : 79.0f;

    /* Match ACV's ShortKeyGuide slot cadence (func_00501B2C uses 19px inter-slot gap).
     * Width fits [Mouse-RMB icon (46px)] + 8px gap + "Back" (~38px at 1.04x) + 2px pads. */
    constexpr float kBackW   = 94.0f;
    constexpr float kBackH   = 24.0f;
    constexpr float kSlotGap = 19.0f;
    constexpr float kMinLeft = 480.0f; /* Never crowd @SceneTitle on the left */

    const float right = leftmost_slot_x - kSlotGap;
    const float left  = right - kBackW;
    if (left < kMinLeft || right > 1210.0f) {
        *out_rect = UiSubRect{};
        return false;
    }
    const float cy = 0.5f * (top + bot);
    out_rect->left   = left;
    out_rect->top    = cy - 0.5f * kBackH;
    out_rect->right  = right;
    out_rect->bottom = cy + 0.5f * kBackH;
    return true;
}

unsigned short_key_guide_icon_char_to_pad_bit(uint16_t ch)
{
    /* Exact s1_ps3.ccm icon character table (see port/acv_glyphs.cpp kGlyphCells). */
    switch (ch) {
    case u'a': return 0x0010u; /* D-Pad Up */
    case u'b': return 0x0040u; /* D-Pad Down */
    case u'c': return 0x0080u; /* D-Pad Left */
    case u'd': return 0x0020u; /* D-Pad Right */
    case u'e': return 0x2000u; /* Circle */
    case u'f': return 0x4000u; /* Cross */
    case u'g': return 0x1000u; /* Triangle */
    case u'h': return 0x8000u; /* Square */
    case u'i': return 0x0800u; /* R1 */
    case u'j': return 0x0200u; /* R2 */
    case u'k': return 0x0400u; /* L1 */
    case u'l': return 0x0100u; /* L2 */
    case u'o': return 0x0008u; /* Start */
    case u'p': return 0x0001u; /* Select */
    case u'q': return 0x0004u; /* R3 */
    case u'r': return 0x0002u; /* L3 */
    default:   return 0u;
    }
}

bool short_key_guide_text_is_back_label(const uint16_t* utf16, size_t len)
{
    if (!utf16 || len == 0u) return false;
    std::string ascii;
    ascii.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        const uint16_t c = utf16[i];
        if (c == 0u) break;
        if (c == u' ' || c == u'\t') continue;
        if (c < 128u) {
            ascii.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else {
            return false;
        }
    }
    return ascii == "back" || ascii == "cancel" || ascii == "return";
}

int hit_test_top_bar_slots(const TopBarGuideState& tb, float vx, float vy)
{
    if (!tb.visible || tb.modal_active) return -1;
    const int n = std::clamp(tb.slot_count, 0, TopBarGuideState::kMaxSlots);
    for (int i = 0; i < n; ++i) {
        if (tb.slots[i].pad_bit == 0u) continue;
        /* Generous 4px horizontal / 2px vertical padding matches the hover frame. */
        UiSubRect pad = tb.slots[i].rect;
        pad.left   -= 4.0f;
        pad.right  += 4.0f;
        pad.top    -= 2.0f;
        pad.bottom += 2.0f;
        if (point_in_subrect(pad, vx, vy)) {
            return i;
        }
    }
    return -1;
}

void apply_emblem_transform_deltas(EmblemPieceTransform* t,
                                   int32_t d_pos_x, int32_t d_pos_y,
                                   int32_t d_scale_x, int32_t d_scale_y,
                                   int32_t d_angle_fixed4, int32_t d_opacity,
                                   bool snap_angle_15deg)
{
    if (!t) return;
    t->pos_x   = std::clamp<int32_t>(t->pos_x + d_pos_x, -255, 255);
    t->pos_y   = std::clamp<int32_t>(t->pos_y + d_pos_y, -255, 255);
    t->scale_x = std::clamp<int32_t>(t->scale_x + d_scale_x, 1, 127);
    t->scale_y = std::clamp<int32_t>(t->scale_y + d_scale_y, 1, 127);
    t->opacity = std::clamp<int32_t>(t->opacity + d_opacity, 0, 100);

    if (d_angle_fixed4 != 0 || snap_angle_15deg) {
        int32_t a = t->angle_fixed4 + d_angle_fixed4;
        if (snap_angle_15deg) {
            /* Snap to nearest 15 deg (240 in 1/16-deg fixed point). */
            const int32_t q = static_cast<int32_t>(std::llround(static_cast<double>(a) / 240.0));
            a = q * 240;
        } else {
            /* Quantize to 1 deg (16 in 1/16-deg fixed point) matching func_00936DB8. */
            const int32_t q = static_cast<int32_t>(std::llround(static_cast<double>(a) / 16.0));
            a = q * 16;
        }
        while (a > 2880)  a -= 5760;
        while (a < -2880) a += 5760;
        t->angle_fixed4 = a;
    }
}

void apply_decal_size_deltas(int32_t* size_x, int32_t* size_y,
                             int32_t dx, int32_t dy, bool lock_aspect)
{
    if (!size_x || !size_y) return;
    auto quant4 = [](int32_t v) -> int32_t {
        const int32_t c = std::clamp<int32_t>(v, 4, 256);
        return std::clamp<int32_t>(((c + 2) / 4) * 4, 4, 256);
    };
    const int32_t sx0 = quant4(*size_x);
    const int32_t sy0 = quant4(*size_y);
    if (lock_aspect) {
        const int32_t step = (dx != 0) ? dx : dy;
        if (step == 0) {
            *size_x = sx0;
            *size_y = sy0;
            return;
        }
        /* Preserve existing aspect ratio smoothly without collapsing either axis. */
        if (sx0 >= sy0) {
            const int32_t nx = quant4(sx0 + step);
            const float ratio = static_cast<float>(sy0) / static_cast<float>(std::max<int32_t>(4, sx0));
            const int32_t ny = quant4(static_cast<int32_t>(std::lround(static_cast<float>(nx) * ratio)));
            *size_x = nx;
            *size_y = ny;
        } else {
            const int32_t ny = quant4(sy0 + step);
            const float ratio = static_cast<float>(sx0) / static_cast<float>(std::max<int32_t>(4, sy0));
            const int32_t nx = quant4(static_cast<int32_t>(std::lround(static_cast<float>(ny) * ratio)));
            *size_x = nx;
            *size_y = ny;
        }
        return;
    }
    *size_x = quant4(sx0 + dx);
    *size_y = quant4(sy0 + dy);
}

void apply_decal_rot_step(float mat4x4[16], int axis, float deg)
{
    if (!mat4x4 || !std::isfinite(deg) || axis < 0 || axis > 2) return;
    const float rad = deg * (3.14159265358979323846f / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    float r[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
    if (axis == 0) {
        /* Pitch around X */
        r[1][1] =  c; r[1][2] = s;
        r[2][1] = -s; r[2][2] = c;
    } else if (axis == 1) {
        /* Yaw around Y */
        r[0][0] = c; r[0][2] = -s;
        r[2][0] = s; r[2][2] =  c;
    } else {
        /* Roll around Z */
        r[0][0] =  c; r[0][1] = s;
        r[1][0] = -s; r[1][1] = c;
    }
    float m[3][3]{};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            m[i][j] = mat4x4[i * 4 + 0] * r[0][j] +
                      mat4x4[i * 4 + 1] * r[1][j] +
                      mat4x4[i * 4 + 2] * r[2][j];
        }
    }
    /* Gram-Schmidt orthonormalization on upper-left 3x3 prevents drift across many steps. */
    auto norm3 = [](float v[3]) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-6f && std::isfinite(l)) {
            v[0] /= l; v[1] /= l; v[2] /= l;
        }
    };
    norm3(m[0]);
    const float d01 = m[1][0] * m[0][0] + m[1][1] * m[0][1] + m[1][2] * m[0][2];
    m[1][0] -= d01 * m[0][0]; m[1][1] -= d01 * m[0][1]; m[1][2] -= d01 * m[0][2];
    norm3(m[1]);
    m[2][0] = m[0][1] * m[1][2] - m[0][2] * m[1][1];
    m[2][1] = m[0][2] * m[1][0] - m[0][0] * m[1][2];
    m[2][2] = m[0][0] * m[1][1] - m[0][1] * m[1][0];
    norm3(m[2]);

    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            mat4x4[i * 4 + j] = m[i][j];
        }
    }
}

int build_decoration_toolbar(DecorationEditMode mode, uint32_t flip_flags,
                             DecorToolButton* out_btns, int max_btns,
                             UiSubRect* out_panel_rect)
{
    if (out_panel_rect) *out_panel_rect = UiSubRect{};
    if (mode == DecorationEditMode::None) return 0;

    auto emit_row = [&](const UiSubRect& panel, float row_y, float row_h,
                        const DecorToolButton* spec, int count, int offset = 0) -> int {
        if (out_panel_rect) *out_panel_rect = panel;
        if (!out_btns || max_btns <= offset || count <= 0) return 0;
        const int n = std::min(count, max_btns - offset);
        constexpr float kPadX = 12.0f;
        constexpr float kGapX = 6.0f;
        const float avail = (panel.right - panel.left) - 2.0f * kPadX - kGapX * static_cast<float>(n - 1);
        const float bw    = avail / static_cast<float>(n);
        for (int i = 0; i < n; i++) {
            DecorToolButton b = spec[i];
            b.rect.left         = panel.left + kPadX + static_cast<float>(i) * (bw + kGapX);
            b.rect.top          = row_y;
            b.rect.right        = b.rect.left + bw;
            b.rect.bottom       = row_y + row_h;
            out_btns[offset + i] = b;
        }
        return n;
    };

    if (mode == DecorationEditMode::EmblemEdit) {
        /* Fits cleanly in the open bay below EmblemParameter (y=131..421) and above LineGuide (y=588..630). */
        const UiSubRect panel{ 84.0f, 434.0f, 693.0f, 574.0f };
        const DecorToolButton spec[] = {
            { DecorActionId::EmblemColor,    "COLOR",   {}, false, false },
            { DecorActionId::EmblemFlipH,    "FLIP H",  {}, (flip_flags & 1u) != 0u, false },
            { DecorActionId::EmblemFlipV,    "FLIP V",  {}, (flip_flags & 2u) != 0u, false },
            { DecorActionId::EmblemRot90,    "+90 DEG", {}, false, false },
            { DecorActionId::EmblemResetPos, "CENTER",  {}, false, false },
            { DecorActionId::EmblemResetRot, "0 DEG",   {}, false, false },
            { DecorActionId::EmblemConfirm,  "CONFIRM", {}, false, true  },
        };
        return emit_row(panel, 466.0f, 32.0f, spec, 7);
    }

    if (mode == DecorationEditMode::EmblemPreview) {
        const UiSubRect panel{ 84.0f, 496.0f, 693.0f, 574.0f };
        const DecorToolButton spec[] = {
            { DecorActionId::EmblemConfirm, "APPLY EMBLEM", {}, false, true },
        };
        return emit_row(panel, 524.0f, 34.0f, spec, 1);
    }

    if (mode == DecorationEditMode::DecalPaste) {
        /* Cleanly replaces the inactive 10-slot tray (y=414..570) below the large SELECT IMAGE
         * thumbnail (y=158..384) beside DecalPasteFront's 3D viewport waku2b (717..1213). */
        const UiSubRect panel{ 84.0f, 408.0f, 693.0f, 574.0f };
        const DecorToolButton row1[] = {
            { DecorActionId::DecalSizeDown,    "SIZE -",  {}, false, false },
            { DecorActionId::DecalSizeUp,      "SIZE +",  {}, false, false },
            { DecorActionId::DecalResetAspect, "1:1",     {}, false, false },
            { DecorActionId::DecalResetPos,    "RST POS", {}, false, false },
            { DecorActionId::DecalResetRot,    "RST ROT", {}, false, false },
            { DecorActionId::DecalConfirm,     "PREVIEW", {}, false, true  },
        };
        int written = emit_row(panel, 438.0f, 32.0f, row1, 6, 0);
        if (max_btns >= 14) {
            const DecorToolButton row2[] = {
                { DecorActionId::DecalPanL,  "PAN <",  {}, false, false },
                { DecorActionId::DecalPanR,  "PAN >",  {}, false, false },
                { DecorActionId::DecalPanU,  "PAN ^",  {}, false, false },
                { DecorActionId::DecalPanD,  "PAN v",  {}, false, false },
                { DecorActionId::DecalYawL,  "YAW <",  {}, false, false },
                { DecorActionId::DecalYawR,  "YAW >",  {}, false, false },
                { DecorActionId::DecalRollL, "ROLL <", {}, false, false },
                { DecorActionId::DecalRollR, "ROLL >", {}, false, false },
            };
            written += emit_row(panel, 476.0f, 28.0f, row2, 8, written);
        }
        return written;
    }

    if (mode == DecorationEditMode::DecalPreview) {
        /* Sits cleanly on the seam below row 0 of the 10-slot tray (y=414..490). */
        const UiSubRect panel{ 84.0f, 490.0f, 693.0f, 574.0f };
        const DecorToolButton spec[] = {
            { DecorActionId::DecalResetPos, "RST POS",     {}, false, false },
            { DecorActionId::DecalResetRot, "RST ROT",     {}, false, false },
            { DecorActionId::DecalConfirm,  "APPLY DECAL", {}, false, true  },
        };
        return emit_row(panel, 522.0f, 36.0f, spec, 3);
    }

    return 0;
}

DecorActionId hit_test_decoration_toolbar(DecorationEditMode mode, uint32_t flip_flags,
                                          float vx, float vy)
{
    DecorToolButton btns[16]{};
    const int n = build_decoration_toolbar(mode, flip_flags, btns, 16, nullptr);
    for (int i = 0; i < n; i++) {
        if (point_in_subrect(btns[i].rect, vx, vy)) {
            return btns[i].action;
        }
    }
    return DecorActionId::None;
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
inline const overed::SkuDescriptor& active_acv_ui_sku()
{
    return overed::active_sku_for_title(overed::TitleId::Acv);
}
#define kAddrAppMenuSystemPtr (active_acv_ui_sku().ui_mouse.app_menu_system_ptr_ea)
#define kAddrMgrTickFunc      (active_acv_ui_sku().ui_mouse.mgr_tick_fn_ea)
#define kAddrLockSightMgrUpd  (active_acv_ui_sku().ui_mouse.locksight_mgr_update_ea)
constexpr uint32_t kMgrSubObjOffset      = 0x21A8u;

constexpr unsigned kPadCross    = 0x4000u;
constexpr unsigned kPadCircle   = 0x2000u;
constexpr unsigned kPadTriangle = 0x1000u;
constexpr unsigned kPadSquare   = 0x8000u;
constexpr unsigned kPadL1       = 0x0400u;
constexpr unsigned kPadR1       = 0x0800u;
constexpr unsigned kPadL2       = 0x0100u;
constexpr unsigned kPadR2       = 0x0200u;
constexpr unsigned kPadL3       = 0x0002u;
constexpr unsigned kPadR3       = 0x0004u;
constexpr unsigned kPadUp       = 0x0010u;
constexpr unsigned kPadRight    = 0x0020u;
constexpr unsigned kPadDown     = 0x0040u;
constexpr unsigned kPadLeft     = 0x0080u;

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
    const auto& te = active_acv_ui_sku().toc_elf;
    return vt >= te.vtable_lo && vt < te.vtable_hi && (vt & 3u) == 0u;
}

inline bool valid_opd_ptr(uint32_t opd)
{
    const auto& te = active_acv_ui_sku().toc_elf;
    return opd >= te.opd_lo && opd < te.opd_hi && (opd & 3u) == 0u;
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

#define kVtWorldMissionMapDialog (active_acv_ui_sku().ui_mouse.vt_world_mission_map_dialog)
#define kVtShortKeyGuide         (active_acv_ui_sku().ui_mouse.vt_short_key_guide)
#define kVtKeyGuideModal         (active_acv_ui_sku().ui_mouse.vt_key_guide_modal)
#define kVtEmblemPieceSelect     (active_acv_ui_sku().ui_mouse.vt_emblem_piece_select)
#define kVtEmblemSelect          (active_acv_ui_sku().ui_mouse.vt_emblem_select)
#define kVtEmblemLayerList       (active_acv_ui_sku().ui_mouse.vt_emblem_layer_list)
#define kVtDecalLayerList        (active_acv_ui_sku().ui_mouse.vt_decal_layer_list)
#define kVtDecalSetScene         (active_acv_ui_sku().ui_mouse.vt_decal_set_scene)
#define kVtDecalSetOkCancel      (active_acv_ui_sku().ui_mouse.vt_decal_set_ok_cancel)
#define kVtPaintBaseDialog       (active_acv_ui_sku().ui_mouse.vt_paint_base_dialog)
#define kVtGridCtrlEx            (active_acv_ui_sku().ui_mouse.vt_grid_ctrl_ex)
#define kVtSceneScriptMessageMap (active_acv_ui_sku().ui_mouse.vt_scene_script_message_map)
#define kFnList2DGetCursorRect   (active_acv_ui_sku().ui_mouse.fn_list2d_get_cursor_rect_ea)
#define kFnList1DGetCursorRect   (active_acv_ui_sku().ui_mouse.fn_list1d_get_cursor_rect_ea)
#define kFnShortKeyGuideDraw     (active_acv_ui_sku().ui_mouse.fn_short_key_guide_draw_ea)
#define kFnDecalSetUpdate        (active_acv_ui_sku().ui_mouse.fn_decal_set_update_ea)
#define kFnEmblemEditUpdate      (active_acv_ui_sku().ui_mouse.fn_emblem_edit_update_ea)
#define kFnDecalPasteUpdate      (active_acv_ui_sku().ui_mouse.fn_decal_paste_update_ea)

uint32_t read_obj_toc(uint32_t obj_va, uint32_t vt_off, uint64_t fallback_toc)
{
    if (!valid_guest_ptr(obj_va)) return static_cast<uint32_t>(fallback_toc);
    const uint32_t vt = vm_read32(obj_va);
    if (!valid_vtable_ptr(vt)) return static_cast<uint32_t>(fallback_toc);
    const uint32_t opd = vm_read32(vt + vt_off);
    if (!valid_opd_ptr(opd)) return static_cast<uint32_t>(fallback_toc);
    const uint32_t toc = vm_read32(opd + 4u);
    return (toc >= 0x01C00000u && toc < 0x02000000u) ? toc : static_cast<uint32_t>(fallback_toc);
}

uint32_t call_skg_get_slot_obj(ppu_context* ctx, uint32_t dlg_va, int32_t slot_idx, bool is_icon)
{
    if (!valid_guest_ptr(dlg_va) || slot_idx < 0 || slot_idx >= 5) return 0u;
    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return 0u;
    const uint32_t toc = read_obj_toc(dlg_va, 0x1Cu, ctx->gpr[2]);

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);
    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = dlg_va + 0x154u;
    ctx->gpr[4] = static_cast<int64_t>(slot_idx);
    ctx->lr     = 0x00010000ull;
    if (is_icon) func_00500BB0(ctx);
    else         func_00500AF4(ctx);
    acv_drain_trampoline(ctx);

    const uint32_t obj = static_cast<uint32_t>(ctx->gpr[3]);
    restore_volatiles(ctx, saved);
    return valid_guest_ptr(obj) ? obj : 0u;
}

bool call_skg_set_obj_text(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va, const char16_t* str)
{
    if (!valid_guest_ptr(dlg_va) || !valid_guest_ptr(obj_va) || !str) return false;
    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;
    const uint32_t toc = read_obj_toc(dlg_va, 0x1Cu, ctx->gpr[2]);

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x180ull) & ~0xFull;
    const uint32_t str_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, old_sp);
    size_t i = 0;
    for (; i < 31u && str[i] != 0; ++i) {
        vm_write16(str_ea + static_cast<uint32_t>(i) * 2u, static_cast<uint16_t>(str[i]));
    }
    vm_write16(str_ea + static_cast<uint32_t>(i) * 2u, 0u);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = dlg_va + 0x154u;
    ctx->gpr[4] = obj_va;
    ctx->gpr[5] = str_ea;
    ctx->lr     = 0x00010000ull;
    func_00500FCC(ctx);
    acv_drain_trampoline(ctx);

    const uint32_t ok = static_cast<uint32_t>(ctx->gpr[3]);
    restore_volatiles(ctx, saved);
    return ok != 0u;
}

size_t call_menu_text_get_text(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va,
                               uint16_t* out_buf, size_t max_chars)
{
    if (!valid_guest_ptr(obj_va) || !out_buf || max_chars < 2u) return 0u;
    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return 0u;
    const uint32_t toc = read_obj_toc(dlg_va ? dlg_va : obj_va, 0x1Cu, ctx->gpr[2]);
    const size_t cap = std::min<size_t>(max_chars, 48u);

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x180ull) & ~0xFull;
    const uint32_t buf_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, old_sp);
    for (size_t i = 0; i < cap; ++i) {
        vm_write16(buf_ea + static_cast<uint32_t>(i) * 2u, 0u);
    }

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = obj_va;
    ctx->gpr[4] = buf_ea;
    ctx->gpr[5] = static_cast<uint64_t>(cap);
    ctx->lr     = 0x00010000ull;
    func_0065A0B4(ctx);
    acv_drain_trampoline(ctx);

    size_t len = 0u;
    for (size_t i = 0; i < cap - 1u; ++i) {
        const uint16_t ch = vm_read16(buf_ea + static_cast<uint32_t>(i) * 2u);
        if (ch == 0u) break;
        out_buf[len++] = ch;
    }
    out_buf[len] = 0u;

    restore_volatiles(ctx, saved);
    return len;
}

bool call_guest_decal_set_state(ppu_context* ctx, uint32_t scene_va, int32_t new_state)
{
    if (!valid_guest_ptr(scene_va) || vm_read32(scene_va) != kVtDecalSetScene) return false;
    if (static_cast<int32_t>(vm_read32(scene_va + 0x25Cu)) == new_state) return true;
    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return false;
    const uint32_t toc = read_obj_toc(scene_va, 0x20u, ctx->gpr[2]);

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);
    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = scene_va;
    ctx->gpr[4] = static_cast<int64_t>(new_state);
    ctx->lr     = 0x00010000ull;
    func_0092F940(ctx);
    acv_drain_trampoline(ctx);

    restore_volatiles(ctx, saved);
    return static_cast<int32_t>(vm_read32(scene_va + 0x25Cu)) == new_state;
}

bool trace_enabled();

bool list_allows_direct_set_cur(uint32_t dlg_va, uint32_t obj_va)
{
    if (!valid_guest_ptr(obj_va)) return false;
    const uint32_t ovt = vm_read32(obj_va);
    if (ovt != kVtGridCtrlEx) {
        return list_allows_direct_set_cur_policy(ovt, false, false);
    }
    const uint32_t parent_dlg = dlg_va ? dlg_va : vm_read32(obj_va + 0x0Cu);
    if (!valid_guest_ptr(parent_dlg)) return false;
    const uint32_t pvt      = vm_read32(parent_dlg);
    const uint32_t obj_id   = vm_read32(obj_va + 0x04u);
    const uint32_t scene_va = vm_read32(parent_dlg + 0x164u);
    const bool is_lua_dlg   = (pvt == kVtPaintBaseDialog) || valid_guest_ptr(scene_va);
    if (!is_lua_dlg) {
        return list_allows_direct_set_cur_policy(ovt, false, false);
    }

    bool has_selchange = false;
    uint32_t msg_map = 0u;
    if (valid_guest_ptr(scene_va)) {
        msg_map = vm_read32(scene_va + 0x38u);
        if (valid_guest_ptr(msg_map) && vm_read32(msg_map) == kVtSceneScriptMessageMap) {
            const uint32_t begin = vm_read32(msg_map + 0x18u);
            const uint32_t end   = vm_read32(msg_map + 0x1Cu);
            if (begin <= end && (end - begin) <= 512u * 0xC4u) {
                for (uint32_t p = begin; p + 0xC4u <= end; p += 0xC4u) {
                    if (!valid_guest_ptr(p)) break;
                    const uint32_t mid = vm_read32(p + 0x00u);
                    if ((mid == 0u || mid == obj_id) && vm_read32(p + 0x04u) == 0x0104u) {
                        has_selchange = true;
                        break;
                    }
                }
            }
        }
    }
    /* GridCtrlEx with id==0 inside Lua dialogs (Assemble/Shop/Trade PartsList & CategoryList)
     * updates descriptions/CurSelPartsIndex via OnBtnAccel D-Pad events, not SetCur. Fail closed
     * whenever no explicit 0x0104 selchange handler is registered on this dialog's message map. */
    const bool allow = list_allows_direct_set_cur_policy(ovt, true, has_selchange && obj_id != 0u);
    if (trace_enabled()) {
        static uint32_t s_last_obj = 0u;
        if (s_last_obj != obj_va) {
            s_last_obj = obj_va;
            std::printf("[ACV-UiMouse] grid_policy dlg=0x%08X pvt=0x%08X obj=0x%08X id=%u scene=0x%08X map=0x%08X has104=%d -> allow=%d\n",
                        parent_dlg, pvt, obj_va, obj_id, scene_va, msg_map,
                        has_selchange ? 1 : 0, allow ? 1 : 0);
            std::fflush(stdout);
        }
    }
    return allow;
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

void call_guest_emblem_scrollbar_set(ppu_context* ctx, uint32_t dlg_va, uint32_t scrollbar_va,
                                     int32_t total_rows, int32_t vis_rows, int32_t top_row)
{
    if (!valid_guest_ptr(dlg_va) || !valid_guest_ptr(scrollbar_va)) return;
    if (total_rows <= 0 || vis_rows <= 0) return;
    const uint32_t dvt = vm_read32(dlg_va);
    if (!valid_vtable_ptr(dvt)) return;
    const uint32_t opd20 = vm_read32(dvt + 0x20u);
    if (!valid_opd_ptr(opd20)) return;
    const uint32_t toc = vm_read32(opd20 + 4u);
    if (toc < 0x01C00000u || toc >= 0x02000000u) return;

    const uint64_t old_sp = ctx->gpr[1];
    if (old_sp < 0x00020000ull || old_sp > 0xE0000000ull) return;

    PpuCallSave saved{};
    save_volatiles(ctx, &saved);

    const uint64_t new_sp = (old_sp - 0x140ull) & ~0xFull;
    vm_write64(new_sp, old_sp);

    ctx->gpr[1] = new_sp;
    ctx->gpr[2] = toc;
    ctx->gpr[3] = scrollbar_va;
    ctx->gpr[4] = static_cast<uint64_t>(static_cast<int64_t>(total_rows));
    ctx->gpr[5] = static_cast<uint64_t>(static_cast<int64_t>(vis_rows));
    ctx->gpr[6] = static_cast<uint64_t>(static_cast<int64_t>(std::max<int32_t>(0, top_row)));
    ctx->lr     = 0x00010000ull;
    func_004F0924(ctx);
    acv_drain_trampoline(ctx);

    restore_volatiles(ctx, saved);
}

bool call_guest_list_set_cur_unchecked(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va,
                                       ListCtrlKind kind, int32_t target_col, int32_t target_row)
{
    if (!valid_guest_ptr(obj_va)) return false;
    if (dlg_va != 0u && vm_read32(obj_va + 0x0Cu) != dlg_va) return false;
    if (detect_list_ctrl_kind(obj_va) != kind) return false;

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

bool call_guest_list_set_cur(ppu_context* ctx, uint32_t dlg_va, uint32_t obj_va,
                             ListCtrlKind kind, int32_t target_col, int32_t target_row)
{
    if (!list_allows_direct_set_cur(dlg_va, obj_va)) return false;
    return call_guest_list_set_cur_unchecked(ctx, dlg_va, obj_va, kind, target_col, target_row);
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
    unsigned wheel_mods     = 0u;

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

    /* Tracks an unchecked GridCtrlEx pre-step whose synthetic D-Pad tick has not yet
     * landed in Lua's OnBtnAccel handler. Restores orig_col/orig_row if hover nav
     * cancels, wheel scrolls, or LMB targets the pre-stepped row before sync lands. */
    struct PrestepGuard {
        bool         active   = false;
        uint32_t     dlg_va   = 0u;
        uint32_t     obj_va   = 0u;
        ListCtrlKind kind     = ListCtrlKind::None;
        int32_t      orig_col = 0;
        int32_t      orig_row = 0;
        int32_t      pre_col  = 0;
        int32_t      pre_row  = 0;
    };
    PrestepGuard prestep{};

    /* Closed-loop L1/R1 tab stepper for Assembly Data (Ac45DesignDialog, vt=0x01B1AA98)
     * USER 01..USER 04 / TRADE / ALL tabs. */
    struct Ac45TabNav {
        bool     active      = false;
        uint32_t dlg_va      = 0u;
        int32_t  target_tab  = -1;
        int32_t  last_tab    = -1;
        int      steps_left  = 0;
        int      stall_count = 0;
    };
    Ac45TabNav ac45_tab_nav{};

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

    /* Active Decoration Canvas Mode (EmblemEditScene / DecalPasteScene). */
    std::atomic<uint8_t>  decor_mode{0};
    std::atomic<uint64_t> last_decor_us{0};
    std::atomic<int32_t>  emblem_submode{-1};
    std::atomic<uint64_t> last_emblem_scene_us{0};
    uint32_t              decor_scene_va       = 0u;
    DecorationOverlayState decor_overlay{};
    float                 decor_accum_dx       = 0.0f;
    float                 decor_accum_dy       = 0.0f;
    float                 decor_accum_sx       = 0.0f;
    float                 decor_accum_sy       = 0.0f;
    float                 decor_accum_ang      = 0.0f;
    bool                  decor_snap_15deg     = false;
    DecorActionId         pending_decor_action = DecorActionId::None;
    unsigned              pending_decor_mods   = 0u;

    /* Live native ShortKeyGuide top header bar tracker (vt=0x01B1BB88). */
    std::atomic<uint64_t> last_top_bar_us{0};
    TopBarGuideState      top_bar{};
    int32_t               last_top_bar_trace_slots = -1;
    uint32_t              last_top_bar_trace_bits  = 0u;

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
    uint32_t active_dlg_va            = 0;
    uint64_t sweep_start_us           = 0;
    uint32_t prev_top_dlg             = 0;
    uint32_t cur_top_dlg              = 0;
    uint32_t cur_top_focused_dlg      = 0;
    bool     cur_has_active_emblem_sl = false;
    bool     prev_has_active_emblem_sl = false;
    uint32_t seen_dlgs[256]{};
    int      seen_cnt                 = 0;
    /* Live DecalSetScene (vt=0x01B44E00) state for unified 10-slot + OK/Cancel mouse focus. */
    uint32_t decal_set_scene          = 0;
    uint32_t decal_set_slots          = 0;
    uint32_t decal_set_picker         = 0;
    uint32_t decal_set_ok             = 0;
    int32_t  decal_set_state          = -1;
    uint64_t decal_set_us             = 0;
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
    g_ui_mouse.wheel_mods     = 0u;
    g_ui_mouse.nav = UiMouseState::LuaListNav{};
    g_ui_mouse.ac45_tab_nav = UiMouseState::Ac45TabNav{};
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

#define kVtMessageBoxDialog    (active_acv_ui_sku().ui_mouse.vt_message_box_dialog)
#define kVtOptionDialog        (active_acv_ui_sku().ui_mouse.vt_option_dialog)
#define kVtAc45DesignDialog    (active_acv_ui_sku().ui_mouse.vt_ac45_design_dialog)
#define kVtShopBuyCustomDialog (active_acv_ui_sku().ui_mouse.vt_shop_buy_custom_dialog)
#define kVtSliderCtrl          (active_acv_ui_sku().ui_mouse.vt_slider_ctrl)
#define kVtSubDialogContainer  (active_acv_ui_sku().ui_mouse.vt_sub_dialog_container)
#define kVtSubButton           (active_acv_ui_sku().ui_mouse.vt_sub_button)

int32_t read_ac45_design_cur_tab(uint32_t dlg_va)
{
    if (!valid_guest_ptr(dlg_va) || vm_read32(dlg_va) != kVtAc45DesignDialog) return -1;
    const uint32_t dmgr = vm_read32(dlg_va + 0x5E8u);
    if (!valid_guest_ptr(dmgr)) return -1;
    const uint32_t inner = vm_read32(dmgr + 0x04u);
    if (!valid_guest_ptr(inner)) return -1;
    const int32_t tab = static_cast<int32_t>(vm_read32(inner + 0x41E4u));
    return (tab >= 0 && tab < 6) ? tab : -1;
}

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
    std::vector<uint32_t>  sub_dialogs;
    std::vector<bool>      direct_orphan_cand;
    std::vector<bool>      direct_has_subdlg;
    std::vector<UiSubRect> focused_subdlg_rects;
    bool                   has_slider_or_palette_grid = false;
    bool                   has_hcarousel_bar          = false;
    UiSubRect              hcarousel_rect{};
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
                    if (is_focused) {
                        float sdl = 0.0f, sdt = 0.0f, sdr = 0.0f, sdb = 0.0f;
                        if (call_guest_get_rect(ctx, obj_va, &sdl, &sdt, &sdr, &sdb) &&
                            sdr > sdl + 16.0f && sdb > sdt + 16.0f) {
                            focused_subdlg_rects.push_back(UiSubRect{
                                xf.tx + sdl * xf.sx, xf.ty + sdt * xf.sy,
                                xf.tx + sdr * xf.sx, xf.ty + sdb * xf.sy
                            });
                        }
                    }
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
            has_slider_or_palette_grid = true;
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
            /* Guard against overlapping unfocused grids hidden behind a focused composite
             * sub-dialog (e.g. @ColorSetGlidCtrlList behind @TeamColorSetDialog). */
            if (!is_focused && !focused_subdlg_rects.empty()) {
                bool obscured = false;
                for (const auto& srct : focused_subdlg_rects) {
                    const float ix0 = std::max(sl, srct.left);
                    const float iy0 = std::max(st, srct.top);
                    const float ix1 = std::min(sr, srct.right);
                    const float iy1 = std::min(sb, srct.bottom);
                    if (ix1 > ix0 && iy1 > iy0 &&
                        ((ix1 - ix0) * (iy1 - iy0)) >= 0.70f * (rw * rh)) {
                        obscured = true;
                        break;
                    }
                }
                if (obscured) continue;
            }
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
                /* Companion unfocused circular horizontal bar (e.g. Assembly/Shop/Paint top part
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
                if (list_kind == ListCtrlKind::List2D && !is_hcarousel) {
                    has_slider_or_palette_grid = true;
                }
                if (is_hcarousel) {
                    has_hcarousel_bar = true;
                    hcarousel_rect    = UiSubRect{ sl, st, sr, sb };
                }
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
            } else if (vt == kVtShopBuyCustomDialog && obj_id == 1251 &&
                       rw >= 300.0f && rh >= 20.0f && rh <= 56.0f) {
                /* Shop customizable part buy dialog ("Buy <part>?", e.g. KO-4T5):
                 * row id=1251 ("< Type: Power / Rapid / Accuracy >") switches performance
                 * specialization via D-Pad Left / Right rather than Cross. */
                h.is_lr_stepper = true;
                h.lr_left_x     = sl + rw * 0.56f;
                h.lr_right_x    = sl + rw * 0.94f;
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

    /* Synthesize clickable virtual buttons over native static tab/category headers in
     * Emblem/Paint menus that ACV originally bound strictly to L1/R1 or D-Pad Left/Right. */
    if (vt == kVtEmblemPieceSelect && out.size() > start_count) {
        /* PieceSelect_bar (83,130,692,151) flanking string_PieceCategory (261..514): L1 / R1 page switch. */
        UiWidgetHit prev_cat{};
        prev_cat.dlg_va            = dlg_va;
        prev_cat.left              = xf.tx + 83.0f  * xf.sx;
        prev_cat.top               = xf.ty + 122.0f * xf.sy;
        prev_cat.right             = xf.tx + 260.0f * xf.sx;
        prev_cat.bottom            = xf.ty + 154.0f * xf.sy;
        prev_cat.synthetic_pad_bit = kPadL1;
        out.push_back(prev_cat);

        UiWidgetHit next_cat{};
        next_cat.dlg_va            = dlg_va;
        next_cat.left              = xf.tx + 514.0f * xf.sx;
        next_cat.top               = xf.ty + 122.0f * xf.sy;
        next_cat.right             = xf.tx + 692.0f * xf.sx;
        next_cat.bottom            = xf.ty + 154.0f * xf.sy;
        next_cat.synthetic_pad_bit = kPadR1;
        out.push_back(next_cat);
    }
    if (vt == kVtAc45DesignDialog && out.size() > start_count) {
        /* Assembly Data (AC Data) top tab strip: USER 01..USER 04 / TRADE / ALL (indices 0..5).
         * Tab CMenuObj pointers live at dlg+0x5F4+i*4; fall back to measured 720p geometry. */
        const int32_t cur_tab = read_ac45_design_cur_tab(dlg_va);
        for (int i = 0; i < 6; ++i) {
            const uint32_t tab_obj = vm_read32(dlg_va + 0x5F4u + static_cast<uint32_t>(i) * 4u);
            float tl = 0.0f, tt = 0.0f, tr = 0.0f, tb = 0.0f;
            bool ok = false;
            if (valid_guest_ptr(tab_obj) && call_guest_get_rect(ctx, tab_obj, &tl, &tt, &tr, &tb)) {
                const float sl = xf.tx + tl * xf.sx;
                const float st = xf.ty + tt * xf.sy;
                const float sr = xf.tx + tr * xf.sx;
                const float sb = xf.ty + tb * xf.sy;
                if (sr > sl + 40.0f && sb > st + 16.0f && sl >= 0.0f && sr <= 1280.0f && st >= 60.0f && sb <= 220.0f) {
                    tl = sl; tt = st; tr = sr; tb = sb;
                    ok = true;
                }
            }
            if (!ok) {
                tl = xf.tx + (82.0f + static_cast<float>(i) * 163.0f) * xf.sx;
                tt = xf.ty + 114.0f * xf.sy;
                tr = xf.tx + (217.0f + static_cast<float>(i) * 163.0f) * xf.sx;
                tb = xf.ty + 158.0f * xf.sy;
            }
            UiWidgetHit tab{};
            tab.dlg_va              = dlg_va;
            tab.obj_va              = tab_obj;
            tab.id                  = 9900 + i;
            tab.left                = tl;
            tab.top                 = tt;
            tab.right               = tr;
            tab.bottom              = tb;
            tab.focused             = (cur_tab == i);
            tab.synthetic_tab_index = static_cast<int8_t>(i);
            out.push_back(tab);
        }
    }
    if (has_slider_or_palette_grid && out.size() > start_count) {
        /* Bottom-left Color Palette box in Coloring (ColoringColorSet / ColoringColorRGB) and
         * Emblem (@PaintColorRGB / @PaintColorHSV / @PresetColorItem / @UserColorItem):
         * right top header "Change Color Set [R]" cycles palette tabs via Triangle (0x1000). */
        float pal_l = 1280.0f, pal_t = 720.0f, pal_r = 0.0f, pal_b = 0.0f;
        for (size_t i = start_count; i < out.size(); ++i) {
            const auto& w = out[i];
            if (!w.is_slider && w.list_kind != ListCtrlKind::List2D) continue;
            if (w.left < pal_l) pal_l = w.left;
            if (w.top < pal_t) pal_t = w.top;
            if (w.right > pal_r) pal_r = w.right;
            if (w.bottom > pal_b) pal_b = w.bottom;
        }
        if (pal_l >= 60.0f && pal_l <= 240.0f && pal_r >= 520.0f && pal_r <= 720.0f &&
            pal_t >= 430.0f && pal_b <= 640.0f) {
            UiWidgetHit sw_tab{};
            sw_tab.dlg_va            = dlg_va;
            sw_tab.left              = std::clamp(pal_r - 228.0f, pal_l + 180.0f, 700.0f);
            sw_tab.top               = std::clamp(pal_t - 36.0f, 380.0f, 600.0f);
            sw_tab.right             = std::clamp(pal_r + 12.0f, sw_tab.left + 40.0f, 710.0f);
            sw_tab.bottom            = std::clamp(pal_t - 4.0f, sw_tab.top + 14.0f, 620.0f);
            sw_tab.synthetic_pad_bit = kPadTriangle;
            out.push_back(sw_tab);
        }
    }
    if (has_hcarousel_bar && hcarousel_rect.right > hcarousel_rect.left + 100.0f) {
        /* Flanking < and > arrows on @ColoringTop1 / Assembly / Shop horizontal part bar. */
        const float cy_t = hcarousel_rect.top;
        const float cy_b = hcarousel_rect.bottom;
        if (hcarousel_rect.left >= 32.0f) {
            UiWidgetHit left_arr{};
            left_arr.dlg_va            = dlg_va;
            left_arr.left              = std::max(0.0f, hcarousel_rect.left - 32.0f);
            left_arr.top               = cy_t;
            left_arr.right             = hcarousel_rect.left - 2.0f;
            left_arr.bottom            = cy_b;
            left_arr.synthetic_pad_bit = kPadLeft;
            out.push_back(left_arr);
        }
        if (hcarousel_rect.right <= 1248.0f) {
            UiWidgetHit right_arr{};
            right_arr.dlg_va            = dlg_va;
            right_arr.left              = hcarousel_rect.right + 2.0f;
            right_arr.top               = cy_t;
            right_arr.right             = std::min(1280.0f, hcarousel_rect.right + 32.0f);
            right_arr.bottom            = cy_b;
            right_arr.synthetic_pad_bit = kPadRight;
            out.push_back(right_arr);
        }
    }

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

void sync_decal_set_focus_for_target(ppu_context* ctx,
                                     uint32_t scene_va,
                                     uint32_t dlg_slots,
                                     uint32_t dlg_ok,
                                     uint32_t target_dlg)
{
    if (scene_va == 0u || target_dlg == 0u) return;
    if (target_dlg == dlg_ok) {
        call_guest_decal_set_state(ctx, scene_va, 2);
    } else if (target_dlg == dlg_slots) {
        call_guest_decal_set_state(ctx, scene_va, 0);
    }
}

void process_active_dialog(ppu_context* ctx, uint32_t tag, uint32_t active_dlg,
                           const std::vector<UiWidgetHit>& widgets, bool is_modal = false,
                           uint32_t decal_set_scene = 0u,
                           uint32_t decal_set_slots = 0u,
                           uint32_t decal_set_ok    = 0u)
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
                const uint32_t ovt = valid_guest_ptr(w.obj_va) ? vm_read32(w.obj_va) : 0u;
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
    bool         start_ac45_tab_nav = false;
    UiMouseState::Ac45TabNav new_ac45_tab_nav{};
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
        sync_decal_set_focus_for_target(ctx, decal_set_scene, decal_set_slots, decal_set_ok, clicked_dlg_va);

        if (target.synthetic_tab_index >= 0) {
            /* Clickable Assembly Data tab (USER 01..ALL): step via shortest-path L1/R1. */
            start_ac45_tab_nav           = true;
            new_ac45_tab_nav.active      = true;
            new_ac45_tab_nav.dlg_va      = clicked_dlg_va;
            new_ac45_tab_nav.target_tab  = target.synthetic_tab_index;
            new_ac45_tab_nav.last_tab    = -1;
            new_ac45_tab_nav.steps_left  = 8;
            new_ac45_tab_nav.stall_count = 0;
            clicked_obj_va               = 0u;
        } else if (target.synthetic_pad_bit != 0u) {
            /* Virtual action hit rect over static ACV tab/category header (e.g. L1/R1 or < / >):
             * enqueue pad pulse directly without stealing native widget focus. */
            direct_pad_bit = target.synthetic_pad_bit;
            clicked_obj_va = 0u;
        } else if (target.is_slider) {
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
             * stepping delay. For Lua GridCtrlEx lists (Shop/Assembly, allow==0), pre-jump to
             * 1 step before target and let one native D-Pad step fire OnBtnAccel before confirm. */
            const uint32_t clicked_dlg_vt = valid_guest_ptr(clicked_dlg_va) ? vm_read32(clicked_dlg_va) : 0u;
            const unsigned confirm_bit    = dialog_confirm_pad_bit(clicked_dlg_vt);
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            int32_t cur_c = 0, cur_r = 0, tot_c = 1, tot_r = 1, disp_c = 0, disp_r = 0;
            read_live_list_pos(clicked_obj_va, clicked_list_kind,
                               &cur_c, &cur_r, &tot_c, &tot_r, &disp_c, &disp_r);
            /* If an earlier unchecked GridCtrlEx pre-step never received its D-Pad tick,
             * C++ cur_r holds pre_r while Lua CurSelPartsIndex still holds orig_r. Restore
             * orig_r before checking cur_r == clicked_row so LMB never confirms the wrong item! */
            {
                UiMouseState::PrestepGuard ps{};
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    ps = g_ui_mouse.prestep;
                }
                if (ps.active && ps.obj_va == clicked_obj_va &&
                    cur_c == ps.pre_col && cur_r == ps.pre_row) {
                    call_guest_list_set_cur_unchecked(ctx, ps.dlg_va, ps.obj_va, ps.kind,
                                                      ps.orig_col, ps.orig_row);
                    cur_c = ps.orig_col;
                    cur_r = ps.orig_row;
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    g_ui_mouse.prestep = UiMouseState::PrestepGuard{};
                }
            }
            int32_t anchor_c = disp_c;
            int32_t anchor_r = disp_r;
            has_active_view_lock(clicked_obj_va, &anchor_c, &anchor_r);
            if (cur_c == clicked_col && cur_r == clicked_row) {
                direct_pad_bit = confirm_bit;
            } else if (call_guest_list_set_cur(ctx, clicked_dlg_va, clicked_obj_va,
                                               clicked_list_kind, clicked_col, clicked_row)) {
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    set_view_lock_locked(clicked_dlg_va, clicked_obj_va, clicked_list_kind,
                                         anchor_c, anchor_r, clicked_col, clicked_row,
                                         tot_c, tot_r, t_now);
                }
                apply_guest_list_disp_cur(clicked_obj_va, clicked_list_kind, anchor_c, anchor_r);
                direct_pad_bit = confirm_bit;
            } else {
                int pre_c = cur_c, pre_r = cur_r;
                if (!list_allows_direct_set_cur(clicked_dlg_va, clicked_obj_va)) {
                    const int32_t orig_c = cur_c;
                    const int32_t orig_r = cur_r;
                    if (compute_list_prestep_pos(cur_c, cur_r, clicked_col, clicked_row,
                                                 tot_c, target.circular_x, tot_r, target.circular_y,
                                                 &pre_c, &pre_r) &&
                        call_guest_list_set_cur_unchecked(ctx, clicked_dlg_va, clicked_obj_va,
                                                          clicked_list_kind, pre_c, pre_r)) {
                        cur_c = pre_c;
                        cur_r = pre_r;
                        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                        g_ui_mouse.prestep = { true, clicked_dlg_va, clicked_obj_va, clicked_list_kind,
                                               orig_c, orig_r, pre_c, pre_r };
                    }
                    {
                        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                        set_view_lock_locked(clicked_dlg_va, clicked_obj_va, clicked_list_kind,
                                             anchor_c, anchor_r, cur_c, cur_r,
                                             tot_c, tot_r, t_now);
                    }
                    apply_guest_list_disp_cur(clicked_obj_va, clicked_list_kind, anchor_c, anchor_r);
                }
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
            const uint32_t clicked_dlg_vt = valid_guest_ptr(clicked_dlg_va) ? vm_read32(clicked_dlg_va) : 0u;
            if (vm_read32(clicked_dlg_va + 0x74u) != clicked_obj_va) {
                call_guest_set_focus(ctx, clicked_dlg_va, clicked_obj_va);
            }
            direct_pad_bit = dialog_confirm_pad_bit(clicked_dlg_vt);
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
        if (!target.is_hcarousel && target.synthetic_pad_bit == 0u && target.synthetic_tab_index < 0) {
            const uint32_t target_dlg = target.dlg_va ? target.dlg_va : active_dlg;
            sync_decal_set_focus_for_target(ctx, decal_set_scene, decal_set_slots, decal_set_ok, target_dlg);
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
                /* If a prior unchecked hover pre-step hasn't landed its D-Pad tick yet,
                 * treat orig_c/orig_r as the true Lua-synced cursor so hovering onto pre_r
                 * or back onto orig_r never strands C++ out of sync with Lua! */
                int32_t synced_c = cur_c;
                int32_t synced_r = cur_r;
                bool had_unsynced_prestep = false;
                UiMouseState::PrestepGuard ps_hover{};
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    ps_hover = g_ui_mouse.prestep;
                }
                if (ps_hover.active && ps_hover.obj_va == target.obj_va &&
                    cur_c == ps_hover.pre_col && cur_r == ps_hover.pre_row) {
                    synced_c = ps_hover.orig_col;
                    synced_r = ps_hover.orig_row;
                    had_unsynced_prestep = true;
                }
                int32_t anchor_c = disp_c;
                int32_t anchor_r = disp_r;
                has_active_view_lock(target.obj_va, &anchor_c, &anchor_r);

                if (synced_c != target.cell_col || synced_r != target.cell_row) {
                    if (!target.list_scrolling &&
                        call_guest_list_set_cur(ctx, target_dlg, target.obj_va,
                                                target.list_kind, target.cell_col, target.cell_row)) {
                        {
                            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                            g_ui_mouse.prestep = UiMouseState::PrestepGuard{};
                            set_view_lock_locked(target_dlg, target.obj_va, target.list_kind,
                                                 anchor_c, anchor_r,
                                                 target.cell_col, target.cell_row,
                                                 tot_c, tot_r, t_now);
                        }
                        apply_guest_list_disp_cur(target.obj_va, target.list_kind, anchor_c, anchor_r);
                        cancel_hover_nav = true;
                    } else if (!target.list_scrolling &&
                               (!list_allows_direct_set_cur(target_dlg, target.obj_va) ||
                                should_hover_select_list_cell(target.shifts_view, target.list_scrolling))) {
                        if (!list_allows_direct_set_cur(target_dlg, target.obj_va)) {
                            int pre_c = synced_c, pre_r = synced_r;
                            if (compute_list_prestep_pos(synced_c, synced_r, target.cell_col, target.cell_row,
                                                         tot_c, target.circular_x, tot_r, target.circular_y,
                                                         &pre_c, &pre_r) &&
                                call_guest_list_set_cur_unchecked(ctx, target_dlg, target.obj_va,
                                                                  target.list_kind, pre_c, pre_r)) {
                                cur_c = pre_c;
                                cur_r = pre_r;
                                std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                                g_ui_mouse.prestep = { true, target_dlg, target.obj_va, target.list_kind,
                                                       synced_c, synced_r, pre_c, pre_r };
                            } else if (had_unsynced_prestep) {
                                /* Target is 1 step away from synced_r: restore synced_r so 1 D-Pad step lands on target. */
                                call_guest_list_set_cur_unchecked(ctx, target_dlg, target.obj_va,
                                                                  target.list_kind, synced_c, synced_r);
                                cur_c = synced_c;
                                cur_r = synced_r;
                                std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                                g_ui_mouse.prestep = UiMouseState::PrestepGuard{};
                            }
                            {
                                std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                                set_view_lock_locked(target_dlg, target.obj_va, target.list_kind,
                                                     anchor_c, anchor_r, cur_c, cur_r,
                                                     tot_c, tot_r, t_now);
                            }
                            apply_guest_list_disp_cur(target.obj_va, target.list_kind, anchor_c, anchor_r);
                        }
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
            if (scroll_obj != 0u) {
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
                wheel_consumed   = true;
                cancel_hover_nav = true;
            }
        }
    }

    /* If hover nav is being cancelled (leaving list, hovering another widget, wheel scroll,
     * or RMB back) while an unchecked GridCtrlEx pre-step never received its D-Pad tick,
     * restore C++ cursor to orig_col/orig_row so C++ and Lua CurSelPartsIndex stay in sync. */
    if ((cancel_hover_nav || did_rclick || wheel_consumed) && !start_nav) {
        UiMouseState::PrestepGuard ps_restore{};
        {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            if (g_ui_mouse.prestep.active &&
                !(g_ui_mouse.nav.active && g_ui_mouse.nav.then_cross)) {
                ps_restore = g_ui_mouse.prestep;
                g_ui_mouse.prestep = UiMouseState::PrestepGuard{};
            }
        }
        if (ps_restore.active && valid_guest_ptr(ps_restore.obj_va)) {
            int32_t lc = 0, lr = 0, tc = 1, tr = 1, dc = 0, dr = 0;
            read_live_list_pos(ps_restore.obj_va, ps_restore.kind, &lc, &lr, &tc, &tr, &dc, &dr);
            if (lc == ps_restore.pre_col && lr == ps_restore.pre_row) {
                call_guest_list_set_cur_unchecked(ctx, ps_restore.dlg_va, ps_restore.obj_va,
                                                  ps_restore.kind, ps_restore.orig_col, ps_restore.orig_row);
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
            const uint32_t active_vt = valid_guest_ptr(active_dlg) ? vm_read32(active_dlg) : 0u;
            clear_pulses_locked();
            g_ui_mouse.pulses.enqueue(dialog_cancel_pad_bit(active_vt), 2, 2);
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
            } else if (start_ac45_tab_nav) {
                clear_pulses_locked();
                g_ui_mouse.ac45_tab_nav = new_ac45_tab_nav;
            } else if (direct_pad_bit != 0u) {
                clear_pulses_locked();
                if (clicked_obj_va != 0u) {
                    g_ui_mouse.confirm_active = true;
                    g_ui_mouse.confirm_dlg    = clicked_dlg_va;
                    g_ui_mouse.confirm_obj    = clicked_obj_va;
                }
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
                    if (g_ui_mouse.prestep.active && g_ui_mouse.prestep.obj_va == c_obj) {
                        g_ui_mouse.prestep = UiMouseState::PrestepGuard{};
                    }
                    if (fire_cross) {
                        const uint32_t c_dlg_vt = valid_guest_ptr(c_dlg) ? vm_read32(c_dlg) : 0u;
                        g_ui_mouse.confirm_active = true;
                        g_ui_mouse.confirm_dlg    = c_dlg;
                        g_ui_mouse.confirm_obj    = c_obj;
                        g_ui_mouse.pulses.enqueue(dialog_confirm_pad_bit(c_dlg_vt), 2, 2);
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

        /* Service active Assembly Data L1/R1 tab stepper one verified pulse at a time. */
        if (g_ui_mouse.ac45_tab_nav.active) {
            if (g_ui_mouse.ac45_tab_nav.dlg_va != active_dlg) {
                g_ui_mouse.ac45_tab_nav = UiMouseState::Ac45TabNav{};
            } else if (g_ui_mouse.pulses.empty() && g_ui_mouse.held_pad_bits == 0u) {
                const int32_t cur_tab = read_ac45_design_cur_tab(active_dlg);
                if (cur_tab < 0 || cur_tab == g_ui_mouse.ac45_tab_nav.target_tab) {
                    g_ui_mouse.ac45_tab_nav = UiMouseState::Ac45TabNav{};
                } else {
                    if (cur_tab == g_ui_mouse.ac45_tab_nav.last_tab) {
                        g_ui_mouse.ac45_tab_nav.stall_count++;
                    } else {
                        g_ui_mouse.ac45_tab_nav.stall_count = 0;
                    }
                    if (g_ui_mouse.ac45_tab_nav.steps_left <= 0 ||
                        g_ui_mouse.ac45_tab_nav.stall_count >= 5) {
                        g_ui_mouse.ac45_tab_nav = UiMouseState::Ac45TabNav{};
                    } else {
                        const int fwd = (g_ui_mouse.ac45_tab_nav.target_tab - cur_tab + 6) % 6;
                        const int bwd = 6 - fwd;
                        const unsigned tab_bit = (fwd <= bwd) ? kPadR1 : kPadL1;
                        g_ui_mouse.ac45_tab_nav.last_tab = cur_tab;
                        g_ui_mouse.ac45_tab_nav.steps_left--;
                        g_ui_mouse.pulses.enqueue(tab_bit, 2, 2);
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

    /* Active Emblem Piece Edit / Decal Paste canvas mode owns mouse interaction while live
     * (prevents background static/stale dialogs from stealing pulses). */
    const uint64_t decor_us = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
    if (g_ui_mouse.decor_mode.load(std::memory_order_acquire) != 0u &&
        decor_us != 0u && t_now >= decor_us && (t_now - decor_us) < 60000ull) {
        return;
    }

    /* Fix scrollbar thumb snap-back on EmblemPieceSelect (0x01B1B380), EmblemSelect /
     * DecalTexPickup1 (0x01B44F88), and EmblemLayerList (0x01B45AE0): their Update computes
     * scrollbar top from cur (+0x04) instead of disp_cur (+0x08). Re-sync scrollbar from active
     * mouse view_lock disp_cur! */
    const uint32_t dlg_vt = vm_read32(dlg_va);

    /* While EmblemEditScene is in submode 0 (Basic Pieces grid active), the dimmed RGB/HSV
     * color palette pane below it (vt=0x01B1D418) stays visible and updates later in the frame
     * sweep — ignore it so EmblemPieceSelect keeps uninterrupted mouse focus and clicks! */
    if (dlg_vt == kVtPaintBaseDialog) {
        const uint64_t emb_us = g_ui_mouse.last_emblem_scene_us.load(std::memory_order_acquire);
        if (g_ui_mouse.emblem_submode.load(std::memory_order_acquire) == 0 &&
            emb_us != 0u && t_now >= emb_us && (t_now - emb_us) < 80000ull) {
            return;
        }
    }

    /* Decal Set (DecalSetScene) keeps 3 sibling dialogs visible simultaneously:
     *   - Left 10-slot grid (vt=0x01B44F88): [+0xC50] == 1 only when state == 0
     *   - Right 30-decal picker (vt=0x01B44F88): [+0xC50] == 1 only when state == 1
     *   - OK/Cancel bar (vt=0x01B44F20): active only when state == 2 (neither 0x01B44F88 active).
     * Skip inactive sibling panels so mouse clicks & scroll always hit the live panel! */
    if (dlg_vt == kVtEmblemSelect && vm_read32(dlg_va + 0xC50u) == 0u) {
        return;
    }

    if (dlg_vt == kVtEmblemPieceSelect || dlg_vt == kVtEmblemSelect ||
        dlg_vt == kVtEmblemLayerList || dlg_vt == kVtDecalLayerList) {
        const uint32_t grid_va = dlg_va + ((dlg_vt == kVtEmblemPieceSelect) ? 0x150u : 0x148u);
        const uint32_t sb_va   = dlg_va + ((dlg_vt == kVtEmblemPieceSelect) ? 0xB58u
                                         : (dlg_vt == kVtEmblemSelect)      ? 0xD80u
                                         : (dlg_vt == kVtEmblemLayerList)   ? 0xA48u
                                                                            : 0x338u);
        int32_t lock_dx = 0, lock_dy = 0;
        if (has_active_view_lock(grid_va, &lock_dx, &lock_dy)) {
            const ListAxisInfo ya = read_guest_list_axis(grid_va + 0x68u, true);
            if (ya.total > 0 && ya.vis > 0) {
                const int32_t locked_top = compute_list_top_index(
                    std::clamp(lock_dy, 0, ya.total - 1),
                    ya.vis, ya.total, ya.anchor_mode, ya.scroll_mode);
                if (locked_top >= 0) {
                    call_guest_emblem_scrollbar_set(ctx, dlg_va, sb_va, ya.total, ya.vis, locked_top);
                }
            }
        }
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
        t_sweep.prev_top_dlg              = 0u;
        t_sweep.cur_top_dlg               = 0u;
        t_sweep.cur_top_focused_dlg       = 0u;
        t_sweep.cur_has_active_emblem_sl  = false;
        t_sweep.prev_has_active_emblem_sl = false;
        t_sweep.seen_cnt                  = 0;
        t_sweep.sweep_start_us            = t_now;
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
            if (t_sweep.cur_top_focused_dlg != 0u) {
                t_sweep.prev_top_dlg = t_sweep.cur_top_focused_dlg;
            } else if (t_sweep.cur_top_dlg != 0u) {
                t_sweep.prev_top_dlg = t_sweep.cur_top_dlg;
            } else {
                t_sweep.prev_top_dlg = 0u;
            }
            t_sweep.prev_has_active_emblem_sl = t_sweep.cur_has_active_emblem_sl;
            t_sweep.cur_has_active_emblem_sl  = false;
            t_sweep.cur_top_dlg               = 0u;
            t_sweep.cur_top_focused_dlg       = 0u;
            t_sweep.seen_cnt                  = 0;
            t_sweep.sweep_start_us            = t_now;
        } else {
            return;
        }
    }
    if (t_sweep.seen_cnt == 0) {
        t_sweep.sweep_start_us = t_now;
    }
    if (t_sweep.seen_cnt < 256) {
        t_sweep.seen_dlgs[t_sweep.seen_cnt++] = dlg_va;
    }

    /* While DecalSetScene (vt=0x01B44E00) is active on this thread:
     * - state 0 / 2: unified (dlg_slots + dlg_ok_cancel) panel is driven by acv_decal_set_update_hook.
     * - state 1:     right-side 30-decal picker (dlg_picker) owns mouse exclusively. */
    if (t_sweep.decal_set_scene != 0u) {
        const bool ds_fresh = (t_now >= t_sweep.decal_set_us && (t_now - t_sweep.decal_set_us) < 60000ull) &&
                              valid_guest_ptr(t_sweep.decal_set_scene) &&
                              vm_read32(t_sweep.decal_set_scene) == kVtDecalSetScene;
        if (!ds_fresh) {
            t_sweep.decal_set_scene  = 0u;
            t_sweep.decal_set_slots  = 0u;
            t_sweep.decal_set_picker = 0u;
            t_sweep.decal_set_ok     = 0u;
            t_sweep.decal_set_state  = -1;
        } else if (t_sweep.decal_set_state == 0 || t_sweep.decal_set_state == 2) {
            if (dlg_va == t_sweep.decal_set_slots ||
                dlg_va == t_sweep.decal_set_ok ||
                dlg_va == t_sweep.decal_set_picker) {
                return;
            }
        } else if (t_sweep.decal_set_state == 1) {
            if (dlg_va == t_sweep.decal_set_slots || dlg_va == t_sweep.decal_set_ok) {
                return;
            }
        }
    }

    if (dlg_vt == kVtEmblemSelect) {
        t_sweep.cur_has_active_emblem_sl = true;
    } else if (dlg_vt == kVtDecalSetOkCancel &&
               t_sweep.decal_set_scene == 0u &&
               (t_sweep.cur_has_active_emblem_sl || t_sweep.prev_has_active_emblem_sl)) {
        return;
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
    const bool dlg_has_focus = (vm_read32(dlg_va + 0x74u) != 0u) ||
                               std::any_of(widgets.begin(), widgets.end(),
                                           [](const UiWidgetHit& w) { return w.focused; });
    if (dlg_has_focus) {
        t_sweep.cur_top_focused_dlg = dlg_va;
    }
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

    /* Inspect CMenuManager->m_pKeyGuideSystem ([mgr + 0x1F7C]):
     *   +0x08 = KeyGuide* (vt=0x01B1BBF0, full-screen Button Guide modal popup). */
    bool kg_modal_vis = false;
    const uint32_t key_guide_sys = vm_read32(mgr_va + 0x1F7Cu);
    if (valid_guest_ptr(key_guide_sys)) {
        const uint32_t kgm = vm_read32(key_guide_sys + 0x08u);
        if (valid_guest_ptr(kgm) && vm_read32(kgm) == kVtKeyGuideModal &&
            vm_read32(kgm + 0x9Cu) != 0u) {
            kg_modal_vis = true;
        }
    }
    if (kg_modal_vis) {
        g_ui_mouse.last_modal_us.store(t_now, std::memory_order_release);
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
    const uint64_t decor_us = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
    if (g_ui_mouse.decor_mode.load(std::memory_order_acquire) != 0u &&
        (decor_us == 0u || t_now < decor_us || (t_now - decor_us) >= kInactiveGraceUs)) {
        g_ui_mouse.decor_mode.store(0u, std::memory_order_release);
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.decor_scene_va       = 0u;
        g_ui_mouse.decor_overlay        = DecorationOverlayState{};
        g_ui_mouse.decor_accum_dx       = 0.0f;
        g_ui_mouse.decor_accum_dy       = 0.0f;
        g_ui_mouse.decor_accum_sx       = 0.0f;
        g_ui_mouse.decor_accum_sy       = 0.0f;
        g_ui_mouse.decor_accum_ang      = 0.0f;
        g_ui_mouse.decor_snap_15deg     = false;
        g_ui_mouse.pending_decor_action = DecorActionId::None;
    }

    const uint64_t last_w = g_ui_mouse.last_widget_us.load(std::memory_order_acquire);
    if (last_w == 0u || t_now < last_w || (t_now - last_w) >= kInactiveGraceUs) {
        /* Some info/briefing screens (e.g. Select Mission @MissionInfo right before Compose Corps)
         * render ACV's native ShortKeyGuide top bar with no focusable DRB widgets. While ShortKeyGuide
         * is actively drawing, keep top-bar clicks + RMB Back alive without wiping top_bar at 60 Hz. */
        const uint64_t tb_us = g_ui_mouse.last_top_bar_us.load(std::memory_order_acquire);
        bool top_bar_alive = (tb_us != 0u && t_now >= tb_us && (t_now - tb_us) < kInactiveGraceUs);
        if (top_bar_alive) {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            top_bar_alive = g_ui_mouse.top_bar.visible;
            if (top_bar_alive) {
                g_ui_mouse.menu_active.store(true, std::memory_order_release);
                g_ui_mouse.last_active_dlg = 0u;
                g_ui_mouse.owner_dlg       = 0u;
                g_ui_mouse.owner_last_us   = 0u;
                g_ui_mouse.owner_is_modal  = false;
                g_ui_mouse.hover.active    = false;
                g_ui_mouse.hover.has_hit   = false;
                g_ui_mouse.cached_widgets.clear();
                g_ui_mouse.last_move_seq   = g_ui_mouse.move_seq;
                g_ui_mouse.last_lclick_seq = g_ui_mouse.lclick_seq;
                g_ui_mouse.lbutton_held    = false;
                if (g_ui_mouse.enabled.load(std::memory_order_acquire) &&
                    g_ui_mouse.rclick_seq != g_ui_mouse.last_rclick_seq) {
                    g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadCircle, 2, 2);
                }
            }
        }
        if (top_bar_alive) {
            return;
        }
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
            g_ui_mouse.decor_mode.store(0u, std::memory_order_release);
            g_ui_mouse.last_decor_us.store(0u, std::memory_order_release);
            g_ui_mouse.emblem_submode.store(-1, std::memory_order_release);
            g_ui_mouse.last_emblem_scene_us.store(0u, std::memory_order_release);
            g_ui_mouse.decor_scene_va       = 0u;
            g_ui_mouse.decor_overlay        = DecorationOverlayState{};
            g_ui_mouse.pending_decor_action = DecorActionId::None;
            g_ui_mouse.last_top_bar_us.store(0u, std::memory_order_release);
            g_ui_mouse.top_bar              = TopBarGuideState{};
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

    /* If logical selection changed outside our mouse hook (e.g. D-Pad/stick/wheel) or list size
     * changed, release the mouse viewport lock immediately so native scrolling resumes. While our
     * own hover LuaListNav is actively stepping a Lua GridCtrlEx (Shop/Assembly), track each step
     * so all visible rows update descriptions without scrolling out from under the cursor. */
    if (tot_x != snap.total_x || tot_y != snap.total_y) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        if (auto* l = find_view_lock_locked(obj_va)) *l = UiMouseState::ListViewLock{};
        return;
    }
    if (cur_x != snap.expected_cur_x || cur_y != snap.expected_cur_y) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        const bool nav_driving = g_ui_mouse.nav.active &&
                                 g_ui_mouse.nav.obj_va == obj_va;
        if (!nav_driving) {
            if (auto* l = find_view_lock_locked(obj_va)) *l = UiMouseState::ListViewLock{};
            return;
        }
        if (auto* l = find_view_lock_locked(obj_va)) {
            l->expected_cur_x = cur_x;
            l->expected_cur_y = cur_y;
        }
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

struct ShortKeyGuideInjectState {
    uint32_t dlg_va        = 0u;
    int32_t  injected_slot = -1;
    uint32_t icon_obj_va   = 0u;
    uint32_t text_obj_va   = 0u;
};

ShortKeyGuideInjectState g_skg_inject;

void clear_top_bar_state()
{
    g_ui_mouse.last_top_bar_us.store(0u, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.top_bar = TopBarGuideState{};
}

void acv_short_key_guide_draw_hook(ppu_context* ctx)
{
    const uint32_t dlg_va   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint64_t draw_ctx = ctx->gpr[4];

    if (!vm_base || !valid_guest_ptr(dlg_va) || vm_read32(dlg_va) != kVtShortKeyGuide) {
        func_00500C70(ctx);
        acv_drain_trampoline(ctx);
        return;
    }

    ReentryGuard guard;
    if (!guard.entered) {
        func_00500C70(ctx);
        acv_drain_trampoline(ctx);
        return;
    }

    const uint64_t t_now       = now_us();
    const bool     visible     = (vm_read32(dlg_va + 0x9Cu) != 0u);
    const uint32_t layout_done = vm_read32(dlg_va + 0x150u);
    const int32_t  raw_slots   = std::clamp<int32_t>(static_cast<int32_t>(vm_read32(dlg_va + 0x154u)), 0, 5);
    const DialogAffine xf      = dialog_local_to_parent(dlg_va);

    /* ACV reuses ShortKeyGuide (vt=0x01B1BB88) for both the top header strip (y ~ 57..81)
     * and bottom footer guides (e.g. Decal Paste y ~ 635..665). Never inject into or clear
     * top-bar state from a non-header ShortKeyGuide instance! */
    bool is_top_bar_dlg = false;
    bool geom_known     = false;
    if (raw_slots > 0) {
        const uint32_t probe_obj = call_skg_get_slot_obj(ctx, dlg_va, 0, false);
        const uint32_t probe_ic  = probe_obj ? probe_obj : call_skg_get_slot_obj(ctx, dlg_va, 0, true);
        float pl = 0.0f, pt = 0.0f, pr = 0.0f, pb = 0.0f;
        if (probe_ic != 0u && call_guest_get_rect(ctx, probe_ic, &pl, &pt, &pr, &pb)) {
            const float st = xf.ty + pt * xf.sy;
            const float sb = xf.ty + pb * xf.sy;
            if (sb > st + 4.0f) {
                geom_known     = true;
                is_top_bar_dlg = (st >= 16.0f && sb <= 120.0f);
            }
        }
    }
    if (!geom_known) {
        const float dt = xf.ty + vm_read_f32(dlg_va + 0x80u) * xf.sy;
        const float db = xf.ty + vm_read_f32(dlg_va + 0x88u) * xf.sy;
        if (db > dt + 4.0f && dt >= 16.0f && db <= 160.0f) {
            is_top_bar_dlg = true;
        }
    }

    ShortKeyGuideInjectState skg{};
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        skg = g_skg_inject;
    }

    if (!is_top_bar_dlg && dlg_va != skg.dlg_va) {
        ctx->gpr[3] = dlg_va;
        ctx->gpr[4] = draw_ctx;
        func_00500C70(ctx);
        acv_drain_trampoline(ctx);
        return;
    }

    int32_t base_slots = raw_slots;
    if (dlg_va != skg.dlg_va) {
        skg        = ShortKeyGuideInjectState{};
        skg.dlg_va = dlg_va;
        base_slots = raw_slots;
    } else if (skg.injected_slot >= 0 && raw_slots == skg.injected_slot + 1) {
        bool still_ours = (layout_done != 0u);
        if (!still_ours && valid_guest_ptr(skg.icon_obj_va) && valid_guest_ptr(skg.text_obj_va) &&
            call_skg_get_slot_obj(ctx, dlg_va, skg.injected_slot, true) == skg.icon_obj_va &&
            call_skg_get_slot_obj(ctx, dlg_va, skg.injected_slot, false) == skg.text_obj_va &&
            (vm_read32(skg.icon_obj_va + 0x14u) & 0x40000000u) == 0u) {
            uint16_t check_buf[16]{};
            const size_t cn = call_menu_text_get_text(ctx, dlg_va, skg.text_obj_va, check_buf, 16u);
            still_ours = short_key_guide_text_is_back_label(check_buf, cn);
        }
        if (still_ours) {
            base_slots = skg.injected_slot;
        } else {
            skg.injected_slot = -1;
            skg.icon_obj_va   = 0u;
            skg.text_obj_va   = 0u;
            base_slots        = raw_slots;
        }
    } else {
        skg.injected_slot = -1;
        skg.icon_obj_va   = 0u;
        skg.text_obj_va   = 0u;
        base_slots        = raw_slots;
    }

    const bool welcome_now = acv::welcome_is_active_now();
    const bool kbm_scheme  = (acv::glyphs_active_scheme() == acv::GlyphScheme::Kbm);

    /* Inspect ACV's native slots 0..base_slots-1 so we never inject a duplicate Back prompt. */
    bool already_has_back = false;
    if (visible && !welcome_now && base_slots > 0) {
        uint16_t ubuf[32]{};
        for (int32_t i = 0; i < base_slots; ++i) {
            const uint32_t icon_obj = call_skg_get_slot_obj(ctx, dlg_va, i, true);
            const uint32_t text_obj = call_skg_get_slot_obj(ctx, dlg_va, i, false);
            if (icon_obj != 0u) {
                const size_t n = call_menu_text_get_text(ctx, dlg_va, icon_obj, ubuf, 32u);
                for (size_t j = 0; j < n; ++j) {
                    if (short_key_guide_icon_char_to_pad_bit(ubuf[j]) == kPadCircle) {
                        already_has_back = true;
                        break;
                    }
                }
            }
            if (!already_has_back && text_obj != 0u) {
                const size_t n = call_menu_text_get_text(ctx, dlg_va, text_obj, ubuf, 32u);
                if (short_key_guide_text_is_back_label(ubuf, n)) {
                    already_has_back = true;
                }
            }
            if (already_has_back) break;
        }
    }

    const bool want_inject = is_top_bar_dlg && visible && !welcome_now && kbm_scheme &&
                             base_slots > 0 && base_slots < 5 && !already_has_back;

    if (want_inject) {
        if (skg.injected_slot != base_slots || layout_done == 0u) {
            const uint32_t icon_obj = call_skg_get_slot_obj(ctx, dlg_va, base_slots, true);
            const uint32_t text_obj = call_skg_get_slot_obj(ctx, dlg_va, base_slots, false);
            if (icon_obj != 0u && text_obj != 0u) {
                /* Populate Icon_k with a single square icon glyph so func_0050003C measures
                 * ACV's exact 28px icon cell width, then immediately clear bit 30 of [icon+0x14]
                 * so func_00655FF0 skips drawing the placeholder while Text_k ("Back") renders
                 * in ACV's exact native font, size, color, shadow, and fade. */
                call_skg_set_obj_text(ctx, dlg_va, icon_obj, u"a");
                vm_write32(icon_obj + 0x14u, vm_read32(icon_obj + 0x14u) & ~0x40000000u);
                call_skg_set_obj_text(ctx, dlg_va, text_obj, u"Back");
                vm_write32(dlg_va + 0x154u, static_cast<uint32_t>(base_slots + 1));
                vm_write32(dlg_va + 0x150u, 0u);
                skg.injected_slot = base_slots;
                skg.icon_obj_va   = icon_obj;
                skg.text_obj_va   = text_obj;
            }
        } else if (valid_guest_ptr(skg.icon_obj_va)) {
            vm_write32(skg.icon_obj_va + 0x14u,
                       vm_read32(skg.icon_obj_va + 0x14u) & ~0x40000000u);
        }
    } else if (skg.injected_slot >= 0) {
        if (valid_guest_ptr(skg.icon_obj_va)) {
            call_skg_set_obj_text(ctx, dlg_va, skg.icon_obj_va, u"");
            vm_write32(skg.icon_obj_va + 0x14u,
                       vm_read32(skg.icon_obj_va + 0x14u) & ~0x40000000u);
        }
        if (valid_guest_ptr(skg.text_obj_va)) {
            call_skg_set_obj_text(ctx, dlg_va, skg.text_obj_va, u"");
            vm_write32(skg.text_obj_va + 0x14u,
                       vm_read32(skg.text_obj_va + 0x14u) & ~0x40000000u);
        }
        vm_write32(dlg_va + 0x154u, static_cast<uint32_t>(base_slots));
        vm_write32(dlg_va + 0x150u, 0u);
        skg.injected_slot = -1;
        skg.icon_obj_va   = 0u;
        skg.text_obj_va   = 0u;
    }

    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_skg_inject = skg;
    }

    ctx->gpr[3] = dlg_va;
    ctx->gpr[4] = draw_ctx;
    func_00500C70(ctx);
    acv_drain_trampoline(ctx);

    const int32_t final_slots = std::clamp<int32_t>(static_cast<int32_t>(vm_read32(dlg_va + 0x154u)), 0, 5);
    const uint64_t modal_us   = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
    const bool     modal_now  = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);

    if (!visible || welcome_now || final_slots <= 0) {
        clear_top_bar_state();
        return;
    }

    TopBarGuideState tb{};
    tb.visible      = true;
    tb.modal_active = modal_now;

    uint16_t ubuf[32]{};
    uint32_t bits_sig = 0u;
    for (int32_t i = 0; i < final_slots && tb.slot_count < TopBarGuideState::kMaxSlots; ++i) {
        const uint32_t icon_obj = call_skg_get_slot_obj(ctx, dlg_va, i, true);
        const uint32_t text_obj = call_skg_get_slot_obj(ctx, dlg_va, i, false);
        if (icon_obj == 0u || text_obj == 0u) continue;

        float il = 0.0f, it = 0.0f, ir = 0.0f, ib = 0.0f;
        float tl = 0.0f, tt = 0.0f, tr = 0.0f, tb_b = 0.0f;
        if (!call_guest_get_rect(ctx, icon_obj, &il, &it, &ir, &ib)) continue;
        if (!call_guest_get_rect(ctx, text_obj, &tl, &tt, &tr, &tb_b)) continue;

        UiSubRect irc{
            xf.tx + il * xf.sx, xf.ty + it * xf.sy,
            xf.tx + ir * xf.sx, xf.ty + ib * xf.sy
        };
        UiSubRect trc{
            xf.tx + tl * xf.sx, xf.ty + tt * xf.sy,
            xf.tx + tr * xf.sx, xf.ty + tb_b * xf.sy
        };
        UiSubRect urc{
            std::min(irc.left, trc.left), std::min(irc.top, trc.top),
            std::max(irc.right, trc.right), std::max(irc.bottom, trc.bottom)
        };
        if (urc.right <= urc.left + 8.0f || urc.bottom <= urc.top + 6.0f) continue;
        if (urc.left < 360.0f || urc.right > 1250.0f || urc.top < 16.0f || urc.bottom > 120.0f) continue;

        const bool is_back = (i == skg.injected_slot);
        unsigned pad_bit = 0u;
        if (is_back) {
            pad_bit = kPadCircle;
        } else {
            const size_t n = call_menu_text_get_text(ctx, dlg_va, icon_obj, ubuf, 32u);
            for (size_t j = 0; j < n; ++j) {
                pad_bit = short_key_guide_icon_char_to_pad_bit(ubuf[j]);
                if (pad_bit != 0u) break;
            }
        }

        TopBarSlot& s = tb.slots[tb.slot_count++];
        s.rect      = urc;
        s.icon_rect = irc;
        s.pad_bit   = pad_bit;
        s.is_back   = is_back;
        s.hovered   = false;
        bits_sig = (bits_sig * 131u) ^ (pad_bit + (is_back ? 0x10000u : 0u));
    }

    if (tb.slot_count <= 0) {
        clear_top_bar_state();
        return;
    }

    bool do_trace = false;
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        if (!modal_now && g_ui_mouse.mouse_valid) {
            const int h = hit_test_top_bar_slots(tb, g_ui_mouse.mouse_vx, g_ui_mouse.mouse_vy);
            if (h >= 0 && h < tb.slot_count) {
                tb.slots[h].hovered = true;
            }
        }
        g_ui_mouse.top_bar = tb;
        if (trace_enabled() &&
            (g_ui_mouse.last_top_bar_trace_slots != tb.slot_count ||
             g_ui_mouse.last_top_bar_trace_bits  != bits_sig)) {
            g_ui_mouse.last_top_bar_trace_slots = tb.slot_count;
            g_ui_mouse.last_top_bar_trace_bits  = bits_sig;
            do_trace = true;
        }
    }
    g_ui_mouse.last_top_bar_us.store(t_now, std::memory_order_release);

    if (do_trace) {
        std::printf("[ACV-UiMouse] ShortKeyGuide::Draw slots=%d modal=%d", tb.slot_count, modal_now ? 1 : 0);
        for (int i = 0; i < tb.slot_count; ++i) {
            const auto& s = tb.slots[i];
            std::printf(" [%d:%s pad=0x%04X (%.0f,%.0f)-(%.0f,%.0f)]",
                        i, s.is_back ? "BACK" : "NAT", s.pad_bit,
                        s.rect.left, s.rect.top, s.rect.right, s.rect.bottom);
        }
        std::printf("\n");
        std::fflush(stdout);
    }
}

void acv_decal_set_update_hook(ppu_context* ctx)
{
    const uint32_t scene_va = static_cast<uint32_t>(ctx->gpr[3]);
    if (!vm_base || !valid_guest_ptr(scene_va) || vm_read32(scene_va) != kVtDecalSetScene) {
        func_0092EEB0(ctx);
        acv_drain_trampoline(ctx);
        return;
    }

    const uint64_t t_now      = now_us();
    const uint32_t dlg_slots  = vm_read32(scene_va + 0x40u);
    const uint32_t dlg_picker = vm_read32(scene_va + 0x260u);
    const uint32_t dlg_ok     = vm_read32(scene_va + 0x264u);
    const int32_t  pre_state  = static_cast<int32_t>(vm_read32(scene_va + 0x25Cu));

    t_sweep.decal_set_scene  = scene_va;
    t_sweep.decal_set_slots  = dlg_slots;
    t_sweep.decal_set_picker = dlg_picker;
    t_sweep.decal_set_ok     = dlg_ok;
    t_sweep.decal_set_state  = pre_state;
    t_sweep.decal_set_us     = t_now;

    func_0092EEB0(ctx);
    acv_drain_trampoline(ctx);

    if (!valid_guest_ptr(scene_va) || vm_read32(scene_va) != kVtDecalSetScene) return;

    const int32_t  state    = static_cast<int32_t>(vm_read32(scene_va + 0x25Cu));
    const uint32_t cur_slot = vm_read32(scene_va + 0x40u);
    const uint32_t cur_pick = vm_read32(scene_va + 0x260u);
    const uint32_t cur_ok   = vm_read32(scene_va + 0x264u);
    t_sweep.decal_set_slots  = cur_slot;
    t_sweep.decal_set_picker = cur_pick;
    t_sweep.decal_set_ok     = cur_ok;
    t_sweep.decal_set_state  = state;
    t_sweep.decal_set_us     = now_us();

    if (state != 0 && state != 2) return;
    if (!valid_guest_ptr(cur_slot) || !valid_guest_ptr(cur_ok)) return;

    ReentryGuard guard;
    if (!guard.entered) return;

    std::vector<UiWidgetHit> widgets;
    collect_dialog_widgets(ctx, cur_slot, widgets);
    const size_t slots_end = widgets.size();
    std::vector<UiWidgetHit> ok_widgets;
    collect_dialog_widgets(ctx, cur_ok, ok_widgets);
    widgets.insert(widgets.end(), ok_widgets.begin(), ok_widgets.end());
    if (widgets.empty()) return;

    for (size_t i = 0; i < widgets.size(); ++i) {
        if (state == 0 && i >= slots_end) widgets[i].focused = false;
        if (state == 2 && i <  slots_end) widgets[i].focused = false;
    }

    t_sweep.prev_top_dlg = cur_slot;
    process_active_dialog(ctx, 0x0ECA15E7u, cur_slot, widgets, false,
                          scene_va, cur_slot, cur_ok);
}

void acv_emblem_edit_update_hook(ppu_context* ctx)
{
    const uint32_t scene_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint64_t t_now    = now_us();

    bool active_canvas = false;
    if (vm_base && valid_guest_ptr(scene_va)) {
        const int32_t mode = static_cast<int32_t>(vm_read32(scene_va + 0xC74u));
        g_ui_mouse.emblem_submode.store(mode, std::memory_order_release);
        g_ui_mouse.last_emblem_scene_us.store(t_now, std::memory_order_release);
        if (mode == 1 || mode == 2) {
            active_canvas = true;
            const DecorationEditMode dm = (mode == 1)
                ? DecorationEditMode::EmblemEdit
                : DecorationEditMode::EmblemPreview;
            const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
            const bool modal_active = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);

            g_ui_mouse.decor_mode.store(static_cast<uint8_t>(dm), std::memory_order_release);
            g_ui_mouse.last_decor_us.store(t_now, std::memory_order_release);
            g_ui_mouse.last_widget_us.store(t_now, std::memory_order_release);
            g_ui_mouse.last_tick_us.store(t_now, std::memory_order_release);
            g_ui_mouse.menu_active.store(true, std::memory_order_release);

            if (g_ui_mouse.enabled.load(std::memory_order_acquire) && !modal_active) {
                int32_t d_px = 0, d_py = 0, d_sx = 0, d_sy = 0, d_ang = 0, d_op = 0;
                bool snap15 = false;
                bool did_rclick = false;
                int  wheel = 0;
                unsigned wmods = 0u;
                DecorActionId act = DecorActionId::None;
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    g_ui_mouse.decor_scene_va = scene_va;
                    if (g_ui_mouse.rclick_seq != g_ui_mouse.last_rclick_seq) {
                        g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
                        did_rclick = true;
                    }
                    act = g_ui_mouse.pending_decor_action;
                    g_ui_mouse.pending_decor_action = DecorActionId::None;
                    wheel = g_ui_mouse.wheel_pending;
                    wmods = g_ui_mouse.wheel_mods;
                    g_ui_mouse.wheel_pending = 0;
                    g_ui_mouse.wheel_mods    = 0u;

                    if (mode == 1) {
                        d_px  = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_dx));
                        d_py  = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_dy));
                        d_sx  = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_sx));
                        d_sy  = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_sy));
                        snap15 = g_ui_mouse.decor_snap_15deg;
                        if (snap15) {
                            d_ang = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_ang / 240.0f)) * 240;
                            if (d_ang != 0) g_ui_mouse.decor_snap_15deg = false;
                        } else {
                            d_ang = static_cast<int32_t>(std::trunc(g_ui_mouse.decor_accum_ang / 16.0f)) * 16;
                        }
                        g_ui_mouse.decor_accum_dx  -= static_cast<float>(d_px);
                        g_ui_mouse.decor_accum_dy  -= static_cast<float>(d_py);
                        g_ui_mouse.decor_accum_sx  -= static_cast<float>(d_sx);
                        g_ui_mouse.decor_accum_sy  -= static_cast<float>(d_sy);
                        g_ui_mouse.decor_accum_ang -= static_cast<float>(d_ang);
                    } else {
                        g_ui_mouse.decor_accum_dx = g_ui_mouse.decor_accum_dy = 0.0f;
                        g_ui_mouse.decor_accum_sx = g_ui_mouse.decor_accum_sy = 0.0f;
                        g_ui_mouse.decor_accum_ang = 0.0f;
                        g_ui_mouse.decor_snap_15deg = false;
                    }
                }

                if (did_rclick) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadCircle, 2, 2);
                } else if (act == DecorActionId::EmblemColor && mode == 1) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadSquare, 2, 2);
                } else if (act == DecorActionId::EmblemConfirm) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadCross, 2, 2);
                } else if (mode == 1) {
                    EmblemPieceTransform tr{};
                    tr.pos_x        = static_cast<int32_t>(vm_read32(scene_va + 0x13A4u));
                    tr.pos_y        = static_cast<int32_t>(vm_read32(scene_va + 0x13A8u));
                    tr.scale_x      = static_cast<int32_t>(vm_read32(scene_va + 0x13ACu));
                    tr.scale_y      = static_cast<int32_t>(vm_read32(scene_va + 0x13B0u));
                    tr.angle_fixed4 = static_cast<int32_t>(vm_read32(scene_va + 0x13B4u));
                    tr.opacity      = static_cast<int32_t>(vm_read32(scene_va + 0x13B8u));
                    tr.flip_flags   = vm_read32(scene_va + 0x13CCu);

                    bool dirty = false;
                    if (act == DecorActionId::EmblemFlipH) {
                        tr.flip_flags ^= 1u;
                        dirty = true;
                    } else if (act == DecorActionId::EmblemFlipV) {
                        tr.flip_flags ^= 2u;
                        dirty = true;
                    } else if (act == DecorActionId::EmblemRot90) {
                        d_ang += 1440; /* +90 deg */
                        dirty = true;
                    } else if (act == DecorActionId::EmblemResetPos) {
                        tr.pos_x = 0;
                        tr.pos_y = 0;
                        dirty = true;
                    } else if (act == DecorActionId::EmblemResetRot) {
                        tr.angle_fixed4 = 0;
                        dirty = true;
                    }

                    if (wheel != 0) {
                        const bool fine = (wmods & kModAlt) != 0u;
                        if ((wmods & kModCtrl) != 0u) {
                            d_op += wheel * (fine ? 1 : 5);
                        } else if ((wmods & kModShift) != 0u) {
                            d_ang += wheel * (fine ? 16 : 80); /* 1 deg or 5 deg */
                        } else {
                            const int32_t sstep = wheel * (fine ? 1 : 2);
                            d_sx += sstep;
                            d_sy += sstep;
                        }
                    }

                    if (d_px != 0 || d_py != 0 || d_sx != 0 || d_sy != 0 ||
                        d_ang != 0 || d_op != 0) {
                        apply_emblem_transform_deltas(&tr, d_px, d_py, d_sx, d_sy, d_ang, d_op,
                                                      snap15 && d_ang != 0);
                        dirty = true;
                    }
                    if (dirty) {
                        vm_write32(scene_va + 0x13A4u, static_cast<uint32_t>(tr.pos_x));
                        vm_write32(scene_va + 0x13A8u, static_cast<uint32_t>(tr.pos_y));
                        vm_write32(scene_va + 0x13ACu, static_cast<uint32_t>(tr.scale_x));
                        vm_write32(scene_va + 0x13B0u, static_cast<uint32_t>(tr.scale_y));
                        vm_write32(scene_va + 0x13B4u, static_cast<uint32_t>(tr.angle_fixed4));
                        vm_write32(scene_va + 0x13B8u, static_cast<uint32_t>(tr.opacity));
                        vm_write32(scene_va + 0x13CCu, tr.flip_flags);
                    }
                }
            }
        } else {
            /* Mode 0 (EmblemPieceSelect) or Mode 3 (@EmblemColorPalette): DRB widgets own input. */
            if (g_ui_mouse.decor_mode.load(std::memory_order_acquire) != 0u) {
                std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                if (g_ui_mouse.decor_scene_va == scene_va) {
                    g_ui_mouse.decor_mode.store(0u, std::memory_order_release);
                    g_ui_mouse.decor_scene_va       = 0u;
                    g_ui_mouse.decor_overlay        = DecorationOverlayState{};
                    g_ui_mouse.decor_accum_dx       = g_ui_mouse.decor_accum_dy = 0.0f;
                    g_ui_mouse.decor_accum_sx       = g_ui_mouse.decor_accum_sy = 0.0f;
                    g_ui_mouse.decor_accum_ang      = 0.0f;
                    g_ui_mouse.pending_decor_action = DecorActionId::None;
                }
            }
        }
    }

    func_00936DB8(ctx);
    acv_drain_trampoline(ctx);

    if (active_canvas && vm_base && valid_guest_ptr(scene_va)) {
        const int32_t mode = static_cast<int32_t>(vm_read32(scene_va + 0xC74u));
        const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
        const bool modal_active = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.decor_overlay.mode                = (mode == 1) ? DecorationEditMode::EmblemEdit
                                                     : (mode == 2) ? DecorationEditMode::EmblemPreview
                                                                   : DecorationEditMode::None;
        g_ui_mouse.decor_overlay.modal_active        = modal_active;
        g_ui_mouse.decor_overlay.emblem.pos_x        = static_cast<int32_t>(vm_read32(scene_va + 0x13A4u));
        g_ui_mouse.decor_overlay.emblem.pos_y        = static_cast<int32_t>(vm_read32(scene_va + 0x13A8u));
        g_ui_mouse.decor_overlay.emblem.scale_x      = static_cast<int32_t>(vm_read32(scene_va + 0x13ACu));
        g_ui_mouse.decor_overlay.emblem.scale_y      = static_cast<int32_t>(vm_read32(scene_va + 0x13B0u));
        g_ui_mouse.decor_overlay.emblem.angle_fixed4 = static_cast<int32_t>(vm_read32(scene_va + 0x13B4u));
        g_ui_mouse.decor_overlay.emblem.opacity      = static_cast<int32_t>(vm_read32(scene_va + 0x13B8u));
        g_ui_mouse.decor_overlay.emblem.flip_flags   = vm_read32(scene_va + 0x13CCu);
        g_ui_mouse.decor_overlay.hovered_btn         = (!modal_active && g_ui_mouse.mouse_valid)
            ? hit_test_decoration_toolbar(g_ui_mouse.decor_overlay.mode,
                                          g_ui_mouse.decor_overlay.emblem.flip_flags,
                                          g_ui_mouse.mouse_vx, g_ui_mouse.mouse_vy)
            : DecorActionId::None;
    }
}

void acv_decal_paste_update_hook(ppu_context* ctx)
{
    const uint32_t scene_va = static_cast<uint32_t>(ctx->gpr[3]);
    const uint64_t t_now    = now_us();

    bool active_canvas = false;
    if (vm_base && valid_guest_ptr(scene_va)) {
        const int32_t state = static_cast<int32_t>(vm_read32(scene_va + 0x58Cu));
        if (state == 1 || state == 2) {
            active_canvas = true;
            const DecorationEditMode dm = (state == 1)
                ? DecorationEditMode::DecalPaste
                : DecorationEditMode::DecalPreview;
            const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
            const bool modal_active = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);

            g_ui_mouse.decor_mode.store(static_cast<uint8_t>(dm), std::memory_order_release);
            g_ui_mouse.last_decor_us.store(t_now, std::memory_order_release);
            g_ui_mouse.last_widget_us.store(t_now, std::memory_order_release);
            g_ui_mouse.last_tick_us.store(t_now, std::memory_order_release);
            g_ui_mouse.menu_active.store(true, std::memory_order_release);

            if (g_ui_mouse.enabled.load(std::memory_order_acquire) && !modal_active) {
                bool did_rclick = false;
                int  wheel = 0;
                unsigned wmods = 0u;
                DecorActionId act = DecorActionId::None;
                unsigned act_mods = 0u;
                {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    g_ui_mouse.decor_scene_va = scene_va;
                    if (g_ui_mouse.rclick_seq != g_ui_mouse.last_rclick_seq) {
                        g_ui_mouse.last_rclick_seq = g_ui_mouse.rclick_seq;
                        did_rclick = true;
                    }
                    act = g_ui_mouse.pending_decor_action;
                    act_mods = g_ui_mouse.pending_decor_mods;
                    g_ui_mouse.pending_decor_action = DecorActionId::None;
                    g_ui_mouse.pending_decor_mods   = 0u;
                    wheel = g_ui_mouse.wheel_pending;
                    wmods = g_ui_mouse.wheel_mods;
                    g_ui_mouse.wheel_pending = 0;
                    g_ui_mouse.wheel_mods    = 0u;
                }

                if (did_rclick) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadCircle, 2, 2);
                } else if (act == DecorActionId::DecalConfirm) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadCross, 2, 2);
                } else if (act == DecorActionId::DecalResetPos) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadL3, 3, 2);
                } else if (act == DecorActionId::DecalResetRot) {
                    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(kPadR3, 3, 2);
                } else if (act >= DecorActionId::DecalPanL && act <= DecorActionId::DecalZoomOut) {
                    /* Incremental micro-step positioning directly on DecalPasteView
                     * (scene+0x34 -> mgr+0x18: +0xA0 4x4 rot, +0xE0/+0xE4 pan, +0xF0 zoom).
                     * Shift = 0.25x fine pan / 1 deg rotation / fine zoom. */
                    const uint32_t vmgr = vm_read32(scene_va + 0x34u);
                    const uint32_t view = valid_guest_ptr(vmgr) ? vm_read32(vmgr + 0x18u) : 0u;
                    if (valid_guest_ptr(view) && valid_guest_ptr(vm_read32(view + 0x80u))) {
                        const bool fine = (act_mods & kModShift) != 0u;
                        if (act >= DecorActionId::DecalPanL && act <= DecorActionId::DecalPanD) {
                            const float zoom = vm_read_f32(view + 0xF0u);
                            const float step = std::clamp(std::isfinite(zoom) ? zoom * 0.03f : 0.15f,
                                                          0.04f, 1.5f) * (fine ? 0.25f : 1.0f);
                            float px = vm_read_f32(view + 0xE0u);
                            float py = vm_read_f32(view + 0xE4u);
                            if (std::isfinite(px) && std::isfinite(py)) {
                                if (act == DecorActionId::DecalPanL) px -= step;
                                else if (act == DecorActionId::DecalPanR) px += step;
                                else if (act == DecorActionId::DecalPanU) py += step;
                                else if (act == DecorActionId::DecalPanD) py -= step;
                                vm_write_f32(view + 0xE0u, px);
                                vm_write_f32(view + 0xE4u, py);
                            }
                        } else if (act >= DecorActionId::DecalYawL && act <= DecorActionId::DecalRollR) {
                            float mat[16]{};
                            bool ok = true;
                            for (int i = 0; i < 16; ++i) {
                                mat[i] = vm_read_f32(view + 0xA0u + static_cast<uint32_t>(i) * 4u);
                                if (!std::isfinite(mat[i])) { ok = false; break; }
                            }
                            if (ok) {
                                const float deg = fine ? 1.0f : 5.0f;
                                if (act == DecorActionId::DecalYawL)        apply_decal_rot_step(mat, 1, -deg);
                                else if (act == DecorActionId::DecalYawR)   apply_decal_rot_step(mat, 1, +deg);
                                else if (act == DecorActionId::DecalPitchU) apply_decal_rot_step(mat, 0, +deg);
                                else if (act == DecorActionId::DecalPitchD) apply_decal_rot_step(mat, 0, -deg);
                                else if (act == DecorActionId::DecalRollL)  apply_decal_rot_step(mat, 2, -deg);
                                else if (act == DecorActionId::DecalRollR)  apply_decal_rot_step(mat, 2, +deg);
                                for (int i = 0; i < 16; ++i) {
                                    vm_write_f32(view + 0xA0u + static_cast<uint32_t>(i) * 4u, mat[i]);
                                }
                            }
                        } else if (act == DecorActionId::DecalZoomIn || act == DecorActionId::DecalZoomOut) {
                            const float zoom = vm_read_f32(view + 0xF0u);
                            if (std::isfinite(zoom) && zoom > 0.1f) {
                                const float mult = (act == DecorActionId::DecalZoomIn)
                                    ? (fine ? 0.96f : 0.88f)
                                    : (fine ? 1.04f : 1.14f);
                                vm_write_f32(view + 0xF0u, std::clamp(zoom * mult, 1.7f, 50.0f));
                            }
                        }
                    }
                } else {
                    int32_t sx = static_cast<int32_t>(vm_read32(scene_va + 0x584u));
                    int32_t sy = static_cast<int32_t>(vm_read32(scene_va + 0x588u));
                    bool size_dirty = false;
                    if (state == 1) {
                        if (act == DecorActionId::DecalSizeDown) {
                            apply_decal_size_deltas(&sx, &sy, -8, -8, true);
                            size_dirty = true;
                        } else if (act == DecorActionId::DecalSizeUp) {
                            apply_decal_size_deltas(&sx, &sy, +8, +8, true);
                            size_dirty = true;
                        } else if (act == DecorActionId::DecalResetAspect) {
                            const int32_t m = std::clamp<int32_t>(((std::max(sx, sy) + 2) / 4) * 4, 4, 256);
                            sx = m;
                            sy = m;
                            size_dirty = true;
                        }
                    }

                    if (wheel != 0) {
                        if (state == 1 && (wmods & (kModShift | kModCtrl | kModAlt)) != 0u) {
                            const int32_t step = wheel * 8;
                            if ((wmods & kModShift) != 0u) {
                                apply_decal_size_deltas(&sx, &sy, step, step, true);
                            } else if ((wmods & kModCtrl) != 0u) {
                                apply_decal_size_deltas(&sx, &sy, step, 0, false);
                            } else {
                                apply_decal_size_deltas(&sx, &sy, 0, step, false);
                            }
                            size_dirty = true;
                        } else {
                            /* Plain wheel -> smooth camera Zoom In (L2) / Zoom Out (R2) in func_0092A388. */
                            const unsigned zbit = (wheel > 0) ? kPadL2 : kPadR2;
                            const int bursts = std::min(3, std::abs(wheel));
                            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                            for (int b = 0; b < bursts; b++) {
                                g_ui_mouse.pulses.enqueue(zbit, 5, 1);
                            }
                        }
                    }

                    if (size_dirty) {
                        vm_write32(scene_va + 0x584u, static_cast<uint32_t>(sx));
                        vm_write32(scene_va + 0x588u, static_cast<uint32_t>(sy));
                    }
                }
            }
        } else {
            /* State 0 (DecalTexPickup1): DRB widgets own input. */
            if (g_ui_mouse.decor_mode.load(std::memory_order_acquire) != 0u) {
                std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
                if (g_ui_mouse.decor_scene_va == scene_va) {
                    g_ui_mouse.decor_mode.store(0u, std::memory_order_release);
                    g_ui_mouse.decor_scene_va       = 0u;
                    g_ui_mouse.decor_overlay        = DecorationOverlayState{};
                    g_ui_mouse.pending_decor_action = DecorActionId::None;
                }
            }
        }
    }

    func_00920888(ctx);
    acv_drain_trampoline(ctx);

    if (active_canvas && vm_base && valid_guest_ptr(scene_va)) {
        const int32_t state = static_cast<int32_t>(vm_read32(scene_va + 0x58Cu));
        const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
        const bool modal_active = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.decor_overlay.mode         = (state == 1) ? DecorationEditMode::DecalPaste
                                              : (state == 2) ? DecorationEditMode::DecalPreview
                                                             : DecorationEditMode::None;
        g_ui_mouse.decor_overlay.modal_active = modal_active;
        g_ui_mouse.decor_overlay.decal_size_x = static_cast<int32_t>(vm_read32(scene_va + 0x584u));
        g_ui_mouse.decor_overlay.decal_size_y = static_cast<int32_t>(vm_read32(scene_va + 0x588u));
        g_ui_mouse.decor_overlay.hovered_btn  = (!modal_active && g_ui_mouse.mouse_valid)
            ? hit_test_decoration_toolbar(g_ui_mouse.decor_overlay.mode, 0u,
                                          g_ui_mouse.mouse_vx, g_ui_mouse.mouse_vy)
            : DecorActionId::None;
    }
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
    if (vm_read32(dlg_va) == kVtShortKeyGuide) {
        return;
    }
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

static std::atomic<const UiMouseTitleOps*> g_title_ui_ops{nullptr};

void ui_mouse_register_title_ops(const UiMouseTitleOps* ops)
{
    g_title_ui_ops.store(ops, std::memory_order_release);
    if (ops) {
        if (ops->set_enabled) {
            ops->set_enabled(g_ui_mouse.enabled.load(std::memory_order_acquire));
        }
        unsigned w = 0u, h = 0u;
        {
            std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
            w = g_ui_mouse.win_w;
            h = g_ui_mouse.win_h;
        }
        if (ops->update_viewport && w && h) {
            ops->update_viewport(w, h);
        }
    }
}

void ui_mouse_install_hooks()
{
    if (!active_acv_ui_sku().hooks_ready) return;
    ppu_register_function(kAddrMgrTickFunc, acv_menu_mgr_tick_hook);
    ppu_register_function(kAddrLockSightMgrUpd, acv_locksight_mgr_update_hook);
    ppu_register_function(kFnList2DGetCursorRect, acv_list2d_get_cursor_rect_hook);
    ppu_register_function(kFnList1DGetCursorRect, acv_list1d_get_cursor_rect_hook);
    ppu_register_function(kFnShortKeyGuideDraw, acv_short_key_guide_draw_hook);
    ppu_register_function(kFnDecalSetUpdate, acv_decal_set_update_hook);
    ppu_register_function(kFnEmblemEditUpdate, acv_emblem_edit_update_hook);
    ppu_register_function(kFnDecalPasteUpdate, acv_decal_paste_update_hook);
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
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->set_enabled) {
        ops->set_enabled(enabled);
        return;
    }
    if (!enabled) {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.lbutton_held = false;
        g_ui_mouse.lbutton_up_seq++;
        g_ui_mouse.last_mission_map_us.store(0u, std::memory_order_release);
        g_ui_mouse.mission_map_dlg = 0u;
        g_ui_mouse.decor_mode.store(0u, std::memory_order_release);
        g_ui_mouse.last_decor_us.store(0u, std::memory_order_release);
        g_ui_mouse.decor_scene_va = 0u;
        g_ui_mouse.decor_overlay  = DecorationOverlayState{};
        g_ui_mouse.last_top_bar_us.store(0u, std::memory_order_release);
        g_ui_mouse.top_bar        = TopBarGuideState{};
        clear_pulses_locked();
        clear_all_view_locks_locked();
        g_ui_mouse.hover.active = false;
        g_ui_mouse.hover.has_hit = false;
        g_ui_mouse.cached_widgets.clear();
    }
}

bool ui_mouse_is_active()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->is_active) {
        return ops->is_active();
    }
    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) return false;
    if (acv::welcome_is_active_now()) return true;
    const uint64_t now = now_us();
    const uint64_t tb_us = g_ui_mouse.last_top_bar_us.load(std::memory_order_acquire);
    if (tb_us != 0u && now >= tb_us && (now - tb_us) <= 180000ull) return true;
    const uint64_t decor_us = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
    if (g_ui_mouse.decor_mode.load(std::memory_order_acquire) != 0u &&
        decor_us != 0u && now >= decor_us && (now - decor_us) <= kActiveTimeoutUs) return true;
    if (!g_ui_mouse.menu_active.load(std::memory_order_acquire)) return false;
    const uint64_t last = g_ui_mouse.last_widget_us.load(std::memory_order_acquire);
    return (last != 0 && now >= last && (now - last) <= kActiveTimeoutUs);
}

void ui_mouse_update_viewport(unsigned win_w, unsigned win_h)
{
    if (!win_w || !win_h) return;
    {
        std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
        g_ui_mouse.win_w = win_w;
        g_ui_mouse.win_h = win_h;
    }
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->update_viewport) {
        ops->update_viewport(win_w, win_h);
    }
}

extern "C" int rsx_d3d12_ui_letterbox_active(void);
extern "C" int rsx_d3d12_ui_unstretch_active(void);

void ui_mouse_on_move(float wx, float wy)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_move) {
        ops->on_move(wx, wy);
        return;
    }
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
        const int tb_hit = hit_test_top_bar_slots(g_ui_mouse.top_bar, vx, vy);
        for (int i = 0; i < TopBarGuideState::kMaxSlots; ++i) {
            g_ui_mouse.top_bar.slots[i].hovered = (i == tb_hit);
        }
        if (g_ui_mouse.decor_overlay.mode != DecorationEditMode::None &&
            !g_ui_mouse.decor_overlay.modal_active) {
            g_ui_mouse.decor_overlay.hovered_btn = hit_test_decoration_toolbar(
                g_ui_mouse.decor_overlay.mode, g_ui_mouse.decor_overlay.emblem.flip_flags, vx, vy);
        } else {
            g_ui_mouse.decor_overlay.hovered_btn = DecorActionId::None;
        }
    } else {
        g_ui_mouse.mouse_valid = false;
        for (int i = 0; i < TopBarGuideState::kMaxSlots; ++i) {
            g_ui_mouse.top_bar.slots[i].hovered = false;
        }
        g_ui_mouse.decor_overlay.hovered_btn = DecorActionId::None;
    }
}

bool ui_mouse_on_lclick(float wx, float wy)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_lclick) {
        return ops->on_lclick(wx, wy);
    }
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

        /* Clickable native top-bar ShortKeyGuide prompts (Back, Workshop, Team, World,
         * Button Guide, Save, etc.) whenever ShortKeyGuide is freshly drawn and unobscured. */
        const uint64_t now_clk  = now_us();
        const uint64_t tb_us    = g_ui_mouse.last_top_bar_us.load(std::memory_order_acquire);
        const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
        const bool modal_now    = (modal_us != 0u && now_clk >= modal_us && (now_clk - modal_us) < 80000ull);
        const bool kbm_prompts  = (acv::glyphs_active_scheme() == acv::GlyphScheme::Kbm);
        const bool tb_fresh     = (!acv::welcome_is_active_now() &&
                                   tb_us != 0u && now_clk >= tb_us && (now_clk - tb_us) <= 180000ull);
        if (tb_fresh && g_ui_mouse.top_bar.visible &&
            !g_ui_mouse.top_bar.modal_active && !modal_now) {
            const int tb_hit = hit_test_top_bar_slots(g_ui_mouse.top_bar, vx, vy);
            if (tb_hit >= 0 && tb_hit < g_ui_mouse.top_bar.slot_count) {
                const unsigned pad = g_ui_mouse.top_bar.slots[tb_hit].pad_bit;
                if (pad != 0u) {
                    if (trace_enabled()) {
                        std::printf("[ACV-UiMouse] top-bar click slot=%d pad=0x%04X back=%d at (%.1f,%.1f)\n",
                                    tb_hit, pad, g_ui_mouse.top_bar.slots[tb_hit].is_back ? 1 : 0, vx, vy);
                        std::fflush(stdout);
                    }
                    clear_pulses_locked();
                    g_ui_mouse.pulses.enqueue(pad, 3, 2);
                    return true;
                }
            }
        }

        /* Clickable decoration canvas toolbar buttons (Emblem Piece Edit / Decal Paste). */
        const uint64_t d_us = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
        const auto dmode = static_cast<DecorationEditMode>(g_ui_mouse.decor_mode.load(std::memory_order_acquire));
        const bool decor_fresh = (dmode != DecorationEditMode::None &&
                                  d_us != 0u && now_clk >= d_us && (now_clk - d_us) <= kActiveTimeoutUs);
        if (decor_fresh && !modal_now) {
            if (kbm_prompts) {
                const DecorActionId act = hit_test_decoration_toolbar(
                    dmode, g_ui_mouse.decor_overlay.emblem.flip_flags, vx, vy);
                if (act != DecorActionId::None) {
                    g_ui_mouse.pending_decor_action = act;
                    g_ui_mouse.pending_decor_mods   = 0u;
                    return true;
                }
            }
            /* In EmblemPreview (mode 2), empty canvas clicks do nothing (no 3D orbit); in
             * EmblemEdit / DecalPaste / DecalPreview, return false so InputController starts canvas drag. */
            if (dmode == DecorationEditMode::EmblemPreview) {
                return true;
            }
            return false;
        }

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
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_lbutton_up) {
        ops->on_lbutton_up();
        return;
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.lbutton_held       = false;
    g_ui_mouse.lbutton_up_seq++;
    g_ui_mouse.slider_drag_active = false;
    g_ui_mouse.slider_drag_dlg    = 0u;
    g_ui_mouse.slider_drag_obj    = 0u;
}

bool ui_mouse_on_rclick()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_rclick) {
        return ops->on_rclick();
    }
    if (!ui_mouse_is_active()) return false;
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.rclick_seq++;
    return true;
}

bool ui_mouse_on_wheel_ex(int notches, unsigned mods)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_wheel_ex) {
        return ops->on_wheel_ex(notches, mods);
    }
    if (!ui_mouse_is_active() || notches == 0) return false;
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.wheel_pending = std::clamp(g_ui_mouse.wheel_pending + notches, -8, 8);
    g_ui_mouse.wheel_mods    = mods;
    return true;
}

bool ui_mouse_on_wheel(int notches)
{
    return ui_mouse_on_wheel_ex(notches, 0u);
}

void ui_mouse_on_decoration_drag(DecorDragKind kind, float win_dx, float win_dy, unsigned mods)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_decoration_drag) {
        ops->on_decoration_drag(kind, win_dx, win_dy, mods);
        return;
    }
    if (kind == DecorDragKind::None || !ui_mouse_is_active()) return;
    if (ui_mouse_get_decoration_mode() != DecorationEditMode::EmblemEdit) return;
    if (!std::isfinite(win_dx) || !std::isfinite(win_dy)) return;

    const float ar = parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    const bool lb = (rsx_d3d12_ui_letterbox_active() != 0);
    const bool un = (rsx_d3d12_ui_unstretch_active() != 0);

    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    PresentationRect pr{};
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    if (compute_ui_presentation_rect(g_ui_mouse.win_w, g_ui_mouse.win_h, ar, &pr, lb, un) &&
        pr.vw > 1.0f && pr.vh > 1.0f) {
        scale_x = 1280.0f / pr.vw;
        scale_y =  720.0f / pr.vh;
    }
    const float dvx = win_dx * scale_x;
    const float dvy = win_dy * scale_y;
    const bool shift = (mods & kModShift) != 0u;
    const bool alt   = (mods & kModAlt)   != 0u;

    if (kind == DecorDragKind::Move) {
        /* Exact 1:1 tracking inside EmblemEditSpace (431x431 virtual px = 256x256 emblem canvas;
         * pos_x/pos_y in [-255..+255] are 1:1 emblem texels). Shift/Alt = 0.25x precision. */
        const float ratio = (256.0f / 431.0f) * ((shift || alt) ? 0.25f : 1.0f);
        g_ui_mouse.decor_accum_dx += dvx * ratio;
        g_ui_mouse.decor_accum_dy += dvy * ratio;
    } else if (kind == DecorDragKind::Rotate) {
        /* Smooth horizontal drag rotation (0.75 deg/vpx = 12 fixed-4 units/vpx);
         * Shift snaps to 15-deg steps, Alt scales to 0.25x fine rotation. */
        const float gain = alt ? 3.0f : 12.0f;
        g_ui_mouse.decor_accum_ang += dvx * gain;
        if (shift) g_ui_mouse.decor_snap_15deg = true;
    } else if (kind == DecorDragKind::ScaleXY) {
        /* Horizontal drag widens X, upward drag (-dvy) tallens Y; Shift locks aspect ratio. */
        const float gain = alt ? 0.10f : 0.30f;
        if (shift) {
            const float avg = (dvx - dvy) * 0.5f * gain;
            g_ui_mouse.decor_accum_sx += avg;
            g_ui_mouse.decor_accum_sy += avg;
        } else {
            g_ui_mouse.decor_accum_sx +=  dvx * gain;
            g_ui_mouse.decor_accum_sy += -dvy * gain;
        }
    }
}

bool ui_mouse_on_decoration_nudge(DecorActionId action, unsigned mods)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->on_decoration_nudge) {
        return ops->on_decoration_nudge(action, mods);
    }
    if (action == DecorActionId::None || !ui_mouse_is_active()) return false;
    const DecorationEditMode dmode = ui_mouse_get_decoration_mode();
    if (dmode != DecorationEditMode::DecalPaste && dmode != DecorationEditMode::DecalPreview) {
        return false;
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    g_ui_mouse.pending_decor_action = action;
    g_ui_mouse.pending_decor_mods   = mods;
    return true;
}

unsigned ui_mouse_poll_pad_bits()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->poll_pad_bits) {
        return ops->poll_pad_bits();
    }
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
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->reset_pulses) {
        ops->reset_pulses();
        return;
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    clear_pulses_locked();
}

bool ui_mouse_get_virtual_pos(float* out_vx, float* out_vy)
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_virtual_pos) {
        return ops->get_virtual_pos(out_vx, out_vy);
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    if (!g_ui_mouse.mouse_valid) return false;
    if (out_vx) *out_vx = g_ui_mouse.mouse_vx;
    if (out_vy) *out_vy = g_ui_mouse.mouse_vy;
    return true;
}

UiHoverOverlay ui_mouse_get_hover_overlay()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_hover_overlay) {
        return ops->get_hover_overlay();
    }
    if (!ui_mouse_is_active()) return UiHoverOverlay{};
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    return g_ui_mouse.hover;
}

DecorationEditMode ui_mouse_get_decoration_mode()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_decoration_mode) {
        return ops->get_decoration_mode();
    }
    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) return DecorationEditMode::None;
    const auto mode = static_cast<DecorationEditMode>(g_ui_mouse.decor_mode.load(std::memory_order_acquire));
    if (mode == DecorationEditMode::None) return DecorationEditMode::None;
    const uint64_t t_now = now_us();
    const uint64_t d_us  = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
    if (d_us == 0u || t_now < d_us || (t_now - d_us) > kActiveTimeoutUs) {
        return DecorationEditMode::None;
    }
    const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
    if (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull) {
        return DecorationEditMode::None;
    }
    return mode;
}

DecorationOverlayState ui_mouse_get_decoration_overlay()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_decoration_overlay) {
        return ops->get_decoration_overlay();
    }
    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) return DecorationOverlayState{};
    const uint64_t t_now = now_us();
    const uint64_t d_us  = g_ui_mouse.last_decor_us.load(std::memory_order_acquire);
    if (d_us == 0u || t_now < d_us || (t_now - d_us) > kActiveTimeoutUs) {
        return DecorationOverlayState{};
    }
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    return g_ui_mouse.decor_overlay;
}

TopBarGuideState ui_mouse_get_top_bar_guide()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_top_bar_guide) {
        return ops->get_top_bar_guide();
    }
    if (!g_ui_mouse.enabled.load(std::memory_order_acquire)) return TopBarGuideState{};
    if (acv::welcome_is_active_now()) return TopBarGuideState{};
    const uint64_t t_now = now_us();
    const uint64_t tb_us = g_ui_mouse.last_top_bar_us.load(std::memory_order_acquire);
    if (tb_us == 0u || t_now < tb_us || (t_now - tb_us) > 180000ull) {
        return TopBarGuideState{};
    }
    const uint64_t modal_us = g_ui_mouse.last_modal_us.load(std::memory_order_acquire);
    const bool modal_now = (modal_us != 0u && t_now >= modal_us && (t_now - modal_us) < 80000ull);
    std::lock_guard<std::mutex> lk(g_ui_mouse.mtx);
    TopBarGuideState st = g_ui_mouse.top_bar;
    st.modal_active = modal_now;
    if (modal_now) {
        for (int i = 0; i < TopBarGuideState::kMaxSlots; ++i) {
            st.slots[i].hovered = false;
        }
    }
    return st;
}

LockSightState ui_get_lock_sight_state()
{
    if (const auto* ops = g_title_ui_ops.load(std::memory_order_acquire); ops && ops->get_lock_sight_state) {
        return ops->get_lock_sight_state();
    }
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
bool ui_mouse_on_wheel_ex(int, unsigned) { return false; }
void ui_mouse_on_decoration_drag(DecorDragKind, float, float, unsigned) {}
bool ui_mouse_on_decoration_nudge(DecorActionId, unsigned) { return false; }
unsigned ui_mouse_poll_pad_bits() { return 0u; }
void ui_mouse_reset_pulses() {}
bool ui_mouse_get_virtual_pos(float*, float*) { return false; }
UiHoverOverlay ui_mouse_get_hover_overlay() { return UiHoverOverlay{}; }
DecorationEditMode ui_mouse_get_decoration_mode() { return DecorationEditMode::None; }
DecorationOverlayState ui_mouse_get_decoration_overlay() { return DecorationOverlayState{}; }
TopBarGuideState ui_mouse_get_top_bar_guide() { return TopBarGuideState{}; }
LockSightState ui_get_lock_sight_state() { return LockSightState{}; }
void ui_mouse_register_title_ops(const UiMouseTitleOps*) {}

#endif /* ACV_UI_MOUSE_UNIT_TEST */

} // namespace acv
