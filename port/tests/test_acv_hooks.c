/*
 * Standalone unit tests for port/acv_edge_hooks.c and port/acv_spu_hooks.c.
 * Compiled directly with -Wall -Wextra -Werror -O2 -msse4.1 against minimal
 * host stubs for vm_base and MFC channels.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_coherency.h"

/* Runtime globals referenced by acv_spu_hooks.c and acv_edge_hooks.c */
static uint8_t s_fake_vm[1024 * 1024];
uint8_t* vm_base = s_fake_vm;
int g_spu_ch_diag = 0;
unsigned g_spu_ch_diag_gen = 1;
volatile int g_spu_goto_slow = 0;
volatile int g_yz_lockstep_on = 0;
void* volatile g_pm_flow_ctx = NULL;

/* Stub lifted symbols (never called in mode=1 fast path) */
void jq_edgegeom_a_spu_func_00008760(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_00034EE0(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_a_spu_func_0000C1E0(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_00038960(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_a_spu_func_0000FC60(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_0003C3E0(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_a_spu_func_0000C5C0(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_00038D40(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_a_spu_func_0000E5F0(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_0003AD70(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_a_spu_func_0000D808(spu_context* ctx) { (void)ctx; }
void jq_edgegeom_b_spu_func_00039F88(spu_context* ctx) { (void)ctx; }
uint32_t spu_interp_run_until(spu_context* ctx, uint32_t start_lsa, uint32_t stop_lsa)
{ (void)ctx; (void)start_lsa; (void)stop_lsa; return 0u; }
void spu_0001_at_01A20380_spu_func_00005420(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00006178(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00006680(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00006E58(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00007638(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00007928(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00008128(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00008DA8(spu_context* ctx) { (void)ctx; }
void spu_0001_at_01A20380_spu_func_00009D50(spu_context* ctx) { (void)ctx; }

SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*) = NULL;
void spu_call_invoke(spu_context* ctx, void (*fn)(spu_context*), uint32_t return_pc) { (void)return_pc; fn(ctx); }
void spu_drain_call(spu_context* ctx, uint32_t return_pc) { (void)ctx; (void)return_pc; }
void spu_depth_sample(spu_context* ctx) { (void)ctx; }

/* Minimal MFC / coherency stubs */
static int s_coh_reserved = 1;
static unsigned s_mfc_get_count = 0;
static unsigned s_mfc_put_count = 0;

int spu_coh_is_reserved(uint32_t ea) { (void)ea; return s_coh_reserved; }
/* acv_jq_native.c is host code; off here (ACV_JQ_NATIVE unset), so these are never reached. */
int acv_jqn_submit(const uint8_t* desc, uint32_t size) { (void)desc; (void)size; return 0; }
int acv_jqn_outstanding(void) { return 0; }
int acv_jqn_alloc_gate(void* ctx) { (void)ctx; return 0; }
void acv_jqn_alloc_done(void* ctx) { (void)ctx; }
int acv_jqn_wait_space(unsigned usec) { (void)usec; return 0; }
int acv_jqn_wait_drained(unsigned usec) { (void)usec; return 0; }
static int s_rsx_parked = 0;
int acv_jqn_rsx_parked(void* ctx) { (void)ctx; return s_rsx_parked; }
static unsigned s_ext_push_calls = 0;
static int      s_ext_push_last_idle = -1;
static unsigned s_ext_job_end_calls = 0;
static uint32_t s_ext_job_end_last_hole = 0u;
void acv_jqn_ext_push(const uint8_t* desc, uint32_t size, int port_idle)
{
    (void)desc;
    (void)size;
    s_ext_push_calls++;
    s_ext_push_last_idle = port_idle;
}
void acv_jqn_ext_job_end(void* ctx, uint32_t hole_ea)
{
    (void)ctx;
    s_ext_job_end_calls++;
    s_ext_job_end_last_hole = hole_ea;
}
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
void spu_coh_notify_write_except(uint32_t ea, const void* self) { (void)ea; (void)self; }

void spu_wrch_xfer_wait(spu_context* ctx, uint32_t cmd, uint32_t mode)
{
    (void)mode;
    if (cmd == 64u || cmd == 65u) { /* GET / GETB */
        memcpy(ctx->ls + (ctx->mfc_lsa & SPU_LS_MASK), vm_base + ctx->mfc_eal, ctx->mfc_size);
        s_mfc_get_count++;
    } else if (cmd == 32u || cmd == 33u || cmd == 34u) { /* PUT / PUTB / PUTF */
        memcpy(vm_base + ctx->mfc_eal, ctx->ls + (ctx->mfc_lsa & SPU_LS_MASK), ctx->mfc_size);
        s_mfc_put_count++;
    }
    ctx->mfc_tag_status = ctx->mfc_tag_mask;
}

void spu_wrch_word(spu_context* ctx, uint32_t channel, uint32_t value)
{
    if (channel == MFC_Cmd) {
        spu_wrch_xfer_wait(ctx, value, 1u);
    } else if (channel == MFC_WrTagUpdate) {
        ctx->mfc_tag_status = ctx->mfc_tag_mask;
    }
}

static unsigned s_rdch_calls = 0;
u128 spu_rdch(spu_context* ctx, uint32_t channel)
{
    (void)ctx;
    s_rdch_calls++;
    return spu_make_preferred_u32(channel == SPU_RdDec ? 0x12345678u : 0u);
}

int spu_llar_noop_commit(spu_context* ctx, uint32_t lsa, uint32_t ea)
{
    memcpy(ctx->ls + (lsa & SPU_LS_MASK), vm_base + ea, 128u);
    return 1;
}

/* Hook entry points */
extern int acv_hook_edge_norm_a(spu_context* ctx);
extern int acv_hook_edge_xform_a(spu_context* ctx);
extern int acv_hook_edge_skin_a(spu_context* ctx);
extern int acv_hook_edge_cull_a(spu_context* ctx);
extern int acv_hook_edge_decomp_v_a(spu_context* ctx);
extern int acv_hook_edge_offset_idx_a(spu_context* ctx);
extern int acv_hook_edge_job_end_a(spu_context* ctx);
extern int acv_hook_get_wait(spu_context* ctx);
extern int acv_hook_jq_trysync(spu_context* ctx);
extern int acv_hook_jq_push(spu_context* ctx);
extern int acv_hook_ring_post(spu_context* ctx);
extern int acv_hook_fmod_throttle(spu_context* ctx);
extern int acv_hook_fmod_mix8(spu_context* ctx);
extern int acv_hook_ring_fetch(spu_context* ctx);
extern int acv_hook_spu1_flush_rs0(spu_context* ctx);
extern int acv_hook_spu1_flush_rs(spu_context* ctx);
extern int acv_hook_spu1_flush_fp(spu_context* ctx);
extern int acv_hook_spu1_flush_rs3(spu_context* ctx);
extern int acv_hook_spu1_flush_rs2(spu_context* ctx);
extern int acv_hook_spu1_flush_tex(spu_context* ctx);
extern int acv_hook_spu1_flush_vp_rt(spu_context* ctx);

static void put_be16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put_bef32(uint8_t* p, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    put_be32(p, u);
}

static uint32_t get_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static float get_bef32(const uint8_t* p)
{
    uint32_t u = get_be32(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static spu_context* make_ctx(void)
{
    spu_context* ctx = (spu_context*)calloc(1, sizeof(spu_context));
    assert(ctx != NULL);
    ctx->ls = ctx->ls_store;
    return ctx;
}

static void test_edge_norm(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t tbl = 0x10000u;

    /* 5 real vertices + 3 tail padding entries (with overflow/Inf/NaN garbage) */
    const float vals[8][4] = {
        {  3.0f,  4.0f,  0.0f,  2.5f },   /* len 5 -> (0.6, 0.8, 0, 2.5) */
        {  0.0f,  0.0f,  0.0f, -1.25f },  /* zero vector -> (0,0,0,-1.25) */
        { -0.0f,  0.0f,  0.0f, -0.0f },   /* negative zero -> flushed to +0.0 */
        {  1.0f, -2.0f,  2.0f,  0.75f },  /* len 3 -> (1/3, -2/3, 2/3, 0.75) */
        {  0.0f,  0.0f, -7.0f,  9.0f },   /* len 7 -> (0, 0, -1, 9.0) */
        {  1.2e19f, 0.0f, 0.0f, 1.0f },   /* d2 = 1.44e38 < FLT_MAX: inv*inv would underflow FTZ -> must be (1,0,0,1) */
        {  INFINITY, -INFINITY, NAN, 0.0f }, /* padding Inf/NaN -> must NOT write NaN */
        {  1e-30f, 1e-30f, 0.0f, 4.0f },  /* padding underflow -> (0,0,0,4.0) */
    };
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 4; c++)
            put_bef32(ctx->ls + tbl + (uint32_t)(i * 16 + c * 4), vals[i][c]);

    ctx->gpr[3] = spu_make_preferred_u32(tbl);
    ctx->gpr[4] = spu_make_preferred_u32(6u);
    assert(acv_hook_edge_norm_a(ctx) == 1);

    /* Elem 0: (0.6, 0.8, 0.0, 2.5) */
    assert(fabsf(get_bef32(ctx->ls + tbl + 0)  - 0.6f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 4)  - 0.8f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 8)  - 0.0f) < 1e-5f);
    assert(get_bef32(ctx->ls + tbl + 12) == 2.5f);

    /* Elem 1: zero xyz, preserved w */
    assert(get_be32(ctx->ls + tbl + 16) == 0u);
    assert(get_be32(ctx->ls + tbl + 20) == 0u);
    assert(get_be32(ctx->ls + tbl + 24) == 0u);
    assert(get_bef32(ctx->ls + tbl + 28) == -1.25f);

    /* Elem 2: -0.0 flushed to +0.0 */
    for (int c = 0; c < 4; c++)
        assert(get_be32(ctx->ls + tbl + 32 + (uint32_t)(c * 4)) == 0u);

    /* Elem 3: (1/3, -2/3, 2/3, 0.75) */
    assert(fabsf(get_bef32(ctx->ls + tbl + 48) - (1.0f / 3.0f)) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 52) - (-2.0f / 3.0f)) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 56) - (2.0f / 3.0f)) < 1e-5f);
    assert(get_bef32(ctx->ls + tbl + 60) == 0.75f);

    /* Elem 4: (0, 0, -1, 9.0) */
    assert(fabsf(get_bef32(ctx->ls + tbl + 72) - (-1.0f)) < 1e-5f);
    assert(get_bef32(ctx->ls + tbl + 76) == 9.0f);

    /* Elem 5: large finite (1.2e19, 0, 0, 1) -> (1, 0, 0, 1) without 1.5x FTZ underflow! */
    assert(fabsf(get_bef32(ctx->ls + tbl + 80) - 1.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 84) - 0.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + tbl + 88) - 0.0f) < 1e-4f);
    assert(get_bef32(ctx->ls + tbl + 92) == 1.0f);

    /* Padding elems 6..7: zero NaNs in xyz! */
    for (int i = 6; i < 8; i++) {
        for (int c = 0; c < 3; c++) {
            float v = get_bef32(ctx->ls + tbl + (uint32_t)(i * 16 + c * 4));
            assert(!isnan(v) && !isinf(v));
        }
    }

#if defined(__SSE__) || defined(__x86_64__) || defined(_M_X64)
    /* Explicitly enable hardware DAZ|FTZ (0x8040, matching runtime SPU MXCSR) and verify
     * both d2=1.44e38 (where inv*inv underflows FTZ if misgrouped) and SPU extended-range
     * d2=4.0e38 > FLT_MAX normalize cleanly to unit length. */
    {
        const unsigned saved_mxcsr = _mm_getcsr();
        _mm_setcsr(saved_mxcsr | 0x8040u);
        const float ftz_vals[8][4] = {
            { 1.2e19f, 0.0f, 0.0f, 1.0f },  /* d2 = 1.44e38 < FLT_MAX */
            { 2.0e19f, 0.0f, 0.0f, 2.0f },  /* d2 = 4.00e38 > FLT_MAX (SPU extended) */
            { 0.0f, -1.2e19f, 0.0f, 3.0f },
            { 0.0f, 0.0f, 2.0e19f, 4.0f },
            { 3.0f, 4.0f, 0.0f, 5.0f },
            { 0.0f, 0.0f, 0.0f, 6.0f },
            { 0.0f, 0.0f, 0.0f, 7.0f },
            { 0.0f, 0.0f, 0.0f, 8.0f },
        };
        for (int i = 0; i < 8; i++)
            for (int c = 0; c < 4; c++)
                put_bef32(ctx->ls + tbl + (uint32_t)(i * 16 + c * 4), ftz_vals[i][c]);
        ctx->gpr[3] = spu_make_preferred_u32(tbl);
        ctx->gpr[4] = spu_make_preferred_u32(5u);
        assert(acv_hook_edge_norm_a(ctx) == 1);
        _mm_setcsr(saved_mxcsr);

        assert(fabsf(get_bef32(ctx->ls + tbl + 0)  -  1.0f) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + tbl + 16) -  1.0f) < 2e-3f);
        assert(fabsf(get_bef32(ctx->ls + tbl + 36) - -1.0f) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + tbl + 56) -  1.0f) < 2e-3f);
        assert(fabsf(get_bef32(ctx->ls + tbl + 64) -  0.6f) < 1e-4f);
    }
#endif

    /* Alignment / bounds guards return 0 */
    ctx->gpr[3] = spu_make_preferred_u32(tbl + 4u); /* unaligned */
    ctx->gpr[4] = spu_make_preferred_u32(4u);
    assert(acv_hook_edge_norm_a(ctx) == 0);

    ctx->gpr[3] = spu_make_preferred_u32(tbl);
    ctx->gpr[4] = spu_make_preferred_u32(0u); /* count 0 */
    assert(acv_hook_edge_norm_a(ctx) == 0);

    free(ctx);
    printf("  [PASS] test_edge_norm\n");
}

static void setup_edge_xform_ctx(spu_context* ctx, uint32_t eg, uint32_t in_ls, uint32_t out_ls,
                                 uint16_t num_verts, float dNear, float dFar)
{
    memset(ctx->ls + eg, 0, 0x140u);
    ctx->ls[eg + 0x00u] = 2u; /* out_idx = 2 */
    put_be16(ctx->ls + eg + 0x08u, num_verts);
    put_be32(ctx->ls + eg + 0x10u + 2u * 4u, out_ls);
    put_be32(ctx->ls + eg + 0x5Cu, in_ls);

    /* LocalToWorld = Identity 3x4 */
    put_bef32(ctx->ls + eg + 0xA0u, 1.0f);
    put_bef32(ctx->ls + eg + 0xB4u, 1.0f);
    put_bef32(ctx->ls + eg + 0xC8u, 1.0f);

    /* Scissor: [0..1280) x [0..720), depth [dNear..dFar] */
    put_be16(ctx->ls + eg + 0xD0u, 0u);
    put_be16(ctx->ls + eg + 0xD2u, 0u);
    put_be16(ctx->ls + eg + 0xD4u, 1280u);
    put_be16(ctx->ls + eg + 0xD6u, 720u);
    put_bef32(ctx->ls + eg + 0xD8u, dNear);
    put_bef32(ctx->ls + eg + 0xDCu, dFar);

    /* VP = Identity 4x4 (so cx=vx, cy=vy, cz=vz, cw=1 unless customized) */
    put_bef32(ctx->ls + eg + 0xE0u, 1.0f);
    put_bef32(ctx->ls + eg + 0xF4u, 1.0f);
    put_bef32(ctx->ls + eg + 0x108u, 1.0f);
    put_bef32(ctx->ls + eg + 0x11Cu, 1.0f);

    /* Scale {640, -360, 0.5}, Offset {640, 360, 0.5} */
    put_bef32(ctx->ls + eg + 0x120u, 640.0f);
    put_bef32(ctx->ls + eg + 0x124u, -360.0f);
    put_bef32(ctx->ls + eg + 0x128u, 0.5f);
    put_bef32(ctx->ls + eg + 0x130u, 640.0f);
    put_bef32(ctx->ls + eg + 0x134u, 360.0f);
    put_bef32(ctx->ls + eg + 0x138u, 0.5f);
}

static void test_edge_xform(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x08000u, in_ls = 0x10000u, out_ls = 0x12000u;

    /* Test all 7 clip bits + reversed Z (dNear=1.0, dFar=0.0) */
    setup_edge_xform_ctx(ctx, eg, in_ls, out_ls, 8u, 1.0f, 0.0f);
    const float verts[8][4] = {
        {  0.0f,  0.0f,  0.0f, 1.0f }, /* center: (640,360), sz=0.5, cw=1 -> 0x02 */
        {  2.0f,  0.0f,  0.0f, 1.0f }, /* sx=1920 > 1280 -> 0x80 | 0x02 = 0x82 */
        { -2.0f,  0.0f,  0.0f, 1.0f }, /* sx=-640 < 0    -> 0x40 | 0x02 = 0x42 */
        {  0.0f, -2.0f,  0.0f, 1.0f }, /* sy=1080 > 720  -> 0x20 | 0x02 = 0x22 */
        {  0.0f,  2.0f,  0.0f, 1.0f }, /* sy=-360 < 0    -> 0x10 | 0x02 = 0x12 */
        {  0.0f,  0.0f,  2.0f, 1.0f }, /* sz=1.5 > 1.0   -> 0x08 | 0x02 = 0x0A */
        {  0.0f,  0.0f, -2.0f, 1.0f }, /* sz=-0.5 < 0.0  -> 0x04 | 0x02 = 0x06 */
        {  0.5f, -0.5f,  0.5f, 1.0f }, /* inside -> (960, 540), 0x02 */
    };
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 4; c++)
            put_bef32(ctx->ls + in_ls + (uint32_t)(i * 16 + c * 4), verts[i][c]);

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    assert(acv_hook_edge_xform_a(ctx) == 1);

    const uint32_t exp_fl[8] = { 0x02u, 0x82u, 0x42u, 0x22u, 0x12u, 0x0Au, 0x06u, 0x02u };
    for (int i = 0; i < 8; i++) {
        const uint8_t* p = ctx->ls + out_ls + (uint32_t)(i * 16);
        assert(get_be32(p + 8) == exp_fl[i]);
        assert(get_be32(p + 12) == 0u);
    }
    assert(fabsf(get_bef32(ctx->ls + out_ls + 0) - 640.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + out_ls + 4) - 360.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + out_ls + 7 * 16 + 0) - 960.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + out_ls + 7 * 16 + 4) - 540.0f) < 1e-4f);

    /* Negative W (cw = -2.0): Edge divides by |cw|=2.0 and clears bit 1 (0x02) */
    put_bef32(ctx->ls + eg + 0x11Cu, -2.0f);
    assert(acv_hook_edge_xform_a(ctx) == 1);
    assert((get_be32(ctx->ls + out_ls + 8) & 0x02u) == 0u);
    /* v1: cx=2.0 / |-2.0| = +1.0 -> sx = 1280.0 (not > 1280 -> bit 0x80 clear!) */
    assert(fabsf(get_bef32(ctx->ls + out_ls + 16 + 0) - 1280.0f) < 1e-4f);
    assert(get_be32(ctx->ls + out_ls + 16 + 8) == 0x00u);

    /* Near-zero W fallback -> returns 0 when in_ls != out_ls */
    put_bef32(ctx->ls + eg + 0x11Cu, 0.0f);
    assert(acv_hook_edge_xform_a(ctx) == 0);

    /* Partial overlap rejection */
    setup_edge_xform_ctx(ctx, eg, in_ls, in_ls + 16u, 8u, 0.0f, 1.0f);
    assert(acv_hook_edge_xform_a(ctx) == 0);

    /* Exact in-place (out_ls == in_ls) accepted for normal W, but falls back cleanly
     * without modifying any vertex when any vertex has near-zero |W| < 1e-20 (P2 #1). */
    setup_edge_xform_ctx(ctx, eg, in_ls, in_ls, 4u, 0.0f, 1.0f);
    put_bef32(ctx->ls + eg + 0x11Cu, 1e-21f); /* cw = 1e-21 < 1e-20 */
    uint8_t saved_in[64];
    memcpy(saved_in, ctx->ls + in_ls, sizeof(saved_in));
    assert(acv_hook_edge_xform_a(ctx) == 0);
    assert(memcmp(saved_in, ctx->ls + in_ls, sizeof(saved_in)) == 0);

    put_bef32(ctx->ls + eg + 0x11Cu, 1.0f);
    assert(acv_hook_edge_xform_a(ctx) == 1);
    assert(fabsf(get_bef32(ctx->ls + in_ls + 0) - 640.0f) < 1e-4f);

    free(ctx);
    printf("  [PASS] test_edge_xform\n");
}

static void put_mat3x4_rm(uint8_t* dst, const float m[3][4])
{
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            put_bef32(dst + (uint32_t)(r * 16 + c * 4), m[r][c]);
}

static void put_mat4x4_cm(uint8_t* dst, const float m[3][4])
{
    for (int c = 0; c < 4; c++) {
        put_bef32(dst + (uint32_t)(c * 16 + 0), m[0][c]);
        put_bef32(dst + (uint32_t)(c * 16 + 4), m[1][c]);
        put_bef32(dst + (uint32_t)(c * 16 + 8), m[2][c]);
        put_bef32(dst + (uint32_t)(c * 16 + 12), (c == 3) ? 1.0f : 0.0f);
    }
}

static void test_edge_skin(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x08000u, mats = 0x09000u;
    const uint32_t pos_ls = 0x10000u, idx_ls = 0x11000u, wt_ls = 0x12000u, bino_ls = 0x13000u;

    /* 1. Single-bone uniform scaling (flavor=5, mf=0, ACV's dominant path) */
    memset(ctx->ls + eg, 0, 0x1A0u);
    ctx->ls[eg + 0x00u] = 0x83u; /* EXTRA_UNIFORM_TABLE | scratch=3 */
    ctx->ls[eg + 0x06u] = 0x35u; /* idxFlavor=3, skinFlavor=5 (1-bone uniform scale) */
    ctx->ls[eg + 0x07u] = 0x00u; /* 3x4 row-major */
    put_be16(ctx->ls + eg + 0x08u, 4u);
    put_be32(ctx->ls + eg + 0x58u, 0x1000u); /* old freePtr */
    put_be32(ctx->ls + eg + 0x5Cu, pos_ls);
    put_be32(ctx->ls + eg + 0x60u, idx_ls);
    put_be32(ctx->ls + eg + 0x64u, wt_ls);
    put_be32(ctx->ls + eg + 0x68u, bino_ls);

    /* Matrix 0: scale 2 + translate (10,20,30); Matrix 1: 90-deg rot around Z + translate (1,2,3) */
    const float m0[3][4] = {
        { 2.0f, 0.0f, 0.0f, 10.0f },
        { 0.0f, 2.0f, 0.0f, 20.0f },
        { 0.0f, 0.0f, 2.0f, 30.0f },
    };
    const float m1[3][4] = {
        { 0.0f, -1.0f, 0.0f, 1.0f },
        { 1.0f,  0.0f, 0.0f, 2.0f },
        { 0.0f,  0.0f, 1.0f, 3.0f },
    };
    put_mat3x4_rm(ctx->ls + mats + 0u, m0);
    put_mat3x4_rm(ctx->ls + mats + 48u, m1);

    memset(ctx->ls + pos_ls, 0, 128u);
    memset(ctx->ls + idx_ls, 0, 128u);
    memset(ctx->ls + wt_ls, 0, 128u);
    memset(ctx->ls + bino_ls, 0, 128u);
    for (uint32_t v = 0; v < 4u; v++) {
        put_bef32(ctx->ls + pos_ls + v * 16u + 0u, 1.0f + (float)v);
        put_bef32(ctx->ls + pos_ls + v * 16u + 4u, 2.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 8u, 3.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 12u, 1.0f);
        /* Bone index in byte 3 (denormal float 0x00000000 or 0x00000001 just like ACV!) */
        put_be32(ctx->ls + idx_ls + v * 16u + 0u, v & 1u);
        put_bef32(ctx->ls + bino_ls + v * 16u + 0u, 1.0f);
        put_bef32(ctx->ls + bino_ls + v * 16u + 4u, 0.0f);
        put_bef32(ctx->ls + bino_ls + v * 16u + 8u, 0.0f);
        put_bef32(ctx->ls + bino_ls + v * 16u + 12u, -1.0f);
    }

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(mats);
    ctx->gpr[5] = spu_make_preferred_u32(2u);
    assert(acv_hook_edge_skin_a(ctx) == 1);
    assert(get_be32(ctx->ls + eg + 0x58u) == mats); /* freePtr updated */
    /* v0 uses m0: (1,2,3)*2 + (10,20,30) = (12, 24, 36, 1) */
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 0)  - 12.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 4)  - 24.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 8)  - 36.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 12) -  1.0f) < 1e-4f);
    /* v1 uses m1: rot90((2,2,3)) + (1,2,3) = (-2+1, 2+2, 3+3) = (-1, 4, 6, 1) */
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 16) - (-1.0f)) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 20) -   4.0f)  < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 24) -   6.0f)  < 1e-4f);
    /* bino[0] scaled by 2 then normalized back to (1,0,0,-1); bino[1] rotated to (0,1,0,-1) */
    assert(fabsf(get_bef32(ctx->ls + bino_ls + 0)  -  1.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + bino_ls + 12) - (-1.0f)) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + bino_ls + 16) -  0.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + bino_ls + 20) -  1.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + bino_ls + 28) - (-1.0f)) < 1e-4f);

    /* 2. 4-bone non-uniform scaling (flavor=3, mf=2 4x4 col-major) */
    ctx->ls[eg + 0x06u] = 0x33u; /* flavor=3 (4-bone non-uniform scale) */
    ctx->ls[eg + 0x07u] = 0x02u; /* 4x4 column-major */
    const float ms0[3][4] = {
        { 2.0f, 0.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f, 0.0f },
    };
    const float ms1[3][4] = {
        { 1.0f, 0.0f, 0.0f, 4.0f },
        { 0.0f, 1.0f, 0.0f, 8.0f },
        { 0.0f, 0.0f, 1.0f, 0.0f },
    };
    put_mat4x4_cm(ctx->ls + mats + 0u, ms0);
    put_mat4x4_cm(ctx->ls + mats + 64u, ms1);
    memset(ctx->ls + pos_ls, 0, 128u);
    memset(ctx->ls + idx_ls, 0, 128u);
    memset(ctx->ls + wt_ls, 0, 128u);
    put_be32(ctx->ls + eg + 0x68u, 0u);
    for (uint32_t v = 0; v < 4u; v++) {
        put_bef32(ctx->ls + pos_ls + v * 16u + 0u, 2.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 4u, 2.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 8u, 0.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 12u, 1.0f);
        /* indices {0, 1, 0, 0}, weights {0.5, 0.5, 0, 0} -> blended diag (1.5, 1, 1) + (2, 4, 0) */
        put_be32(ctx->ls + idx_ls + v * 16u + 0u, 0u);
        put_be32(ctx->ls + idx_ls + v * 16u + 4u, 1u);
        put_be32(ctx->ls + idx_ls + v * 16u + 8u, 0u);
        put_be32(ctx->ls + idx_ls + v * 16u + 12u, 0u);
        put_bef32(ctx->ls + wt_ls + v * 16u + 0u, 0.5f);
        put_bef32(ctx->ls + wt_ls + v * 16u + 4u, 0.5f);
        put_bef32(ctx->ls + wt_ls + v * 16u + 8u, 0.0f);
        put_bef32(ctx->ls + wt_ls + v * 16u + 12u, 0.0f);
    }
    assert(acv_hook_edge_skin_a(ctx) == 1);
    /* pos: (2*1.5 + 2, 2*1 + 4, 0, 1) = (5, 6, 0, 1) */
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 0) - 5.0f) < 1e-4f);
    assert(fabsf(get_bef32(ctx->ls + pos_ls + 4) - 6.0f) < 1e-4f);

    /* 3. Early-out when flavor==0 or STATIC_GEOMETRY_ONLY: returns 1 without touching freePtr */
    put_be32(ctx->ls + eg + 0x58u, 0xCAFEu);
    ctx->ls[eg + 0x06u] = 0x30u; /* flavor 0 */
    assert(acv_hook_edge_skin_a(ctx) == 1);
    assert(get_be32(ctx->ls + eg + 0x58u) == 0xCAFEu);

    /* 4. Out-of-range bone index falls back atomically (returns 0 without touching pos_ls) */
    ctx->ls[eg + 0x06u] = 0x35u;
    ctx->ls[eg + 0x07u] = 0x00u;
    put_be32(ctx->ls + idx_ls + 0u, 9u); /* >= mcnt(2) */
    float saved_x = get_bef32(ctx->ls + pos_ls + 0);
    assert(acv_hook_edge_skin_a(ctx) == 0);
    assert(get_bef32(ctx->ls + pos_ls + 0) == saved_x);

    free(ctx);
    printf("  [PASS] test_edge_skin\n");
}

