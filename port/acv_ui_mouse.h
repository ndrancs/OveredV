#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace acv {

/* Kind of ACV CMenuListCtrl (2D grid/list vs 1D vertical list) for row/cell mouse support. */
enum class ListCtrlKind : uint8_t {
    None   = 0,
    List1D = 1, /* vt[+0x44] == 0x0049FC78 (Y-axis at obj+0x30, move via func_004A0CD0) */
    List2D = 2, /* vt[+0x44] == 0x0049F978 (X-axis at +0x40, Y-axis at +0x68, move via vt[+0x5C]) */
};

/* Axis descriptor matching ACV's 40-byte list scroll axis struct in guest RAM. */
struct ListAxisInfo {
    int32_t cur         = 0;     /* +0x04: currently selected item index */
    int32_t vis         = 0;     /* +0x0C: visible item slots across container extent */
    int32_t total       = 0;     /* +0x10: total items along this axis */
    int32_t top_cached  = 0;     /* +0x14: live first-visible item index cached by ACV */
    int32_t anchor_mode = 0;     /* +0x20: 0=top/left, 1=center, 2=bottom/right */
    int32_t scroll_mode = 0;     /* +0x24: 0=clamped, 1=circular/unclamped, 2=paged */
    int32_t disp_cur    = -1;    /* +0x08: visual draw anchor (List2D::Draw); <0 = use cur */
    bool    scrolling   = false; /* true while ACV scroll animation is in flight */
    int32_t anchor_slot = -1;    /* ACVD +0x18 explicit cursor slot for fixed-slot/circular modes; <0 = derive from anchor_mode */
};

/* Focusable widget (or expanded CMenuListCtrl visible cell) extracted from ACV's active
 * DRB CMenuDialog in guest RAM. */
struct UiWidgetHit {
    uint32_t     dlg_va      = 0;
    uint32_t     obj_va      = 0;
    int32_t      id          = 0;
    float        left        = 0.0f;
    float        top         = 0.0f;
    float        right       = 0.0f;
    float        bottom      = 0.0f;
    bool         focused     = false;
    ListCtrlKind list_kind   = ListCtrlKind::None;
    int32_t      cell_col    = 0;
    int32_t      cell_row    = 0;
    int32_t      vis_col     = 0;
    int32_t      vis_row     = 0;
    bool         shifts_view    = false; /* true if selecting this cell scrolls the list viewport */
    bool         list_scrolling = false; /* true while the list's scroll animation is in flight */
    bool         circular_x     = false; /* true when X axis wraps (scroll_mode == 1) */
    bool         circular_y     = false; /* true when Y axis wraps (scroll_mode == 1) */
    bool         is_hcarousel   = false; /* companion unfocused horizontal category bar (driven by D-Pad Right) */
    bool         is_slider      = false; /* horizontal CMenuSliderCtrl (e.g. Paint RGB 0..255) */
    int32_t      slider_min     = 0;
    int32_t      slider_max     = 0;
    float        slider_track_l = 0.0f;
    float        slider_track_r = 0.0f;
    bool         is_lr_stepper  = false; /* Options/Settings row with < value/bar > arrows */
    float        lr_left_x      = 0.0f;
    float        lr_right_x     = 0.0f;
    unsigned     synthetic_pad_bit   = 0u; /* non-zero: virtual action hit rect (e.g. L1/R1 tab header) */
    int8_t       synthetic_tab_index = -1; /* >=0: clickable tab index (e.g. AC Data USER 01..ALL) */
};

/* Minimal rect passed into detect_lr_stepper_arrows() for pure unit testing. */
struct UiSubRect {
    float left   = 0.0f;
    float top    = 0.0f;
    float right  = 0.0f;
    float bottom = 0.0f;
};

/* Map horizontal pointer coordinate vx along [track_l, track_r] to an integer slider value
 * clamped to [min_val, max_val]. */
int32_t compute_slider_value(float vx, float track_l, float track_r, int32_t min_val, int32_t max_val);

/* Detect a matching horizontal < ... > arrow pair inside an Options/Settings row sub-dialog.
 * Returns true and sets local arrow X centers when a valid left/right pair is found. */
bool detect_lr_stepper_arrows(const UiSubRect* rects, int count, float row_h,
                              float* out_left_x, float* out_right_x);

/* Non-focusable sibling Static sub-dialog containing a valid < > arrow pair
 * (e.g. ACVD AC Test Setting2_ボタン paired with shap=Null @TargetButton / @RestartButton). */
