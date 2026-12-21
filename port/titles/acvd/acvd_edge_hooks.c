/*
 * Armored Core V (BLUS30516 01.03) - native SSE hooks for Sony Edge Geometry
 * SPU JobQueue hot functions (jq_edgegeom_a @ LS 0x07C00, jq_edgegeom_b @ LS 0x34380).
 *
 * Wired via spu_lifter.py --native-hook:
 *   jq_edgegeom_a: 0x08760=acv_hook_edge_norm_a, 0x0C1E0=acv_hook_edge_xform_a,
 *                  0x0C5C0=acv_hook_edge_cull_a, 0x0EF88=acv_hook_edge_decomp_v_a,
 *                  0x0FC60=acv_hook_edge_skin_a
 *   jq_edgegeom_b: 0x34EE0=acv_hook_edge_norm_b, 0x38960=acv_hook_edge_xform_b,
 *                  0x38D40=acv_hook_edge_cull_b, 0x3B708=acv_hook_edge_decomp_v_b,
 *                  0x3C3E0=acv_hook_edge_skin_b
 *
 * Live knobs:
 *   ACV_EDGE_NORM=0|1|2   (default 1) normalize uniform table (0x8760 / 0x34EE0); 2 self-checks vs lifted
 *   ACV_EDGE_XFORM=0|1|2  (default 1) transform + frustum clip flags (0xC1E0 / 0x38960); 2 self-checks vs lifted
 *   ACV_EDGE_DECOMP=0|1|2 (default 1) 0xFE vertex+skin decompression (0xEF88 / 0x3B708); 2 self-checks vs lifted
 *   ACV_EDGE_SKIN=0|1|2   (default 1) vertex skinning (0xFC60 / 0x3C3E0); 2 self-checks vs lifted
 *   ACV_EDGE_CULL=0|1|2   (default 1) triangle culling (0xC5C0 / 0x38D40); 2 self-checks vs lifted
 *   ACV_EDGE_EVERY=<n>    (default 128) self-check cadence when =2
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"
#ifdef PS3_GAME_FREESTANDING
void* acv_host_malloc(size_t sz);
#define ACV_EDGE_MALLOC(sz) acv_host_malloc(sz)
static inline float acv_fmaxf(float a, float b) { return a > b ? a : b; }
#else
#define ACV_EDGE_MALLOC(sz) malloc(sz)
static inline float acv_fmaxf(float a, float b) { return fmaxf(a, b); }
#endif
#if defined(__SSE4_1__) || defined(__x86_64__) || defined(_M_X64)
#if defined(__FMA__)
#include <immintrin.h>
#else
#include <smmintrin.h>
#endif
#define ACV_EDGE_SSE 1
#endif

extern void jq_edgegeom_a_spu_func_00008760(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_00034E60(spu_context* ctx);
extern void jq_edgegeom_a_spu_func_0000C1E0(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_000388E0(spu_context* ctx);

/* Thread-local knob cache: 4 EdgeGeometry SPURS workers invoke these hooks concurrently. */
#define ACV_EDGE_TLS_KNOB(env_name, def_val) do {                                   \
    static SPU_THREAD_LOCAL int t_val = (def_val);                                  \
    static SPU_THREAD_LOCAL unsigned t_gen = 0u;                                    \
    const unsigned now = __atomic_load_n(&ps3_env_gen, __ATOMIC_RELAXED);           \
    if (__builtin_expect(t_gen != now, 0)) {                                        \
        t_val = ps3_env_int((env_name), (def_val));                                 \
        t_gen = now;                                                                \
    }                                                                               \
    return t_val;                                                                   \
} while (0)

static int acv_edge_norm_mode(void)
{
    ACV_EDGE_TLS_KNOB("ACV_EDGE_NORM", 1);
}

static int acv_edge_xform_mode(void)
{
    ACV_EDGE_TLS_KNOB("ACV_EDGE_XFORM", 1);
}

static unsigned acv_edge_every(void)
{
    static SPU_THREAD_LOCAL int t_val = 128;
    static SPU_THREAD_LOCAL unsigned t_gen = 0u;
    const unsigned now = __atomic_load_n(&ps3_env_gen, __ATOMIC_RELAXED);
    if (__builtin_expect(t_gen != now, 0)) {
        t_val = ps3_env_int("ACV_EDGE_EVERY", 128);
        t_gen = now;
    }
    return t_val > 0 ? (unsigned)t_val : 1u;
}

static inline uint32_t eg_be32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return SPU_BSWAP32(v);
}

static inline uint16_t eg_be16(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline float eg_bef32(const uint8_t* p)
{
    uint32_t u = eg_be32(p);
    float f;
    memcpy(&f, &u, 4);
    return f;
}

static inline void eg_put_be32(uint8_t* p, uint32_t v)
{
    v = SPU_BSWAP32(v);
    memcpy(p, &v, 4);
}

static inline void eg_put_be16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

#if !defined(ACV_EDGE_SSE)
static inline void eg_put_bef32(uint8_t* p, float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    if ((u & 0x7F800000u) == 0u) u = 0u; /* SPU xfloat: flush denormals & -0.0 to +0.0 */
    eg_put_be32(p, u);
}
#endif

#if defined(__GNUC__) || defined(__clang__)
#define EG_INLINE static inline __attribute__((always_inline))
#elif defined(_MSC_VER)
#define EG_INLINE static __forceinline
#else
#define EG_INLINE static inline
#endif

#if defined(ACV_EDGE_SSE)
EG_INLINE __m128 eg_fmadd_ps(__m128 a, __m128 b, __m128 c)
{
#if defined(__FMA__)
    return _mm_fmadd_ps(a, b, c);
#else
    float fa[4], fb[4], fc[4], r[4];
    _mm_storeu_ps(fa, a);
    _mm_storeu_ps(fb, b);
    _mm_storeu_ps(fc, c);
    for (int i = 0; i < 4; i++) r[i] = fmaf(fa[i], fb[i], fc[i]);
    return _mm_loadu_ps(r);
#endif
}

EG_INLINE __m128 eg_fmsub_ps(__m128 a, __m128 b, __m128 c)
{
#if defined(__FMA__)
    return _mm_fmsub_ps(a, b, c);
#else
    float fa[4], fb[4], fc[4], r[4];
    _mm_storeu_ps(fa, a);
    _mm_storeu_ps(fb, b);
    _mm_storeu_ps(fc, c);
    for (int i = 0; i < 4; i++) r[i] = fmaf(fa[i], fb[i], -fc[i]);
    return _mm_loadu_ps(r);
#endif
}

EG_INLINE __m128 eg_fnmadd_ps(__m128 a, __m128 b, __m128 c)
{
#if defined(__FMA__)
    return _mm_fnmadd_ps(a, b, c);
#else
    return _mm_sub_ps(c, _mm_mul_ps(a, b));
#endif
}

EG_INLINE __m128i eg_exp255_mask(__m128 v)
{
    const __m128i exp_m = _mm_set1_epi32(0x7F800000);
    return _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(v), exp_m), exp_m);
}

EG_INLINE u128 eg_m128_to_u128(__m128 v)
{
    u128 r;
    _mm_storeu_ps(r._f32, v);
    return r;
}

EG_INLINE __m128 eg_u128_to_m128(u128 v)
{
    return _mm_loadu_ps(v._f32);
}

EG_INLINE u128 eg_u128_splat_f32(float f)
{
    u128 r;
    r._f32[0] = r._f32[1] = r._f32[2] = r._f32[3] = f;
    return r;
}

EG_INLINE __m128 eg_load_be_daz_ps(const uint8_t* p)
{
    const __m128i bswap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m128i exp_m = _mm_set1_epi32(0x7F800000);
    const __m128i zero  = _mm_setzero_si128();
    __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p), bswap);
    v = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(v, exp_m), zero), v);
    return _mm_castsi128_ps(v);
}

EG_INLINE void eg_store_be_ps(uint8_t* p, __m128 v)
{
    const __m128i bswap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m128i exp_m = _mm_set1_epi32(0x7F800000);
    const __m128i zero  = _mm_setzero_si128();
    /* Flush denormals and -0.0 to +0.0 (exact SPU xfloat semantics, even without MXCSR FTZ). */
    __m128i iv = _mm_castps_si128(v);
    __m128i nz = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(iv, exp_m), zero), iv);
    _mm_storeu_si128((__m128i*)p, _mm_shuffle_epi8(nz, bswap));
}

EG_INLINE void eg_store_be_si128(uint8_t* p, __m128i v)
{
    const __m128i bswap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    _mm_storeu_si128((__m128i*)p, _mm_shuffle_epi8(v, bswap));
}

EG_INLINE __m128i eg_cflts_sat_ps(__m128 v)
{
    /* Exact match to SPU cflts(..., 173): truncate toward zero with signed 32-bit saturation. */
    const __m128 vmax = _mm_set1_ps(2147483648.0f);
    __m128i r = _mm_cvttps_epi32(v);
    __m128i hi = _mm_castps_si128(_mm_cmpnlt_ps(v, vmax)); /* v >= 2^31 or NaN */
    return _mm_blendv_epi8(r, _mm_set1_epi32(0x7FFFFFFF), hi);
}
#endif

static inline int eg_f32_is_exp255(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return (u & 0x7F800000u) == 0x7F800000u;
}

static SPU_THREAD_LOCAL int t_edge_checking = 0;
static SPU_THREAD_LOCAL spu_context* t_edge_shadow = NULL;

static spu_context* eg_get_shadow(const spu_context* src)
{
    if (!t_edge_shadow) {
        t_edge_shadow = (spu_context*)ACV_EDGE_MALLOC(sizeof(spu_context));
        if (!t_edge_shadow) return NULL;
    }
    memcpy(t_edge_shadow, src, sizeof(spu_context));
    t_edge_shadow->ls = t_edge_shadow->ls_store;
    if (src->ls != src->ls_store)
        memcpy(t_edge_shadow->ls_store, src->ls, SPU_LS_SIZE);
    t_edge_shadow->host_depth = 1;
    t_edge_shadow->drain_ret_pc = 0;
    return t_edge_shadow;
}

/* ===========================================================================
 * 1. edgeGeomNormalizeUniformTable (0x08760 / 0x34EE0)
 *
 * Signature: void normalize(r3 = float4* table_ls, r4 = uint32_t count)
 * Normalizes xyz of n = (count + 7) & ~7 float4 elements in place, preserving w.
 * ===========================================================================*/
static SPU_THREAD_LOCAL unsigned long long t_norm_cnt, t_norm_chk, t_norm_bad;
static SPU_THREAD_LOCAL float t_norm_maxerr;

static void eg_normalize_table_raw(uint8_t* p, uint32_t n)
{
#if defined(ACV_EDGE_SSE)
    const __m128 zero = _mm_setzero_ps();
    const __m128 one  = _mm_set1_ps(1.0f);
    const __m128 half = _mm_set1_ps(0.5f);
    const __m128 three = _mm_set1_ps(3.0f);
    for (uint32_t i = 0; i < n; i += 4u) {
        uint8_t* q = p + i * 16u;
        __m128 v0 = eg_load_be_daz_ps(q + 0);
        __m128 v1 = eg_load_be_daz_ps(q + 16);
        __m128 v2 = eg_load_be_daz_ps(q + 32);
        __m128 v3 = eg_load_be_daz_ps(q + 48);
        __m128 x = v0, y = v1, z = v2, w = v3;
        _MM_TRANSPOSE4_PS(x, y, z, w);
        __m128 d2 = eg_fmadd_ps(z, z, eg_fmadd_ps(y, y, _mm_mul_ps(x, x)));
        /* If any of x,y,z has exp==255 (Inf/NaN), d2 = x^2+y^2+z^2 also has exp==255. */
        if (__builtin_expect(_mm_movemask_epi8(eg_exp255_mask(d2)) != 0, 0)) {
            /* Cold path: SPU extended-exponent (exp == 255) input or d2 >= FLT_MAX.
             * Match 0x8760 exact SPU arithmetic (spu_fm/fma/frsqest/fi) so extended lanes
             * never turn into IEEE Inf/NaN. */
            u128 ux = eg_m128_to_u128(x), uy = eg_m128_to_u128(y), uz = eg_m128_to_u128(z);
            u128 ud2 = spu_fma(uz, uz, spu_fma(uy, uy, spu_fm(ux, ux)));
            u128 uinv = spu_fi(ud2, spu_frsqest(ud2));
            uinv = spu_fm(spu_fm(uinv, eg_u128_splat_f32(0.5f)),
                          spu_fnms(spu_fm(ud2, uinv), uinv, eg_u128_splat_f32(3.0f)));
            for (int k = 0; k < 4; k++) {
                if ((ud2._u32[k] & 0x7F800000u) == 0u) uinv._u32[k] = 0u;
            }
            x = eg_u128_to_m128(spu_fm(ux, uinv));
            y = eg_u128_to_m128(spu_fm(uy, uinv));
            z = eg_u128_to_m128(spu_fm(uz, uinv));
        } else {
            /* Fast path: all inputs and d2 are standard finite IEEE floats (< FLT_MAX). */
            __m128 valid = _mm_cmpgt_ps(d2, zero);
            __m128 safe_d2 = _mm_or_ps(_mm_and_ps(valid, d2), _mm_andnot_ps(valid, one));
            __m128 inv = _mm_rsqrt_ps(safe_d2);
            /* One Newton-Raphson step: inv = inv * 0.5 * (3 - (d2 * inv) * inv).
             * Grouping (d2 * inv) * inv avoids FTZ underflow of inv*inv when d2 > 8.5e37. */
            inv = _mm_mul_ps(_mm_mul_ps(inv, half), eg_fnmadd_ps(_mm_mul_ps(safe_d2, inv), inv, three));
            inv = _mm_and_ps(inv, valid);
            x = _mm_mul_ps(x, inv);
            y = _mm_mul_ps(y, inv);
            z = _mm_mul_ps(z, inv);
        }
        /* w was already DAZ-flushed by eg_load_be_daz_ps and will be FTZ-flushed on store. */
        _MM_TRANSPOSE4_PS(x, y, z, w);
        eg_store_be_ps(q + 0, x);
        eg_store_be_ps(q + 16, y);
        eg_store_be_ps(q + 32, z);
        eg_store_be_ps(q + 48, w);
    }
#else
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* q = p + i * 16u;
        float x = eg_bef32(q + 0), y = eg_bef32(q + 4), z = eg_bef32(q + 8), w = eg_bef32(q + 12);
        float d2 = x * x + y * y + z * z;
        float inv = (d2 > 0.0f && d2 < 3.402823466e+38f) ? (1.0f / sqrtf(d2)) : 0.0f;
        eg_put_bef32(q + 0, inv != 0.0f ? x * inv : 0.0f);
        eg_put_bef32(q + 4, inv != 0.0f ? y * inv : 0.0f);
        eg_put_bef32(q + 8, inv != 0.0f ? z * inv : 0.0f);
        eg_put_bef32(q + 12, w);
    }
