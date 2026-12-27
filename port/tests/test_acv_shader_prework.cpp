#include "acv_shader_prework.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

void put_be32(std::vector<uint8_t>& b, uint32_t v)
{
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8)  & 0xFFu));
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
}

std::vector<uint8_t> make_synthetic_cg(uint32_t profile)
{
    /* Minimal 64-byte CgBinaryProgram: header (32B) + prog info (16B) + 16B RSX microcode */
    std::vector<uint8_t> cg;
    put_be32(cg, profile); // 0x00: 0x1B5B (VP) or 0x1B5C (FP)
    put_be32(cg, 6u);      // 0x04: binaryFormatRevision = 6
    put_be32(cg, 64u);     // 0x08: totalSize = 64
    put_be32(cg, 32u);     // 0x0C: parameterArray
    put_be32(cg, 32u);     // 0x10: stringTableOffset
    put_be32(cg, 24u);     // 0x14: programOffset (24 + 24 <= 64)
    put_be32(cg, 16u);     // 0x18: ucodeSize = 16 (divisible by 16)
    put_be32(cg, 48u);     // 0x1C: ucodeOffset = 48
    cg.resize(64u, 0u);
    return cg;
}

std::vector<uint8_t> wrap_fromsoft_shader(uint32_t fs_magic, const std::vector<uint8_t>& cg)
{
    std::vector<uint8_t> out;
    put_be32(out, fs_magic);
    put_be32(out, 0x20u); // 32-byte FromSoftware Dantelion2 wrapper header
    out.resize(0x20u, 0u);
    out.insert(out.end(), cg.begin(), cg.end());
    return out;
}

} // namespace

int main()
{
    std::printf("=== acv_shader_prework unit tests ===\n");

    assert(std::strcmp(acv::shader_prework_game_tag(false), "BLUS30516-01.03") == 0);
    assert(std::strcmp(acv::shader_prework_game_tag(true),  "BLUS31194-01.01") == 0);

    const auto vp_cg = make_synthetic_cg(0x1B5Bu);
    const auto fp_cg = make_synthetic_cg(0x1B5Cu);
    const auto vp_fs = wrap_fromsoft_shader(0xFF0F0011u, vp_cg);
    const auto fp_fs = wrap_fromsoft_shader(0xFF0F0F11u, fp_cg);

    /* 1. Direct CgBinaryProgram & FromSoftware wrapper unwrapping */
    {
        const uint8_t* ptr = nullptr;
        size_t len = 0;
        assert(acv::unwrap_fromsoft_cg_shader(vp_cg.data(), vp_cg.size(), &ptr, &len));
        assert(ptr == vp_cg.data() && len == vp_cg.size());

        assert(acv::unwrap_fromsoft_cg_shader(fp_fs.data(), fp_fs.size(), &ptr, &len));
        assert(len == fp_cg.size() && std::memcmp(ptr, fp_cg.data(), len) == 0);

        const uint8_t bad[40] = {};
        assert(!acv::unwrap_fromsoft_cg_shader(bad, sizeof(bad), &ptr, &len));
    }

    /* 2. BND3 extraction (standard bitBigEndian=1 flags=0x26 AND bitBigEndian=0 flags=0x54 like ffx_shader.bnd) */
    for (int mode = 0; mode < 2; ++mode) {
        std::vector<uint8_t> bnd(0x20u + 24u * 2u, 0u);
        std::memcpy(bnd.data(), "BND307G24R38", 12u);
        if (mode == 0) {
            bnd[0x0C] = 0x26u; // IDs (0x02) | Names1 (0x04) | UncompSize (0x20)
            bnd[0x0D] = 0x01u; // rawBigEndian
            bnd[0x0E] = 0x01u; // bitBigEndian = 1
        } else {
            bnd[0x0C] = 0x54u; // bitrev8(0x54) = 0x2A -> IDs (0x02) | Names2 (0x08) | UncompSize (0x20)
            bnd[0x0D] = 0x01u; // rawBigEndian
            bnd[0x0E] = 0x00u; // bitBigEndian = 0 (ACV/ACVD FFX shader BND layout)
        }
        bnd[0x13] = 2u; // count = 2 (big-endian u32 at 0x10)

        const char n0[] = "Filter_Quad.vpo";
        const char n1[] = "Flver_Main.fpo";
        const uint32_t noff0 = static_cast<uint32_t>(bnd.size());
        bnd.insert(bnd.end(), n0, n0 + sizeof(n0));
        const uint32_t noff1 = static_cast<uint32_t>(bnd.size());
        bnd.insert(bnd.end(), n1, n1 + sizeof(n1));

        const uint32_t doff0 = static_cast<uint32_t>(bnd.size());
        bnd.insert(bnd.end(), vp_fs.begin(), vp_fs.end());
        const uint32_t doff1 = static_cast<uint32_t>(bnd.size());
        bnd.insert(bnd.end(), fp_fs.begin(), fp_fs.end());

        auto write_entry = [&](size_t idx, uint32_t csz, uint32_t doff, uint32_t eid, uint32_t noff) {
            const size_t base = 0x20u + idx * 24u;
            bnd[base + 0] = (mode == 0) ? 0x02u : 0x40u; // uncompressed flag
            auto w32 = [&](size_t off, uint32_t v) {
                bnd[off + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
                bnd[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
                bnd[off + 2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
                bnd[off + 3] = static_cast<uint8_t>(v & 0xFFu);
            };
            w32(base + 4u,  csz);
            w32(base + 8u,  doff);
            w32(base + 12u, eid);
            w32(base + 16u, noff);
            w32(base + 20u, csz);
        };
        write_entry(0, static_cast<uint32_t>(vp_fs.size()), doff0, 0u, noff0);
        write_entry(1, static_cast<uint32_t>(fp_fs.size()), doff1, 1u, noff1);

        std::vector<acv::ExtractedCgShader> out;
        const int n = acv::extract_shaders_from_bnd3(bnd.data(), bnd.size(), "test.bnd", false, &out);
        assert(n == 2 && out.size() == 2u);
        assert(out[0].cg_bytes == vp_cg);
        assert(out[1].cg_bytes == fp_cg);
    }

    /* 3. ELF embedded CgBinaryProgram scanner */
    {
        std::vector<uint8_t> elf(256u, 0xAAu);
        std::memcpy(elf.data() + 32u,  vp_cg.data(), vp_cg.size());
        std::memcpy(elf.data() + 144u, fp_cg.data(), fp_cg.size());
        std::vector<acv::ExtractedCgShader> out;
        const int n = acv::extract_shaders_from_elf(elf.data(), elf.size(), &out);
        assert(n == 2 && out.size() == 2u);
        assert(out[0].is_2d && out[1].is_2d);
        assert(out[0].cg_bytes == vp_cg && out[1].cg_bytes == fp_cg);
    }

    std::printf("ALL acv_shader_prework TESTS PASSED\n");
    return 0;
}
