#include "acv_ac_loadout.h"
#include "acv_flver_loader.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void put_be16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off + 0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>(v & 0xFFu);
}
void put_be32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    b[off + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    b[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 3] = static_cast<uint8_t>(v & 0xFFu);
}

void test_inflate_stored_and_huffman() {
    /* 1. Stored deflate block (BFINAL=1, BTYPE=00, LEN=5, NLEN=~5, "HELLO") */
    const uint8_t stored[] = {
        0x01, 0x05, 0x00, 0xFA, 0xFF, 'H', 'E', 'L', 'L', 'O'
    };
    std::vector<uint8_t> out;
    std::string err;
    assert(acv::inflate_raw(stored, sizeof(stored), &out, 1024, &err));
    assert(out.size() == 5 && std::memcmp(out.data(), "HELLO", 5) == 0);

    /* 2. Zlib-wrapped fixed/dynamic compressed stream ("ARMORED CORE V " x 8)
     *    Generated with standard RFC 1950 zlib (level 6). */
    const uint8_t zstream[] = {
        0x78, 0x9C, 0x73, 0x0C, 0xF2, 0xF5, 0x0F, 0x72, 0x75, 0x51,
        0x70, 0xF6, 0x0F, 0x72, 0x55, 0x08, 0x53, 0x70, 0xA4, 0x17,
        0x17, 0x00, 0x73, 0x8D, 0x1F, 0x49
    };
    out.clear();
    assert(acv::inflate_zlib(zstream, sizeof(zstream), &out, 4096, &err));
    std::string expected;
    for (int i = 0; i < 8; ++i) expected += "ARMORED CORE V ";
    assert(out.size() == expected.size());
    assert(std::memcmp(out.data(), expected.data(), expected.size()) == 0);

    /* 3. Corrupt streams must fail cleanly without UB/OOB. */
    const uint8_t bad_btype[] = { 0x07, 0x00, 0x00 };
    out.clear();
    assert(!acv::inflate_raw(bad_btype, sizeof(bad_btype), &out, 1024, &err));

    const uint8_t bad_len[] = { 0x01, 0x05, 0x00, 0x00, 0x00, 'A', 'B', 'C', 'D', 'E' };
    out.clear();
    assert(!acv::inflate_raw(bad_len, sizeof(bad_len), &out, 1024, &err));

    /* Output cap guard */
    out.clear();
    assert(!acv::inflate_zlib(zstream, sizeof(zstream), &out, 16, &err));
    std::printf("  [PASS] test_inflate_stored_and_huffman\n");
}

void test_dcx_dflt_and_edge() {
    /* Build synthetic DCX/EDGE with 2 chunks: chunk 0 stored deflate ("ABCD"), chunk 1 raw ("EFGH"). */
    const uint8_t c0[] = { 0x01, 0x04, 0x00, 0xFB, 0xFF, 'A', 'B', 'C', 'D' };
    const uint8_t c1[] = { 'E', 'F', 'G', 'H' };

    std::vector<uint8_t> dcx;
    auto push_tag = [&](const char t[4]) { dcx.insert(dcx.end(), t, t + 4); };
    auto push_u32 = [&](uint32_t v) {
        dcx.push_back(static_cast<uint8_t>(v >> 24));
        dcx.push_back(static_cast<uint8_t>(v >> 16));
        dcx.push_back(static_cast<uint8_t>(v >> 8));
        dcx.push_back(static_cast<uint8_t>(v));
    };

    push_tag("DCX\0"); push_u32(0x10000); push_u32(0x18); push_u32(0x24); push_u32(0x24); push_u32(0x50);
    push_tag("DCS\0"); push_u32(8); push_u32(static_cast<uint32_t>(sizeof(c0) + sizeof(c1)));
    push_tag("DCP\0"); push_tag("EDGE"); push_u32(0x20); push_u32(0x9000000); push_u32(0x10000); push_u32(0); push_u32(0); push_u32(0x100100);
    push_tag("DCA\0"); push_u32(8);
    /* EgdT header (0x24 bytes) + 2 entries (0x20 bytes) = 0x44 bytes */
    push_tag("EgdT");
    push_u32(0x00010100);
    push_u32(0x24); /* ent_off */
    push_u32(0x10); /* ent_sz */
    push_u32(0x10000);
    push_u32(8);
    push_u32(0x24 + 2 * 0x10); /* egdt_sz */
    push_u32(2); /* cnt */
    push_u32(0x00100000);
    /* entry 0: compressed */
    push_u32(0); push_u32(0); push_u32(sizeof(c0)); push_u32(1);
    /* entry 1: raw */
    push_u32(0); push_u32(sizeof(c0)); push_u32(sizeof(c1)); push_u32(0);
    /* data */
    dcx.insert(dcx.end(), c0, c0 + sizeof(c0));
    dcx.insert(dcx.end(), c1, c1 + sizeof(c1));

    std::vector<uint8_t> out;
    std::string err;
    assert(acv::decompress_dcx(dcx.data(), dcx.size(), &out, &err));
    assert(out.size() == 8 && std::memcmp(out.data(), "ABCDEFGH", 8) == 0);

    /* Truncated DCX rejected */
    out.clear();
    assert(!acv::decompress_dcx(dcx.data(), 20, &out, &err));
    std::printf("  [PASS] test_dcx_dflt_and_edge\n");
}

