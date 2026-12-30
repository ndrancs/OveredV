#pragma once
/*
 * acv_particle_sort_fix.h — Host-side runtime patch for Dantelion2's AltiVec
 * particle depth-key generator & sorter in Armored Core V (BLUS30516 v01.03,
 * func_0167D560) and Armored Core: Verdict Day (BLUS31194 v01.02,
 * func_0179BB3C / func_0179BB40).
 *
 * Root cause (GitHub Issue #21 — ACVD Mission 07-8 close-combat sky triangles):
 *   ppu_lifter.py previously lowered `vsubsws v30, v11, v26` using host
 *   little-endian `int32_t*` pointers on big-endian `ctx->vr[]` bytes.
 *   When an emitter's active particle count N exceeded 252 (rounded up to 256,
 *   so `(particle_idx << 16)` crossed `0x01000000`, big-endian byte[0] = 0x01),
 *   subtracting `0x00040000` (big-endian `00 04 00 00` = little-endian `0x400`)
 *   borrowed from bytes[2..3] instead of decrementing byte[0], turning every
 *   particle index 0..255 into 256..511 (5-vert fan indices 1280..2559 past
 *   the end of the inline vertex buffer).
 *
 *   New lifts already emit big-endian `vsubsws` from `ppu_lifter.py`. Installing
 *   this host-side entry detour at module load time ALSO repairs already-built
 *   user `overedv_game.{so,dll}` and `overedvd_game.{so,dll}` binaries on boot
 *   without requiring a 5-minute game-module rebuild.
 */

#include "overed_sku.h"
#include "ps3emu/ppu_lift.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(__x86_64__)
#  include <sys/mman.h>
#  include <unistd.h>
#endif

extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}