#endif
}

static int edge_norm_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_norm_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t table_ls = ctx->gpr[3]._u32[0];
    const uint32_t count = ctx->gpr[4]._u32[0];
    if (count == 0u || count > 16384u || (table_ls & 15u) != 0u) return 0;
    const uint32_t n = (count + 7u) & ~7u;
    if (table_ls >= SPU_LS_SIZE || n * 16u > SPU_LS_SIZE - table_ls) return 0;

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_norm_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    eg_normalize_table_raw(ctx->ls + table_ls, n);

    if (__builtin_expect(do_check, 0)) {
        t_edge_checking = 1;
        lifted_fn(shadow);
        t_edge_checking = 0;
        float worst = 0.0f;
        int bad = 0;
        for (uint32_t i = 0; i < count * 4u; i++) {
            float got = eg_bef32(ctx->ls + table_ls + i * 4u);
            float ref = eg_bef32(shadow->ls + table_ls + i * 4u);
            float diff = fabsf(got - ref);
            if (!(diff <= 2e-3f) && !((i & 3u) != 3u && fabsf(ref) > 1e20f)) {
                bad = 1;
                if (t_norm_bad < 8) {
                    fprintf(stderr, "[acv-edge-norm] MISMATCH elem=%u.%u got=%g ref=%g diff=%g (count=%u n=%u)\n",
                            i >> 2, i & 3u, got, ref, diff, count, n);
                    fflush(stderr);
                }
                break;
            }
            if (diff > worst) worst = diff;
        }
        if (worst > t_norm_maxerr) t_norm_maxerr = worst;
        t_norm_chk++;
        t_norm_bad += (unsigned long long)bad;
        if ((t_norm_chk & (t_norm_chk - 1)) == 0 && t_norm_chk >= 64) {
            fprintf(stderr, "[acv-edge-norm] spu=%u check: %llu compared, %llu mismatches (max_err=%.2e)\n",
                    ctx->spu_id, t_norm_chk, t_norm_bad, t_norm_maxerr);
            fflush(stderr);
        }
    }
    return 1;
}

int acv_hook_edge_norm_a(spu_context* ctx) { return edge_norm_impl(ctx, jq_edgegeom_a_spu_func_00008760); }
int acv_hook_edge_norm_b(spu_context* ctx) { return edge_norm_impl(ctx, jq_edgegeom_b_spu_func_00034E60); }

/* ===========================================================================
 * 2. edgeGeomTransformVertexesForCull (0x0C1E0 / 0x38960)
 *
 * Signature: void transformForCull(r3 = EdgeGeomSpuContext* egCtx)
 * Transforms n4*4 vertices by VP * LocalToWorld, applies viewport scale/offset
 * with Edge's /|w| sign convention, computes 7-bit frustum clip flags, and
 * writes {screenX, screenY, clipFlags, 0} to uniformTables[egCtx[0] & 0xF].
 * ===========================================================================*/
static SPU_THREAD_LOCAL unsigned long long t_xf_cnt, t_xf_chk, t_xf_bad;
static SPU_THREAD_LOCAL float t_xf_maxerr;

static inline int32_t eg_cflts_sat(float v)
{
    /* Match SPU cflts(..., 173): truncate toward zero with signed 32-bit saturation. */
    if (!(v < 2147483648.0f)) return 0x7FFFFFFF;
    if (!(v > -2147483648.0f)) return (int32_t)0x80000000u;
    return (int32_t)v;
}

#define EG_SV_CACHE_CAP 2048u
typedef struct {
    float    sx[EG_SV_CACHE_CAP];
    float    sy[EG_SV_CACHE_CAP];
    uint32_t fl[EG_SV_CACHE_CAP];
    int32_t  ix[EG_SV_CACHE_CAP];
    int32_t  iy[EG_SV_CACHE_CAP];
} EgScreenCache;

static int edge_xform_core(spu_context* ctx, uint32_t eg, EgScreenCache* out_sv, uint32_t out_sv_cap, float cull_scale)
{
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x140u) return 0;

    const uint8_t* ls = ctx->ls;
    const uint32_t num_verts = eg_be16(ls + eg + 0x08u);
    if (num_verts == 0u || num_verts > 16384u) return 0;
    const uint32_t n_verts = (num_verts + 3u) & ~3u;
    const uint32_t bytes = n_verts * 16u;

    const uint32_t out_idx = ls[eg + 0x00u] & 0x0Fu;
    const uint32_t out_ls = eg_be32(ls + eg + 0x10u + out_idx * 4u);
    const uint32_t in_ls = eg_be32(ls + eg + 0x5Cu);
    if ((out_ls & 15u) != 0u || (in_ls & 15u) != 0u) return 0;
    if (out_ls >= SPU_LS_SIZE || bytes > SPU_LS_SIZE - out_ls) return 0;
    if (in_ls >= SPU_LS_SIZE || bytes > SPU_LS_SIZE - in_ls) return 0;
    /* Reject partial overlap (in-place out_ls == in_ls is safe because we load 4 verts before storing). */
    if (out_ls != in_ls && out_ls < in_ls + bytes && in_ls < out_ls + bytes) return 0;

    /* Load 3x4 localToWorld (eg+0xA0..0xCF) and 4x4 viewProjection (eg+0xE0..0x11F). */
    float L[3][4], VP[4][4], M[4][4];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            L[r][c] = eg_bef32(ls + eg + 0xA0u + (uint32_t)(r * 16 + c * 4));
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            VP[r][c] = eg_bef32(ls + eg + 0xE0u + (uint32_t)(r * 16 + c * 4));

    /* M = VP * L (with implicit L row 3 = {0, 0, 0, 1}), matching SPU FMA order. */
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            if (eg_f32_is_exp255(VP[r][c])) return 0;
            if (r < 3 && eg_f32_is_exp255(L[r][c])) return 0;
            float acc = (c == 3) ? VP[r][3] : 0.0f;
            acc = fmaf(VP[r][0], L[0][c], acc);
            acc = fmaf(VP[r][1], L[1][c], acc);
            acc = fmaf(VP[r][2], L[2][c], acc);
            if (eg_f32_is_exp255(acc)) return 0;
            M[r][c] = acc;
        }
    }

    /* Viewport bounds from eg+0xD0: {u16 scX, u16 scY, u16 scW, u16 scH, f32 near, f32 far}. */
    const uint16_t scX = eg_be16(ls + eg + 0xD0u);
    const uint16_t scY = eg_be16(ls + eg + 0xD2u);
    const uint16_t scW = eg_be16(ls + eg + 0xD4u);
    const uint16_t scH = eg_be16(ls + eg + 0xD6u);
    const float dNear = eg_bef32(ls + eg + 0xD8u);
    const float dFar  = eg_bef32(ls + eg + 0xDCu);
    const float minX = (float)scX;
    const float minY = (float)scY;
    const float maxX = (float)(uint16_t)(scX + scW);
    const float maxY = (float)(uint16_t)(scY + scH);
    const float minZ = (dNear > dFar) ? dFar : dNear;
    const float maxZ = (dNear > dFar) ? dNear : dFar;

    /* Viewport scale (eg+0x120) and offset (eg+0x130). */
    const float scaleX = eg_bef32(ls + eg + 0x120u);
    const float scaleY = eg_bef32(ls + eg + 0x124u);
    const float scaleZ = eg_bef32(ls + eg + 0x128u);
    const float offX   = eg_bef32(ls + eg + 0x130u);
    const float offY   = eg_bef32(ls + eg + 0x134u);
    const float offZ   = eg_bef32(ls + eg + 0x138u);
    if (eg_f32_is_exp255(dNear) || eg_f32_is_exp255(dFar) ||
        eg_f32_is_exp255(scaleX) || eg_f32_is_exp255(scaleY) || eg_f32_is_exp255(scaleZ) ||
        eg_f32_is_exp255(offX) || eg_f32_is_exp255(offY) || eg_f32_is_exp255(offZ))
        return 0;

    const uint8_t* src = ctx->ls + in_ls;
    uint8_t* dst = ctx->ls + out_ls;

