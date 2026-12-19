/* Unit test for Wave 7 RSX state & clear-rect handling:
 *   1. NV4097_SET_SCISSOR_HORIZONTAL/VERTICAL (0x08C0/0x08C4)
 *   2. NV4097_SET_CLEAR_RECT_HORIZONTAL/VERTICAL (0x1D98/0x1D9C) inclusive bounds
 *   3. NV4097_SET_POLY_OFFSET_FILL_ENABLE / SCALE_FACTOR / BIAS (0x0A68/0x0A78/0x0A7C)
 *   4. 4-cascade 1280x1280 shadow atlas quadrant clear intersection & host scaling
 *      across RSX_SHADOW_SCALE host targets (1024, 1280, 2048, 2560, 4096). */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rsx_commands.h"

/* Minimal runtime stubs required by rsx_commands.c when linked standalone.
 * ps3_env_gen is already provided by ps3_knob.h (weak/selectany) via rsx_commands.c. */
void (*volatile g_rsx_trace_mark)(const char* name, u32 a, u32 b) = NULL;
void vm_write32(uint32_t a, uint32_t v) { (void)a; (void)v; }
uint64_t ps3_ms(void) { return 0; }
uint32_t ppu_hle_inject_base(uint32_t v) { return v; }

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    int32_t left, top, right, bottom;
} TestRect;

typedef struct {
    u32 sc_x, sc_y, sc_w, sc_h;
    u8  sc_set;
} ClearRec;

/* Mirrors rsx_record_clear_scissor + rsx_clear_rect_for_surface in rsx_d3d12_backend.c. */
static void record_clear_scissor(ClearRec* dr, const rsx_state* st)
{
    memset(dr, 0, sizeof(*dr));
    if (!st) return;
    if (st->scissor_w == 0 || st->scissor_h == 0 ||
        st->clear_rect_w == 0 || st->clear_rect_h == 0) {
        dr->sc_set = 1u;
        return;
    }
    const u32 x0  = st->scissor_x > st->clear_rect_x ? st->scissor_x : st->clear_rect_x;
    const u32 y0  = st->scissor_y > st->clear_rect_y ? st->scissor_y : st->clear_rect_y;
    const u32 sx1 = st->scissor_x + st->scissor_w;
    const u32 cx1 = st->clear_rect_x + st->clear_rect_w;
    const u32 x1  = sx1 < cx1 ? sx1 : cx1;
    const u32 sy1 = st->scissor_y + st->scissor_h;
    const u32 cy1 = st->clear_rect_y + st->clear_rect_h;
    const u32 y1  = sy1 < cy1 ? sy1 : cy1;
    dr->sc_x = x0;
    dr->sc_y = y0;
    dr->sc_w = (x1 > x0) ? (x1 - x0) : 0u;
    dr->sc_h = (y1 > y0) ? (y1 - y0) : 0u;
    dr->sc_set = 1u;
}

static int clear_rect_for_surface(const ClearRec* dr,
                                  u32 gw, u32 gh, u32 hw, u32 hh,
                                  TestRect* out)
{
    if (!dr->sc_set) return 0;
    if (dr->sc_w == 0 || dr->sc_h == 0 || gw == 0 || gh == 0 || hw == 0 || hh == 0)
        return -1;
    if (dr->sc_x >= gw || dr->sc_y >= gh) return -1;
    u32 gx0 = dr->sc_x;
    u32 gy0 = dr->sc_y;
    u32 gx1 = dr->sc_x + dr->sc_w;
    u32 gy1 = dr->sc_y + dr->sc_h;
    if (gx1 > gw) gx1 = gw;
    if (gy1 > gh) gy1 = gh;
    if (gx1 <= gx0 || gy1 <= gy0) return -1;
    if (gx0 == 0 && gy0 == 0 && gx1 == gw && gy1 == gh) return 0;

    int32_t l, t, r, b;
    if (hw == gw && hh == gh) {
        l = (int32_t)gx0; t = (int32_t)gy0;
        r = (int32_t)gx1; b = (int32_t)gy1;
    } else {
        const float sx = (float)hw / (float)gw;
        const float sy = (float)hh / (float)gh;
        l = (int32_t)lroundf((float)gx0 * sx);
        t = (int32_t)lroundf((float)gy0 * sy);
        r = (int32_t)lroundf((float)gx1 * sx);
        b = (int32_t)lroundf((float)gy1 * sy);
    }
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > (int32_t)hw) r = (int32_t)hw;
    if (b > (int32_t)hh) b = (int32_t)hh;
    if (r <= l || b <= t) return -1;
    if (l == 0 && t == 0 && r == (int32_t)hw && b == (int32_t)hh) return 0;
    out->left = l; out->top = t; out->right = r; out->bottom = b;
    return 1;
}