struct SiblingLrSubdlg {
    float left          = 0.0f;
    float top           = 0.0f;
    float right         = 0.0f;
    float bottom        = 0.0f;
    float arrow_left_x  = 0.0f;
    float arrow_right_x = 0.0f;
};

/* Match a sub_dlg==0 CMenuButton row against an overlapping sibling Static LR-stepper
 * sub-dialog in the same horizontal band. Returns true and writes virtual arrow X centers. */
bool match_sibling_lr_subdlg(float btn_l, float btn_t, float btn_r, float btn_b,
                             const SiblingLrSubdlg* sibs, int count,
                             float* out_left_x, float* out_right_x);

/* Match a sub_dlg==0 CMenuButton row against direct non-focusable sibling arrow sprites
 * inside the same dialog (e.g. ACVD @WeaponBuyConfirmNew, @Unac_Settings, @Property). */
bool match_sibling_lr_arrows(float btn_l, float btn_t, float btn_r, float btn_b,
                             const UiSubRect* arrows, int count,
                             float* out_left_x, float* out_right_x);

/* Choose D-Pad Left (0x0080), D-Pad Right (0x0020), or 0 (focus-only) when clicking
 * an Options/Settings horizontal stepper row at vx with arrow centers (left_x, right_x). */
unsigned choose_lr_stepper_pad_bit(float vx, float left_x, float right_x);

/* Returns true if a non-modal dialog rect is a tiny sibling overlay strip (such as Screen
 * Settings' 6 HUD color swatches) that should not steal sweep ownership from a full-screen dialog. */
bool is_companion_strip_dialog(float dlg_w, float dlg_h);

/* Filter unlinked sub_dlg==0 decorative labels strictly contained inside a real sub_dlg!=0
 * button on the same dialog (two-pass immutable comparison, then compaction). */
void filter_contained_orphan_widgets(std::vector<UiWidgetHit>& out, std::size_t start_count,
                                     const std::vector<bool>& is_orphan_cand,
                                     const std::vector<bool>& has_subdlg);

/* Compute ACV's first visible item index (top_idx) matching func_0049F978 / func_0049FC78.
 * Returns -1 when total <= 0, vis <= 0, or cur is out of range [0, total-1]. */
int compute_list_top_index(int cur, int vis, int total, int anchor_mode, int scroll_mode,
                           int anchor_slot = -1);

/* Expand a CMenuListCtrl container rect (sl, st, sr, sb) in 1280x720 virtual space into
 * individual visible cell UiWidgetHit entries matching ACV's exact GetCursorRect geometry.
 * Pass view_locked=true when a mouse viewport anchor intentionally decouples disp_cur from cur.
 * Returns true if at least one valid cell was appended to `out`. */
bool expand_list_cells(uint32_t dlg_va, uint32_t obj_va, int32_t id, bool obj_focused,
                       float sl, float st, float sr, float sb,
                       ListCtrlKind kind, const ListAxisInfo& x_axis, const ListAxisInfo& y_axis,
                       int32_t total_items, std::vector<UiWidgetHit>& out,
                       bool is_hcarousel = false, bool view_locked = false);

/* Compute the next visual anchor (disp_cur) when scrolling a list by delta_rows (+ = down,
 * - = up) so every wheel notch moves the visible top row immediately across all anchor/scroll
 * modes (including center-anchored and circular lists). */
int step_list_disp_for_wheel(int cur_disp, int vis, int total,
                             int anchor_mode, int scroll_mode, int delta_rows,
                             int anchor_slot = -1);

/* Adjust ACV's GetCursorRect output {l, t, r, b} (which computes slot offsets from axis.cur)
 * to align with a decoupled visual viewport anchor (axis.disp_cur). Returns false and zeros
 * the rect if the selected item is currently scrolled out of the visible viewport. */
bool adjust_cursor_rect_for_disp_cur(float* l, float* t, float* r, float* b,
                                     const ListAxisInfo& x_axis, const ListAxisInfo& y_axis,
                                     bool is_2d);

/* Projected mission node entry extracted from WorldMissionMapDialog (dlg+0x45C). */
struct MissionMapNode {
    int32_t mission_id = -1;
    float   x          = 0.0f;
    float   y          = 0.0f;
};

/* Map a virtual 1280x720 mouse coordinate onto WorldMissionMapDialog's tactical map cursor
 * clamped to [area_l, area_r] x [area_t, area_b], magnetically snapping to the nearest valid
 * MissionMapNode within snap_radius. Returns the matched node index or -1 if over empty map. */
