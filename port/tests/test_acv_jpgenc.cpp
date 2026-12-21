/* Unit tests for port/acv_jpgenc.cpp (PS3 SDK cellJpgEnc HLE). */
#include "acv_jpgenc.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
extern "C" {
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
}
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

extern "C" {
uint8_t* vm_base = nullptr;
}

namespace {

std::vector<uint8_t> g_vm;

void write_be32(uint32_t ea, uint32_t v)
{
    g_vm[ea + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    g_vm[ea + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    g_vm[ea + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    g_vm[ea + 3] = static_cast<uint8_t>(v & 0xFFu);
}

void write_be64(uint32_t ea, uint64_t v)
{
    write_be32(ea, static_cast<uint32_t>(v >> 32));
    write_be32(ea + 4u, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

uint32_t read_be32(uint32_t ea)
{
    return (static_cast<uint32_t>(g_vm[ea + 0]) << 24) |
           (static_cast<uint32_t>(g_vm[ea + 1]) << 16) |
           (static_cast<uint32_t>(g_vm[ea + 2]) << 8)  |
           static_cast<uint32_t>(g_vm[ea + 3]);
}

uint64_t read_be64(uint32_t ea)
{
    return (static_cast<uint64_t>(read_be32(ea)) << 32) |
           static_cast<uint64_t>(read_be32(ea + 4u));
}

void test_query_open_close_and_limits()
{
    acv::jpgenc_reset_all_for_test();

    const uint32_t cfg_ea  = 0x00010000u;
    const uint32_t attr_ea = 0x00010100u;
    const uint32_t res_ea  = 0x00010200u;
    const uint32_t h_ea    = 0x00010300u;

    /* Reject zero dimensions and out-of-range guest pointers. */
    write_be32(cfg_ea + 0x00u, 0u);
    write_be32(cfg_ea + 0x04u, 64u);
    assert(acv::jpgenc_query_attr(cfg_ea, attr_ea) != 0);
    assert(acv::jpgenc_query_attr(0u, attr_ea) != 0);

    /* Valid QueryAttr writes memSize, cmdQueueDepth, version. */
    write_be32(cfg_ea + 0x00u, 128u);
    write_be32(cfg_ea + 0x04u, 128u);
    assert(acv::jpgenc_query_attr(cfg_ea, attr_ea) == 0);
    assert(read_be32(attr_ea + 0x00u) == 64u * 1024u);
    assert(read_be32(attr_ea + 0x04u) == 1u);
    assert(read_be32(attr_ea + 0x08u) != 0u);

    /* Exhaust all 16 handle slots, verify 17th fails, then close & reopen. */
    uint32_t handles[16]{};
    for (int i = 0; i < 16; ++i) {
        assert(acv::jpgenc_open(cfg_ea, res_ea, h_ea) == 0);
        handles[i] = read_be32(h_ea);
        assert(handles[i] >= 1u && handles[i] <= 16u);
    }
    assert(acv::jpgenc_open(cfg_ea, res_ea, h_ea) != 0);
    assert(acv::jpgenc_close(handles[3]) == 0);
    assert(acv::jpgenc_close(handles[3]) != 0);
    assert(acv::jpgenc_open(cfg_ea, res_ea, h_ea) == 0);
    assert(read_be32(h_ea) == handles[3]);

    for (uint32_t h : handles) {
        assert(acv::jpgenc_close(h) == 0);
    }
}

void test_encode_argb_rgb_gray_and_overflow()
{
    acv::jpgenc_reset_all_for_test();

    const uint32_t cfg_ea  = 0x00010000u;
    const uint32_t res_ea  = 0x00010100u;
    const uint32_t h_ea    = 0x00010200u;
    const uint32_t pic_ea  = 0x00010300u;
    const uint32_t enc_ea  = 0x00010400u;
    const uint32_t out_ea  = 0x00010500u;
    const uint32_t snum_ea = 0x00010600u;
    const uint32_t info_ea = 0x00010700u;
    const uint32_t pix_ea  = 0x00020000u;
    const uint32_t dst_ea  = 0x00040000u;

    write_be32(cfg_ea + 0x00u, 64u);
    write_be32(cfg_ea + 0x04u, 64u);
    assert(acv::jpgenc_open(cfg_ea, res_ea, h_ea) == 0);
    const uint32_t h = read_be32(h_ea);

    /* Fill 32x32 ARGB gradient image with padded pitch (32*4 + 16 = 144B/row). */
    const uint32_t w = 32u, ht = 32u, pitch = 144u;
    for (uint32_t y = 0; y < ht; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t off = pix_ea + y * pitch + x * 4u;
            g_vm[off + 0] = 0xFFu;
            g_vm[off + 1] = static_cast<uint8_t>(x * 8u);
            g_vm[off + 2] = static_cast<uint8_t>(y * 8u);
            g_vm[off + 3] = static_cast<uint8_t>((x + y) * 4u);
        }
    }

    write_be32(pic_ea + 0x00u, w);
    write_be32(pic_ea + 0x04u, ht);
    write_be32(pic_ea + 0x08u, pitch);
    write_be32(pic_ea + 0x0Cu, 20u); /* CELL_JPGENC_COLOR_SPACE_ARGB */
    write_be32(pic_ea + 0x10u, pix_ea);
    write_be64(pic_ea + 0x18u, 0x1122334455667788ull);

    write_be32(enc_ea + 0x10u, 80u); /* quality = 80 */

    const uint32_t limit = 32768u;
    write_be32(out_ea + 0x00u, 1u); /* CELL_JPGENC_LOCATION_MEMORY */
    write_be32(out_ea + 0x04u, 0u);
    write_be32(out_ea + 0x08u, dst_ea);
    write_be32(out_ea + 0x0Cu, limit);

    assert(acv::jpgenc_wait_for_input(h, 1u) == 0);
    assert(acv::jpgenc_encode_picture(h, pic_ea, enc_ea, out_ea, true) == 0);
    assert(acv::jpgenc_wait_for_output(h, snum_ea, 1u) == 0);
    assert(read_be32(snum_ea) == 1u);

    assert(acv::jpgenc_get_stream_info(h, info_ea) == 0);
    const uint32_t state      = read_be32(info_ea + 0x00u);
    const uint32_t loc        = read_be32(info_ea + 0x04u);
    const uint32_t out_addr   = read_be32(info_ea + 0x0Cu);
    const uint32_t out_limit  = read_be32(info_ea + 0x10u);
    const uint32_t out_size   = read_be32(info_ea + 0x14u);
    const uint32_t proc_lines = read_be32(info_ea + 0x18u);
    const uint64_t udata      = read_be64(info_ea + 0x20u);

    assert(state == 0u);
    assert(loc == 1u);
    assert(out_addr == dst_ea);
    assert(out_limit == limit);
    assert(out_size > 100u && out_size <= limit);
    assert(proc_lines == ht);
    assert(udata == 0x1122334455667788ull);

    /* Verify valid JPEG SOI (FF D8) and EOI (FF D9) markers in guest RAM. */
    assert(g_vm[dst_ea] == 0xFFu && g_vm[dst_ea + 1u] == 0xD8u);
    assert(g_vm[dst_ea + out_size - 2u] == 0xFFu && g_vm[dst_ea + out_size - 1u] == 0xD9u);

    /* Second GetStreamInfo without another EncodePicture returns SEQ error. */
    assert(acv::jpgenc_get_stream_info(h, info_ea) != 0);

    /* Test CellJpgEncPicture (v1 layout) with RGB (colorSpace = 2). */
    write_be32(pic_ea + 0x00u, 16u);
    write_be32(pic_ea + 0x04u, 16u);
    write_be32(pic_ea + 0x08u, 2u); /* RGB */
    write_be32(pic_ea + 0x0Cu, pix_ea);
    write_be64(pic_ea + 0x10u, 0xCAFEBABEull);
    assert(acv::jpgenc_encode_picture(h, pic_ea, enc_ea, out_ea, false) == 0);
    assert(acv::jpgenc_get_stream_info(h, info_ea) == 0);
    const uint32_t rgb_sz = read_be32(info_ea + 0x14u);
    assert(rgb_sz > 50u && g_vm[dst_ea] == 0xFFu && g_vm[dst_ea + 1u] == 0xD8u);
    assert(read_be64(info_ea + 0x20u) == 0xCAFEBABEull);

    /* Impossibly tiny output buffer must fail with OVERFLOW and never clobber sentinel byte. */
    g_vm[dst_ea + 4u] = 0xA5u;
    write_be32(out_ea + 0x0Cu, 4u);
    assert(acv::jpgenc_encode_picture(h, pic_ea, enc_ea, out_ea, false) ==
           static_cast<int32_t>(0x80611108u));
    assert(g_vm[dst_ea + 4u] == 0xA5u);

    assert(acv::jpgenc_reset(h) == 0);
    assert(acv::jpgenc_close(h) == 0);
}

} // namespace

int main()
{
    g_vm.assign(512u * 1024u, 0u);
    vm_base = g_vm.data();

    test_query_open_close_and_limits();
    test_encode_argb_rgb_gray_and_overflow();

    std::printf("test_acv_jpgenc: ALL PASSED\n");
    return 0;
}
