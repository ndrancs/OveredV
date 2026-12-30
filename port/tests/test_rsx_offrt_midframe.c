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

/* GitHub Issue #34 (ACVD Overed Weapon Purged Left Arm & OW Activation DoF):
 *   1. CELL_GCM_LOCATION_MAIN A8R8G8B8 textures (EA 0x40400000..0x46E00000,
 *      e.g. TexCreateThread baked ow9500/ow9550 Purged Left Arm diffuse) and
 *      multi-mip textures (mips > 1) must NEVER be eligible for RSX_DEPTH_AS_COLOR
 *      aliasing against LOCAL VRAM s_zeta[] surfaces.
 *   2. Dimension-mismatched s_zeta[] surfaces (e.g. 1024x1024 decal depth at
 *      0x02750000 or 1280x1280 shadow atlas at 0x01170000) must return -1 from
 *      rsx_zeta_sel_pick for 512x256 / 1024x512 / 1280x720 textures.
 *   3. When a color OffRT (e.g. pitch-widened 512x180 or 512x288 blurred DoF
 *      color tex3 of ToneMap_ReinhardToneMapDofPS) is written AFTER s_zeta[]
 *      (320x180 @ 0x03210000 or 512x288 @ 0x03A50000) in the same frame
 *      (r_seq > z_seq) or across frames (r_gen > z_gen), rsx_d2c_should_keep_zeta
 *      must return 0 even when z_exact && !r_exact.
 *   4. HOST_BUFFER writes in rsx_lw_tracker must not collide with LOCAL VRAM
 *      offsets, and narrow OffRTs (rt_w * 2 < req_w) must not match req_w x req_h. */