int compute_mission_map_cursor(float mouse_vx, float mouse_vy,
                               float area_l, float area_t, float area_r, float area_b,
                               const MissionMapNode* nodes, int node_count,
                               float snap_radius, float* out_x, float* out_y);

/* Decide whether hovering a list/grid cell should move ACV's cursor to that cell.
 * Non-scrolling cells respond immediately when the list is settled; view-shifting cells
 * (which would scroll items out from under the cursor and cause runaway scrolling in
 * Workshop Cust. / Paint / Emblem / Shop) are left steady on hover and selected cleanly
 * via Scroll Wheel or Left-Click. */
bool should_hover_select_list_cell(bool shifts_view, bool list_scrolling);

/* Decide whether direct SetCur (vt[+0x5C] / func_004A0CD0) is safe for a list/grid control.
 * GridCtrlEx (vt=0x01B174E0) inside Lua scenes without a 0x0104 selection-change handler
 * (assemblescene / shopscene / tradepartsselectscene) updates AcsisAdministrator::CurSelPartsIndex
 * exclusively through OnBtnAccel D-pad events; direct SetCur desyncs logical selection and
 * causes clicks to flick back to the equipped part. Returning false forces D-pad stepping. */
bool list_allows_direct_set_cur_policy(uint32_t obj_vt, bool has_scene_msg_map,
                                       bool msg_map_has_selchange);

/* Choose the next single D-Pad bit (0x0010 Up, 0x0020 Right, 0x0040 Down, 0x0080 Left,
 * or 0 if already at target) to walk a CMenuListCtrl from (cur_col, cur_row) toward
 * (target_col, target_row). Supports shortest-path wrap on circular X and/or Y axes. */
unsigned choose_list_step_pad_bit(int cur_col, int cur_row,
                                  int target_col, int target_row,
                                  int total_cols, bool circular_x,
                                  int total_rows = 1, bool circular_y = false);

/* Compute a pre-step cell 1 single D-Pad step before (target_col, target_row) when
 * jumping a Lua GridCtrlEx (allow==0, e.g. Shop/Assembly PartsList) across |delta| > 1.
 * Returns false if already at target or within 1 step. */
bool compute_list_prestep_pos(int cur_col, int cur_row,
                              int target_col, int target_row,
                              int total_cols, bool circular_x,
                              int total_rows, bool circular_y,
                              int* out_pre_col, int* out_pre_row);

/* Confirm / cancel PS3 cellPad digital bit for a given ACV dialog vtable.
 * Most dialogs confirm with Cross (0x4000) and back out with Circle (0x2000), while
 * Team Chat (vt=0x01B1E248) transmits with D-Pad Right (0x0020) and closes with
 * D-Pad Left (0x0080). */
unsigned dialog_confirm_pad_bit(uint32_t dlg_vt);
unsigned dialog_cancel_pad_bit(uint32_t dlg_vt);

/* Presentation viewport rectangle inside a host window / backbuffer, matching
 * rsx_d3d12_backend.c's blit_to_window() including optional RSX_ASPECT override. */
struct PresentationRect {
    float ox = 0.0f;
    float oy = 0.0f;
    float vw = 0.0f;
    float vh = 0.0f;
};

/* Parse RSX_ASPECT (<w:h>, <WxH>, <w/h>, or float in [0.5, 8.0]); returns 0 if unset/invalid. */
float parse_rsx_aspect(const char* spec);

/* Compute the centered presentation rectangle for a 1280x720 source frame inside
 * (win_w x win_h), optionally stretched to aspect_override (> 0). */
bool compute_presentation_rect(unsigned win_w, unsigned win_h, float aspect_override,
                               PresentationRect* out_rect);

/* Rectangle the game's 2D UI layer (1280x720 virtual space) occupies inside the window.
 * Same as compute_presentation_rect(), except when ui_unstretch_active is true and
 * aspect_override differs from 16:9:
 *  - ui_letterbox_active == true  (2D/menu letterbox on 16:10 or pillarbox on 21:9/32:9):
 *    native 16:9 presentation inside the window.
 *  - ui_letterbox_active == false on taller-than-16:9 (16:10 combat HUD squeeze):
 *    centered 16:9 sub-rect inside the aspect_override frame (y = 40..760 on 1280x800).
 *  - ui_letterbox_active == false on wider-than-16:9 (21:9/32:9 combat HUD/pause squeeze):
 *    centered 16:9 sub-rect inside the aspect_override frame (x = 320..2240 on 2560x1080). */