static void test_edge_cull(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x08000u, in_ls = 0x10000u, out_ls = 0x12000u, idx_ls = 0x14000u;

    setup_edge_xform_ctx(ctx, eg, in_ls, out_ls, 9u, 0.0f, 1.0f);
    ctx->ls[eg + 0x00u] = 0x82u; /* EXTRA_UNIFORM_TABLE | out_idx=2 */
    ctx->ls[eg + 0x06u] = 0x35u; /* indexesFlavor=3 (no sign flip) */
    put_be32(ctx->ls + eg + 0x50u, idx_ls);
    put_be32(ctx->ls + eg + 0x0Cu, 0xFFFFFFFFu);

    /* 9 vertices:
     *   0,1,2: CCW front-facing triangle (screen area < 0 -> SURVIVES cmode=2!)
     *          v0=(0, 0, 0) -> (640,360), v1=(0.5, 0, 0) -> (960,360), v2=(0, 0.5, 0) -> (640,180)
     *          dx1=+320, dy1=0, dx2=0, dy2=-180 -> area = 320*(-180) - 0 = -57600 < 0!
     *   3,4,5: Frustum-culled triangle (all sx > 1280 -> fl=0x82 -> CULLED!)
     *   6,7,8: Sub-pixel zero-area sliver (all x within same integer pixel -> CULLED!)
     */
    const float verts[12][4] = {
        { 0.0f,  0.0f,  0.0f, 1.0f },
        { 0.5f,  0.0f,  0.0f, 1.0f },
        { 0.0f,  0.5f,  0.0f, 1.0f },
        { 2.0f,  0.0f,  0.0f, 1.0f },
        { 2.5f,  0.0f,  0.0f, 1.0f },
        { 2.0f,  0.5f,  0.0f, 1.0f },
        { 0.0f,  0.0f,  0.0f, 1.0f },
        { 0.0f,  0.1f,  0.0f, 1.0f },
        { 0.0f,  0.2f,  0.0f, 1.0f },
        { 0.0f,  0.0f,  0.0f, 1.0f },
        { 0.0f,  0.0f,  0.0f, 1.0f },
        { 0.0f,  0.0f,  0.0f, 1.0f },
    };
    for (int i = 0; i < 12; i++)
        for (int c = 0; c < 4; c++)
            put_bef32(ctx->ls + in_ls + (uint32_t)(i * 16 + c * 4), verts[i][c]);

    /* 4 triangles:
     *   tri 0: (0,1,2) front-facing -> KEEP
     *   tri 1: (0,2,1) back-facing (area > 0) -> CULL under cmode=2
     *   tri 2: (3,4,5) outside right frustum -> CULL
     *   tri 3: (6,7,8) zero-area vertical sliver (same ix) -> CULL
     */
    const uint16_t tris[12] = { 0,1,2,  0,2,1,  3,4,5,  6,7,8 };
    for (int i = 0; i < 12; i++) put_be16(ctx->ls + idx_ls + (uint32_t)(i * 2), tris[i]);
    put_be16(ctx->ls + eg + 0x190u, 12u);

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(2u); /* CULL_BACKFACES_AND_FRUSTUM (CCW) */
    ctx->gpr[5] = spu_make_preferred_u32(0u);
    ctx->gpr[6] = spu_make_preferred_u32(0u);
    assert(acv_hook_edge_cull_a(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 3u);
    assert(((ctx->ls[eg + 0x190u] << 8) | ctx->ls[eg + 0x191u]) == 3u);
    assert(get_be32(ctx->ls + eg + 0x58u) == ((idx_ls + 6u + 15u) & ~15u));
    assert(((ctx->ls[idx_ls + 0] << 8) | ctx->ls[idx_ls + 1]) == 0u);
    assert(((ctx->ls[idx_ls + 2] << 8) | ctx->ls[idx_ls + 3]) == 1u);
    assert(((ctx->ls[idx_ls + 4] << 8) | ctx->ls[idx_ls + 5]) == 2u);

    /* cmode=1 (frustum + zero-area only, NO backface cull): keeps BOTH (0,1,2) and (0,2,1) -> 6 indexes! */
    for (int i = 0; i < 12; i++) put_be16(ctx->ls + idx_ls + (uint32_t)(i * 2), tris[i]);
    put_be16(ctx->ls + eg + 0x190u, 12u);
    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(1u);
    assert(acv_hook_edge_cull_a(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 6u);

    /* cmode=3 (CW backface cull): keeps ONLY (0,2,1) -> 3 indexes! */
    for (int i = 0; i < 12; i++) put_be16(ctx->ls + idx_ls + (uint32_t)(i * 2), tris[i]);
    put_be16(ctx->ls + eg + 0x190u, 12u);
    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(3u);
    assert(acv_hook_edge_cull_a(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 3u);
    assert(((ctx->ls[idx_ls + 0] << 8) | ctx->ls[idx_ls + 1]) == 0u);
    assert(((ctx->ls[idx_ls + 2] << 8) | ctx->ls[idx_ls + 3]) == 2u);
    assert(((ctx->ls[idx_ls + 4] << 8) | ctx->ls[idx_ls + 5]) == 1u);

    /* cmode=0 (CULL_NONE): returns original numIndexes unchanged */
    put_be16(ctx->ls + eg + 0x190u, 12u);
    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(0u);
    assert(acv_hook_edge_cull_a(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 12u);

    /* Custom transform callback != 0 falls back cleanly (returns 0) */
    put_be32(ctx->ls + eg + 0x184u, 0x1000u);
    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(2u);
    assert(acv_hook_edge_cull_a(ctx) == 0);

    free(ctx);
    printf("  [PASS] test_edge_cull\n");
}

static void test_edge_decomp_v(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x08000u, src = 0x09000u;
    const uint32_t ut0 = 0x10000u, ut1 = 0x11000u, ut2 = 0x12000u;

    /* 1. 0xFE 4-bone (flavor=2), 3 components, 4 bits/index, 2 weight bytes/vert (num_comp=3 -> r88=2) */
    memset(ctx->ls + eg, 0, 0x1A0u);
    ctx->ls[eg + 0x00u] = 0x83u;
    ctx->ls[eg + 0x02u] = 0xFEu;
    ctx->ls[eg + 0x06u] = 0x32u; /* flavor=2 (4-bone) */
    put_be16(ctx->ls + eg + 0x08u, 4u);
    put_be32(ctx->ls + eg + 0x10u, ut0);
    put_be32(ctx->ls + eg + 0x14u, ut1);
    put_be32(ctx->ls + eg + 0x18u, ut2);

    memset(ctx->ls + src, 0, 0x200u);
    /* scale = (0.5, 2.0, 1.0, 0.0), offset = (10.0, -5.0, 0.25, 1.0) */
    put_bef32(ctx->ls + src + 0x00u, 0.5f);
    put_bef32(ctx->ls + src + 0x04u, 2.0f);
    put_bef32(ctx->ls + src + 0x08u, 1.0f);
    put_bef32(ctx->ls + src + 0x0Cu, 0.0f);
    put_bef32(ctx->ls + src + 0x10u, 10.0f);
    put_bef32(ctx->ls + src + 0x14u, -5.0f);
    put_bef32(ctx->ls + src + 0x18u, 0.25f);
    put_bef32(ctx->ls + src + 0x1Cu, 1.0f);
    put_be32(ctx->ls + src + 0x20u, 0x100u); /* off_idx */
    put_be32(ctx->ls + src + 0x24u, 0x140u); /* off_wt */
    ctx->ls[src + 0x28u] = 4u; /* bits_per_idx = 4 */
    ctx->ls[src + 0x29u] = 3u; /* num_comp = 3 */

    /* Vertex 0: (4, 3, 7) -> (12.0, 1.0, 7.25, 1.0); Vertex 1: (0, 0, 10) -> (10.0, -5.0, 10.25, 1.0) */
    put_be16(ctx->ls + src + 0x30u + 0u, 4u);
    put_be16(ctx->ls + src + 0x30u + 2u, 3u);
    put_be16(ctx->ls + src + 0x30u + 4u, 7u);
    put_be16(ctx->ls + src + 0x30u + 6u, 0u);
    put_be16(ctx->ls + src + 0x30u + 8u, 0u);
    put_be16(ctx->ls + src + 0x30u + 10u, 10u);

    /* Packed 4-bit bone indices (3 comps/vert = 12 bits/vert):
     *   v0: {1, 5, 9} -> nibbles 1, 5, 9
     *   v1: {2, 6, A} -> nibbles 2, 6, A
     *   bytes: 0x15, 0x92, 0x6A
     */
    ctx->ls[src + 0x100u + 0u] = 0x15u;
    ctx->ls[src + 0x100u + 1u] = 0x92u;
    ctx->ls[src + 0x100u + 2u] = 0x6Au;

    /* 2-byte weights: v0=(100, 55) -> w2=100; v1=(255, 0) -> w2=0 */
    ctx->ls[src + 0x140u + 0u] = 100u;
    ctx->ls[src + 0x140u + 1u] = 55u;
    ctx->ls[src + 0x140u + 2u] = 255u;
    ctx->ls[src + 0x140u + 3u] = 0u;

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(src);
    assert(acv_hook_edge_decomp_v_a(ctx) == 1);

    assert(get_be32(ctx->ls + eg + 0x54u) == src);
    assert(get_be32(ctx->ls + eg + 0x58u) == src);
    assert(get_be32(ctx->ls + eg + 0x5Cu) == ut0);
    assert(get_be32(ctx->ls + eg + 0x60u) == ut1);
    assert(get_be32(ctx->ls + eg + 0x64u) == ut2);
    assert(ctx->ls[eg + 0x160u] == 1u && ctx->ls[eg + 0x161u] == 2u && ctx->ls[eg + 0x162u] == 3u);

    /* Positions */
    assert(fabsf(get_bef32(ctx->ls + ut0 + 0)  - 12.0f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut0 + 4)  -  1.0f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut0 + 8)  -  7.25f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut0 + 12) -  1.0f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut0 + 16) - 10.0f) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut0 + 24) - 10.25f) < 1e-5f);

    /* Bone indices */
    assert(get_be32(ctx->ls + ut1 + 0)  == 1u);
    assert(get_be32(ctx->ls + ut1 + 4)  == 5u);
    assert(get_be32(ctx->ls + ut1 + 8)  == 9u);
    assert(get_be32(ctx->ls + ut1 + 12) == 0u);
    assert(get_be32(ctx->ls + ut1 + 16) == 2u);
    assert(get_be32(ctx->ls + ut1 + 20) == 6u);
    assert(get_be32(ctx->ls + ut1 + 24) == 10u);
    assert(get_be32(ctx->ls + ut1 + 28) == 0u);

    /* Weights */
    assert(fabsf(get_bef32(ctx->ls + ut2 + 0)  - (100.0f / 255.0f)) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut2 + 4)  - ( 55.0f / 255.0f)) < 1e-5f);
    assert(fabsf(get_bef32(ctx->ls + ut2 + 8)  - (100.0f / 255.0f)) < 1e-5f);
    assert(get_be32(ctx->ls + ut2 + 12) == 0u);
    assert(fabsf(get_bef32(ctx->ls + ut2 + 16) - 1.0f) < 1e-5f);
    assert(get_be32(ctx->ls + ut2 + 20) == 0u);
    assert(get_be32(ctx->ls + ut2 + 24) == 0u);

    /* 2. Non-0xFE format falls back cleanly (returns 0) */
    ctx->ls[eg + 0x02u] = 0x01u;
    assert(acv_hook_edge_decomp_v_a(ctx) == 0);

    free(ctx);
    printf("  [PASS] test_edge_decomp_v\n");
}

