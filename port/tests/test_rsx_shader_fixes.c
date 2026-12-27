/*
 * Standalone regression tests for Patch 0089 RSX shader decompiler fixes:
 *  1. FP branch instructions (w2 & FP_BRANCH) must never be misclassified as
 *     carrying inline 16-byte CONST payloads by any FP walker (program_size,
 *     texture_units, collect_constants, extract_consts, structural_hash,
 *     code_hash, code_hash64, decompile_buffered_ex2).
 *  2. VP GPU fetch decompiler (rsx_vp_decompile_fetch) must subtract the base
 *     element index (d.w) before multiplying by stride (d.y) and unpack the
 *     16-bit frequency divider from d.z >> 16, avoiding 32-bit unsigned
 *     underflow in root SRV ByteAddressBuffer offsets on AMD RDNA2.
 *  3. VP branch base offset (rsx_vp_set_branch_base) translates absolute
 *     branch targets relative to the entry slot.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rsx_fp_decompiler.h"
#include "rsx_vp_decompiler.h"

/* Encode a host-order FP word into RSX big-endian half-word-swapped bytes. */
static void put_fp_word(u8* dst, u32 w)
{
    u32 be = (w << 16) | (w >> 16);
    dst[0] = (u8)((be >> 24) & 0xFFu);
    dst[1] = (u8)((be >> 16) & 0xFFu);
    dst[2] = (u8)((be >> 8) & 0xFFu);
    dst[3] = (u8)(be & 0xFFu);
}

static void put_fp_instr(u8* dst, u32 w0, u32 w1, u32 w2, u32 w3)
{
    put_fp_word(dst + 0, w0);
    put_fp_word(dst + 4, w1);
    put_fp_word(dst + 8, w2);
    put_fp_word(dst + 12, w3);
}

