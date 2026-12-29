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
#include <immintrin.h>
#define ACV_EDGE_SSE 1
#endif

#if defined(ACV_EDGE_SSE) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))
#define ACV_EDGE_AVX2_DISPATCH 1
#define EG_AVX2_TARGET __attribute__((target("avx2,fma")))
static int eg_has_avx2_fma(void)
{
    static int s_has = -1;
    int v = __atomic_load_n(&s_has, __ATOMIC_RELAXED);
    if (__builtin_expect(v >= 0, 1)) return v;
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0u), "c"(0u));
    int ok = 0;
    if (eax >= 7u) {
        __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1u), "c"(0u));
        const uint32_t need1 = (1u << 27) | (1u << 28) | (1u << 12); /* OSXSAVE | AVX | FMA */
        if ((ecx & need1) == need1) {
            uint32_t xlo = 0, xhi = 0;
            __asm__ __volatile__("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0u));
            if ((xlo & 6u) == 6u) {
                __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7u), "c"(0u));
                if (ebx & (1u << 5)) ok = 1; /* AVX2 */
            }
        }
    }
    __atomic_store_n(&s_has, ok, __ATOMIC_RELAXED);
    return ok;
}
#endif

extern void jq_edgegeom_a_spu_func_00008760(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_00034E60(spu_context* ctx);
extern void jq_edgegeom_a_spu_func_0000C1E0(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_000388E0(spu_context* ctx);
extern void jq_edgegeom_a_spu_func_0000E5F0(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_0003ACF0(spu_context* ctx);
extern void jq_edgegeom_a_spu_func_0000D808(spu_context* ctx);
extern void jq_edgegeom_b_spu_func_00039F08(spu_context* ctx);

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

#if defined(ACV_EDGE_SSE)
static __attribute__((noinline)) void eg_normalize4_spu_slow(__m128* px, __m128* py, __m128* pz)
{
    u128 ux = eg_m128_to_u128(*px), uy = eg_m128_to_u128(*py), uz = eg_m128_to_u128(*pz);
    u128 ud2 = spu_fma(uz, uz, spu_fma(uy, uy, spu_fm(ux, ux)));
    u128 uinv = spu_fi(ud2, spu_frsqest(ud2));
    uinv = spu_fm(spu_fm(uinv, eg_u128_splat_f32(0.5f)),
                  spu_fnms(spu_fm(ud2, uinv), uinv, eg_u128_splat_f32(3.0f)));
    for (int k = 0; k < 4; k++) {
        if ((ud2._u32[k] & 0x7F800000u) == 0u) uinv._u32[k] = 0u;
    }
    *px = eg_u128_to_m128(spu_fm(ux, uinv));
    *py = eg_u128_to_m128(spu_fm(uy, uinv));
    *pz = eg_u128_to_m128(spu_fm(uz, uinv));
}

/* Fast in-register normalize when caller already proved |x|,|y|,|z| <= 4e18 (so d2 < 4.8e37 << FLT_MAX). */
EG_INLINE void eg_normalize4_inreg_safe(__m128* v0, __m128* v1, __m128* v2, __m128* v3)
{
    const __m128 zero  = _mm_setzero_ps();
    const __m128 one   = _mm_set1_ps(1.0f);
    const __m128 half  = _mm_set1_ps(0.5f);
    const __m128 three = _mm_set1_ps(3.0f);
    __m128 x = *v0, y = *v1, z = *v2, w = *v3;
    _MM_TRANSPOSE4_PS(x, y, z, w);
    __m128 d2 = eg_fmadd_ps(z, z, eg_fmadd_ps(y, y, _mm_mul_ps(x, x)));
    __m128 valid = _mm_cmpgt_ps(d2, zero);
    __m128 safe_d2 = _mm_or_ps(_mm_and_ps(valid, d2), _mm_andnot_ps(valid, one));
    __m128 inv = _mm_rsqrt_ps(safe_d2);
    inv = _mm_mul_ps(_mm_mul_ps(inv, half), eg_fnmadd_ps(_mm_mul_ps(safe_d2, inv), inv, three));
    inv = _mm_and_ps(inv, valid);
    x = _mm_mul_ps(x, inv);
    y = _mm_mul_ps(y, inv);
    z = _mm_mul_ps(z, inv);
    _MM_TRANSPOSE4_PS(x, y, z, w);
    *v0 = x; *v1 = y; *v2 = z; *v3 = w;
}

EG_INLINE void eg_normalize4_inreg(__m128* v0, __m128* v1, __m128* v2, __m128* v3)
{
    const __m128 zero  = _mm_setzero_ps();
    const __m128 one   = _mm_set1_ps(1.0f);
    const __m128 half  = _mm_set1_ps(0.5f);
    const __m128 three = _mm_set1_ps(3.0f);
    __m128 x = *v0, y = *v1, z = *v2, w = *v3;
    _MM_TRANSPOSE4_PS(x, y, z, w);
    __m128 d2 = eg_fmadd_ps(z, z, eg_fmadd_ps(y, y, _mm_mul_ps(x, x)));
    if (__builtin_expect(_mm_movemask_epi8(eg_exp255_mask(d2)) != 0, 0)) {
        eg_normalize4_spu_slow(&x, &y, &z);
    } else {
        __m128 valid = _mm_cmpgt_ps(d2, zero);
        __m128 safe_d2 = _mm_or_ps(_mm_and_ps(valid, d2), _mm_andnot_ps(valid, one));
        __m128 inv = _mm_rsqrt_ps(safe_d2);
        inv = _mm_mul_ps(_mm_mul_ps(inv, half), eg_fnmadd_ps(_mm_mul_ps(safe_d2, inv), inv, three));
        inv = _mm_and_ps(inv, valid);
        x = _mm_mul_ps(x, inv);
        y = _mm_mul_ps(y, inv);
        z = _mm_mul_ps(z, inv);
    }
    _MM_TRANSPOSE4_PS(x, y, z, w);
    *v0 = x; *v1 = y; *v2 = z; *v3 = w;
}
#endif

static void eg_normalize_table_raw(uint8_t* p, uint32_t n)
{
#if defined(ACV_EDGE_SSE)
    for (uint32_t i = 0; i < n; i += 4u) {
        uint8_t* q = p + i * 16u;
        __m128 v0 = eg_load_be_daz_ps(q + 0);
        __m128 v1 = eg_load_be_daz_ps(q + 16);
        __m128 v2 = eg_load_be_daz_ps(q + 32);
        __m128 v3 = eg_load_be_daz_ps(q + 48);
        eg_normalize4_inreg(&v0, &v1, &v2, &v3);
        eg_store_be_ps(q + 0, v0);
        eg_store_be_ps(q + 16, v1);
        eg_store_be_ps(q + 32, v2);
        eg_store_be_ps(q + 48, v3);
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
    float   sx[EG_SV_CACHE_CAP];
    float   sy[EG_SV_CACHE_CAP];
    int32_t ix[EG_SV_CACHE_CAP];
    int32_t iy[EG_SV_CACHE_CAP];
    uint8_t fl[EG_SV_CACHE_CAP];
} EgScreenCache;

#if defined(ACV_EDGE_AVX2_DISPATCH)
EG_INLINE EG_AVX2_TARGET __m256 eg_load_be_daz_ps256(const uint8_t* p)
{
    const __m256i bswap = _mm256_setr_epi8(
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12,
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m256i exp_m = _mm256_set1_epi32(0x7F800000);
    const __m256i zero  = _mm256_setzero_si256();
    __m256i v = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)p), bswap);
    v = _mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_and_si256(v, exp_m), zero), v);
    return _mm256_castsi256_ps(v);
}

EG_INLINE EG_AVX2_TARGET void eg_store_be_ps256(uint8_t* p, __m256 v)
{
    const __m256i bswap = _mm256_setr_epi8(
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12,
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m256i exp_m = _mm256_set1_epi32(0x7F800000);
    const __m256i zero  = _mm256_setzero_si256();
    __m256i iv = _mm256_castps_si256(v);
    __m256i nz = _mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_and_si256(iv, exp_m), zero), iv);
    _mm256_storeu_si256((__m256i*)p, _mm256_shuffle_epi8(nz, bswap));
}

EG_INLINE EG_AVX2_TARGET void eg_store_be_si256(uint8_t* p, __m256i v)
{
    const __m256i bswap = _mm256_setr_epi8(
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12,
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    _mm256_storeu_si256((__m256i*)p, _mm256_shuffle_epi8(v, bswap));
}

EG_INLINE EG_AVX2_TARGET __m256i eg_exp255_mask256(__m256 v)
{
    const __m256i exp_m = _mm256_set1_epi32(0x7F800000);
    return _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_castps_si256(v), exp_m), exp_m);
}

EG_INLINE EG_AVX2_TARGET __m256 eg_pair_ps(__m128 lo, __m128 hi)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1);
}

EG_INLINE EG_AVX2_TARGET __m256i eg_cflts_sat_ps256(__m256 v)
{
    const __m256 vmax = _mm256_set1_ps(2147483648.0f);
    __m256i r = _mm256_cvttps_epi32(v);
    __m256i hi = _mm256_castps_si256(_mm256_cmp_ps(v, vmax, _CMP_NLT_UQ));
    return _mm256_blendv_epi8(r, _mm256_set1_epi32(0x7FFFFFFF), hi);
}

EG_INLINE EG_AVX2_TARGET void eg_transpose4x4_256(__m256* r0, __m256* r1, __m256* r2, __m256* r3)
{
    __m256 t0 = _mm256_unpacklo_ps(*r0, *r1);
    __m256 t1 = _mm256_unpackhi_ps(*r0, *r1);
    __m256 t2 = _mm256_unpacklo_ps(*r2, *r3);
    __m256 t3 = _mm256_unpackhi_ps(*r2, *r3);
    *r0 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(1, 0, 1, 0));
    *r1 = _mm256_shuffle_ps(t0, t2, _MM_SHUFFLE(3, 2, 3, 2));
    *r2 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(1, 0, 1, 0));
    *r3 = _mm256_shuffle_ps(t1, t3, _MM_SHUFFLE(3, 2, 3, 2));
}

EG_INLINE EG_AVX2_TARGET void eg_normalize8_inreg_safe_avx2(__m256* v0, __m256* v1, __m256* v2, __m256* v3)
{
    const __m256 zero  = _mm256_setzero_ps();
    const __m256 one   = _mm256_set1_ps(1.0f);
    const __m256 half  = _mm256_set1_ps(0.5f);
    const __m256 three = _mm256_set1_ps(3.0f);
    __m256 x = *v0, y = *v1, z = *v2, w = *v3;
    eg_transpose4x4_256(&x, &y, &z, &w);
    __m256 d2 = _mm256_fmadd_ps(z, z, _mm256_fmadd_ps(y, y, _mm256_mul_ps(x, x)));
    __m256 valid = _mm256_cmp_ps(d2, zero, _CMP_GT_OQ);
    __m256 safe_d2 = _mm256_or_ps(_mm256_and_ps(valid, d2), _mm256_andnot_ps(valid, one));
    __m256 inv = _mm256_rsqrt_ps(safe_d2);
    inv = _mm256_mul_ps(_mm256_mul_ps(inv, half), _mm256_fnmadd_ps(_mm256_mul_ps(safe_d2, inv), inv, three));
    inv = _mm256_and_ps(inv, valid);
    x = _mm256_mul_ps(x, inv);
    y = _mm256_mul_ps(y, inv);
    z = _mm256_mul_ps(z, inv);
    eg_transpose4x4_256(&x, &y, &z, &w);
    *v0 = x; *v1 = y; *v2 = z; *v3 = w;
}

/* 8-vertex AVX2+FMA inner loop for edge_xform_core. Returns processed vertex count (multiple of 8),
 * or ~0u if a vertex triggers fallback (near-zero W or exp == 255). */
EG_AVX2_TARGET
static uint32_t edge_xform_loop_avx2(
    const uint8_t* src, uint8_t* dst, uint32_t n_verts,
    __m128 mr0, __m128 mr1, __m128 mr2, __m128 mr3,
    float scaleX, float scaleY, float scaleZ,
    float offX, float offY, float offZ,
    float minX, float maxX, float minY, float maxY, float minZ, float maxZ,
    float cull_scale, int nz_scale, int do_ls_store,
    EgScreenCache* out_sv, uint32_t out_sv_cap)
{
    const __m256 m00 = _mm256_broadcastss_ps(mr0);
    const __m256 m01 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(1,1,1,1)));
    const __m256 m02 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(2,2,2,2)));
    const __m256 m03 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(3,3,3,3)));
    const __m256 m10 = _mm256_broadcastss_ps(mr1);
    const __m256 m11 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(1,1,1,1)));
    const __m256 m12 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(2,2,2,2)));
    const __m256 m13 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(3,3,3,3)));
    const __m256 m20 = _mm256_broadcastss_ps(mr2);
    const __m256 m21 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(1,1,1,1)));
    const __m256 m22 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(2,2,2,2)));
    const __m256 m23 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(3,3,3,3)));
    const __m256 m30 = _mm256_broadcastss_ps(mr3);
    const __m256 m31 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(1,1,1,1)));
    const __m256 m32 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(2,2,2,2)));
    const __m256 m33 = _mm256_broadcastss_ps(_mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(3,3,3,3)));

    const __m256 v_sx = _mm256_set1_ps(scaleX), v_sy = _mm256_set1_ps(scaleY), v_sz = _mm256_set1_ps(scaleZ);
    const __m256 v_ox = _mm256_set1_ps(offX),   v_oy = _mm256_set1_ps(offY),   v_oz = _mm256_set1_ps(offZ);
    const __m256 v_minX = _mm256_set1_ps(minX), v_maxX = _mm256_set1_ps(maxX);
    const __m256 v_minY = _mm256_set1_ps(minY), v_maxY = _mm256_set1_ps(maxY);
    const __m256 v_minZ = _mm256_set1_ps(minZ), v_maxZ = _mm256_set1_ps(maxZ);
    const __m256 v_zero = _mm256_setzero_ps();
    const __m256 v_one  = _mm256_set1_ps(1.0f);
    const __m256 v_abs  = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
    const __m256 v_eps  = _mm256_set1_ps(1e-20f);
    const __m256i v_nz  = _mm256_set1_epi32((int)0x80000000u);
    const __m256 v_cs   = _mm256_set1_ps(cull_scale);
    const __m256 v_half = _mm256_set1_ps(0.5f);

    uint32_t i = 0u;
    for (; i + 8u <= n_verts; i += 8u) {
        const uint8_t* sp = src + i * 16u;
        __m256 q0 = eg_load_be_daz_ps256(sp +  0); /* [v0 | v1] */
        __m256 q1 = eg_load_be_daz_ps256(sp + 32); /* [v2 | v3] */
        __m256 q2 = eg_load_be_daz_ps256(sp + 64); /* [v4 | v5] */
        __m256 q3 = eg_load_be_daz_ps256(sp + 96); /* [v6 | v7] */
        __m256 vx = _mm256_permute2f128_ps(q0, q2, 0x20); /* [v0 | v4] */
        __m256 vy = _mm256_permute2f128_ps(q0, q2, 0x31); /* [v1 | v5] */
        __m256 vz = _mm256_permute2f128_ps(q1, q3, 0x20); /* [v2 | v6] */
        __m256 vw = _mm256_permute2f128_ps(q1, q3, 0x31); /* [v3 | v7] */
        eg_transpose4x4_256(&vx, &vy, &vz, &vw);

        __m256 cx = _mm256_fmadd_ps(vz, m02, _mm256_fmadd_ps(vy, m01, _mm256_fmadd_ps(vx, m00, m03)));
        __m256 cy = _mm256_fmadd_ps(vz, m12, _mm256_fmadd_ps(vy, m11, _mm256_fmadd_ps(vx, m10, m13)));
        __m256 cz = _mm256_fmadd_ps(vz, m22, _mm256_fmadd_ps(vy, m21, _mm256_fmadd_ps(vx, m20, m23)));
        __m256 cw = _mm256_fmadd_ps(vz, m32, _mm256_fmadd_ps(vy, m31, _mm256_fmadd_ps(vx, m30, m33)));

        __m256 abs_cw = _mm256_and_ps(cw, v_abs);
        __m256 inv_absw = _mm256_div_ps(v_one, abs_cw);
        __m256 sx = _mm256_fmadd_ps(_mm256_mul_ps(cx, inv_absw), v_sx, v_ox);
        __m256 sy = _mm256_fmadd_ps(_mm256_mul_ps(cy, inv_absw), v_sy, v_oy);
        __m256 sz = _mm256_fmadd_ps(_mm256_mul_ps(cz, inv_absw), v_sz, v_oz);

        __m256i bad = _mm256_or_si256(
            _mm256_castps_si256(_mm256_cmp_ps(abs_cw, v_eps, _CMP_LT_OQ)),
            _mm256_or_si256(
                _mm256_or_si256(eg_exp255_mask256(vx), _mm256_or_si256(eg_exp255_mask256(vy), eg_exp255_mask256(vz))),
                _mm256_or_si256(eg_exp255_mask256(cw),
                    _mm256_or_si256(eg_exp255_mask256(sx), _mm256_or_si256(eg_exp255_mask256(sy), eg_exp255_mask256(sz))))));
        if (__builtin_expect(!nz_scale, 0)) {
            bad = _mm256_or_si256(bad, _mm256_or_si256(eg_exp255_mask256(cx),
                                                       _mm256_or_si256(eg_exp255_mask256(cy), eg_exp255_mask256(cz))));
        }
        if (__builtin_expect(_mm256_movemask_epi8(bad) != 0, 0)) {
            return ~0u;
        }

        __m256i isx = _mm256_castps_si256(sx);
        __m256i isy = _mm256_castps_si256(sy);
        isx = _mm256_andnot_si256(_mm256_cmpeq_epi32(isx, v_nz), isx);
        isy = _mm256_andnot_si256(_mm256_cmpeq_epi32(isy, v_nz), isy);

        __m256i flv = _mm256_or_si256(
            _mm256_or_si256(
                _mm256_or_si256(
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(sx, v_maxX, _CMP_GT_OQ)), _mm256_set1_epi32(0x80)),
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(v_minX, sx, _CMP_GT_OQ)), _mm256_set1_epi32(0x40))),
                _mm256_or_si256(
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(sy, v_maxY, _CMP_GT_OQ)), _mm256_set1_epi32(0x20)),
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(v_minY, sy, _CMP_GT_OQ)), _mm256_set1_epi32(0x10)))),
            _mm256_or_si256(
                _mm256_or_si256(
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(sz, v_maxZ, _CMP_GT_OQ)), _mm256_set1_epi32(0x08)),
                    _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(v_minZ, sz, _CMP_GT_OQ)), _mm256_set1_epi32(0x04))),
                _mm256_and_si256(_mm256_castps_si256(_mm256_cmp_ps(cw, v_zero, _CMP_GT_OQ)), _mm256_set1_epi32(0x02))));

        if (out_sv && i + 8u <= out_sv_cap) {
            const __m256 fsx = _mm256_castsi256_ps(isx);
            const __m256 fsy = _mm256_castsi256_ps(isy);
            _mm256_storeu_ps(&out_sv->sx[i], fsx);
            _mm256_storeu_ps(&out_sv->sy[i], fsy);
            _mm256_storeu_si256((__m256i*)&out_sv->ix[i], eg_cflts_sat_ps256(_mm256_fmadd_ps(fsx, v_cs, v_half)));
            _mm256_storeu_si256((__m256i*)&out_sv->iy[i], eg_cflts_sat_ps256(_mm256_fmadd_ps(fsy, v_cs, v_half)));
            __m256i p16 = _mm256_packus_epi32(flv, flv);
            __m128i lo16 = _mm256_castsi256_si128(p16);
            __m128i hi16 = _mm256_extracti128_si256(p16, 1);
            __m128i p8 = _mm_packus_epi16(_mm_unpacklo_epi64(lo16, hi16), _mm_setzero_si128());
            _mm_storel_epi64((__m128i*)&out_sv->fl[i], p8);
        }

        if (do_ls_store) {
            __m256 r0 = _mm256_castsi256_ps(isx);
            __m256 r1 = _mm256_castsi256_ps(isy);
            __m256 r2 = _mm256_castsi256_ps(flv);
            __m256 r3 = v_zero;
            eg_transpose4x4_256(&r0, &r1, &r2, &r3);
            __m256 o0 = _mm256_permute2f128_ps(r0, r1, 0x20); /* [out0 | out1] */
            __m256 o1 = _mm256_permute2f128_ps(r2, r3, 0x20); /* [out2 | out3] */
            __m256 o2 = _mm256_permute2f128_ps(r0, r1, 0x31); /* [out4 | out5] */
            __m256 o3 = _mm256_permute2f128_ps(r2, r3, 0x31); /* [out6 | out7] */
            uint8_t* dp = dst + i * 16u;
            eg_store_be_si256(dp +  0, _mm256_castps_si256(o0));
            eg_store_be_si256(dp + 32, _mm256_castps_si256(o1));
            eg_store_be_si256(dp + 64, _mm256_castps_si256(o2));
            eg_store_be_si256(dp + 96, _mm256_castps_si256(o3));
        }
    }
    return i;
}
#endif