#if defined(ACV_EDGE_SSE)
    const __m128 m00 = _mm_set1_ps(M[0][0]), m01 = _mm_set1_ps(M[0][1]), m02 = _mm_set1_ps(M[0][2]), m03 = _mm_set1_ps(M[0][3]);
    const __m128 m10 = _mm_set1_ps(M[1][0]), m11 = _mm_set1_ps(M[1][1]), m12 = _mm_set1_ps(M[1][2]), m13 = _mm_set1_ps(M[1][3]);
    const __m128 m20 = _mm_set1_ps(M[2][0]), m21 = _mm_set1_ps(M[2][1]), m22 = _mm_set1_ps(M[2][2]), m23 = _mm_set1_ps(M[2][3]);
    const __m128 m30 = _mm_set1_ps(M[3][0]), m31 = _mm_set1_ps(M[3][1]), m32 = _mm_set1_ps(M[3][2]), m33 = _mm_set1_ps(M[3][3]);
    const __m128 v_sx = _mm_set1_ps(scaleX), v_sy = _mm_set1_ps(scaleY), v_sz = _mm_set1_ps(scaleZ);
    const __m128 v_ox = _mm_set1_ps(offX),   v_oy = _mm_set1_ps(offY),   v_oz = _mm_set1_ps(offZ);
    const __m128 v_minX = _mm_set1_ps(minX), v_maxX = _mm_set1_ps(maxX);
    const __m128 v_minY = _mm_set1_ps(minY), v_maxY = _mm_set1_ps(maxY);
    const __m128 v_minZ = _mm_set1_ps(minZ), v_maxZ = _mm_set1_ps(maxZ);
    const __m128 v_zero = _mm_setzero_ps();
    const __m128 v_one  = _mm_set1_ps(1.0f);
    const __m128 v_abs  = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const __m128 v_eps  = _mm_set1_ps(1e-20f);
    const __m128i v_nz  = _mm_set1_epi32((int)0x80000000u);

    /* If transforming in-place (in_ls == out_ls), preflight all inputs, W, and extended-exponent
     * overflows before writing any output so fallback to lifted code is 100% atomic. */
    if (__builtin_expect(in_ls == out_ls, 0)) {
        for (uint32_t i = 0; i < n_verts; i += 4u) {
            const uint8_t* sp = src + i * 16u;
            __m128 vx = eg_load_be_daz_ps(sp + 0);
            __m128 vy = eg_load_be_daz_ps(sp + 16);
            __m128 vz = eg_load_be_daz_ps(sp + 32);
            __m128 vw = eg_load_be_daz_ps(sp + 48);
            _MM_TRANSPOSE4_PS(vx, vy, vz, vw);
            __m128 cx = eg_fmadd_ps(vz, m02, eg_fmadd_ps(vy, m01, eg_fmadd_ps(vx, m00, m03)));
            __m128 cy = eg_fmadd_ps(vz, m12, eg_fmadd_ps(vy, m11, eg_fmadd_ps(vx, m10, m13)));
            __m128 cz = eg_fmadd_ps(vz, m22, eg_fmadd_ps(vy, m21, eg_fmadd_ps(vx, m20, m23)));
            __m128 cw = eg_fmadd_ps(vz, m32, eg_fmadd_ps(vy, m31, eg_fmadd_ps(vx, m30, m33)));
            __m128 abs_cw = _mm_and_ps(cw, v_abs);
            if (_mm_movemask_ps(_mm_cmplt_ps(abs_cw, v_eps)) != 0) return 0;
            __m128 inv_absw = _mm_div_ps(v_one, abs_cw);
            __m128 sx = eg_fmadd_ps(_mm_mul_ps(cx, inv_absw), v_sx, v_ox);
            __m128 sy = eg_fmadd_ps(_mm_mul_ps(cy, inv_absw), v_sy, v_oy);
            __m128 sz = eg_fmadd_ps(_mm_mul_ps(cz, inv_absw), v_sz, v_oz);
            __m128i bad = _mm_or_si128(
                _mm_or_si128(eg_exp255_mask(vx), _mm_or_si128(eg_exp255_mask(vy), eg_exp255_mask(vz))),
                _mm_or_si128(
                    _mm_or_si128(eg_exp255_mask(cx), _mm_or_si128(eg_exp255_mask(cy), _mm_or_si128(eg_exp255_mask(cz), eg_exp255_mask(cw)))),
                    _mm_or_si128(eg_exp255_mask(sx), _mm_or_si128(eg_exp255_mask(sy), eg_exp255_mask(sz)))));
            if (_mm_movemask_epi8(bad) != 0) return 0;
        }
    }

    for (uint32_t i = 0; i < n_verts; i += 4u) {
        const uint8_t* sp = src + i * 16u;
        __m128 vx = eg_load_be_daz_ps(sp + 0);
        __m128 vy = eg_load_be_daz_ps(sp + 16);
        __m128 vz = eg_load_be_daz_ps(sp + 32);
        __m128 vw = eg_load_be_daz_ps(sp + 48);
        _MM_TRANSPOSE4_PS(vx, vy, vz, vw);

        __m128 cx = eg_fmadd_ps(vz, m02, eg_fmadd_ps(vy, m01, eg_fmadd_ps(vx, m00, m03)));
        __m128 cy = eg_fmadd_ps(vz, m12, eg_fmadd_ps(vy, m11, eg_fmadd_ps(vx, m10, m13)));
        __m128 cz = eg_fmadd_ps(vz, m22, eg_fmadd_ps(vy, m21, eg_fmadd_ps(vx, m20, m23)));
        __m128 cw = eg_fmadd_ps(vz, m32, eg_fmadd_ps(vy, m31, eg_fmadd_ps(vx, m30, m33)));

        /* Guard near-zero W (extended-range SPU reciprocal corner case): fall back to lifted. */
        __m128 abs_cw = _mm_and_ps(cw, v_abs);
        if (__builtin_expect(_mm_movemask_ps(_mm_cmplt_ps(abs_cw, v_eps)) != 0, 0)) {
            return 0;
        }
        /* invAbsW = 1 / |cw| (matches (c * (1/cw)) ^ sign(cw) == c / |cw|). */
        __m128 inv_absw = _mm_div_ps(v_one, abs_cw);
        __m128 sx = eg_fmadd_ps(_mm_mul_ps(cx, inv_absw), v_sx, v_ox);
        __m128 sy = eg_fmadd_ps(_mm_mul_ps(cy, inv_absw), v_sy, v_oy);
        __m128 sz = eg_fmadd_ps(_mm_mul_ps(cz, inv_absw), v_sz, v_oz);

        /* Reject SPU extended-exponent (exp == 255) inputs or intermediate/final IEEE overflows. */
        __m128i bad = _mm_or_si128(
            _mm_or_si128(eg_exp255_mask(vx), _mm_or_si128(eg_exp255_mask(vy), eg_exp255_mask(vz))),
            _mm_or_si128(
                _mm_or_si128(eg_exp255_mask(cx), _mm_or_si128(eg_exp255_mask(cy), _mm_or_si128(eg_exp255_mask(cz), eg_exp255_mask(cw)))),
                _mm_or_si128(eg_exp255_mask(sx), _mm_or_si128(eg_exp255_mask(sy), eg_exp255_mask(sz)))));
        if (__builtin_expect(_mm_movemask_epi8(bad) != 0, 0)) {
            return 0;
        }

        /* Flush -0.0 on sx, sy before storing. */
        __m128i isx = _mm_castps_si128(sx);
        __m128i isy = _mm_castps_si128(sy);
        isx = _mm_andnot_si128(_mm_cmpeq_epi32(isx, v_nz), isx);
        isy = _mm_andnot_si128(_mm_cmpeq_epi32(isy, v_nz), isy);

        /* 7-bit frustum clip flags per vertex in pure SIMD (SPU gbh bit order). */
        __m128i flv = _mm_or_si128(
            _mm_or_si128(
                _mm_or_si128(
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(sx, v_maxX)), _mm_set1_epi32(0x80)),
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(v_minX, sx)), _mm_set1_epi32(0x40))),
                _mm_or_si128(
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(sy, v_maxY)), _mm_set1_epi32(0x20)),
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(v_minY, sy)), _mm_set1_epi32(0x10)))),
            _mm_or_si128(
                _mm_or_si128(
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(sz, v_maxZ)), _mm_set1_epi32(0x08)),
                    _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(v_minZ, sz)), _mm_set1_epi32(0x04))),
                _mm_and_si128(_mm_castps_si128(_mm_cmpgt_ps(cw, v_zero)), _mm_set1_epi32(0x02))));

        if (out_sv && i + 4u <= out_sv_cap) {
            const __m128 fsx = _mm_castsi128_ps(isx);
            const __m128 fsy = _mm_castsi128_ps(isy);
            const __m128 v_cs = _mm_set1_ps(cull_scale);
            const __m128 v_half = _mm_set1_ps(0.5f);
            _mm_storeu_ps(&out_sv->sx[i], fsx);
            _mm_storeu_ps(&out_sv->sy[i], fsy);
            _mm_storeu_si128((__m128i*)&out_sv->fl[i], flv);
            _mm_storeu_si128((__m128i*)&out_sv->ix[i], eg_cflts_sat_ps(eg_fmadd_ps(fsx, v_cs, v_half)));
            _mm_storeu_si128((__m128i*)&out_sv->iy[i], eg_cflts_sat_ps(eg_fmadd_ps(fsy, v_cs, v_half)));
        }

        __m128 r0 = _mm_castsi128_ps(isx);
        __m128 r1 = _mm_castsi128_ps(isy);
        __m128 r2 = _mm_castsi128_ps(flv);
        __m128 r3 = v_zero;
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
        uint8_t* dp = dst + i * 16u;
        eg_store_be_si128(dp + 0,  _mm_castps_si128(r0));
        eg_store_be_si128(dp + 16, _mm_castps_si128(r1));
        eg_store_be_si128(dp + 32, _mm_castps_si128(r2));
        eg_store_be_si128(dp + 48, _mm_castps_si128(r3));
    }
#else
    if (in_ls == out_ls) {
        for (uint32_t i = 0; i < n_verts; i++) {
            const uint8_t* sp = src + i * 16u;
            float vx = eg_bef32(sp + 0), vy = eg_bef32(sp + 4), vz = eg_bef32(sp + 8);
            float cw = vx * M[3][0] + vy * M[3][1] + vz * M[3][2] + M[3][3];
            if (fabsf(cw) < 1e-20f) return 0;
        }
    }
    for (uint32_t i = 0; i < n_verts; i++) {
        const uint8_t* sp = src + i * 16u;
        float vx = eg_bef32(sp + 0), vy = eg_bef32(sp + 4), vz = eg_bef32(sp + 8);
        float cx = vx * M[0][0] + vy * M[0][1] + vz * M[0][2] + M[0][3];
        float cy = vx * M[1][0] + vy * M[1][1] + vz * M[1][2] + M[1][3];
        float cz = vx * M[2][0] + vy * M[2][1] + vz * M[2][2] + M[2][3];
        float cw = vx * M[3][0] + vy * M[3][1] + vz * M[3][2] + M[3][3];
        float acw = fabsf(cw);
        if (acw < 1e-20f) return 0;
        float inv = 1.0f / acw;
        float sx = cx * inv * scaleX + offX;
        float sy = cy * inv * scaleY + offY;
        float sz = cz * inv * scaleZ + offZ;
        uint32_t fl =
            ((sx > maxX) ? 0x80u : 0u) |
            ((minX > sx) ? 0x40u : 0u) |
            ((sy > maxY) ? 0x20u : 0u) |
            ((minY > sy) ? 0x10u : 0u) |
            ((sz > maxZ) ? 0x08u : 0u) |
            ((minZ > sz) ? 0x04u : 0u) |
            ((cw > 0.0f) ? 0x02u : 0u);
        uint8_t* dp = dst + i * 16u;
        eg_put_bef32(dp + 0, sx);
        eg_put_bef32(dp + 4, sy);
        eg_put_be32(dp + 8, fl);
        eg_put_be32(dp + 12, 0u);
        if (out_sv && i < out_sv_cap) {
            out_sv->sx[i] = sx;
            out_sv->sy[i] = sy;
            out_sv->fl[i] = fl;
            out_sv->ix[i] = eg_cflts_sat(fmaf(sx, cull_scale, 0.5f));
            out_sv->iy[i] = eg_cflts_sat(fmaf(sy, cull_scale, 0.5f));
        }
    }
#endif
    return 1;
}

static int edge_xform_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_xform_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg = ctx->gpr[3]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x140u) return 0;

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_xf_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    if (!edge_xform_core(ctx, eg, NULL, 0u, 1.0f)) return 0;

    const uint32_t num_verts = eg_be16(ctx->ls + eg + 0x08u);
    const uint32_t out_idx = ctx->ls[eg + 0x00u] & 0x0Fu;
    const uint32_t out_ls = eg_be32(ctx->ls + eg + 0x10u + out_idx * 4u);

    if (__builtin_expect(do_check, 0)) {
        t_edge_checking = 1;
        lifted_fn(shadow);
        t_edge_checking = 0;
        float worst = 0.0f;
        int bad = 0;
        for (uint32_t i = 0; i < num_verts; i++) {
            const uint8_t* gp = ctx->ls + out_ls + i * 16u;
            const uint8_t* rp = shadow->ls + out_ls + i * 16u;
            float gsx = eg_bef32(gp + 0), rsx = eg_bef32(rp + 0);
            float gsy = eg_bef32(gp + 4), rsy = eg_bef32(rp + 4);
            uint32_t gfl = eg_be32(gp + 8), rfl = eg_be32(rp + 8);
            uint32_t gw3 = eg_be32(gp + 12), rw3 = eg_be32(rp + 12);
            float dx = fabsf(gsx - rsx), dy = fabsf(gsy - rsy);
            float scale = acv_fmaxf(1.0f, acv_fmaxf(fabsf(rsx), fabsf(rsy)));
            float err = acv_fmaxf(dx, dy) / scale;
            /* Vertices nearly on the w=0 plane (|screen| > 1e5 px) magnify 1-ULP FMA/non-FMA cw differences. */
            float tol = (scale > 1e5f) ? 2e-3f : 1e-4f;
            if (!(err <= tol) || gfl != rfl || gw3 != rw3) {
                bad = 1;
                if (t_xf_bad < 8) {
                    fprintf(stderr, "[acv-edge-xform] MISMATCH v=%u/%u got=(%g,%g,0x%02X,%u) ref=(%g,%g,0x%02X,%u)\n",
                            i, num_verts, gsx, gsy, gfl, gw3, rsx, rsy, rfl, rw3);
                    fflush(stderr);
                }
                break;
            }
            if (err > worst) worst = err;
        }
        if (worst > t_xf_maxerr) t_xf_maxerr = worst;
        t_xf_chk++;
        t_xf_bad += (unsigned long long)bad;
        if ((t_xf_chk & (t_xf_chk - 1)) == 0 && t_xf_chk >= 64) {
            fprintf(stderr, "[acv-edge-xform] spu=%u check: %llu compared, %llu mismatches (max_rel_err=%.2e)\n",
                    ctx->spu_id, t_xf_chk, t_xf_bad, t_xf_maxerr);
            fflush(stderr);
        }
    }
    return 1;
}

int acv_hook_edge_xform_a(spu_context* ctx) { return edge_xform_impl(ctx, jq_edgegeom_a_spu_func_0000C1E0); }
int acv_hook_edge_xform_b(spu_context* ctx) { return edge_xform_impl(ctx, jq_edgegeom_b_spu_func_000388E0); }