static u32 f32_bits(float f)
{
    u32 u = 0;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void test_fp_branch_walkers_agree(void)
{
    /* Program layout (4 slots = 64 bytes):
     *  slot 0: FP_BRANCH instruction (IFE, op=0x03 in bits 24..29, w2 bit 31 set)
     *          whose w1/w2/w3 low 2 bits are 2 (FP_REG_TYPE_CONST) — a real
     *          branch target / loop counter payload, NOT a CONST operand.
     *  slot 1: TEX r1, in0, unit 3 (op=0x17, unit=3 << 17)
     *  slot 2: MOV r0, c0 with FP_END set (op=0x01, w1 type=CONST=2, w0 bit 0)
     *  slot 3: inline CONST {1.5f, 2.5f, 3.5f, 4.5f}
     */
    u8 prog[64];
    memset(prog, 0, sizeof(prog));

    /* slot 0: branch with CONST-like low 2 bits in w1, w2, w3 */
    const u32 branch_w0 = (0x03u << 24);
    const u32 branch_w1 = 0x00000002u; /* low 2 bits == FP_REG_TYPE_CONST */
    const u32 branch_w2 = (1u << 31) | 0x00000002u; /* FP_BRANCH | low bits 2 */
    const u32 branch_w3 = 0x00000002u;
    put_fp_instr(prog + 0, branch_w0, branch_w1, branch_w2, branch_w3);

    /* slot 1: TEX r1, input[4] (texcoord0), unit 3 */
    const u32 tex_w0 = (0x17u << 24) | (3u << 17) | (4u << 13) | (0xFu << 9) | (1u << 1);
    const u32 tex_w1 = (1u << 0) | (7u << 18); /* INPUT, unconditional */
    put_fp_instr(prog + 16, tex_w0, tex_w1, 0u, 0u);

    /* slot 2: MOV r0, CONST + FP_END */
    const u32 mov_w0 = (0x01u << 24) | (0xFu << 9) | (0u << 1) | 1u; /* FP_END */
    const u32 mov_w1 = (2u << 0) | (7u << 18); /* CONST, unconditional */
    put_fp_instr(prog + 32, mov_w0, mov_w1, 0u, 0u);

    /* slot 3: inline CONST payload */
    put_fp_instr(prog + 48, f32_bits(1.5f), f32_bits(2.5f), f32_bits(3.5f), f32_bits(4.5f));

    /* 1. Program size must include all 4 slots (64 bytes). */
    u32 sz = rsx_fp_program_size(prog, sizeof(prog));
    assert(sz == 64u);

    /* 2. Texture unit scanner must NOT swallow slot 1 as a branch constant. */
    u32 units = rsx_fp_texture_units(prog, sizeof(prog));
    assert(units == (1u << 3));

    /* 3. Buffered constant collector must extract exactly 1 constant (from slot 3). */
    rsx_fp_constant_block cblk;
    memset(&cblk, 0, sizeof(cblk));
    int nblk = rsx_fp_collect_constants(prog, sizeof(prog), &cblk);
    assert(nblk == 1);
    assert(cblk.count == 1u);
    assert(cblk.values[0][0] == f32_bits(1.5f));
    assert(cblk.values[0][1] == f32_bits(2.5f));
    assert(cblk.values[0][2] == f32_bits(3.5f));
    assert(cblk.values[0][3] == f32_bits(4.5f));

    /* 4. Legacy float extractor must agree with collect_constants. */
    float fconsts[8] = {0};
    int nf = rsx_fp_extract_consts(prog, sizeof(prog), fconsts, 2);
    assert(nf == 1);
    assert(fabsf(fconsts[0] - 1.5f) < 1e-6f);
    assert(fabsf(fconsts[1] - 2.5f) < 1e-6f);
    assert(fabsf(fconsts[2] - 3.5f) < 1e-6f);
    assert(fabsf(fconsts[3] - 4.5f) < 1e-6f);

    /* 5. Structural & code hashes must be invariant when ONLY the real inline
     *    constant (slot 3) changes, and MUST change when slot 1 (TEX) changes. */
    u64 sh1 = rsx_fp_structural_hash(prog, sizeof(prog), 0x12345678ULL);
    u32 ch1 = rsx_fp_code_hash(prog, sizeof(prog));
    u64 ch64_1 = rsx_fp_code_hash64(prog, sizeof(prog));
    assert(sh1 != 0u);
    assert(ch1 != 0u);
    assert(ch64_1 != 0u);

    u8 prog_const_changed[64];
    memcpy(prog_const_changed, prog, sizeof(prog));
    put_fp_instr(prog_const_changed + 48,
                 f32_bits(9.0f), f32_bits(8.0f), f32_bits(7.0f), f32_bits(6.0f));
    assert(rsx_fp_structural_hash(prog_const_changed, sizeof(prog_const_changed), 0x12345678ULL) == sh1);
    assert(rsx_fp_code_hash(prog_const_changed, sizeof(prog_const_changed)) == ch1);
    assert(rsx_fp_code_hash64(prog_const_changed, sizeof(prog_const_changed)) == ch64_1);

    u8 prog_tex_changed[64];
    memcpy(prog_tex_changed, prog, sizeof(prog));
    const u32 tex_u5_w0 = (0x17u << 24) | (5u << 17) | (4u << 13) | (0xFu << 9) | (1u << 1);
    put_fp_instr(prog_tex_changed + 16, tex_u5_w0, tex_w1, 0u, 0u);
    assert(rsx_fp_texture_units(prog_tex_changed, sizeof(prog_tex_changed)) == (1u << 5));
    assert(rsx_fp_structural_hash(prog_tex_changed, sizeof(prog_tex_changed), 0x12345678ULL) != sh1);
    assert(rsx_fp_code_hash(prog_tex_changed, sizeof(prog_tex_changed)) != ch1);
    assert(rsx_fp_code_hash64(prog_tex_changed, sizeof(prog_tex_changed)) != ch64_1);

    /* 6. Decompiler itself agrees on constant count and texture unit 3. */
    char hlsl[32768];
    u32 out_cc = 99u;
    int ninstr = rsx_fp_decompile_buffered_ex2(
        prog, sizeof(prog), 0x40u, 0u, 0u, hlsl, sizeof(hlsl), &out_cc);
    assert(ninstr == 3);
    assert(out_cc == 1u);
    assert(strstr(hlsl, "rsx_tex[3]") != NULL);
    assert(strstr(hlsl, "fp_constants[0]") != NULL);

    /* Also verify cubemap declaration for unit 3 matches TextureCube. */
    out_cc = 99u;
    ninstr = rsx_fp_decompile_buffered_ex2(
        prog, sizeof(prog), 0x40u, (1u << 3), 0u, hlsl, sizeof(hlsl), &out_cc);
    assert(ninstr == 3);
    assert(out_cc == 1u);
    assert(strstr(hlsl, "TextureCube rsx_tex3 : register(t3);") != NULL);
    assert(strstr(hlsl, "fp_constants[0]") != NULL);
}

static void test_vp_gpu_fetch_no_underflow_hlsl(void)
{
    /* Minimal 1-instruction NV40 VP with D3.end set (bit 0 of word 3). */
    u32 vp_words[4] = { 0u, 0u, 0u, 1u };
    char hlsl[65536];
    int n = rsx_vp_decompile_fetch((const u8*)vp_words, sizeof(vp_words), hlsl, sizeof(hlsl));
    assert(n == 1);

    /* Verify base-element subtraction (ei - d.w) * d.y, 16-bit freq unpack,
     * and upper-bound Root SRV guards (Patch 0100: prevents AMD/Intel TDR). */
    assert(strstr(hlsl, "cbuffer VFDraw : register(b2) { uint vf_desc; uint vf_limit; };") != NULL);
    assert(strstr(hlsl, "fq = max(d.z >> 16, 1u);") != NULL);
    assert(strstr(hlsl, "uint idx = ei - d.w;") != NULL);
    assert(strstr(hlsl, "uint a = d.x + idx * d.y;") != NULL);
    assert(strstr(hlsl, "a + elem_bytes > vf_limit") != NULL);
    assert(strstr(hlsl, "d.x + vid * d.y") == NULL);

    /* Verify rsx_vp_set_branch_base doesn't corrupt normal decompile and resets cleanly. */
    rsx_vp_set_branch_base(32u);
    int n2 = rsx_vp_decompile_fetch((const u8*)vp_words, sizeof(vp_words), hlsl, sizeof(hlsl));
    rsx_vp_set_branch_base(0u);
    assert(n2 == 1);
}

#include "ps3emu/rsx_psprite.h"

static void test_issue25_psprite_output_mask_vs_uc0(void)
{
    float cb[4];

    /* 1. ACVD Mission 06-7 dry stage Giga Missile explosion (no water reflection UC0):
     *    0x1FF4 = 0x402F (POINTSIZE 0x20 enabled, UC0 0x40 OFF), VP writes o[6].x,
     *    SET_POINT_SIZE = 1.0f -> MUST use positive psprite[2] (+1.0f) so VP o[6].x
     *    (e.g. 160 px) drives explosion size instead of collapsing to 1x1 pixel! */
    assert(rsx_vp_hlsl_writes_psize("o[0] = r0;\n    o[6].x = r1.x;\n") == 1u);
    rsx_calc_psprite_cb(cb, 1280.0f, 720.0f, 1.0f, 0x0000402Fu, 1, 0x00010101u);
    assert(cb[2] > 0.0f && cb[2] == 1.0f);
    assert(cb[3] == 257.0f);

    /* 2. Water stage (both POINTSIZE 0x20 and UC0 0x40 enabled: 0x406F) -> also +1.0f. */
    rsx_calc_psprite_cb(cb, 1280.0f, 720.0f, 1.0f, 0x0000406Fu, 1, 0x00000401u);
    assert(cb[2] == 1.0f);
    assert(cb[3] == 4.0f);

    /* 3. Water stage draw with UC0 (0x40) ON but POINTSIZE (0x20) OFF (0x404F) ->
     *    MUST use fixed -point_size, NOT uninitialized o[6].x! */
    rsx_calc_psprite_cb(cb, 1280.0f, 720.0f, 12.0f, 0x0000404Fu, 1, 1u);
    assert(cb[2] == -12.0f);

    /* 4. Fixed-size point sprite where guest leaves 0x20 enabled in 0x1FF4,
     *    but VP microcode never writes o[6].x -> MUST fall back to -point_size! */
    assert(rsx_vp_hlsl_writes_psize("o[0] = r0;\n    o[7] = r2;\n") == 0u);
    rsx_calc_psprite_cb(cb, 1280.0f, 720.0f, 8.5f, 0x0000402Fu, 0, 1u);
    assert(cb[2] == -8.5f);
}

int main(void)
{
    test_fp_branch_walkers_agree();
    test_vp_gpu_fetch_no_underflow_hlsl();
    test_issue25_psprite_output_mask_vs_uc0();
    printf("ALL RSX SHADER FIX TESTS PASSED\n");
    return 0;
}