static void test_issue34_acvd_d2c_and_lw_disambiguation(void)
{
    /* 1. Eligibility gates: LOCAL 1-mip 0x85/0x9E allowed; MAIN, multi-mip, cube, DXT rejected */
    assert(rsx_d2c_tex_eligible(0xC0DD0000u, 0xA5u, 1u, 0) == 1);
    assert(rsx_d2c_tex_eligible(0xC2750000u, 0xBEu, 1u, 0) == 1);
    assert(rsx_d2c_tex_eligible(0x42B50000u, 0xA5u, 1u, 0) == 0); /* MAIN RAM TexCreateThread */
    assert(rsx_d2c_tex_eligible(0xC2750000u, 0xA5u, 4u, 0) == 0); /* multi-mip painted part */
    assert(rsx_d2c_tex_eligible(0xC2750000u, 0xA5u, 1u, 1) == 0); /* cubemap */
    assert(rsx_d2c_tex_eligible(0xC2750000u, 0x86u, 1u, 0) == 0); /* DXT1 */

    /* 2. Strict Zeta dimension selection rejects 1024x1024 / 1280x1280 / 32x32 mismatches */
    rsx_zeta_sel zsel;
    rsx_zeta_sel_init(&zsel, 512u, 256u);
    rsx_zeta_sel_consider(&zsel, 1, 1024u, 1024u, /*used=*/1, /*gen=*/50ull);
    rsx_zeta_sel_consider(&zsel, 3, 1280u, 1280u, /*used=*/1, /*gen=*/60ull);
    rsx_zeta_sel_consider(&zsel, 5,   32u,   32u, /*used=*/1, /*gen=*/70ull);
    assert(rsx_zeta_sel_pick(&zsel) == -1);

    /* 3. OW DoF tex3: pitch-widened 512x180 OffRT written AFTER 320x180 ZetaRT (r_seq > z_seq)
     * must reject ZetaRT even though z_exact (320x180) && !r_exact (512x180)! */
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/1,
                                    /*req=*/320u, 180u,
                                    /*z=*/320u, 180u,
                                    /*r=*/512u, 180u,
                                    /*z_seq=*/4u, /*r_seq=*/9u,
                                    /*z_gen=*/100ull, /*r_gen=*/120ull) == 0);

    /* Cross-frame (z_seq == 0, r_seq == 0) with newer OffRT write_gen (r_gen > z_gen)
     * must also reject ZetaRT even when z_exact && !r_exact. */
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/1,
                                    /*req=*/320u, 180u,
                                    /*z=*/320u, 180u,
                                    /*r=*/512u, 180u,
                                    /*z_seq=*/0u, /*r_seq=*/0u,
                                    /*z_gen=*/100ull, /*r_gen=*/120ull) == 0);

    /* Genuine depth-as-color pass (e.g. ToneMap_ReinhardToneMapDofPS tex4 @ 0x00DD0000
     * or Flver_ACPartsDecal tex6 @ 0x02750000 where z_seq > r_seq) MUST keep ZetaRT! */
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/0,
                                    /*req=*/1280u, 720u,
                                    /*z=*/1280u, 720u,
                                    /*r=*/0u, 0u,
                                    /*z_seq=*/5u, /*r_seq=*/0u,
                                    /*z_gen=*/200ull, /*r_gen=*/0ull) == 1);
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/1,
                                    /*req=*/1024u, 1024u,
                                    /*z=*/1024u, 1024u,
                                    /*r=*/1024u, 1024u,
                                    /*z_seq=*/12u, /*r_seq=*/3u,
                                    /*z_gen=*/300ull, /*r_gen=*/150ull) == 1);

    /* 4. LOCAL vs HOST_BUFFER key separation in rsx_lw_tracker */
    rsx_lw_tracker lw;
    rsx_lw_reset_all(&lw);
    rsx_lw_record_rt(&lw, rsx_lw_rt_key(0x03A50000u, /*is_host=*/0), 11);
    rsx_lw_record_rt(&lw, rsx_lw_rt_key(0x03A50000u, /*is_host=*/1), 27);
    uint32_t local_seq = 0, host_seq = 0;
    assert(rsx_lw_find_rt(&lw, rsx_lw_rt_key(0x03A50000u, 0), &local_seq) == 11);
    assert(rsx_lw_find_rt(&lw, rsx_lw_rt_key(0x03A50000u, 1), &host_seq)  == 27);
    assert(host_seq > local_seq && local_seq > 0u);

    /* 5. Narrow same-height OffRT (64x288, rt_w * 2 < 512) must NOT match 512x288 */
    assert(rsx_offrt_dim_compat(64u, 288u, 512u, 288u) == 0);
    assert(rsx_offrt_dim_compat(256u, 288u, 512u, 288u) == 1);
    rsx_offrt_sel osel;
    rsx_offrt_sel_init(&osel, 512u, 288u);
    rsx_offrt_sel_consider(&osel, 4, 64u, 288u, /*fmt_ok=*/1, /*used=*/1, /*gen=*/999ull);
    assert(rsx_offrt_sel_pick(&osel) == -1);

    /* 6. High OffRT slot indices (slots 64..255, matching MAX_OFF_RTS == 256):
     *    - Workshop TexCreateThread Left Arm decal bake: Zeta slot 1 @ 0x02750000
     *      (1024x1024), followed in the same batch by color OffRT slot 70 @ 0x02750000
     *      (1024x1024) before fp=0x325E501 samples 0x02750000 into 0x0C62FC00.
     *    - Mining Facility Sortie sky/mountain blur: Zeta slot 6 @ 0x03210000
     *      (320x180), followed by color OffRT slot 132 @ 0x03210000 (320x180)
     *      before fp=0x325F101 samples 0x03210000 into 0x03350000.
     *    - Upper bound slot 255 must also record and resolve cleanly. */
    assert(RSX_LW_MAX_OFF_RTS >= 256);
    rsx_lw_reset_all(&lw);
    rsx_lw_record_zeta(&lw, 0x02750000u, 1);
    rsx_lw_record_rt(&lw, rsx_lw_rt_key(0x02750000u, 0), 70);
    uint32_t z_seq_275 = 0, r_seq_275 = 0;
    assert(rsx_lw_find_zeta(&lw, 0x02750000u, &z_seq_275) == 1);
    assert(rsx_lw_find_rt(&lw, rsx_lw_rt_key(0x02750000u, 0), &r_seq_275) == 70);
    assert(r_seq_275 > z_seq_275 && z_seq_275 > 0u);
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/1, 1024u, 1024u, 1024u, 1024u, 1024u, 1024u,
                                    z_seq_275, r_seq_275, 500ull, 400ull) == 0);

    rsx_lw_record_zeta(&lw, 0x03210000u, 6);
    rsx_lw_record_rt(&lw, rsx_lw_rt_key(0x03210000u, 0), 132);
    uint32_t z_seq_321 = 0, r_seq_321 = 0;
    assert(rsx_lw_find_zeta(&lw, 0x03210000u, &z_seq_321) == 6);
    assert(rsx_lw_find_rt(&lw, rsx_lw_rt_key(0x03210000u, 0), &r_seq_321) == 132);
    assert(r_seq_321 > z_seq_321 && z_seq_321 > 0u);
    assert(rsx_d2c_should_keep_zeta(/*has_ort=*/1, 320u, 180u, 320u, 180u, 320u, 180u,
                                    z_seq_321, r_seq_321, 900ull, 800ull) == 0);

    rsx_lw_record_rt(&lw, rsx_lw_rt_key(0x03350000u, 0), 255);
    uint32_t r_seq_255 = 0;
    assert(rsx_lw_find_rt(&lw, rsx_lw_rt_key(0x03350000u, 0), &r_seq_255) == 255);
    assert(r_seq_255 > r_seq_321);
}