extern void jq_edgegeom_a_spu_func_0000FC60(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_0003C360(spu_context* ctx);
extern void jq_edgegeom_a_spu_func_0000C5C0(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_00038CC0(spu_context* ctx);

static int acv_edge_skin_mode(void) { ACV_EDGE_TLS_KNOB("ACV_EDGE_SKIN", 1); }
static int acv_edge_cull_mode(void) { ACV_EDGE_TLS_KNOB("ACV_EDGE_CULL", 1); }

/* ===========================================================================
 * 3. edgeGeomSkinVertexes (0x0FC60 / 0x3C3E0)
 *
 * Signature: void skinVertexes(r3 = EdgeGeomSpuContext* eg,
 *                              r4 = void* skinMatrices,
 *                              r5 = uint32_t skinMatrixCount)
 * Supports all 6 skinning flavors (1-bone & 4-bone; NO_SCALING, UNIFORM_SCALING,
 * NON_UNIFORM_SCALING) and all 4 matrix formats (3x4/4x4 row-major, 4x4 col-major,
 * pre-swizzled Edge 3x4 diagonal). Uses fused per-vertex skinning with matrices
 * pre-packed in Edge's diagonal layout (3 FMAs per vector, zero LS scratch traffic).
 * ===========================================================================*/
static SPU_THREAD_LOCAL unsigned long long t_skin_cnt, t_skin_chk, t_skin_bad;
static SPU_THREAD_LOCAL float t_skin_maxerr;

static inline int eg_ranges_partial_overlap(uint32_t a, uint32_t b, uint32_t len)
{
    if (!a || !b || a == b) return 0;
    return (a < b + len && b < a + len);
}

static inline int eg_check_tbl_range(uint32_t ptr, uint32_t bytes)
{
    return ((ptr & 15u) == 0u && ptr < SPU_LS_SIZE && bytes <= SPU_LS_SIZE - ptr);
}

#if defined(ACV_EDGE_SSE)
typedef struct {
    __m128 raw0; /* (m00, m11, m22, m03) */
    __m128 raw1; /* (m01, m12, m20, m13) */
    __m128 raw2; /* (m02, m10, m21, m23) */
} EgDiagMatRaw;

typedef struct {
    __m128 m0; /* (m00, m11, m22, 1.0f) */
    __m128 m1; /* (m01, m12, m20, 0.0f) */
    __m128 m2; /* (m02, m10, m21, 0.0f) */
    __m128 t;  /* (m03, m13, m23, 0.0f) */
} EgDiagMat;

EG_INLINE __m128 eg_rot1_xyz(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
EG_INLINE __m128 eg_rot2_xyz(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }

EG_INLINE void eg_raw_to_diag(__m128 raw0, __m128 raw1, __m128 raw2,
                                  __m128* out_m0, __m128* out_m1, __m128* out_m2, __m128* out_t)
{
    const __m128 one  = _mm_set_ss(1.0f);
    const __m128 zero = _mm_setzero_ps();
    /* Extract translations (raw0.w, raw1.w, raw2.w, 0.0f). */
    __m128 t01 = _mm_unpackhi_ps(raw0, raw1);          /* (m22, m20, m03, m13) */
    __m128 t2z = _mm_unpackhi_ps(raw2, zero);          /* (m21, 0,   m23, 0  ) */
    *out_t  = _mm_movehl_ps(t2z, t01);                 /* (m03, m13, m23, 0  ) */
    *out_m0 = _mm_blend_ps(raw0, _mm_shuffle_ps(one, one, 0), 0x8);
    *out_m1 = _mm_blend_ps(raw1, zero, 0x8);
    *out_m2 = _mm_blend_ps(raw2, zero, 0x8);
}

EG_INLINE void eg_diag_cofactor(__m128 m0, __m128 m1, __m128 m2,
                                    __m128* c0, __m128* c1, __m128* c2)
{
    /* Matches loc_00010590 exact cofactor formula (m0.w = 1, m1.w = 0, m2.w = 0 -> c0.w = 1, c1.w = c2.w = 0). */
    __m128 m0_1 = eg_rot1_xyz(m0), m0_2 = eg_rot2_xyz(m0);
    __m128 m1_1 = eg_rot1_xyz(m1), m1_2 = eg_rot2_xyz(m1);
    __m128 m2_1 = eg_rot1_xyz(m2), m2_2 = eg_rot2_xyz(m2);
    *c0 = eg_fmsub_ps(m0_1, m0_2, _mm_mul_ps(m2_2, m1_1));
    *c1 = eg_fmsub_ps(m1_2, m1_1, _mm_mul_ps(m2_1, m0_2));
    *c2 = eg_fmsub_ps(m2_1, m2_2, _mm_mul_ps(m1_2, m0_1));
}

static inline void eg_load_skin_mat_raw(const uint8_t* mp, uint32_t mf, EgDiagMatRaw* out)
{
    if (mf <= 1u) {
        /* 3x4 or 4x4 row-major -> Edge diagonal layout */
        __m128 r0 = eg_load_be_daz_ps(mp + 0);
        __m128 r1 = eg_load_be_daz_ps(mp + 16);
        __m128 r2 = eg_load_be_daz_ps(mp + 32);
        /* raw0 = (r0.x, r1.y, r2.z, r0.w) */
        __m128 m0 = _mm_blend_ps(_mm_blend_ps(r0, r1, 0x2), r2, 0x4);
        /* raw1 = (r0.y, r1.z, r2.x, r1.w) */
        __m128 r0y_r1z = _mm_shuffle_ps(r0, r1, _MM_SHUFFLE(3, 2, 1, 1)); /* (r0.y, r0.y, r1.z, r1.w) */
        __m128 r2x_r1w = _mm_shuffle_ps(r2, r1, _MM_SHUFFLE(3, 3, 0, 0)); /* (r2.x, r2.x, r1.w, r1.w) */
        __m128 m1 = _mm_shuffle_ps(r0y_r1z, r2x_r1w, _MM_SHUFFLE(2, 0, 2, 0)); /* (r0.y, r1.z, r2.x, r1.w) */
        /* raw2 = (r0.z, r1.x, r2.y, r2.w) */
        __m128 r0z_r1x = _mm_shuffle_ps(r0, r1, _MM_SHUFFLE(0, 0, 2, 2)); /* (r0.z, r0.z, r1.x, r1.x) */
        __m128 m2 = _mm_shuffle_ps(r0z_r1x, r2, _MM_SHUFFLE(3, 1, 2, 0)); /* (r0.z, r1.x, r2.y, r2.w) */
        out->raw0 = m0;
        out->raw1 = m1;
        out->raw2 = m2;
    } else if (mf == 2u) {
        /* 4x4 column-major -> Edge diagonal layout */
        __m128 c0 = eg_load_be_daz_ps(mp + 0);
        __m128 c1 = eg_load_be_daz_ps(mp + 16);
        __m128 c2 = eg_load_be_daz_ps(mp + 32);
        __m128 c3 = eg_load_be_daz_ps(mp + 48);
        /* raw0 = (c0.x, c1.y, c2.z, c3.x) */
        __m128 c01 = _mm_blend_ps(c0, c1, 0x2);
        __m128 c23 = _mm_shuffle_ps(c2, c3, _MM_SHUFFLE(0, 0, 2, 2)); /* (c2.z, c2.z, c3.x, c3.x) */
        out->raw0 = _mm_shuffle_ps(c01, c23, _MM_SHUFFLE(2, 0, 1, 0));
        /* raw1 = (c1.x, c2.y, c0.z, c3.y) */
        __m128 c12 = _mm_blend_ps(c1, c2, 0x2);
        __m128 c03 = _mm_shuffle_ps(c0, c3, _MM_SHUFFLE(1, 1, 2, 2)); /* (c0.z, c0.z, c3.y, c3.y) */
        out->raw1 = _mm_shuffle_ps(c12, c03, _MM_SHUFFLE(2, 0, 1, 0));
        /* raw2 = (c2.x, c0.y, c1.z, c3.z) */
        __m128 c20 = _mm_blend_ps(c2, c0, 0x2);
        __m128 c13 = _mm_shuffle_ps(c1, c3, _MM_SHUFFLE(2, 2, 2, 2)); /* (c1.z, c1.z, c3.z, c3.z) */
        out->raw2 = _mm_shuffle_ps(c20, c13, _MM_SHUFFLE(2, 0, 1, 0));
    } else {
        /* mf == 3: already in Edge 3x4 diagonal layout */
        out->raw0 = eg_load_be_daz_ps(mp + 0);
        out->raw1 = eg_load_be_daz_ps(mp + 16);
        out->raw2 = eg_load_be_daz_ps(mp + 32);
    }
}

EG_INLINE __m128 eg_xform_pos(__m128 p, __m128 m0, __m128 m1, __m128 m2, __m128 t)
{
    __m128 p1 = eg_rot1_xyz(p);
    __m128 p2 = eg_rot2_xyz(p);
    return eg_fmadd_ps(p2, m2, eg_fmadd_ps(p1, m1, eg_fmadd_ps(p, m0, t)));
}

EG_INLINE __m128 eg_xform_vec(__m128 v, __m128 m0, __m128 m1, __m128 m2)
{
    __m128 v1 = eg_rot1_xyz(v);
    __m128 v2 = eg_rot2_xyz(v);
    return eg_fmadd_ps(v2, m2, eg_fmadd_ps(v1, m1, _mm_mul_ps(v, m0)));
}

/* Cold SPU-exact helpers for lanes with exp == 255 (extended-range inputs or overflow). */
static __attribute__((noinline)) __m128 eg_xform_pos_spu(__m128 p, __m128 m0, __m128 m1, __m128 m2, __m128 t)
{
    u128 up = eg_m128_to_u128(p);
    u128 up1 = eg_m128_to_u128(eg_rot1_xyz(p));
    u128 up2 = eg_m128_to_u128(eg_rot2_xyz(p));
    u128 um0 = eg_m128_to_u128(m0), um1 = eg_m128_to_u128(m1), um2 = eg_m128_to_u128(m2), ut = eg_m128_to_u128(t);
    return eg_u128_to_m128(spu_fma(up2, um2, spu_fma(up1, um1, spu_fma(up, um0, ut))));
}

static __attribute__((noinline)) __m128 eg_xform_vec_spu(__m128 v, __m128 m0, __m128 m1, __m128 m2)
{
    u128 uv = eg_m128_to_u128(v);
    u128 uv1 = eg_m128_to_u128(eg_rot1_xyz(v));
    u128 uv2 = eg_m128_to_u128(eg_rot2_xyz(v));
    u128 um0 = eg_m128_to_u128(m0), um1 = eg_m128_to_u128(m1), um2 = eg_m128_to_u128(m2);
    return eg_u128_to_m128(spu_fma(uv2, um2, spu_fma(uv1, um1, spu_fm(uv, um0))));
}

EG_INLINE __m128 eg_xform_pos_safe(__m128 p, __m128 m0, __m128 m1, __m128 m2, __m128 t)
{
    __m128 r = eg_xform_pos(p, m0, m1, m2, t);
    __m128i bad = _mm_or_si128(eg_exp255_mask(p), eg_exp255_mask(r));
    if (__builtin_expect(_mm_movemask_epi8(bad) != 0, 0))
        return eg_xform_pos_spu(p, m0, m1, m2, t);
    return r;
}

EG_INLINE __m128 eg_xform_vec_safe(__m128 v, __m128 m0, __m128 m1, __m128 m2)
{
    __m128 r = eg_xform_vec(v, m0, m1, m2);
    __m128i bad = _mm_or_si128(eg_exp255_mask(v), eg_exp255_mask(r));
    if (__builtin_expect(_mm_movemask_epi8(bad) != 0, 0))
        return eg_xform_vec_spu(v, m0, m1, m2);
    return r;
}

static __attribute__((noinline)) __m128 eg_blend_row_spu(__m128 w0, __m128 w1, __m128 w2, __m128 w3,
                                                          __m128 r0, __m128 r1, __m128 r2, __m128 r3)
{
    return eg_u128_to_m128(spu_fma(eg_m128_to_u128(w3), eg_m128_to_u128(r3),
                           spu_fma(eg_m128_to_u128(w2), eg_m128_to_u128(r2),
                           spu_fma(eg_m128_to_u128(w1), eg_m128_to_u128(r1),
                                   spu_fm(eg_m128_to_u128(w0), eg_m128_to_u128(r0))))));
}

static __attribute__((noinline)) void eg_diag_cofactor_spu(__m128 m0, __m128 m1, __m128 m2,
                                                           __m128* c0, __m128* c1, __m128* c2)
{
    u128 m0_1 = eg_m128_to_u128(eg_rot1_xyz(m0)), m0_2 = eg_m128_to_u128(eg_rot2_xyz(m0));
    u128 m1_1 = eg_m128_to_u128(eg_rot1_xyz(m1)), m1_2 = eg_m128_to_u128(eg_rot2_xyz(m1));
    u128 m2_1 = eg_m128_to_u128(eg_rot1_xyz(m2)), m2_2 = eg_m128_to_u128(eg_rot2_xyz(m2));
    *c0 = eg_u128_to_m128(spu_fms(m0_1, m0_2, spu_fm(m2_2, m1_1)));
    *c1 = eg_u128_to_m128(spu_fms(m1_2, m1_1, spu_fm(m2_1, m0_2)));
    *c2 = eg_u128_to_m128(spu_fms(m2_1, m2_2, spu_fm(m1_2, m0_1)));
}

static inline int eg_mat_has_exceptional(const EgDiagMatRaw* r)
{
    const __m128 v_abs = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const __m128 v_lim = _mm_set1_ps(1.0e18f);
    __m128i bad = _mm_or_si128(eg_exp255_mask(r->raw0),
                               _mm_or_si128(eg_exp255_mask(r->raw1), eg_exp255_mask(r->raw2)));
    __m128 big = _mm_or_ps(_mm_cmpgt_ps(_mm_and_ps(r->raw0, v_abs), v_lim),
                           _mm_or_ps(_mm_cmpgt_ps(_mm_and_ps(r->raw1, v_abs), v_lim),
                                     _mm_cmpgt_ps(_mm_and_ps(r->raw2, v_abs), v_lim)));
    return (_mm_movemask_epi8(bad) != 0) || (_mm_movemask_ps(big) != 0);
}
#endif

static void eg_run_shadow_call(spu_context* shadow, void (*lifted_fn)(spu_context*))
{
    void (*saved_tramp)(spu_context*) = g_spu_trampoline_fn;
    g_spu_trampoline_fn = NULL;
    const uint32_t ret_pc = shadow->gpr[0]._u32[0] & SPU_LS_MASK;
    shadow->rejoin_frame = NULL;
    shadow->irq_frame = NULL;
    shadow->int_enable = 0;
    shadow->host_depth = 1;
    t_edge_checking = 1;
    spu_call_invoke(shadow, lifted_fn, ret_pc);
    spu_call_done(shadow, ret_pc, shadow->image_id);
    t_edge_checking = 0;
    g_spu_trampoline_fn = saved_tramp;
}

static int edge_skin_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_skin_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg = ctx->gpr[3]._u32[0];
    const uint32_t mats_ls = ctx->gpr[4]._u32[0];
    const uint32_t mcnt = ctx->gpr[5]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x1A0u) return 0;

    const uint8_t* ls = ctx->ls;
    const uint8_t cfg0 = ls[eg + 0x00u];
    const uint8_t flavor = ls[eg + 0x06u] & 0x0Fu;

    /* Early-out paths identical to 0xFC80..0xFD48 (no freePtr update). */
    if ((cfg0 & 0x10u) != 0u || mcnt == 0u || flavor == 0u) return 1;
    /* Missing EXTRA_UNIFORM_TABLE triggers Edge error print -> fall back to lifted. */
    if ((cfg0 & 0x80u) == 0u) return 0;
    if (flavor > 6u || mcnt > 256u) return 0;

#if !defined(ACV_EDGE_SSE)
    (void)lifted_fn; (void)mats_ls;
    return 0;
#else
    const uint8_t mf = ls[eg + 0x07u];
    const uint32_t num_verts = eg_be16(ls + eg + 0x08u);
    if (num_verts == 0u || num_verts > 16384u) return 0;
    const uint32_t n_verts = (num_verts + 3u) & ~3u;
    const uint32_t bytes = n_verts * 16u;
    const int need_norm = (flavor != 1u && flavor != 4u);
    const uint32_t norm_n = (num_verts + 7u) & ~7u;
    const uint32_t vec_bytes = need_norm ? (norm_n * 16u) : bytes;

    const uint32_t mat_stride = (mf == 0u || mf >= 3u) ? 48u : 64u;
    if ((mats_ls & 15u) != 0u || mats_ls >= SPU_LS_SIZE || mcnt * mat_stride > SPU_LS_SIZE - mats_ls)
        return 0;

    const uint32_t pos_ls  = eg_be32(ls + eg + 0x5Cu);
    const uint32_t idx_ls  = eg_be32(ls + eg + 0x60u);
    const uint32_t wt_ls   = eg_be32(ls + eg + 0x64u);
    const uint32_t norm_ls = idx_ls;                 /* [eg+0x60] (0x7E50) */
    const uint32_t tang_ls = wt_ls;                  /* [eg+0x64] (0x7E70) */
    const uint32_t bino_ls = eg_be32(ls + eg + 0x68u); /* [eg+0x68] (0x7E98) */
    const int is_single = (flavor >= 4u);
    const int is_nonunif = (flavor == 3u || flavor == 6u);

    if (!pos_ls || !eg_check_tbl_range(pos_ls, bytes)) return 0;
    if (!idx_ls || !eg_check_tbl_range(idx_ls, vec_bytes)) return 0;
    if (!is_single && (!wt_ls || !eg_check_tbl_range(wt_ls, vec_bytes))) return 0;
    if (tang_ls && !eg_check_tbl_range(tang_ls, vec_bytes)) return 0;
    if (bino_ls && !eg_check_tbl_range(bino_ls, vec_bytes)) return 0;

    /* Guard against partial or unexpected aliasing across tables. */
    if (pos_ls == idx_ls || pos_ls == wt_ls || pos_ls == bino_ls) return 0;
    if (eg_ranges_partial_overlap(pos_ls, norm_ls, vec_bytes) ||
        eg_ranges_partial_overlap(pos_ls, tang_ls, vec_bytes) ||
        eg_ranges_partial_overlap(pos_ls, bino_ls, vec_bytes) ||
        eg_ranges_partial_overlap(norm_ls, tang_ls, vec_bytes) ||
        eg_ranges_partial_overlap(norm_ls, bino_ls, vec_bytes) ||
        eg_ranges_partial_overlap(tang_ls, bino_ls, vec_bytes))
        return 0;

    /* Preflight all bone indices before mutating LS so out-of-range indices fall back atomically. */
    const uint8_t* idx_p = ls + idx_ls;
    if (is_single) {
        for (uint32_t v = 0; v < n_verts; v++) {
            if (idx_p[v * 16u + 3u] >= mcnt) return 0;
        }
    } else {
        for (uint32_t v = 0; v < n_verts; v++) {
            const uint8_t* q = idx_p + v * 16u;
            if (q[3] >= mcnt || q[7] >= mcnt || q[11] >= mcnt || q[15] >= mcnt) return 0;
        }
    }

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_skin_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    uint8_t* pos_p  = ctx->ls + pos_ls;
    uint8_t* norm_p = norm_ls ? (ctx->ls + norm_ls) : NULL;
    uint8_t* tang_p = tang_ls ? (ctx->ls + tang_ls) : NULL;
    uint8_t* bino_p = bino_ls ? (ctx->ls + bino_ls) : NULL;
    const uint8_t* mat_base = ls + mats_ls;

    if (is_single) {
        EgDiagMat dmat[256];
        EgDiagMat cmat[256];
        for (uint32_t i = 0; i < mcnt; i++) {
            EgDiagMatRaw r;
            eg_load_skin_mat_raw(mat_base + i * mat_stride, mf, &r);
            /* Reject SPU extended-exponent (exp == 255) or huge matrix entries atomically before mutating LS. */
            if (__builtin_expect(eg_mat_has_exceptional(&r), 0)) return 0;
            eg_raw_to_diag(r.raw0, r.raw1, r.raw2, &dmat[i].m0, &dmat[i].m1, &dmat[i].m2, &dmat[i].t);
            if (is_nonunif) {
                eg_diag_cofactor(dmat[i].m0, dmat[i].m1, dmat[i].m2, &cmat[i].m0, &cmat[i].m1, &cmat[i].m2);
            }
        }
        for (uint32_t v = 0; v < n_verts; v++) {
            const uint32_t off = v * 16u;
            const uint32_t bi = idx_p[off + 3u]; /* read bone index BEFORE norm_p[off] overwrite */
            const __m128 m0 = dmat[bi].m0, m1 = dmat[bi].m1, m2 = dmat[bi].m2, mt = dmat[bi].t;

            eg_store_be_ps(pos_p + off, eg_xform_pos_safe(eg_load_be_daz_ps(pos_p + off), m0, m1, m2, mt));
            if (norm_p) {
                __m128 nv = eg_load_be_daz_ps(norm_p + off);
                if (is_nonunif)
                    eg_store_be_ps(norm_p + off, eg_xform_vec_safe(nv, cmat[bi].m0, cmat[bi].m1, cmat[bi].m2));
                else
                    eg_store_be_ps(norm_p + off, eg_xform_vec_safe(nv, m0, m1, m2));
            }
            if (tang_p) {
                eg_store_be_ps(tang_p + off, eg_xform_vec_safe(eg_load_be_daz_ps(tang_p + off), m0, m1, m2));
            }
            if (bino_p) {
                eg_store_be_ps(bino_p + off, eg_xform_vec_safe(eg_load_be_daz_ps(bino_p + off), m0, m1, m2));
            }
        }
    } else {
        EgDiagMatRaw rmat[256];
        for (uint32_t i = 0; i < mcnt; i++) {
            eg_load_skin_mat_raw(mat_base + i * mat_stride, mf, &rmat[i]);
            if (__builtin_expect(eg_mat_has_exceptional(&rmat[i]), 0)) return 0;
        }
        const uint8_t* wt_p = ls + wt_ls;
        for (uint32_t v = 0; v < n_verts; v++) {
            const uint32_t off = v * 16u;
            /* Read indices & weights BEFORE norm_p/tang_p overwrite. */
            const uint32_t i0 = idx_p[off + 3u];
            const uint32_t i1 = idx_p[off + 7u];
            const uint32_t i2 = idx_p[off + 11u];
            const uint32_t i3 = idx_p[off + 15u];
            const __m128 w = eg_load_be_daz_ps(wt_p + off);
            const __m128 w0 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(0, 0, 0, 0));
            const __m128 w1 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(1, 1, 1, 1));
            const __m128 w2 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(2, 2, 2, 2));
            const __m128 w3 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(3, 3, 3, 3));

            __m128 b0 = eg_fmadd_ps(w3, rmat[i3].raw0, eg_fmadd_ps(w2, rmat[i2].raw0, eg_fmadd_ps(w1, rmat[i1].raw0, _mm_mul_ps(w0, rmat[i0].raw0))));
            __m128 b1 = eg_fmadd_ps(w3, rmat[i3].raw1, eg_fmadd_ps(w2, rmat[i2].raw1, eg_fmadd_ps(w1, rmat[i1].raw1, _mm_mul_ps(w0, rmat[i0].raw1))));
            __m128 b2 = eg_fmadd_ps(w3, rmat[i3].raw2, eg_fmadd_ps(w2, rmat[i2].raw2, eg_fmadd_ps(w1, rmat[i1].raw2, _mm_mul_ps(w0, rmat[i0].raw2))));
            __m128i b_bad = _mm_or_si128(eg_exp255_mask(w),
                                         _mm_or_si128(eg_exp255_mask(b0), _mm_or_si128(eg_exp255_mask(b1), eg_exp255_mask(b2))));
            int mat_ext = 0;
            if (__builtin_expect(_mm_movemask_epi8(b_bad) != 0, 0)) {
                b0 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw0, rmat[i1].raw0, rmat[i2].raw0, rmat[i3].raw0);
                b1 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw1, rmat[i1].raw1, rmat[i2].raw1, rmat[i3].raw1);
                b2 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw2, rmat[i1].raw2, rmat[i2].raw2, rmat[i3].raw2);
                mat_ext = 1;
            }

            __m128 m0, m1, m2, mt;
            eg_raw_to_diag(b0, b1, b2, &m0, &m1, &m2, &mt);

            __m128 pv = eg_load_be_daz_ps(pos_p + off);
            eg_store_be_ps(pos_p + off, mat_ext ? eg_xform_pos_spu(pv, m0, m1, m2, mt)
                                                : eg_xform_pos_safe(pv, m0, m1, m2, mt));
            if (norm_p) {
                __m128 nv = eg_load_be_daz_ps(norm_p + off);
                if (is_nonunif) {
                    __m128 c0, c1, c2;
                    if (mat_ext) {
                        eg_diag_cofactor_spu(m0, m1, m2, &c0, &c1, &c2);
                        eg_store_be_ps(norm_p + off, eg_xform_vec_spu(nv, c0, c1, c2));
                    } else {
                        eg_diag_cofactor(m0, m1, m2, &c0, &c1, &c2);
                        __m128i c_bad = _mm_or_si128(eg_exp255_mask(c0), _mm_or_si128(eg_exp255_mask(c1), eg_exp255_mask(c2)));
                        if (__builtin_expect(_mm_movemask_epi8(c_bad) != 0, 0)) {
                            eg_diag_cofactor_spu(m0, m1, m2, &c0, &c1, &c2);
                            eg_store_be_ps(norm_p + off, eg_xform_vec_spu(nv, c0, c1, c2));
                        } else {
                            eg_store_be_ps(norm_p + off, eg_xform_vec_safe(nv, c0, c1, c2));
                        }
                    }
                } else {
                    eg_store_be_ps(norm_p + off, mat_ext ? eg_xform_vec_spu(nv, m0, m1, m2)
                                                         : eg_xform_vec_safe(nv, m0, m1, m2));
                }
            }
            if (tang_p) {
                eg_store_be_ps(tang_p + off, mat_ext ? eg_xform_vec_spu(w, m0, m1, m2)
                                                     : eg_xform_vec_safe(w, m0, m1, m2));
            }
            if (bino_p) {
                __m128 bv = eg_load_be_daz_ps(bino_p + off);
                eg_store_be_ps(bino_p + off, mat_ext ? eg_xform_vec_spu(bv, m0, m1, m2)
                                                     : eg_xform_vec_safe(bv, m0, m1, m2));
            }
        }
    }

    if (need_norm) {
        if (norm_p) eg_normalize_table_raw(norm_p, norm_n);
        if (tang_p) eg_normalize_table_raw(tang_p, norm_n);
        if (bino_p) eg_normalize_table_raw(bino_p, norm_n);
    }

    /* Update freePtr = skinMatrices (0x7D90 @ 0x10CB8). */
    eg_put_be32(ctx->ls + eg + 0x58u, mats_ls);

    if (__builtin_expect(do_check, 0)) {
        eg_run_shadow_call(shadow, lifted_fn);
        float worst = 0.0f;
        int bad = 0;
        const uint32_t got_fp = eg_be32(ctx->ls + eg + 0x58u);
        const uint32_t ref_fp = eg_be32(shadow->ls + eg + 0x58u);
        if (got_fp != ref_fp) {
            bad = 1;
            if (t_skin_bad < 8) {
                fprintf(stderr, "[acv-edge-skin] MISMATCH freePtr got=0x%X ref=0x%X (fl=%u mf=%u nv=%u)\n",
                        got_fp, ref_fp, flavor, mf, num_verts);
                fflush(stderr);
            }
        }
        const uint32_t tbls[4] = { pos_ls, norm_ls, tang_ls, bino_ls };
        const char* names[4] = { "pos", "norm", "tang", "bino" };
        for (int t = 0; t < 4 && !bad; t++) {
            if (!tbls[t]) continue;
            const float tol = (t == 0) ? 2e-4f : 2e-3f;
            for (uint32_t i = 0; i < num_verts * 4u; i++) {
                float got = eg_bef32(ctx->ls + tbls[t] + i * 4u);
                float ref = eg_bef32(shadow->ls + tbls[t] + i * 4u);
                if (t > 0 && (isnan(ref) || fabsf(ref) > 1e20f)) continue;
                /* Uninitialized ut[2] garbage with d2 >= FLT_MAX overflows SPU rsqrt(FLT_MAX) -> |ref| >> 1;
                 * eg_normalize_table_raw zeroes such overflow vectors safely. */
                if (t > 0 && need_norm && (i & 3u) != 3u && got == 0.0f) {
                    const uint32_t base = tbls[t] + (i & ~3u) * 4u;
                    float rx = eg_bef32(shadow->ls + base + 0);
                    float ry = eg_bef32(shadow->ls + base + 4);
                    float rz = eg_bef32(shadow->ls + base + 8);
                    float rlen2 = rx * rx + ry * ry + rz * rz;
                    if (isnan(rlen2) || rlen2 > 1.1f) continue;
                }
                float scale = acv_fmaxf(1.0f, fabsf(ref));
                float err = fabsf(got - ref) / scale;
                if (!(err <= tol)) {
                    bad = 1;
                    if (t_skin_bad < 8) {
                        fprintf(stderr, "[acv-edge-skin] MISMATCH %s[%u.%u] got=%g ref=%g err=%.2e (fl=%u mf=%u nv=%u mc=%u)\n",
                                names[t], i >> 2, i & 3u, got, ref, err, flavor, mf, num_verts, mcnt);
                        fflush(stderr);
                    }
                    break;
                }
                if (err > worst) worst = err;
            }
        }
        if (worst > t_skin_maxerr) t_skin_maxerr = worst;
        t_skin_chk++;
        t_skin_bad += (unsigned long long)bad;
        if ((t_skin_chk & (t_skin_chk - 1)) == 0 && t_skin_chk >= 32) {
            fprintf(stderr, "[acv-edge-skin] spu=%u check: %llu compared, %llu mismatches (max_rel_err=%.2e, fl=%u mf=%u)\n",
                    ctx->spu_id, t_skin_chk, t_skin_bad, t_skin_maxerr, flavor, mf);
            fflush(stderr);
        }
    }
    return 1;