bool compute_ui_presentation_rect(unsigned win_w, unsigned win_h, float aspect_override,
                                  PresentationRect* out_rect,
                                  bool ui_letterbox_active = false,
                                  bool ui_unstretch_active = true);

/* Decide whether the frame should be locked to native 16:9 letterbox/pillarbox on non-16:9
 * displays (16:10, 21:9, 32:9). False ONLY while active 3D combat HUD is live (last_combat_us
 * within 500 ms) or during a menu session opened directly from live combat (pause / mission
 * result). True for everything outside active combat (boot/logos, loading, FMV & real-time 3D
 * cutscenes, briefings, Garage/Workshop menus & View Mode, debriefing). Times in microseconds;
 * last_combat_us == 0 means combat was never seen. */
bool menu_letterbox_policy(bool menu_active, uint64_t menu_active_since_us,
                           uint64_t last_combat_us, uint64_t now_us);

/* Map host window client coordinates (wx, wy) inside (win_w x win_h) into ACV's
 * 1280x720 virtual UI coordinate space, respecting optional RSX_ASPECT override
 * (via compute_ui_presentation_rect).
 * Returns false if outside the presented UI rectangle or if window dimensions are zero. */
bool map_window_to_virtual_1280x720(float wx, float wy, unsigned win_w, unsigned win_h,
                                    float* out_vx, float* out_vy,
                                    float aspect_override = 0.0f,
                                    bool ui_letterbox_active = false,
                                    bool ui_unstretch_active = true);

/* Hit-test (vx, vy) in 1280x720 virtual space against a list of focusable widgets.
 * Ignores degenerate or full-screen backdrop rects and prefers the smallest-area
 * containing widget so individual rows/buttons win over parent list/grid frames.
 * Returns index in [0, count-1] or -1 if no widget contains (vx, vy). */
int hit_test_ui_widgets(const UiWidgetHit* items, int count, float vx, float vy);

/* Bounded button-pulse queue used to inject clean discrete menu presses
 * (Cross = confirm, Circle = back, Up/Down = wheel scroll, L1/R1 = tabs)
 * into cellPadGetData(0) via g_pad_title_hook with automatic release gaps. */
class MenuPulseQueue {
public:
    static constexpr int kCapacity = 16;

    void clear();
    bool enqueue(unsigned pad_mask, int hold_polls = 2, int gap_polls = 2);
    unsigned poll();
    bool empty() const;

private:
    struct Entry {
        unsigned mask = 0;
        int      hold = 0;
        int      gap  = 0;
    };
    Entry    q_[kCapacity]{};
    int      head_      = 0;
    int      count_     = 0;
    unsigned cur_mask_  = 0;
    int      cur_hold_  = 0;
    int      cur_gap_   = 0;
};

/* Optional debug/hover rectangle snapshot for overlay rendering. */
struct UiHoverOverlay {
    bool  active   = false;
    bool  has_hit  = false;
    float left     = 0.0f;
    float top      = 0.0f;
    float right    = 0.0f;
    float bottom   = 0.0f;
    float mouse_vx = -1.0f;
    float mouse_vy = -1.0f;
};

/* Live 3D combat targeting reticle & camera orientation extracted from
 * ACV's CLockSightManager::Update (0x00CF16D0). */
struct LockSightState {
    bool     active     = false;  /* true while in live 3D combat/scan (updated recently) */
    bool     scan_mode  = false;  /* true when ACV's Scan Mode HUD sight is active */
    float    screen_x   = 640.0f; /* targeting reticle center X in 1280x720 virtual space */
    float    screen_y   = 360.0f; /* targeting reticle center Y in 1280x720 virtual space */
    float    px_per_deg = 12.62f; /* live perspective scale (virtual pixels per degree) */
    float    pitch_deg  = 0.0f;   /* camera/AC pitch in degrees (decreases pitching down) */
    float    yaw_deg    = 0.0f;   /* camera/AC yaw in degrees (decreases turning right) */
    uint64_t seq        = 0;      /* monotonic frame counter */
};

/* Virtual 1280x720 hit rectangle for the clickable Welcome Screen GitHub button.
 * Placed below the 720p bottom copyright line (~y=648..665) so it never overlaps game text. */
inline constexpr UiSubRect kWelcomeGithubBtnRect = { 890.0f, 678.0f, 1144.0f, 706.0f };
inline constexpr const char* kOveredvIssuesUrl =
    "https://github.com/shameless-vibecoder/OveredV/issues/new/choose";

