/* Unit tests for port/titles/acvd/acvd_ppu_hooks.c (BLUS31194 frustum native hooks). */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps3emu/ppu_lift.h"

/* Host runtime symbols expected by PPU_VM_INLINE in acvd_ppu_hooks.c */
uint8_t* vm_base = NULL;
unsigned g_vm_inl_rd_lim = 0;
unsigned g_vm_inl_wr_lim = 0;
unsigned g_vm_inl_rd_hole = 0;
uint8_t* g_spu_resv_lines = NULL;
uint32_t g_spu_coh_armed_line = 0;
uint8_t* g_spu_coh_bitmap = NULL;

uint8_t  vm_read8(uint64_t a)  { return vm_base[(uint32_t)a]; }
uint16_t vm_read16(uint64_t a) { uint16_t v; memcpy(&v, vm_base + (uint32_t)a, 2); return __builtin_bswap16(v); }
uint32_t vm_read32(uint64_t a) { uint32_t v; memcpy(&v, vm_base + (uint32_t)a, 4); return __builtin_bswap32(v); }
uint64_t vm_read64(uint64_t a) { uint64_t v; memcpy(&v, vm_base + (uint32_t)a, 8); return __builtin_bswap64(v); }
void vm_write8(uint64_t a, uint8_t v)   { vm_base[(uint32_t)a] = v; }
void vm_write16(uint64_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(vm_base + (uint32_t)a, &v, 2); }
void vm_write32(uint64_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + (uint32_t)a, &v, 4); }
void vm_write64(uint64_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(vm_base + (uint32_t)a, &v, 8); }
int  g_vm_st_run_off = 0;

int acvd_hook_scene_cull_frustum(ppu_context* ctx);
int acvd_hook_world_frustum_rebuild(ppu_context* ctx);
int acvd_hook_garage_frustum(ppu_context* ctx);

static uint32_t f2u(float f)
{
    uint32_t u = 0;
    memcpy(&u, &f, 4);
    return u;
}

static void write_mbox(uint32_t hle_base, uint32_t magic, float ar)
{
    vm_write32(hle_base + 0x70FC0u, magic);
    vm_write32(hle_base + 0x70FC4u, f2u(ar));
}

int main(void)
{
    const uint32_t kVmSize = 0x200000u;
    const uint32_t kHleBase = 0x100000u;
    vm_base = (uint8_t*)calloc(1, kVmSize);
    assert(vm_base != NULL);
    g_vm_inl_rd_lim = kVmSize - 0x10000u;
    g_vm_inl_wr_lim = kVmSize - 0x10000u;
    g_vm_inl_rd_hole = kHleBase + 0x2008u;

    ppu_context ctx;
    memset(&ctx, 0, sizeof(ctx));

    /* 1. Uninitialized mailbox (magic != 0x41435644): must be a safe no-op */
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);

    /* 2. 32:9 scene cull frustum (0x01A64B14): scales 1280x720 -> 2560x720 */
    write_mbox(kHleBase, 0x41435644u, 32.0f / 9.0f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 2560u);

    /* 3. 16:10 scene cull frustum: scales 1280x720 -> 1152x720 */
    write_mbox(kHleBase, 0x41435644u, 1.6f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1152u);

    /* 4. 1:1 shadow buffer passes through untouched */
    ctx.gpr[8] = 1024u;
    ctx.gpr[9] = 1024u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1024u);

    /* 5. World frustum rebuild (0x01A5AD34) is idempotent and tracks live F10 aspect switches */
    const uint32_t frustum_ea = 0x050000u;
    vm_write32(frustum_ea + 0x4Cu, 1280u);
    vm_write32(frustum_ea + 0x50u, 720u);
    ctx.gpr[3] = frustum_ea;

    write_mbox(kHleBase, 0x41435644u, 32.0f / 9.0f);
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 2560u);
    /* Second call on reused frustum (loc_00A0FB2C path) stays 2560, never compounds to 5120! */
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 2560u);
    /* Live switch back to 16:9 resets 2560 -> 1280 */
    write_mbox(kHleBase, 0x41435644u, 16.0f / 9.0f);
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 1280u);

    /* 6. Garage frustum (0x01A55C34): ONLY scales when lr == 0x0065E068 */
    write_mbox(kHleBase, 0x41435644u, 1.6f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    ctx.lr = 0x00A32050u; /* deferred render-thread caller: MUST NOT shrink hardware viewport! */
    assert(acvd_hook_garage_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);

    ctx.lr = 0x0065E068u; /* Garage caller: scales cleanly */
    assert(acvd_hook_garage_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1152u);

    /* 7. Bounds hardening: wrap-around hole and near-0xE0000000 frustum must safely no-op */
    g_vm_inl_rd_hole = 0xFFFF2008u;
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);
    g_vm_inl_rd_hole = kHleBase + 0x2008u;

    ctx.gpr[3] = 0xDFFFFFB0u; /* +0x50 would overflow 0xE0000000 */
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);

    free(vm_base);
    printf("ALL ACVD PPU HOOKS TESTS PASSED!\n");
    return 0;
}