static int edge_xform_core(spu_context* ctx, uint32_t eg, EgScreenCache* out_sv, uint32_t out_sv_cap, float cull_scale, int skip_ls_store)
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

    /* Load 3x4 localToWorld (eg+0xA0..0xCF) and 4x4 viewProjection (eg+0xE0..0x11F)
     * and compute M = VP * L (with implicit L row 3 = {0,0,0,1}) in exact SPU FMA order. */
#if defined(ACV_EDGE_SSE)
    __m128 l0 = eg_load_be_daz_ps(ls + eg + 0xA0u);
    __m128 l1 = eg_load_be_daz_ps(ls + eg + 0xB0u);
    __m128 l2 = eg_load_be_daz_ps(ls + eg + 0xC0u);
    __m128 vp0 = eg_load_be_daz_ps(ls + eg + 0xE0u);
    __m128 vp1 = eg_load_be_daz_ps(ls + eg + 0xF0u);
    __m128 vp2 = eg_load_be_daz_ps(ls + eg + 0x100u);
    __m128 vp3 = eg_load_be_daz_ps(ls + eg + 0x110u);
    const __m128 mask_w = _mm_castsi128_ps(_mm_setr_epi32(0, 0, 0, -1));
    __m128 mr0 = eg_fmadd_ps(_mm_shuffle_ps(vp0, vp0, _MM_SHUFFLE(2,2,2,2)), l2,
                 eg_fmadd_ps(_mm_shuffle_ps(vp0, vp0, _MM_SHUFFLE(1,1,1,1)), l1,
                 eg_fmadd_ps(_mm_shuffle_ps(vp0, vp0, _MM_SHUFFLE(0,0,0,0)), l0, _mm_and_ps(vp0, mask_w))));
    __m128 mr1 = eg_fmadd_ps(_mm_shuffle_ps(vp1, vp1, _MM_SHUFFLE(2,2,2,2)), l2,
                 eg_fmadd_ps(_mm_shuffle_ps(vp1, vp1, _MM_SHUFFLE(1,1,1,1)), l1,
                 eg_fmadd_ps(_mm_shuffle_ps(vp1, vp1, _MM_SHUFFLE(0,0,0,0)), l0, _mm_and_ps(vp1, mask_w))));
    __m128 mr2 = eg_fmadd_ps(_mm_shuffle_ps(vp2, vp2, _MM_SHUFFLE(2,2,2,2)), l2,
                 eg_fmadd_ps(_mm_shuffle_ps(vp2, vp2, _MM_SHUFFLE(1,1,1,1)), l1,
                 eg_fmadd_ps(_mm_shuffle_ps(vp2, vp2, _MM_SHUFFLE(0,0,0,0)), l0, _mm_and_ps(vp2, mask_w))));
    __m128 mr3 = eg_fmadd_ps(_mm_shuffle_ps(vp3, vp3, _MM_SHUFFLE(2,2,2,2)), l2,
                 eg_fmadd_ps(_mm_shuffle_ps(vp3, vp3, _MM_SHUFFLE(1,1,1,1)), l1,
                 eg_fmadd_ps(_mm_shuffle_ps(vp3, vp3, _MM_SHUFFLE(0,0,0,0)), l0, _mm_and_ps(vp3, mask_w))));
    __m128i mbad = _mm_or_si128(
        _mm_or_si128(_mm_or_si128(eg_exp255_mask(l0), eg_exp255_mask(l1)), eg_exp255_mask(l2)),
        _mm_or_si128(_mm_or_si128(eg_exp255_mask(vp0), eg_exp255_mask(vp1)),
                     _mm_or_si128(eg_exp255_mask(vp2), eg_exp255_mask(vp3))));
    mbad = _mm_or_si128(mbad,
        _mm_or_si128(_mm_or_si128(eg_exp255_mask(mr0), eg_exp255_mask(mr1)),
                     _mm_or_si128(eg_exp255_mask(mr2), eg_exp255_mask(mr3))));
    if (__builtin_expect(_mm_movemask_epi8(mbad) != 0, 0)) return 0;
#else
    float L[3][4], VP[4][4], M[4][4];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            L[r][c] = eg_bef32(ls + eg + 0xA0u + (uint32_t)(r * 16 + c * 4));
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++)
            VP[r][c] = eg_bef32(ls + eg + 0xE0u + (uint32_t)(r * 16 + c * 4));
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
#endif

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
    const int do_ls_store = !(skip_ls_store && out_sv && n_verts <= out_sv_cap && in_ls != out_ls);

#if defined(ACV_EDGE_SSE)
    const __m128 m00 = _mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(0,0,0,0));
    const __m128 m01 = _mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(1,1,1,1));
    const __m128 m02 = _mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(2,2,2,2));
    const __m128 m03 = _mm_shuffle_ps(mr0, mr0, _MM_SHUFFLE(3,3,3,3));
    const __m128 m10 = _mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(0,0,0,0));
    const __m128 m11 = _mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(1,1,1,1));
    const __m128 m12 = _mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(2,2,2,2));
    const __m128 m13 = _mm_shuffle_ps(mr1, mr1, _MM_SHUFFLE(3,3,3,3));
    const __m128 m20 = _mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(0,0,0,0));
    const __m128 m21 = _mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(1,1,1,1));
    const __m128 m22 = _mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(2,2,2,2));
    const __m128 m23 = _mm_shuffle_ps(mr2, mr2, _MM_SHUFFLE(3,3,3,3));
    const __m128 m30 = _mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(0,0,0,0));
    const __m128 m31 = _mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(1,1,1,1));
    const __m128 m32 = _mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(2,2,2,2));
    const __m128 m33 = _mm_shuffle_ps(mr3, mr3, _MM_SHUFFLE(3,3,3,3));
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
    const __m128 v_cs   = _mm_set1_ps(cull_scale);
    const __m128 v_half = _mm_set1_ps(0.5f);

    /* If transforming in-place (in_ls == out_ls), preflight all inputs, W, and extended-exponent
     * overflows before writing any output so fallback to lifted code is 100% atomic. */
    if (__builtin_expect(do_ls_store && in_ls == out_ls, 0)) {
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

    const int nz_scale = (scaleX != 0.0f && scaleY != 0.0f && scaleZ != 0.0f);
    uint32_t i = 0u;
#if defined(ACV_EDGE_AVX2_DISPATCH)
    if (__builtin_expect(n_verts >= 8u && eg_has_avx2_fma(), 1)) {
        i = edge_xform_loop_avx2(src, dst, n_verts, mr0, mr1, mr2, mr3,
                                 scaleX, scaleY, scaleZ, offX, offY, offZ,
                                 minX, maxX, minY, maxY, minZ, maxZ,
                                 cull_scale, nz_scale, do_ls_store, out_sv, out_sv_cap);
        if (__builtin_expect(i == ~0u, 0)) return 0;
    }
#endif
    for (; i < n_verts; i += 4u) {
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
        __m128 inv_absw = _mm_div_ps(v_one, abs_cw);
        __m128 sx = eg_fmadd_ps(_mm_mul_ps(cx, inv_absw), v_sx, v_ox);
        __m128 sy = eg_fmadd_ps(_mm_mul_ps(cy, inv_absw), v_sy, v_oy);
        __m128 sz = eg_fmadd_ps(_mm_mul_ps(cz, inv_absw), v_sz, v_oz);

        /* Reject near-zero W, SPU extended-exponent inputs, or IEEE overflows in a single branch. */
        __m128i bad = _mm_or_si128(
            _mm_castps_si128(_mm_cmplt_ps(abs_cw, v_eps)),
            _mm_or_si128(
                _mm_or_si128(eg_exp255_mask(vx), _mm_or_si128(eg_exp255_mask(vy), eg_exp255_mask(vz))),
                _mm_or_si128(eg_exp255_mask(cw),
                    _mm_or_si128(eg_exp255_mask(sx), _mm_or_si128(eg_exp255_mask(sy), eg_exp255_mask(sz))))));
        if (__builtin_expect(!nz_scale, 0)) {
            bad = _mm_or_si128(bad, _mm_or_si128(eg_exp255_mask(cx),
                                                 _mm_or_si128(eg_exp255_mask(cy), eg_exp255_mask(cz))));
        }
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
            _mm_storeu_ps(&out_sv->sx[i], fsx);
            _mm_storeu_ps(&out_sv->sy[i], fsy);
            _mm_storeu_si128((__m128i*)&out_sv->ix[i], eg_cflts_sat_ps(eg_fmadd_ps(fsx, v_cs, v_half)));
            _mm_storeu_si128((__m128i*)&out_sv->iy[i], eg_cflts_sat_ps(eg_fmadd_ps(fsy, v_cs, v_half)));
            __m128i p16 = _mm_packs_epi32(flv, flv);
            __m128i p8  = _mm_packus_epi16(p16, p16);
            uint32_t fl4 = (uint32_t)_mm_cvtsi128_si32(p8);
            memcpy(&out_sv->fl[i], &fl4, 4u);
        }

        if (do_ls_store) {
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
            out_sv->fl[i] = (uint8_t)fl;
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

    if (!edge_xform_core(ctx, eg, NULL, 0u, 1.0f, 0)) return 0;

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
    __m128 r = eg_fmadd_ps(p2, m2, eg_fmadd_ps(p1, m1, eg_fmadd_ps(p, m0, t)));
    return _mm_blend_ps(r, p, 0x8); /* SPU lane 3 is always p.w (m0.w=1, m1.w=m2.w=t.w=0), even if exp==255 */
}

EG_INLINE __m128 eg_xform_vec(__m128 v, __m128 m0, __m128 m1, __m128 m2)
{
    __m128 v1 = eg_rot1_xyz(v);
    __m128 v2 = eg_rot2_xyz(v);
    __m128 r = eg_fmadd_ps(v2, m2, eg_fmadd_ps(v1, m1, _mm_mul_ps(v, m0)));
    return _mm_blend_ps(r, v, 0x8); /* SPU lane 3 is always v.w (m0.w=1, m1.w=m2.w=0), even if exp==255 */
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
    if (__builtin_expect((_mm_movemask_epi8(bad) & 0x0FFF) != 0, 0))
        return eg_xform_pos_spu(p, m0, m1, m2, t);
    return r;
}

EG_INLINE __m128 eg_xform_vec_safe(__m128 v, __m128 m0, __m128 m1, __m128 m2)
{
    __m128 r = eg_xform_vec(v, m0, m1, m2);
    __m128i bad = _mm_or_si128(eg_exp255_mask(v), eg_exp255_mask(r));
    if (__builtin_expect((_mm_movemask_epi8(bad) & 0x0FFF) != 0, 0))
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
    const __m128 v_lim = _mm_set1_ps(1.0e9f);
    __m128i bad = _mm_or_si128(eg_exp255_mask(r->raw0),
                               _mm_or_si128(eg_exp255_mask(r->raw1), eg_exp255_mask(r->raw2)));
    __m128 big = _mm_or_ps(_mm_cmpgt_ps(_mm_and_ps(r->raw0, v_abs), v_lim),
                           _mm_or_ps(_mm_cmpgt_ps(_mm_and_ps(r->raw1, v_abs), v_lim),
                                     _mm_cmpgt_ps(_mm_and_ps(r->raw2, v_abs), v_lim)));
    return (_mm_movemask_epi8(bad) != 0) || (_mm_movemask_ps(big) != 0);
}

#if defined(ACV_EDGE_AVX2_DISPATCH)
typedef struct {
    __m256 m0, m1, m2, t;
} EgDiagMat256;

EG_INLINE EG_AVX2_TARGET __m256 eg_rot1_xyz256(__m256 v) { return _mm256_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
EG_INLINE EG_AVX2_TARGET __m256 eg_rot2_xyz256(__m256 v) { return _mm256_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }

EG_INLINE EG_AVX2_TARGET void eg_raw_to_diag256(__m256 raw0, __m256 raw1, __m256 raw2,
                                                __m256* out_m0, __m256* out_m1, __m256* out_m2, __m256* out_t)
{
    const __m256 one  = _mm256_set1_ps(1.0f);
    const __m256 zero = _mm256_setzero_ps();
    __m256 t01 = _mm256_unpackhi_ps(raw0, raw1);
    __m256 t2z = _mm256_unpackhi_ps(raw2, zero);
    *out_t  = _mm256_shuffle_ps(t01, t2z, _MM_SHUFFLE(3, 2, 3, 2));
    *out_m0 = _mm256_blend_ps(raw0, one, 0x88);
    *out_m1 = _mm256_blend_ps(raw1, zero, 0x88);
    *out_m2 = _mm256_blend_ps(raw2, zero, 0x88);
}

EG_INLINE EG_AVX2_TARGET void eg_diag_cofactor256(__m256 m0, __m256 m1, __m256 m2,
                                                  __m256* c0, __m256* c1, __m256* c2)
{
    __m256 m0_1 = eg_rot1_xyz256(m0), m0_2 = eg_rot2_xyz256(m0);
    __m256 m1_1 = eg_rot1_xyz256(m1), m1_2 = eg_rot2_xyz256(m1);
    __m256 m2_1 = eg_rot1_xyz256(m2), m2_2 = eg_rot2_xyz256(m2);
    *c0 = _mm256_fmsub_ps(m0_1, m0_2, _mm256_mul_ps(m2_2, m1_1));
    *c1 = _mm256_fmsub_ps(m1_2, m1_1, _mm256_mul_ps(m2_1, m0_2));
    *c2 = _mm256_fmsub_ps(m2_1, m2_2, _mm256_mul_ps(m1_2, m0_1));
}

EG_INLINE EG_AVX2_TARGET __m256 eg_xform_pos256(__m256 p, __m256 m0, __m256 m1, __m256 m2, __m256 t)
{
    __m256 p1 = eg_rot1_xyz256(p);
    __m256 p2 = eg_rot2_xyz256(p);
    __m256 r = _mm256_fmadd_ps(p2, m2, _mm256_fmadd_ps(p1, m1, _mm256_fmadd_ps(p, m0, t)));
    return _mm256_blend_ps(r, p, 0x88);
}

EG_INLINE EG_AVX2_TARGET __m256 eg_xform_vec256(__m256 v, __m256 m0, __m256 m1, __m256 m2)
{
    __m256 v1 = eg_rot1_xyz256(v);
    __m256 v2 = eg_rot2_xyz256(v);
    __m256 r = _mm256_fmadd_ps(v2, m2, _mm256_fmadd_ps(v1, m1, _mm256_mul_ps(v, m0)));
    return _mm256_blend_ps(r, v, 0x88);
}

static __attribute__((noinline)) void eg_skin_pos8_slow(uint8_t* p, const EgDiagMat* mat, const uint32_t b[8])
{
    for (uint32_t k = 0; k < 8u; k++) {
        __m128 v = eg_load_be_daz_ps(p + k * 16u);
        eg_store_be_ps(p + k * 16u, eg_xform_pos_safe(v, mat[b[k]].m0, mat[b[k]].m1, mat[b[k]].m2, mat[b[k]].t));
    }
}

static __attribute__((noinline)) void eg_skin_vec8_slow(uint8_t* p, const EgDiagMat* mat, const uint32_t b[8], int need_norm)
{
    __m128 r[8];
    for (uint32_t k = 0; k < 8u; k++) {
        __m128 v = eg_load_be_daz_ps(p + k * 16u);
        r[k] = eg_xform_vec_safe(v, mat[b[k]].m0, mat[b[k]].m1, mat[b[k]].m2);
    }
    if (need_norm) {
        eg_normalize4_inreg(&r[0], &r[1], &r[2], &r[3]);
        eg_normalize4_inreg(&r[4], &r[5], &r[6], &r[7]);
    }
    for (uint32_t k = 0; k < 8u; k++) eg_store_be_ps(p + k * 16u, r[k]);
}

static __attribute__((noinline)) void eg_skin_4bone_block8_slow(
    const EgDiagMatRaw* rmat, const uint8_t* idx_p, const uint8_t* wt_p,
    uint8_t* pos_p, uint8_t* norm_p, uint8_t* tang_p, uint8_t* bino_p,
    uint32_t base, int is_nonunif, int need_norm)
{
    const __m128i v_abs_m    = _mm_set1_epi32(0x7FFFFFFF);
    const __m128i v_safe_lim = _mm_set1_epi32(0x4E800000);
    for (uint32_t half = 0; half < 2u; half++) {
        const uint32_t hbase = base + half * 64u;
        EgDiagMat bm[4], cm[4];
        __m128 wv[4];
        int ext[4] = { 0, 0, 0, 0 };
        for (uint32_t k = 0; k < 4u; k++) {
            const uint32_t off = hbase + k * 16u;
            const uint32_t i0 = idx_p[off + 3u], i1 = idx_p[off + 7u], i2 = idx_p[off + 11u], i3 = idx_p[off + 15u];
            const __m128 w = eg_load_be_daz_ps(wt_p + off);
            wv[k] = w;
            const __m128 w0 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(0,0,0,0));
            const __m128 w1 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(1,1,1,1));
            const __m128 w2 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(2,2,2,2));
            const __m128 w3 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(3,3,3,3));
            __m128 b0 = eg_fmadd_ps(w3, rmat[i3].raw0, eg_fmadd_ps(w2, rmat[i2].raw0, eg_fmadd_ps(w1, rmat[i1].raw0, _mm_mul_ps(w0, rmat[i0].raw0))));
            __m128 b1 = eg_fmadd_ps(w3, rmat[i3].raw1, eg_fmadd_ps(w2, rmat[i2].raw1, eg_fmadd_ps(w1, rmat[i1].raw1, _mm_mul_ps(w0, rmat[i0].raw1))));
            __m128 b2 = eg_fmadd_ps(w3, rmat[i3].raw2, eg_fmadd_ps(w2, rmat[i2].raw2, eg_fmadd_ps(w1, rmat[i1].raw2, _mm_mul_ps(w0, rmat[i0].raw2))));
            __m128i bmax = _mm_max_epi32(
                _mm_max_epi32(_mm_and_si128(_mm_castps_si128(w), v_abs_m), _mm_and_si128(_mm_castps_si128(b0), v_abs_m)),
                _mm_max_epi32(_mm_and_si128(_mm_castps_si128(b1), v_abs_m), _mm_and_si128(_mm_castps_si128(b2), v_abs_m)));
            if (_mm_movemask_epi8(_mm_cmpgt_epi32(bmax, v_safe_lim)) != 0) {
                __m128i b_bad = _mm_or_si128(eg_exp255_mask(w),
                    _mm_or_si128(eg_exp255_mask(b0), _mm_or_si128(eg_exp255_mask(b1), eg_exp255_mask(b2))));
                if (_mm_movemask_epi8(b_bad) != 0) {
                    b0 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw0, rmat[i1].raw0, rmat[i2].raw0, rmat[i3].raw0);
                    b1 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw1, rmat[i1].raw1, rmat[i2].raw1, rmat[i3].raw1);
                    b2 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw2, rmat[i1].raw2, rmat[i2].raw2, rmat[i3].raw2);
                }
                ext[k] = 1;
            }
            eg_raw_to_diag(b0, b1, b2, &bm[k].m0, &bm[k].m1, &bm[k].m2, &bm[k].t);
            if (is_nonunif && norm_p) {
                eg_diag_cofactor_spu(bm[k].m0, bm[k].m1, bm[k].m2, &cm[k].m0, &cm[k].m1, &cm[k].m2);
                ext[k] = 1;
            }
        }
        {
            __m128 r[4];
            for (uint32_t k = 0; k < 4u; k++) {
                __m128 p = eg_load_be_daz_ps(pos_p + hbase + k * 16u);
                r[k] = ext[k] ? eg_xform_pos_spu(p, bm[k].m0, bm[k].m1, bm[k].m2, bm[k].t)
                              : eg_xform_pos_safe(p, bm[k].m0, bm[k].m1, bm[k].m2, bm[k].t);
                eg_store_be_ps(pos_p + hbase + k * 16u, r[k]);
            }
        }
        if (norm_p) {
            const EgDiagMat* nm = is_nonunif ? cm : bm;
            __m128 r[4];
            for (uint32_t k = 0; k < 4u; k++) {
                __m128 v = eg_load_be_daz_ps(norm_p + hbase + k * 16u);
                r[k] = ext[k] ? eg_xform_vec_spu(v, nm[k].m0, nm[k].m1, nm[k].m2)
                              : eg_xform_vec_safe(v, nm[k].m0, nm[k].m1, nm[k].m2);
            }
            if (need_norm) eg_normalize4_inreg(&r[0], &r[1], &r[2], &r[3]);
            for (uint32_t k = 0; k < 4u; k++) eg_store_be_ps(norm_p + hbase + k * 16u, r[k]);
        }
        if (tang_p) {
            __m128 r[4];
            for (uint32_t k = 0; k < 4u; k++) {
                r[k] = ext[k] ? eg_xform_vec_spu(wv[k], bm[k].m0, bm[k].m1, bm[k].m2)
                              : eg_xform_vec_safe(wv[k], bm[k].m0, bm[k].m1, bm[k].m2);
            }
            if (need_norm) eg_normalize4_inreg(&r[0], &r[1], &r[2], &r[3]);
            for (uint32_t k = 0; k < 4u; k++) eg_store_be_ps(tang_p + hbase + k * 16u, r[k]);
        }
        if (bino_p) {
            __m128 r[4];
            for (uint32_t k = 0; k < 4u; k++) {
                __m128 v = eg_load_be_daz_ps(bino_p + hbase + k * 16u);
                r[k] = ext[k] ? eg_xform_vec_spu(v, bm[k].m0, bm[k].m1, bm[k].m2)
                              : eg_xform_vec_safe(v, bm[k].m0, bm[k].m1, bm[k].m2);
            }
            if (need_norm) eg_normalize4_inreg(&r[0], &r[1], &r[2], &r[3]);
            for (uint32_t k = 0; k < 4u; k++) eg_store_be_ps(bino_p + hbase + k * 16u, r[k]);
        }
    }
}