namespace acv::particle_sort_fix {

struct LiftEntryView {
    uint64_t addr;
    void (*func)(ppu_context*);
    const char* name;
};

inline bool enabled()
{
    static int s_on = -1;
    if (s_on < 0) {
        const char* e = std::getenv("ACV_PARTICLE_SORT_FIX");
        s_on = (!e || !e[0] || std::atoi(e) != 0) ? 1 : 0;
    }
    return s_on != 0;
}

inline void (*lookup_fn(const LiftEntryView* t, uint64_t n, uint64_t addr))(ppu_context*)
{
    uint64_t lo = 0, hi = n;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (t[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < n && t[lo].addr == addr) return t[lo].func;
    for (uint64_t i = 0; i < n; i++) {
        if (t[i].addr == addr) return t[i].func;
    }
    return nullptr;
}

inline uint32_t psf_bswap32(uint32_t x)
{
    return (x >> 24) | ((x >> 8) & 0xFF00u) | ((x << 8) & 0xFF0000u) | (x << 24);
}

inline uint32_t psf_rlwinm(uint32_t rs, int sh, int mb, int me)
{
    const uint32_t rot = (sh & 31) ? ((rs << (sh & 31)) | (rs >> (32 - (sh & 31)))) : rs;
    const uint32_t m_start = 0xFFFFFFFFu >> mb;
    const uint32_t m_end = (me == 31) ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
    const uint32_t mask = (mb <= me) ? (m_start & m_end) : (m_start | m_end);
    return rot & mask;
}

inline uint64_t psf_rldicl(uint64_t rs, int sh, int mb)
{
    const uint64_t rot = (sh & 63) ? ((rs << (sh & 63)) | (rs >> (64 - (sh & 63)))) : rs;
    const uint64_t mask = (mb == 0) ? ~0ULL : (~0ULL >> mb);
    return rot & mask;
}

inline void psf_vldf4(const void* v, float o[4])
{
    const uint8_t* p = static_cast<const uint8_t*>(v);
    for (int i = 0; i < 4; i++) {
        uint32_t b;
        std::memcpy(&b, p + i * 4, 4);
        b = psf_bswap32(b);
        std::memcpy(&o[i], &b, 4);
    }
}

inline void psf_vstf4(void* v, const float in[4])
{
    uint8_t* p = static_cast<uint8_t*>(v);
    for (int i = 0; i < 4; i++) {
        uint32_t b;
        std::memcpy(&b, &in[i], 4);
        b = psf_bswap32(b);
        std::memcpy(p + i * 4, &b, 4);
    }
}

inline void psf_vldu4(const void* v, uint32_t o[4])
{
    const uint8_t* p = static_cast<const uint8_t*>(v);
    for (int i = 0; i < 4; i++) {
        uint32_t b;
        std::memcpy(&b, p + i * 4, 4);
        o[i] = psf_bswap32(b);
    }
}

inline void psf_vstu4(void* v, const uint32_t in[4])
{
    uint8_t* p = static_cast<uint8_t*>(v);
    for (int i = 0; i < 4; i++) {
        const uint32_t b = psf_bswap32(in[i]);
        std::memcpy(p + i * 4, &b, 4);
    }
}

inline void psf_vslw(void* d, const void* va, const void* vb)
{
    uint32_t a[4], b[4], r[4];
    psf_vldu4(va, a);
    psf_vldu4(vb, b);
    for (int i = 0; i < 4; i++) r[i] = a[i] << (b[i] & 31u);
    psf_vstu4(d, r);
}

inline void psf_lvlx(void* d, const uint8_t* m, uint32_t sh)
{
    uint8_t* p = static_cast<uint8_t*>(d);
    for (int i = 0; i < 16; i++) {
        p[i] = (sh + static_cast<uint32_t>(i) < 16u) ? m[sh + i] : 0u;
    }
}

inline void psf_vsubfp(void* d, const void* va, const void* vb)
{
    float a[4], b[4], r[4];
    psf_vldf4(va, a);
    psf_vldf4(vb, b);
    for (int i = 0; i < 4; i++) r[i] = a[i] - b[i];
    psf_vstf4(d, r);
}

inline void psf_vrefp(void* d, const void* vb)
{
    float b[4], r[4];
    psf_vldf4(vb, b);
    for (int i = 0; i < 4; i++) r[i] = 1.0f / b[i];
    psf_vstf4(d, r);
}

inline void psf_vmaddfp(void* d, const void* va, const void* vb, const void* vc)
{
    float a[4], b[4], c[4], r[4];
    psf_vldf4(va, a);
    psf_vldf4(vb, b);
    psf_vldf4(vc, c);
    for (int i = 0; i < 4; i++) r[i] = a[i] * c[i] + b[i];
    psf_vstf4(d, r);
}

inline void psf_vnmsubfp(void* d, const void* va, const void* vb, const void* vc)
{
    float a[4], b[4], c[4], r[4];
    psf_vldf4(va, a);
    psf_vldf4(vb, b);
    psf_vldf4(vc, c);
    for (int i = 0; i < 4; i++) r[i] = b[i] - a[i] * c[i];
    psf_vstf4(d, r);
}

inline void psf_vcmpeqfp(void* d, const void* va, const void* vb)
{
    float a[4], b[4];
    uint32_t r[4];
    psf_vldf4(va, a);
    psf_vldf4(vb, b);
    for (int i = 0; i < 4; i++) r[i] = (a[i] == b[i]) ? ~0u : 0u;
    std::memcpy(d, r, 16);
}

inline void psf_vsubsws(void* d, const void* va, const void* vb)
{
    uint32_t a[4], b[4], out[4];
    psf_vldu4(va, a);
    psf_vldu4(vb, b);
    for (int i = 0; i < 4; i++) {
        const int64_t r = static_cast<int64_t>(static_cast<int32_t>(a[i])) -
                          static_cast<int64_t>(static_cast<int32_t>(b[i]));
        out[i] = static_cast<uint32_t>(static_cast<int32_t>(
            r > 0x7FFFFFFFLL ? 0x7FFFFFFFLL : (r < -0x80000000LL ? -0x80000000LL : r)));
    }
    psf_vstu4(d, out);
}

inline void psf_store_vctuxs0_v2(ppu_context* ctx)
{
    float b[4];
    psf_vldf4(&ctx->vr[2], b);
    uint32_t d[4];
    for (int i = 0; i < 4; i++) {
        const float v = b[i];
        d[i] = (v != v) ? 0u : (v >= 4294967295.0f ? 4294967295u : (v <= 0.0f ? 0u : static_cast<uint32_t>(v)));
    }
    psf_vstu4(&ctx->vr[2], d);
    ctx->gpr[9] = psf_rldicl(ctx->gpr[3], 0, 32);
    ctx->gpr[3] = ctx->gpr[9];
    const uint64_t ea = ctx->gpr[9] & ~0xFULL;
    std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[2], 16);
}

inline void (*s_acvd_sort_0178D0EC)(ppu_context*) = nullptr;
inline void (*s_acv_sort_0166C274)(ppu_context*) = nullptr;

inline void acvd_fixed_func_0179BB40(ppu_context* ctx)
{
    const uint64_t cs_22 = ctx->gpr[22], cs_23 = ctx->gpr[23], cs_24 = ctx->gpr[24];
    const uint64_t cs_25 = ctx->gpr[25], cs_26 = ctx->gpr[26], cs_27 = ctx->gpr[27];
    const uint64_t cs_28 = ctx->gpr[28], cs_29 = ctx->gpr[29], cs_30 = ctx->gpr[30];
    const uint64_t cs_31 = ctx->gpr[31];

    ctx->gpr[0] = 0xE0;
    { uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[10]); d[0] = d[1] = d[2] = d[3] = 0xFFFFFFFFu; }
    vm_write64(ctx->gpr[1] - 0x1E0, ctx->gpr[1]);
    ctx->gpr[1] -= 0x1E0;
    ctx->gpr[11] = ctx->gpr[2] - 21108;
    std::memset(&ctx->vr[6], 0, 16);
    psf_vslw(&ctx->vr[10], &ctx->vr[10], &ctx->vr[10]);