#endif
}

/* ===========================================================================
 * 4. edgeGeomCullOccludedTriangles (0x0C5C0 / 0x38D40)
 *
 * Signature: uint32_t cullTriangles(r3 = EdgeGeomSpuContext* eg,
 *                                   r4 = uint32_t cullingMode,
 *                                   r5 = uint32_t startIndex,
 *                                   r6 = void* customCullData)
 * Runs edge_xform_core (0xC1E0) directly with an L1-resident host-endian vertex
 * cache, compacts surviving triangles in-place in indexesLs, updates numIndexes
 * (eg+0x190) and freePtr (eg+0x58), and returns visible index count in r3.
 * ===========================================================================*/
static SPU_THREAD_LOCAL unsigned long long t_cull_cnt, t_cull_chk, t_cull_bad;

static int edge_cull_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_cull_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg = ctx->gpr[3]._u32[0];
    const uint32_t cmode = ctx->gpr[4]._u32[0];
    const uint32_t start_idx = ctx->gpr[5]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x1A0u) return 0;

    /* EDGE_GEOM_CULL_NONE (0): optionally reset freePtr and return numIndexes. */
    if (cmode == 0u) {
        if (eg_be32(ctx->ls + eg + 0x0Cu) != 0xFFFFFFFFu) {
            eg_put_be32(ctx->ls + eg + 0x58u, eg_be32(ctx->ls + eg + 0x50u));
        }
        ctx->gpr[3] = spu_make_preferred_u32(eg_be16(ctx->ls + eg + 0x190u));
        return 1;
    }

    if (cmode > 3u) return 0;

    const uint8_t* ls = ctx->ls;
    const uint8_t cfg0 = ls[eg + 0x00u];
    if ((cfg0 & 0x80u) == 0u) return 0;                /* assert path -> lifted */
    if (eg_be32(ls + eg + 0x184u) != 0u) return 0;     /* custom transform callback -> lifted */
    const uint8_t sample_flavor = ls[eg + 0x140u];
    if (sample_flavor == 5u) return 0;                 /* MSAA quincunx (0xCC20) -> lifted */

    const uint32_t num_verts = eg_be16(ls + eg + 0x08u);
    const uint32_t num_indexes = eg_be16(ls + eg + 0x190u);
    const uint32_t num_tris = num_indexes / 3u;
    if (num_verts == 0u || num_verts > 16384u || start_idx > 16384u) return 0;

    const uint32_t indexes_ls = eg_be32(ls + eg + 0x50u);
    const uint32_t out_idx = cfg0 & 0x0Fu;
    const uint32_t xform_ls = eg_be32(ls + eg + 0x10u + out_idx * 4u);
    const uint32_t vtx_base = xform_ls + start_idx * 16u;
    const uint32_t n_verts = (num_verts + 3u) & ~3u;
    const uint32_t xform_bytes = n_verts * 16u;
    const uint32_t idx_bytes = (num_tris * 6u + 15u) & ~15u;

    if ((indexes_ls & 15u) != 0u || indexes_ls >= SPU_LS_SIZE || idx_bytes > SPU_LS_SIZE - indexes_ls)
        return 0;
    if ((xform_ls & 15u) != 0u || xform_ls >= SPU_LS_SIZE || xform_bytes > SPU_LS_SIZE - xform_ls)
        return 0;
    if (vtx_base >= SPU_LS_SIZE) return 0;
    /* Reject overlap between index buffer and transformed screen-vertex scratch table. */
    if (indexes_ls < xform_ls + xform_bytes && xform_ls < indexes_ls + idx_bytes) return 0;

    /* Preflight all triangle vertex indices before modifying anything in LS. */
    const uint32_t max_v = (SPU_LS_SIZE - vtx_base) / 16u;
    const uint8_t* idx_in = ls + indexes_ls;
    {
        const uint32_t total_idx = num_tris * 3u;
        uint32_t ii = 0u;
#if defined(ACV_EDGE_SSE)
        const __m128i bswap16 = _mm_setr_epi8(1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14);
        __m128i vmax = _mm_setzero_si128();
        for (; ii + 8u <= total_idx; ii += 8u) {
            __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(idx_in + ii * 2u)), bswap16);
            vmax = _mm_max_epu16(vmax, v);
        }
        if (max_v <= 0xFFFFu) {
            /* Horizontal max of 8 u16 lanes */
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 8));
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 4));
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 2));
            if ((uint32_t)(uint16_t)_mm_extract_epi16(vmax, 0) >= max_v) return 0;
        }