EG_AVX2_TARGET
static __attribute__((noinline)) void edge_skin_single_mixed8_avx2(
    const EgDiagMat* dmat, const EgDiagMat* nmat, const uint32_t b[8],
    uint8_t* pos_p, uint8_t* norm_p, uint8_t* tang_p, uint8_t* bino_p,
    uint32_t base, int is_nonunif, int need_norm)
{
    const __m256i v_abs_m    = _mm256_set1_epi32(0x7FFFFFFF);
    const __m256i v_safe_lim = _mm256_set1_epi32(0x4E800000);
    EgDiagMat256 dm[4];
    for (uint32_t p = 0; p < 4u; p++) {
        const uint32_t ba = b[p * 2u], bb = b[p * 2u + 1u];
        dm[p].m0 = eg_pair_ps(dmat[ba].m0, dmat[bb].m0);
        dm[p].m1 = eg_pair_ps(dmat[ba].m1, dmat[bb].m1);
        dm[p].m2 = eg_pair_ps(dmat[ba].m2, dmat[bb].m2);
        dm[p].t  = eg_pair_ps(dmat[ba].t,  dmat[bb].t);
    }
    /* 1. Position stream */
    {
        const __m256 p0 = eg_load_be_daz_ps256(pos_p + base +  0u);
        const __m256 p1 = eg_load_be_daz_ps256(pos_p + base + 32u);
        const __m256 p2 = eg_load_be_daz_ps256(pos_p + base + 64u);
        const __m256 p3 = eg_load_be_daz_ps256(pos_p + base + 96u);
        __m256i vmax = _mm256_max_epi32(
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p0), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(p1), v_abs_m)),
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p2), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(p3), v_abs_m)));
        if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
            eg_skin_pos8_slow(pos_p + base, dmat, b);
        } else {
            eg_store_be_ps256(pos_p + base +  0u, eg_xform_pos256(p0, dm[0].m0, dm[0].m1, dm[0].m2, dm[0].t));
            eg_store_be_ps256(pos_p + base + 32u, eg_xform_pos256(p1, dm[1].m0, dm[1].m1, dm[1].m2, dm[1].t));
            eg_store_be_ps256(pos_p + base + 64u, eg_xform_pos256(p2, dm[2].m0, dm[2].m1, dm[2].m2, dm[2].t));
            eg_store_be_ps256(pos_p + base + 96u, eg_xform_pos256(p3, dm[3].m0, dm[3].m1, dm[3].m2, dm[3].t));
        }
    }
    /* 2. Normal stream */
    if (norm_p) {
        const __m256 v0 = eg_load_be_daz_ps256(norm_p + base +  0u);
        const __m256 v1 = eg_load_be_daz_ps256(norm_p + base + 32u);
        const __m256 v2 = eg_load_be_daz_ps256(norm_p + base + 64u);
        const __m256 v3 = eg_load_be_daz_ps256(norm_p + base + 96u);
        __m256i vmax = _mm256_max_epi32(
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
        if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
            eg_skin_vec8_slow(norm_p + base, nmat, b, need_norm);
        } else {
            __m256 r0, r1, r2, r3;
            if (is_nonunif) {
                r0 = eg_xform_vec256(v0, eg_pair_ps(nmat[b[0]].m0, nmat[b[1]].m0), eg_pair_ps(nmat[b[0]].m1, nmat[b[1]].m1), eg_pair_ps(nmat[b[0]].m2, nmat[b[1]].m2));
                r1 = eg_xform_vec256(v1, eg_pair_ps(nmat[b[2]].m0, nmat[b[3]].m0), eg_pair_ps(nmat[b[2]].m1, nmat[b[3]].m1), eg_pair_ps(nmat[b[2]].m2, nmat[b[3]].m2));
                r2 = eg_xform_vec256(v2, eg_pair_ps(nmat[b[4]].m0, nmat[b[5]].m0), eg_pair_ps(nmat[b[4]].m1, nmat[b[5]].m1), eg_pair_ps(nmat[b[4]].m2, nmat[b[5]].m2));
                r3 = eg_xform_vec256(v3, eg_pair_ps(nmat[b[6]].m0, nmat[b[7]].m0), eg_pair_ps(nmat[b[6]].m1, nmat[b[7]].m1), eg_pair_ps(nmat[b[6]].m2, nmat[b[7]].m2));
            } else {
                r0 = eg_xform_vec256(v0, dm[0].m0, dm[0].m1, dm[0].m2);
                r1 = eg_xform_vec256(v1, dm[1].m0, dm[1].m1, dm[1].m2);
                r2 = eg_xform_vec256(v2, dm[2].m0, dm[2].m1, dm[2].m2);
                r3 = eg_xform_vec256(v3, dm[3].m0, dm[3].m1, dm[3].m2);
            }
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(norm_p + base +  0u, r0);
            eg_store_be_ps256(norm_p + base + 32u, r1);
            eg_store_be_ps256(norm_p + base + 64u, r2);
            eg_store_be_ps256(norm_p + base + 96u, r3);
        }
    }
    /* 3. Tangent stream */
    if (tang_p) {
        const __m256 v0 = eg_load_be_daz_ps256(tang_p + base +  0u);
        const __m256 v1 = eg_load_be_daz_ps256(tang_p + base + 32u);
        const __m256 v2 = eg_load_be_daz_ps256(tang_p + base + 64u);
        const __m256 v3 = eg_load_be_daz_ps256(tang_p + base + 96u);
        __m256i vmax = _mm256_max_epi32(
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
        if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
            eg_skin_vec8_slow(tang_p + base, dmat, b, need_norm);
        } else {
            __m256 r0 = eg_xform_vec256(v0, dm[0].m0, dm[0].m1, dm[0].m2);
            __m256 r1 = eg_xform_vec256(v1, dm[1].m0, dm[1].m1, dm[1].m2);
            __m256 r2 = eg_xform_vec256(v2, dm[2].m0, dm[2].m1, dm[2].m2);
            __m256 r3 = eg_xform_vec256(v3, dm[3].m0, dm[3].m1, dm[3].m2);
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(tang_p + base +  0u, r0);
            eg_store_be_ps256(tang_p + base + 32u, r1);
            eg_store_be_ps256(tang_p + base + 64u, r2);
            eg_store_be_ps256(tang_p + base + 96u, r3);
        }
    }
    /* 4. Binormal stream */
    if (bino_p) {
        const __m256 v0 = eg_load_be_daz_ps256(bino_p + base +  0u);
        const __m256 v1 = eg_load_be_daz_ps256(bino_p + base + 32u);
        const __m256 v2 = eg_load_be_daz_ps256(bino_p + base + 64u);
        const __m256 v3 = eg_load_be_daz_ps256(bino_p + base + 96u);
        __m256i vmax = _mm256_max_epi32(
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
        if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
            eg_skin_vec8_slow(bino_p + base, dmat, b, need_norm);
        } else {
            __m256 r0 = eg_xform_vec256(v0, dm[0].m0, dm[0].m1, dm[0].m2);
            __m256 r1 = eg_xform_vec256(v1, dm[1].m0, dm[1].m1, dm[1].m2);
            __m256 r2 = eg_xform_vec256(v2, dm[2].m0, dm[2].m1, dm[2].m2);
            __m256 r3 = eg_xform_vec256(v3, dm[3].m0, dm[3].m1, dm[3].m2);
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(bino_p + base +  0u, r0);
            eg_store_be_ps256(bino_p + base + 32u, r1);
            eg_store_be_ps256(bino_p + base + 64u, r2);
            eg_store_be_ps256(bino_p + base + 96u, r3);
        }
    }
}

