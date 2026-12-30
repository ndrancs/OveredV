/*
 * Unit tests for ps3recomp adaptive VRAM / Steam Deck UMA upload-ring and
 * OffRT budgeting (`ps3emu/rsx_vram_budget.h`, Task #54).
 */
#include "ps3emu/rsx_vram_budget.h"

#include <assert.h>
#include <stdio.h>

static void test_tier_classification_and_upload_reduction(void)
{
    const uint64_t gib = 1024ull * 1024ull * 1024ull;
    const uint64_t mib = 1024ull * 1024ull;

    /* Old static worst-case x3 parity upload reservation (~1,084.5 MiB without tex_stage). */
    const uint64_t static_worst_x3 =
        (393216ull * 36ull + 393216ull * 256ull + 16384ull * 8448ull +
         16384ull * 2560ull + (64ull << 20)) * 3ull + (1048576ull * 4ull * 3ull);
    assert(static_worst_x3 > 1000ull * mib);

    /* 1. Steam Deck 16 GB shared-RAM UMA (reports integrated GPU / 4 GiB aperture). */
    rsx_vram_budget deck;
    rsx_vram_compute_budget(4ull * gib, 1 /* is_uma */, 100, &deck);
    assert(deck.tier == RSX_VRAM_TIER_UMA_LOW);
    assert(deck.is_uma == 1);
    assert(deck.vp_vb_init_verts == 65536u);
    assert(deck.vp_cb_init_draws == 2048u);
    assert(deck.vp_fpcb_init_draws == 2048u);
    assert(deck.vf_init_mb == 16u);
    assert(deck.tex_stage_init_mb == 8u);
    assert(deck.tex_stage_steady_mb == 16u);
    assert(deck.tex_stage_max_mb == 128u);
    assert(deck.offrt_pool_max_bytes == 96ull * mib);

    const uint64_t deck_init_x3 = rsx_vram_initial_upload_bytes(&deck, 3u, 36u, 256u, 8448u, 2560u);
    /* Must cut initial upload reservation by >80% vs static worst-case (~166 MB vs >1,048 MB). */
    assert(deck_init_x3 < 180ull * mib);
    assert(deck_init_x3 * 5ull < static_worst_x3);

    /* Even if an integrated UMA device reports 8 GiB aperture, is_uma keeps it in UMA_LOW. */
    rsx_vram_budget uma8;
    rsx_vram_compute_budget(8ull * gib, 1, 200, &uma8);
    assert(uma8.tier == RSX_VRAM_TIER_UMA_LOW);
    assert(uma8.offrt_pool_max_bytes == 128ull * mib);

    /* 2. 8 GB discrete GPU (e.g. 8188 MiB RTX 4070 Laptop / RTX 3070 / RX 6600) across 720p/1440p/4K. */
    rsx_vram_budget d8_720, d8_1440, d8_4k;
    rsx_vram_compute_budget(8188ull * mib, 0, 100, &d8_720);
    rsx_vram_compute_budget(8188ull * mib, 0, 200, &d8_1440);
    rsx_vram_compute_budget(8188ull * mib, 0, 300, &d8_4k);
    assert(d8_720.tier == RSX_VRAM_TIER_8GB);
    assert(d8_1440.tier == RSX_VRAM_TIER_8GB);
    assert(d8_4k.tier == RSX_VRAM_TIER_8GB);
    assert(d8_720.offrt_pool_max_bytes == 128ull * mib);
    assert(d8_1440.offrt_pool_max_bytes == 256ull * mib);
    assert(d8_4k.offrt_pool_max_bytes == 256ull * mib);
    assert(d8_4k.offrt_live_soft_budget_bytes == 1536ull * mib);
    const uint64_t d8_init_x3 = rsx_vram_initial_upload_bytes(&d8_4k, 3u, 36u, 256u, 8448u, 2560u);
    assert(d8_init_x3 < 180ull * mib);

    /* 3. 16 GB discrete GPU. */
    rsx_vram_budget d16_4k;
    rsx_vram_compute_budget(16ull * gib, 0, 300, &d16_4k);
    assert(d16_4k.tier == RSX_VRAM_TIER_HIGH);
    assert(d16_4k.vp_vb_init_verts == 131072u);
    assert(d16_4k.vp_cb_init_draws == 4096u);
    assert(d16_4k.vf_init_mb == 32u);
    assert(d16_4k.offrt_pool_max_bytes == 768ull * mib);
}

