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

} /* namespace */

int main(int argc, char** argv) {
    std::printf("Running ACV Stage-2 AC loader unit tests...\n");
    test_inflate_stored_and_huffman();
    test_dcx_dflt_and_edge();
    test_edge_index_decompressor();
    test_dxt_and_tpf();
    test_gprog_and_acvparts();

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

    std::printf("ALL AC LOADER TESTS PASSED\n");
    return 0;
}