/* GitHub Issue #75 (Workshop AC mipmap decal corruption on zoom):
 *   1. Cross-label tail deferral: when TexCreateThread dispatches an async
 *      `wb_sync` mip bake on sem=0xFF0 (resetting `n_draws = 0`) and immediately
 *      emits its own task completion semaphore (`masked_off != 0xFF0`, e.g.
 *      `0x440`), `rsx_wb_should_cross_label_defer` MUST return 1 so SPURS
 *      `compress_dxt` never runs before `rt_writeback_store()` finishes.
 *      Meanwhile mid-scene EdgeGeom ring fences (`masked_off == 0x810` with
 *      `n_draws > 0`) and ZPASS occlusion labels (`is_zq_lbl == 1`) return 0 (#71).
 *   2. Overlapping top-down scratch VRAM stack (`0xC200700` top: Mip 0 1024x1024
 *      @ [0xCBE00700, +0x400000), Mip 1 512x512 @ [0xCC100700, +0x100000),
 *      Mip 2 256x256 @ [0xCC1C0700, +0x40000), Mip 3 128x128 @ [0xCC1F0700, +0x10000)):
 *      clean in-flight `s_fifo_rt_snap` entries overlapping our own Mip 0 writeback
 *      refresh (`rsx_wb_snap_should_refresh == 1`), whereas snapshots already dirtied
 *      by a genuine foreign CPU asset stream (`snap_was_clean == 0`, #18) or disjoint
 *      ranges (`0xCB9FD080` 512x512) do NOT refresh.
 *   3. Chronological writeback store ordering (`rsx_wb_sort_slots_by_gen`) sorts
 *      same-batch OffRT slots by ascending `color_write_gen`. */