/* Active decoration canvas mode (Emblem Piece Edit / Preview, Decal Paste / Preview). */
enum class DecorationEditMode : uint8_t {
    None          = 0,
    EmblemEdit    = 1,
    EmblemPreview = 2,
    DecalPaste    = 3,
    DecalPreview  = 4,
};

enum class DecorDragKind : uint8_t {
    None    = 0,
    Move    = 1, /* Emblem pos_x/pos_y direct 1:1 canvas drag */
    Rotate  = 2, /* Emblem angle_fixed4 drag */
    ScaleXY = 3, /* Emblem scale_x/scale_y drag */
};

/* Keyboard modifier bitmask forwarded alongside mouse drag / wheel events. */
inline constexpr unsigned kModShift = 1u << 0;
inline constexpr unsigned kModCtrl  = 1u << 1;
inline constexpr unsigned kModAlt   = 1u << 2;

enum class DecorActionId : uint8_t {
    None           = 0,
    EmblemColor    = 1,
    EmblemFlipH    = 2,
    EmblemFlipV    = 3,
    EmblemRot90    = 4,
    EmblemResetPos = 5,
    EmblemResetRot = 6,
    EmblemConfirm  = 7,
    DecalSizeDown    = 8,
    DecalSizeUp      = 9,
    DecalResetAspect = 10,
    DecalResetPos    = 11,
    DecalResetRot    = 12,
    DecalConfirm     = 13,
    DecalPanL        = 14,
    DecalPanR        = 15,
    DecalPanU        = 16,
    DecalPanD        = 17,
    DecalYawL        = 18,
    DecalYawR        = 19,
    DecalPitchU      = 20,
    DecalPitchD      = 21,
    DecalRollL       = 22,
    DecalRollR       = 23,
    DecalZoomIn      = 24,
    DecalZoomOut     = 25,
};

struct DecorToolButton {
    DecorActionId action = DecorActionId::None;
    const char*   label  = "";
    UiSubRect     rect{};
    bool          active = false;
    bool          primary = false;
};

struct EmblemPieceTransform {
    int32_t  pos_x        = 0;   /* [-255..+255] */
    int32_t  pos_y        = 0;   /* [-255..+255] */
    int32_t  scale_x      = 32;  /* [1..127] (32 = 100%) */
    int32_t  scale_y      = 32;  /* [1..127] (32 = 100%) */
    int32_t  angle_fixed4 = 0;   /* [-2880..+2880] (1/16 deg units) */
    int32_t  opacity      = 100; /* [0..100] */
    uint32_t flip_flags   = 0u;  /* bit 0 = H-flip, bit 1 = V-flip */
};

struct DecorationOverlayState {
    DecorationEditMode mode         = DecorationEditMode::None;
    bool               modal_active = false;
    EmblemPieceTransform emblem{};
    int32_t            decal_size_x = 128;
    int32_t            decal_size_y = 128;
    DecorActionId      hovered_btn  = DecorActionId::None;
};

/* One active clickable slot in ACV's native ShortKeyGuide top bar (vt=0x01B1BB88).
 * Covers both ACV's native slots (Workshop/Team/World/Button Guide/Save/etc.) and
 * our injected native-font KB+M Back slot (where ACV renders "Back" natively and
 * our overlay draws the square mouse-RMB icon inside icon_rect). */
struct TopBarSlot {
    UiSubRect rect{};            /* Full clickable rect (union of icon + label, 1280x720) */
    UiSubRect icon_rect{};       /* Native icon cell rect (1280x720) */
    unsigned  pad_bit    = 0u;   /* PS3 pad bitmask fired on left-click */
    bool      is_back    = false;/* true for our injected KB+M [RMB] Back slot */
    bool      hovered    = false;/* true when mouse pointer is over this slot */
};

/* Live snapshot of ACV's native ShortKeyGuide top header bar (vt=0x01B1BB88)
 * populated strictly when ShortKeyGuide::Draw (0x00500C70) renders. */
struct TopBarGuideState {
    static constexpr int kMaxSlots = 5;
    bool       visible      = false;
    bool       modal_active = false;
    int        slot_count   = 0;
    TopBarSlot slots[kMaxSlots]{};
};

