/*
 * Standalone regression tests for GitHub Issues #28 & #32:
 *  - Compounding 1.0x -> 1.25x -> 1.5625x horizontal stretch + double/triple
 *    2D HUD feedback loop when ACV dynamic resolution drops to 1024x720
 *    (sharing pitch=5120 VRAM offsets 0x00A30000 and 0x01170000 with 1280x720
 *    HUD/post-process surfaces) and a mid-frame ZPASS occlusion-query flush
 *    (!s_rf_present) splits the frame across multiple render_frame batches.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "ps3emu/rsx_offrt_select.h"

/* Simulate the exact Issue #28 / #32 mid-frame ZPASS split across Sub-batch A
 * (!is_present: 3D scene renders 1024x720 into 0x00A30000 and 0x01170000) and
 * Sub-batch B (is_present: post-process fp=0x01AFE001 samples 0x00A30000 /
 * 0x01170000 as 1280x720, draws 2D HUD into 1280x720 0x01170000, and blits to
 * backbuffer). */
static void test_issue28_32_midframe_split_no_hud_feedback(void)
{
    const uint32_t kOffSceneA = 0x00A30000u;
    const uint32_t kOffHudB   = 0x01170000u;

    /* Slot layout matching captured manifest:
     *   slot 14: 1280x720 @ 0x01170000 (Frame N-1 HUD composite, write_gen = 100)
     *   slot 19: 1280x720 @ 0x00A30000 (Frame N-1 full-width RT, write_gen = 90)
     *   slot 34: 1024x720 @ 0x00A30000 (Frame N Sub-batch A 3D scene, write_gen = 210)
     *   slot 36: 1024x720 @ 0x01170000 (Frame N Sub-batch A 3D post,  write_gen = 220)
     */
    rsx_lw_tracker lw;
    rsx_lw_reset_all(&lw);

    /* --- Frame N, Sub-batch A (!is_present: ZPASS query wait split) --- */
    rsx_lw_record_rt(&lw, kOffSceneA, 34);
    rsx_lw_record_rt(&lw, kOffHudB,   36);
    /* Sub-batch A ends WITHOUT presentation (s_rf_present == 0). */
    rsx_lw_on_batch_end(&lw, 0);

    /* Layer 1: lw tracker MUST still resolve 0x00A30000 -> 34 and 0x01170000 -> 36
     * at the start of Sub-batch B! */
    uint32_t seq_a = 0, seq_b = 0;
    assert(rsx_lw_find_rt(&lw, kOffSceneA, &seq_a) == 34);
    assert(rsx_lw_find_rt(&lw, kOffHudB,   &seq_b) == 36);
    assert(seq_b > seq_a && seq_a > 0u);

    /* Layer 2 (Case A: Sub-batch A marked slots 34/36 used=1, while Frame N-1
     * slots 14/19 are used=0 OR even if slots 14/19 are used=1 because Sub-batch B's
     * pre-pass marks slot 14 used=1 for the upcoming 1280x720 HUD draw!).
     * Even when slot 14 is marked used=1 in Sub-batch B's pre-pass BEFORE its
     * color_write_gen is bumped, its color_write_gen (100) is older than slot 36's
     * color_write_gen (220) from Sub-batch A! */
    {
        rsx_offrt_sel sel;
        rsx_offrt_sel_init(&sel, 1280u, 720u);
        rsx_offrt_sel_consider(&sel, 14, 1280u, 720u, 1, /*used=*/1, /*gen=*/100ull);
        rsx_offrt_sel_consider(&sel, 36, 1024u, 720u, 1, /*used=*/0, /*gen=*/220ull);
        /* Wait: in Sub-batch B, slot 36 was written in Sub-batch A of Frame N
         * (its used flag was cleared at end of Sub-batch A, while slot 14 gets
         * used=1 if Sub-batch B pre-marks all batch targets, OR during Pass 3
         * lw tracker handles intra-frame order BEFORE off_rt_find_for_tex).
         * Verify BOTH:
         *  (1) When both are used=0 (post-batch query) or both used=1, newer gen wins! */
        rsx_offrt_sel_init(&sel, 1280u, 720u);
        rsx_offrt_sel_consider(&sel, 14, 1280u, 720u, 1, /*used=*/0, /*gen=*/100ull);
        rsx_offrt_sel_consider(&sel, 36, 1024u, 720u, 1, /*used=*/0, /*gen=*/220ull);
        assert(rsx_offrt_sel_pick(&sel) == 36);

        rsx_offrt_sel_init(&sel, 1280u, 720u);
        rsx_offrt_sel_consider(&sel, 14, 1280u, 720u, 1, /*used=*/1, /*gen=*/100ull);
        rsx_offrt_sel_consider(&sel, 36, 1024u, 720u, 1, /*used=*/1, /*gen=*/220ull);
        assert(rsx_offrt_sel_pick(&sel) == 36);

        /*  (2) Active sub-width 1024x720 (used=1) ALWAYS beats inactive stale
         *      1280x720 (used=0), which was the original best_exact_any > best_sub_used bug! */
        rsx_offrt_sel_init(&sel, 1280u, 720u);
        rsx_offrt_sel_consider(&sel, 19, 1280u, 720u, 1, /*used=*/0, /*gen=*/90ull);
        rsx_offrt_sel_consider(&sel, 34, 1024u, 720u, 1, /*used=*/1, /*gen=*/210ull);
        assert(rsx_offrt_sel_pick(&sel) == 34);
    }

    /* Later in Sub-batch B, the 2D HUD pass renders into 1280x720 slot 14
     * (bumping slot 14's write_gen to 250 and updating lw). */
    rsx_lw_record_rt(&lw, kOffHudB, 14);
    assert(rsx_lw_find_rt(&lw, kOffHudB, &seq_b) == 14);

    {
        rsx_offrt_sel sel;
        rsx_offrt_sel_init(&sel, 1280u, 720u);
        rsx_offrt_sel_consider(&sel, 14, 1280u, 720u, 1, /*used=*/1, /*gen=*/250ull);
        rsx_offrt_sel_consider(&sel, 36, 1024u, 720u, 1, /*used=*/1, /*gen=*/220ull);
        /* Final backbuffer blit MUST pick slot 14 (1280x720 with fresh HUD, gen=250)! */
        assert(rsx_offrt_sel_pick(&sel) == 14);
    }

    /* Sub-batch B presents (is_present == 1) -> lw tracker MUST reset cleanly. */
    rsx_lw_on_batch_end(&lw, 1);
    assert(lw.rt_n == 0 && lw.z_n == 0 && lw.tick == 0u);
    assert(rsx_lw_find_rt(&lw, kOffSceneA, NULL) == -1);
    assert(rsx_lw_find_rt(&lw, kOffHudB,   NULL) == -1);
}