#endif
        for (; ii < total_idx; ii++) {
            if (eg_be16(idx_in + ii * 2u) >= max_v) return 0;
        }
    }

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_cull_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    const int backface_en = (cmode != 1u);
    const uint32_t idx_flavor = (ls[eg + 0x06u] >> 4) & 0x0Fu;
    const int flip_idx = (idx_flavor == 0u || idx_flavor == 2u) ? 1 : 0;
    const int sign_flip = ((cmode == 3u) ? 1 : 0) ^ flip_idx;
    const float scale = (sample_flavor == 3u || sample_flavor == 4u) ? 2.0f : 1.0f;

    /* Run edgeGeomTransformVertexesForCull (0xC1E0) directly, populating an L1 SoA cache
     * including precomputed saturated screen-pixel coords (ix, iy) per vertex. */
    EgScreenCache sv_cache;
    const int use_cache = (start_idx == 0u && num_verts <= EG_SV_CACHE_CAP);
    if (!edge_xform_core(ctx, eg, use_cache ? &sv_cache : NULL, use_cache ? EG_SV_CACHE_CAP : 0u, scale))
        return 0;

    uint8_t* idx_out = ctx->ls + indexes_ls;
    uint32_t out_tris = 0u;

    for (uint32_t t = 0; t < num_tris; t++) {
        const uint8_t* tp = idx_in + t * 6u;
        const uint32_t i0 = eg_be16(tp + 0);
        const uint32_t i1 = eg_be16(tp + 2);
        const uint32_t i2 = eg_be16(tp + 4);

        if (use_cache && i0 < num_verts && i1 < num_verts && i2 < num_verts) {
            const uint32_t fl0 = sv_cache.fl[i0], fl1 = sv_cache.fl[i1], fl2 = sv_cache.fl[i2];
            const uint32_t fl_and = fl0 & fl1 & fl2;
            if (fl_and & 0xFCu) continue;
            const uint32_t fl_or = fl0 | fl1 | fl2;
            if ((fl_or & 0x04u) == 0u && (fl_and & 0x02u) != 0u) {
                if (backface_en) {
                    const float x0 = sv_cache.sx[i0], y0 = sv_cache.sy[i0];
                    const float x1 = sv_cache.sx[i1], y1 = sv_cache.sy[i1];
                    const float x2 = sv_cache.sx[i2], y2 = sv_cache.sy[i2];
                    float area = fmaf(x1 - x0, y2 - y0, -((y1 - y0) * (x2 - x0)));
                    if (sign_flip ? (area < 0.0f) : (area > 0.0f)) continue;
                }
                const int32_t ix1 = sv_cache.ix[i1];
                if (sv_cache.ix[i0] == ix1 && ix1 == sv_cache.ix[i2]) continue;
                const int32_t iy1 = sv_cache.iy[i1];
                if (sv_cache.iy[i0] == iy1 && iy1 == sv_cache.iy[i2]) continue;
            }
        } else {
            const uint8_t* v0 = ctx->ls + vtx_base + i0 * 16u;
            const uint8_t* v1 = ctx->ls + vtx_base + i1 * 16u;
            const uint8_t* v2 = ctx->ls + vtx_base + i2 * 16u;
            const uint32_t fl0 = eg_be32(v0 + 8), fl1 = eg_be32(v1 + 8), fl2 = eg_be32(v2 + 8);
            const uint32_t fl_and = fl0 & fl1 & fl2;
            if (fl_and & 0xFCu) continue;
            const uint32_t fl_or = fl0 | fl1 | fl2;
            if ((fl_or & 0x04u) == 0u && (fl_and & 0x02u) != 0u) {
                const float x0 = eg_bef32(v0 + 0), y0 = eg_bef32(v0 + 4);
                const float x1 = eg_bef32(v1 + 0), y1 = eg_bef32(v1 + 4);
                const float x2 = eg_bef32(v2 + 0), y2 = eg_bef32(v2 + 4);
                if (backface_en) {
                    float area = fmaf(x1 - x0, y2 - y0, -((y1 - y0) * (x2 - x0)));
                    if (sign_flip ? (area < 0.0f) : (area > 0.0f)) continue;
                }
                int32_t ix0 = eg_cflts_sat(fmaf(x0, scale, 0.5f));
                int32_t ix1 = eg_cflts_sat(fmaf(x1, scale, 0.5f));
                if (ix0 == ix1 && ix1 == eg_cflts_sat(fmaf(x2, scale, 0.5f))) continue;
                int32_t iy0 = eg_cflts_sat(fmaf(y0, scale, 0.5f));
                int32_t iy1 = eg_cflts_sat(fmaf(y1, scale, 0.5f));
                if (iy0 == iy1 && iy1 == eg_cflts_sat(fmaf(y2, scale, 0.5f))) continue;
            }
        }
        uint8_t* op = idx_out + out_tris * 6u;
        if (op != tp) memcpy(op, tp, 6u);
        out_tris++;
    }

    const uint32_t vis_idx = out_tris * 3u;
    eg_put_be16(ctx->ls + eg + 0x190u, (uint16_t)vis_idx);
    eg_put_be32(ctx->ls + eg + 0x58u, (indexes_ls + vis_idx * 2u + 15u) & ~15u);
    ctx->gpr[3] = spu_make_preferred_u32(vis_idx);

    if (__builtin_expect(do_check, 0)) {
        eg_run_shadow_call(shadow, lifted_fn);
        const uint32_t ref_vis = shadow->gpr[3]._u32[0];
        const uint32_t got_fp = eg_be32(ctx->ls + eg + 0x58u);
        const uint32_t ref_fp = eg_be32(shadow->ls + eg + 0x58u);
        int bad = 0;
        if (vis_idx != ref_vis || got_fp != ref_fp ||
            memcmp(ctx->ls + indexes_ls, shadow->ls + indexes_ls, vis_idx * 2u) != 0) {
            bad = 1;
            if (t_cull_bad < 12) {
                fprintf(stderr, "[acv-edge-cull] MISMATCH vis=%u ref=%u fp=0x%X/0x%X (cm=%u sf=%u tris=%u nv=%u)\n",
                        vis_idx, ref_vis, got_fp, ref_fp, cmode, sample_flavor, num_tris, num_verts);
                fflush(stderr);
            }
        }
        t_cull_chk++;
        t_cull_bad += (unsigned long long)bad;
        if ((t_cull_chk & (t_cull_chk - 1)) == 0 && t_cull_chk >= 32) {
            fprintf(stderr, "[acv-edge-cull] spu=%u check: %llu compared, %llu mismatches (cm=%u sf=%u)\n",
                    ctx->spu_id, t_cull_chk, t_cull_bad, cmode, sample_flavor);
            fflush(stderr);
        }
    }
    return 1;
}

static int acv_edge_decomp_mode(void) { ACV_EDGE_TLS_KNOB("ACV_EDGE_DECOMP", 1); }

/* ===========================================================================
 * 5. edgeGeomDecompressVertexes (0x0EF88 / 0x3B708) - ACV 0xFE fast path
 *
 * Signature: void decompressVertexes(r3 = EdgeGeomSpuContext* eg, r4 = void* src_ls)
 * Handles ACV's custom 0xFE vertex format: 16-bit fixed-point XYZ positions
 * (scale/offset FMA), packed N-bit bone indices (0xE368), and 1/2/3-byte
 * quantized skin weights (0xFAA8/0xF990/0xF7B8). Falls back for non-0xFE formats.
 * ===========================================================================*/
static SPU_THREAD_LOCAL unsigned long long t_dec_cnt, t_dec_chk, t_dec_bad;

static void eg_run_shadow_interp(spu_context* shadow, uint32_t start_lsa)
{
    const uint32_t ret_pc = shadow->gpr[0]._u32[0] & SPU_LS_MASK;
    shadow->image_id = -1;
    shadow->policy_mode = 0;
    shadow->rejoin_frame = NULL;
    shadow->irq_frame = NULL;
    shadow->int_enable = 0;
    shadow->host_depth = 0;
    t_edge_checking = 1;
    spu_interp_run_until(shadow, start_lsa, ret_pc);
    t_edge_checking = 0;
}

static int edge_decomp_v_impl(spu_context* ctx, uint32_t start_lsa)
{
    const int mode = acv_edge_decomp_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg = ctx->gpr[3]._u32[0];
    const uint32_t src_ls = ctx->gpr[4]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x1A0u) return 0;
    if ((src_ls & 15u) != 0u || src_ls > SPU_LS_SIZE - 0x30u) return 0;

    const uint8_t* ls = ctx->ls;
    /* Only intercept ACV's 0xFE custom compressed format (0xF0D0); standard Edge formats fall back. */
    if (ls[eg + 0x02u] != 0xFEu) return 0;

