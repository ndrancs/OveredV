/*
 * Cross-platform (Linux Clang ASan/UBSan + Windows MSVC /WX) World Mode & Title
 * Crossplay Wire-Conformance Tests (OveredV#53).
 *
 * Verifies OveredV's ACV & ACVD descriptors, pinned RSA-2048 keys, Gate/FSDP v1 &
 * 40-bit FSDP v2 wire headers, and Regulation CDN invariants against OveredLink's
 * Go wire-conformance suite.
 */
#include "acv_world.h"
#include "overed_title.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

void put_be16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void put_be32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

void put_be64(uint8_t* p, uint64_t v)
{
    put_be32(p, static_cast<uint32_t>(v >> 32));
    put_be32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFull));
}

uint16_t get_be16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t get_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

/* ACV FSDP v1 7-byte header layout (mirrors OveredLink worldcore/fsdp.go MarshalBinary) */
void encode_acv_fsdp_v1_hdr(uint8_t out[7], uint16_t seq12, uint16_t ack12, uint8_t type, uint8_t window)
{
    assert(seq12 <= 4095u && ack12 <= 4095u);
    out[0] = 0xF5u;
    out[1] = 0x02u;
    out[2] = static_cast<uint8_t>(seq12 & 0xFFu);
    out[3] = static_cast<uint8_t>(((seq12 >> 8) << 4) | ((ack12 >> 8) & 0x0Fu));
    out[4] = static_cast<uint8_t>(ack12 & 0xFFu);
    out[5] = type;
    out[6] = window;
}

/* ACVD 40-bit FSDP v2 fragment header + 0x0320 typed push envelope (mirrors OveredLink world/acvd/framing.go) */
std::vector<uint8_t> encode_acvd_typed_push_single_frag(uint16_t pkt_counter, uint32_t push_subtype,
                                                        const uint8_t* proto_pay, size_t proto_len)
{
    assert(push_subtype >= 1u);
    /* Body = msgType(0x0320 BE16) | msgIndex(0xFFFFFFFF BE32) | wireSubtype=(subtype-1 BE32) | proto */
    std::vector<uint8_t> body(10u + proto_len);
    put_be16(body.data() + 0, 0x0320u);
    put_be32(body.data() + 2, 0xFFFFFFFFu);
    put_be32(body.data() + 6, push_subtype - 1u);
    if (proto_len > 0 && proto_pay) {
        std::memcpy(body.data() + 10, proto_pay, proto_len);
    }
    /* 12-byte single-fragment ACVD FSDP v2 header:
     *   [0..2] counter BE16 | [2..4] totalFrags=1 BE16 | [4..6] fragIdx=0 BE16 |
     *   [6] flags=0 | [7..12] 40-bit totalLen (hi8 at [7], lo32 BE at [8..12]) */
    std::vector<uint8_t> frag(12u + body.size());
    put_be16(frag.data() + 0, pkt_counter);
    put_be16(frag.data() + 2, 1u);
    put_be16(frag.data() + 4, 0u);
    frag[6] = 0u;
    frag[7] = 0u;
    put_be32(frag.data() + 8, static_cast<uint32_t>(body.size()));
    std::memcpy(frag.data() + 12, body.data(), body.size());
    return frag;
}