    for (int k = 0; k < 10; k++) {
        const uint64_t ea = (ctx->gpr[1] + static_cast<uint64_t>(0xE0 + k * 0x10)) & ~0xFULL;
        std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[22 + k], 16);
    }
    {
        const uint64_t ea = ctx->gpr[11];
        psf_lvlx(&ctx->vr[8], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[8]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }

    ctx->gpr[0] = ctx->lr;
    vm_write64(ctx->gpr[1] + 0x190, ctx->gpr[22]);
    vm_write64(ctx->gpr[1] + 0x1F0, ctx->gpr[0]);
    for (int k = 0; k < 9; k++) {
        vm_write64(ctx->gpr[1] + 0x198 + static_cast<uint64_t>(k * 8), ctx->gpr[23 + k]);
    }

    { const uint64_t ea = (ctx->gpr[9] + 0x10) & ~0xFULL; std::memcpy(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea), 16); }
    { const uint32_t tmp = vm_read32(ctx->gpr[8] + 0x20); float ftmp; std::memcpy(&ftmp, &tmp, 4); ctx->fpr[0] = ftmp; }
    ctx->gpr[8] += 0x20;
    { const uint64_t ea = ctx->gpr[9] & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
    ctx->gpr[9] = 0x90;
    { const float ftmp = static_cast<float>(ctx->fpr[0]); uint32_t tmp; std::memcpy(&tmp, &ftmp, 4); vm_write32(ctx->gpr[1] + 0xD0, tmp); }

    ctx->gpr[22] = ctx->gpr[4];
    ctx->gpr[4] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4] + 3), 30, 2, 31);
    {
        const uint64_t ea = ctx->gpr[8] + 0xC;
        psf_lvlx(&ctx->vr[3], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[25]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[3])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    ctx->gpr[23] = ctx->gpr[3];
    ctx->gpr[31] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 4, 0, 27);
    ctx->gpr[26] = ctx->gpr[5];
    {
        const uint64_t ea = ctx->gpr[8] + 4;
        psf_lvlx(&ctx->vr[4], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[23]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[4])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    ctx->gpr[27] = ctx->gpr[6];
    ctx->gpr[28] = ctx->gpr[7];
    ctx->gpr[24] = ctx->gpr[1] + 0xC0;
    ctx->gpr[30] = psf_rldicl(ctx->gpr[3], 0, 32);
    {
        const uint64_t ea = ctx->gpr[8] + 8;
        psf_lvlx(&ctx->vr[5], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[24]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[5])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    { const uint64_t ea = (ctx->gpr[1] + 0x90) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[1], 16); }
    ctx->gpr[8] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 18, 0, 13);
    ctx->gpr[9] = vm_read32(ctx->gpr[2] - 0x528C);
    ctx->gpr[25] = 0xC0;
    { const uint64_t ea = (ctx->gpr[1] + 0xA0) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[0], 16); }
    { const uint64_t ea = ctx->gpr[9] & ~0xFULL; std::memcpy(&ctx->vr[7], vm_base + static_cast<uint32_t>(ea), 16); }

    ctx->gpr[9] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 2, 0, 29);
    ctx->gpr[10] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 3), 16, 0, 15);
    ctx->gpr[11] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 1), 16, 0, 15);
    ctx->gpr[9] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 2), 16, 0, 15);

    {
        const uint64_t ea = ctx->gpr[1] + 0xA8;
        psf_lvlx(&ctx->vr[9], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[9]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    {
        const uint64_t ea = ctx->gpr[1] + 0x98;
        psf_lvlx(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[1]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    psf_vsubfp(&ctx->vr[1], &ctx->vr[1], &ctx->vr[9]);

    vm_write32(ctx->gpr[1] + 0x70, static_cast<uint32_t>(ctx->gpr[8]));
    vm_write32(ctx->gpr[1] + 0x74, static_cast<uint32_t>(ctx->gpr[11]));
    vm_write32(ctx->gpr[1] + 0x78, static_cast<uint32_t>(ctx->gpr[9]));
    vm_write32(ctx->gpr[1] + 0x7C, static_cast<uint32_t>(ctx->gpr[10]));

    {
        const uint64_t ea = (ctx->gpr[1] + 0xD0) & ~3ULL;
        std::memset(&ctx->vr[13], 0, 16);
        std::memcpy(reinterpret_cast<uint8_t*>(&ctx->vr[13]) + (ea & 15ULL), vm_base + static_cast<uint32_t>(ea), 4);
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[22]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[13])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }

    { const uint64_t ea = (ctx->gpr[1] + 0x70) & ~0xFULL; std::memcpy(&ctx->vr[11], vm_base + static_cast<uint32_t>(ea), 16); }
    psf_vrefp(&ctx->vr[12], &ctx->vr[1]);

    for (int k = 0; k < 4; k++) {
        vm_write32(ctx->gpr[1] + 0x80 + static_cast<uint64_t>(k * 4), 0x00040000u);
        vm_write32(ctx->gpr[1] + 0xB0 + static_cast<uint64_t>(k * 4), 0x0000FFFFu);
    }
    { const uint64_t ea = (ctx->gpr[1] + 0x80) & ~0xFULL; std::memcpy(&ctx->vr[26], vm_base + static_cast<uint32_t>(ea), 16); }
    { const uint64_t ea = (ctx->gpr[1] + 0xB0) & ~0xFULL; std::memcpy(&ctx->vr[27], vm_base + static_cast<uint32_t>(ea), 16); }

    psf_vnmsubfp(&ctx->vr[0], &ctx->vr[1], &ctx->vr[7], &ctx->vr[12]);
    psf_vmaddfp(&ctx->vr[0], &ctx->vr[12], &ctx->vr[12], &ctx->vr[0]);
    psf_vnmsubfp(&ctx->vr[1], &ctx->vr[1], &ctx->vr[7], &ctx->vr[0]);
    psf_vcmpeqfp(&ctx->vr[13], &ctx->vr[0], &ctx->vr[0]);
    psf_vmaddfp(&ctx->vr[0], &ctx->vr[0], &ctx->vr[0], &ctx->vr[1]);
    {
        uint64_t* d = reinterpret_cast<uint64_t*>(&ctx->vr[12]);
        const uint64_t* a = reinterpret_cast<const uint64_t*>(&ctx->vr[12]);
        const uint64_t* b = reinterpret_cast<const uint64_t*>(&ctx->vr[0]);
        const uint64_t* c = reinterpret_cast<const uint64_t*>(&ctx->vr[13]);
        d[0] = (a[0] & ~c[0]) | (b[0] & c[0]);
        d[1] = (a[1] & ~c[1]) | (b[1] & c[1]);
    }
    psf_vmaddfp(&ctx->vr[29], &ctx->vr[8], &ctx->vr[10], &ctx->vr[12]);
    psf_vnmsubfp(&ctx->vr[28], &ctx->vr[9], &ctx->vr[6], &ctx->vr[29]);

    do {
        ctx->gpr[31] += static_cast<uint64_t>(static_cast<int64_t>(-16));
        psf_vsubsws(&ctx->vr[30], &ctx->vr[11], &ctx->vr[26]);
        ctx->gpr[3] = psf_rldicl(ctx->gpr[24], 0, 32);
        ctx->gpr[29] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(ctx->gpr[31])));
        ctx->gpr[7] = ctx->gpr[31];
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[26]) & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[27]) & ~0xFULL; std::memcpy(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea), 16); }
        psf_vmaddfp(&ctx->vr[0], &ctx->vr[22], &ctx->vr[25], &ctx->vr[0]);
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[28]) & ~0xFULL; std::memcpy(&ctx->vr[2], vm_base + static_cast<uint32_t>(ea), 16); }
        psf_vmaddfp(&ctx->vr[1], &ctx->vr[23], &ctx->vr[0], &ctx->vr[1]);
        psf_vmaddfp(&ctx->vr[2], &ctx->vr[24], &ctx->vr[1], &ctx->vr[2]);
        psf_vmaddfp(&ctx->vr[2], &ctx->vr[2], &ctx->vr[28], &ctx->vr[29]);
        ctx->lr = 0x0179BD54ULL;
        psf_store_vctuxs0_v2(ctx);
        { const uint64_t ea = (ctx->gpr[1] + ctx->gpr[25]) & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
        std::memcpy(&ctx->vr[11], &ctx->vr[30], 16);
        {
            uint64_t* d = reinterpret_cast<uint64_t*>(&ctx->vr[31]);
            const uint64_t* a = reinterpret_cast<const uint64_t*>(&ctx->vr[30]);
            const uint64_t* b = reinterpret_cast<const uint64_t*>(&ctx->vr[0]);
            const uint64_t* c = reinterpret_cast<const uint64_t*>(&ctx->vr[27]);
            d[0] = (a[0] & ~c[0]) | (b[0] & c[0]);
            d[1] = (a[1] & ~c[1]) | (b[1] & c[1]);
        }
        const int32_t rem = static_cast<int32_t>(ctx->gpr[31]);
        ctx->crf[7] = static_cast<uint8_t>((rem < 0) ? 8u : ((rem > 0) ? 4u : 2u));
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[30]) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[31], 16); }
    } while (!(ctx->crf[7] & 2u));

    ctx->gpr[4] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[22]), 2, 0, 29);
    ctx->gpr[3] = ctx->gpr[30];
    ctx->gpr[4] = psf_rldicl(ctx->gpr[23] + ctx->gpr[4], 0, 32);
    ctx->gpr[5] = ctx->gpr[31];
    ctx->lr = 0x0179BD88ULL;
    if (s_acvd_sort_0178D0EC) {
        /* Inline func_0178D0E0 prologue then call func_0178D0EC (which drains its own trampolines). */
        ctx->gpr[5] = ctx->gpr[3];
        ctx->gpr[0] = ctx->lr;
        ctx->gpr[3] = psf_rldicl(ctx->gpr[3], 0, 32);
        s_acvd_sort_0178D0EC(ctx);
    }

    for (int k = 0; k < 10; k++) {
        const uint64_t ea = (ctx->gpr[1] + static_cast<uint64_t>(0xE0 + k * 0x10)) & ~0xFULL;
        std::memcpy(&ctx->vr[22 + k], vm_base + static_cast<uint32_t>(ea), 16);
    }
    ctx->gpr[22] = cs_22; ctx->gpr[23] = cs_23; ctx->gpr[24] = cs_24;
    ctx->gpr[25] = cs_25; ctx->gpr[26] = cs_26; ctx->gpr[27] = cs_27;
    ctx->gpr[28] = cs_28; ctx->gpr[29] = cs_29; ctx->gpr[30] = cs_30;
    ctx->gpr[31] = cs_31;
    ctx->gpr[0] = vm_read64(ctx->gpr[1] + 0x1F0);
    ctx->gpr[1] += 0x1E0;
    ctx->lr = ctx->gpr[0];
}