#if !defined(ACV_EDGE_SSE)
    (void)start_lsa;
    return 0;
#else
    const uint32_t num_verts = eg_be16(ls + eg + 0x08u);
    if (num_verts == 0u || num_verts > 16384u) return 0;
    const uint32_t flavor = ls[eg + 0x06u] & 0x0Fu;
    const uint32_t n8 = (num_verts + 7u) & ~7u;
    const uint32_t pos_in_bytes = n8 * 6u;
    if (src_ls + 0x30u > SPU_LS_SIZE || pos_in_bytes > SPU_LS_SIZE - (src_ls + 0x30u)) return 0;

    const uint32_t ut0 = eg_be32(ls + eg + 0x10u);
    const uint32_t ut1 = eg_be32(ls + eg + 0x14u);
    const uint32_t ut2 = eg_be32(ls + eg + 0x18u);
    if (!eg_check_tbl_range(ut0, n8 * 16u)) return 0;

    const uint32_t off_idx = eg_be32(ls + src_ls + 0x20u);
    const uint32_t off_wt  = eg_be32(ls + src_ls + 0x24u);
    const uint32_t bits_per_idx = ls[src_ls + 0x28u];
    const uint32_t num_comp     = ls[src_ls + 0x29u];
    const uint32_t idx_src = src_ls + off_idx;
    const uint32_t wt_src  = src_ls + off_wt;

    uint32_t idx_out_verts = 0u;
    uint32_t idx_in_bytes = 0u;
    uint32_t wt_out_verts = 0u;
    uint32_t wt_in_bytes = 0u;
    const int do_skin_idx = (flavor >= 1u && flavor <= 6u);
    const int do_skin_wt  = (flavor >= 1u && flavor <= 3u);

    if (do_skin_idx) {
        if (bits_per_idx == 0u) {
            idx_out_verts = (num_verts + 15u) & ~15u;
        } else {
            if (bits_per_idx > 8u || num_comp == 0u || num_comp > 4u) return 0;
            if (off_idx >= SPU_LS_SIZE - src_ls || (idx_src & 15u) != 0u) return 0;
            const uint32_t bpv = bits_per_idx * num_comp;
            const uint32_t total_bits = (bpv * num_verts + 3u) & ~3u;
            const uint32_t step = bpv * 4u;
            idx_out_verts = ((total_bits + step - 1u) / step) * 4u;
            idx_in_bytes = ((idx_out_verts * bpv + 7u) >> 3) + 2u;
            if (idx_in_bytes > SPU_LS_SIZE - idx_src) return 0;
        }
        if (!eg_check_tbl_range(ut1, idx_out_verts * 16u)) return 0;
    }

    if (do_skin_wt) {
        if (num_comp < 2u || num_comp > 4u) return 0;
        if (off_wt >= SPU_LS_SIZE - src_ls || (wt_src & 15u) != 0u) return 0;
        if (num_comp == 2u) {
            wt_out_verts = (num_verts + 15u) & ~15u;
            wt_in_bytes = wt_out_verts;
        } else if (num_comp == 3u) {
            wt_out_verts = (num_verts + 7u) & ~7u;
            wt_in_bytes = wt_out_verts * 2u;
        } else {
            wt_out_verts = (num_verts + 15u) & ~15u;
            wt_in_bytes = wt_out_verts * 3u;
        }
        if (wt_in_bytes > SPU_LS_SIZE - wt_src) return 0;
        if (!eg_check_tbl_range(ut2, wt_out_verts * 16u)) return 0;
    }

    /* Reject any overlap between input streams and output uniform tables. */
    const uint32_t ut0_len = n8 * 16u;
    const uint32_t ut1_len = idx_out_verts * 16u;
    const uint32_t ut2_len = wt_out_verts * 16u;
    if (ut0 < src_ls + 0x30u + pos_in_bytes && src_ls < ut0 + ut0_len) return 0;
    if (do_skin_idx && idx_in_bytes > 0u) {
        if (ut0 < idx_src + idx_in_bytes && idx_src < ut0 + ut0_len) return 0;
        if (ut1 < idx_src + idx_in_bytes && idx_src < ut1 + ut1_len) return 0;
    }
    if (do_skin_wt) {
        if (ut0 < wt_src + wt_in_bytes && wt_src < ut0 + ut0_len) return 0;
        if (ut1 < wt_src + wt_in_bytes && wt_src < ut1 + ut1_len) return 0;
        if (ut2 < wt_src + wt_in_bytes && wt_src < ut2 + ut2_len) return 0;
    }

    /* Preflight scale/offset BEFORE mutating LS so exp == 255 or possible FMA overflow falls back cleanly.
     * Since 0 <= u16 <= 65535, |scale| <= 2.5e33 and |offset| <= 1.7e38 guarantees |u16*scale + offset| < FLT_MAX. */
    const __m128 scale  = eg_load_be_daz_ps(ctx->ls + src_ls + 0x00u);
    const __m128 offset = eg_load_be_daz_ps(ctx->ls + src_ls + 0x10u);
    {
        const __m128 v_abs = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
        __m128i bad = _mm_or_si128(eg_exp255_mask(scale), eg_exp255_mask(offset));
        __m128 big = _mm_or_ps(_mm_cmpgt_ps(_mm_and_ps(scale, v_abs), _mm_set1_ps(2.5e33f)),
                               _mm_cmpgt_ps(_mm_and_ps(offset, v_abs), _mm_set1_ps(1.7e38f)));
        if (__builtin_expect(_mm_movemask_epi8(bad) != 0 || _mm_movemask_ps(big) != 0, 0))
            return 0;
    }

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_dec_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    /* 1. Update EdgeGeomSpuContext fields (0xEFA8 + 0xF0D0 + 0xF160..0xF180). */
    eg_put_be32(ctx->ls + eg + 0x54u, src_ls);
    memset(ctx->ls + eg + 0x160u, 0, 16u);
    ctx->ls[eg + 0x160u] = 1u;
    ctx->ls[eg + 0x161u] = 2u;
    ctx->ls[eg + 0x162u] = 3u;
    eg_put_be32(ctx->ls + eg + 0x5Cu, ut0);
    eg_put_be32(ctx->ls + eg + 0x60u, ut1);
    eg_put_be32(ctx->ls + eg + 0x64u, ut2);

    /* 2. Decompress n8 fixed-point 16-bit XYZ positions (0xF1C0). */
    const __m128i sh0 = _mm_setr_epi8(1,0,-1,-1,  3,2,-1,-1,  5,4,-1,-1,  -1,-1,-1,-1);
    const __m128i sh1 = _mm_setr_epi8(7,6,-1,-1,  9,8,-1,-1, 11,10,-1,-1, -1,-1,-1,-1);
    const __m128i sh2 = _mm_setr_epi8(13,12,-1,-1, 15,14,-1,-1, -1,-1,-1,-1, -1,-1,-1,-1);
    const __m128i sh2b= _mm_setr_epi8(-1,-1,-1,-1, -1,-1,-1,-1, 1,0,-1,-1, -1,-1,-1,-1);
    const __m128i sh3 = _mm_setr_epi8(3,2,-1,-1,  5,4,-1,-1,  7,6,-1,-1,  -1,-1,-1,-1);
    const __m128i sh4 = _mm_setr_epi8(9,8,-1,-1, 11,10,-1,-1, 13,12,-1,-1, -1,-1,-1,-1);
    const __m128i sh5 = _mm_setr_epi8(15,14,-1,-1, -1,-1,-1,-1, -1,-1,-1,-1, -1,-1,-1,-1);
    const __m128i sh5b= _mm_setr_epi8(-1,-1,-1,-1, 1,0,-1,-1,  3,2,-1,-1,  -1,-1,-1,-1);
    const __m128i sh6 = _mm_setr_epi8(5,4,-1,-1,  7,6,-1,-1,  9,8,-1,-1,  -1,-1,-1,-1);
    const __m128i sh7 = _mm_setr_epi8(11,10,-1,-1, 13,12,-1,-1, 15,14,-1,-1, -1,-1,-1,-1);

    const uint8_t* sp = ctx->ls + src_ls + 0x30u;
    uint8_t* dp = ctx->ls + ut0;
    for (uint32_t i = 0; i < n8; i += 8u, sp += 48u, dp += 128u) {
        __m128i q0 = _mm_loadu_si128((const __m128i*)(sp + 0));
        __m128i q1 = _mm_loadu_si128((const __m128i*)(sp + 16));
        __m128i q2 = _mm_loadu_si128((const __m128i*)(sp + 32));
        __m128 v0 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q0, sh0)), scale, offset);
        __m128 v1 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q0, sh1)), scale, offset);
        __m128 v2 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_or_si128(_mm_shuffle_epi8(q0, sh2), _mm_shuffle_epi8(q1, sh2b))), scale, offset);
        __m128 v3 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q1, sh3)), scale, offset);
        __m128 v4 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q1, sh4)), scale, offset);
        __m128 v5 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_or_si128(_mm_shuffle_epi8(q1, sh5), _mm_shuffle_epi8(q2, sh5b))), scale, offset);
        __m128 v6 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q2, sh6)), scale, offset);
        __m128 v7 = eg_fmadd_ps(_mm_cvtepi32_ps(_mm_shuffle_epi8(q2, sh7)), scale, offset);
        eg_store_be_ps(dp +   0, v0);
        eg_store_be_ps(dp +  16, v1);
        eg_store_be_ps(dp +  32, v2);
        eg_store_be_ps(dp +  48, v3);
        eg_store_be_ps(dp +  64, v4);
        eg_store_be_ps(dp +  80, v5);
        eg_store_be_ps(dp +  96, v6);
        eg_store_be_ps(dp + 112, v7);
    }

    /* 3. Unpack bone indices (0xE368). */
    if (do_skin_idx) {
        uint8_t* idst = ctx->ls + ut1;
        if (bits_per_idx == 0u) {
            memset(idst, 0, idx_out_verts * 16u);
        } else {
            const uint8_t* isrc = ctx->ls + idx_src;
            const uint32_t mask = (1u << bits_per_idx) - 1u;
            uint32_t bit_pos = 0u;
            for (uint32_t v = 0; v < idx_out_verts; v++) {
                uint8_t* q = idst + v * 16u;
                memset(q, 0, 16u);
                for (uint32_t c = 0; c < num_comp; c++) {
                    const uint32_t bo = bit_pos >> 3;
                    const uint32_t bi = bit_pos & 7u;
                    const uint32_t raw16 = ((uint32_t)isrc[bo] << 8) | isrc[bo + 1u];
                    q[c * 4u + 3u] = (uint8_t)((raw16 >> (16u - bi - bits_per_idx)) & mask);
                    bit_pos += bits_per_idx;
                }
            }
        }
    }

    /* 4. Unpack quantized skin weights (0xFAA8 / 0xF990 / 0xF7B8) for 4-bone flavors. */
    if (do_skin_wt) {
        const uint8_t* wsrc = ctx->ls + wt_src;
        uint8_t* wdst = ctx->ls + ut2;
        uint32_t inv_bits = 0x3B808080u;
        float inv255;
        memcpy(&inv255, &inv_bits, 4);
        const __m128 v_inv = _mm_set1_ps(inv255);
        if (num_comp == 2u) {
            for (uint32_t v = 0; v < wt_out_verts; v++) {
                const uint32_t w0 = wsrc[v];
                const uint32_t w1 = 255u - w0;
                __m128 wf = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32((int)w0, (int)w1, 0, 0)), v_inv);
                eg_store_be_ps(wdst + v * 16u, wf);
            }
        } else if (num_comp == 3u) {
            for (uint32_t v = 0; v < wt_out_verts; v++) {
                const uint32_t w0 = wsrc[v * 2u + 0u];
                const uint32_t w1 = wsrc[v * 2u + 1u];
                const uint32_t w2 = (255u - (w0 + w1)) & 0xFFu;
                __m128 wf = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32((int)w0, (int)w1, (int)w2, 0)), v_inv);
                eg_store_be_ps(wdst + v * 16u, wf);
            }
        } else {
            for (uint32_t v = 0; v < wt_out_verts; v++) {
                const uint32_t w0 = wsrc[v * 3u + 0u];
                const uint32_t w1 = wsrc[v * 3u + 1u];
                const uint32_t w2 = wsrc[v * 3u + 2u];
                const uint32_t w3 = (255u - (w0 + w1 + w2)) & 0xFFu;
                __m128 wf = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32((int)w0, (int)w1, (int)w2, (int)w3)), v_inv);
                eg_store_be_ps(wdst + v * 16u, wf);
            }
        }
    }

    /* 5. Set freePtr = src_ls (tail-call 0x7D90 @ 0xF0AC). */
    eg_put_be32(ctx->ls + eg + 0x58u, src_ls);

    if (__builtin_expect(do_check, 0)) {
        eg_run_shadow_interp(shadow, start_lsa);
        int bad = 0;
        if (eg_be32(ctx->ls + eg + 0x54u) != eg_be32(shadow->ls + eg + 0x54u) ||
            eg_be32(ctx->ls + eg + 0x58u) != eg_be32(shadow->ls + eg + 0x58u) ||
            eg_be32(ctx->ls + eg + 0x5Cu) != eg_be32(shadow->ls + eg + 0x5Cu) ||
            eg_be32(ctx->ls + eg + 0x60u) != eg_be32(shadow->ls + eg + 0x60u) ||
            eg_be32(ctx->ls + eg + 0x64u) != eg_be32(shadow->ls + eg + 0x64u) ||
            memcmp(ctx->ls + eg + 0x160u, shadow->ls + eg + 0x160u, 16u) != 0) {
            bad = 1;
            if (t_dec_bad < 8) {
                fprintf(stderr, "[acv-edge-decomp] MISMATCH ctx fields (fl=%u nv=%u bpi=%u nc=%u)\n",
                        flavor, num_verts, bits_per_idx, num_comp);
                fflush(stderr);
            }
        }
        if (!bad && memcmp(ctx->ls + ut0, shadow->ls + ut0, n8 * 16u) != 0) {
            for (uint32_t i = 0; i < num_verts * 4u; i++) {
                float g = eg_bef32(ctx->ls + ut0 + i * 4u);
                float r = eg_bef32(shadow->ls + ut0 + i * 4u);
                float sc = acv_fmaxf(1.0f, fabsf(r));
                if (!(fabsf(g - r) <= 1e-5f * sc)) {
                    bad = 1;
                    if (t_dec_bad < 8) {
                        fprintf(stderr, "[acv-edge-decomp] MISMATCH pos[%u.%u] got=%g ref=%g (fl=%u nv=%u)\n",
                                i >> 2, i & 3u, g, r, flavor, num_verts);
                        fflush(stderr);
                    }
                    break;
                }
            }
        }
        if (!bad && do_skin_idx && memcmp(ctx->ls + ut1, shadow->ls + ut1, num_verts * 16u) != 0) {
            bad = 1;
            if (t_dec_bad < 8) {
                for (uint32_t v = 0; v < num_verts; v++) {
                    if (memcmp(ctx->ls + ut1 + v * 16u, shadow->ls + ut1 + v * 16u, 16u) != 0) {
                        fprintf(stderr, "[acv-edge-decomp] MISMATCH idx[%u] got=%08X,%08X,%08X,%08X ref=%08X,%08X,%08X,%08X (bpi=%u nc=%u nv=%u)\n",
                                v, eg_be32(ctx->ls+ut1+v*16), eg_be32(ctx->ls+ut1+v*16+4), eg_be32(ctx->ls+ut1+v*16+8), eg_be32(ctx->ls+ut1+v*16+12),
                                eg_be32(shadow->ls+ut1+v*16), eg_be32(shadow->ls+ut1+v*16+4), eg_be32(shadow->ls+ut1+v*16+8), eg_be32(shadow->ls+ut1+v*16+12),
                                bits_per_idx, num_comp, num_verts);
                        fflush(stderr);
                        break;
                    }
                }
            }
        }
        if (!bad && do_skin_wt && memcmp(ctx->ls + ut2, shadow->ls + ut2, num_verts * 16u) != 0) {
            bad = 1;
            if (t_dec_bad < 8) {
                fprintf(stderr, "[acv-edge-decomp] MISMATCH wt (fl=%u nc=%u nv=%u)\n", flavor, num_comp, num_verts);
                fflush(stderr);
            }
        }
        t_dec_chk++;
        t_dec_bad += (unsigned long long)bad;
        if ((t_dec_chk & (t_dec_chk - 1)) == 0 && t_dec_chk >= 32) {
            fprintf(stderr, "[acv-edge-decomp] spu=%u check: %llu compared, %llu mismatches (fl=%u bpi=%u nc=%u)\n",
                    ctx->spu_id, t_dec_chk, t_dec_bad, flavor, bits_per_idx, num_comp);
            fflush(stderr);
        }
    }
    return 1;
