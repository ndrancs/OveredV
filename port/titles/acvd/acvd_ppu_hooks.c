/*
 * Armored Core: Verdict Day (BLUS31194 v01.02) - native PPU leaf hooks.
 *
 * Wired via ppu_lifter.py:
 *   --native-hook 0x01A64B14=acvd_hook_scene_cull_frustum
 *   --native-hook 0x01A5AD34=acvd_hook_world_frustum_rebuild
 *   --native-hook 0x01A55C34=acvd_hook_garage_frustum
 *
 * Game-specific addresses live here in port/titles/acvd/ so ps3recomp/ stays
 * game-agnostic. Compiled in freestanding mode inside overedvd_game.{so,dll}
 * (no host libc <math.h> / <stdio.h> dependencies).
 *
 * Shared live aspect mailbox (written by port/titles/acvd/acvd_camera.cpp in
 * VM_HLE_INJECT_BASE + 0x70FC0, inside the committed 4 KB camera scratch page):
 *   +0x00 (BE u32): magic = 0x41435644u ("ACVD")
 *   +0x04 (BE u32): IEEE-754 float bits of effective_target_aspect()
 *
 * VM_HLE_INJECT_BASE is recovered from g_vm_inl_rd_hole (always equal to
 * VM_HLE_INJECT_BASE + 0x2008u, exported in game_split.h) so zero extra host
 * ABI exports are required across the Windows/Linux game-module boundary.
 */

#define PPU_VM_INLINE 1
#include <stdint.h>
#include <string.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#include "ps3emu/ppu_lift.h"
#include "ps3emu/ps3_knob.h"

#define ACVD_ASPECT_MAILBOX_MAGIC   0x41435644u
#define ACVD_ASPECT_MAILBOX_OFF     0x70FC0u
#define ACVD_RD_HOLE_OFF            0x2008u
#ifndef OVERED_SKU_GARAGE_FRUSTUM_LR
#define OVERED_SKU_GARAGE_FRUSTUM_LR 0x0065E068u
#endif
#define ACVD_GARAGE_FRUSTUM_LR      OVERED_SKU_GARAGE_FRUSTUM_LR

static inline uint32_t acvd_bswap32(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static inline uint64_t acvd_atomic_load_u64(const void* ptr)
{
#if defined(_MSC_VER) && !defined(__clang__)
    return (uint64_t)_InterlockedCompareExchange64((volatile long long*)ptr, 0, 0);
#else
    return __atomic_load_n((const uint64_t*)ptr, __ATOMIC_ACQUIRE);
#endif
}

static int acvd_read_target_aspect(float* out_ar)
{
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t hole = g_vm_inl_rd_hole;
    if (!vm_base || hole < 0x10000u || hole > 0xCFF00000u || (hole & 0xFFFFu) != ACVD_RD_HOLE_OFF)
        return 0;
    const uint32_t mbox = (hole - ACVD_RD_HOLE_OFF) + ACVD_ASPECT_MAILBOX_OFF;
    /* Single 8-byte aligned atomic acquire load prevents torn magic/aspect reads. */
    const uint64_t packed = acvd_atomic_load_u64(vm_base + mbox);
    const uint32_t magic = acvd_bswap32((uint32_t)(packed & 0xFFFFFFFFull));
    if (magic != ACVD_ASPECT_MAILBOX_MAGIC)
        return 0;
    const uint32_t bits = acvd_bswap32((uint32_t)(packed >> 32));
    float ar = 0.0f;
    memcpy(&ar, &bits, sizeof(ar));
    if (!(ar >= 1.15f && ar <= 3.70f))
        return 0;
    *out_ar = ar;
    return 1;
#else
    (void)out_ar;
    return 0;
#endif
}

/* Idempotent widescreen cull-width computation: derives target pixel width
 * directly from height * target_ar whenever the incoming buffer has a
 * widescreen-class aspect (1.15..3.70), leaving 1:1 shadow/cubemap passes
 * completely untouched. */
static uint32_t acvd_compute_cull_width(uint32_t orig_w, uint32_t orig_h, float target_ar)
{
    if (orig_w < 160u || orig_w > 16384u || orig_h < 120u || orig_h > 4320u)
        return orig_w;
    const float buf_ar = (float)orig_w / (float)orig_h;
    if (!(buf_ar >= 1.15f && buf_ar <= 3.70f))
        return orig_w;
    double scaled = (double)orig_h * (double)target_ar + 0.5;
    if (scaled < 16.0) scaled = 16.0;
    if (scaled > 16384.0) scaled = 16384.0;
    return (uint32_t)scaled;
}

/* 0x01A64B14: TOC stub -> func_00F91088 (DLFrustum::BuildPerspective).
 * Sole caller: 0x00A483DC inside func_00A47A58 (combat scene frustum cull),
 * which loads literal immediates r8=0x500 (1280), r9=0x2D0 (720) to build a
 * local 16:9 frustum and immediately passes it to func_01183290 (sphere culler).
 * Scaling r8 here widens the scene sphere-culling frustum to match 21:9/32:9
 * and adjusts 16:10 with zero ultrawide edge pop-in. Always returns 0 so the
 * lifted TOC stub executes func_00F91088 normally. */
int acvd_hook_scene_cull_frustum(ppu_context* ctx)
{
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t orig_w = (uint32_t)ctx->gpr[8];
    const uint32_t orig_h = (uint32_t)ctx->gpr[9];
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        ctx->gpr[8] = (uint64_t)new_w;
    }
    return 0;
}