inline void acv_fixed_func_0167D560(ppu_context* ctx)
{
    const uint64_t cs_21 = ctx->gpr[21], cs_22 = ctx->gpr[22], cs_23 = ctx->gpr[23];
    const uint64_t cs_24 = ctx->gpr[24], cs_25 = ctx->gpr[25], cs_26 = ctx->gpr[26];
    const uint64_t cs_27 = ctx->gpr[27], cs_28 = ctx->gpr[28], cs_29 = ctx->gpr[29];
    const uint64_t cs_30 = ctx->gpr[30], cs_31 = ctx->gpr[31];

    ctx->gpr[0] = 0xE0;
    { uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[10]); d[0] = d[1] = d[2] = d[3] = 0xFFFFFFFFu; }
    vm_write64(ctx->gpr[1] - 0x1E0, ctx->gpr[1]);
    ctx->gpr[1] -= 0x1E0;
    std::memset(&ctx->vr[6], 0, 16);
    psf_vslw(&ctx->vr[10], &ctx->vr[10], &ctx->vr[10]);

    for (int k = 0; k < 10; k++) {
        const uint64_t ea = (ctx->gpr[1] + static_cast<uint64_t>(0xE0 + k * 0x10)) & ~0xFULL;
        std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[22 + k], 16);
    }

    ctx->gpr[0] = ctx->lr;
    vm_write64(ctx->gpr[1] + 0x188, ctx->gpr[21]);
    vm_write64(ctx->gpr[1] + 0x1F0, ctx->gpr[0]);
    for (int k = 0; k < 10; k++) {
        vm_write64(ctx->gpr[1] + 0x190 + static_cast<uint64_t>(k * 8), ctx->gpr[22 + k]);
    }

    { const uint64_t ea = (ctx->gpr[9] + 0x10) & ~0xFULL; std::memcpy(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea), 16); }
    { const uint32_t tmp = vm_read32(ctx->gpr[8] + 0x20); float ftmp; std::memcpy(&ftmp, &tmp, 4); ctx->fpr[0] = ftmp; }
    ctx->gpr[8] += 0x20;
    { const uint64_t ea = ctx->gpr[9] & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
    ctx->gpr[9] = 0x90;
    { const float ftmp = static_cast<float>(ctx->fpr[0]); uint32_t tmp; std::memcpy(&tmp, &ftmp, 4); vm_write32(ctx->gpr[1] + 0xD0, tmp); }

    ctx->gpr[21] = ctx->gpr[4];
    ctx->gpr[30] = vm_read32(ctx->gpr[2] - 0x28B0);
    ctx->gpr[11] = ctx->gpr[30] - 32592;
    ctx->gpr[4] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4] + 3), 30, 2, 31);
    {
        const uint64_t ea = ctx->gpr[8] + 0xC;
        psf_lvlx(&ctx->vr[3], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[25]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[3])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    ctx->gpr[22] = ctx->gpr[3];
    ctx->gpr[31] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 4, 0, 27);
    {
        const uint64_t ea = ctx->gpr[8] + 4;
        psf_lvlx(&ctx->vr[4], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[23]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[4])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    {
        const uint64_t ea = ctx->gpr[11];
        psf_lvlx(&ctx->vr[8], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[8]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    ctx->gpr[25] = ctx->gpr[5];
    ctx->gpr[26] = ctx->gpr[6];
    ctx->gpr[27] = ctx->gpr[7];
    ctx->gpr[23] = ctx->gpr[1] + 0xC0;
    {
        const uint64_t ea = ctx->gpr[8] + 8;
        psf_lvlx(&ctx->vr[5], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[24]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[5])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    { const uint64_t ea = (ctx->gpr[1] + 0x90) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[1], 16); }
    ctx->gpr[8] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 18, 0, 13);
    ctx->gpr[9] = vm_read32(ctx->gpr[30] - 0x7F6C);
    ctx->gpr[28] = psf_rldicl(ctx->gpr[3], 0, 32);
    ctx->gpr[24] = 0xC0;
    { const uint64_t ea = (ctx->gpr[1] + 0xA0) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[0], 16); }
    { const uint64_t ea = ctx->gpr[9] & ~0xFULL; std::memcpy(&ctx->vr[7], vm_base + static_cast<uint32_t>(ea), 16); }

    ctx->gpr[9] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[4]), 2, 0, 29);
    ctx->gpr[10] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 3), 16, 0, 15);
    ctx->gpr[11] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 1), 16, 0, 15);
    ctx->gpr[9] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[9] + 2), 16, 0, 15);

    {
        const uint64_t ea = ctx->gpr[1] + 0xA8;
        psf_lvlx(&ctx->vr[9], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[9]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    {
        const uint64_t ea = ctx->gpr[1] + 0x98;
        psf_lvlx(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea & ~0xFULL), static_cast<uint32_t>(ea & 0xFULL));
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[1]);
        const uint32_t val = d[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }
    psf_vsubfp(&ctx->vr[1], &ctx->vr[1], &ctx->vr[9]);

    vm_write32(ctx->gpr[1] + 0x70, static_cast<uint32_t>(ctx->gpr[8]));
    vm_write32(ctx->gpr[1] + 0x74, static_cast<uint32_t>(ctx->gpr[11]));
    vm_write32(ctx->gpr[1] + 0x78, static_cast<uint32_t>(ctx->gpr[9]));
    vm_write32(ctx->gpr[1] + 0x7C, static_cast<uint32_t>(ctx->gpr[10]));

    {
        const uint64_t ea = (ctx->gpr[1] + 0xD0) & ~3ULL;
        std::memset(&ctx->vr[13], 0, 16);
        std::memcpy(reinterpret_cast<uint8_t*>(&ctx->vr[13]) + (ea & 15ULL), vm_base + static_cast<uint32_t>(ea), 4);
        uint32_t* d = reinterpret_cast<uint32_t*>(&ctx->vr[22]);
        const uint32_t val = reinterpret_cast<uint32_t*>(&ctx->vr[13])[0];
        d[0] = d[1] = d[2] = d[3] = val;
    }

    { const uint64_t ea = (ctx->gpr[1] + 0x70) & ~0xFULL; std::memcpy(&ctx->vr[11], vm_base + static_cast<uint32_t>(ea), 16); }
    psf_vrefp(&ctx->vr[12], &ctx->vr[1]);

    for (int k = 0; k < 4; k++) {
        vm_write32(ctx->gpr[1] + 0x80 + static_cast<uint64_t>(k * 4), 0x00040000u);
        vm_write32(ctx->gpr[1] + 0xB0 + static_cast<uint64_t>(k * 4), 0x0000FFFFu);
    }
    { const uint64_t ea = (ctx->gpr[1] + 0x80) & ~0xFULL; std::memcpy(&ctx->vr[26], vm_base + static_cast<uint32_t>(ea), 16); }
    { const uint64_t ea = (ctx->gpr[1] + 0xB0) & ~0xFULL; std::memcpy(&ctx->vr[27], vm_base + static_cast<uint32_t>(ea), 16); }

    psf_vnmsubfp(&ctx->vr[0], &ctx->vr[1], &ctx->vr[7], &ctx->vr[12]);
    psf_vmaddfp(&ctx->vr[0], &ctx->vr[12], &ctx->vr[12], &ctx->vr[0]);
    psf_vnmsubfp(&ctx->vr[1], &ctx->vr[1], &ctx->vr[7], &ctx->vr[0]);
    psf_vcmpeqfp(&ctx->vr[13], &ctx->vr[0], &ctx->vr[0]);
    psf_vmaddfp(&ctx->vr[0], &ctx->vr[0], &ctx->vr[0], &ctx->vr[1]);
    {
        uint64_t* d = reinterpret_cast<uint64_t*>(&ctx->vr[12]);
        const uint64_t* a = reinterpret_cast<const uint64_t*>(&ctx->vr[12]);
        const uint64_t* b = reinterpret_cast<const uint64_t*>(&ctx->vr[0]);
        const uint64_t* c = reinterpret_cast<const uint64_t*>(&ctx->vr[13]);
        d[0] = (a[0] & ~c[0]) | (b[0] & c[0]);
        d[1] = (a[1] & ~c[1]) | (b[1] & c[1]);
    }
    psf_vmaddfp(&ctx->vr[29], &ctx->vr[8], &ctx->vr[10], &ctx->vr[12]);
    psf_vnmsubfp(&ctx->vr[28], &ctx->vr[9], &ctx->vr[6], &ctx->vr[29]);

    do {
        ctx->gpr[31] += static_cast<uint64_t>(static_cast<int64_t>(-16));
        psf_vsubsws(&ctx->vr[30], &ctx->vr[11], &ctx->vr[26]);
        ctx->gpr[3] = psf_rldicl(ctx->gpr[23], 0, 32);
        ctx->gpr[29] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(ctx->gpr[31])));
        ctx->gpr[7] = ctx->gpr[31];
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[25]) & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[26]) & ~0xFULL; std::memcpy(&ctx->vr[1], vm_base + static_cast<uint32_t>(ea), 16); }
        psf_vmaddfp(&ctx->vr[0], &ctx->vr[22], &ctx->vr[25], &ctx->vr[0]);
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[27]) & ~0xFULL; std::memcpy(&ctx->vr[2], vm_base + static_cast<uint32_t>(ea), 16); }
        psf_vmaddfp(&ctx->vr[1], &ctx->vr[23], &ctx->vr[0], &ctx->vr[1]);
        psf_vmaddfp(&ctx->vr[2], &ctx->vr[24], &ctx->vr[1], &ctx->vr[2]);
        psf_vmaddfp(&ctx->vr[2], &ctx->vr[2], &ctx->vr[28], &ctx->vr[29]);
        ctx->lr = 0x0167D77CULL;
        psf_store_vctuxs0_v2(ctx);
        { const uint64_t ea = (ctx->gpr[1] + ctx->gpr[24]) & ~0xFULL; std::memcpy(&ctx->vr[0], vm_base + static_cast<uint32_t>(ea), 16); }
        std::memcpy(&ctx->vr[11], &ctx->vr[30], 16);
        {
            uint64_t* d = reinterpret_cast<uint64_t*>(&ctx->vr[31]);
            const uint64_t* a = reinterpret_cast<const uint64_t*>(&ctx->vr[30]);
            const uint64_t* b = reinterpret_cast<const uint64_t*>(&ctx->vr[0]);
            const uint64_t* c = reinterpret_cast<const uint64_t*>(&ctx->vr[27]);
            d[0] = (a[0] & ~c[0]) | (b[0] & c[0]);
            d[1] = (a[1] & ~c[1]) | (b[1] & c[1]);
        }
        const int32_t rem = static_cast<int32_t>(ctx->gpr[31]);
        ctx->crf[7] = static_cast<uint8_t>((rem < 0) ? 8u : ((rem > 0) ? 4u : 2u));
        { const uint64_t ea = (ctx->gpr[29] + ctx->gpr[28]) & ~0xFULL; std::memcpy(vm_base + static_cast<uint32_t>(ea), &ctx->vr[31], 16); }
    } while (!(ctx->crf[7] & 2u));

    ctx->gpr[4] = psf_rlwinm(static_cast<uint32_t>(ctx->gpr[21]), 2, 0, 29);
    ctx->gpr[3] = ctx->gpr[28];
    ctx->gpr[4] = psf_rldicl(ctx->gpr[22] + ctx->gpr[4], 0, 32);
    ctx->gpr[5] = ctx->gpr[31];
    ctx->lr = 0x0167D7B0ULL;
    if (s_acv_sort_0166C274) {
        ctx->gpr[5] = ctx->gpr[3];
        ctx->gpr[0] = ctx->lr;
        ctx->gpr[3] = psf_rldicl(ctx->gpr[3], 0, 32);
        s_acv_sort_0166C274(ctx);
    }

    for (int k = 0; k < 10; k++) {
        const uint64_t ea = (ctx->gpr[1] + static_cast<uint64_t>(0xE0 + k * 0x10)) & ~0xFULL;
        std::memcpy(&ctx->vr[22 + k], vm_base + static_cast<uint32_t>(ea), 16);
    }
    ctx->gpr[21] = cs_21; ctx->gpr[22] = cs_22; ctx->gpr[23] = cs_23;
    ctx->gpr[24] = cs_24; ctx->gpr[25] = cs_25; ctx->gpr[26] = cs_26;
    ctx->gpr[27] = cs_27; ctx->gpr[28] = cs_28; ctx->gpr[29] = cs_29;
    ctx->gpr[30] = cs_30; ctx->gpr[31] = cs_31;
    ctx->gpr[0] = vm_read64(ctx->gpr[1] + 0x1F0);
    ctx->gpr[1] += 0x1E0;
    ctx->lr = ctx->gpr[0];
}