static void test_issue75_workshop_mip_bake_sync_and_overlap(void)
{
    /* 1. Cross-label wb_sync deferral matrix (#75 vs #71) */
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/0u,  /*sem=*/0x440u) == 1);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/0u,  /*sem=*/0xFF0u) == 1);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/0u,  /*sem=*/0x810u) == 1);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/12u, /*sem=*/0x440u) == 1);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/12u, /*sem=*/0xFF0u) == 1);
    /* Issue #71: EdgeGeom sem=0x810 mid-scene (draws > 0) and ZPASS labels stay un-deferred */
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/0, /*draws=*/12u, /*sem=*/0x810u) == 0);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/1, /*is_zq=*/0, /*draws=*/200u,/*sem=*/0x440u) == 0);
    assert(rsx_wb_should_cross_label_defer(/*skip_local=*/0, /*is_zq=*/1, /*draws=*/0u,  /*sem=*/0x520u) == 0);

    /* 2. Top-down 0xCC200700 TexCreateThread mip scratch overlap refresh */
    const uint32_t kMip0Addr = 0xCBE00700u, kMip0Len = 0x00400000u; /* 1024x1024 */
    const uint32_t kMip1Addr = 0xCC100700u, kMip1Len = 0x00100000u; /*  512x512  */
    const uint32_t kMip2Addr = 0xCC1C0700u, kMip2Len = 0x00040000u; /*  256x256  */
    const uint32_t kMip3Addr = 0xCC1F0700u, kMip3Len = 0x00010000u; /*  128x128  */
    const uint32_t kOther512 = 0xCB9FD080u, kOtherLen = 0x00100000u; /* disjoint  */

    assert(rsx_wb_snap_should_refresh(1, kMip1Addr, kMip1Len, kMip0Addr, kMip0Len) == 1);
    assert(rsx_wb_snap_should_refresh(1, kMip2Addr, kMip2Len, kMip0Addr, kMip0Len) == 1);
    assert(rsx_wb_snap_should_refresh(1, kMip3Addr, kMip3Len, kMip0Addr, kMip0Len) == 1);
    assert(rsx_wb_snap_should_refresh(1, kOther512, kOtherLen, kMip0Addr, kMip0Len) == 0);
    /* Foreign CPU asset stream (#18: snap_was_clean == 0) must NOT refresh */
    assert(rsx_wb_snap_should_refresh(0, kMip1Addr, kMip1Len, kMip0Addr, kMip0Len) == 0);

    /* 3. Chronological slot sorting by ascending color_write_gen */
    uint64_t gens[16] = {0};
    gens[2]  = 510ull; /* Mip 1 drawn second, but occupies lower OffRT slot 2 */
    gens[9]  = 500ull; /* Mip 0 drawn first, occupies higher OffRT slot 9 */
    gens[12] = 510ull; /* tie-break by slot index: 2 before 12 */
    gens[5]  = 480ull; /* earliest draw */
    int order[4] = { 2, 12, 9, 5 };
    rsx_wb_sort_slots_by_gen(order, gens, 4);
    assert(order[0] == 5 && order[1] == 9 && order[2] == 2 && order[3] == 12);

    /* 4. KT-3N4 (lg0410.flv missing lg0610_s) SET_TEXTURE_CONTROL0 bit-31 disable gate:
     *    - Minimal synthetic RSX harnesses omit SET_TEXTURE_CONTROL0 (ctrl0_set == 0)
     *      and must remain enabled.
     *    - Once SET_TEXTURE_CONTROL0 is written (ctrl0_set == 1), bit 31 == 1 binds
     *      and bit 31 == 0 unbinds even when stale 512x512 dims/format remain in state. */
    assert(rsx_tex_unit_should_bind(/*ctrl0_set=*/0, /*ctrl0=*/0x00000000u, 2u, 2u, 1) == 1);
    assert(rsx_tex_unit_should_bind(/*ctrl0_set=*/1, /*ctrl0=*/0x8003FFC0u, 512u, 512u, 1) == 1);
    assert(rsx_tex_unit_should_bind(/*ctrl0_set=*/1, /*ctrl0=*/0x0003FFC0u, 512u, 512u, 1) == 0);
    assert(rsx_tex_unit_should_bind(/*ctrl0_set=*/1, /*ctrl0=*/0x8003FFC0u, 0u, 512u, 1) == 0);
    assert(rsx_tex_unit_should_bind(/*ctrl0_set=*/1, /*ctrl0=*/0x8003FFC0u, 512u, 512u, 0) == 0);
}

int main(void)
{
    test_issue28_32_midframe_split_no_hud_feedback();
    test_small_subrect_does_not_override_exact();
    test_lw_slot_invalidation_and_zeta_recency();
    test_issue34_acvd_d2c_and_lw_disambiguation();
    test_issue75_workshop_mip_bake_sync_and_overlap();
    printf("ALL RSX OFFRT MIDFRAME, D2C & MIP-BAKE (#28 / #32 / #34 / #75) TESTS PASSED\n");
    return 0;
}