EG_AVX2_TARGET
static uint32_t edge_skin_single_avx2(
    const EgDiagMat* dmat, const EgDiagMat* nmat, const uint8_t* idx_p,
    uint8_t* pos_p, uint8_t* norm_p, uint8_t* tang_p, uint8_t* bino_p,
    uint32_t n_verts, int is_nonunif, int need_norm)
{
    const __m256i v_abs_m    = _mm256_set1_epi32(0x7FFFFFFF);
    const __m256i v_safe_lim = _mm256_set1_epi32(0x4E800000);
    uint32_t last_b = ~0u;
    __m256 um0 = _mm256_setzero_ps(), um1 = um0, um2 = um0, ut = um0;
    __m256 un0 = um0, un1 = um0, un2 = um0;
    uint32_t v = 0u;
    for (; v + 8u <= n_verts; v += 8u) {
        const uint32_t base = v * 16u;
        const uint32_t b0 = idx_p[base +   3u], b1 = idx_p[base +  19u];
        const uint32_t b2 = idx_p[base +  35u], b3 = idx_p[base +  51u];
        const uint32_t b4 = idx_p[base +  67u], b5 = idx_p[base +  83u];
        const uint32_t b6 = idx_p[base +  99u], b7 = idx_p[base + 115u];
        const uint32_t diff = (b0 ^ b1) | (b0 ^ b2) | (b0 ^ b3) | (b0 ^ b4) | (b0 ^ b5) | (b0 ^ b6) | (b0 ^ b7);
        if (__builtin_expect(diff != 0u, 0)) {
            const uint32_t b[8] = { b0, b1, b2, b3, b4, b5, b6, b7 };
            edge_skin_single_mixed8_avx2(dmat, nmat, b, pos_p, norm_p, tang_p, bino_p,
                                         base, is_nonunif, need_norm);
            continue;
        }
        /* Fast uniform-bone path: 1 broadcast matrix stays live in 4 YMM regs across
         * all streams and consecutive blocks (zero stack spills, zero per-pair inserts). */
        if (b0 != last_b) {
            last_b = b0;
            um0 = eg_pair_ps(dmat[b0].m0, dmat[b0].m0);
            um1 = eg_pair_ps(dmat[b0].m1, dmat[b0].m1);
            um2 = eg_pair_ps(dmat[b0].m2, dmat[b0].m2);
            ut  = eg_pair_ps(dmat[b0].t,  dmat[b0].t);
            if (is_nonunif && norm_p) {
                un0 = eg_pair_ps(nmat[b0].m0, nmat[b0].m0);
                un1 = eg_pair_ps(nmat[b0].m1, nmat[b0].m1);
                un2 = eg_pair_ps(nmat[b0].m2, nmat[b0].m2);
            }
        }
        /* 1. Position stream */
        {
            const __m256 p0 = eg_load_be_daz_ps256(pos_p + base +  0u);
            const __m256 p1 = eg_load_be_daz_ps256(pos_p + base + 32u);
            const __m256 p2 = eg_load_be_daz_ps256(pos_p + base + 64u);
            const __m256 p3 = eg_load_be_daz_ps256(pos_p + base + 96u);
            __m256i vmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(p1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(p3), v_abs_m)));
            if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
                const uint32_t b[8] = { b0, b0, b0, b0, b0, b0, b0, b0 };
                eg_skin_pos8_slow(pos_p + base, dmat, b);
            } else {
                eg_store_be_ps256(pos_p + base +  0u, eg_xform_pos256(p0, um0, um1, um2, ut));
                eg_store_be_ps256(pos_p + base + 32u, eg_xform_pos256(p1, um0, um1, um2, ut));
                eg_store_be_ps256(pos_p + base + 64u, eg_xform_pos256(p2, um0, um1, um2, ut));
                eg_store_be_ps256(pos_p + base + 96u, eg_xform_pos256(p3, um0, um1, um2, ut));
            }
        }
        /* 2. Normal stream */
        if (norm_p) {
            const __m256 v0 = eg_load_be_daz_ps256(norm_p + base +  0u);
            const __m256 v1 = eg_load_be_daz_ps256(norm_p + base + 32u);
            const __m256 v2 = eg_load_be_daz_ps256(norm_p + base + 64u);
            const __m256 v3 = eg_load_be_daz_ps256(norm_p + base + 96u);
            __m256i vmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
            if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
                const uint32_t b[8] = { b0, b0, b0, b0, b0, b0, b0, b0 };
                eg_skin_vec8_slow(norm_p + base, nmat, b, need_norm);
            } else {
                const __m256 m0 = is_nonunif ? un0 : um0;
                const __m256 m1 = is_nonunif ? un1 : um1;
                const __m256 m2 = is_nonunif ? un2 : um2;
                __m256 r0 = eg_xform_vec256(v0, m0, m1, m2);
                __m256 r1 = eg_xform_vec256(v1, m0, m1, m2);
                __m256 r2 = eg_xform_vec256(v2, m0, m1, m2);
                __m256 r3 = eg_xform_vec256(v3, m0, m1, m2);
                if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
                eg_store_be_ps256(norm_p + base +  0u, r0);
                eg_store_be_ps256(norm_p + base + 32u, r1);
                eg_store_be_ps256(norm_p + base + 64u, r2);
                eg_store_be_ps256(norm_p + base + 96u, r3);
            }
        }
        /* 3. Tangent stream */
        if (tang_p) {
            const __m256 v0 = eg_load_be_daz_ps256(tang_p + base +  0u);
            const __m256 v1 = eg_load_be_daz_ps256(tang_p + base + 32u);
            const __m256 v2 = eg_load_be_daz_ps256(tang_p + base + 64u);
            const __m256 v3 = eg_load_be_daz_ps256(tang_p + base + 96u);
            __m256i vmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
            if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
                const uint32_t b[8] = { b0, b0, b0, b0, b0, b0, b0, b0 };
                eg_skin_vec8_slow(tang_p + base, dmat, b, need_norm);
            } else {
                __m256 r0 = eg_xform_vec256(v0, um0, um1, um2);
                __m256 r1 = eg_xform_vec256(v1, um0, um1, um2);
                __m256 r2 = eg_xform_vec256(v2, um0, um1, um2);
                __m256 r3 = eg_xform_vec256(v3, um0, um1, um2);
                if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
                eg_store_be_ps256(tang_p + base +  0u, r0);
                eg_store_be_ps256(tang_p + base + 32u, r1);
                eg_store_be_ps256(tang_p + base + 64u, r2);
                eg_store_be_ps256(tang_p + base + 96u, r3);
            }
        }
        /* 4. Binormal stream */
        if (bino_p) {
            const __m256 v0 = eg_load_be_daz_ps256(bino_p + base +  0u);
            const __m256 v1 = eg_load_be_daz_ps256(bino_p + base + 32u);
            const __m256 v2 = eg_load_be_daz_ps256(bino_p + base + 64u);
            const __m256 v3 = eg_load_be_daz_ps256(bino_p + base + 96u);
            __m256i vmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(v2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(v3), v_abs_m)));
            if (__builtin_expect((_mm256_movemask_epi8(_mm256_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF0FFF) != 0, 0)) {
                const uint32_t b[8] = { b0, b0, b0, b0, b0, b0, b0, b0 };
                eg_skin_vec8_slow(bino_p + base, dmat, b, need_norm);
            } else {
                __m256 r0 = eg_xform_vec256(v0, um0, um1, um2);
                __m256 r1 = eg_xform_vec256(v1, um0, um1, um2);
                __m256 r2 = eg_xform_vec256(v2, um0, um1, um2);
                __m256 r3 = eg_xform_vec256(v3, um0, um1, um2);
                if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
                eg_store_be_ps256(bino_p + base +  0u, r0);
                eg_store_be_ps256(bino_p + base + 32u, r1);
                eg_store_be_ps256(bino_p + base + 64u, r2);
                eg_store_be_ps256(bino_p + base + 96u, r3);
            }
        }
    }
    return v;
}

EG_AVX2_TARGET
static uint32_t edge_skin_4bone_avx2(
    const EgDiagMatRaw* rmat, const uint8_t* idx_p, const uint8_t* wt_p,
    uint8_t* pos_p, uint8_t* norm_p, uint8_t* tang_p, uint8_t* bino_p,
    uint32_t n_verts, int is_nonunif, int need_norm)
{
    const __m256i v_abs_m    = _mm256_set1_epi32(0x7FFFFFFF);
    const __m256i v_safe_lim = _mm256_set1_epi32(0x4E800000);
    uint32_t v = 0u;
    for (; v + 8u <= n_verts; v += 8u) {
        const uint32_t base = v * 16u;
        EgDiagMat256 bm[4], cm[4];
        __m256 wv[4];
        __m256i bmax_all = _mm256_setzero_si256();
        for (uint32_t p = 0; p < 4u; p++) {
            const uint32_t off0 = base + p * 32u;
            const uint32_t off1 = off0 + 16u;
            const uint32_t a0 = idx_p[off0 + 3u], a1 = idx_p[off0 + 7u], a2 = idx_p[off0 + 11u], a3 = idx_p[off0 + 15u];
            const uint32_t c0 = idx_p[off1 + 3u], c1 = idx_p[off1 + 7u], c2 = idx_p[off1 + 11u], c3 = idx_p[off1 + 15u];
            const __m256 w = eg_load_be_daz_ps256(wt_p + off0);
            wv[p] = w;
            const __m256 w0 = _mm256_shuffle_ps(w, w, _MM_SHUFFLE(0,0,0,0));
            const __m256 w1 = _mm256_shuffle_ps(w, w, _MM_SHUFFLE(1,1,1,1));
            const __m256 w2 = _mm256_shuffle_ps(w, w, _MM_SHUFFLE(2,2,2,2));
            const __m256 w3 = _mm256_shuffle_ps(w, w, _MM_SHUFFLE(3,3,3,3));
            __m256 b0 = _mm256_fmadd_ps(w3, eg_pair_ps(rmat[a3].raw0, rmat[c3].raw0),
                        _mm256_fmadd_ps(w2, eg_pair_ps(rmat[a2].raw0, rmat[c2].raw0),
                        _mm256_fmadd_ps(w1, eg_pair_ps(rmat[a1].raw0, rmat[c1].raw0),
                                        _mm256_mul_ps(w0, eg_pair_ps(rmat[a0].raw0, rmat[c0].raw0)))));
            __m256 b1 = _mm256_fmadd_ps(w3, eg_pair_ps(rmat[a3].raw1, rmat[c3].raw1),
                        _mm256_fmadd_ps(w2, eg_pair_ps(rmat[a2].raw1, rmat[c2].raw1),
                        _mm256_fmadd_ps(w1, eg_pair_ps(rmat[a1].raw1, rmat[c1].raw1),
                                        _mm256_mul_ps(w0, eg_pair_ps(rmat[a0].raw1, rmat[c0].raw1)))));
            __m256 b2 = _mm256_fmadd_ps(w3, eg_pair_ps(rmat[a3].raw2, rmat[c3].raw2),
                        _mm256_fmadd_ps(w2, eg_pair_ps(rmat[a2].raw2, rmat[c2].raw2),
                        _mm256_fmadd_ps(w1, eg_pair_ps(rmat[a1].raw2, rmat[c1].raw2),
                                        _mm256_mul_ps(w0, eg_pair_ps(rmat[a0].raw2, rmat[c0].raw2)))));
            bmax_all = _mm256_max_epi32(bmax_all, _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(w), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(b0), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(b1), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(b2), v_abs_m))));
            eg_raw_to_diag256(b0, b1, b2, &bm[p].m0, &bm[p].m1, &bm[p].m2, &bm[p].t);
            if (is_nonunif && norm_p) {
                eg_diag_cofactor256(bm[p].m0, bm[p].m1, bm[p].m2, &cm[p].m0, &cm[p].m1, &cm[p].m2);
                bmax_all = _mm256_max_epi32(bmax_all, _mm256_max_epi32(
                    _mm256_and_si256(_mm256_castps_si256(cm[p].m0), v_abs_m),
                    _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(cm[p].m1), v_abs_m),
                                     _mm256_and_si256(_mm256_castps_si256(cm[p].m2), v_abs_m))));
            }
        }
        /* Pre-load all 4 streams' safe-range checks before mutating LS if any blend/input is exceptional. */
        const __m256 p0 = eg_load_be_daz_ps256(pos_p + base +  0u);
        const __m256 p1 = eg_load_be_daz_ps256(pos_p + base + 32u);
        const __m256 p2 = eg_load_be_daz_ps256(pos_p + base + 64u);
        const __m256 p3 = eg_load_be_daz_ps256(pos_p + base + 96u);
        __m256i pmax = _mm256_max_epi32(
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p0), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(p1), v_abs_m)),
            _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(p2), v_abs_m),
                             _mm256_and_si256(_mm256_castps_si256(p3), v_abs_m)));
        int slow = (_mm256_movemask_epi8(_mm256_cmpgt_epi32(bmax_all, v_safe_lim)) != 0) ||
                   ((_mm256_movemask_epi8(_mm256_cmpgt_epi32(pmax, v_safe_lim)) & 0x0FFF0FFF) != 0);
        __m256 n0, n1, n2, n3;
        if (norm_p) {
            n0 = eg_load_be_daz_ps256(norm_p + base +  0u);
            n1 = eg_load_be_daz_ps256(norm_p + base + 32u);
            n2 = eg_load_be_daz_ps256(norm_p + base + 64u);
            n3 = eg_load_be_daz_ps256(norm_p + base + 96u);
            __m256i nmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(n0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(n1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(n2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(n3), v_abs_m)));
            slow |= ((_mm256_movemask_epi8(_mm256_cmpgt_epi32(nmax, v_safe_lim)) & 0x0FFF0FFF) != 0);
        }
        __m256 bn0, bn1, bn2, bn3;
        if (bino_p) {
            bn0 = eg_load_be_daz_ps256(bino_p + base +  0u);
            bn1 = eg_load_be_daz_ps256(bino_p + base + 32u);
            bn2 = eg_load_be_daz_ps256(bino_p + base + 64u);
            bn3 = eg_load_be_daz_ps256(bino_p + base + 96u);
            __m256i bnmax = _mm256_max_epi32(
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(bn0), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(bn1), v_abs_m)),
                _mm256_max_epi32(_mm256_and_si256(_mm256_castps_si256(bn2), v_abs_m),
                                 _mm256_and_si256(_mm256_castps_si256(bn3), v_abs_m)));
            slow |= ((_mm256_movemask_epi8(_mm256_cmpgt_epi32(bnmax, v_safe_lim)) & 0x0FFF0FFF) != 0);
        }
        if (__builtin_expect(slow, 0)) {
            eg_skin_4bone_block8_slow(rmat, idx_p, wt_p, pos_p, norm_p, tang_p, bino_p, base, is_nonunif, need_norm);
            continue;
        }
        /* 1. Position stream */
        eg_store_be_ps256(pos_p + base +  0u, eg_xform_pos256(p0, bm[0].m0, bm[0].m1, bm[0].m2, bm[0].t));
        eg_store_be_ps256(pos_p + base + 32u, eg_xform_pos256(p1, bm[1].m0, bm[1].m1, bm[1].m2, bm[1].t));
        eg_store_be_ps256(pos_p + base + 64u, eg_xform_pos256(p2, bm[2].m0, bm[2].m1, bm[2].m2, bm[2].t));
        eg_store_be_ps256(pos_p + base + 96u, eg_xform_pos256(p3, bm[3].m0, bm[3].m1, bm[3].m2, bm[3].t));
        /* 2. Normal stream */
        if (norm_p) {
            const EgDiagMat256* nm = is_nonunif ? cm : bm;
            __m256 r0 = eg_xform_vec256(n0, nm[0].m0, nm[0].m1, nm[0].m2);
            __m256 r1 = eg_xform_vec256(n1, nm[1].m0, nm[1].m1, nm[1].m2);
            __m256 r2 = eg_xform_vec256(n2, nm[2].m0, nm[2].m1, nm[2].m2);
            __m256 r3 = eg_xform_vec256(n3, nm[3].m0, nm[3].m1, nm[3].m2);
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(norm_p + base +  0u, r0);
            eg_store_be_ps256(norm_p + base + 32u, r1);
            eg_store_be_ps256(norm_p + base + 64u, r2);
            eg_store_be_ps256(norm_p + base + 96u, r3);
        }
        /* 3. Tangent stream (uses already-loaded wv[0..3]) */
        if (tang_p) {
            __m256 r0 = eg_xform_vec256(wv[0], bm[0].m0, bm[0].m1, bm[0].m2);
            __m256 r1 = eg_xform_vec256(wv[1], bm[1].m0, bm[1].m1, bm[1].m2);
            __m256 r2 = eg_xform_vec256(wv[2], bm[2].m0, bm[2].m1, bm[2].m2);
            __m256 r3 = eg_xform_vec256(wv[3], bm[3].m0, bm[3].m1, bm[3].m2);
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(tang_p + base +  0u, r0);
            eg_store_be_ps256(tang_p + base + 32u, r1);
            eg_store_be_ps256(tang_p + base + 64u, r2);
            eg_store_be_ps256(tang_p + base + 96u, r3);
        }
        /* 4. Binormal stream */
        if (bino_p) {
            __m256 r0 = eg_xform_vec256(bn0, bm[0].m0, bm[0].m1, bm[0].m2);
            __m256 r1 = eg_xform_vec256(bn1, bm[1].m0, bm[1].m1, bm[1].m2);
            __m256 r2 = eg_xform_vec256(bn2, bm[2].m0, bm[2].m1, bm[2].m2);
            __m256 r3 = eg_xform_vec256(bn3, bm[3].m0, bm[3].m1, bm[3].m2);
            if (need_norm) eg_normalize8_inreg_safe_avx2(&r0, &r1, &r2, &r3);
            eg_store_be_ps256(bino_p + base +  0u, r0);
            eg_store_be_ps256(bino_p + base + 32u, r1);
            eg_store_be_ps256(bino_p + base + 64u, r2);
            eg_store_be_ps256(bino_p + base + 96u, r3);
        }
    }
    return v;
}
#endif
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
    {
        const __m128i m_mask = is_single
            ? _mm_setr_epi8(0,0,0,-1, 0,0,0,0, 0,0,0,0, 0,0,0,0)
            : _mm_setr_epi8(0,0,0,-1, 0,0,0,-1, 0,0,0,-1, 0,0,0,-1);
        __m128i vmax = _mm_setzero_si128();
        for (uint32_t v = 0; v < n_verts; v++) {
            vmax = _mm_max_epu8(vmax, _mm_and_si128(_mm_loadu_si128((const __m128i*)(idx_p + v * 16u)), m_mask));
        }
        vmax = _mm_max_epu8(vmax, _mm_srli_si128(vmax, 8));
        vmax = _mm_max_epu8(vmax, _mm_srli_si128(vmax, 4));
        const uint32_t max_bi = (uint32_t)(uint8_t)_mm_extract_epi8(vmax, 3);
        if (__builtin_expect(max_bi >= mcnt, 0)) return 0;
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

    const __m128i v_abs_m    = _mm_set1_epi32(0x7FFFFFFF);
    const __m128i v_safe_lim = _mm_set1_epi32(0x4E800000); /* |v| <= ~1e9f => |M*v| < 4e18 => d2 < 4.8e37 << FLT_MAX */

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
                EgDiagMatRaw cr = { cmat[i].m0, cmat[i].m1, cmat[i].m2 };
                if (__builtin_expect(eg_mat_has_exceptional(&cr), 0)) return 0;
            }
        }
        const EgDiagMat* nmat = is_nonunif ? cmat : dmat;
        uint32_t v = 0u;