inline bool patch_x64_entry(void (*target_fn)(ppu_context*), void (*replacement_fn)(ppu_context*))
{
    if (!target_fn || !replacement_fn || target_fn == replacement_fn) return false;
#if defined(__x86_64__) || defined(_M_X64)
    auto* code = reinterpret_cast<uint8_t*>(target_fn);
    /* Avoid patching tiny stubs (<32 bytes) if an immediate ret/jmp sits at entry. */
    if (code[0] == 0xC3u || code[0] == 0xE9u || code[0] == 0xEBu) return false;
    uint8_t patch[14];
    patch[0] = 0xFFu;
    patch[1] = 0x25u;
    patch[2] = 0x00u;
    patch[3] = 0x00u;
    patch[4] = 0x00u;
    patch[5] = 0x00u;
    const uint64_t dst = reinterpret_cast<uintptr_t>(replacement_fn);
    std::memcpy(patch + 6, &dst, sizeof(dst));
    if (std::memcmp(code, patch, sizeof(patch)) == 0) return true;
#  if defined(_WIN32)
    DWORD old_prot = 0;
    if (!VirtualProtect(code, sizeof(patch), PAGE_EXECUTE_READWRITE, &old_prot)) return false;
    std::memcpy(code, patch, sizeof(patch));
    DWORD dummy = 0;
    (void)VirtualProtect(code, sizeof(patch), old_prot, &dummy);
    FlushInstructionCache(GetCurrentProcess(), code, sizeof(patch));
    return true;
#  else
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;
    const uintptr_t mask = ~static_cast<uintptr_t>(ps - 1);
    const uintptr_t p0 = reinterpret_cast<uintptr_t>(code) & mask;
    const uintptr_t p1 = (reinterpret_cast<uintptr_t>(code) + sizeof(patch) + static_cast<uintptr_t>(ps - 1)) & mask;
    if (mprotect(reinterpret_cast<void*>(p0), static_cast<size_t>(p1 - p0), PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return false;
    }
    std::memcpy(code, patch, sizeof(patch));
    (void)mprotect(reinterpret_cast<void*>(p0), static_cast<size_t>(p1 - p0), PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + sizeof(patch)));
    return true;
#  endif
#else
    (void)target_fn;
    (void)replacement_fn;
    return false;
#endif
}

