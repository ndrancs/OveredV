/*
 * Standalone unit tests for port/acv_ui_mouse.cpp pure geometry & pulse helpers
 * (compile with -DACV_UI_MOUSE_UNIT_TEST).
 */
#include "acv_ui_mouse.h"

#include <cassert>
#include <cmath>
#include <cstdio>

namespace {

void test_virtual_mapping()
{
    float vx = 0.0f, vy = 0.0f;

    /* Native 1280x720 1:1 mapping */
    assert(acv::map_window_to_virtual_1280x720(640.0f, 360.0f, 1280, 720, &vx, &vy));
    assert(std::fabs(vx - 640.0f) < 0.01f && std::fabs(vy - 360.0f) < 0.01f);

    /* Scaled 16:9 (1920x1080 -> 1.5x) */
    assert(acv::map_window_to_virtual_1280x720(960.0f, 540.0f, 1920, 1080, &vx, &vy));
    assert(std::fabs(vx - 640.0f) < 0.01f && std::fabs(vy - 360.0f) < 0.01f);

    /* Pillarboxed ultrawide (2560x1080 -> scale=1.5, ox=320) */
    assert(!acv::map_window_to_virtual_1280x720(100.0f, 540.0f, 2560, 1080, &vx, &vy));
    assert(acv::map_window_to_virtual_1280x720(320.0f, 0.0f, 2560, 1080, &vx, &vy));
    assert(std::fabs(vx - 0.0f) < 0.01f && std::fabs(vy - 0.0f) < 0.01f);
    assert(acv::map_window_to_virtual_1280x720(2240.0f, 1080.0f, 2560, 1080, &vx, &vy));
    assert(std::fabs(vx - 1280.0f) < 0.01f && std::fabs(vy - 720.0f) < 0.01f);

    /* Letterboxed 16:10 (1280x800 -> scale=1.0, oy=40) */
    assert(!acv::map_window_to_virtual_1280x720(640.0f, 10.0f, 1280, 800, &vx, &vy));
    assert(acv::map_window_to_virtual_1280x720(640.0f, 40.0f, 1280, 800, &vx, &vy));
    assert(std::fabs(vx - 640.0f) < 0.01f && std::fabs(vy - 0.0f) < 0.01f);

    /* 16:10 with RSX_ASPECT=16:10 (Steam Deck 1280x800): the frame fills the window, but the
     * 2D UI layer sits unstretched in the centered 16:9 sub-rect y=40..760. */
    {
        const float ar = acv::parse_rsx_aspect("16:10");
        acv::PresentationRect full{}, ui{};
        assert(acv::compute_presentation_rect(1280, 800, ar, &full));
        assert(std::fabs(full.oy) < 0.01f && std::fabs(full.vh - 800.0f) < 0.01f);
        assert(acv::compute_ui_presentation_rect(1280, 800, ar, &ui));
        assert(std::fabs(ui.ox) < 0.01f && std::fabs(ui.vw - 1280.0f) < 0.01f);
        assert(std::fabs(ui.oy - 40.0f) < 0.01f && std::fabs(ui.vh - 720.0f) < 0.01f);

        assert(!acv::map_window_to_virtual_1280x720(640.0f, 39.0f, 1280, 800, &vx, &vy, ar));
        assert(!acv::map_window_to_virtual_1280x720(640.0f, 761.0f, 1280, 800, &vx, &vy, ar));
        assert(acv::map_window_to_virtual_1280x720(640.0f, 40.0f, 1280, 800, &vx, &vy, ar));
        assert(std::fabs(vx - 640.0f) < 0.01f && std::fabs(vy - 0.0f) < 0.01f);
        assert(acv::map_window_to_virtual_1280x720(320.0f, 400.0f, 1280, 800, &vx, &vy, ar));
        assert(std::fabs(vx - 320.0f) < 0.01f && std::fabs(vy - 360.0f) < 0.01f);
        assert(acv::map_window_to_virtual_1280x720(1280.0f, 760.0f, 1280, 800, &vx, &vy, ar));
        assert(std::fabs(vx - 1280.0f) < 0.01f && std::fabs(vy - 720.0f) < 0.01f);
        /* 1 window px == 1 virtual px on both axes (no 11.1% vertical stretch). */
        float vx2 = 0.0f, vy2 = 0.0f;
        assert(acv::map_window_to_virtual_1280x720(100.0f, 140.0f, 1280, 800, &vx, &vy, ar));
        assert(acv::map_window_to_virtual_1280x720(200.0f, 240.0f, 1280, 800, &vx2, &vy2, ar));
        assert(std::fabs((vx2 - vx) - 100.0f) < 0.01f && std::fabs((vy2 - vy) - 100.0f) < 0.01f);

        /* Scaled 16:10 (2560x1600): sub-rect y=80..1520, scale 2. */
        assert(acv::compute_ui_presentation_rect(2560, 1600, ar, &ui));
        assert(std::fabs(ui.oy - 80.0f) < 0.01f && std::fabs(ui.vh - 1440.0f) < 0.01f);
        assert(acv::map_window_to_virtual_1280x720(1280.0f, 800.0f, 2560, 1600, &vx, &vy, ar));
        assert(std::fabs(vx - 640.0f) < 0.01f && std::fabs(vy - 360.0f) < 0.01f);

        /* Non-16:10 window (1280x720) with RSX_ASPECT=16:10:
         * - whole-frame 16:9 letterbox (Workshop/menus) presents at full 1280x720;
         * - RSX_UI_UNSTRETCH=0 falls back to compute_presentation_rect (64,0,1152,720). */
        assert(acv::compute_ui_presentation_rect(1280, 720, ar, &ui, true, true));
        assert(std::fabs(ui.ox - 0.0f) < 0.01f && std::fabs(ui.oy - 0.0f) < 0.01f &&
               std::fabs(ui.vw - 1280.0f) < 0.01f && std::fabs(ui.vh - 720.0f) < 0.01f);
        assert(acv::compute_ui_presentation_rect(1280, 720, ar, &ui, false, false));
        assert(std::fabs(ui.ox - 64.0f) < 0.01f && std::fabs(ui.oy - 0.0f) < 0.01f &&
               std::fabs(ui.vw - 1152.0f) < 0.01f && std::fabs(ui.vh - 720.0f) < 0.01f);

        /* 16:9 and no override: UI rect == presentation rect. */
        const float others[] = { 0.0f, 16.0f / 9.0f };
        const unsigned dims[][2] = { {1280, 720}, {1920, 1080} };
        for (int i = 0; i < 2; i++) {
            assert(acv::compute_presentation_rect(dims[i][0], dims[i][1], others[i], &full));
            assert(acv::compute_ui_presentation_rect(dims[i][0], dims[i][1], others[i], &ui, false, true));
            assert(ui.ox == full.ox && ui.oy == full.oy && ui.vw == full.vw && ui.vh == full.vh);
        }
        /* 21:9 and 32:9: both whole-frame menu pillarbox (lb=true) AND combat HUD horizontal
         * squeeze (lb=false, un=true) place the 2D UI layer in the centered 16:9 band. */
        {
            const float ar21 = acv::parse_rsx_aspect("21:9");
            const float ar32 = acv::parse_rsx_aspect("32:9");
            for (int lb = 0; lb <= 1; lb++) {
                const bool lbf = (lb != 0);
                /* 2560x1080 with 21:9 aspect override (2560/1080 = 2.3704 vs 21/9 = 2.3333 -> 2520x1080 frame,
                 * centered 16:9 band inside 2520x1080 is 1920x1080 at ox=320). */
                assert(acv::compute_ui_presentation_rect(2560, 1080, ar21, &ui, lbf, true));
                assert(std::fabs(ui.ox - 320.0f) < 1.0f && std::fabs(ui.oy) < 0.5f &&
                       std::fabs(ui.vw - 1920.0f) < 1.0f && std::fabs(ui.vh - 1080.0f) < 0.5f);
                assert(!acv::map_window_to_virtual_1280x720(100.0f, 540.0f, 2560, 1080, &vx, &vy, ar21, lbf, true));
                assert(acv::map_window_to_virtual_1280x720(320.0f, 0.0f, 2560, 1080, &vx, &vy, ar21, lbf, true));
                assert(std::fabs(vx) < 0.5f && std::fabs(vy) < 0.5f);

                assert(acv::compute_ui_presentation_rect(3840, 1080, ar32, &ui, lbf, true));
                assert(std::fabs(ui.ox - 960.0f) < 0.5f && std::fabs(ui.oy) < 0.5f &&
                       std::fabs(ui.vw - 1920.0f) < 0.5f && std::fabs(ui.vh - 1080.0f) < 0.5f);
                assert(!acv::map_window_to_virtual_1280x720(400.0f, 540.0f, 3840, 1080, &vx, &vy, ar32, lbf, true));
                assert(acv::map_window_to_virtual_1280x720(1920.0f, 540.0f, 3840, 1080, &vx, &vy, ar32, lbf, true));
                assert(std::fabs(vx - 640.0f) < 0.5f && std::fabs(vy - 360.0f) < 0.5f);
            }
            /* RSX_UI_UNSTRETCH=0 falls back to full wide presentation rect. */
            assert(acv::compute_ui_presentation_rect(3840, 1080, ar32, &ui, true, false));
            assert(std::fabs(ui.ox) < 0.5f && std::fabs(ui.vw - 3840.0f) < 0.5f);
            assert(acv::compute_ui_presentation_rect(3840, 1080, ar32, &ui, false, false));
            assert(std::fabs(ui.ox) < 0.5f && std::fabs(ui.vw - 3840.0f) < 0.5f);
        }
        assert(!acv::compute_ui_presentation_rect(1280, 800, ar, nullptr));
        assert(!acv::compute_ui_presentation_rect(0, 800, ar, &ui));
    }

    /* Menu / cutscene / non-combat 16:9 letterbox policy (microseconds). */
    {
        const uint64_t s = 1000000ull;
        assert(acv::menu_letterbox_policy(false, 0, 0, 10 * s));           /* boot/FMV/cutscene before combat -> 16:9 */
        assert(acv::menu_letterbox_policy(true, 5 * s, 0, 10 * s));        /* menu before combat -> 16:9 */
        assert(!acv::menu_letterbox_policy(false, 0, 10 * s - 100000ull, 10 * s)); /* active 3D combat -> ultrawide/16:10 */
        assert(!acv::menu_letterbox_policy(true, 5 * s, 10 * s - 100000ull, 10 * s)); /* combat HUD live under overlay */
        assert(!acv::menu_letterbox_policy(true, 8 * s, 8 * s - 50000ull, 60 * s));   /* pause opened in combat */
        assert(!acv::menu_letterbox_policy(true, 8 * s, 8 * s + 200000ull, 60 * s));  /* result dialog at mission end */
        assert(acv::menu_letterbox_policy(true, 20 * s, 8 * s, 21 * s));   /* garage menu after combat -> 16:9 */
        assert(acv::menu_letterbox_policy(false, 0, 8 * s, 21 * s));       /* cutscene / View Mode after combat -> 16:9 */
    }

    /* Degenerate inputs */
    assert(!acv::map_window_to_virtual_1280x720(10.0f, 10.0f, 0, 720, &vx, &vy));
    assert(!acv::map_window_to_virtual_1280x720(10.0f, 10.0f, 1280, 0, &vx, &vy));
    assert(!acv::map_window_to_virtual_1280x720(10.0f, 10.0f, 1280, 720, nullptr, &vy));

    /* RSX_ASPECT parser & stretched presentation viewport */
    assert(std::fabs(acv::parse_rsx_aspect("21:9") - (21.0f / 9.0f)) < 0.001f);
    assert(std::fabs(acv::parse_rsx_aspect("2560x1080") - (2560.0f / 1080.0f)) < 0.001f);
    assert(std::fabs(acv::parse_rsx_aspect("4/3") - (4.0f / 3.0f)) < 0.001f);
    assert(std::fabs(acv::parse_rsx_aspect("2.39") - 2.39f) < 0.001f);
    assert(acv::parse_rsx_aspect(nullptr) == 0.0f);
    assert(acv::parse_rsx_aspect("") == 0.0f);
    assert(acv::parse_rsx_aspect("invalid") == 0.0f);
    assert(acv::parse_rsx_aspect("0.2") == 0.0f);
    assert(acv::parse_rsx_aspect("9.5") == 0.0f);

    /* Ultrawide 2560x1080 with RSX_ASPECT=2560x1080 fills full width (no pillarbox);
     * with ui_unstretch_active=true the 2D UI layer sits in the centered 16:9 band (x=320..2240),
     * while with ui_unstretch_active=false it spans the full 2560x1080 rect. */
    const float ar_uw = acv::parse_rsx_aspect("2560x1080");
    acv::PresentationRect pr{};
    assert(acv::compute_presentation_rect(2560, 1080, ar_uw, &pr));
    assert(std::fabs(pr.ox) < 0.5f && std::fabs(pr.oy) < 0.5f &&
           std::fabs(pr.vw - 2560.0f) < 1.0f && std::fabs(pr.vh - 1080.0f) < 1.0f);
    assert(acv::map_window_to_virtual_1280x720(128.0f, 540.0f, 2560, 1080, &vx, &vy, ar_uw, false, false));
    assert(std::fabs(vx - 64.0f) < 0.5f && std::fabs(vy - 360.0f) < 0.5f);
    assert(!acv::map_window_to_virtual_1280x720(128.0f, 540.0f, 2560, 1080, &vx, &vy, ar_uw, false, true));
    assert(acv::map_window_to_virtual_1280x720(1280.0f, 540.0f, 2560, 1080, &vx, &vy, ar_uw, false, true));
    assert(std::fabs(vx - 640.0f) < 0.5f && std::fabs(vy - 360.0f) < 0.5f);

    /* 4:3 override on 1920x1080 pillarboxes to 1440x1080 centered at ox=240 */
    const float ar_43 = acv::parse_rsx_aspect("4:3");
    assert(acv::compute_presentation_rect(1920, 1080, ar_43, &pr));
    assert(std::fabs(pr.ox - 240.0f) < 1.0f && std::fabs(pr.vw - 1440.0f) < 1.0f);
    assert(!acv::map_window_to_virtual_1280x720(100.0f, 540.0f, 1920, 1080, &vx, &vy, ar_43));
    assert(acv::map_window_to_virtual_1280x720(960.0f, 540.0f, 1920, 1080, &vx, &vy, ar_43));
    assert(std::fabs(vx - 640.0f) < 0.5f && std::fabs(vy - 360.0f) < 0.5f);

    std::printf("  [PASS] test_virtual_mapping\n");
}

void test_hit_testing()
{
    acv::UiWidgetHit widgets[5]{};
    /* 0: full-screen backdrop — must be rejected */
    widgets[0] = {0x100, 0x200, 0, 0.0f, 0.0f, 1280.0f, 720.0f, false};
    /* 1: large panel container */
    widgets[1] = {0x100, 0x201, 1, 100.0f, 100.0f, 600.0f, 400.0f, false};
    /* 2: button nested inside panel — smallest area wins */
    widgets[2] = {0x100, 0x202, 2, 200.0f, 200.0f, 340.0f, 244.0f, false};
    /* 3: sibling button */
    widgets[3] = {0x100, 0x203, 3, 370.0f, 200.0f, 510.0f, 244.0f, true};
    /* 4: tiny degenerate rect (<4px) — must be rejected */
    widgets[4] = {0x100, 0x204, 4, 210.0f, 210.0f, 212.0f, 212.0f, false};

    /* Over button 2 (also inside panel 1 and backdrop 0 and touching degenerate 4) */
    assert(acv::hit_test_ui_widgets(widgets, 5, 211.0f, 211.0f) == 2);
    /* Over button 3 */
    assert(acv::hit_test_ui_widgets(widgets, 5, 420.0f, 220.0f) == 3);
    /* Inside panel 1 outside both buttons */
    assert(acv::hit_test_ui_widgets(widgets, 5, 120.0f, 120.0f) == 1);
    /* Outside panel 1 (only inside rejected full-screen backdrop 0) */
    assert(acv::hit_test_ui_widgets(widgets, 5, 10.0f, 10.0f) == -1);
    /* Out of virtual bounds */
    assert(acv::hit_test_ui_widgets(widgets, 5, -5.0f, 220.0f) == -1);
    assert(acv::hit_test_ui_widgets(widgets, 5, 1300.0f, 220.0f) == -1);

    std::printf("  [PASS] test_hit_testing\n");
}

void test_pulse_queue()
{
    acv::MenuPulseQueue q;
    assert(q.empty());
    assert(q.poll() == 0u);
    assert(!q.enqueue(0u, 2, 2));

    /* Enqueue CROSS (hold=2, gap=2) then CIRCLE (hold=1, gap=1) */
    assert(q.enqueue(0x4000u, 2, 2));
    assert(q.enqueue(0x2000u, 1, 1));
    assert(!q.empty());

    assert(q.poll() == 0x4000u); /* CROSS hold 1 */
    assert(q.poll() == 0x4000u); /* CROSS hold 2 */
    assert(q.poll() == 0u);      /* CROSS gap 1 */
    assert(q.poll() == 0u);      /* CROSS gap 2 */
    assert(q.poll() == 0x2000u); /* CIRCLE hold 1 */
    assert(q.poll() == 0u);      /* CIRCLE gap 1 */
    assert(q.empty());
    assert(q.poll() == 0u);

    /* Capacity limit */
    for (int i = 0; i < acv::MenuPulseQueue::kCapacity; i++) {
        assert(q.enqueue(0x0010u, 1, 1));
    }
    assert(!q.enqueue(0x0010u, 1, 1));
    q.clear();
    assert(q.empty());
    assert(q.poll() == 0u);

    std::printf("  [PASS] test_pulse_queue\n");
}

void test_list_top_index_and_cells()
{
    /* Clamped top-anchored (anchor=0, scroll=0): vis=6, total=10 */
    assert(acv::compute_list_top_index(0, 6, 10, 0, 0) == 0);
    assert(acv::compute_list_top_index(2, 6, 10, 0, 0) == 2);
    assert(acv::compute_list_top_index(8, 6, 10, 0, 0) == 4); /* clamped to total-vis=4 */

    /* Clamped center-anchored (anchor=1, scroll=0): vis=6, total=10 -> offset=-3 */
    assert(acv::compute_list_top_index(0, 6, 10, 1, 0) == 0);
    assert(acv::compute_list_top_index(3, 6, 10, 1, 0) == 0);
    assert(acv::compute_list_top_index(4, 6, 10, 1, 0) == 1);
    assert(acv::compute_list_top_index(9, 6, 10, 1, 0) == 4);

    /* Clamped bottom-anchored (anchor=2, scroll=0): vis=6, total=10 -> offset=-5 */
    assert(acv::compute_list_top_index(0, 6, 10, 2, 0) == 0);
    assert(acv::compute_list_top_index(5, 6, 10, 2, 0) == 0);
    assert(acv::compute_list_top_index(6, 6, 10, 2, 0) == 1);

    /* Paged (scroll=2): vis=5, total=13 */
    assert(acv::compute_list_top_index(0, 5, 13, 0, 2) == 0);
    assert(acv::compute_list_top_index(4, 5, 13, 0, 2) == 0);
    assert(acv::compute_list_top_index(5, 5, 13, 0, 2) == 5);
    assert(acv::compute_list_top_index(12, 5, 13, 0, 2) == 10);

    /* Circular center-anchored (anchor=1, scroll=1): vis=5, total=8 -> offset=-2, unclamped */
    assert(acv::compute_list_top_index(0, 5, 8, 1, 1) == -2);
    assert(acv::compute_list_top_index(7, 5, 8, 1, 1) == 5);

    /* Invalid inputs */
    assert(acv::compute_list_top_index(-1, 5, 10, 0, 0) == -1);
    assert(acv::compute_list_top_index(10, 5, 10, 0, 0) == -1);
    assert(acv::compute_list_top_index(0, 0, 10, 0, 0) == -1);
    assert(acv::compute_list_top_index(0, 5, 0, 0, 0) == -1);

    /* 1D vertical list expansion (vis=5, total=8, cur=2, center-anchored, clamped):
     * top_row = clamp(2 - 2, 0, 3) = 0 -> rows 0..4 visible.
     * Rows 0, 1, 2 keep top_row=0 (shifts_view=false); rows 3, 4 shift top_row (shifts_view=true). */
    std::vector<acv::UiWidgetHit> cells;
    acv::ListAxisInfo dummy_x{};
    acv::ListAxisInfo y1d{2, 5, 8, 0, 1, 0};
    assert(acv::expand_list_cells(0x1000, 0x2000, 42, true,
                                  100.0f, 100.0f, 400.0f, 350.0f,
                                  acv::ListCtrlKind::List1D, dummy_x, y1d, 8, cells));
    assert(cells.size() == 5);
    assert(cells[0].cell_row == 0 && !cells[0].focused && !cells[0].shifts_view);
    assert(cells[2].cell_row == 2 && cells[2].focused && !cells[2].shifts_view);
    assert(cells[3].cell_row == 3 && cells[3].shifts_view);
    assert(std::fabs(cells[2].top - 200.0f) < 0.01f && std::fabs(cells[2].bottom - 250.0f) < 0.01f);
    assert(acv::hit_test_ui_widgets(cells.data(), static_cast<int>(cells.size()), 250.0f, 225.0f) == 2);

    /* 2D partial-last-row grid expansion (4 cols x 3 rows, total_items=10 -> last row only cols 0..1) */
    cells.clear();
    acv::ListAxisInfo gx{1, 4, 4, 0, 0, 0};
    acv::ListAxisInfo gy{2, 3, 3, 0, 0, 0};
    assert(acv::expand_list_cells(0x1000, 0x3000, 77, true,
                                  100.0f, 100.0f, 500.0f, 400.0f,
                                  acv::ListCtrlKind::List2D, gx, gy, 10, cells));
    assert(cells.size() == 10);
    /* Cell (col=1, row=2) is index 9 and focused; trailing slots (2,2) and (3,2) omitted. */
    assert(cells[9].cell_col == 1 && cells[9].cell_row == 2 && cells[9].focused);
    assert(acv::hit_test_ui_widgets(cells.data(), static_cast<int>(cells.size()), 450.0f, 350.0f) == -1);
    assert(acv::hit_test_ui_widgets(cells.data(), static_cast<int>(cells.size()), 250.0f, 350.0f) == 9);

    /* Circular 1D list (vis=5, total=8, cur=0, anchor=1, scroll=1):
     * top=-2 -> visible slots show items 6, 7, 0, 1, 2, and circular_y is set. */
    cells.clear();
    acv::ListAxisInfo yc{0, 5, 8, -2, 1, 1};
    assert(acv::expand_list_cells(0x1000, 0x4000, 88, true,
                                  100.0f, 100.0f, 300.0f, 350.0f,
                                  acv::ListCtrlKind::List1D, dummy_x, yc, 8, cells));
    assert(cells.size() == 5);
    assert(cells[0].cell_row == 6 && cells[0].shifts_view && cells[0].circular_y);
    assert(cells[1].cell_row == 7 && cells[1].shifts_view);
    assert(cells[2].cell_row == 0 && cells[2].focused && !cells[2].shifts_view);
    assert(cells[3].cell_row == 1 && cells[3].shifts_view);
    assert(cells[4].cell_row == 2 && cells[4].shifts_view);

    /* Animated disp_cur alignment (List2D::Draw uses axis.disp_cur, not axis.cur):
     * cur=4, disp_cur=2 (still sliding from 2->4), vis=5, total=9, anchor=1, scroll=0:
     * visual top uses disp_cur=2 -> rows 0..4 on screen, scrolling=true propagated. */
    cells.clear();
    acv::ListAxisInfo y_anim{4, 5, 9, 0, 1, 0, 2, true};
    assert(acv::expand_list_cells(0x1000, 0x4100, 89, true,
                                  100.0f, 100.0f, 300.0f, 350.0f,
                                  acv::ListCtrlKind::List1D, dummy_x, y_anim, 9, cells));
    assert(cells.size() == 5);
    assert(cells[0].cell_row == 0 && cells[0].list_scrolling);
    assert(cells[4].cell_row == 4 && cells[4].focused && cells[4].list_scrolling);

    /* Single-item list inside a 6-slot container (vis=6, total=1) must expand to 1 exact cell */
    cells.clear();
    acv::ListAxisInfo y1{0, 6, 1, 0, 1, 0};
    assert(acv::expand_list_cells(0x1000, 0x5000, 99, true,
                                  86.0f, 220.0f, 170.0f, 562.0f,
                                  acv::ListCtrlKind::List2D, acv::ListAxisInfo{0, 1, 1, 0, 0, 0}, y1, 1, cells));
    assert(cells.size() == 1);
    assert(std::fabs(cells[0].top - 220.0f) < 0.01f && std::fabs(cells[0].bottom - 277.0f) < 0.01f);
    /* Empty slots below the 1 item must NOT hit-test */
    assert(acv::hit_test_ui_widgets(cells.data(), static_cast<int>(cells.size()), 128.0f, 400.0f) == -1);

    /* Companion horizontal carousel flag propagates cleanly to all visible slots */
    cells.clear();
    acv::ListAxisInfo hx{8, 7, 14, 8, 0, 1};
    acv::ListAxisInfo hy{0, 1, 1, 0, 0, 0};
    assert(acv::expand_list_cells(0x1000, 0x6000, 100, false,
                                  86.0f, 148.0f, 686.0f, 202.0f,
                                  acv::ListCtrlKind::List2D, hx, hy, 14, cells, true));
    assert(cells.size() == 7);
    assert(cells[0].is_hcarousel && cells[0].vis_col == 0 && cells[0].cell_col == 8);
    assert(cells[5].is_hcarousel && cells[5].vis_col == 5 && cells[5].cell_col == 13);

    /* Closed-loop Lua list stepper direction & circular shortest path */
    assert(acv::choose_list_step_pad_bit(0, 1, 0, 1, 1, false) == 0u);
    assert(acv::choose_list_step_pad_bit(0, 1, 0, 0, 1, false) == 0x0010u); /* Up */
    assert(acv::choose_list_step_pad_bit(0, 1, 0, 4, 1, false) == 0x0040u); /* Down */
    assert(acv::choose_list_step_pad_bit(2, 0, 5, 0, 8, false) == 0x0020u); /* Right */
    assert(acv::choose_list_step_pad_bit(5, 0, 2, 0, 8, false) == 0x0080u); /* Left */
    /* Circular X wrap (total=14): 12 -> 1 is +3 forward vs -11 backward -> Right */
    assert(acv::choose_list_step_pad_bit(12, 0, 1, 0, 14, true) == 0x0020u);
    /* Circular X overshoot self-correction: 9 -> 8 is +13 forward vs -1 backward -> Left */
    assert(acv::choose_list_step_pad_bit(9, 0, 8, 0, 14, true) == 0x0080u);
    /* Circular Y wrap (total=9): 8 -> 1 is +2 Down vs -7 Up -> Down; 1 -> 8 is -2 Up -> Up */
    assert(acv::choose_list_step_pad_bit(0, 8, 0, 1, 1, false, 9, true) == 0x0040u);
    assert(acv::choose_list_step_pad_bit(0, 1, 0, 8, 1, false, 9, true) == 0x0010u);
    /* Non-circular Y (total=9): 8 -> 1 must walk Up (never wrap) */
    assert(acv::choose_list_step_pad_bit(0, 8, 0, 1, 1, false, 9, false) == 0x0010u);

    std::printf("  [PASS] test_list_top_index_and_cells\n");
}

void test_sliders_steppers_and_companion_strip()
{
    /* Horizontal CMenuSliderCtrl value mapping (Paint RGB 0..255 along track 183..616) */
    assert(acv::compute_slider_value(183.0f, 183.0f, 616.0f, 0, 255) == 0);
    assert(acv::compute_slider_value(100.0f, 183.0f, 616.0f, 0, 255) == 0);
    assert(acv::compute_slider_value(616.0f, 183.0f, 616.0f, 0, 255) == 255);
    assert(acv::compute_slider_value(700.0f, 183.0f, 616.0f, 0, 255) == 255);
    assert(acv::compute_slider_value(399.5f, 183.0f, 616.0f, 0, 255) == 128);
    assert(acv::compute_slider_value(399.5f, 616.0f, 183.0f, 0, 255) == 0); /* invalid track */

    /* Options Music Volume row sub-shapes -> detects exact < > arrows at 488 and 963 */
    const acv::UiSubRect vol_shapes[] = {
        { 1, 1, 1076, 32 },
        { 0, 0, 1077, 33 },
        { 4, 3, 374, 30 },
        { 702, 3, 1072, 30 },
        { 484, 11, 492, 24 }, /* left arrow */
        { 959, 11, 967, 24 }, /* right arrow */
    };
    float lx = 0.0f, rx = 0.0f;
    assert(acv::detect_lr_stepper_arrows(vol_shapes, 6, 33.0f, &lx, &rx));
    assert(std::fabs(lx - 488.0f) < 0.1f && std::fabs(rx - 963.0f) < 0.1f);

    /* Options Auto Purge toggle row -> detects < > arrows at 409 and 570 */
    const acv::UiSubRect tog_shapes[] = {
        { 0, 0, 600, 33 },
        { 4, 3, 374, 30 },
        { 405, 10, 413, 23 },
        { 566, 10, 574, 23 },
    };
    assert(acv::detect_lr_stepper_arrows(tog_shapes, 4, 33.0f, &lx, &rx));
    assert(std::fabs(lx - 409.0f) < 0.1f && std::fabs(rx - 570.0f) < 0.1f);

    /* Plain action button (Screen Settings / Default / Paint Main) -> MUST NOT match */
    const acv::UiSubRect btn_shapes[] = {
        { 0, 0, 255, 33 },
        { 4, 3, 184, 30 },
        { 184, 3, 251, 30 },
        { 195, 10, 216, 31 }, /* single 21x21 paint swatch */
    };
    assert(!acv::detect_lr_stepper_arrows(btn_shapes, 4, 33.0f, &lx, &rx));

    /* Stepper click direction: wide volume bar vs compact ON/OFF toggle */
    assert(acv::choose_lr_stepper_pad_bit(200.0f, 590.0f, 1065.0f) == 0u);      /* label click on wide bar = focus only */
    assert(acv::choose_lr_stepper_pad_bit(590.0f, 590.0f, 1065.0f) == 0x0080u); /* left arrow / left half = Left */
    assert(acv::choose_lr_stepper_pad_bit(900.0f, 590.0f, 1065.0f) == 0x0020u); /* right half = Right */
    assert(acv::choose_lr_stepper_pad_bit(200.0f, 511.0f, 672.0f)  == 0x0020u); /* label click on compact toggle = flip */
    assert(acv::choose_lr_stepper_pad_bit(515.0f, 511.0f, 672.0f)  == 0x0080u); /* left side of toggle = Left */
    assert(acv::choose_lr_stepper_pad_bit(665.0f, 511.0f, 672.0f)  == 0x0020u); /* right side of toggle = Right */

    /* Companion strip dialog filter (Screen Settings 462x27 swatch bar vs full/popup dialogs) */
    assert(acv::is_companion_strip_dialog(462.0f, 27.0f));
    assert(acv::is_companion_strip_dialog(228.0f, 41.0f)); /* Paint button label sub-dialog */
    assert(!acv::is_companion_strip_dialog(1280.0f, 720.0f));
    assert(!acv::is_companion_strip_dialog(538.0f, 155.0f)); /* CMessageBoxDialog popup */

    /* Codex P2 #4 regression: two-pass immutable orphan label filter must NOT corrupt later
     * comparisons during compaction ([A inside B(subdlg), B(subdlg), C(orphan), D(orphan inside C)]
     * -> must drop ONLY A, surviving B, C, D!). */
    {
        std::vector<acv::UiWidgetHit> ws;
        auto mk = [](int32_t id, float l, float t, float r, float b) {
            acv::UiWidgetHit h{};
            h.dlg_va = 0x1000u; h.obj_va = static_cast<uint32_t>(0x2000 + id);
            h.id = id; h.left = l; h.top = t; h.right = r; h.bottom = b;
            return h;
        };
        ws.push_back(mk(1008, 103, 272, 278, 294)); /* A: orphan label inside B */
        ws.push_back(mk(8121,  74, 261, 302, 302)); /* B: real Pattern button (has subdlg) */
        ws.push_back(mk(9001, 400, 100, 600, 200)); /* C: plain button without subdlg */
        ws.push_back(mk(9002, 420, 120, 580, 180)); /* D: plain button inside C (neither has subdlg) */
        std::vector<bool> cand  = { true, false, true, true };
        std::vector<bool> subdg = { false, true, false, false };
        acv::filter_contained_orphan_widgets(ws, 0, cand, subdg);
        assert(ws.size() == 3);
        assert(ws[0].id == 8121 && ws[1].id == 9001 && ws[2].id == 9002);
    }

    /* Workshop Cust. / Paint / Emblem hover policy: non-shifting cells highlight
     * immediately when settled, whereas view-shifting cells (anc=1 / circular lists) and
     * mid-animation lists stay steady on hover so they never runaway-scroll. */
    {
        assert(acv::should_hover_select_list_cell(false, false));  /* settled fixed cell -> hover OK */
        assert(!acv::should_hover_select_list_cell(false, true));  /* animating -> wait */
        assert(!acv::should_hover_select_list_cell(true,  false)); /* view-shifting -> wheel/click only */
        assert(!acv::should_hover_select_list_cell(true,  true));  /* view-shifting + animating -> block */
    }

    std::printf("  [PASS] test_sliders_steppers_and_companion_strip\n");
}

void test_decoupled_viewport_wheel_and_cursor_rect()
{
    /* 1. Center-anchored clamped list (Workshop/Assembly style: vis=7, total=10, anc=1, scr=0):
     * first wheel notch down from disp=0 (top=0) MUST immediately shift top from 0 -> 1! */
    {
        const int d1 = acv::step_list_disp_for_wheel(0, 7, 10, 1, 0, +1);
        assert(acv::compute_list_top_index(d1, 7, 10, 1, 0) == 1);
        const int d2 = acv::step_list_disp_for_wheel(d1, 7, 10, 1, 0, +1);
        assert(acv::compute_list_top_index(d2, 7, 10, 1, 0) == 2);
        const int d3 = acv::step_list_disp_for_wheel(d2, 7, 10, 1, 0, +1);
        assert(acv::compute_list_top_index(d3, 7, 10, 1, 0) == 3);
        /* Clamped at bottom (max_top = 3): further wheel down stays at top=3. */
        const int d4 = acv::step_list_disp_for_wheel(d3, 7, 10, 1, 0, +2);
        assert(acv::compute_list_top_index(d4, 7, 10, 1, 0) == 3);
        /* Wheel up shifts back immediately 3 -> 2 -> 1 -> 0. */
        const int u1 = acv::step_list_disp_for_wheel(d4, 7, 10, 1, 0, -1);
        assert(acv::compute_list_top_index(u1, 7, 10, 1, 0) == 2);
        const int u2 = acv::step_list_disp_for_wheel(u1, 7, 10, 1, 0, -2);
        assert(acv::compute_list_top_index(u2, 7, 10, 1, 0) == 0);
    }

    /* 2. Circular list (scroll_mode == 1): wraps smoothly in both directions. */
    {
        assert(acv::step_list_disp_for_wheel(0, 5, 8, 1, 1, -1) == 7);
        assert(acv::step_list_disp_for_wheel(7, 5, 8, 1, 1, +1) == 0);
        assert(acv::step_list_disp_for_wheel(2, 5, 8, 0, 1, +3) == 5);
    }

    /* 3. Paged list (scroll_mode == 2): advances by full page. */
    {
        const int p1 = acv::step_list_disp_for_wheel(0, 4, 10, 0, 2, +1);
        assert(acv::compute_list_top_index(p1, 4, 10, 0, 2) == 4);
        const int p2 = acv::step_list_disp_for_wheel(p1, 4, 10, 0, 2, +1);
        assert(acv::compute_list_top_index(p2, 4, 10, 0, 2) == 8);
        const int p3 = acv::step_list_disp_for_wheel(p2, 4, 10, 0, 2, -1);
        assert(acv::compute_list_top_index(p3, 4, 10, 0, 2) == 4);
    }

    /* 4. Short list (total <= vis) stays unchanged on wheel. */
    assert(acv::step_list_disp_for_wheel(2, 7, 5, 1, 0, +1) == 2);

    /* 5. adjust_cursor_rect_for_disp_cur aligns external cursor box to locked viewport! */
    {
        /* Center-anchored list (vis=7, total=8, anc=1, scr=0), cell_h=40, container y=100..380.
         * Selected row cur=5, locked disp_cur=0 (top_disp=0 -> slot_disp=5 -> y=300..340).
         * Vanilla GetCursorRect computed top_cur=1 -> slot_cur=4 -> y=260..300. */
        acv::ListAxisInfo xa{0, 1, 1, 0, 0, 0, 0, false};
        acv::ListAxisInfo ya{5, 7, 8, 0, 1, 0, 0, false};
        float l = 50.0f, t = 260.0f, r = 300.0f, b = 300.0f;
        assert(acv::adjust_cursor_rect_for_disp_cur(&l, &t, &r, &b, xa, ya, true));
        assert(std::fabs(t - 300.0f) < 0.01f && std::fabs(b - 340.0f) < 0.01f);
        assert(std::fabs(l - 50.0f) < 0.01f && std::fabs(r - 300.0f) < 0.01f);

        /* Selected row cur=0 scrolled offscreen when disp_cur=6 (top_disp=3, visible 3..9). */
        acv::ListAxisInfo ya_off{0, 7, 10, 3, 1, 0, 6, false};
        float l2 = 50.0f, t2 = 100.0f, r2 = 300.0f, b2 = 140.0f;
        assert(!acv::adjust_cursor_rect_for_disp_cur(&l2, &t2, &r2, &b2, xa, ya_off, false));
        assert(l2 == 0.0f && t2 == 0.0f && r2 == 0.0f && b2 == 0.0f);
    }

    /* 6. Circular list adjust_cursor_rect_for_disp_cur wraps slot cleanly. */
    {
        /* total=8, vis=5, anc=0, scr=1: cur=1, disp_cur=7 -> visible items [7,0,1,2,3], cur=1 at slot 2!
         * Vanilla GetCursorRect with top_cur=1 put cur=1 at slot 0 (y=100..140). */
        acv::ListAxisInfo xa{};
        acv::ListAxisInfo ya{1, 5, 8, 7, 0, 1, 7, false};
        float l = 10.0f, t = 100.0f, r = 200.0f, b = 140.0f;
        assert(acv::adjust_cursor_rect_for_disp_cur(&l, &t, &r, &b, xa, ya, false));
        assert(std::fabs(t - 180.0f) < 0.01f && std::fabs(b - 220.0f) < 0.01f);
    }

    /* 7. expand_list_cells with view_locked=true does NOT flag disp_cur!=cur as scrolling. */
    {
        acv::ListAxisInfo xa{0, 1, 1, 0, 0, 0, 0, false};
        acv::ListAxisInfo ya{5, 7, 8, 0, 1, 0, 0, false};
        std::vector<acv::UiWidgetHit> out;
        assert(acv::expand_list_cells(0x1000, 0x2000, 1, true, 50.0f, 100.0f, 300.0f, 380.0f,
                                      acv::ListCtrlKind::List2D, xa, ya, 8, out, false, true));
        assert(out.size() == 7);
        assert(!out[0].list_scrolling);
        assert(out[5].focused && out[5].cell_row == 5);
    }

    std::printf("  [PASS] test_decoupled_viewport_wheel_and_cursor_rect\n");
}

void test_mission_map_cursor_and_snap()
{
    const acv::MissionMapNode nodes[] = {
        { 101, 420.0f, 260.0f },
        { 102, 740.0f, 390.0f },
        { -1,  422.0f, 262.0f }, /* invalid mission_id ignored */
    };
    float tx = 0.0f, ty = 0.0f;

    /* Within 24px snap radius of node 0 -> snaps directly to (420, 260). */
    const int hit0 = acv::compute_mission_map_cursor(
        435.0f, 270.0f, 80.0f, 60.0f, 1200.0f, 660.0f, nodes, 3, 24.0f, &tx, &ty);
    assert(hit0 == 0);
    assert(std::fabs(tx - 420.0f) < 0.01f && std::fabs(ty - 260.0f) < 0.01f);

    /* Outside snap radius -> free 1:1 tracking clamped to area_rect, returns -1. */
    const int miss = acv::compute_mission_map_cursor(
        600.0f, 320.0f, 80.0f, 60.0f, 1200.0f, 660.0f, nodes, 3, 24.0f, &tx, &ty);
    assert(miss == -1);
    assert(std::fabs(tx - 600.0f) < 0.01f && std::fabs(ty - 320.0f) < 0.01f);

    /* Beyond area_rect bounds -> clamps cleanly inside [80..1200] x [60..660]. */
    const int clamped = acv::compute_mission_map_cursor(
        10.0f, 710.0f, 80.0f, 60.0f, 1200.0f, 660.0f, nodes, 3, 24.0f, &tx, &ty);
    assert(clamped == -1);
    assert(std::fabs(tx - 80.0f) < 0.01f && std::fabs(ty - 660.0f) < 0.01f);

    /* Degenerate area_rect falls back safely to 1280x720. */
    const int fb = acv::compute_mission_map_cursor(
        735.0f, 385.0f, 0.0f, 0.0f, 0.0f, 0.0f, nodes, 3, 24.0f, &tx, &ty);
    assert(fb == 1);
    assert(std::fabs(tx - 740.0f) < 0.01f && std::fabs(ty - 390.0f) < 0.01f);

    std::printf("  [PASS] test_mission_map_cursor_and_snap\n");
}

void test_grid_direct_set_cur_policy()
{
    constexpr uint32_t kVtGridCtrlEx = 0x01B174E0u;
    constexpr uint32_t kVtList1D     = 0x01B17200u;

    /* Assembly / Shop / Trade: GridCtrlEx inside Lua scene without 0x0104 selchange handler
     * must reject direct SetCur and step via D-Pad so AcsisAdministrator::CurSelPartsIndex stays synced. */
    assert(!acv::list_allows_direct_set_cur_policy(kVtGridCtrlEx, true, false));

    /* Paint / Emblem: GridCtrlEx inside Lua scene WITH 0x0104 handler allows direct SetCur. */
    assert(acv::list_allows_direct_set_cur_policy(kVtGridCtrlEx, true, true));

    /* Pure C++ dialog (no SceneScriptMessageMap) or non-GridCtrlEx list allows direct SetCur. */
    assert(acv::list_allows_direct_set_cur_policy(kVtGridCtrlEx, false, false));
    assert(acv::list_allows_direct_set_cur_policy(kVtList1D, true, false));

    std::printf("  [PASS] test_grid_direct_set_cur_policy\n");
}

} // namespace

int main()
{
    std::printf("=== acv_ui_mouse unit tests ===\n");
    test_virtual_mapping();
    test_hit_testing();
    test_pulse_queue();
    test_list_top_index_and_cells();
    test_sliders_steppers_and_companion_strip();
    test_decoupled_viewport_wheel_and_cursor_rect();
    test_mission_map_cursor_and_snap();
    test_grid_direct_set_cur_policy();
    std::printf("ALL acv_ui_mouse TESTS PASSED\n");
    return 0;
}