/* 0x01A5AD34: TOC stub -> func_00F91934 (DLFrustum::RebuildFromSelf).
 * Sole caller: 0x00A0FB00 inside func_00A0F60C (called from func_00A13424
 * before world_scene->vtable[+0x44]). func_00A0F60C copies render_ctx+0x3D0
 * (already carrying patched FOV + w=1280, h=720) into world_obj+0x1150, adds
 * the world-cull FOV margin, then calls 0x01A5AD34 which previously clobbered
 * world_obj+0x1150 back to 16:9 before world_scene->vtable[+0x44] ran.
 * Updating [r3 + 0x4C] idempotently from [r3 + 0x50] * target_ar keeps the
 * world frustum aligned to target_ar with exact single-applied FOV. */
int acvd_hook_world_frustum_rebuild(ppu_context* ctx)
{
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t frustum = (uint32_t)ctx->gpr[3];
    if (frustum < 0x00010000u || frustum > 0xDFFFFFA8u || (frustum & 3u) != 0u)
        return 0;
    const uint32_t orig_w = vm_read32(frustum + 0x4Cu);
    const uint32_t orig_h = vm_read32(frustum + 0x50u);
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        vm_write32(frustum + 0x4Cu, new_w);
    }
    return 0;
}

/* 0x01A55C34: TOC stub -> func_00F91088 (DLFrustum::BuildPerspective).
 * Shared by 0x00A32050 (func_00A31FB4), 0x00A323CC (func_00A321F0 deferred
 * render-thread camera), and 0x0065E068 (Garage frustum). Only scale for the
 * Garage caller (0x0065E068); the deferred render-thread callers are already
 * handled after binding the 1280x720 RSX hardware viewport so 16:10 never
 * shrinks the framebuffer viewport. */
int acvd_hook_garage_frustum(ppu_context* ctx)
{
    if ((uint32_t)ctx->lr != ACVD_GARAGE_FRUSTUM_LR)
        return 0;
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t orig_w = (uint32_t)ctx->gpr[8];
    const uint32_t orig_h = (uint32_t)ctx->gpr[9];
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        ctx->gpr[8] = (uint64_t)new_w;
    }
    return 0;
}

static int acvd_ppu_memcpy_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_MEMCPY", 1));
    return on;
}

/* 0x0018225C: Cell SDK memcpy(r3=dst, r4=src, r5=len) -> r3=(uint32_t)dst.
 * Exact parity with ACV's 0x0016BE94=acv_hook_ppu_memcpy. */
int acv_hook_ppu_memcpy(ppu_context* ctx)
{
    if (!acvd_ppu_memcpy_on()) return 0;

    const uint32_t dst = (uint32_t)ctx->gpr[3];
    const uint32_t src = (uint32_t)ctx->gpr[4];
    const uint64_t len64 = ctx->gpr[5];

    if (len64 == 0u) {
        ctx->gpr[3] = (uint64_t)dst;
        return 1;
    }
    if (__builtin_expect(len64 > 0x04000000ULL, 0))
        return 0;

    const uint32_t len = (uint32_t)len64;
    if (__builtin_expect(dst + len < dst || src + len < src, 0))
        return 0;
    if (dst == src) {
        ctx->gpr[3] = (uint64_t)dst;
        return 1;
    }
    if (__builtin_expect(dst < src + len && src < dst + len, 0))
        return 0;

#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t src_last = src + len - 1u;
    if (__builtin_expect(!(src - 0x10000u < g_vm_inl_rd_lim && src_last - 0x10000u < g_vm_inl_rd_lim), 0))
        return 0;
    if (__builtin_expect(g_vm_inl_rd_hole >= src && g_vm_inl_rd_hole <= src_last, 0))
        return 0;

    uint8_t* const dp = vm_st_run((uint64_t)dst, len);
    if (__builtin_expect(!dp, 0))
        return 0;

    memcpy(dp, vm_base + src, len);
    ctx->gpr[3] = (uint64_t)dst;
    return 1;
#else
    (void)dst; (void)src; (void)len;
    return 0;
#endif
}
