/*
 * Armored Core V (BLUS30516 01.03) - native PPU leaf hooks.
 *
 * Wired via ppu_lifter.py:
 *   --native-hook 0x0016BE94=acv_hook_ppu_memcpy
 *
 * Game-specific addresses live here in port/ so ps3recomp/ stays game-agnostic.
 *
 * Live knobs:
 *   ACV_PPU_MEMCPY=0|1  (default 1) native memcpy fast path for 0x0016BE94
 */

#define PPU_VM_INLINE 1
#include <stdint.h>
#include <string.h>
#include "ps3emu/ppu_lift.h"
#include "ps3emu/ps3_knob.h"

#if defined(_MSC_VER) && !defined(__clang__)
#ifndef __builtin_expect
#define __builtin_expect(x, v) (x)
#endif
#endif

static int acv_ppu_memcpy_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_MEMCPY", 1));
    return on;
}

/* 0x0016BE94: Cell SDK memcpy(r3=dst, r4=src, r5=len) -> r3=(uint32_t)dst.
 *
 * Falls back cleanly (returns 0 -> runs lifted 0x0016BE94) whenever:
 *  - ACV_PPU_MEMCPY=0
 *  - len > 64 MiB or 32-bit address wrap
 *  - src and dst overlap (preserves Cell memcpy's exact backward-copy behavior)
 *  - src is outside g_vm_inl_rd_lim or spans g_vm_inl_rd_hole
 *  - dst fails vm_st_run(dst, len) (out of g_vm_inl_wr_lim, st_run disabled,
 *    or any 128-byte destination cache line is SPU-reserved). */
int acv_hook_ppu_memcpy(ppu_context* ctx)
{
    if (!acv_ppu_memcpy_on()) return 0;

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