static u32 f32_bits(float v)
{
    u32 u = 0;
    memcpy(&u, &v, sizeof(u));
    return u;
}

typedef struct {
    int calls;
    u32 last_flags;
    float last_depth;
    u8 last_stencil;
    ClearRec last_rec;
    const rsx_state* st;
} MockClearCtx;

static void mock_clear_cb(void* ud, u32 flags, u32 color, float depth, u8 stencil)
{
    (void)color;
    MockClearCtx* c = (MockClearCtx*)ud;
    c->calls++;
    c->last_flags = flags;
    c->last_depth = depth;
    c->last_stencil = stencil;
    record_clear_scissor(&c->last_rec, c->st);
}

static void test_rsx_commands_clear_rect_and_poly_offset(void)
{
    rsx_state st;
    rsx_state_init(&st);

    /* Defaults: full 4096x4096 scissor and clear rect, polygon offset disabled. */
    CHECK(st.scissor_x == 0 && st.scissor_y == 0);
    CHECK(st.scissor_w == 4096 && st.scissor_h == 4096);
    CHECK(st.clear_rect_x == 0 && st.clear_rect_y == 0);
    CHECK(st.clear_rect_w == 4096 && st.clear_rect_h == 4096);
    CHECK(st.poly_offset_fill_enable == 0);
    CHECK(st.poly_offset_scale == 0.0f && st.poly_offset_bias == 0.0f);

    /* NV4097_SET_CLEAR_RECT_HORIZONTAL/VERTICAL use inclusive [min, max] coordinates. */
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_HORIZONTAL, (639u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_VERTICAL,   (1279u << 16) | 640u) == 0);
    CHECK(st.clear_rect_x == 0u && st.clear_rect_w == 640u);
    CHECK(st.clear_rect_y == 640u && st.clear_rect_h == 640u);

    /* Inverted clear_rect (max < min) collapses to empty width/height. */
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_HORIZONTAL, (10u << 16) | 20u) == 0);
    CHECK(st.clear_rect_x == 20u && st.clear_rect_w == 0u);

    /* Restore full clear_rect. */
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_HORIZONTAL, (4095u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_VERTICAL,   (4095u << 16) | 0u) == 0);
    CHECK(st.clear_rect_w == 4096u && st.clear_rect_h == 4096u);

    /* Polygon offset registers preserve IEEE-754 float values and enable flag. */
    CHECK(rsx_process_method(&st, NV4097_SET_POLY_OFFSET_FILL_ENABLE, 1u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_POLYGON_OFFSET_SCALE_FACTOR, f32_bits(-1.5f)) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_POLYGON_OFFSET_BIAS, f32_bits(2.25f)) == 0);
    CHECK(st.poly_offset_fill_enable == 1u);
    CHECK(st.poly_offset_scale == -1.5f);
    CHECK(st.poly_offset_bias == 2.25f);
    CHECK(rsx_process_method(&st, NV4097_SET_POLY_OFFSET_FILL_ENABLE, 0u) == 0);
    CHECK(st.poly_offset_fill_enable == 0u);
}