void test_edge_index_decompressor() {
    /* Synthetic Edge chunk: 2 triangles (quad 0-1-2 and 1-2-3 -> wait:
     * tri 0: cfg=3 (N,N,N) -> (0, 1, 2)
     * tri 1: cfg=0 (tb[1]=tb[2], tb[2]=N) -> (0, 2, 3)
     * 4 sequential vertices -> 1-bit stream = 0x00 (1 byte), 2-bit stream = (3<<6)|(0<<4) = 0xC0. */
    const uint8_t blob[] = {
        0x00, 0x00, /* num_nbit = 0 */
        0x00, 0x00, /* base_delta = 0 */
        0x00, 0x01, /* num_1bytes = 1 */
        0x00, 0x00, /* bpd = 0, pad = 0 */
        0x00,       /* 1-bit stream: all sequential */
        0xC0        /* 2-bit stream: [3, 0] */
    };
    std::vector<uint16_t> idx;
    std::string err;
    assert(acv::decompress_edge_index_chunk(blob, sizeof(blob), 6, &idx, &err));
    assert(idx.size() == 6);
    assert(idx[0] == 0 && idx[1] == 1 && idx[2] == 2);
    assert(idx[3] == 0 && idx[4] == 2 && idx[5] == 3);

    /* Test N-bit delta + baseDelta + 8-lane prefix sum!
     * 10 delta indices (bpd=8, baseDelta=10):
     * raw = [15, 16, 17, 18, 19, 20, 21, 22, 12, 13]
     * after -10: [5, 6, 7, 8, 9, 10, 11, 12, 2, 3]
     * after +[i-8]: [5, 6, 7, 8, 9, 10, 11, 12, 7, 9]
     * 1-bit stream: all 1s (0xFF, 0xC0 -> 10 ones), 4 tris: [3,3,3,0] = (3<<6)|(3<<4)|(3<<2)|0 = 0xFC. */
    const uint8_t blob2[] = {
        0x00, 0x0A, /* num_nbit = 10 */
        0x00, 0x0A, /* base_delta = 10 */
        0x00, 0x02, /* num_1bytes = 2 */
        0x08, 0x00, /* bpd = 8 */
        0xFF, 0xC0, /* 1-bit: 10 ones */
        0xFC,       /* 2-bit: 3, 3, 3, 0 (10 vertices total) */
        15, 16, 17, 18, 19, 20, 21, 22, 12, 13
    };
    assert(acv::decompress_edge_index_chunk(blob2, sizeof(blob2), 12, &idx, &err));
    assert(idx.size() == 12);
    assert(idx[0] == 5 && idx[1] == 6 && idx[2] == 7);
    assert(idx[3] == 8 && idx[4] == 9 && idx[5] == 10);
    assert(idx[6] == 11 && idx[7] == 12 && idx[8] == 7);
    assert(idx[9] == 11 && idx[10] == 7 && idx[11] == 9);

    /* Reject invalid bpd > 16 and truncated buffers */
    const uint8_t bad_bpd[] = { 0, 1, 0, 0, 0, 1, 20, 0, 0, 0, 0, 0 };
    assert(!acv::decompress_edge_index_chunk(bad_bpd, sizeof(bad_bpd), 3, &idx, &err));
    std::printf("  [PASS] test_edge_index_decompressor\n");
}

