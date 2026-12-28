/*
 * Unit test for port/acv_particle_sort_fix.h (GitHub Issue #21: AltiVec vsubsws
 * big-endian lane subtraction in Dantelion2 particle depth-sort functions
 * func_0179BB40 [ACVD] and func_0167D560 [ACV]).
 */
#include "acv_particle_sort_fix.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static uint8_t g_test_vm[1024 * 1024];

extern "C" {
uint8_t* vm_base = g_test_vm;

static uint16_t bswap16_u(uint16_t v) { return static_cast<uint16_t>((v >> 8) | (v << 8)); }
static uint32_t bswap32_u(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}
static uint64_t bswap64_u(uint64_t v)
{
    return (static_cast<uint64_t>(bswap32_u(static_cast<uint32_t>(v))) << 32) |
           static_cast<uint64_t>(bswap32_u(static_cast<uint32_t>(v >> 32)));
}

uint8_t  vm_read8 (uint64_t a) { return g_test_vm[a & 0xFFFFFu]; }
uint16_t vm_read16(uint64_t a) { uint16_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 2); return bswap16_u(v); }
uint32_t vm_read32(uint64_t a) { uint32_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 4); return bswap32_u(v); }
uint64_t vm_read64(uint64_t a) { uint64_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 8); return bswap64_u(v); }
void     vm_write8 (uint64_t a, uint8_t v)  { g_test_vm[a & 0xFFFFFu] = v; }
void     vm_write16(uint64_t a, uint16_t v) { v = bswap16_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 2); }
void     vm_write32(uint64_t a, uint32_t v) { v = bswap32_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 4); }
void     vm_write64(uint64_t a, uint64_t v) { v = bswap64_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 8); }
int      ppu_stwcx32(uint64_t, uint32_t, uint32_t) { return 0; }
int      ppu_stdcx64(uint64_t, uint64_t, uint64_t) { return 0; }
void     lv2_syscall(ppu_context*) {}
void     ppu_register_function(uint64_t, void (*)(ppu_context*)) {}
}

static void write_f32(uint32_t ea, float f)
{
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    vm_write32(ea, bits);
}

static void mock_guest_depth_sort(ppu_context* ctx)
{
    const uint32_t begin_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t end_ea   = static_cast<uint32_t>(ctx->gpr[4]);
    assert(end_ea >= begin_ea && ((end_ea - begin_ea) % 4u) == 0u);
    const size_t n = (end_ea - begin_ea) / 4u;
    std::vector<uint32_t> entries(n);
    for (size_t i = 0; i < n; ++i) {
        entries[i] = vm_read32(begin_ea + static_cast<uint32_t>(i * 4u));
    }
    std::stable_sort(entries.begin(), entries.end(), [](uint32_t a, uint32_t b) {
        return (a & 0xFFFFu) < (b & 0xFFFFu);
    });
    for (size_t i = 0; i < n; ++i) {
        vm_write32(begin_ea + static_cast<uint32_t>(i * 4u), entries[i]);
    }
}

#if defined(__x86_64__) || defined(_M_X64)
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void dummy_broken_lifted_fn(ppu_context* ctx)
{
    /* Make body > 64 bytes so patch_x64_entry sees a real function prologue. */
    volatile uint64_t acc = ctx->gpr[3];
    for (int i = 0; i < 32; ++i) {
        acc = (acc * 1315423911ULL) ^ static_cast<uint64_t>(i * 0x9E3779B9u);
    }
    ctx->gpr[3] = acc ^ 0xBAD0BAD0ULL;
}

static void replacement_detour_fn(ppu_context* ctx)
{
    ctx->gpr[3] = 0xCAFEBABEULL;
}
#endif