#if defined(ACV_EDGE_AVX2_DISPATCH)
        if (__builtin_expect(n_verts >= 8u && eg_has_avx2_fma(), 1)) {
            v = edge_skin_single_avx2(dmat, nmat, idx_p, pos_p, norm_p, tang_p, bino_p,
                                      n_verts, is_nonunif, need_norm);
        }
#endif
        for (; v < n_verts; v += 4u) {
            const uint32_t base = v * 16u;
            /* Capture 4 bone indices up front before norm_p (== idx_p) is overwritten. */
            const uint32_t b0 = idx_p[base +  3u];
            const uint32_t b1 = idx_p[base + 19u];
            const uint32_t b2 = idx_p[base + 35u];
            const uint32_t b3 = idx_p[base + 51u];

            /* 1. Position stream (4 verts, zero XMM spill, xyz-only safe-range guard). */
            {
                const __m128 p0 = eg_load_be_daz_ps(pos_p + base +  0u);
                const __m128 p1 = eg_load_be_daz_ps(pos_p + base + 16u);
                const __m128 p2 = eg_load_be_daz_ps(pos_p + base + 32u);
                const __m128 p3 = eg_load_be_daz_ps(pos_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(p0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(p1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(p2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(p3), v_abs_m)));
                __m128 r0 = eg_xform_pos(p0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2, dmat[b0].t);
                __m128 r1 = eg_xform_pos(p1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2, dmat[b1].t);
                __m128 r2 = eg_xform_pos(p2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2, dmat[b2].t);
                __m128 r3 = eg_xform_pos(p3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2, dmat[b3].t);
                if (__builtin_expect((_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = eg_xform_pos_safe(p0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2, dmat[b0].t);
                    r1 = eg_xform_pos_safe(p1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2, dmat[b1].t);
                    r2 = eg_xform_pos_safe(p2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2, dmat[b2].t);
                    r3 = eg_xform_pos_safe(p3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2, dmat[b3].t);
                }
                eg_store_be_ps(pos_p + base +  0u, r0);
                eg_store_be_ps(pos_p + base + 16u, r1);
                eg_store_be_ps(pos_p + base + 32u, r2);
                eg_store_be_ps(pos_p + base + 48u, r3);
            }
            /* 2. Normal stream (fused in-register normalize when need_norm). */
            if (norm_p) {
                const __m128 v0 = eg_load_be_daz_ps(norm_p + base +  0u);
                const __m128 v1 = eg_load_be_daz_ps(norm_p + base + 16u);
                const __m128 v2 = eg_load_be_daz_ps(norm_p + base + 32u);
                const __m128 v3 = eg_load_be_daz_ps(norm_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v3), v_abs_m)));
                __m128 r0 = eg_xform_vec(v0, nmat[b0].m0, nmat[b0].m1, nmat[b0].m2);
                __m128 r1 = eg_xform_vec(v1, nmat[b1].m0, nmat[b1].m1, nmat[b1].m2);
                __m128 r2 = eg_xform_vec(v2, nmat[b2].m0, nmat[b2].m1, nmat[b2].m2);
                __m128 r3 = eg_xform_vec(v3, nmat[b3].m0, nmat[b3].m1, nmat[b3].m2);
                if (__builtin_expect((_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = eg_xform_vec_safe(v0, nmat[b0].m0, nmat[b0].m1, nmat[b0].m2);
                    r1 = eg_xform_vec_safe(v1, nmat[b1].m0, nmat[b1].m1, nmat[b1].m2);
                    r2 = eg_xform_vec_safe(v2, nmat[b2].m0, nmat[b2].m1, nmat[b2].m2);
                    r3 = eg_xform_vec_safe(v3, nmat[b3].m0, nmat[b3].m1, nmat[b3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(norm_p + base +  0u, r0);
                eg_store_be_ps(norm_p + base + 16u, r1);
                eg_store_be_ps(norm_p + base + 32u, r2);
                eg_store_be_ps(norm_p + base + 48u, r3);
            }
            /* 3. Tangent stream. */
            if (tang_p) {
                const __m128 v0 = eg_load_be_daz_ps(tang_p + base +  0u);
                const __m128 v1 = eg_load_be_daz_ps(tang_p + base + 16u);
                const __m128 v2 = eg_load_be_daz_ps(tang_p + base + 32u);
                const __m128 v3 = eg_load_be_daz_ps(tang_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v3), v_abs_m)));
                __m128 r0 = eg_xform_vec(v0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2);
                __m128 r1 = eg_xform_vec(v1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2);
                __m128 r2 = eg_xform_vec(v2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2);
                __m128 r3 = eg_xform_vec(v3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2);
                if (__builtin_expect((_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = eg_xform_vec_safe(v0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2);
                    r1 = eg_xform_vec_safe(v1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2);
                    r2 = eg_xform_vec_safe(v2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2);
                    r3 = eg_xform_vec_safe(v3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(tang_p + base +  0u, r0);
                eg_store_be_ps(tang_p + base + 16u, r1);
                eg_store_be_ps(tang_p + base + 32u, r2);
                eg_store_be_ps(tang_p + base + 48u, r3);
            }
            /* 4. Binormal stream. */
            if (bino_p) {
                const __m128 v0 = eg_load_be_daz_ps(bino_p + base +  0u);
                const __m128 v1 = eg_load_be_daz_ps(bino_p + base + 16u);
                const __m128 v2 = eg_load_be_daz_ps(bino_p + base + 32u);
                const __m128 v3 = eg_load_be_daz_ps(bino_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v3), v_abs_m)));
                __m128 r0 = eg_xform_vec(v0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2);
                __m128 r1 = eg_xform_vec(v1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2);
                __m128 r2 = eg_xform_vec(v2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2);
                __m128 r3 = eg_xform_vec(v3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2);
                if (__builtin_expect((_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = eg_xform_vec_safe(v0, dmat[b0].m0, dmat[b0].m1, dmat[b0].m2);
                    r1 = eg_xform_vec_safe(v1, dmat[b1].m0, dmat[b1].m1, dmat[b1].m2);
                    r2 = eg_xform_vec_safe(v2, dmat[b2].m0, dmat[b2].m1, dmat[b2].m2);
                    r3 = eg_xform_vec_safe(v3, dmat[b3].m0, dmat[b3].m1, dmat[b3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(bino_p + base +  0u, r0);
                eg_store_be_ps(bino_p + base + 16u, r1);
                eg_store_be_ps(bino_p + base + 32u, r2);
                eg_store_be_ps(bino_p + base + 48u, r3);
            }
        }
    } else {
        EgDiagMatRaw rmat[256];
        for (uint32_t i = 0; i < mcnt; i++) {
            eg_load_skin_mat_raw(mat_base + i * mat_stride, mf, &rmat[i]);
            if (__builtin_expect(eg_mat_has_exceptional(&rmat[i]), 0)) return 0;
        }
        const uint8_t* wt_p = ls + wt_ls;
        uint32_t v = 0u;
#if defined(ACV_EDGE_AVX2_DISPATCH)
        if (__builtin_expect(n_verts >= 8u && eg_has_avx2_fma(), 1)) {
            v = edge_skin_4bone_avx2(rmat, idx_p, wt_p, pos_p, norm_p, tang_p, bino_p,
                                     n_verts, is_nonunif, need_norm);
        }
#endif
        for (; v < n_verts; v += 4u) {
            const uint32_t base = v * 16u;
            EgDiagMat bm[4], cm[4];
            __m128 wv[4];
            int ext[4] = { 0, 0, 0, 0 };
            for (uint32_t k = 0; k < 4u; k++) {
                const uint32_t off = base + k * 16u;
                const uint32_t i0 = idx_p[off + 3u];
                const uint32_t i1 = idx_p[off + 7u];
                const uint32_t i2 = idx_p[off + 11u];
                const uint32_t i3 = idx_p[off + 15u];
                const __m128 w = eg_load_be_daz_ps(wt_p + off);
                wv[k] = w;
                const __m128 w0 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(0, 0, 0, 0));
                const __m128 w1 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(1, 1, 1, 1));
                const __m128 w2 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(2, 2, 2, 2));
                const __m128 w3 = _mm_shuffle_ps(w, w, _MM_SHUFFLE(3, 3, 3, 3));
                __m128 b0 = eg_fmadd_ps(w3, rmat[i3].raw0, eg_fmadd_ps(w2, rmat[i2].raw0, eg_fmadd_ps(w1, rmat[i1].raw0, _mm_mul_ps(w0, rmat[i0].raw0))));
                __m128 b1 = eg_fmadd_ps(w3, rmat[i3].raw1, eg_fmadd_ps(w2, rmat[i2].raw1, eg_fmadd_ps(w1, rmat[i1].raw1, _mm_mul_ps(w0, rmat[i0].raw1))));
                __m128 b2 = eg_fmadd_ps(w3, rmat[i3].raw2, eg_fmadd_ps(w2, rmat[i2].raw2, eg_fmadd_ps(w1, rmat[i1].raw2, _mm_mul_ps(w0, rmat[i0].raw2))));
                __m128i bmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(w), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(b0), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(b1), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(b2), v_abs_m)));
                if (__builtin_expect(_mm_movemask_epi8(_mm_cmpgt_epi32(bmax, v_safe_lim)) != 0, 0)) {
                    __m128i b_bad = _mm_or_si128(eg_exp255_mask(w),
                        _mm_or_si128(eg_exp255_mask(b0), _mm_or_si128(eg_exp255_mask(b1), eg_exp255_mask(b2))));
                    if (_mm_movemask_epi8(b_bad) != 0) {
                        b0 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw0, rmat[i1].raw0, rmat[i2].raw0, rmat[i3].raw0);
                        b1 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw1, rmat[i1].raw1, rmat[i2].raw1, rmat[i3].raw1);
                        b2 = eg_blend_row_spu(w0, w1, w2, w3, rmat[i0].raw2, rmat[i1].raw2, rmat[i2].raw2, rmat[i3].raw2);
                    }
                    ext[k] = 1;
                }
                eg_raw_to_diag(b0, b1, b2, &bm[k].m0, &bm[k].m1, &bm[k].m2, &bm[k].t);
                if (is_nonunif && norm_p) {
                    if (__builtin_expect(ext[k], 0)) {
                        eg_diag_cofactor_spu(bm[k].m0, bm[k].m1, bm[k].m2, &cm[k].m0, &cm[k].m1, &cm[k].m2);
                    } else {
                        eg_diag_cofactor(bm[k].m0, bm[k].m1, bm[k].m2, &cm[k].m0, &cm[k].m1, &cm[k].m2);
                        __m128i cmax = _mm_max_epi32(
                            _mm_and_si128(_mm_castps_si128(cm[k].m0), v_abs_m),
                            _mm_max_epi32(_mm_and_si128(_mm_castps_si128(cm[k].m1), v_abs_m),
                                          _mm_and_si128(_mm_castps_si128(cm[k].m2), v_abs_m)));
                        if (__builtin_expect(_mm_movemask_epi8(_mm_cmpgt_epi32(cmax, v_safe_lim)) != 0, 0)) {
                            eg_diag_cofactor_spu(bm[k].m0, bm[k].m1, bm[k].m2, &cm[k].m0, &cm[k].m1, &cm[k].m2);
                            ext[k] = 1;
                        }
                    }
                }
            }
            const int any_ext = ext[0] | ext[1] | ext[2] | ext[3];
            /* 1. Position stream */
            {
                const __m128 p0 = eg_load_be_daz_ps(pos_p + base +  0u);
                const __m128 p1 = eg_load_be_daz_ps(pos_p + base + 16u);
                const __m128 p2 = eg_load_be_daz_ps(pos_p + base + 32u);
                const __m128 p3 = eg_load_be_daz_ps(pos_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(p0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(p1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(p2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(p3), v_abs_m)));
                __m128 r0 = eg_xform_pos(p0, bm[0].m0, bm[0].m1, bm[0].m2, bm[0].t);
                __m128 r1 = eg_xform_pos(p1, bm[1].m0, bm[1].m1, bm[1].m2, bm[1].t);
                __m128 r2 = eg_xform_pos(p2, bm[2].m0, bm[2].m1, bm[2].m2, bm[2].t);
                __m128 r3 = eg_xform_pos(p3, bm[3].m0, bm[3].m1, bm[3].m2, bm[3].t);
                if (__builtin_expect(any_ext || (_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = ext[0] ? eg_xform_pos_spu(p0, bm[0].m0, bm[0].m1, bm[0].m2, bm[0].t) : eg_xform_pos_safe(p0, bm[0].m0, bm[0].m1, bm[0].m2, bm[0].t);
                    r1 = ext[1] ? eg_xform_pos_spu(p1, bm[1].m0, bm[1].m1, bm[1].m2, bm[1].t) : eg_xform_pos_safe(p1, bm[1].m0, bm[1].m1, bm[1].m2, bm[1].t);
                    r2 = ext[2] ? eg_xform_pos_spu(p2, bm[2].m0, bm[2].m1, bm[2].m2, bm[2].t) : eg_xform_pos_safe(p2, bm[2].m0, bm[2].m1, bm[2].m2, bm[2].t);
                    r3 = ext[3] ? eg_xform_pos_spu(p3, bm[3].m0, bm[3].m1, bm[3].m2, bm[3].t) : eg_xform_pos_safe(p3, bm[3].m0, bm[3].m1, bm[3].m2, bm[3].t);
                }
                eg_store_be_ps(pos_p + base +  0u, r0);
                eg_store_be_ps(pos_p + base + 16u, r1);
                eg_store_be_ps(pos_p + base + 32u, r2);
                eg_store_be_ps(pos_p + base + 48u, r3);
            }
            /* 2. Normal stream */
            if (norm_p) {
                const EgDiagMat* nm = is_nonunif ? cm : bm;
                const __m128 v0 = eg_load_be_daz_ps(norm_p + base +  0u);
                const __m128 v1 = eg_load_be_daz_ps(norm_p + base + 16u);
                const __m128 v2 = eg_load_be_daz_ps(norm_p + base + 32u);
                const __m128 v3 = eg_load_be_daz_ps(norm_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v3), v_abs_m)));
                __m128 r0 = eg_xform_vec(v0, nm[0].m0, nm[0].m1, nm[0].m2);
                __m128 r1 = eg_xform_vec(v1, nm[1].m0, nm[1].m1, nm[1].m2);
                __m128 r2 = eg_xform_vec(v2, nm[2].m0, nm[2].m1, nm[2].m2);
                __m128 r3 = eg_xform_vec(v3, nm[3].m0, nm[3].m1, nm[3].m2);
                if (__builtin_expect(any_ext || (_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = ext[0] ? eg_xform_vec_spu(v0, nm[0].m0, nm[0].m1, nm[0].m2) : eg_xform_vec_safe(v0, nm[0].m0, nm[0].m1, nm[0].m2);
                    r1 = ext[1] ? eg_xform_vec_spu(v1, nm[1].m0, nm[1].m1, nm[1].m2) : eg_xform_vec_safe(v1, nm[1].m0, nm[1].m1, nm[1].m2);
                    r2 = ext[2] ? eg_xform_vec_spu(v2, nm[2].m0, nm[2].m1, nm[2].m2) : eg_xform_vec_safe(v2, nm[2].m0, nm[2].m1, nm[2].m2);
                    r3 = ext[3] ? eg_xform_vec_spu(v3, nm[3].m0, nm[3].m1, nm[3].m2) : eg_xform_vec_safe(v3, nm[3].m0, nm[3].m1, nm[3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(norm_p + base +  0u, r0);
                eg_store_be_ps(norm_p + base + 16u, r1);
                eg_store_be_ps(norm_p + base + 32u, r2);
                eg_store_be_ps(norm_p + base + 48u, r3);
            }
            /* 3. Tangent stream (uses already-loaded wv[0..3] since tang_p == wt_p) */
            if (tang_p) {
                __m128 r0 = eg_xform_vec(wv[0], bm[0].m0, bm[0].m1, bm[0].m2);
                __m128 r1 = eg_xform_vec(wv[1], bm[1].m0, bm[1].m1, bm[1].m2);
                __m128 r2 = eg_xform_vec(wv[2], bm[2].m0, bm[2].m1, bm[2].m2);
                __m128 r3 = eg_xform_vec(wv[3], bm[3].m0, bm[3].m1, bm[3].m2);
                if (__builtin_expect(any_ext, 0)) {
                    r0 = ext[0] ? eg_xform_vec_spu(wv[0], bm[0].m0, bm[0].m1, bm[0].m2) : eg_xform_vec_safe(wv[0], bm[0].m0, bm[0].m1, bm[0].m2);
                    r1 = ext[1] ? eg_xform_vec_spu(wv[1], bm[1].m0, bm[1].m1, bm[1].m2) : eg_xform_vec_safe(wv[1], bm[1].m0, bm[1].m1, bm[1].m2);
                    r2 = ext[2] ? eg_xform_vec_spu(wv[2], bm[2].m0, bm[2].m1, bm[2].m2) : eg_xform_vec_safe(wv[2], bm[2].m0, bm[2].m1, bm[2].m2);
                    r3 = ext[3] ? eg_xform_vec_spu(wv[3], bm[3].m0, bm[3].m1, bm[3].m2) : eg_xform_vec_safe(wv[3], bm[3].m0, bm[3].m1, bm[3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(tang_p + base +  0u, r0);
                eg_store_be_ps(tang_p + base + 16u, r1);
                eg_store_be_ps(tang_p + base + 32u, r2);
                eg_store_be_ps(tang_p + base + 48u, r3);
            }
            /* 4. Binormal stream */
            if (bino_p) {
                const __m128 v0 = eg_load_be_daz_ps(bino_p + base +  0u);
                const __m128 v1 = eg_load_be_daz_ps(bino_p + base + 16u);
                const __m128 v2 = eg_load_be_daz_ps(bino_p + base + 32u);
                const __m128 v3 = eg_load_be_daz_ps(bino_p + base + 48u);
                __m128i vmax = _mm_max_epi32(
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v0), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v1), v_abs_m)),
                    _mm_max_epi32(_mm_and_si128(_mm_castps_si128(v2), v_abs_m),
                                  _mm_and_si128(_mm_castps_si128(v3), v_abs_m)));
                __m128 r0 = eg_xform_vec(v0, bm[0].m0, bm[0].m1, bm[0].m2);
                __m128 r1 = eg_xform_vec(v1, bm[1].m0, bm[1].m1, bm[1].m2);
                __m128 r2 = eg_xform_vec(v2, bm[2].m0, bm[2].m1, bm[2].m2);
                __m128 r3 = eg_xform_vec(v3, bm[3].m0, bm[3].m1, bm[3].m2);
                if (__builtin_expect(any_ext || (_mm_movemask_epi8(_mm_cmpgt_epi32(vmax, v_safe_lim)) & 0x0FFF) != 0, 0)) {
                    r0 = ext[0] ? eg_xform_vec_spu(v0, bm[0].m0, bm[0].m1, bm[0].m2) : eg_xform_vec_safe(v0, bm[0].m0, bm[0].m1, bm[0].m2);
                    r1 = ext[1] ? eg_xform_vec_spu(v1, bm[1].m0, bm[1].m1, bm[1].m2) : eg_xform_vec_safe(v1, bm[1].m0, bm[1].m1, bm[1].m2);
                    r2 = ext[2] ? eg_xform_vec_spu(v2, bm[2].m0, bm[2].m1, bm[2].m2) : eg_xform_vec_safe(v2, bm[2].m0, bm[2].m1, bm[2].m2);
                    r3 = ext[3] ? eg_xform_vec_spu(v3, bm[3].m0, bm[3].m1, bm[3].m2) : eg_xform_vec_safe(v3, bm[3].m0, bm[3].m1, bm[3].m2);
                    if (need_norm) eg_normalize4_inreg(&r0, &r1, &r2, &r3);
                } else if (need_norm) {
                    eg_normalize4_inreg_safe(&r0, &r1, &r2, &r3);
                }
                eg_store_be_ps(bino_p + base +  0u, r0);
                eg_store_be_ps(bino_p + base + 16u, r1);
                eg_store_be_ps(bino_p + base + 32u, r2);
                eg_store_be_ps(bino_p + base + 48u, r3);
            }
        }
    }

    if (need_norm && norm_n > n_verts) {
        const uint32_t tail_off = n_verts * 16u;
        const uint32_t tail_n   = norm_n - n_verts;
        if (norm_p) eg_normalize_table_raw(norm_p + tail_off, tail_n);
        if (tang_p) eg_normalize_table_raw(tang_p + tail_off, tail_n);
        if (bino_p) eg_normalize_table_raw(bino_p + tail_off, tail_n);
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

#if defined(ACV_EDGE_AVX2_DISPATCH)
EG_AVX2_TARGET
static uint32_t edge_max_be16_avx2(const uint8_t* idx_in, uint32_t total_idx, uint32_t* out_ii)
{
    const __m256i bswap16 = _mm256_setr_epi8(
        1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14,
        1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14);
    __m256i vmax = _mm256_setzero_si256();
    uint32_t ii = 0u;
    for (; ii + 16u <= total_idx; ii += 16u) {
        __m256i v = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(idx_in + ii * 2u)), bswap16);
        vmax = _mm256_max_epu16(vmax, v);
    }
    __m128i lo = _mm256_castsi256_si128(vmax);
    __m128i hi = _mm256_extracti128_si256(vmax, 1);
    __m128i m = _mm_max_epu16(lo, hi);
    m = _mm_max_epu16(m, _mm_srli_si128(m, 8));
    m = _mm_max_epu16(m, _mm_srli_si128(m, 4));
    m = _mm_max_epu16(m, _mm_srli_si128(m, 2));
    *out_ii = ii;
    return (uint32_t)(uint16_t)_mm_extract_epi16(m, 0);
}

EG_AVX2_TARGET
static uint32_t edge_cull_loop_avx2(
    const uint8_t* idx_in, uint8_t* idx_out, uint32_t num_tris,
    const uint8_t* c_fl, const float* c_sx, const float* c_sy,
    const int32_t* c_ix, const int32_t* c_iy,
    int backface_en, int sign_flip, uint32_t* io_out_tris)
{
    const __m256 v_zero = _mm256_setzero_ps();
    uint32_t out_tris = *io_out_tris;
    uint32_t t = 0u;
    for (; t + 8u <= num_tris; t += 8u) {
        const uint8_t* tp0 = idx_in + t * 6u;
        const uint32_t a0 = eg_be16(tp0 +  0), b0 = eg_be16(tp0 +  2), c0 = eg_be16(tp0 +  4);
        const uint32_t a1 = eg_be16(tp0 +  6), b1 = eg_be16(tp0 +  8), c1 = eg_be16(tp0 + 10);
        const uint32_t a2 = eg_be16(tp0 + 12), b2 = eg_be16(tp0 + 14), c2 = eg_be16(tp0 + 16);
        const uint32_t a3 = eg_be16(tp0 + 18), b3 = eg_be16(tp0 + 20), c3 = eg_be16(tp0 + 22);
        const uint32_t a4 = eg_be16(tp0 + 24), b4 = eg_be16(tp0 + 26), c4 = eg_be16(tp0 + 28);
        const uint32_t a5 = eg_be16(tp0 + 30), b5 = eg_be16(tp0 + 32), c5 = eg_be16(tp0 + 34);
        const uint32_t a6 = eg_be16(tp0 + 36), b6 = eg_be16(tp0 + 38), c6 = eg_be16(tp0 + 40);
        const uint32_t a7 = eg_be16(tp0 + 42), b7 = eg_be16(tp0 + 44), c7 = eg_be16(tp0 + 46);

        const uint32_t f0a = c_fl[a0], f0b = c_fl[b0], f0c = c_fl[c0];
        const uint32_t f1a = c_fl[a1], f1b = c_fl[b1], f1c = c_fl[c1];
        const uint32_t f2a = c_fl[a2], f2b = c_fl[b2], f2c = c_fl[c2];
        const uint32_t f3a = c_fl[a3], f3b = c_fl[b3], f3c = c_fl[c3];
        const uint32_t f4a = c_fl[a4], f4b = c_fl[b4], f4c = c_fl[c4];
        const uint32_t f5a = c_fl[a5], f5b = c_fl[b5], f5c = c_fl[c5];
        const uint32_t f6a = c_fl[a6], f6b = c_fl[b6], f6c = c_fl[c6];
        const uint32_t f7a = c_fl[a7], f7b = c_fl[b7], f7c = c_fl[c7];

        const uint32_t and0 = f0a & f0b & f0c, and1 = f1a & f1b & f1c;
        const uint32_t and2 = f2a & f2b & f2c, and3 = f3a & f3b & f3c;
        const uint32_t and4 = f4a & f4b & f4c, and5 = f5a & f5b & f5c;
        const uint32_t and6 = f6a & f6b & f6c, and7 = f7a & f7b & f7c;

        unsigned keep =
            ((and0 & 0xFCu) == 0u ?   1u : 0u) |
            ((and1 & 0xFCu) == 0u ?   2u : 0u) |
            ((and2 & 0xFCu) == 0u ?   4u : 0u) |
            ((and3 & 0xFCu) == 0u ?   8u : 0u) |
            ((and4 & 0xFCu) == 0u ?  16u : 0u) |
            ((and5 & 0xFCu) == 0u ?  32u : 0u) |
            ((and6 & 0xFCu) == 0u ?  64u : 0u) |
            ((and7 & 0xFCu) == 0u ? 128u : 0u);
        if (!keep) continue;

        const unsigned need_ss =
            (((f0a | f0b | f0c) & 0x04u) == 0u && (and0 & 0x02u) != 0u ?   1u : 0u) |
            (((f1a | f1b | f1c) & 0x04u) == 0u && (and1 & 0x02u) != 0u ?   2u : 0u) |
            (((f2a | f2b | f2c) & 0x04u) == 0u && (and2 & 0x02u) != 0u ?   4u : 0u) |
            (((f3a | f3b | f3c) & 0x04u) == 0u && (and3 & 0x02u) != 0u ?   8u : 0u) |
            (((f4a | f4b | f4c) & 0x04u) == 0u && (and4 & 0x02u) != 0u ?  16u : 0u) |
            (((f5a | f5b | f5c) & 0x04u) == 0u && (and5 & 0x02u) != 0u ?  32u : 0u) |
            (((f6a | f6b | f6c) & 0x04u) == 0u && (and6 & 0x02u) != 0u ?  64u : 0u) |
            (((f7a | f7b | f7c) & 0x04u) == 0u && (and7 & 0x02u) != 0u ? 128u : 0u);

        const unsigned test_m = keep & need_ss;
        if (test_m) {
            unsigned cull_m = 0u;
            if (backface_en) {
                const __m256 vx0 = _mm256_setr_ps(c_sx[a0], c_sx[a1], c_sx[a2], c_sx[a3], c_sx[a4], c_sx[a5], c_sx[a6], c_sx[a7]);
                const __m256 vy0 = _mm256_setr_ps(c_sy[a0], c_sy[a1], c_sy[a2], c_sy[a3], c_sy[a4], c_sy[a5], c_sy[a6], c_sy[a7]);
                const __m256 vx1 = _mm256_setr_ps(c_sx[b0], c_sx[b1], c_sx[b2], c_sx[b3], c_sx[b4], c_sx[b5], c_sx[b6], c_sx[b7]);
                const __m256 vy1 = _mm256_setr_ps(c_sy[b0], c_sy[b1], c_sy[b2], c_sy[b3], c_sy[b4], c_sy[b5], c_sy[b6], c_sy[b7]);
                const __m256 vx2 = _mm256_setr_ps(c_sx[c0], c_sx[c1], c_sx[c2], c_sx[c3], c_sx[c4], c_sx[c5], c_sx[c6], c_sx[c7]);
                const __m256 vy2 = _mm256_setr_ps(c_sy[c0], c_sy[c1], c_sy[c2], c_sy[c3], c_sy[c4], c_sy[c5], c_sy[c6], c_sy[c7]);
                const __m256 area = _mm256_fmsub_ps(_mm256_sub_ps(vx1, vx0), _mm256_sub_ps(vy2, vy0),
                                                    _mm256_mul_ps(_mm256_sub_ps(vy1, vy0), _mm256_sub_ps(vx2, vx0)));
                const __m256 cmp = sign_flip ? _mm256_cmp_ps(area, v_zero, _CMP_LT_OQ)
                                             : _mm256_cmp_ps(area, v_zero, _CMP_GT_OQ);
                cull_m = (unsigned)_mm256_movemask_ps(cmp);
            }
            const unsigned rem = test_m & ~cull_m;
            if (rem) {
                const __m256i ix0 = _mm256_setr_epi32(c_ix[a0], c_ix[a1], c_ix[a2], c_ix[a3], c_ix[a4], c_ix[a5], c_ix[a6], c_ix[a7]);
                const __m256i ix1 = _mm256_setr_epi32(c_ix[b0], c_ix[b1], c_ix[b2], c_ix[b3], c_ix[b4], c_ix[b5], c_ix[b6], c_ix[b7]);
                const __m256i ix2 = _mm256_setr_epi32(c_ix[c0], c_ix[c1], c_ix[c2], c_ix[c3], c_ix[c4], c_ix[c5], c_ix[c6], c_ix[c7]);
                const __m256i iy0 = _mm256_setr_epi32(c_iy[a0], c_iy[a1], c_iy[a2], c_iy[a3], c_iy[a4], c_iy[a5], c_iy[a6], c_iy[a7]);
                const __m256i iy1 = _mm256_setr_epi32(c_iy[b0], c_iy[b1], c_iy[b2], c_iy[b3], c_iy[b4], c_iy[b5], c_iy[b6], c_iy[b7]);
                const __m256i iy2 = _mm256_setr_epi32(c_iy[c0], c_iy[c1], c_iy[c2], c_iy[c3], c_iy[c4], c_iy[c5], c_iy[c6], c_iy[c7]);
                const __m256i degen = _mm256_or_si256(
                    _mm256_and_si256(_mm256_cmpeq_epi32(ix0, ix1), _mm256_cmpeq_epi32(ix1, ix2)),
                    _mm256_and_si256(_mm256_cmpeq_epi32(iy0, iy1), _mm256_cmpeq_epi32(iy1, iy2)));
                cull_m |= (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(degen));
            }
            keep &= ~(test_m & cull_m);
        }

        if (keep == 0xFFu) {
            uint8_t* op = idx_out + out_tris * 6u;
            if (op != tp0) {
                const __m256i lo32 = _mm256_loadu_si256((const __m256i*)tp0);
                const __m128i hi16 = _mm_loadu_si128((const __m128i*)(tp0 + 32));
                _mm256_storeu_si256((__m256i*)op, lo32);
                _mm_storeu_si128((__m128i*)(op + 32), hi16);
            }
            out_tris += 8u;
        } else {
            while (keep) {
                const unsigned k = (unsigned)__builtin_ctz(keep);
                keep &= keep - 1u;
                const uint8_t* tp = tp0 + k * 6u;
                uint8_t* op = idx_out + out_tris * 6u;
                if (op != tp) memcpy(op, tp, 6u);
                out_tris++;
            }
        }
    }
    *io_out_tris = out_tris;
    return t;
}
#endif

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
    uint32_t max_idx_seen = 0u;
    {
        const uint32_t total_idx = num_tris * 3u;
        uint32_t ii = 0u;
#if defined(ACV_EDGE_AVX2_DISPATCH)
        if (__builtin_expect(total_idx >= 16u && eg_has_avx2_fma(), 1)) {
            max_idx_seen = edge_max_be16_avx2(idx_in, total_idx, &ii);
            if (max_idx_seen >= max_v) return 0;
        }
#endif
#if defined(ACV_EDGE_SSE)
        if (ii + 8u <= total_idx) {
            const __m128i bswap16 = _mm_setr_epi8(1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14);
            __m128i vmax = _mm_set1_epi16((short)(uint16_t)max_idx_seen);
            for (; ii + 8u <= total_idx; ii += 8u) {
                __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(idx_in + ii * 2u)), bswap16);
                vmax = _mm_max_epu16(vmax, v);
            }
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 8));
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 4));
            vmax = _mm_max_epu16(vmax, _mm_srli_si128(vmax, 2));
            max_idx_seen = (uint32_t)(uint16_t)_mm_extract_epi16(vmax, 0);
            if (max_idx_seen >= max_v) return 0;
        }