void test_dxt_and_tpf() {
    /* 4x4 solid red DXT1 block: c0 = RGB565(31,0,0) = 0xF800, c1 = 0x0000, all indices = 0. */
    const uint8_t dxt1[8] = { 0x00, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    std::vector<uint8_t> rgba;
    assert(acv::decode_dxt_rgba8(dxt1, sizeof(dxt1), 4, 4, false, &rgba));
    assert(rgba.size() == 64);
    assert(rgba[0] == 255 && rgba[1] == 0 && rgba[2] == 0 && rgba[3] == 255);

    /* 4x4 DXT5 block: a0=0x80, a1=0x40, all alpha idx=0 -> alpha=0x80; c0=green (0x07E0). */
    const uint8_t dxt5[16] = {
        0x80, 0x40, 0, 0, 0, 0, 0, 0,
        0xE0, 0x07, 0x00, 0x00, 0, 0, 0, 0
    };
    assert(acv::decode_dxt_rgba8(dxt5, sizeof(dxt5), 4, 4, true, &rgba));
    assert(rgba[0] == 0 && rgba[1] == 255 && rgba[2] == 0 && rgba[3] == 0x80);

    /* Synthetic TPF container with 1 DXT1 texture named "hd0111_c" */
    std::vector<uint8_t> tpf(16 + 32 + 16 + 8, 0);
    std::memcpy(tpf.data(), "TPF\0", 4);
    put_be32(tpf, 4, 8);
    put_be32(tpf, 8, 1);
    tpf[12] = 2; /* PS3 */
    const uint32_t name_off = 48;
    const uint32_t data_off = 64;
    put_be32(tpf, 16 + 0, data_off);
    put_be32(tpf, 16 + 4, 8);
    tpf[16 + 8] = 0; /* DXT1 */
    put_be16(tpf, 16 + 12, 4);
    put_be16(tpf, 16 + 14, 4);
    put_be32(tpf, 16 + 24, name_off);
    std::memcpy(tpf.data() + name_off, "hd0111_c", 9);
    std::memcpy(tpf.data() + data_off, dxt1, 8);

    std::vector<acv::TpfNamedTexture> texs;
    std::string err;
    assert(acv::parse_tpf_textures(tpf.data(), tpf.size(), 512, &texs, &err));
    assert(texs.size() == 1 && texs[0].stem_lower == "hd0111_c");
    assert(texs[0].image.width == 4 && texs[0].image.height == 4 && texs[0].image.rgba[0] == 255);
    std::printf("  [PASS] test_dxt_and_tpf\n");
}

void test_gprog_and_acvparts() {
    /* Synthetic GPROG.DAT */
    std::vector<uint8_t> g(0x38510u, 0u);
    const char* acname = "WHITE GLINT";
    for (size_t i = 0; acname[i]; ++i) {
        g[0x1D098u + i * 2u + 1u] = static_cast<uint8_t>(acname[i]);
    }
    put_be16(g, 0x1D170u + 0 * 2, 111);  /* head */
    put_be16(g, 0x1D170u + 1 * 2, 211);  /* core */
    put_be16(g, 0x1D170u + 2 * 2, 311);  /* arm */
    put_be16(g, 0x1D170u + 3 * 2, 111);  /* leg */
    put_be16(g, 0x1D170u + 6 * 2, 111);  /* booster */
    put_be16(g, 0x1D170u + 10 * 2, 1611); /* hand R */
    put_be16(g, 0x1D170u + 11 * 2, 1811); /* hand L */
    /* Head paint Main = 0xAA4411FF, Glow = 0x22EEFFFF */
    put_be32(g, 0x1D170u + 0xA0u + 0 * 4, 0xAA4411FFu);
    put_be32(g, 0x1D170u + 0xA0u + 5 * 4, 0x22EEFFFFu);

    acv::AcEquippedLoadout lo;
    std::string err;
    assert(acv::parse_gprog_ac_loadout(g.data(), g.size(), &lo, &err));
    assert(lo.from_save);
    assert(lo.ac_name == "WHITE GLINT");
    assert(lo.head_id == 111 && lo.core_id == 211 && lo.arm_id == 311 && lo.leg_id == 111);
    assert(lo.hand_r_id == 1611 && lo.hand_l_id == 1811);
    assert(lo.head_paint.rgba[0] == 0xAA4411FFu);
    assert(lo.head_paint.rgba[5] == 0x22EEFFFFu);

    /* Synthetic acvparts.bin with 1 Head (pid=115 -> mid=111) and 1 Core (pid=215 -> mid=211). */
    std::vector<uint8_t> ap(0x34u + 324u + 324u, 0u);
    put_be16(ap, 0x04u + 0 * 2, 1);
    put_be16(ap, 0x04u + 1 * 2, 1);
    put_be16(ap, 0x34u + 0, 115);
    put_be16(ap, 0x34u + 2, 111);
    put_be16(ap, 0x34u + 324u + 0, 215);
    put_be16(ap, 0x34u + 324u + 2, 211);

    acv::AcPartsCatalog cat;
    assert(cat.parse_bytes(ap.data(), ap.size(), &err));
    assert(cat.lookup_model_id(0, 115) == 111);
    assert(cat.lookup_model_id(1, 215) == 211);
    assert(cat.lookup_model_id(0, 999) == 999); /* fallback */

    /* Truncated inputs rejected */
    assert(!acv::parse_gprog_ac_loadout(g.data(), 1024, &lo, &err));
    assert(!cat.parse_bytes(ap.data(), 16, &err));
    std::printf("  [PASS] test_gprog_and_acvparts\n");
}

void put_be_f32(std::vector<uint8_t>& b, size_t off, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    put_be32(b, off, bits);
}

void test_gprog_decals_and_fingerprint() {
    std::vector<uint8_t> g(0x38510u, 0u);
    const size_t base = 0x1D170u;
    put_be16(g, base + 0 * 2, 111); /* head */
    put_be16(g, base + 1 * 2, 211); /* core */
    put_be16(g, base + 2 * 2, 311); /* arm */
    put_be16(g, base + 3 * 2, 111); /* leg */
    /* Head extra color (zone 0) at +0x3F4 */
    put_be32(g, base + 0x3F4u, 0x112233FFu);
    /* Embedded decal emblem slot 0 (tex_id=1) at +0x3F8 */
    g[base + 0x3F8u + 0x0Cu + 6u] = 0x00u;
    g[base + 0x3F8u + 0x0Cu + 7u] = 0x05u; /* piece_id = 5 */
    /* Pilot emblem (tex_id=11) at +0x5E98 */
    g[base + 0x5E98u + 0x0Cu + 6u] = 0x00u;
    g[base + 0x5E98u + 0x0Cu + 7u] = 0x09u; /* piece_id = 9 */

    /* Placed decal on Core (part 1, slot 0): valid tex_id=1, ortho_size=0.5 */
    const size_t d_core0 = base + 0x4A98u + (1u * 32u + 0u) * 32u;
    g[d_core0 + 0u] = 1u;   /* tex_id = decal_emblems[0] */
    g[d_core0 + 1u] = 0x01u;
    g[d_core0 + 2u] = 127u; /* size_x_u8 */
    g[d_core0 + 3u] = 63u;  /* size_y_u8 */
    put_be_f32(g, d_core0 + 4u + 0u * 4u, 0.25f);
    put_be_f32(g, d_core0 + 4u + 3u * 4u, 1.50f);
    put_be_f32(g, d_core0 + 4u + 6u * 4u, 0.50f); /* ortho_size > 0 */

    /* Degenerate placed decal on Core (part 1, slot 1): ortho_size = 0.0 -> must be skipped */
    const size_t d_core1 = base + 0x4A98u + (1u * 32u + 1u) * 32u;
    g[d_core1 + 0u] = 1u;
    put_be_f32(g, d_core1 + 4u + 6u * 4u, 0.0f);

    /* Placed decal on Leg (part 4, slot 2): pilot emblem tex_id=11 */
    const size_t d_leg2 = base + 0x4A98u + (4u * 32u + 2u) * 32u;
    g[d_leg2 + 0u] = 11u;
    g[d_leg2 + 2u] = 200u;
    g[d_leg2 + 3u] = 200u;
    put_be_f32(g, d_leg2 + 4u + 6u * 4u, 1.25f);

    acv::AcEquippedLoadout lo;
    std::string err;
    assert(acv::parse_gprog_ac_loadout(g.data(), g.size(), &lo, &err));
    assert(lo.head_extra_rgba == 0x112233FFu);
    assert(lo.part_decals[1].size() == 1u);
    assert(lo.part_decals[1][0].tex_id == 1u);
    assert(lo.part_decals[1][0].size_x_u8 == 127u && lo.part_decals[1][0].size_y_u8 == 63u);
    assert(lo.part_decals[1][0].f[6] == 0.50f);
    assert(lo.part_decals[4].size() == 1u && lo.part_decals[4][0].tex_id == 11u);
    assert(lo.decal_emblems[0].size() == acv::AcEquippedLoadout::kDecalEmblemBytes);
    assert(lo.decal_emblems[0][0x0Cu + 7u] == 0x05u);
    assert(lo.decal_emblems[1].empty()); /* unreferenced slot stays empty */
    assert(lo.pilot_emblem.size() == acv::AcEquippedLoadout::kDecalEmblemBytes);
    assert(lo.pilot_emblem[0x0Cu + 7u] == 0x09u);

    /* Fingerprint sensitivity: changing decal placement, emblem bytes, or head_extra changes hash */
    const std::string fp0 = acv::ac_loadout_fingerprint(lo);
    acv::AcEquippedLoadout lo2 = lo;
    lo2.head_extra_rgba = 0x445566FFu;
    assert(acv::ac_loadout_fingerprint(lo2) != fp0);

    lo2 = lo;
    lo2.part_decals[1][0].f[3] = 2.0f;
    assert(acv::ac_loadout_fingerprint(lo2) != fp0);

    lo2 = lo;
    lo2.decal_emblems[0][0x0Cu + 7u] = 0x06u;
    assert(acv::ac_loadout_fingerprint(lo2) != fp0);

    /* Non-finite (NaN / Inf) decal coordinates in GPROG must be rejected cleanly */
    {
        std::vector<uint8_t> bad_gp = g;
        put_be32(bad_gp, d_core0 + 4u + 3u * 4u, 0x7FC00000u); /* quiet NaN */
        acv::AcEquippedLoadout bad_lo;
        assert(acv::parse_gprog_ac_loadout(bad_gp.data(), bad_gp.size(), &bad_lo, &err));
        assert(bad_lo.part_decals[1].empty());
    }

    /* Showcase default paint order check: [0]=Main, [1]=Sub, [2]=Sup, [3]=Joint, [4]=Opt, [5]=Glow */
    const acv::AcEquippedLoadout def = acv::default_showcase_ac_loadout();
    assert(def.head_paint.rgba[5] == 0xFF8C2AFFu); /* warm visor glow in slot [5] */
    assert(def.core_paint.rgba[0] != def.core_paint.rgba[5]);
    std::printf("  [PASS] test_gprog_decals_and_fingerprint\n");
}

void test_decal_emblem_rasterizer() {
    const fs::path tmp = fs::temp_directory_path() / "overedv_test_decal_usrdir";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const fs::path piece_dir = tmp / "image" / "emblem_piece";
    fs::create_directories(piece_dir, ec);
    assert(!ec);

    /* Build a minimal 4x4 DXT5 white opaque piece_001.tpf (a0=0xFF, c0=0xFFFF, idx=0). */
    const uint8_t dxt5[16] = {
        0xFF, 0xFF, 0, 0, 0, 0, 0, 0,
        0xFF, 0xFF, 0x00, 0x00, 0, 0, 0, 0
    };
    std::vector<uint8_t> tpf(16 + 32 + 16 + 16, 0u);
    std::memcpy(tpf.data(), "TPF\0", 4);
    put_be32(tpf, 4, 16);
    put_be32(tpf, 8, 1);
    tpf[12] = 2; /* PS3 */
    put_be32(tpf, 16 + 0, 64);
    put_be32(tpf, 16 + 4, 16);
    tpf[16 + 8] = 5; /* DXT5 */
    put_be16(tpf, 16 + 12, 4);
    put_be16(tpf, 16 + 14, 4);
    put_be32(tpf, 16 + 24, 48);
    std::memcpy(tpf.data() + 48, "piece_001", 10);
    std::memcpy(tpf.data() + 64, dxt5, 16);
    {
        std::ofstream ofs(piece_dir / "piece_001.tpf", std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(tpf.data()), static_cast<std::streamsize>(tpf.size()));
    }

    /* 1. Blank emblem must return false */
    std::vector<uint8_t> blob(acv::AcEquippedLoadout::kDecalEmblemBytes, 0u);
    acv::AcTextureRgba out;
    assert(!acv::rasterize_decal_emblem_rgba8(tmp, blob.data(), blob.size(), 64, &out));

    /* 2. Single half-scale red-tinted layer at center:
     *    ACV stores inverted RGB (~R,~G,~B) in L[1..3], piece_id=1 in L[6..7],
     *    scale sx=sy=16 (0.5x canvas) in L[8..9], transp=50% in flags_t>>9. */
    uint8_t* L0 = blob.data() + 0x0Cu;
    L0[1] = static_cast<uint8_t>(~0xFFu); /* R = 255 */
    L0[2] = static_cast<uint8_t>(~0x00u); /* G = 0 */
    L0[3] = static_cast<uint8_t>(~0x00u); /* B = 0 */
    put_be16(blob, 0x0Cu + 4u, static_cast<uint16_t>(50u << 9)); /* 50% transparency -> alpha=0.5 */
    put_be16(blob, 0x0Cu + 6u, 1u);       /* piece_id = 1 */
    L0[8] = 16u; /* sx = 0.5 */
    L0[9] = 16u; /* sy = 0.5 */

    assert(acv::rasterize_decal_emblem_rgba8(tmp, blob.data(), blob.size(), 64, &out));
    assert(out.width == 64 && out.height == 64 && out.rgba.size() == 64u * 64u * 4u);
    /* Corner (0,0) must stay fully transparent (0,0,0,0) */
    assert(out.rgba[0] == 0 && out.rgba[1] == 0 && out.rgba[2] == 0 && out.rgba[3] == 0);
    /* Center pixel (32,32) must be premultiplied 50% red (~128, 0, 0, ~128) */
    const uint8_t* c = out.rgba.data() + (32u * 64u + 32u) * 4u;
    assert(c[0] >= 120 && c[0] <= 135);
    assert(c[1] <= 2 && c[2] <= 2);
    assert(c[3] >= 120 && c[3] <= 135);

    fs::remove_all(tmp, ec);
    std::printf("  [PASS] test_decal_emblem_rasterizer\n");
}

} /* namespace */