static void test_spu_get_and_jq_backoff(void)
{
    spu_context* ctx = make_ctx();
    memset(s_fake_vm, 0, sizeof(s_fake_vm));

    /* 1. acv_hook_get_wait */
    const uint32_t ea = 0x20000u, lsa = 0x04000u;
    for (uint32_t i = 0; i < 64u; i++) s_fake_vm[ea + i] = (uint8_t)(0xA0u + i);
    ctx->gpr[1] = spu_make_preferred_u32(0x3F000u);
    ctx->gpr[3] = spu_make_preferred_u32(lsa);
    ctx->gpr[4]._u32[0] = 0u;
    ctx->gpr[4]._u32[1] = ea;
    ctx->gpr[5] = spu_make_preferred_u32(64u);
    s_mfc_get_count = 0;
    assert(acv_hook_get_wait(ctx) == 1);
    assert(s_mfc_get_count == 1);
    assert(memcmp(ctx->ls + lsa, s_fake_vm + ea, 64u) == 0);

    /* Unaligned / too-small falls back to lifted */
    ctx->gpr[5] = spu_make_preferred_u32(8u);
    assert(acv_hook_get_wait(ctx) == 0);

    /* 2. acv_hook_jq_trysync: sem=0 < want=4 -> EAGAIN (0x80410A01) */
    const uint32_t jq_ea = 0x30000u;
    s_coh_reserved = 1;
    put_be32(s_fake_vm + jq_ea + 0x00u, 0u);  /* sem = 0, flag = 0 */
    put_be32(s_fake_vm + jq_ea + 0x10u, 4u);  /* want = 4 */
    s_fake_vm[jq_ea + 0x16u] = 0u;            /* unlocked */
    ctx->gpr[3]._u32[0] = 0u;
    ctx->gpr[3]._u32[1] = jq_ea;
    assert(acv_hook_jq_trysync(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 0x80410A01u);

    /* When sem >= want -> falls back to lifted (returns 0) */
    put_be32(s_fake_vm + jq_ea + 0x00u, 4u);
    assert(acv_hook_jq_trysync(ctx) == 0);

    /* 3. acv_hook_jq_push: head == tail -> full -> EAGAIN (0x80410A01) */
    put_be32(s_fake_vm + jq_ea + 0x10u, 0u);               /* w4 = 0 */
    put_be32(s_fake_vm + jq_ea + 0x14u, (5u << 16) | 0u);  /* head=5, lock=0 */
    put_be32(s_fake_vm + jq_ea + 0x18u, 1u);               /* open (w6 != 0) */
    put_be32(s_fake_vm + jq_ea + 0x1Cu, (5u << 16) | 128u);/* tail=5, max_sz=128 */
    ctx->gpr[3]._u32[0] = 0u; ctx->gpr[3]._u32[1] = jq_ea;
    ctx->gpr[4] = spu_make_preferred_u32(0x10000u);
    ctx->gpr[5] = spu_make_preferred_u32(128u);
    ctx->gpr[6] = spu_make_preferred_u32(0u);
    ctx->gpr[7] = spu_make_preferred_u32(0u);
    assert(acv_hook_jq_push(ctx) == 1);
    assert(ctx->gpr[3]._u32[0] == 0x80410A01u);

    /* When head != tail -> space available -> falls back to lifted (returns 0) */
    ctx->gpr[3]._u32[0] = 0u; ctx->gpr[3]._u32[1] = jq_ea;
    put_be32(s_fake_vm + jq_ea + 0x14u, (4u << 16) | 0u);
    assert(acv_hook_jq_push(ctx) == 0);

    /* 256B EdgeGeom descriptor entering SPURS records hole_ea via acv_jqn_ext_push,
     * and acv_hook_edge_job_end_a extracts hole_ea from r4 + 0x74 (Issue #21). */
    s_ext_push_calls = 0;
    s_ext_push_last_idle = -1;
    put_be32(s_fake_vm + jq_ea + 0x00u, 4u);                /* sem = 4 */
    put_be32(s_fake_vm + jq_ea + 0x10u, 4u);                /* w4  = 4 -> idle */
    put_be32(s_fake_vm + jq_ea + 0x14u, (4u << 16) | 0u);   /* head=4, lock=0 */
    put_be32(s_fake_vm + jq_ea + 0x18u, 1u);                /* open */
    put_be32(s_fake_vm + jq_ea + 0x1Cu, (5u << 16) | 256u); /* tail=5, max_sz=256 */
    memset(ctx->ls + 0x10000u, 0, 256u);
    put_be32(ctx->ls + 0x10000u + 0x04u, 0x01A25580u);
    put_be16(ctx->ls + 0x10000u + 0x08u, (uint16_t)(0xAC20u >> 4));
    put_be32(ctx->ls + 0x10000u + 0x74u, 0x20123450u);
    ctx->gpr[3]._u32[0] = 0u; ctx->gpr[3]._u32[1] = jq_ea;
    ctx->gpr[4] = spu_make_preferred_u32(0x10000u);
    ctx->gpr[5] = spu_make_preferred_u32(256u);
    assert(acv_hook_jq_push(ctx) == 0);
    assert(s_ext_push_calls == 1u);
    assert(s_ext_push_last_idle == 1);

    s_ext_job_end_calls = 0;
    s_ext_job_end_last_hole = 0u;
    ctx->gpr[4] = spu_make_preferred_u32(0x10000u);
    assert(acv_hook_edge_job_end_a(ctx) == 0);
    assert(s_ext_job_end_calls == 1u);
    assert(s_ext_job_end_last_hole == 0x20123450u);

    free(ctx);
    printf("  [PASS] test_spu_get_and_jq_backoff\n");
}

static void test_spu_ring_post_and_loop(void)
{
    spu_context* ctx = make_ctx();
    memset(s_fake_vm, 0, sizeof(s_fake_vm));

    /* Test acv_hook_ring_post fast path */
    ctx->gpr[1] = spu_make_preferred_u32(0x3F000u);
    put_be32(ctx->ls + 0x16790u, 0x00100000u); /* cur */
    put_be32(ctx->ls + 0x167D0u, 0x00100000u); /* base */
    put_be32(ctx->ls + 0x167D4u, 0x00101000u); /* limit */
    put_be32(ctx->ls + 0x167D8u, 0x00100000u); /* desc cur */
    put_be32(ctx->ls + 0x167DCu, 0u);
    assert(acv_hook_ring_post(ctx) == 1);
    assert(get_be32(ctx->ls + 0x16790u) == 0x00100000u);

    /* Test acv_hook_ring_fetch + acv_ring_loop across multiple simple cmds ending in cmd 35 */
    const uint32_t state_ea = 0x40000u;
    const uint32_t line_ea  = 0x40100u;
    const uint32_t ring_ea  = 0x50000u;
    const uint32_t st_ls    = 0x20000u;
    const uint32_t dt_ls    = 0x24000u;

    /* Put state_base, dirty_base, state_ea, line_ea, ring get/put in LS & VM */
    put_be32(ctx->ls + 0x167E0u, st_ls);
    put_be32(ctx->ls + 0x167F0u, dt_ls);
    put_be32(ctx->ls + 0x16800u, ring_ea);      /* get */
    put_be32(ctx->ls + 0x1680Cu, state_ea);     /* state home EAL */
    put_be32(ctx->ls + 0x16880u, ring_ea + 64u);/* put (4 cmds of 16B) */
    put_be32(ctx->ls + 0x1688Cu, line_ea);
    put_be32(s_fake_vm + line_ea + 0u, ring_ea + 64u);
    put_be32(ctx->ls + 0x16A00u, 0u);           /* not done */
    /* r84 = ACV_LINE_LS (0x16880), r85 = ACV_BUF_LS (0x16980), r86 = ACV_STATE_LS (0x16800) */
    ctx->gpr[84] = spu_make_preferred_u32(0x16880u);
    ctx->gpr[85] = spu_make_preferred_u32(0x16980u);
    ctx->gpr[86] = spu_make_preferred_u32(0x16800u);

    /* Populate LUT7 at 0x16000 for cmd 7 index 0 -> dirty word 0, mask 0x00000001 */
    put_be32(ctx->ls + 0x16000u + 0u, 0u);
    put_be32(ctx->ls + 0x16000u + 4u, 1u);

    /* Pack valid ring commands totaling 160B (10 * 16B):
     *   +0x00: cmd 7  (no payload) -> writes 0x11223344 at state_base+10320+0
     *   +0x10: cmd 16 (no payload) -> unpacks {0x0001,0x0002,0x0003,0x0004} at state_base+0x60, dirty|=16
     *   +0x20: cmd 19 (16B inline payload @ +0x30) -> copies payload to state_base+1232
     *   +0x40: cmd 21 (16B inline payload @ +0x50) -> copies payload to state_base+5328
     *   +0x60: cmd 12 (16B inline payload @ +0x70) -> copies payload to state_base+880 and adds {w3<<8,w2,-w2,w2}
     *   +0x80: cmd 8  (no payload) -> writes 0x55667788 at state_base+10672+0
     *   +0x90: cmd 35 (unhandled draw cmd -> stops native loop and hands off to lifted switch!)
     */
    const uint32_t ring_end = ring_ea + 0xA0u;
    put_be32(ctx->ls + 0x16880u, ring_end);
    put_be32(s_fake_vm + line_ea + 0u, ring_end);

    /* +0x00: cmd 7 */
    put_be32(s_fake_vm + ring_ea + 0x00u, 7u);
    put_be32(s_fake_vm + ring_ea + 0x04u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x08u, 0x11223344u);
    put_be32(s_fake_vm + ring_ea + 0x0Cu, 0u);

    /* +0x10: cmd 16 */
    put_be32(s_fake_vm + ring_ea + 0x10u, 16u);
    put_be32(s_fake_vm + ring_ea + 0x14u, 0x00010002u);
    put_be32(s_fake_vm + ring_ea + 0x18u, 0x00030004u);
    put_be32(s_fake_vm + ring_ea + 0x1Cu, 0u);

    /* +0x20: cmd 19 with sz=16 inline payload at +0x30 */
    put_be32(s_fake_vm + ring_ea + 0x20u, (16u << 8) | 19u);
    put_be32(s_fake_vm + ring_ea + 0x24u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x28u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x2Cu, 0u);
    put_be32(s_fake_vm + ring_ea + 0x30u, 0xDEADBEEFu);
    put_be32(s_fake_vm + ring_ea + 0x34u, 0xCAFEBABEu);
    put_be32(s_fake_vm + ring_ea + 0x38u, 0x01020304u);
    put_be32(s_fake_vm + ring_ea + 0x3Cu, 0x05060708u);

    /* +0x40: cmd 21 with sz=16 inline payload at +0x50 */
    put_be32(s_fake_vm + ring_ea + 0x40u, (16u << 8) | 21u);
    put_be32(s_fake_vm + ring_ea + 0x44u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x48u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x4Cu, 0u);
    put_be32(s_fake_vm + ring_ea + 0x50u, 0x12345678u);
    put_be32(s_fake_vm + ring_ea + 0x54u, 0x9ABCDEF0u);

    /* +0x60: cmd 12 with 16B inline payload at +0x70, w2=10, w3=2 */
    put_be32(s_fake_vm + ring_ea + 0x60u, 12u);
    put_be32(s_fake_vm + ring_ea + 0x64u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x68u, 10u);
    put_be32(s_fake_vm + ring_ea + 0x6Cu, 2u);
    put_be32(s_fake_vm + ring_ea + 0x70u, 100u);
    put_be32(s_fake_vm + ring_ea + 0x74u, 200u);
    put_be32(s_fake_vm + ring_ea + 0x78u, 300u);
    put_be32(s_fake_vm + ring_ea + 0x7Cu, 400u);

    /* +0x80: cmd 8 */
    put_be32(s_fake_vm + ring_ea + 0x80u, 8u);
    put_be32(s_fake_vm + ring_ea + 0x84u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x88u, 0u);
    put_be32(s_fake_vm + ring_ea + 0x8Cu, 0x55667788u);

    /* +0x90: cmd 35 (draw - not handled natively -> hands off to lifted switch!) */
    put_be32(s_fake_vm + ring_ea + 0x90u, 35u);
    put_be32(s_fake_vm + ring_ea + 0x94u, 0x11223344u);
    put_be32(s_fake_vm + ring_ea + 0x98u, 0x55667788u);
    put_be32(s_fake_vm + ring_ea + 0x9Cu, 0x99AABBCCu);

    s_mfc_put_count = 0;
    assert(acv_hook_ring_fetch(ctx) == 1);
    /* Must have executed cmds 7, 16, 19, 21, 12, 8 and stopped at cmd 35 */
    assert(get_be32(ctx->ls + 0x16970u) == 35u);
    assert(get_be32(ctx->ls + 0x16800u) == ring_end);
    /* Verify LS state writes for all executed native commands */
    assert(get_be32(ctx->ls + st_ls + 10320u) == 0x11223344u); /* cmd 7 */
    assert(get_be32(ctx->ls + st_ls + 0x60u)  == 1u);          /* cmd 16 */
    assert(get_be32(ctx->ls + st_ls + 0x6Cu)  == 4u);          /* cmd 16 */
    assert(get_be32(ctx->ls + st_ls + 1232u)  == 0xDEADBEEFu); /* cmd 19 */
    assert(get_be32(ctx->ls + st_ls + 5328u)  == 0x12345678u); /* cmd 21 */
    assert(get_be32(ctx->ls + st_ls + 880u)   == 100u + (2u << 8)); /* cmd 12 w0 */
    assert(get_be32(ctx->ls + st_ls + 884u)   == 210u);        /* cmd 12 w1 */
    assert(get_be32(ctx->ls + st_ls + 888u)   == 290u);        /* cmd 12 w2 */
    assert(get_be32(ctx->ls + st_ls + 892u)   == 410u);        /* cmd 12 w3 */
    assert(get_be32(ctx->ls + st_ls + 10672u) == 0x55667788u); /* cmd 8 */
    assert((get_be32(ctx->ls + dt_ls) & 16u)  == 16u);         /* dirty bit */
    /* Tag-9 deferred state PUT must have flushed to state_ea before handing off cmd 35 */
    assert(s_mfc_put_count >= 1);
    assert(get_be32(s_fake_vm + state_ea) == ring_end);

    free(ctx);
    printf("  [PASS] test_spu_ring_post_and_loop\n");
}

static void test_edge_spu_semantics_and_edges(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x08000u;

    /* 1. Fused FMA exactness (both -mfma and -mno-fma):
     * 2.0f * 3.0e38f - 3.0e38f == 3.0e38f (unfused mul+add overflows 2*3e38 to +inf!).
     * Test via edge_skin single-bone NO_SCALING (flavor=4, mf=0). */
    {
        const uint32_t pos = 0x10000u, idx = 0x11000u, mats = 0x12000u;
        memset(ctx->ls + eg, 0, 0x1A0u);
        ctx->ls[eg + 0x00u] = 0x83u;
        ctx->ls[eg + 0x06u] = 4u; /* SINGLE_BONE_NO_SCALING */
        ctx->ls[eg + 0x07u] = 0u; /* 3x4 row-major */
        put_be16(ctx->ls + eg + 0x08u, 5u); /* padded non-multiple-of-4 count! */
        put_be32(ctx->ls + eg + 0x5Cu, pos);
        put_be32(ctx->ls + eg + 0x60u, idx);
        put_be32(ctx->ls + eg + 0x64u, 0u);
        put_be32(ctx->ls + eg + 0x68u, 0u);

        /* Matrix 0: diag (2, 1, 1) with translation (-3.0e38, 0, 0) -- within |mat| <= 1e18?
         * Wait: |tx| = 3e38 > 1e18 triggers matrix fallback; use |m00|=2, |tx|=-3e38 via
         * pos=(3.0e38, 0, 0, 1) and m00=0, m01=2, m02=-1 with p=(0, 3.0e38, 3.0e38, 1)!
         * Better: p=(3.0e38, 3.0e38, 0, 1) with m00=2, m01=-1 -> 2*3e38 + (-1)*3e38:
         * Wait: eg_xform_pos does fma(p2, m2, fma(p1, m1, fma(p, m0, t))), so
         * set m0=(0,1,1,1), m1=(2,0,0,0), m2=(0,0,0,0), t=(-3.0e38? no, use m0=-1, m1=2 ->
         * fma(p1, 2, fma(p, -1, 0)) = 2*3e38 - 3e38 == +3e38 (finite ONLY with true FMA!). */
        memset(ctx->ls + mats, 0, 48u);
        /* Row 0: (-1, 2, 0, 0), Row 1: (0, 1, 0, 0), Row 2: (0, 0, 1, 0) */
        put_bef32(ctx->ls + mats + 0, -1.0f);
        put_bef32(ctx->ls + mats + 4,  2.0f);
        put_bef32(ctx->ls + mats + 20, 1.0f);
        put_bef32(ctx->ls + mats + 40, 1.0f);

        memset(ctx->ls + pos, 0, 8u * 16u);
        memset(ctx->ls + idx, 0, 8u * 16u);
        /* Vertex 0: (3.0e38, 3.0e38, 0, 1) -> x' = fma(3e38, 2, -3e38) = +3.0e38 (exact FMA!) */
        put_bef32(ctx->ls + pos + 0, 3.0e38f);
        put_bef32(ctx->ls + pos + 4, 3.0e38f);
        put_bef32(ctx->ls + pos + 12, 1.0f);
        /* Vertex 1: SPU extended-exponent (0x7F800001) in z multiplied by 0 -> MUST be +0.0, NOT NaN! */
        put_bef32(ctx->ls + pos + 16, 5.0f);
        put_bef32(ctx->ls + pos + 20, 4.0f);
        put_be32(ctx->ls + pos + 24, 0x7F800001u); /* SPU extended value in z, m02=0 */
        put_bef32(ctx->ls + pos + 28, 1.0f);
        /* Vertex 4 (5th vertex, non-multiple-of-4): (1, 2, 3, 1) -> x' = -1 + 4 = 3 */
        put_bef32(ctx->ls + pos + 64, 1.0f);
        put_bef32(ctx->ls + pos + 68, 2.0f);
        put_bef32(ctx->ls + pos + 72, 3.0f);
        put_bef32(ctx->ls + pos + 76, 1.0f);

        ctx->gpr[3] = spu_make_preferred_u32(eg);
        ctx->gpr[4] = spu_make_preferred_u32(mats);
        ctx->gpr[5] = spu_make_preferred_u32(1u);
        assert(acv_hook_edge_skin_a(ctx) == 1);

        float x0 = get_bef32(ctx->ls + pos + 0);
        assert(!isnan(x0) && !isinf(x0) && fabsf(x0 - 3.0e38f) <= 1e33f);
        float x1 = get_bef32(ctx->ls + pos + 16);
        assert(!isnan(x1) && !isinf(x1) && fabsf(x1 - 3.0f) < 1e-4f); /* -5 + 2*4 + 0*ext == 3 */
        float x4 = get_bef32(ctx->ls + pos + 64);
        assert(fabsf(x4 - 3.0f) < 1e-4f);

        /* Matrix with exp == 255 must fall back atomically (return 0, pos untouched). */
        put_be32(ctx->ls + mats + 0, 0x7F800001u);
        uint32_t before_x4 = get_be32(ctx->ls + pos + 64);
        assert(acv_hook_edge_skin_a(ctx) == 0);
        assert(get_be32(ctx->ls + pos + 64) == before_x4);
    }

    /* 2. edge_xform in-place with exp == 255 vertex must fall back atomically (no partial overwrite). */
    {
        const uint32_t inout = 0x14000u;
        setup_edge_xform_ctx(ctx, eg, inout, inout, 4u, 0.0f, 1.0f);
        for (uint32_t i = 0; i < 4u; i++) {
            put_bef32(ctx->ls + inout + i * 16u + 0, 0.0f);
            put_bef32(ctx->ls + inout + i * 16u + 4, 0.0f);
            put_bef32(ctx->ls + inout + i * 16u + 8, 2.0f);
            put_bef32(ctx->ls + inout + i * 16u + 12, 1.0f);
        }
        put_be32(ctx->ls + inout + 3u * 16u + 0, 0x7F800001u); /* exp==255 in 4th vertex */
        ctx->gpr[3] = spu_make_preferred_u32(eg);
        assert(acv_hook_edge_xform_a(ctx) == 0);
        assert(get_bef32(ctx->ls + inout + 8) == 2.0f); /* vertex 0 NOT partially overwritten! */
    }

    /* 3. edge_decomp_v overflow scale guard + LS boundary guard. */
    {
        const uint32_t src = 0x16000u;
        const uint32_t ut0_ok = SPU_LS_SIZE - 8u * 16u; /* exact boundary fit for 8 verts */
        memset(ctx->ls + eg, 0, 0x1A0u);
        ctx->ls[eg + 0x02u] = 0xFEu;
        ctx->ls[eg + 0x06u] = 0u; /* no skinning */
        put_be16(ctx->ls + eg + 0x08u, 3u); /* rounds up to n8=8 */
        put_be32(ctx->ls + eg + 0x10u, ut0_ok);
        memset(ctx->ls + src, 0, 0x100u);
        put_bef32(ctx->ls + src + 0, 1.0e35f); /* scale > 2.5e33 -> would overflow u16*scale -> fallback! */
        ctx->gpr[3] = spu_make_preferred_u32(eg);
        ctx->gpr[4] = spu_make_preferred_u32(src);
        assert(acv_hook_edge_decomp_v_a(ctx) == 0);

        /* Safe scale right at exact LS boundary succeeds. */
        put_bef32(ctx->ls + src + 0, 1.0f);
        put_be16(ctx->ls + src + 0x30u, 42u);
        assert(acv_hook_edge_decomp_v_a(ctx) == 1);
        assert(fabsf(get_bef32(ctx->ls + ut0_ok) - 42.0f) < 1e-4f);

        /* Past LS boundary (only 4*16 bytes left when n8=8 needs 8*16) returns 0 cleanly. */
        put_be32(ctx->ls + eg + 0x10u, SPU_LS_SIZE - 4u * 16u);
        assert(acv_hook_edge_decomp_v_a(ctx) == 0);
    }

    /* 4. edge_cull with non-zero start_idx (vtx_base = xform_ls + start_idx * 16). */
    {
        const uint32_t pos = 0x18000u, xform = 0x19000u, idx = 0x1A000u;
        setup_edge_xform_ctx(ctx, eg, pos, xform, 8u, 0.0f, 1.0f);
        ctx->ls[eg + 0x00u] = 0x82u; /* EXTRA_UNIFORM_TABLE + out_idx=2 */
        ctx->ls[eg + 0x06u] = (3u << 4) | 0u; /* idx_flavor=3 (no sign flip) */
        put_be32(ctx->ls + eg + 0x50u, idx);
        put_be16(ctx->ls + eg + 0x190u, 3u); /* 1 triangle */
        /* Put dummy off-screen vertices at 0..3, visible CCW triangle at 4..6 (z=0.0 -> sz=0.5 in [0..1])! */
        for (uint32_t i = 0; i < 4u; i++) {
            put_bef32(ctx->ls + pos + i * 16u + 0, 99.0f);
            put_bef32(ctx->ls + pos + i * 16u + 4, 99.0f);
            put_bef32(ctx->ls + pos + i * 16u + 8, 0.0f);
        }
        const float tri[3][3] = { { 0.0f, 0.0f, 0.0f }, { 0.5f, 0.0f, 0.0f }, { 0.0f, 0.5f, 0.0f } };
        for (uint32_t i = 0; i < 3u; i++) {
            put_bef32(ctx->ls + pos + (4u + i) * 16u + 0, tri[i][0]);
            put_bef32(ctx->ls + pos + (4u + i) * 16u + 4, tri[i][1]);
            put_bef32(ctx->ls + pos + (4u + i) * 16u + 8, tri[i][2]);
        }
        /* Triangle indices (0, 1, 2) relative to start_idx=4 reference vertices 4, 5, 6! */
        put_be16(ctx->ls + idx + 0, 0u);
        put_be16(ctx->ls + idx + 2, 1u);
        put_be16(ctx->ls + idx + 4, 2u);

        ctx->gpr[3] = spu_make_preferred_u32(eg);
        ctx->gpr[4] = spu_make_preferred_u32(1u); /* cmode=1 frustum+subpixel */
        ctx->gpr[5] = spu_make_preferred_u32(4u); /* start_idx=4 */
        assert(acv_hook_edge_cull_a(ctx) == 1);
        assert(ctx->gpr[3]._u32[0] == 3u);
    }

    free(ctx);
    printf("  [PASS] test_edge_spu_semantics_and_edges\n");
}

static void test_fmod_spu_hooks(void)
{
    spu_context* ctx = make_ctx();

    /* 1. acv_hook_fmod_throttle: skips 17,500-iteration SPU_RdDec spin and zeroes LS[0x145B0] */
    put_be32(ctx->ls + 0x145B0u, 0x3FC00000u); /* 1.5f ms */
    ctx->gpr[3] = spu_zero();
    ctx->gpr[4] = spu_splat_u32(17500u);
    s_rdch_calls = 0;
    assert(acv_hook_fmod_throttle(ctx) == 1);
    assert(s_rdch_calls == 1u);
    assert(ctx->gpr[3]._u32[0] == 17500u);
    assert(ctx->gpr[2]._u32[0] == 0x12345678u);
    assert(ctx->gpr[49]._u32[0] == 0xFFFFFFFFu);
    assert(ctx->gpr[50]._u32[0] == 0u);
    assert(get_be32(ctx->ls + 0x145B0u) == 0u);

    /* Unexpected limit falls back to lifted loop (returns 0 without touching LS[0x145B0]) */
    put_be32(ctx->ls + 0x145B0u, 0x3FC00000u);
    ctx->gpr[3] = spu_zero();
    ctx->gpr[4] = spu_splat_u32(1234u);
    assert(acv_hook_fmod_throttle(ctx) == 0);
    assert(get_be32(ctx->ls + 0x145B0u) == 0x3FC00000u);

    /* 2. acv_hook_fmod_mix8: 256-sample 8x8 mix matrix accumulate with stride=40 (10-ch input) */
    const uint32_t sp = 0x30000u;
    const uint32_t mat_base = sp + 64u;
    const uint32_t in_base = 0x10000u;
    const uint32_t out_base = 0x20000u;
    const uint32_t num_samples = 64u;
    const uint32_t in_stride = 40u; /* 10 floats per input frame; reads first 8 */

    float mat[8][8];
    for (int j = 0; j < 8; j++) {
        for (int k = 0; k < 8; k++) {
            mat[j][k] = ((j == k) ? 0.75f : ((float)(j - k) * 0.0625f));
            put_bef32(ctx->ls + mat_base + (uint32_t)j * 64u + (uint32_t)k * 4u, mat[j][k]);
        }
    }
    float ref_out[64][8];
    for (uint32_t s = 0; s < num_samples; s++) {
        float inv[8];
        for (int k = 0; k < 8; k++) {
            inv[k] = sinf((float)(s * 8u + (uint32_t)k) * 0.17f) * 0.8f;
            put_bef32(ctx->ls + in_base + s * in_stride + (uint32_t)k * 4u, inv[k]);
        }
        for (int j = 0; j < 8; j++) {
            float prev = cosf((float)(s * 8u + (uint32_t)j) * 0.11f) * 0.25f;
            put_bef32(ctx->ls + out_base + s * 32u + (uint32_t)j * 4u, prev);
            float sum = 0.0f;
            for (int k = 0; k < 8; k++)
                sum = fmaf(inv[k], mat[j][k], sum);
            ref_out[s][j] = prev + sum;
        }
    }

    ctx->gpr[1]  = spu_splat_u32(sp);
    ctx->gpr[7]  = spu_splat_u32(in_stride);
    ctx->gpr[10] = spu_splat_u32(out_base);
    ctx->gpr[11] = spu_zero();
    ctx->gpr[17] = spu_zero();
    ctx->gpr[82] = spu_splat_u32(out_base);
    ctx->gpr[84] = spu_splat_u32(in_base);
    ctx->gpr[86] = spu_splat_u32(num_samples);
    assert(acv_hook_fmod_mix8(ctx) == 1);
    assert(ctx->gpr[10]._u32[0] == out_base + num_samples * 32u);
    assert(ctx->gpr[82]._u32[0] == out_base + num_samples * 32u);
    assert(ctx->gpr[84]._u32[0] == in_base + num_samples * in_stride);
    assert(ctx->gpr[17]._u32[0] == num_samples);
    assert(ctx->gpr[11]._u32[0] == 0u);
    for (uint32_t s = 0; s < num_samples; s++) {
        for (int j = 0; j < 8; j++) {
            float got = get_bef32(ctx->ls + out_base + s * 32u + (uint32_t)j * 4u);
            assert(fabsf(got - ref_out[s][j]) < 1e-5f);
        }
    }

    /* 3. Safety fallbacks: overlapping out/in, NaN matrix, unaligned ptr, goto_slow */
    ctx->gpr[10] = spu_splat_u32(in_base + 16u);
    ctx->gpr[82] = ctx->gpr[10];
    ctx->gpr[84] = spu_splat_u32(in_base);
    ctx->gpr[11] = spu_zero();
    ctx->gpr[17] = spu_zero();
    assert(acv_hook_fmod_mix8(ctx) == 0);

    ctx->gpr[10] = spu_splat_u32(out_base);
    ctx->gpr[82] = ctx->gpr[10];
    put_be32(ctx->ls + mat_base + 4u, 0x7FC00000u); /* NaN in matrix */
    assert(acv_hook_fmod_mix8(ctx) == 0);

    put_bef32(ctx->ls + mat_base + 4u, 0.5f);
    /* Exceptional input (SPU extended-range 0x7FC00000) must fall back atomically without mutating LS */
    uint32_t saved_out0 = get_be32(ctx->ls + out_base);
    put_be32(ctx->ls + in_base + (num_samples - 1u) * in_stride + 28u, 0x7FC00000u);
    assert(acv_hook_fmod_mix8(ctx) == 0);
    assert(get_be32(ctx->ls + out_base) == saved_out0);
    put_bef32(ctx->ls + in_base + (num_samples - 1u) * in_stride + 28u, 0.25f);

    /* Huge output (>= 2^50, potential overflow) must also fall back atomically without mutating LS */
    uint32_t saved_out_last = get_be32(ctx->ls + out_base + (num_samples - 1u) * 32u);
    put_be32(ctx->ls + out_base + (num_samples - 1u) * 32u, 0x60000000u);
    assert(acv_hook_fmod_mix8(ctx) == 0);
    assert(get_be32(ctx->ls + out_base) == saved_out0);
    put_be32(ctx->ls + out_base + (num_samples - 1u) * 32u, saved_out_last);

    ctx->gpr[10] = spu_splat_u32(out_base + 2u); /* unaligned */
    ctx->gpr[82] = ctx->gpr[10];
    assert(acv_hook_fmod_mix8(ctx) == 0);

    ctx->gpr[10] = spu_splat_u32(out_base);
    ctx->gpr[82] = ctx->gpr[10];
    g_spu_goto_slow = 1;
    assert(acv_hook_fmod_mix8(ctx) == 0);
    g_spu_goto_slow = 0;

    free(ctx);
    printf("  [PASS] test_fmod_spu_hooks\n");
}

static void test_edge_offset_idx(void)
{
    spu_context* ctx = make_ctx();
    const uint32_t eg = 0x1000u;
    const uint32_t idx_ls = 0x2000u;
    put_be32(ctx->ls + eg + 0x50u, idx_ls);

    /* 23 indices = 16-index SIMD block + 7-index scalar tail */
    const uint32_t n = 23u;
    const uint32_t off = 0x0123u;
    for (uint32_t i = 0; i < n; i++)
        put_be16(ctx->ls + idx_ls + i * 2u, (uint16_t)(i * 17u));
    /* Sentinel just past end must remain untouched */
    put_be16(ctx->ls + idx_ls + n * 2u, 0xBEEFu);

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(off);
    ctx->gpr[5] = spu_make_preferred_u32(n);
    assert(acv_hook_edge_offset_idx_a(ctx) == 1);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t got = (uint16_t)(((uint32_t)ctx->ls[idx_ls + i * 2u] << 8) | ctx->ls[idx_ls + i * 2u + 1u]);
        assert(got == (uint16_t)(i * 17u + off));
    }
    assert(((uint32_t)ctx->ls[idx_ls + n * 2u] << 8 | ctx->ls[idx_ls + n * 2u + 1u]) == 0xBEEFu);

    /* off == 0 is a no-op returning 1 */
    ctx->gpr[4] = spu_make_preferred_u32(0u);
    assert(acv_hook_edge_offset_idx_a(ctx) == 1);
    assert((((uint32_t)ctx->ls[idx_ls] << 8) | ctx->ls[idx_ls + 1u]) == off);

    /* Unaligned eg falls back to lifted (returns 0) */
    ctx->gpr[3] = spu_make_preferred_u32(eg + 4u);
    assert(acv_hook_edge_offset_idx_a(ctx) == 0);

    free(ctx);
    printf("  [PASS] test_edge_offset_idx\n");
}