/* Pure geometry & transform helpers for decoration menus and top-bar ShortKeyGuide prompts. */
bool     point_in_subrect(const UiSubRect& r, float vx, float vy);
bool     compute_top_bar_back_rect(float leftmost_slot_x, float bar_top, float bar_bottom,
                                   UiSubRect* out_rect);
unsigned short_key_guide_icon_char_to_pad_bit(uint16_t ch);
bool     short_key_guide_text_is_back_label(const uint16_t* utf16, size_t len);
int      hit_test_top_bar_slots(const TopBarGuideState& tb, float vx, float vy);
void apply_emblem_transform_deltas(EmblemPieceTransform* t,
                                   int32_t d_pos_x, int32_t d_pos_y,
                                   int32_t d_scale_x, int32_t d_scale_y,
                                   int32_t d_angle_fixed4, int32_t d_opacity,
                                   bool snap_angle_15deg = false);
void apply_decal_size_deltas(int32_t* size_x, int32_t* size_y,
                             int32_t dx, int32_t dy, bool lock_aspect);
/* Post-multiply a 4x4 row-major rotation matrix (DecalPaste view+0xA0) by an exact
 * integer-degree rotation around axis (0=X pitch, 1=Y yaw, 2=Z roll). */
void apply_decal_rot_step(float mat4x4[16], int axis, float deg);
int  build_decoration_toolbar(DecorationEditMode mode, uint32_t flip_flags,
                              DecorToolButton* out_btns, int max_btns,
                              UiSubRect* out_panel_rect = nullptr);
DecorActionId hit_test_decoration_toolbar(DecorationEditMode mode, uint32_t flip_flags,
                                          float vx, float vy);

/* Runtime API (no-op stubs in unit-test builds). */
void     ui_mouse_install_hooks();
void     ui_mouse_set_enabled(bool enabled);
bool     ui_mouse_is_active();
void     ui_mouse_update_viewport(unsigned win_w, unsigned win_h);
void     ui_mouse_on_move(float wx, float wy);
bool     ui_mouse_on_lclick(float wx, float wy);
void     ui_mouse_on_lbutton_up();
bool     ui_mouse_on_rclick();
bool     ui_mouse_on_wheel(int notches);
bool     ui_mouse_on_wheel_ex(int notches, unsigned mods);
void     ui_mouse_on_decoration_drag(DecorDragKind kind, float win_dx, float win_dy, unsigned mods);
bool     ui_mouse_on_decoration_nudge(DecorActionId action, unsigned mods);
unsigned ui_mouse_poll_pad_bits();
void     ui_mouse_reset_pulses();
bool     ui_mouse_get_virtual_pos(float* out_vx, float* out_vy);
UiHoverOverlay         ui_mouse_get_hover_overlay();
DecorationEditMode     ui_mouse_get_decoration_mode();
DecorationOverlayState ui_mouse_get_decoration_overlay();
TopBarGuideState       ui_mouse_get_top_bar_guide();
LockSightState         ui_get_lock_sight_state();

/* Multi-title runtime bridge (sibling titles register their guest-hook UI mouse
 * handlers here so acv_input & acv_menu drive them identically with zero ACV VA bleed). */
struct UiMouseTitleOps {
    void           (*set_enabled)(bool enabled) = nullptr;
    bool           (*is_active)() = nullptr;
    void           (*update_viewport)(unsigned win_w, unsigned win_h) = nullptr;
    void           (*on_move)(float wx, float wy) = nullptr;
    bool           (*on_lclick)(float wx, float wy) = nullptr;
    void           (*on_lbutton_up)() = nullptr;
    bool           (*on_rclick)() = nullptr;
    bool           (*on_wheel_ex)(int notches, unsigned mods) = nullptr;
    void           (*on_decoration_drag)(DecorDragKind kind, float win_dx, float win_dy, unsigned mods) = nullptr;
    bool           (*on_decoration_nudge)(DecorActionId action, unsigned mods) = nullptr;
    unsigned       (*poll_pad_bits)() = nullptr;
    void           (*reset_pulses)() = nullptr;
    bool           (*get_virtual_pos)(float* out_vx, float* out_vy) = nullptr;
    UiHoverOverlay (*get_hover_overlay)() = nullptr;
    DecorationEditMode     (*get_decoration_mode)() = nullptr;
    DecorationOverlayState (*get_decoration_overlay)() = nullptr;
    TopBarGuideState       (*get_top_bar_guide)() = nullptr;
    LockSightState (*get_lock_sight_state)() = nullptr;
};
void ui_mouse_register_title_ops(const UiMouseTitleOps* ops);

} // namespace acv