/* Small sub-rect / icon RTs (w * 2 < req_w, e.g. 256x720 or 128x128) must NOT
 * hijack a full-screen 1280x720 lookup over an exact 1280x720 RT. */
static void test_small_subrect_does_not_override_exact(void)
{
    rsx_offrt_sel sel;
    rsx_offrt_sel_init(&sel, 1280u, 720u);
    rsx_offrt_sel_consider(&sel, 5, 1280u, 720u, 1, /*used=*/1, /*gen=*/100ull);
    rsx_offrt_sel_consider(&sel, 9,  512u, 720u, 1, /*used=*/1, /*gen=*/300ull);
    assert(rsx_offrt_sel_pick(&sel) == 5);
}

/* Slot drop/eviction/recreation between sub-batches must immediately scrub the
 * stale slot from rsx_lw_tracker without disturbing other tracked offsets. */
static void test_lw_slot_invalidation_and_zeta_recency(void)
{
    rsx_lw_tracker lw;
    rsx_lw_reset_all(&lw);

    rsx_lw_record_rt(&lw, 0x00A30000u, 34);
    rsx_lw_record_rt(&lw, 0x01170000u, 36);
    rsx_lw_record_rt(&lw, 0x01EE0000u, 12);
    rsx_lw_record_zeta(&lw, 0x00DD0000u, 3);
    rsx_lw_record_zeta(&lw, 0x02660000u, 7);

    /* Evict RT slot 36 and Zeta slot 3 mid-frame */
    rsx_lw_invalidate_rt_slot(&lw, 36);
    rsx_lw_invalidate_zeta_slot(&lw, 3);

    assert(rsx_lw_find_rt(&lw, 0x01170000u, NULL) == -1);
    assert(rsx_lw_find_rt(&lw, 0x00A30000u, NULL) == 34);
    assert(rsx_lw_find_rt(&lw, 0x01EE0000u, NULL) == 12);
    assert(rsx_lw_find_zeta(&lw, 0x00DD0000u, NULL) == -1);
    assert(rsx_lw_find_zeta(&lw, 0x02660000u, NULL) == 7);

    /* Zeta 1024x720 vs stale 1280x720 depth buffer at 0x00DD0000 */
    rsx_zeta_sel zsel;
    rsx_zeta_sel_init(&zsel, 1280u, 720u);
    rsx_zeta_sel_consider(&zsel, 2, 1280u, 720u, /*used=*/0, /*gen=*/50ull);
    rsx_zeta_sel_consider(&zsel, 6, 1024u, 720u, /*used=*/1, /*gen=*/80ull);
    assert(rsx_zeta_sel_pick(&zsel) == 6);

    rsx_zeta_sel_init(&zsel, 1280u, 720u);
    rsx_zeta_sel_consider(&zsel, 2, 1280u, 720u, /*used=*/0, /*gen=*/50ull);
    rsx_zeta_sel_consider(&zsel, 6, 1024u, 720u, /*used=*/0, /*gen=*/80ull);
    assert(rsx_zeta_sel_pick(&zsel) == 6);
}

int main(void)
{
    test_issue28_32_midframe_split_no_hud_feedback();
    test_small_subrect_does_not_override_exact();
    test_lw_slot_invalidation_and_zeta_recency();
    printf("ALL RSX OFFRT MIDFRAME (#28 / #32) TESTS PASSED\n");
    return 0;
}