static void test_edge_skin_single_uniform_and_mixed(void)
{
    spu_context* ctx = make_ctx();
    /* Exercise single-bone skinning (flavor 4 = single-bone non-uniform with normalize)
     * across 24 vertices:
     *   v0..7   uniform bone 0 (translation +1, +2, +3)
     *   v8..15  uniform bone 1 (90-deg rot around Z + translation -4, +5, 0)
     *   v16..23 mixed bones {0, 1, 0, 1, 0, 1, 1, 0} -> mixed8 slow-split path */
    const uint32_t eg     = 0x08000u;
    const uint32_t mat_ls = 0x09000u;
    const uint32_t pos_ls = 0x10000u;
    const uint32_t idx_ls = 0x11000u;
    const uint32_t wt_ls  = 0x12000u;
    const uint32_t nrm_ls = 0x13000u;
    const uint32_t nv     = 24u;

    /* Bone 0: identity rotation, translation (1, 2, 3) */
    const float m0[3][4] = {
        { 1.0f,  0.0f, 0.0f,  1.0f },
        { 0.0f,  1.0f, 0.0f,  2.0f },
        { 0.0f,  0.0f, 1.0f,  3.0f },
    };
    /* Bone 1: 90-deg rot around Z + translation (-4, +5, 0) */
    const float m1[3][4] = {
        { 0.0f, -1.0f, 0.0f, -4.0f },
        { 1.0f,  0.0f, 0.0f,  5.0f },
        { 0.0f,  0.0f, 1.0f,  0.0f },
    };
    put_mat3x4_rm(ctx->ls + mat_ls + 0u,  m0);
    put_mat3x4_rm(ctx->ls + mat_ls + 48u, m1);

    const uint32_t bones[24] = {
        0,0,0,0, 0,0,0,0,
        1,1,1,1, 1,1,1,1,
        0,1,0,1, 0,1,1,0
    };
    for (uint32_t v = 0; v < nv; v++) {
        put_be32(ctx->ls + idx_ls + v * 16u + 0u, bones[v]);
        put_bef32(ctx->ls + pos_ls + v * 16u +  0u, (float)(v + 1u));
        put_bef32(ctx->ls + pos_ls + v * 16u +  4u, (float)(v) * 0.5f);
        put_bef32(ctx->ls + pos_ls + v * 16u +  8u, -1.0f);
        put_bef32(ctx->ls + pos_ls + v * 16u + 12u, 1.0f);

        put_bef32(ctx->ls + nrm_ls + v * 16u +  0u, 1.0f);
        put_bef32(ctx->ls + nrm_ls + v * 16u +  4u, 0.0f);
        put_bef32(ctx->ls + nrm_ls + v * 16u +  8u, 0.0f);
        put_bef32(ctx->ls + nrm_ls + v * 16u + 12u, -1.0f);
    }

    /* Setup EdgeGeomSpuContext for single-bone uniform skinning (flavor=5, matFmt=0) */
    memset(ctx->ls + eg, 0, 0x1A0u);
    ctx->ls[eg + 0x00u] = 0x83u;
    ctx->ls[eg + 0x06u] = 0x35u; /* idxFlavor=3, skinFlavor=5 (1-bone uniform scale) */
    ctx->ls[eg + 0x07u] = 0x00u; /* 3x4 row-major */
    put_be16(ctx->ls + eg + 0x08u, (uint16_t)nv);
    put_be32(ctx->ls + eg + 0x58u, 0x1000u);
    put_be32(ctx->ls + eg + 0x5Cu, pos_ls);
    put_be32(ctx->ls + eg + 0x60u, idx_ls);
    put_be32(ctx->ls + eg + 0x64u, wt_ls);
    put_be32(ctx->ls + eg + 0x68u, nrm_ls);

    ctx->gpr[3] = spu_make_preferred_u32(eg);
    ctx->gpr[4] = spu_make_preferred_u32(mat_ls);
    ctx->gpr[5] = spu_make_preferred_u32(2u);
    assert(acv_hook_edge_skin_a(ctx) == 1);

    for (uint32_t v = 0; v < nv; v++) {
        const float px = (float)(v + 1u);
        const float py = (float)(v) * 0.5f;
        const float pz = -1.0f;
        const float ex = bones[v] ? (-py - 4.0f) : (px + 1.0f);
        const float ey = bones[v] ? ( px + 5.0f) : (py + 2.0f);
        const float ez = bones[v] ? pz           : (pz + 3.0f);
        assert(fabsf(get_bef32(ctx->ls + pos_ls + v * 16u + 0u) - ex) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + pos_ls + v * 16u + 4u) - ey) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + pos_ls + v * 16u + 8u) - ez) < 1e-4f);
        const float enx = bones[v] ? 0.0f : 1.0f;
        const float eny = bones[v] ? 1.0f : 0.0f;
        assert(fabsf(get_bef32(ctx->ls + nrm_ls + v * 16u + 0u) - enx) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + nrm_ls + v * 16u + 4u) - eny) < 1e-4f);
        assert(fabsf(get_bef32(ctx->ls + nrm_ls + v * 16u + 8u) - 0.0f) < 1e-4f);
    }

    free(ctx);
    printf("  [PASS] test_edge_skin_single_uniform_and_mixed\n");
}