static void test_particle_sort_above_256(bool is_acvd)
{
    std::memset(g_test_vm, 0, sizeof(g_test_vm));
    ppu_context ctx{};

    const uint32_t N = 300u; /* > 256: previously corrupted 0..255 into 256..511! */
    const uint32_t padded = (N + 3u) & ~3u; /* 300 */

    const uint32_t toc_ea   = 0x050000u;
    const uint32_t ones_ea  = 0x010000u;
    const uint32_t scale_ea = is_acvd ? (toc_ea - 21108u) : (0x040000u - 32592u);
    const uint32_t out_ea   = 0x020000u;
    const uint32_t x_ea     = 0x024000u;
    const uint32_t y_ea     = 0x026000u;
    const uint32_t z_ea     = 0x028000u;
    const uint32_t cam_ea   = 0x02A000u;
    const uint32_t range_ea = 0x02B000u;
    const uint32_t sp_ea    = 0x0E0000u;

    for (int k = 0; k < 4; ++k) {
        write_f32(ones_ea + static_cast<uint32_t>(k * 4), 1.0f);
        write_f32(scale_ea + static_cast<uint32_t>(k * 4), 65535.0f);
        write_f32(range_ea + static_cast<uint32_t>(k * 4), 0.0f);        /* near = 0 */
        write_f32(range_ea + 0x10u + static_cast<uint32_t>(k * 4), 1000.0f); /* far = 1000 */
    }
    if (is_acvd) {
        vm_write32(toc_ea - 0x528Cu, ones_ea);
    } else {
        vm_write32(toc_ea - 0x28B0u, 0x040000u);
        vm_write32(0x040000u - 0x7F6Cu, ones_ea);
    }

    /* Camera plane along +Z: depth = 0 + 0*x + 0*y + 1*z = z */
    write_f32(cam_ea + 0x20u, 0.0f); /* D */
    write_f32(cam_ea + 0x24u, 0.0f); /* Ny */
    write_f32(cam_ea + 0x28u, 1.0f); /* Nz */
    write_f32(cam_ea + 0x2Cu, 0.0f); /* Nx */

    /* Particle i placed at z = 900 - i*2 so reverse order tests actual depth sorting */
    for (uint32_t i = 0; i < padded; ++i) {
        write_f32(x_ea + i * 4u, 0.0f);
        write_f32(y_ea + i * 4u, 0.0f);
        write_f32(z_ea + i * 4u, 900.0f - static_cast<float>(i) * 2.0f);
    }

    ctx.gpr[1] = sp_ea;
    ctx.gpr[2] = toc_ea;
    ctx.gpr[3] = out_ea;
    ctx.gpr[4] = N;
    ctx.gpr[5] = x_ea;
    ctx.gpr[6] = y_ea;
    ctx.gpr[7] = z_ea;
    ctx.gpr[8] = cam_ea;
    ctx.gpr[9] = range_ea;
    ctx.lr     = 0x12345678ULL;

    if (is_acvd) {
        acv::particle_sort_fix::s_acvd_sort_0178D0EC = mock_guest_depth_sort;
        acv::particle_sort_fix::acvd_fixed_func_0179BB40(&ctx);
    } else {
        acv::particle_sort_fix::s_acv_sort_0166C274 = mock_guest_depth_sort;
        acv::particle_sort_fix::acv_fixed_func_0167D560(&ctx);
    }

    assert(ctx.gpr[1] == sp_ea);
    assert(ctx.lr == 0x12345678ULL);

    std::vector<bool> seen(N, false);
    uint16_t prev_depth = 0;
    for (uint32_t i = 0; i < N; ++i) {
        const uint16_t p_idx = vm_read16(out_ea + i * 4u);
        const uint16_t depth = vm_read16(out_ea + i * 4u + 2u);
        assert(p_idx < N); /* MUST NEVER produce 256..511 >= N! */
        assert(!seen[p_idx]);
        seen[p_idx] = true;
        /* Particle 299 (z=302) is closest, particle 0 (z=900) is farthest */
        assert(p_idx == (N - 1u - i));
        assert(depth >= prev_depth);
        prev_depth = depth;
    }
}

int main()
{
    test_particle_sort_above_256(true);
    std::printf("  [PASS] ACVD func_0179BB40 N=300 (>256) particle depth-sort\n");
    test_particle_sort_above_256(false);
    std::printf("  [PASS] ACV  func_0167D560 N=300 (>256) particle depth-sort\n");

#if defined(__x86_64__) || defined(_M_X64)
    ppu_context dctx{};
    dctx.gpr[3] = 42;
    assert(acv::particle_sort_fix::patch_x64_entry(dummy_broken_lifted_fn, replacement_detour_fn));
    dummy_broken_lifted_fn(&dctx);
    assert(dctx.gpr[3] == 0xCAFEBABEULL);
    std::printf("  [PASS] x86_64 14-byte live entry detour\n");
#endif

    std::printf("ALL PARTICLE SORT FIX TESTS PASSED!\n");
    return 0;
}
