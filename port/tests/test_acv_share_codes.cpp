#include "acv_share_codes.h"
#include "save_tools_test_support.h"
#include <random>
using namespace save_test;
using acv::ShareEmblem;
static void clean(ShareEmblem &e) {
    e[10] = 0;
    bool has_layers = false;
    for (size_t i = 0; i < 128; ++i)
        if (be16(e.data() + 12 + 14 * i + 6))
            has_layers = true;
    if (!has_layers) {
        std::fill_n(e.begin(), 8, uint8_t(0));
        e[8] = 0;
        return;
    }
    if (e[8] == 0 || e[8] == 2)
        e[8] = 1;
    uint32_t h1 = crc32(std::span<const uint8_t>(e.data() + 12, e.size() - 12), 0x4f56454du);
    uint32_t h2 = crc32(std::span<const uint8_t>(e.data() + 12, e.size() - 12), 0x31454d42u);
    put_be(e.data(), (uint64_t(h1) << 32) | uint64_t(h2) | 1ull, 8);
}
static Bytes donor() {
    auto b = valid_gprog();
    put_be(b.data() + 0x7508, 4, 4);
    constexpr std::array<size_t, 4> part_indices = {11, 10, 16, 15};
    for (size_t i = 0; i < 4; ++i) {
        auto r = b.data() + 0x7510 + i * 0x58;
        r[0] = 10;
        r[1] = 0xc0;
        put_be(r + 2, 500 + i, 2);
        put_be(r + 8, 100 + i, 8);
        for (size_t j = 16; j < 0x58; ++j)
            r[j] = uint8_t(i * 3 + j);
        put_be(b.data() + 0x1d170 + 2 * part_indices[i], 500 + i, 2);
        put_be(b.data() + 0x1d170 + 0x80 + 8 * i, 100 + i, 8);
    }
    put_be(b.data() + 0x1d098, 'A', 2);
    put_be(b.data() + 0x1d0f8, 'B', 2);
    return b;
}
int main() {
    Temp t;
    std::string code, err;
    ShareEmblem e{}, decoded{};
    for (size_t i = 0; i < e.size(); ++i)
        e[i] = uint8_t(i * 31);
    auto expected = e;
    clean(expected);
    assert(acv::encode_emblem_share_code(e, &code, &err) && code.starts_with("OVEM1-"));
    assert(code.size() <= 2438);
    assert(acv::decode_emblem_share_code(code, &decoded, &err) && decoded == expected);
    assert(std::equal(e.begin() + 12, e.end(), decoded.begin() + 12));
    auto raw = unb64(code.substr(6));
    assert(raw[5] == 0);
    assert(le16(raw.data() + 6) == 1 && le32(raw.data() + 8) == e.size());
    assert(acv::decode_emblem_share_code(
               envelope("OVEM", 0, expected.size(), Bytes(expected.begin(), expected.end())),
               &decoded, &err) &&
           decoded == expected);
    ShareEmblem sparse{};
    sparse[12 + 6] = 1;
    sparse[12 + 127 * 14 + 7] = 0x35;
    auto sparse_expected = sparse;
    clean(sparse_expected);
    assert(acv::encode_emblem_share_code(sparse, &code, &err));
    raw = unb64(code.substr(6));
    assert(raw[5] == 1 && code.size() < 200);
    assert(acv::decode_emblem_share_code(code, &decoded, &err) && decoded == sparse_expected);
    auto rejects_emblem = [&](const std::string &bad) {
        ShareEmblem untouched;
        untouched.fill(0x55);
        auto orig = untouched;
        assert(!acv::decode_emblem_share_code(bad, &untouched, &err));
        assert(!err.empty() && untouched == orig);
    };
    {
        auto b = raw;
        b.back() ^= 1;
        rejects_emblem("OVEM1-" + b64(b));
    }
    for (size_t pos : {size_t(0), size_t(4), size_t(5), size_t(6), size_t(8), size_t(12)}) {
        auto b = raw;
        b[pos] ^= 0x40;
        rejects_emblem("OVEM1-" + b64(b));
    }
    for (const auto &bad : {"OVEM1-A", "OVEM1-AAAA=", "OVEM1-AA+_", "OVEM1-AA/_", "OVEM1-AAAA\n",
                            "OVAC1-AAAA", "OVEM2-AAAA", "OVEM1-"})
        rejects_emblem(bad);
    for (size_t n = 0; n < code.size(); ++n)
        rejects_emblem(code.substr(0, n));
    // Correct envelope sizes but invalid RLE stream; fails before CRC.
    rejects_emblem(envelope("OVEM", 1, e.size(), Bytes{0xff}));
    rejects_emblem(envelope("OVEM", 1, e.size(), Bytes{127, 1}));
    rejects_emblem(envelope("OVEM", 1, e.size(), Bytes{0x80, 1}));
    {
        Bytes over;
        for (int i = 0; i < 20; ++i) {
            over.push_back(255);
            over.push_back(1);
        }
        rejects_emblem(envelope("OVEM", 1, e.size(), over));
    }
    // All library slots, first/last layer, preserving trailing four bytes and all
    // other slots.
    Bytes paint(0x1c618);
    put_be(paint.data(), 0x190, 2);
    auto path = t.root / "PAINT.DAT";
    write(path, paint);
    assert(acv::list_paint_emblem_slots(path, &err).empty() && err.empty());
    assert(acv::find_first_empty_emblem_slot(path, &err) == 0);
    paint[0x218 + 0x70c] = 0xa5;
    assert(acv::write_paint_emblem(paint, 0, e, &err));
    assert(paint[0x218 + 0x70c] == 0xa5);
    assert(acv::read_paint_emblem(paint, 0, &decoded, &err) && decoded == expected);
    assert(acv::write_paint_emblem(paint, 63, sparse, &err));
    write(path, paint);
    assert(acv::list_paint_emblem_slots(path, &err) == std::vector<int>({0, 63}));
    assert(acv::find_first_empty_emblem_slot(path, &err) == 1);
    assert(acv::export_paint_emblem(path, 63, &code, &err));
    assert(acv::import_paint_emblem(path, 1, code, &err));
    assert(fs::exists(fs::path(path.string() + ".bak")));
    assert(acv::find_first_empty_emblem_slot(path, &err) == 2);
    auto before = paint;
    assert(!acv::write_paint_emblem(paint, 64, e, &err) && paint == before);
    assert(!acv::write_paint_emblem(paint, -1, e, &err));
    for (int i = 0; i < 64; ++i)
        assert(acv::write_paint_emblem(paint, i, sparse, &err));
    write(path, paint);
    assert(acv::list_paint_emblem_slots(path, &err).size() == 64);
    assert(acv::find_first_empty_emblem_slot(path, &err) == -1 && err.empty());
    paint[0] = 0;
    write(path, paint);
    assert(acv::find_first_empty_emblem_slot(path, &err) == -1 && !err.empty());
    assert(acv::list_paint_emblem_slots(path, &err).empty() && !err.empty());
    paint.resize(50);
    assert(!acv::read_paint_emblem(paint, 0, &decoded, &err));
    auto g = valid_gprog();
    before = g;
    assert(acv::write_equipped_emblem(g, e, &err));
    assert(acv::read_equipped_emblem(g, &decoded, &err) && decoded == expected);
    assert(std::equal(expected.begin(), expected.end(), g.begin() + 0x2d628 + 0x5e98));
    std::copy(before.begin() + 0x1d170 + 0x5e98, before.begin() + 0x1d170 + 0x5e98 + 0x70c,
              g.begin() + 0x1d170 + 0x5e98);
    std::copy(before.begin() + 0x2d628 + 0x5e98, before.begin() + 0x2d628 + 0x5e98 + 0x70c,
              g.begin() + 0x2d628 + 0x5e98);
    assert(g == before);
    auto source = donor();
    std::string build_code;
    assert(acv::export_ac_build(source, &build_code, &err));
    assert(build_code.starts_with("OVAC1-") && build_code.size() <= 35464);
    acv::AcBuild build;
    assert(acv::decode_ac_build_share_code(build_code, &build, &err));
    assert(build.tuning.size() == 4);
    assert(build.names[1] == 'A' && build.names[97] == 'B');
    for (size_t i = 0; i < 4; ++i) {
        assert(be64(build.design.data() + 0x80 + 8 * i) == i + 1);
        assert(be64(build.tuning[i].bytes.data() + 8) == i + 1);
    }
    std::string recoded;
    assert(acv::encode_ac_build_share_code(build, &recoded, &err) && recoded == build_code);
    auto target = valid_gprog();
    put_be(target.data() + 0x7508, 1, 4);
    std::copy_n(source.data() + 0x7510, 0x58, target.data() + 0x7510);
    put_be(target.data() + 0x7518, 1, 8);
    put_be(target.data() + 0x27778, 3, 4);
    for (size_t i = 0; i < 3; ++i) {
        auto inv = target.data() + 0x27780 + 16 * i;
        inv[0] = 10;
        inv[1] = 0xc0;
        put_be(inv + 2, 500 + i, 2);
        put_be(inv + 4, 0x12345678, 4);
        put_be(inv + 8, 2 + i, 8);
    }
    auto old_target = target;
    assert(acv::import_ac_build(target, build_code, &err));
    assert(be32(target.data() + 0x7508) == 5 && be32(target.data() + 0x27778) == 7);
    assert(std::equal(old_target.begin() + 0x7510, old_target.begin() + 0x7510 + 0x58,
                      target.begin() + 0x7510));
    std::set<uint64_t> ids;
    for (size_t i = 0; i < 4; ++i) {
        uint64_t uid = be64(target.data() + 0x1d170 + 0x80 + 8 * i);
        assert(uid > 4 && ids.insert(uid).second);
        const uint8_t *r = target.data() + 0x7510 + (i + 1) * 0x58;
        assert(be64(r + 8) == uid);
        assert(std::equal(r + 16, r + 0x58, source.data() + 0x7510 + i * 0x58 + 16));
        bool owned = false;
        for (size_t j = 0; j < 7; ++j) {
            auto inv = target.data() + 0x27780 + j * 16;
            if (be64(inv + 8) == uid) {
                assert(inv[0] == 10 && (inv[1] & 0xc0) == 0xc0 && be16(inv + 2) == 500 + i);
                owned = true;
            }
        }
        assert(owned);
    }
    for (size_t i = 0; i < 3; ++i) {
        auto inv = old_target.data() + 0x27780 + 16 * i;
        bool found = false;
        for (size_t j = 0; j < 7; ++j)
            if (std::equal(inv, inv + 16, target.data() + 0x27780 + 16 * j))
                found = true;
        assert(found);
    }
    assert(be32(target.data() + 0x2d54c) == 1500);
    assert(std::equal(source.begin() + 0x1d098, source.begin() + 0x1d098 + 192,
                      target.begin() + 0x1d098));
    // Repeated donor UID references share one destination instance, never
    // duplicate inventory rows.
    auto shared = source;
    put_be(shared.data() + 0x1d170 + 0x80 + 8, 100, 8);
    put_be(shared.data() + 0x1d170 + 2 * 10, 500, 2);
    assert(acv::export_ac_build(shared, &code, &err));
    g = valid_gprog();
    assert(acv::import_ac_build(g, code, &err));
    assert(be32(g.data() + 0x7508) == 3 && be32(g.data() + 0x27778) == 3);
    assert(be64(g.data() + 0x1d170 + 0x80) == be64(g.data() + 0x1d170 + 0x88));
    // Failure is transactional in memory, including capacity and target
    // validation failures.
    auto unchanged = [&](Bytes b, const std::string &s) {
        auto original = b;
        assert(!acv::import_ac_build(b, s, &err) && b == original && !err.empty());
    };
    g = valid_gprog();
    put_be(g.data() + 0x27778, 1500, 4);
    unchanged(g, build_code);
    g = valid_gprog();
    put_be(g.data() + 0x7508, 999, 4);
    unchanged(g, build_code);
    g = valid_gprog();
    put_be(g.data() + 0x2d54c, 2, 4);
    unchanged(g, build_code);
    g = valid_gprog();
    g[0x7500] = 'X';
    unchanged(g, build_code);
    unchanged(Bytes(5), build_code);
    {
        auto bad = source;
        put_be(bad.data() + 0x1d170 + 0x80, 1234, 8);
        assert(!acv::export_ac_build(bad, &code, &err));
    }
    {
        auto bad = source;
        for (size_t i = 0; i < 48; ++i)
            put_be(bad.data() + 0x1d098 + 2 * i, 'x', 2);
        assert(!acv::export_ac_build(bad, &code, &err));
    }
    {
        auto bad = build;
        bad.names[0] = 0xdc;
        assert(!acv::encode_ac_build_share_code(bad, &code, &err));
    }
    {
        auto valid = build;
        put_be(valid.names.data(), 0xd83d, 2);
        put_be(valid.names.data() + 2, 0xde00, 2);
        assert(acv::encode_ac_build_share_code(valid, &code, &err));
    }
    {
        auto bad = build;
        bad.tuning[0].uid_position = 4;
        assert(!acv::encode_ac_build_share_code(bad, &code, &err));
    }
    {
        auto bad = build;
        bad.tuning.push_back(bad.tuning[0]);
        assert(!acv::encode_ac_build_share_code(bad, &code, &err));
    }
    {
        auto bad = build;
        bad.tuning.clear();
        assert(!acv::encode_ac_build_share_code(bad, &code, &err));
    }
    {
        auto bad = build;
        bad.tuning[0].bytes[0] = 2;
        assert(!acv::encode_ac_build_share_code(bad, &code, &err));
    }
    // Header attacks on OVAC, CRC corruption, raw schema-length and tuning count
    // attacks.
    raw = unb64(build_code.substr(6));
    auto rejects_build = [&](const std::string &bad) {
        acv::AcBuild out;
        out.names.fill(0x33);
        assert(!acv::decode_ac_build_share_code(bad, &out, &err));
        assert(out.names[0] == 0x33);
        unchanged(valid_gprog(), bad);
    };
    for (size_t pos :
         {size_t(0), size_t(4), size_t(5), size_t(6), size_t(8), size_t(12), raw.size() - 1}) {
        auto b = raw;
        b[pos] ^= 0x80;
        rejects_build("OVAC1-" + b64(b));
    }
    for (size_t n = 0; n < build_code.size(); n += 17)
        rejects_build(build_code.substr(0, n));
    rejects_build("OVAC1-A");
    rejects_build(build_code + "=");
    rejects_build(build_code + "A");
    {
        Bytes payload(192 + 0x65a8 + 1);
        payload.back() = 5;
        rejects_build(envelope("OVAC", 0, payload.size(), payload));
    }
    {
        Bytes payload(192 + 0x65a8 + 1 + 89);
        payload[192 + 0x65a8] = 0;
        rejects_build(envelope("OVAC", 0, payload.size(), payload));
    }
    // File adapters back up exact original bytes, preserve the original .bak on
    // repeated writes.
    auto profile = t.root / "profile", gpath = profile / "BLUS30516GAMEDAT0C8/GPROG.DAT";
    write(gpath, old_target);
    assert(acv::export_ac_build(profile, &code, &err));
    assert(acv::import_ac_build(profile, build_code, &err));
    assert(read_file(fs::path(gpath.string() + ".bak"), 0x38510) == old_target);
    assert(acv::import_ac_build(profile, build_code, &err));
    assert(read_file(fs::path(gpath.string() + ".bak"), 0x38510) == old_target);
    assert(acv::encode_emblem_share_code(e, &code, &err));
    assert(acv::import_equipped_emblem(profile, code, &err));
    assert(acv::export_equipped_emblem(profile, &recoded, &err));
    assert(acv::decode_emblem_share_code(recoded, &decoded, &err) && decoded == expected);
    auto saved = read_file(gpath, 0x38510);
    assert(!acv::import_ac_build(profile, "invalid", &err));
    assert(read_file(gpath, 0x38510) == saved);
#ifndef _WIN32
    fs::create_symlink(gpath, profile / "GPROG.DAT");
    assert(!acv::import_ac_build(profile, build_code, &err));
    assert(read_file(gpath, 0x38510) == saved);
    fs::remove(profile / "GPROG.DAT");
#endif
    // Deterministic random emblems exercise all literal/repeat boundaries and
    // packed bits.
    std::mt19937 rng(12345);
    for (int n = 0; n < 250; ++n) {
        for (auto &byte : e)
            byte = uint8_t(rng());
        if (n % 2 == 0)
            std::fill(e.begin() + 20, e.end() - 17, uint8_t(n));
        expected = e;
        clean(expected);
        assert(acv::encode_emblem_share_code(e, &code, &err));
        assert(acv::decode_emblem_share_code(code, &decoded, &err) && decoded == expected);
    }
    // ACVD OVAC2- build, OVEM1- equipped emblem, OVUN1- UNAC share codes + cross-title rejection
    {
        auto vd_prof = t.root / "vd_profile";
        Bytes vd_gprog(0x16B38u, 0u);
        put_be(vd_gprog.data() + 0x18u, 1000u, 4);
        write(vd_prof / "BLUS31194GAME20C8/GPROG.DAT", vd_gprog);
        Bytes vd_design(0xA698u, 0u);
        put_be(vd_design.data() + 0x08u, 'V', 2);
        put_be(vd_design.data() + 0x0Au, 'D', 2);
        put_be(vd_design.data() + 0xE0u + 0u, 6050u, 2); /* head */
        put_be(vd_design.data() + 0xE0u + 2u, 6010u, 2); /* core */
        put_be(vd_design.data() + 0xE0u + 4u, 7110u, 2); /* arm */
        put_be(vd_design.data() + 0xE0u + 6u, 6110u, 2); /* leg */
        std::copy(e.begin(), e.end(), vd_design.begin() + 0x5F78u);
        write(vd_prof / "BLUS31194GAME20C8/DESIGN.DAT", vd_design);

        std::string vd_code;
        assert(acv::export_ac_build(vd_prof, &vd_code, &err));
        assert(vd_code.starts_with("OVAC2-"));

        /* Cross-title rejection: OVAC1- rejected by ACVD, OVAC2- rejected by ACV */
        assert(!acv::import_ac_build(vd_prof, build_code, &err));
        assert(!acv::import_ac_build(profile, vd_code, &err));

        /* OVAC2- round-trip into another ACVD profile */
        auto vd_dst = t.root / "vd_dst";
        write(vd_dst / "BLUS31194GAME20C8/GPROG.DAT", vd_gprog);
        Bytes vd_blank(0xA698u, 0u);
        write(vd_dst / "BLUS31194GAME20C8/DESIGN.DAT", vd_blank);
        assert(acv::import_ac_build(vd_dst, vd_code, &err));
        auto imported_vd = read_file(vd_dst / "BLUS31194GAME20C8/DESIGN.DAT", 0xA698u);
        assert(be16(imported_vd.data() + 0xE0u) == 6050u);
        assert(be16(imported_vd.data() + 0xE2u) == 6010u);
        assert(read_file(vd_dst / "BLUS31194GAME20C8/DESIGN.DAT.bak", 0xA698u) == vd_blank);

        /* ACVD equipped emblem export/import via OVEM1- */
        std::string vd_em;
        assert(acv::export_equipped_emblem(vd_prof, &vd_em, &err) && vd_em.starts_with("OVEM1-"));
        assert(acv::import_equipped_emblem(vd_dst, vd_em, &err));
        std::string vd_em2;
        assert(acv::export_equipped_emblem(vd_dst, &vd_em2, &err));
        assert(acv::decode_emblem_share_code(vd_em2, &decoded, &err) && decoded == expected);

        /* ACVD UNAC OVUN1- export/import across AI000.DAT .. AI008.DAT */
        Bytes unac_src(0xD338u, 0u);
        for (size_t i = 0; i < 64u; ++i) unac_src[i] = uint8_t(0x41u + (i & 31u));
        unac_src[0x5000u] = 0xABu;
        unac_src[0xD337u] = 0x55u;
        write(vd_prof / "BLUS31194GAME20C8/AI002.DAT", unac_src);
        std::string unac_code;
        assert(acv::export_unac_slot(vd_prof, 2, &unac_code, &err));
        assert(unac_code.starts_with("OVUN1-"));
        Bytes unac_old(0xD338u, 0x11u);
        write(vd_dst / "BLUS31194GAME20C8/AI005.DAT", unac_old);
        assert(acv::import_unac_slot(vd_dst, 5, unac_code, &err));
        assert(read_file(vd_dst / "BLUS31194GAME20C8/AI005.DAT", 0xD338u) == unac_src);
        assert(read_file(vd_dst / "BLUS31194GAME20C8/AI005.DAT.bak", 0xD338u) == unac_old);
        /* Invalid slot index rejected */
        assert(!acv::export_unac_slot(vd_prof, -1, &unac_code, &err));
        assert(!acv::export_unac_slot(vd_prof, 9, &unac_code, &err));
        assert(!acv::import_unac_slot(vd_dst, 5, vd_code, &err));
    }
    std::cout << "Share code tests passed\n";
}