static void test_spu1_flush_hooks(void)
{
    spu_context* ctx = make_ctx();
    memset(s_fake_vm, 0, sizeof(s_fake_vm));

    const uint32_t gcm_ctx    = 0x01000u;
    const uint32_t wrap       = 0x02000u;
    const uint32_t fp_buf     = 0x03000u;
    const uint32_t state_base = 0x18000u;
    const uint32_t dirty_base = 0x20000u;
    const uint32_t cmd_cur0   = 0x28000u;

    put_be32(ctx->ls + wrap + 0x20u, fp_buf);
    put_be32(ctx->ls + wrap + 0x40u, state_base);
    put_be32(ctx->ls + wrap + 0x50u, dirty_base);
    put_be32(ctx->ls + gcm_ctx + 8u, cmd_cur0);

    ctx->gpr[3] = spu_make_preferred_u32(gcm_ctx);
    ctx->gpr[4] = spu_make_preferred_u32(wrap);

    /* 1. Unchanged-state misc flushers (0x6178/0x7638/0x7928/0x8DA8):
     *    - dirty0 == 0 returns 1 immediately
     *    - dirty0 == 0x1D with matching shadows clears each sub-flusher's own bit only
     *    - mismatched shadow returns 0 atomically without clearing dirty0 */
    put_be32(ctx->ls + dirty_base, 0u);
    assert(acv_hook_spu1_flush_rs0(ctx) == 1);
    assert(acv_hook_spu1_flush_rs2(ctx) == 1);
    assert(acv_hook_spu1_flush_rs3(ctx) == 1);
    assert(acv_hook_spu1_flush_vp_rt(ctx) == 1);

    /* Initialize vp_rt shadow to match zero state: half_w=0.5f (0x3F000000), v34=(0,0,0x1000,0x1000) */
    put_be32(ctx->ls + dirty_base + 2528u + 0x170u + 0u, 0x3F000000u);
    put_be32(ctx->ls + dirty_base + 2528u + 0x170u + 4u, 0x3F000000u);
    put_be32(ctx->ls + dirty_base + 2528u + 0x160u + 8u, 0x00001000u);
    put_be32(ctx->ls + dirty_base + 2528u + 0x160u + 12u, 0x00001000u);

    put_be32(ctx->ls + dirty_base, 0x1Du); /* bits 0, 2, 3, 4 set */
    assert(acv_hook_spu1_flush_rs0(ctx) == 1);
    assert(get_be32(ctx->ls + dirty_base) == 0x1Cu);
    assert(acv_hook_spu1_flush_rs2(ctx) == 1);
    assert(get_be32(ctx->ls + dirty_base) == 0x18u);
    assert(acv_hook_spu1_flush_rs3(ctx) == 1);
    assert(get_be32(ctx->ls + dirty_base) == 0x10u);
    assert(acv_hook_spu1_flush_vp_rt(ctx) == 1);
    assert(get_be32(ctx->ls + dirty_base) == 0x00u);

    /* Mismatched rs0 shadow falls back atomically without clearing dirty bit 0 */
    put_be32(ctx->ls + dirty_base, 0x01u);
    put_be32(ctx->ls + state_base + 10320u + 0x0Cu, 1u);
    assert(acv_hook_spu1_flush_rs0(ctx) == 0);
    assert(get_be32(ctx->ls + dirty_base) == 0x01u);

    /* 2. acv_hook_spu1_flush_rs (0x6680) & flush_tex (0x8128): clean dirty bits emit 0 words */
    put_be32(ctx->ls + dirty_base, 0u);
    put_be32(ctx->ls + dirty_base + 0x10u, 0u);
    put_be32(ctx->ls + dirty_base + 0x20u, 0u);
    assert(acv_hook_spu1_flush_rs(ctx) == 1);
    assert(acv_hook_spu1_flush_tex(ctx) == 1);
    assert(get_be32(ctx->ls + gcm_ctx + 8u) == cmd_cur0);

    /* 3. acv_hook_spu1_flush_fp (0x6E58): direct main-RAM constant diff & reservation guard */
    const uint32_t fp_state  = state_base + 1184u;
    const uint32_t fp_consts = state_base + 5328u;
    const uint32_t fp_sh     = dirty_base + 7040u;
    const uint32_t ea        = 0x20000u;

    /* Put FP program address + 1 constant entry at EA=0x20000 (n_const=1, n_bytes=32) */
    put_be32(ctx->ls + fp_state + 0x00u, 0x00123400u); /* fp addr */
    put_be32(ctx->ls + fp_state + 0x18u, 1u);          /* n_const = 1 */
    put_be32(ctx->ls + fp_state + 0x1Cu, ea);          /* ea */
    put_be32(ctx->ls + fp_state + 0x24u, 32u);         /* n_bytes = 32 (>= 24) */
    /* Match fp_sh to fp_state so only constant diff triggers */
    memcpy(ctx->ls + fp_sh, ctx->ls + fp_state, 32u);
    /* Desired constant at fp_consts[0] = {0x11223344, ...}, patch index 0 at ea + 16 */
    put_be32(ctx->ls + fp_consts + 0u,  0x11223344u);
    put_be32(ctx->ls + fp_consts + 4u,  0x55667788u);
    put_be32(ctx->ls + fp_consts + 8u,  0x99AABBCCu);
    put_be32(ctx->ls + fp_consts + 12u, 0xDDEEFF00u);
    put_be32(s_fake_vm + ea + 16u, 0u); /* patch table entry 0 -> const idx 0 */

    /* When line is reserved -> must fall back atomically without writing RAM or GCM */
    s_coh_reserved = 1;
    assert(acv_hook_spu1_flush_fp(ctx) == 0);
    assert(get_be32(s_fake_vm + ea + 0u) == 0u);
    assert(get_be32(ctx->ls + gcm_ctx + 8u) == cmd_cur0);

    /* When unreserved -> updates RAM shadow directly (zero MFC!), emits 64B inline patch
     * (halfword-swapped constants) + 8B 0x000408E4 FP-cache invalidate (72B total). */
    s_coh_reserved = 0;
    s_mfc_get_count = 0;
    s_mfc_put_count = 0;
    put_be32(s_fake_vm + ea + 20u, 0x00000010u); /* patch byte offset = 0x10 */
    assert(acv_hook_spu1_flush_fp(ctx) == 1);
    assert(s_mfc_get_count == 0 && s_mfc_put_count == 0); /* direct RAM diff, zero MFC! */
    assert(get_be32(s_fake_vm + ea + 0u)  == 0x11223344u);
    assert(get_be32(s_fake_vm + ea + 4u)  == 0x55667788u);
    assert(get_be32(s_fake_vm + ea + 8u)  == 0x99AABBCCu);
    assert(get_be32(s_fake_vm + ea + 12u) == 0xDDEEFF00u);
    assert(get_be32(ctx->ls + gcm_ctx + 8u) == cmd_cur0 + 72u);
    assert(get_be32(ctx->ls + cmd_cur0 + 12u) == 0x00123400u); /* aligned target */
    assert(get_be32(ctx->ls + cmd_cur0 + 32u) == 4u);          /* sub_w = 0x10 >> 2 */
    assert(get_be32(ctx->ls + cmd_cur0 + 48u) == 0x33441122u); /* halfword-swapped c0 */
    assert(get_be32(ctx->ls + cmd_cur0 + 52u) == 0x77885566u); /* halfword-swapped c1 */
    assert(get_be32(ctx->ls + cmd_cur0 + 56u) == 0xBBCC99AAu); /* halfword-swapped c2 */
    assert(get_be32(ctx->ls + cmd_cur0 + 60u) == 0xFF00DDEEu); /* halfword-swapped c3 */
    assert(get_be32(ctx->ls + cmd_cur0 + 64u) == 0x000408E4u);
    assert(get_be32(ctx->ls + cmd_cur0 + 68u) == 0x00123401u);

    /* Second call with identical constants -> emits 0 additional GCM words! */
    assert(acv_hook_spu1_flush_fp(ctx) == 1);
    assert(get_be32(ctx->ls + gcm_ctx + 8u) == cmd_cur0 + 72u);

    s_coh_reserved = 1;
    free(ctx);
    printf("  [PASS] test_spu1_flush_hooks\n");
}