#endif
}

int acv_hook_edge_skin_a(spu_context* ctx) { return edge_skin_impl(ctx, jq_edgegeom_a_spu_func_0000FC60); }
int acv_hook_edge_skin_b(spu_context* ctx) { return edge_skin_impl(ctx, jq_edgegeom_b_spu_func_0003C360); }
int acv_hook_edge_cull_a(spu_context* ctx) { return edge_cull_impl(ctx, jq_edgegeom_a_spu_func_0000C5C0); }
int acv_hook_edge_cull_b(spu_context* ctx) { return edge_cull_impl(ctx, jq_edgegeom_b_spu_func_00038CC0); }
int acv_hook_edge_decomp_v_a(spu_context* ctx) { return edge_decomp_v_impl(ctx, 0x0EF88u); }
int acv_hook_edge_decomp_v_b(spu_context* ctx) { return edge_decomp_v_impl(ctx, 0x3B688u); }

/* ===========================================================================
 * Output ring wait (edgeGeomAllocateOutputSpace, 0x082B8-0x082D0 / 0x34A38-0x34A50)
 *
 * The block is the delay in the allocator's "ring is full" loop: 2400 reads of the
 * decrementer, then another look at the RSX label.
 * ===========================================================================*/
int acv_jqn_rsx_parked(spu_context* ctx);   /* host, acv_jq_native.c */

/* The wait. Two things the lifted loop cannot do, both needed once the ring is full often:
 *  - It goes on testing the write position it had when the caller took the record, while
 *    other jobs move it on. Take it from the shared record again (the caller's commit loop
 *    at 0x09DAC works from a fresh record in any case).
 *  - When the RSX is parked on this very job's hole, the label cannot move until the job is
 *    done, and of what the label still counts as in use, the output of every earlier job
 *    has been drawn. A label that ends a little ahead of the write position then reads as a
 *    full ring for ever (seen: 0x100 ahead). Runner jobs take ring space in push order
 *    (acv_jqn_alloc_gate), so no later job has output in the ring yet either: count the
 *    ring as empty. Runner
 *    jobs only: the host knows their holes. ACV_EDGE_RING_WAIT=0 runs the lifted loop. */
static inline uint32_t edge_vm_be32(uint32_t ea)
{
    extern uint8_t* vm_base;
    if (!vm_base) return 0u;
    const uint32_t raw = __atomic_load_n((const uint32_t*)(vm_base + ea), __ATOMIC_ACQUIRE);
    return __builtin_bswap32(raw);
}

static int acv_edge_ring_wait_on(void)
{
    ACV_EDGE_TLS_KNOB("ACV_EDGE_RING_WAIT", 1);
}

static int acv_edge_jq_stats_on(void)
{
    static SPU_THREAD_LOCAL int t_val = 0;
    static SPU_THREAD_LOCAL unsigned t_gen = 0u;
    const unsigned now = __atomic_load_n(&ps3_env_gen, __ATOMIC_RELAXED);
    if (__builtin_expect(t_gen != now, 0)) {
        t_val = getenv("ACV_JQ_NATIVE_STATS") ? 1 : 0;
        t_gen = now;
    }
    return t_val;
}

static int edge_ring_wait_impl(spu_context* ctx)
{
    if (!acv_edge_ring_wait_on()) return 0;
    u128* r = ctx->gpr;
    /* r90 holds the record's address only when the caller is 0x09D18; the allocator's other
     * caller (0x0A078, the PUTLLUC path) has a compare mask there. Nothing below the refresh
     * may depend on it: a job that came in that way with the RSX parked on its hole used to
     * miss the test further down and wait for ever (a frozen picture, about 1 start in 50). */
    extern uint8_t* vm_base;
    const uint32_t ea = r[90]._u32[0];
    const uint32_t start = r[15]._u32[0], end = r[16]._u32[0];
    /* Restrict speculative r[90] ring-record dereference to committed main RAM (< 0x30000000u)
     * so PUTLLUC compare masks in r[90] can never fault on uncommitted address space. */
    if (vm_base && ea >= 0x10000u && ea < 0x30000000u && !(ea & 127u) &&
        edge_vm_be32(ea) == start && edge_vm_be32(ea + 8u) == end) {
        const uint32_t cur = edge_vm_be32(ea + 12u);
        if (cur != r[13]._u32[0] && cur >= start && cur <= end) {
            const uint32_t size = r[19]._u32[0] - start;      /* r19 = start + size */
            r[13] = spu_make_preferred_u32(cur);
            r[10] = spu_make_preferred_u32(cur + size);
        }
    }
    if (acv_jqn_rsx_parked(ctx)) {
        const uint32_t bound = r[13]._u32[0];
        static unsigned long long n;
        const int say = acv_edge_jq_stats_on();
        const unsigned long long cur_n = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
        if (say && (cur_n & (cur_n - 1)) == 0) {
            const uint32_t lbl_ea = r[24]._u32[0];
            const uint32_t lbl_val = (vm_base && lbl_ea >= 0x10000u && lbl_ea <= 0xDFFFFFFCu && !(lbl_ea & 3u))
                                         ? edge_vm_be32(lbl_ea) : 0u;
            fprintf(stderr, "[edge-ring] RSX parked on a waiting job (call site 0x%05X): ring free up to 0x%08X, label 0x%08X at 0x%08X, want 0x%X (%llu)\n",
                    r[0]._u32[0] & 0x3FFFFu, bound, lbl_val, lbl_ea, r[19]._u32[0] - start, cur_n);
        }
        r[7] = spu_make_preferred_u32(bound);
        r[17] = spu_il(0);    /* use r7, do not read the label again */
        r[4] = spu_il(2400); r[5] = spu_il(2400);
        return 1;
    }
    /* Waiting for the RSX thread: let it have the core. */
    for (int k = 0; k < 32; k++) _mm_pause();
#ifdef PS3_GAME_FREESTANDING
    { extern void acv_host_yield(void); acv_host_yield(); }
#elif !defined(_WIN32)
    { extern int sched_yield(void); sched_yield(); }
#endif
    r[4] = spu_il(2400);
    r[5] = spu_il(2400);
    return 1;
}

/* The job's ring transaction: the function at 0x09B28 / 0x362A8 takes the ring record
 * (GETLLAR), asks edgeGeomAllocateOutputSpace (0x08028) whether there is room, and writes
 * the record back (PUTLLC loops at 0x09D7C / 0x09E94, PUTLLUC at 0x0A0B0); every path
 * leaves through 0x09C08 / 0x36388.
 *
 * Between the GETLLAR and the write-back nothing stops another job from doing the same,
 * and the PUTLLUC path then stores a stale record over the other job's allocation: two
 * jobs own the same bytes (stray polygons) or the write position falls behind the RSX
 * label (a frozen picture). A PS3 hardly ever had the ring full enough to take that path.
 * Runner jobs therefore make the whole transaction one at a time and in push order
 * (acv_jqn_alloc_gate at its entry, acv_jqn_alloc_done at its exit, both in the host), so
 * the lifted code is exact as it stands. Neither hook handles the call. */
int  acv_jqn_alloc_gate(spu_context* ctx);   /* host, acv_jq_native.c */
void acv_jqn_alloc_done(spu_context* ctx);
int acv_hook_edge_alloc_gate_a(spu_context* ctx) { acv_jqn_alloc_gate(ctx); return 0; }
int acv_hook_edge_alloc_gate_b(spu_context* ctx) { acv_jqn_alloc_gate(ctx); return 0; }
int acv_hook_edge_alloc_done_a(spu_context* ctx) { acv_jqn_alloc_done(ctx); return 0; }
int acv_hook_edge_alloc_done_b(spu_context* ctx) { acv_jqn_alloc_done(ctx); return 0; }

int acv_hook_edge_ring_wait_a(spu_context* ctx) { return edge_ring_wait_impl(ctx); }
int acv_hook_edge_ring_wait_b(spu_context* ctx) { return edge_ring_wait_impl(ctx); }

/* ===========================================================================
 * Ring record write-back after a failed allocation (0x0A088-0x0A0BC / 0x36808-0x3683C)
 *
 * When the allocator finds no room, the job stores its copy of the ring record back with
 * PUTLLUC, unconditionally, to keep the free pointer it has just read from the RSX label. The
 * copy is the one taken by GETLLAR before the attempt. Any allocation another job committed
 * in between is undone by that store: the write position goes back, two jobs own the same
 * bytes, and the label of the job whose allocation was undone ends up just ahead of the
 * write position, which the allocator reads as a full ring. Nothing ever empties it, the RSX
 * stays parked on the next job's hole and the game freezes.
 *
 * A PS3 hardly ever had the ring full, so this path hardly ever ran. In the port the RSX
 * thread is the slower side, the ring is full much of the time, and with several jobs running
 * at once the store undid an allocation within a minute or two.
 *
 * ACV_EDGE_RING_SAFE_STORE=1 makes the store conditional (PUTLLC on the reservation the
 * GETLLAR took). OFF by default, and wrong: the same store is also how a job's allocation
 * reaches the shared record, so a store dropped because another job touched the record is
 * an allocation the next job takes again (stray polygons, constant on a Steam Deck). The
 * runner now avoids the lost update the other way: its jobs go through the allocator one at
 * a time, each on a fresh copy of the record (edge_alloc_gate_impl), and the lifted
 * unconditional store is then exact. Kept as a knob for comparison only.
 * ===========================================================================*/
void spu_wrch_word(spu_context* ctx, uint32_t channel, uint32_t value);

static int acv_edge_ring_safe_store_on(void)
{
    ACV_EDGE_TLS_KNOB("ACV_EDGE_RING_SAFE_STORE", 0);
}

static int edge_ring_store_impl(spu_context* ctx)
{
    if (!acv_edge_ring_safe_store_on()) return 0;
    u128* r = ctx->gpr;
    r[63] = spu_il(128);
    r[62] = spu_il(0);
    r[64] = r[91];
    r[61] = spu_il(176);
    r[4] = spu_il(1);
    ctx->mfc_lsa = r[91]._u32[0];
    ctx->mfc_eah = r[89]._u32[0];
    ctx->mfc_eal = r[90]._u32[0];
    ctx->mfc_size = 128;
    ctx->mfc_tag = 0;
    spu_wrch_word(ctx, MFC_Cmd, 180u);   /* PUTLLC */
    r[3] = spu_il(2);                    /* what PUTLLUC reports */
    return 1;
}

int acv_hook_edge_ring_store_a(spu_context* ctx) { return edge_ring_store_impl(ctx); }
int acv_hook_edge_ring_store_b(spu_context* ctx) { return edge_ring_store_impl(ctx); }