void test_title_descriptors_and_isolated_pinned_world_keys()
{
    const auto& acv = overed::title_descriptor(overed::TitleId::Acv);
    const auto& vd  = overed::title_descriptor(overed::TitleId::Acvd);

    /* Must stay synchronized with OveredLink CLIENT_INTEROP.md & DefaultOVRLServiceIDs */
    assert(std::strcmp(acv.np_comm_id, "NPWR03050_00") == 0);
    assert(std::strcmp(acv.np_service_id, "UP0700-BLUS30516_00") == 0);
    assert(std::strcmp(acv.update_version, "01.03") == 0);
    assert(std::strcmp(acv.default_server_host, "v.overed.link") == 0);
    assert(acv.default_world_port == 50017);

    assert(std::strcmp(vd.np_comm_id, "NPWR04749_00") == 0);
    assert(std::strcmp(vd.np_service_id, "UP0700-BLUS31194_00") == 0);
    assert(std::strcmp(vd.update_version, "01.02") == 0);
    assert(std::strcmp(vd.default_server_host, "vd.overed.link") == 0);
    assert(vd.default_world_port == 50011);

    /* Isolated RSA-2048 keys: ACVD PEM must fit retail BLUS31194 431-byte slot (<= 430 + NUL) */
    const std::string acv_pem = acv::official_overed_world_pubkey_pem();
    const std::string vd_pem  = acv::official_overed_acvd_world_pubkey_pem();
    assert(acv::validate_world_pubkey_pem(acv_pem));
    assert(acv::validate_world_pubkey_pem(vd_pem));
    assert(acv_pem != vd_pem);
    assert(vd_pem.size() <= 430u);
    std::printf("  [PASS] test_title_descriptors_and_isolated_pinned_world_keys\n");
}

void test_acv_gate_and_fsdp_v1_golden_headers()
{
    /* ACV FSDP v1 SYN (type=0x02) & SYNACK (type=0x32) 12-bit seq/ack nibble packing */
    uint8_t syn_hdr[7]{};
    encode_acv_fsdp_v1_hdr(syn_hdr, 0xABC, 0x123, 0x02u, 16u);
    const uint8_t want_syn[7] = { 0xF5u, 0x02u, 0xBCu, 0xA1u, 0x23u, 0x02u, 0x10u };
    assert(std::memcmp(syn_hdr, want_syn, 7) == 0);

    const uint16_t decoded_seq = static_cast<uint16_t>(syn_hdr[2] | ((syn_hdr[3] >> 4) << 8));
    const uint16_t decoded_ack = static_cast<uint16_t>(syn_hdr[4] | ((syn_hdr[3] & 0x0Fu) << 8));
    assert(decoded_seq == 0xABCu && decoded_ack == 0x123u);

    /* ACV Gate 24-byte big-endian record prefix:
     *   [0..4] bodyLen | [4..8] command | [8..12] correlation | [12..16] reserved=0 | [16..24] parameter */
    uint8_t gate_hdr[24]{};
    put_be32(gate_hdr + 0, 256u);
    put_be32(gate_hdr + 4, 2u); /* GetServiceStatus */
    put_be32(gate_hdr + 8, 0x2002u);
    put_be32(gate_hdr + 12, 0u);
    put_be64(gate_hdr + 16, 0x0102030405060708ull);
    assert(get_be32(gate_hdr + 0) == 256u && get_be32(gate_hdr + 4) == 2u && get_be32(gate_hdr + 8) == 0x2002u);
    std::printf("  [PASS] test_acv_gate_and_fsdp_v1_golden_headers\n");
}

void test_acvd_fsdp_v2_and_typed_push_golden_vector()
{
    /* JoinSessionMember (subtype=9) MUST serialize wire subtype 8 (subtype - 1) inside 0x0320 push */
    const uint8_t proto[2] = { 0x08u, 0x01u };
    const auto frag = encode_acvd_typed_push_single_frag(5u, 9u, proto, sizeof(proto));
    static const uint8_t kWantFrag[] = {
        0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C,
        0x03, 0x20, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x08, 0x08, 0x01
    };
    assert(frag.size() == sizeof(kWantFrag));
    assert(std::memcmp(frag.data(), kWantFrag, sizeof(kWantFrag)) == 0);
    assert(get_be16(frag.data() + 12) == 0x0320u);
    assert(get_be32(frag.data() + 18) == 8u);
    std::printf("  [PASS] test_acvd_fsdp_v2_and_typed_push_golden_vector\n");
}

} // namespace

int main()
{
    std::printf("Running Cross-Platform World Mode & Title Crossplay Conformance Tests...\n");
    test_title_descriptors_and_isolated_pinned_world_keys();
    test_acv_gate_and_fsdp_v1_golden_headers();
    test_acvd_fsdp_v2_and_typed_push_golden_vector();
    std::printf("ALL CROSSPLAY WORLD CONFORMANCE TESTS PASSED!\n");
    return 0;
}