static void test_four_cascade_shadow_atlas_clears(void)
{
    rsx_state st;
    rsx_state_init(&st);

    MockClearCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.st = &st;

    rsx_backend bk;
    memset(&bk, 0, sizeof(bk));
    bk.userdata = &ctx;
    bk.clear = mock_clear_cb;
    rsx_set_backend(&bk);

    static const u32 quads[4][4] = {
        {   0u,   0u, 640u, 640u },
        { 640u,   0u, 640u, 640u },
        {   0u, 640u, 640u, 640u },
        { 640u, 640u, 640u, 640u },
    };
    static const u32 host_dims[] = { 1024u, 1280u, 2048u, 2560u, 4096u };

    CHECK(rsx_process_method(&st, NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00u) == 0);

    for (int q = 0; q < 4; q++) {
        const u32 x = quads[q][0], y = quads[q][1], w = quads[q][2], h = quads[q][3];
        CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_HORIZONTAL, (w << 16) | x) == 0);
        CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_VERTICAL,   (h << 16) | y) == 0);
        CHECK(rsx_process_method(&st, NV4097_CLEAR_SURFACE, 0x1u) == 0);
        CHECK(ctx.calls == q + 1);
        CHECK(ctx.last_flags == 0x1u);
        CHECK(ctx.last_rec.sc_set == 1u);
        CHECK(ctx.last_rec.sc_x == x && ctx.last_rec.sc_y == y);
        CHECK(ctx.last_rec.sc_w == w && ctx.last_rec.sc_h == h);

        for (size_t di = 0; di < sizeof(host_dims) / sizeof(host_dims[0]); di++) {
            const u32 hd = host_dims[di];
            const int32_t half = (int32_t)(hd / 2u);
            TestRect r = {0, 0, 0, 0};
            const int rc = clear_rect_for_surface(&ctx.last_rec, 1280u, 1280u, hd, hd, &r);
            CHECK(rc == 1);
            CHECK(r.left   == (x ? half : 0));
            CHECK(r.right  == (x ? (int32_t)hd : half));
            CHECK(r.top    == (y ? half : 0));
            CHECK(r.bottom == (y ? (int32_t)hd : half));
        }
    }

    /* Full-surface scissor returns 0 (fast path -> NULL rects). */
    CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_HORIZONTAL, (4096u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_VERTICAL,   (4096u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_CLEAR_SURFACE, 0xF3u) == 0);
    TestRect full_r = {0, 0, 0, 0};
    CHECK(clear_rect_for_surface(&ctx.last_rec, 1280u, 720u, 1920u, 1080u, &full_r) == 0);

    /* Disjoint scissor & clear_rect returns -1 (skip clear). */
    CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_HORIZONTAL, (100u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_HORIZONTAL, (300u << 16) | 200u) == 0);
    CHECK(rsx_process_method(&st, NV4097_CLEAR_SURFACE, 0x1u) == 0);
    CHECK(clear_rect_for_surface(&ctx.last_rec, 1280u, 1280u, 2560u, 2560u, &full_r) == -1);

    /* Scissor completely outside surface bounds returns -1. */
    CHECK(rsx_process_method(&st, NV4097_SET_CLEAR_RECT_HORIZONTAL, (4095u << 16) | 0u) == 0);
    CHECK(rsx_process_method(&st, NV4097_SET_SCISSOR_HORIZONTAL, (200u << 16) | 1280u) == 0);
    CHECK(rsx_process_method(&st, NV4097_CLEAR_SURFACE, 0x1u) == 0);
    CHECK(clear_rect_for_surface(&ctx.last_rec, 1280u, 1280u, 2560u, 2560u, &full_r) == -1);

    rsx_set_backend(NULL);
}

int main(void)
{
    test_rsx_commands_clear_rect_and_poly_offset();
    test_four_cascade_shadow_atlas_clears();
    printf("PASS: test_rsx_clear_rect (NV4097 clear_rect, poly_offset, 4-cascade shadow atlas)\n");
    return 0;
}