extern int acv_hook_edge_ring_wait_a(spu_context* ctx);

static void test_edge_ring_wait_issue21(void)
{
    spu_context* ctx = make_ctx();
    memset(s_fake_vm, 0, sizeof(s_fake_vm));

    /* Simulate 512 KB EdgeGeom output ring [0x10000, 0x90000) wrapping on a 0x4000-byte
     * job: cur = 0x8E000, alloc_end = 0x92000 (> end), wrap_end = 0x14000.
     * LS ring record at r[12] = 0xAA00 holds stale pre-wrap cachedFree = 0x10000 at +24. */
    const uint32_t start = 0x10000u;
    const uint32_t end   = 0x90000u;
    const uint32_t cur   = 0x8E000u;
    const uint32_t size  = 0x04000u;
    const uint32_t ring_ls = 0xAA00u;
    const uint32_t lbl_ea  = 0x98100u;

    ctx->gpr[12] = spu_make_preferred_u32(ring_ls);
    ctx->gpr[13] = spu_make_preferred_u32(cur);
    ctx->gpr[10] = spu_make_preferred_u32(cur + size);
    ctx->gpr[15] = spu_make_preferred_u32(start);
    ctx->gpr[16] = spu_make_preferred_u32(end);
    ctx->gpr[19] = spu_make_preferred_u32(start + size); /* wrap_end = 0x14000 */
    ctx->gpr[24] = spu_make_preferred_u32(lbl_ea);
    ctx->gpr[90] = spu_make_preferred_u32(0xFFFF0000u);  /* PUTLLUC compare-mask caller */

    /* 1. RSX finished Shadow pass and advanced label 0x810 to 0x40000 (> wrap_end 0x14000),
     *    while Z-Prepass + Color-Pass AC vertices/indices in [0x40000, 0x8E000) remain LIVE!
     *    Even when RSX is parked on our hole, edge_ring_wait_impl MUST NOT force r7 = cur
     *    or r17 = 0; it must return with r17 = 1 so 0x08244 reloads real label 0x40000! */
    put_be32(ctx->ls + ring_ls + 24u, start);
    put_be32(s_fake_vm + lbl_ea, 0x40000u);
    ctx->gpr[7]  = spu_make_preferred_u32(start);
    ctx->gpr[17] = spu_make_preferred_u32(0u);
    s_rsx_parked = 1;
    assert(acv_hook_edge_ring_wait_a(ctx) == 1);
    assert(ctx->gpr[17]._u32[0] == 1u);
    assert(ctx->gpr[7]._u32[0] == start); /* untouched; 0x08244 reloads 0x40000 */

    /* 2. Not parked and label still at 0x12000 (<= wrap_end 0x14000): yields cleanly
     *    without corrupting r7 or [r12 + 24]. */
    put_be32(s_fake_vm + lbl_ea, 0x12000u);
    ctx->gpr[17] = spu_make_preferred_u32(1u);
    s_rsx_parked = 0;
    assert(acv_hook_edge_ring_wait_a(ctx) == 1);
    assert(ctx->gpr[17]._u32[0] == 1u);
    assert(get_be32(ctx->ls + ring_ls + 24u) == start);

    /* 3. Emergency deadlock breaker (s_rsx_parked == 1 AND label still at 0x12000 <= 0x14000):
     *    MUST advance ONLY to min_free = wrap_end + 1 (0x14001), NEVER to cur (0x8E000), AND
     *    MUST update [r12 + 24] (cachedFree in LS) so 0x0A088 PUTLLUC never commits an
     *    inverted cachedFree (0x10000) < new currentEa (0x14000)! */
    s_rsx_parked = 1;
    assert(acv_hook_edge_ring_wait_a(ctx) == 1);
    assert(ctx->gpr[17]._u32[0] == 0u);
    assert(ctx->gpr[7]._u32[0] == 0x14001u);
    assert(get_be32(ctx->ls + ring_ls + 24u) == 0x14001u);

    s_rsx_parked = 0;
    free(ctx);
    printf("  [PASS] test_edge_ring_wait_issue21\n");
}

int main(void)
{
    printf("Running ACV SPU & EdgeGeometry hook unit tests...\n");
    test_edge_norm();
    test_edge_xform();
    test_edge_skin();
    test_edge_skin_single_uniform_and_mixed();
    test_edge_cull();
    test_edge_decomp_v();
    test_edge_offset_idx();
    test_edge_spu_semantics_and_edges();
    test_spu_get_and_jq_backoff();
    test_spu_ring_post_and_loop();
    test_spu1_flush_hooks();
    test_edge_ring_wait_issue21();
    test_fmod_spu_hooks();
    printf("ALL ACV HOOK TESTS PASSED!\n");
    return 0;
}