static void test_tex2d_byte_estimation_and_pow2_guard(void)
{
    /* 300%-scale 4K (3840x2160) RGBA8 (DXGI 28) = 33,177,600 bytes (64 KiB aligned). */
    const uint64_t rt_4k_rgba8 = rsx_vram_est_tex2d_bytes(3840u, 2160u, 28u);
    assert(rt_4k_rgba8 == 33226752ull);

    /* 300%-scale 4K (3840x2160) FP16 (DXGI 10) = 66,355,200 bytes (~63.3 MiB). */
    const uint64_t rt_4k_fp16 = rsx_vram_est_tex2d_bytes(3840u, 2160u, 10u);
    assert(rt_4k_fp16 == 66387968ull);

    /* Small surface rounds up to 64 KiB D3D12 resource alignment. */
    assert(rsx_vram_est_tex2d_bytes(32u, 32u, 28u) == 65536ull);
    assert(rsx_vram_est_tex2d_bytes(0u, 720u, 28u) == 0ull);

    /* Pow2 bake vs transient camera/post-process surface classification. */
    assert(rsx_vram_is_pow2_bake_dim(512u, 512u) == 1);
    assert(rsx_vram_is_pow2_bake_dim(1024u, 512u) == 1);
    assert(rsx_vram_is_pow2_bake_dim(1280u, 720u) == 0);
    assert(rsx_vram_is_pow2_bake_dim(640u, 360u) == 0);
    assert(rsx_vram_is_pow2_bake_dim(320u, 180u) == 0);
}

static void test_tex_stage_burst_and_post_load_decay(void)
{
    const uint64_t mib = 1024ull * 1024ull;
    const uint64_t init_b   = 8ull * mib;
    const uint64_t steady_b = 24ull * mib;
    const uint64_t max_b    = 256ull * mib;
    uint32_t quiet = 0;

    /* Initial frame with 2 MiB staged allocates 8 MiB. */
    uint64_t cap = rsx_vram_tex_stage_next_cap(0, 2ull * mib, init_b, steady_b, max_b, 4u, &quiet);
    assert(cap == 8ull * mib);
    assert(quiet == 0u);

    /* Heavy 4K Sortie load burst staging 170 MiB grows immediately to 256 MiB. */
    cap = rsx_vram_tex_stage_next_cap(cap, 170ull * mib, init_b, steady_b, max_b, 4u, &quiet);
    assert(cap == 256ull * mib);
    assert(quiet == 0u);

    /* Steady gameplay frames staging <= 12 MiB accumulate quiet counter and then decay to 24 MiB. */
    for (int f = 0; f < 3; f++) {
        cap = rsx_vram_tex_stage_next_cap(cap, 4ull * mib, init_b, steady_b, max_b, 4u, &quiet);
        assert(cap == 256ull * mib);
    }
    assert(quiet == 3u);
    cap = rsx_vram_tex_stage_next_cap(cap, 4ull * mib, init_b, steady_b, max_b, 4u, &quiet);
    assert(cap == 24ull * mib);
    assert(quiet == 0u);
}

int main(void)
{
    test_tier_classification_and_upload_reduction();
    test_tex2d_byte_estimation_and_pow2_guard();
    test_tex_stage_burst_and_post_load_decay();
    printf("[test_rsx_vram_budget] ALL PASSED\n");
    return 0;
}