#endif
        for (; ii < total_idx; ii++) {
            const uint32_t v = eg_be16(idx_in + ii * 2u);
            if (v > max_idx_seen) max_idx_seen = v;
            if (v >= max_v) return 0;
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
     * including precomputed saturated screen-pixel coords (ix, iy) per vertex. When all
     * indices fit in the L1 cache (99.9%+ of batches), skip writing the transient screen
     * scratch uniform table back to LS. */
    EgScreenCache sv_cache;
    const int use_cache = (start_idx == 0u && num_verts <= EG_SV_CACHE_CAP && max_idx_seen < num_verts);
    static SPU_THREAD_LOCAL int t_skip_ls = 1;
    static SPU_THREAD_LOCAL unsigned t_skip_gen = 0u;
    {
        const unsigned now = __atomic_load_n(&ps3_env_gen, __ATOMIC_RELAXED);
        if (__builtin_expect(t_skip_gen != now, 0)) {
            t_skip_ls = ps3_env_int("ACV_EDGE_CULL_SKIP_LS", 1);
            t_skip_gen = now;
        }
    }
    if (!edge_xform_core(ctx, eg, use_cache ? &sv_cache : NULL, use_cache ? EG_SV_CACHE_CAP : 0u, scale,
                         use_cache && t_skip_ls))
        return 0;

    uint8_t* idx_out = ctx->ls + indexes_ls;
    uint32_t out_tris = 0u;

    if (__builtin_expect(use_cache, 1)) {
        const uint8_t*  c_fl = sv_cache.fl;
        const float*    c_sx = sv_cache.sx;
        const float*    c_sy = sv_cache.sy;
        const int32_t*  c_ix = sv_cache.ix;
        const int32_t*  c_iy = sv_cache.iy;
        uint32_t t = 0u;
#if defined(ACV_EDGE_AVX2_DISPATCH)
        if (__builtin_expect(num_tris >= 8u && eg_has_avx2_fma(), 1)) {
            t = edge_cull_loop_avx2(idx_in, idx_out, num_tris, c_fl, c_sx, c_sy, c_ix, c_iy,
                                    backface_en, sign_flip, &out_tris);
        }
#endif
#if defined(ACV_EDGE_SSE)
        const __m128 v_zero = _mm_setzero_ps();
        for (; t + 4u <= num_tris; t += 4u) {
            const uint8_t* tp0 = idx_in + t * 6u;
            const uint32_t a0 = eg_be16(tp0 +  0), b0 = eg_be16(tp0 +  2), c0 = eg_be16(tp0 +  4);
            const uint32_t a1 = eg_be16(tp0 +  6), b1 = eg_be16(tp0 +  8), c1 = eg_be16(tp0 + 10);
            const uint32_t a2 = eg_be16(tp0 + 12), b2 = eg_be16(tp0 + 14), c2 = eg_be16(tp0 + 16);
            const uint32_t a3 = eg_be16(tp0 + 18), b3 = eg_be16(tp0 + 20), c3 = eg_be16(tp0 + 22);

            const uint32_t f0a = c_fl[a0], f0b = c_fl[b0], f0c = c_fl[c0];
            const uint32_t f1a = c_fl[a1], f1b = c_fl[b1], f1c = c_fl[c1];
            const uint32_t f2a = c_fl[a2], f2b = c_fl[b2], f2c = c_fl[c2];
            const uint32_t f3a = c_fl[a3], f3b = c_fl[b3], f3c = c_fl[c3];

            const uint32_t and0 = f0a & f0b & f0c, and1 = f1a & f1b & f1c;
            const uint32_t and2 = f2a & f2b & f2c, and3 = f3a & f3b & f3c;

            unsigned keep =
                ((and0 & 0xFCu) == 0u ? 1u : 0u) |
                ((and1 & 0xFCu) == 0u ? 2u : 0u) |
                ((and2 & 0xFCu) == 0u ? 4u : 0u) |
                ((and3 & 0xFCu) == 0u ? 8u : 0u);
            if (!keep) continue;

            const unsigned need_ss =
                (((f0a | f0b | f0c) & 0x04u) == 0u && (and0 & 0x02u) != 0u ? 1u : 0u) |
                (((f1a | f1b | f1c) & 0x04u) == 0u && (and1 & 0x02u) != 0u ? 2u : 0u) |
                (((f2a | f2b | f2c) & 0x04u) == 0u && (and2 & 0x02u) != 0u ? 4u : 0u) |
                (((f3a | f3b | f3c) & 0x04u) == 0u && (and3 & 0x02u) != 0u ? 8u : 0u);

            const unsigned test_m = keep & need_ss;
            if (test_m) {
                unsigned cull_m = 0u;
                if (backface_en) {
                    const __m128 vx0 = _mm_setr_ps(c_sx[a0], c_sx[a1], c_sx[a2], c_sx[a3]);
                    const __m128 vy0 = _mm_setr_ps(c_sy[a0], c_sy[a1], c_sy[a2], c_sy[a3]);
                    const __m128 vx1 = _mm_setr_ps(c_sx[b0], c_sx[b1], c_sx[b2], c_sx[b3]);
                    const __m128 vy1 = _mm_setr_ps(c_sy[b0], c_sy[b1], c_sy[b2], c_sy[b3]);
                    const __m128 vx2 = _mm_setr_ps(c_sx[c0], c_sx[c1], c_sx[c2], c_sx[c3]);
                    const __m128 vy2 = _mm_setr_ps(c_sy[c0], c_sy[c1], c_sy[c2], c_sy[c3]);
                    const __m128 area = eg_fmsub_ps(_mm_sub_ps(vx1, vx0), _mm_sub_ps(vy2, vy0),
                                                    _mm_mul_ps(_mm_sub_ps(vy1, vy0), _mm_sub_ps(vx2, vx0)));
                    cull_m = (unsigned)_mm_movemask_ps(sign_flip ? _mm_cmplt_ps(area, v_zero)
                                                                 : _mm_cmpgt_ps(area, v_zero));
                }
                const unsigned rem = test_m & ~cull_m;
                if (rem) {
                    const __m128i ix0 = _mm_setr_epi32(c_ix[a0], c_ix[a1], c_ix[a2], c_ix[a3]);
                    const __m128i ix1 = _mm_setr_epi32(c_ix[b0], c_ix[b1], c_ix[b2], c_ix[b3]);
                    const __m128i ix2 = _mm_setr_epi32(c_ix[c0], c_ix[c1], c_ix[c2], c_ix[c3]);
                    const __m128i iy0 = _mm_setr_epi32(c_iy[a0], c_iy[a1], c_iy[a2], c_iy[a3]);
                    const __m128i iy1 = _mm_setr_epi32(c_iy[b0], c_iy[b1], c_iy[b2], c_iy[b3]);
                    const __m128i iy2 = _mm_setr_epi32(c_iy[c0], c_iy[c1], c_iy[c2], c_iy[c3]);
                    const __m128i degen = _mm_or_si128(
                        _mm_and_si128(_mm_cmpeq_epi32(ix0, ix1), _mm_cmpeq_epi32(ix1, ix2)),
                        _mm_and_si128(_mm_cmpeq_epi32(iy0, iy1), _mm_cmpeq_epi32(iy1, iy2)));
                    cull_m |= (unsigned)_mm_movemask_ps(_mm_castsi128_ps(degen));
                }
                keep &= ~(test_m & cull_m);
            }
            if (keep == 0xFu) {
                uint8_t* op = idx_out + out_tris * 6u;
                if (op != tp0) memmove(op, tp0, 24u);
                out_tris += 4u;
            } else {
                while (keep) {
#if defined(__GNUC__) || defined(__clang__)
                    const unsigned k = (unsigned)__builtin_ctz(keep);
#else
                    unsigned k = 0u;
                    while (((keep >> k) & 1u) == 0u) k++;
#endif
                    keep &= keep - 1u;
                    const uint8_t* tp = tp0 + k * 6u;
                    uint8_t* op = idx_out + out_tris * 6u;
                    if (op != tp) memcpy(op, tp, 6u);
                    out_tris++;
                }
            }
        }
#endif
        for (; t < num_tris; t++) {
            const uint8_t* tp = idx_in + t * 6u;
            const uint32_t i0 = eg_be16(tp + 0), i1 = eg_be16(tp + 2), i2 = eg_be16(tp + 4);
            const uint32_t fl0 = c_fl[i0], fl1 = c_fl[i1], fl2 = c_fl[i2];
            const uint32_t fl_and = fl0 & fl1 & fl2;
            if (fl_and & 0xFCu) continue;
            if (((fl0 | fl1 | fl2) & 0x04u) == 0u && (fl_and & 0x02u) != 0u) {
                if (backface_en) {
                    const float x0 = c_sx[i0], y0 = c_sy[i0];
                    const float x1 = c_sx[i1], y1 = c_sy[i1];
                    const float x2 = c_sx[i2], y2 = c_sy[i2];
                    float area = fmaf(x1 - x0, y2 - y0, -((y1 - y0) * (x2 - x0)));
                    if (sign_flip ? (area < 0.0f) : (area > 0.0f)) continue;
                }
                const int32_t ix1 = c_ix[i1];
                if (c_ix[i0] == ix1 && ix1 == c_ix[i2]) continue;
                const int32_t iy1 = c_iy[i1];
                if (c_iy[i0] == iy1 && iy1 == c_iy[i2]) continue;
            }
            uint8_t* op = idx_out + out_tris * 6u;
            if (op != tp) memcpy(op, tp, 6u);
            out_tris++;
        }
    } else {
        for (uint32_t t = 0; t < num_tris; t++) {
            const uint8_t* tp = idx_in + t * 6u;
            const uint32_t i0 = eg_be16(tp + 0), i1 = eg_be16(tp + 2), i2 = eg_be16(tp + 4);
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
            uint8_t* op = idx_out + out_tris * 6u;
            if (op != tp) memcpy(op, tp, 6u);
            out_tris++;
        }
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

/* ===========================================================================
 * 6. edgeGeomDecompressIndexes (0x0E5F0 / 0x3AD70)
 *
 * Signature: void decompressIndexes(r3 = EdgeGeomSpuContext* eg, r4 = void* src_ls)
 * Decodes Sony Edge's 4-stage compressed triangle index buffer in-place at src_ls:
 *   1. Unpack N-bit deltas (0..15 bits/delta)
 *   2. Subtract baseDelta and apply 8-lane interleaved prefix sum
 *   3. Merge 1-bit new-vs-delta stream (0 = seq++, 1 = next delta)
 *   4. Reconstruct triangle list from 2-bit strip connectivity (00/01/10/11)
 * Sets eg->freePtr = align16(src_ls + numIndexes*2) and eg->indexesLs = src_ls.
 * ===========================================================================*/
static int acv_edge_decomp_idx_mode(void) { ACV_EDGE_TLS_KNOB("ACV_EDGE_DECOMP_IDX", 1); }
static SPU_THREAD_LOCAL unsigned long long t_didx_cnt, t_didx_chk, t_didx_bad;

typedef struct {
    uint16_t deltas[16384 + 8];
    uint16_t pre_idx[16384 + 4];
    uint16_t out_be[16384];
} EgDecompIdxScratch;
static SPU_THREAD_LOCAL EgDecompIdxScratch* t_didx_scratch = NULL;

static inline uint32_t eg_popcnt8(uint32_t x)
{
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_popcount(x & 0xFFu);
#else
    static const uint8_t lut[16] = { 0,1,1,2, 1,2,2,3, 1,2,2,3, 2,3,3,4 };
    return (uint32_t)lut[x & 15u] + (uint32_t)lut[(x >> 4) & 15u];
#endif
}

static inline uint16_t eg_bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static int edge_decomp_idx_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_decomp_idx_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg     = ctx->gpr[3]._u32[0];
    const uint32_t src_ls = ctx->gpr[4]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x1A0u) return 0;
    if ((src_ls & 15u) != 0u || src_ls > SPU_LS_SIZE - 16u) return 0;

    const uint8_t* ls = ctx->ls;
    const uint32_t num_indexes = eg_be16(ls + eg + 0x190u);
    if (num_indexes == 0u) return 1;

    const uint32_t idx_flavor = (ls[eg + 0x06u] >> 4) & 0x0Fu;
    if (idx_flavor != 2u && idx_flavor != 3u) {
        eg_put_be32(ctx->ls + eg + 0x50u, src_ls);
        return 1;
    }

    if ((num_indexes % 3u) != 0u || num_indexes > 16383u) return 0;
    const uint32_t num_tris = num_indexes / 3u;
    const uint32_t out_bytes = (num_indexes * 2u + 15u) & ~15u;
    if (out_bytes > SPU_LS_SIZE - src_ls) return 0;

    const uint32_t num_deltas     = eg_be16(ls + src_ls + 0u);
    const uint16_t base_delta     = eg_be16(ls + src_ls + 2u);
    const uint32_t num_1bit_bytes = eg_be16(ls + src_ls + 4u);
    const uint32_t bits_per_delta = ls[src_ls + 6u];
    const uint32_t num_2bit_bytes = (2u * num_tris + 7u) >> 3;
    const uint32_t num_1bits      = num_1bit_bytes * 8u;
    const uint32_t nd8            = (num_deltas + 7u) & ~7u;

    if (bits_per_delta > 15u || nd8 > 16384u || num_1bits > 16384u) return 0;
    const uint32_t s1_off = src_ls + 8u;
    const uint32_t s2_off = s1_off + num_1bit_bytes;
    const uint32_t sd_off = s2_off + num_2bit_bytes;
    const uint32_t sd_bytes = (num_deltas * bits_per_delta + 7u) >> 3;
    if (sd_off > SPU_LS_SIZE || sd_bytes + 4u > SPU_LS_SIZE - sd_off) return 0;

    if (__builtin_expect(!t_didx_scratch, 0)) {
        t_didx_scratch = (EgDecompIdxScratch*)ACV_EDGE_MALLOC(sizeof(EgDecompIdxScratch));
        if (!t_didx_scratch) return 0;
        memset(t_didx_scratch, 0, sizeof(EgDecompIdxScratch));
    }
    uint16_t* deltas  = t_didx_scratch->deltas;
    uint16_t* pre_idx = t_didx_scratch->pre_idx;
    uint16_t* out_be  = t_didx_scratch->out_be;

    /* Stage 1 + 2: Unpack N-bit deltas, subtract base_delta, 8-lane interleaved prefix sum,
     * and pre-swap to big-endian so Stages 3 & 4 avoid per-index byte swaps. */
    if (bits_per_delta == 0u) {
        if (num_deltas > 0u) {
#if defined(ACV_EDGE_SSE)
            const __m128i v_bd = _mm_set1_epi16((short)base_delta);
            const __m128i bs16 = _mm_setr_epi8(1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14);
            __m128i vacc = _mm_setzero_si128();
            for (uint32_t i = 0; i < nd8; i += 8u) {
                vacc = _mm_sub_epi16(vacc, v_bd);
                _mm_storeu_si128((__m128i*)(deltas + i), _mm_shuffle_epi8(vacc, bs16));
            }
#else
            uint16_t acc[8] = {0,0,0,0,0,0,0,0};
            for (uint32_t i = 0; i < nd8; i++) {
                acc[i & 7u] = (uint16_t)(acc[i & 7u] - base_delta);
                deltas[i] = eg_bswap16(acc[i & 7u]);
            }
#endif
        }
    } else {
        const uint8_t* sd = ls + sd_off;
        const uint32_t mask = (1u << bits_per_delta) - 1u;
        const uint32_t sh_base = 24u - bits_per_delta;
        uint32_t bit_pos = 0u;
#if defined(ACV_EDGE_SSE)
        const __m128i v_bd = _mm_set1_epi16((short)base_delta);
        const __m128i bs16 = _mm_setr_epi8(1,0, 3,2, 5,4, 7,6, 9,8, 11,10, 13,12, 15,14);
        __m128i vacc = _mm_setzero_si128();
        uint32_t i = 0u;
        for (; i + 8u <= num_deltas; i += 8u) {
            uint16_t d8[8];
            for (uint32_t k = 0; k < 8u; k++) {
                const uint32_t bo = bit_pos >> 3;
                const uint32_t bi = bit_pos & 7u;
                const uint32_t raw24 = ((uint32_t)sd[bo] << 16) | ((uint32_t)sd[bo + 1u] << 8) | (uint32_t)sd[bo + 2u];
                d8[k] = (uint16_t)((raw24 >> (sh_base - bi)) & mask);
                bit_pos += bits_per_delta;
            }
            const __m128i vd = _mm_sub_epi16(_mm_loadu_si128((const __m128i*)d8), v_bd);
            vacc = _mm_add_epi16(vacc, vd);
            _mm_storeu_si128((__m128i*)(deltas + i), _mm_shuffle_epi8(vacc, bs16));
        }
        if (i < nd8) {
            uint16_t d8[8] = {0,0,0,0,0,0,0,0};
            for (uint32_t k = 0; i + k < num_deltas; k++) {
                const uint32_t bo = bit_pos >> 3;
                const uint32_t bi = bit_pos & 7u;
                const uint32_t raw24 = ((uint32_t)sd[bo] << 16) | ((uint32_t)sd[bo + 1u] << 8) | (uint32_t)sd[bo + 2u];
                d8[k] = (uint16_t)((raw24 >> (sh_base - bi)) & mask);
                bit_pos += bits_per_delta;
            }
            const __m128i vd = _mm_sub_epi16(_mm_loadu_si128((const __m128i*)d8), v_bd);
            vacc = _mm_add_epi16(vacc, vd);
            _mm_storeu_si128((__m128i*)(deltas + i), _mm_shuffle_epi8(vacc, bs16));
        }
#else
        uint16_t acc[8] = {0,0,0,0,0,0,0,0};
        for (uint32_t i = 0; i < num_deltas; i++) {
            const uint32_t bo = bit_pos >> 3;
            const uint32_t bi = bit_pos & 7u;
            const uint32_t raw24 = ((uint32_t)sd[bo] << 16) | ((uint32_t)sd[bo + 1u] << 8) | (uint32_t)sd[bo + 2u];
            const uint16_t d = (uint16_t)((raw24 >> (sh_base - bi)) & mask);
            acc[i & 7u] = (uint16_t)(acc[i & 7u] + (uint16_t)(d - base_delta));
            deltas[i] = eg_bswap16(acc[i & 7u]);
            bit_pos += bits_per_delta;
        }
        for (uint32_t i = num_deltas; i < nd8; i++) {
            acc[i & 7u] = (uint16_t)(acc[i & 7u] - base_delta);
            deltas[i] = eg_bswap16(acc[i & 7u]);
        }
#endif
    }

    /* Stage 3: Branchless 1-bit stream expansion into pre-swapped big-endian pre_idx[]. */
    {
        const uint8_t* s1 = ls + s1_off;
        uint16_t seq = 0u;
        uint32_t di = 0u;
        uint32_t pn = 0u;
        for (uint32_t b = 0; b < num_1bit_bytes; b++) {
            const uint32_t byte = s1[b];
            if (byte == 0u) {
                for (uint32_t k = 0; k < 8u; k++) {
                    pre_idx[pn++] = eg_bswap16(seq++);
                }
            } else {
                const uint32_t pop = eg_popcnt8(byte);
                if (__builtin_expect(di + pop > nd8, 0)) return 0;
                for (int k = 7; k >= 0; k--) {
                    const uint32_t bit = (byte >> k) & 1u;
                    const uint16_t sbe = eg_bswap16(seq);
                    pre_idx[pn++] = bit ? deltas[di] : sbe;
                    di  += bit;
                    seq = (uint16_t)(seq + (1u - bit));
                }
            }
        }
    }

    /* Stage 4: Pre-validate exact pre_idx consumption once, then decode 4 triangles/byte
     * using branchless 64-bit register shift-pack directly into big-endian out_be[]. */
    {
        const uint8_t* s2 = ls + s2_off;
        const uint32_t full_b = num_tris >> 2;
        const uint32_t rem_t  = num_tris & 3u;
        uint32_t code3 = 0u;
        for (uint32_t b = 0u; b < full_b; b++) {
            const uint32_t v = s2[b];
            code3 += eg_popcnt8(v & (v >> 1) & 0x55u);
        }
        if (rem_t) {
            const uint32_t v = s2[full_b];
            const uint32_t rmask = (0x55u << (8u - 2u * rem_t)) & 0x55u;
            code3 += eg_popcnt8(v & (v >> 1) & rmask);
        }
        if (__builtin_expect(num_tris + 2u * code3 > num_1bits, 0)) return 0;

        uint16_t pa = 0u, pb = 0u, pc = 0u;
        uint32_t pi = 0u;
        uint32_t oi = 0u;
#define EG_DECOMP_TRI(CODE_EXPR) do {                                                        \
            const uint32_t _code = (CODE_EXPR);                                              \
            const uint16_t _p0 = pre_idx[pi];                                                \
            const uint16_t _p1 = pre_idx[pi + 1u];                                           \
            const uint16_t _p2 = pre_idx[pi + 2u];                                           \
            const uint64_t _pa = (uint64_t)pa | ((uint64_t)pc << 16) |                       \
                                 ((uint64_t)pb << 32) | ((uint64_t)_p0 << 48);               \
            const uint64_t _pb = (uint64_t)pc | ((uint64_t)pb << 16) |                       \
                                 ((uint64_t)pa << 32) | ((uint64_t)_p1 << 48);               \
            const uint32_t _sh = _code << 4;                                                 \
            const uint16_t _a = (uint16_t)(_pa >> _sh);                                      \
            const uint16_t _b = (uint16_t)(_pb >> _sh);                                      \
            const uint32_t _is3 = (_code == 3u) ? 1u : 0u;                                   \
            const uint16_t _c = _is3 ? _p2 : _p0;                                            \
            pi += 1u + (_is3 << 1);                                                          \
            pa = _a; pb = _b; pc = _c;                                                       \
            out_be[oi + 0u] = _a;                                                            \
            out_be[oi + 1u] = _b;                                                            \
            out_be[oi + 2u] = _c;                                                            \
            oi += 3u;                                                                        \
        } while (0)
        for (uint32_t b = 0u; b < full_b; b++) {
            const uint32_t v = s2[b];
            EG_DECOMP_TRI((v >> 6) & 3u);
            EG_DECOMP_TRI((v >> 4) & 3u);
            EG_DECOMP_TRI((v >> 2) & 3u);
            EG_DECOMP_TRI(v & 3u);
        }
        if (rem_t) {
            const uint32_t v = s2[full_b];
            for (uint32_t k = 0u; k < rem_t; k++) {
                EG_DECOMP_TRI((v >> (6u - 2u * k)) & 3u);
            }
        }
#undef EG_DECOMP_TRI
    }

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_didx_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    /* Commit atomically into LS after all stages succeeded. */
    memcpy(ctx->ls + src_ls, out_be, num_indexes * 2u);
    eg_put_be32(ctx->ls + eg + 0x58u, (src_ls + num_indexes * 2u + 15u) & ~15u);
    eg_put_be32(ctx->ls + eg + 0x50u, src_ls);

    if (__builtin_expect(do_check, 0)) {
        eg_run_shadow_call(shadow, lifted_fn);
        const uint32_t got_idx = eg_be32(ctx->ls + eg + 0x50u);
        const uint32_t ref_idx = eg_be32(shadow->ls + eg + 0x50u);
        const uint32_t got_fp  = eg_be32(ctx->ls + eg + 0x58u);
        const uint32_t ref_fp  = eg_be32(shadow->ls + eg + 0x58u);
        int bad = 0;
        if (got_idx != ref_idx || got_fp != ref_fp ||
            memcmp(ctx->ls + src_ls, shadow->ls + src_ls, num_indexes * 2u) != 0) {
            bad = 1;
            if (t_didx_bad < 12) {
                uint32_t first_diff = 0u;
                for (; first_diff < num_indexes; first_diff++) {
                    if (eg_be16(ctx->ls + src_ls + first_diff * 2u) != eg_be16(shadow->ls + src_ls + first_diff * 2u))
                        break;
                }
                fprintf(stderr, "[acv-edge-didx] MISMATCH ni=%u nd=%u bpd=%u bd=%u b1=%u first=%u got=%u ref=%u fp=0x%X/0x%X\n",
                        num_indexes, num_deltas, bits_per_delta, base_delta, num_1bit_bytes, first_diff,
                        first_diff < num_indexes ? eg_be16(ctx->ls + src_ls + first_diff * 2u) : 0u,
                        first_diff < num_indexes ? eg_be16(shadow->ls + src_ls + first_diff * 2u) : 0u,
                        got_fp, ref_fp);
                fflush(stderr);
            }
        }
        t_didx_chk++;
        t_didx_bad += (unsigned long long)bad;
        if ((t_didx_chk & (t_didx_chk - 1)) == 0 && t_didx_chk >= 32) {
            fprintf(stderr, "[acv-edge-didx] spu=%u check: %llu compared, %llu mismatches\n",
                    ctx->spu_id, t_didx_chk, t_didx_bad);
            fflush(stderr);
        }
    }
    return 1;
}