int main(int argc, char** argv) {
    std::printf("Running ACV Stage-2 AC loader unit tests...\n");
    test_inflate_stored_and_huffman();
    test_dcx_dflt_and_edge();
    test_edge_index_decompressor();
    test_dxt_and_tpf();
    test_gprog_and_acvparts();
    test_gprog_decals_and_fingerprint();
    test_decal_emblem_rasterizer();

    /* Optional local smoke check when caller supplies <usrdir> [gprog_path] */
    if (argc >= 2) {
        const fs::path usrdir(argv[1]);
        acv::AcEquippedLoadout lo = acv::default_showcase_ac_loadout();
        if (argc >= 3) {
            std::string err;
            assert(acv::load_gprog_ac_loadout_file(fs::path(argv[2]), &lo, &err));
            std::printf("  [INFO] Loaded GPROG AC '%s': hd=%u cr=%u am=%u lg=%u bs=%u hr=%u hl=%u\n",
                        lo.ac_name.c_str(), lo.head_id, lo.core_id, lo.arm_id, lo.leg_id,
                        lo.booster_id, lo.hand_r_id, lo.hand_l_id);
        }
        acv::AcRenderScene scene;
        std::string err;
        const bool ok = acv::assemble_ac_render_scene(usrdir, lo, &scene, &err);
        if (!ok) {
            std::fprintf(stderr, "assemble_ac_render_scene failed: %s\n", err.c_str());
            return 1;
        }
        std::printf("  [PASS] Real-disc assembly: verts=%zu tris=%zu submeshes=%zu mats=%zu texs=%zu\n",
                    scene.vertices.size(), scene.indices.size() / 3, scene.submeshes.size(),
                    scene.materials.size(), scene.textures.size());
        std::printf("         fullBB=[%.2f,%.2f,%.2f]..[%.2f,%.2f,%.2f]\n",
                    scene.full_bb_min[0], scene.full_bb_min[1], scene.full_bb_min[2],
                    scene.full_bb_max[0], scene.full_bb_max[1], scene.full_bb_max[2]);
        std::printf("         bustBB=[%.2f,%.2f,%.2f]..[%.2f,%.2f,%.2f]\n",
                    scene.bust_bb_min[0], scene.bust_bb_min[1], scene.bust_bb_min[2],
                    scene.bust_bb_max[0], scene.bust_bb_max[1], scene.bust_bb_max[2]);
        assert(scene.vertices.size() > 10000);
        assert(scene.indices.size() > 30000);
        assert(scene.textures.size() >= 10);
    }

    /* ACVD variable-stride TPF test: entry 0 has has_flt=1 (extra 12B float struct) + fmt=0x21;
     * entry 1 (standard DXT1 fmt=0) must still be decoded cleanly at offset 16 + 32 + 12 = 60. */
    {
        const uint8_t dxt1[8] = { 0xE0, 0x07, 0x00, 0x00, 0, 0, 0, 0 }; /* green 0x07E0 */
        std::vector<uint8_t> tpf(16 + 32 + 12 + 32 + 32 + 16, 0u);
        std::memcpy(tpf.data(), "TPF\0", 4);
        put_be32(tpf, 4, 16);
        put_be32(tpf, 8, 2);
        tpf[12] = 2; /* PS3 */
        /* Entry 0 at 16: fmt=0x21 (skipped), has_flt=1 -> +8+4 bytes float header */
        put_be32(tpf, 16 + 0, 124);
        put_be32(tpf, 16 + 4, 16);
        tpf[16 + 8] = 0x21u;
        put_be16(tpf, 16 + 12, 4);
        put_be16(tpf, 16 + 14, 4);
        put_be32(tpf, 16 + 24, 92);
        put_be32(tpf, 16 + 28, 1); /* has_flt = 1 */
        put_be32(tpf, 48 + 0, 0x3F2u);
        put_be32(tpf, 48 + 4, 4u); /* flt_sz = 4 */
        put_be32(tpf, 48 + 8, 0x3F800000u);
        /* Entry 1 at 60: fmt=0 (DXT1), has_flt=0 */
        put_be32(tpf, 60 + 0, 124);
        put_be32(tpf, 60 + 4, 8);
        tpf[60 + 8] = 0u;
        put_be16(tpf, 60 + 12, 4);
        put_be16(tpf, 60 + 14, 4);
        put_be32(tpf, 60 + 24, 100);
        put_be32(tpf, 60 + 28, 0);
        std::memcpy(tpf.data() + 92, "hd6050", 7);
        std::memcpy(tpf.data() + 100, "hd6050_c", 9);
        std::memcpy(tpf.data() + 124, dxt1, 8);

        std::vector<acv::TpfNamedTexture> out;
        std::string err;
        assert(acv::parse_tpf_textures(tpf.data(), tpf.size(), 512, &out, &err));
        assert(out.size() == 1u);
        assert(out[0].stem_lower == "hd6050_c");
        assert(out[0].image.width == 4 && out[0].image.height == 4);
        assert(out[0].image.rgba[1] >= 250); /* green channel */
        std::printf("  [PASS] test_acvd_variable_stride_tpf\n");
    }

    /* ACVD DESIGN.DAT (0xA698) loadout parser + showcase defaults + discover_acvd_usrdir */
    {
        const auto vd_def = acv::default_showcase_acvd_loadout();
        assert(vd_def.head_id != 0 && vd_def.core_id != 0 && vd_def.arm_id != 0 && vd_def.leg_id != 0);

        std::vector<uint8_t> vd_des(0xA698u, 0u);
        const char* nm = "Malicious";
        for (size_t i = 0; nm[i]; ++i) vd_des[0x0008u + i * 2u + 1u] = static_cast<uint8_t>(nm[i]);
        auto wr16 = [&](size_t off, uint16_t v) {
            vd_des[off]     = static_cast<uint8_t>((v >> 8) & 0xFFu);
            vd_des[off + 1] = static_cast<uint8_t>(v & 0xFFu);
        };
        wr16(0x00E0u + 0u,  6050u); /* head */
        wr16(0x00E0u + 2u,  6010u); /* core */
        wr16(0x00E0u + 4u,  7110u); /* arm */
        wr16(0x00E0u + 6u,  6110u); /* leg */
        wr16(0x00E0u + 12u, 120u);  /* booster */
        wr16(0x00E0u + 20u, 6710u); /* hand_r */
        wr16(0x00E0u + 22u, 7820u); /* hand_l */
        /* Paint slot 0 (head Main) RGBA = (0x40, 0x80, 0x30, 0xFF) @ 0x00E0 + 0x00A0 */
        vd_des[0x00E0u + 0x00A0u + 0u] = 0x40u;
        vd_des[0x00E0u + 0x00A0u + 1u] = 0x80u;
        vd_des[0x00E0u + 0x00A0u + 2u] = 0x30u;
        vd_des[0x00E0u + 0x00A0u + 3u] = 0xFFu;

        acv::AcEquippedLoadout parsed{};
        std::string err;
        assert(acv::parse_acvd_design_ac_loadout(vd_des.data(), vd_des.size(), &parsed, &err));
        assert(parsed.ac_name == "Malicious");
        assert(parsed.head_id == 6050u && parsed.core_id == 6010u);
        assert(parsed.arm_id == 7110u && parsed.leg_id == 6110u);
        assert(parsed.booster_id == 120u && parsed.hand_r_id == 6710u && parsed.hand_l_id == 7820u);
        assert(parsed.head_paint.rgba[0] == 0x408030FFu);

        /* Truncated DESIGN.DAT cleanly rejected */
        assert(!acv::parse_acvd_design_ac_loadout(vd_des.data(), 0x100u, &parsed, &err));

        /* discover_acvd_usrdir reads acvd_paths.env PS3_VFS_ROOT and verifies BLUS31194 SFO */
        const fs::path vd_tmp = fs::temp_directory_path() / "acvd_usrdir_probe_test";
        fs::remove_all(vd_tmp);
        fs::create_directories(vd_tmp / "disc" / "PS3_GAME" / "USRDIR" / "param");
        fs::create_directories(vd_tmp / "disc" / "PS3_GAME" / "USRDIR" / "model" / "ac" / "parts");
        fs::create_directories(vd_tmp / "acvd" / "gamedata");
        {
            std::ofstream out(vd_tmp / "disc" / "PS3_GAME" / "PARAM.SFO", std::ios::binary);
            static const char kSfo[] = "PSF\0BLUS31194";
            out.write(kSfo, sizeof(kSfo) - 1);
        }
        {
            std::ofstream out(vd_tmp / "disc" / "PS3_GAME" / "USRDIR" / "param" / "acvparts.bin", std::ios::binary);
            out << "parts";
        }
        {
            std::ofstream out(vd_tmp / "acvd" / "gamedata" / "acvd_paths.env");
            out << "export PS3_VFS_ROOT='" << (vd_tmp / "disc").string() << "'\n";
        }
        const fs::path found = acv::discover_acvd_usrdir((vd_tmp / "acvd" / "gamedata").string(), vd_tmp.string());
        assert(!found.empty());
        assert(fs::is_regular_file(found / "param" / "acvparts.bin"));
        fs::remove_all(vd_tmp);
        std::printf("  [PASS] ACVD DESIGN.DAT parser & discover_acvd_usrdir\n");
    }

    std::printf("ALL AC LOADER TESTS PASSED\n");
    return 0;
}