inline void install_acvd(const void* func_table, uint64_t count)
{
    if (!enabled() || !func_table || count == 0) return;
    const auto& sku = overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194);
    const auto& ps  = sku.particle_sort;
    if (!sku.hooks_ready || ps.sort_helper_ea == 0u || ps.depth_key_fn_ea == 0u) return;
    const auto* t = static_cast<const LiftEntryView*>(func_table);
    s_acvd_sort_0178D0EC = lookup_fn(t, count, ps.sort_helper_ea);
    if (!s_acvd_sort_0178D0EC) return;
    auto* f3c = ps.depth_key_thunk_ea ? lookup_fn(t, count, ps.depth_key_thunk_ea) : nullptr;
    auto* f40 = lookup_fn(t, count, ps.depth_key_fn_ea);
    const bool p3c = patch_x64_entry(f3c, acvd_fixed_func_0179BB40);
    const bool p40 = patch_x64_entry(f40, acvd_fixed_func_0179BB40);
    if (ps.depth_key_thunk_ea) {
        ppu_register_function(ps.depth_key_thunk_ea, acvd_fixed_func_0179BB40);
    }
    ppu_register_function(ps.depth_key_fn_ea, acvd_fixed_func_0179BB40);
    if (p3c || p40) {
        std::fprintf(stderr, "[overedv-acvd] installed AltiVec vsubsws particle depth-sort fix (%s 0x%08X)\n",
                     sku.serial, ps.depth_key_fn_ea);
    }
}

inline void install_acv(const void* func_table, uint64_t count)
{
    if (!enabled() || !func_table || count == 0) return;
    const auto& sku = overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516);
    const auto& ps  = sku.particle_sort;
    if (!sku.hooks_ready || ps.sort_helper_ea == 0u || ps.depth_key_fn_ea == 0u) return;
    const auto* t = static_cast<const LiftEntryView*>(func_table);
    s_acv_sort_0166C274 = lookup_fn(t, count, ps.sort_helper_ea);
    if (!s_acv_sort_0166C274) return;
    auto* f60 = lookup_fn(t, count, ps.depth_key_fn_ea);
    const bool p60 = patch_x64_entry(f60, acv_fixed_func_0167D560);
    ppu_register_function(ps.depth_key_fn_ea, acv_fixed_func_0167D560);
    if (p60) {
        std::fprintf(stderr, "[overedv-host] installed AltiVec vsubsws particle depth-sort fix (%s 0x%08X)\n",
                     sku.serial, ps.depth_key_fn_ea);
    }
}

} // namespace acv::particle_sort_fix