int acv_hook_edge_skin_a(spu_context* ctx) { return edge_skin_impl(ctx, jq_edgegeom_a_spu_func_0000FC60); }
int acv_hook_edge_skin_b(spu_context* ctx) { return edge_skin_impl(ctx, jq_edgegeom_b_spu_func_0003C360); }
int acv_hook_edge_cull_a(spu_context* ctx) { return edge_cull_impl(ctx, jq_edgegeom_a_spu_func_0000C5C0); }
int acv_hook_edge_cull_b(spu_context* ctx) { return edge_cull_impl(ctx, jq_edgegeom_b_spu_func_00038CC0); }
int acv_hook_edge_decomp_v_a(spu_context* ctx) { return edge_decomp_v_impl(ctx, 0x0EF88u); }
int acv_hook_edge_decomp_v_b(spu_context* ctx) { return edge_decomp_v_impl(ctx, 0x3B688u); }
int acv_hook_edge_decomp_idx_a(spu_context* ctx) { return edge_decomp_idx_impl(ctx, jq_edgegeom_a_spu_func_0000E5F0); }
int acv_hook_edge_decomp_idx_b(spu_context* ctx) { return edge_decomp_idx_impl(ctx, jq_edgegeom_b_spu_func_0003ACF0); }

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
    const uint8_t* p = vm_base + ea;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline uint32_t edge_vm_be32_acq(uint32_t ea)
{
    extern uint8_t* vm_base;
    uint32_t v = __atomic_load_n((const uint32_t*)(vm_base + ea), __ATOMIC_ACQUIRE);
    return SPU_BSWAP32(v);
}

static inline int edge_ring_lbl_has_room(uint32_t lbl_val, uint32_t start, uint32_t end,
                                         uint32_t cur, uint32_t alloc_end, uint32_t wrap_end)
{
    if (lbl_val < start || lbl_val > end) return 0;
    if (lbl_val > cur && lbl_val <= alloc_end) return 0;
    if (alloc_end > end && lbl_val <= wrap_end) return 0;
    return 1;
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

    const uint32_t cur       = r[13]._u32[0];
    const uint32_t alloc_end = r[10]._u32[0];
    const uint32_t wrap_end  = r[19]._u32[0];
    const uint32_t lbl_ea    = r[24]._u32[0];
    const int lbl_ok = (vm_base && lbl_ea >= 0x10000u && lbl_ea <= 0xDFFFFFFCu && !(lbl_ea & 3u));

    /* Fast wakeup: if RSX already advanced label 0x810 enough for this allocation, return
     * immediately with r17=1 so 0x08244 reloads the real label into r7 and [r12+24]. */
    if (lbl_ok && edge_ring_lbl_has_room(edge_vm_be32_acq(lbl_ea), start, end, cur, alloc_end, wrap_end)) {
        r[17] = spu_il(1);
        r[4] = spu_il(2400); r[5] = spu_il(2400);
        return 1;
    }

    if (acv_jqn_rsx_parked(ctx)) {
        /* acv_jqn_rsx_parked() waited for g_gcm_park_synced (GCM_RSX_SYNC() on RSX_FIFO),
         * so all label releases prior to this job's hole are now visible. Re-check the real
         * RSX label FIRST so multi-pass allocations in [lbl_val, cur) are never clobbered. */
        const uint32_t lbl_val = lbl_ok ? edge_vm_be32_acq(lbl_ea) : 0u;
        if (lbl_ok && edge_ring_lbl_has_room(lbl_val, start, end, cur, alloc_end, wrap_end)) {
            r[17] = spu_il(1);
            r[4] = spu_il(2400); r[5] = spu_il(2400);
            return 1;
        }

        /* Emergency deadlock fallback (RSX genuinely parked & synced on our hole, yet label
         * still cannot satisfy this allocation): advance free pointer ONLY to the minimum
         * address required for this single job, and write it to [r12+24] (cachedFree in LS)
         * so 0x0A088's PUTLLUC never stores a stale pre-wrap cachedFree < new currentEa. */
        uint32_t min_free = cur;
        if (alloc_end <= end) {
            min_free = (alloc_end < end) ? (alloc_end + 1u) : start;
        } else if (wrap_end < cur) {
            min_free = wrap_end + 1u;
        }
        static unsigned long long n;
        const int say = acv_edge_jq_stats_on();
        const unsigned long long cur_n = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
        if (say && (cur_n & (cur_n - 1)) == 0) {
            fprintf(stderr, "[edge-ring] RSX parked on waiting job (call site 0x%05X): cur=0x%08X min_free=0x%08X label=0x%08X@0x%08X want=0x%X (%llu)\n",
                    r[0]._u32[0] & 0x3FFFFu, cur, min_free, lbl_val, lbl_ea, wrap_end - start, cur_n);
        }
        const uint32_t ring_ls = r[12]._u32[0];
        if ((ring_ls & 15u) == 0u && ring_ls <= SPU_LS_SIZE - 32u) {
            eg_put_be32(ctx->ls + ring_ls + 24u, min_free);
        }
        r[7] = spu_make_preferred_u32(min_free);
        r[17] = spu_il(0);
        r[4] = spu_il(2400); r[5] = spu_il(2400);
        return 1;
    }
    /* Waiting for the RSX thread: let it have the core, and wake early if RSX
     * already moved the ring label during acv_jqn_rsx_parked's pause poll. */
    if (lbl_ok && edge_ring_lbl_has_room(edge_vm_be32_acq(lbl_ea), start, end, cur, alloc_end, wrap_end)) {
        r[17] = spu_il(1);
        r[4] = spu_il(2400); r[5] = spu_il(2400);
        return 1;
    }
    for (int k = 0; k < 64; k++) _mm_pause();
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
void acv_jqn_ext_job_end(spu_context* ctx, uint32_t hole_ea);
int acv_hook_edge_alloc_gate_a(spu_context* ctx) { acv_jqn_alloc_gate(ctx); return 0; }
int acv_hook_edge_alloc_gate_b(spu_context* ctx) { acv_jqn_alloc_gate(ctx); return 0; }
int acv_hook_edge_alloc_done_a(spu_context* ctx) { acv_jqn_alloc_done(ctx); return 0; }
int acv_hook_edge_alloc_done_b(spu_context* ctx) { acv_jqn_alloc_done(ctx); return 0; }

static int edge_job_end_impl(spu_context* ctx)
{
    const uint32_t desc_ls = ctx->gpr[4]._u32[0];
    uint32_t hole_ea = 0u;
    if ((desc_ls & 15u) == 0u && desc_ls <= SPU_LS_SIZE - 256u)
        hole_ea = eg_be32(ctx->ls + desc_ls + 0x74u);
    acv_jqn_ext_job_end(ctx, hole_ea);
    return 0;
}
int acv_hook_edge_job_end_a(spu_context* ctx) { return edge_job_end_impl(ctx); }
int acv_hook_edge_job_end_b(spu_context* ctx) { return edge_job_end_impl(ctx); }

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

/* ===========================================================================
 * 7. edgeGeomOffsetIndexes (0x0D808 / 0x39F88)
 *
 * Signature: void offsetIndexes(r3 = EdgeGeomSpuContext* eg,
 *                               r4 = uint32_t offset16,
 *                               r5 = uint32_t numIndexes)
 * Adds offset16 to each big-endian uint16_t index in LS[eg+0x50] (16-index
 * 32-bit word-add SIMD chunks matching lifted spu_a, plus 16-bit tail matching
 * lifted spu_ah). Knob: ACV_EDGE_OFFIDX=0|1|2 (default 1).
 * ===========================================================================*/
static int acv_edge_offidx_mode(void)
{
    ACV_EDGE_TLS_KNOB("ACV_EDGE_OFFIDX", 1);
}

static SPU_THREAD_LOCAL unsigned long long t_offidx_cnt, t_offidx_chk, t_offidx_bad;

#if defined(ACV_EDGE_AVX2_DISPATCH)
EG_AVX2_TARGET
static void edge_offidx_avx2(uint8_t* p, uint32_t n16, uint32_t add32)
{
    const __m256i bswap = _mm256_setr_epi8(
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12,
        3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
    const __m256i vadd = _mm256_set1_epi32((int)add32);
    for (uint32_t i = 0u; i < n16; i++, p += 32u) {
        __m256i v = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)p), bswap);
        v = _mm256_add_epi32(v, vadd);
        _mm256_storeu_si256((__m256i*)p, _mm256_shuffle_epi8(v, bswap));
    }
}
#endif

static int edge_offset_idx_impl(spu_context* ctx, void (*lifted_fn)(spu_context*))
{
    const int mode = acv_edge_offidx_mode();
    if (!mode || t_edge_checking || g_spu_ls_dbg) return 0;

    const uint32_t eg = ctx->gpr[3]._u32[0];
    const uint32_t off16 = ctx->gpr[4]._u32[0] & 0xFFFFu;
    const uint32_t num_idx = ctx->gpr[5]._u32[0];
    if ((eg & 15u) != 0u || eg > SPU_LS_SIZE - 0x60u) return 0;
    if (num_idx > 65536u) return 0;

    const uint32_t idx_ls = eg_be32(ctx->ls + eg + 0x50u);
    const uint32_t bytes = num_idx * 2u;
    if ((idx_ls & 15u) != 0u || idx_ls > SPU_LS_SIZE || bytes > SPU_LS_SIZE - idx_ls)
        return 0;

    int do_check = 0;
    spu_context* shadow = NULL;
    if (__builtin_expect(mode == 2, 0)) {
        if (++t_offidx_cnt % acv_edge_every() == 0u) {
            shadow = eg_get_shadow(ctx);
            if (shadow) do_check = 1;
        }
    }

    if (off16 != 0u && num_idx != 0u) {
        uint8_t* p = ctx->ls + idx_ls;
        const uint32_t n16 = num_idx >> 4;
        const uint32_t add32 = (off16 << 16) | off16;
        if (n16 != 0u) {
#if defined(ACV_EDGE_AVX2_DISPATCH)
            if (__builtin_expect(eg_has_avx2_fma(), 1)) {
                edge_offidx_avx2(p, n16, add32);
                p += n16 * 32u;
            } else
#endif
            {
#if defined(ACV_EDGE_SSE)
                const __m128i bswap = _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12);
                const __m128i vadd = _mm_set1_epi32((int)add32);
                for (uint32_t i = 0u; i < n16; i++, p += 32u) {
                    __m128i v0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(p + 0)), bswap);
                    __m128i v1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(p + 16)), bswap);
                    _mm_storeu_si128((__m128i*)(p + 0),  _mm_shuffle_epi8(_mm_add_epi32(v0, vadd), bswap));
                    _mm_storeu_si128((__m128i*)(p + 16), _mm_shuffle_epi8(_mm_add_epi32(v1, vadd), bswap));
                }
#else
                for (uint32_t i = 0u; i < n16 * 8u; i++, p += 4u)
                    eg_put_be32(p, eg_be32(p) + add32);
#endif
            }
        }
        const uint32_t rem = num_idx & 15u;
        for (uint32_t i = 0u; i < rem; i++, p += 2u) {
            eg_put_be16(p, (uint16_t)(eg_be16(p) + off16));
        }
    }

    if (__builtin_expect(do_check, 0)) {
        eg_run_shadow_call(shadow, lifted_fn);
        int bad = (memcmp(ctx->ls + idx_ls, shadow->ls + idx_ls, bytes) != 0);
        t_offidx_chk++;
        t_offidx_bad += (unsigned long long)bad;
        if (bad && t_offidx_bad <= 8) {
            fprintf(stderr, "[acv-edge-offidx] MISMATCH num=%u off=0x%X idx_ls=0x%X\n",
                    num_idx, off16, idx_ls);
            fflush(stderr);
        } else if ((t_offidx_chk & (t_offidx_chk - 1)) == 0 && t_offidx_chk >= 64) {
            fprintf(stderr, "[acv-edge-offidx] spu=%u check: %llu compared, %llu mismatches\n",
                    ctx->spu_id, t_offidx_chk, t_offidx_bad);
            fflush(stderr);
        }
    }
    return 1;
}

int acv_hook_edge_offset_idx_a(spu_context* ctx) { return edge_offset_idx_impl(ctx, jq_edgegeom_a_spu_func_0000D808); }
int acv_hook_edge_offset_idx_b(spu_context* ctx) { return edge_offset_idx_impl(ctx, jq_edgegeom_b_spu_func_00039F08); }
