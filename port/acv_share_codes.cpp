#include "acv_share_codes.h"
#include "acv_save_tools_internal.h"
#include <map>
namespace acv {
namespace {
using namespace save_detail;
constexpr size_t design_off = 0x1d170, emblem_off = design_off + 0x5e98;
constexpr size_t secondary_names_off = 0x2d550, secondary_design_off = 0x2d628,
                 secondary_emblem_off = secondary_design_off + 0x5e98;
/* ACVD BLUS31194 DESIGN.DAT (0xA698 = 42,648 bytes) & AI00x.DAT (0xD338 = 54,072 bytes). */
constexpr size_t acvd_design_file_size = 0xA698u;
constexpr size_t acvd_names_off        = 0x0008u;
constexpr size_t acvd_design_off       = 0x00E0u;
constexpr size_t acvd_emblem_off       = acvd_design_off + 0x5e98u; /* 0x5F78 */
constexpr size_t acvd_unac_embed_shift = 0x0048u; /* Embedded DESIGN.DAT starts at +0x0048 in AI00x.DAT */
constexpr size_t acvd_unac_names_off   = acvd_unac_embed_shift + acvd_names_off;  /* 0x0050 */
constexpr size_t acvd_unac_design_off  = acvd_unac_embed_shift + acvd_design_off; /* 0x0128 */
constexpr int    acvd_unac_slot_count  = 9; /* AI000.DAT .. AI008.DAT */
constexpr size_t build_base = 192 + kShareDesignBytes + 1,
                 build_max = build_base + 4 * (1 + kShareWorgBytes);
constexpr std::array<size_t, 4> weapon_parts = {11, 10, 16, 15};
constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
std::string base64(std::span<const uint8_t> b) {
    std::string out;
    uint32_t acc = 0;
    unsigned bits = 0;
    for (auto c : b) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out += alphabet[(acc >> bits) & 63];
        }
    }
    if (bits)
        out += alphabet[(acc << (6 - bits)) & 63];
    return out;
}
Bytes unbase64(const std::string &s, size_t maximum) {
    require(s.size() <= ((maximum + 2) / 3) * 4 && s.size() % 4 != 1, "Invalid base64 length");
    Bytes b;
    uint32_t acc = 0;
    unsigned bits = 0;
    for (unsigned char c : s) {
        const char *at = (c != 0) ? std::strchr(alphabet, c) : nullptr;
        require(at != nullptr, "Invalid unpadded base64url");
        acc = (acc << 6) | static_cast<uint32_t>(at - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            b.push_back(uint8_t(acc >> bits));
            require(b.size() <= maximum, "Envelope too large");
        }
    }
    require(!bits || (acc & ((1u << bits) - 1)) == 0, "Noncanonical base64 padding bits");
    return b;
}
Bytes rle(std::span<const uint8_t> p) {
    Bytes out;
    size_t i = 0;
    auto run = [&](size_t at) {
        size_t n = 1;
        while (at + n < p.size() && n < 130 && p[at + n] == p[at])
            ++n;
        return n;
    };
    while (i < p.size()) {
        size_t n = run(i);
        if (n >= 3) {
            out.push_back(uint8_t(128 + n - 3));
            out.push_back(p[i]);
            i += n;
        } else {
            size_t start = i;
            i += n;
            while (i < p.size() && i - start < 128) {
                n = run(i);
                if (n >= 3)
                    break;
                i += std::min(n, 128 - (i - start));
            }
            out.push_back(uint8_t(i - start - 1));
            out.insert(out.end(), p.begin() + static_cast<ptrdiff_t>(start),
                       p.begin() + static_cast<ptrdiff_t>(i));
        }
    }
    return out;
}
std::string encode(const char *magic, const Bytes &payload, uint8_t ver = 1) {
    auto packed = rle(payload);
    bool compressed = packed.size() < payload.size();
    const auto &stored = compressed ? packed : payload;
    Bytes b(magic, magic + 4);
    b.push_back(ver);
    b.push_back(compressed ? 1 : 0);
    append_le(b, 1, 2);
    append_le(b, payload.size(), 4);
    append_le(b, stored.size(), 4);
    uint32_t crc = crc32(payload, crc32(b));
    b.insert(b.end(), stored.begin(), stored.end());
    append_le(b, crc, 4);
    return std::string(magic) + std::to_string(ver) + "-" + base64(b);
}
Bytes decode(const std::string &code, const char *magic, size_t minimum, size_t maximum,
             uint8_t ver = 1) {
    const std::string prefix = std::string(magic) + std::to_string(ver) + "-";
    require(code.starts_with(prefix), "Invalid share-code prefix");
    require(code.size() <= prefix.size() + ((maximum + 22) / 3) * 4,
            "Share code exceeds size limit");
    Bytes b = unbase64(code.substr(prefix.size()), maximum + 20);
    require(b.size() >= 20, "Truncated envelope");
    require(std::memcmp(b.data(), magic, 4) == 0 && b[4] == ver && le16(b.data() + 6) == 1,
            "Invalid magic/version/schema");
    size_t decoded = le32(b.data() + 8), stored = le32(b.data() + 12);
    require(decoded >= minimum && decoded <= maximum && stored == b.size() - 20,
            "Invalid payload length");
    Bytes p;
    p.reserve(decoded);
    if (b[5] == 0) {
        require(stored == decoded, "Raw length mismatch");
        p.assign(b.begin() + 16, b.end() - 4);
    } else if (b[5] == 1) {
        size_t at = 16, stop = 16 + stored;
        while (at < stop) {
            uint8_t token = b[at++];
            size_t n = token < 128 ? size_t(token) + 1 : size_t(token & 127) + 3;
            require(n <= decoded - p.size(), "RLE expands beyond declared length");
            if (token < 128) {
                require(n <= stop - at, "Truncated RLE literals");
                p.insert(p.end(), b.begin() + static_cast<ptrdiff_t>(at),
                         b.begin() + static_cast<ptrdiff_t>(at + n));
                at += n;
            } else {
                require(at < stop, "Truncated RLE repeat");
                p.insert(p.end(), n, b[at++]);
            }
        }
        require(p.size() == decoded, "RLE length mismatch");
    } else
        require(false, "Unsupported share-code codec");
    require(crc32(p, crc32(std::span<const uint8_t>(b.data(), 16))) ==
                le32(b.data() + b.size() - 4),
            "Share-code CRC32 mismatch");
    return p;
}
bool emblem_has_layers(const uint8_t *p) {
    for (size_t i = 0; i < 128; ++i)
        if (be16(p + 0xc + 14 * i + 6))
            return true;
    return false;
}
void clean_emblem(uint8_t *p) {
    p[0xa] = 0;
    if (!emblem_has_layers(p)) {
        std::fill_n(p, 8, uint8_t(0));
        p[0x8] = 0;
        return;
    }
    if (p[0x8] == 0 || p[0x8] == 2)
        p[0x8] = 1;
    // ACV's emblem validity & texture-cache checks require a non-zero 64-bit ID at +0x0
    // when +0xA == 0. Derive a deterministic content-based local ID from the 128 layers
    // so donor account/server IDs never leak and distinct emblems never collide in cache.
    uint32_t h1 = crc32(std::span<const uint8_t>(p + 0xc, kShareEmblemBytes - 0xc), 0x4f56454du);
    uint32_t h2 = crc32(std::span<const uint8_t>(p + 0xc, kShareEmblemBytes - 0xc), 0x31454d42u);
    uint64_t local_id = (uint64_t(h1) << 32) | uint64_t(h2) | 1ull;
    put_be(p, local_id, 8);
}
ShareEmblem local_emblem(ShareEmblem e) {
    clean_emblem(e.data());
    return e;
}
void clean_design(AcBuild &b) {
    for (size_t i = 0; i < 10; ++i)
        clean_emblem(b.design.data() + 0x3f8 + i * 0x710);
    clean_emblem(b.design.data() + 0x5e98);
}
void validate_build(const AcBuild &b) {
    require(utf16_name(b.names.data(), 48) && utf16_name(b.names.data() + 96, 48),
            "Invalid AC UTF-16BE names");
    require(b.tuning.size() <= 4, "Too many tuning records");
    std::set<uint8_t> positions;
    std::map<uint64_t, std::array<uint8_t, kShareWorgBytes>> records;
    for (const auto &r : b.tuning) {
        require(r.uid_position < 4 && positions.insert(r.uid_position).second,
                "Duplicate/invalid UID position");
        uint64_t uid = be64(r.bytes.data() + 8);
        require(uid != 0 && uid == be64(b.design.data() + 0x80 + 8 * r.uid_position),
                "Tuning UID mismatch");
        auto [it, inserted] = records.emplace(uid, r.bytes);
        require(inserted || it->second == r.bytes, "Conflicting tuning records");
        require(r.bytes[0] == 10 && be16(r.bytes.data() + 2) != 0 &&
                    be16(r.bytes.data() + 2) ==
                        be16(b.design.data() + 2 * weapon_parts[r.uid_position]),
                "Tuning category/part mismatch");
    }
    for (uint8_t i = 0; i < 4; ++i)
        require((be64(b.design.data() + 0x80 + 8 * i) != 0) == positions.contains(i),
                "Missing/orphan tuning record");
}
Bytes serialize(AcBuild b) {
    validate_build(b);
    clean_design(b);
    Bytes p(b.names.begin(), b.names.end());
    p.insert(p.end(), b.design.begin(), b.design.end());
    p.push_back(uint8_t(b.tuning.size()));
    for (const auto &r : b.tuning) {
        p.push_back(r.uid_position);
        p.insert(p.end(), r.bytes.begin(), r.bytes.end());
    }
    return p;
}
AcBuild parse_build(const Bytes &p) {
    require(p.size() >= build_base, "Truncated build");
    size_t count = p[build_base - 1];
    require(count <= 4 && p.size() == build_base + count * (1 + kShareWorgBytes),
            "Invalid tuning payload length");
    AcBuild b;
    std::copy_n(p.begin(), 192, b.names.begin());
    std::copy_n(p.begin() + 192, kShareDesignBytes, b.design.begin());
    size_t at = build_base;
    for (size_t i = 0; i < count; ++i) {
        BuildTuningRecord r;
        r.uid_position = p[at++];
        std::copy_n(p.begin() + static_cast<ptrdiff_t>(at), kShareWorgBytes, r.bytes.begin());
        at += kShareWorgBytes;
        b.tuning.push_back(r);
    }
    validate_build(b);
    clean_design(b);
    return b;
}
void validate_paint(const Bytes &b) {
    require(b.size() == 0x1c618 && be16(b.data()) == 0x190, "Invalid PAINT.DAT size/header");
}
size_t slot_offset(int slot) {
    require(slot >= 0 && slot < 64, "Emblem slot must be 0..63");
    return 0x218 + size_t(slot) * 0x710;
}
bool populated(const Bytes &b, int slot) {
    size_t off = slot_offset(slot) + 0xc;
    for (size_t i = 0; i < 128; ++i)
        if (be16(b.data() + off + 14 * i + 6))
            return true;
    return false;
}
fs::path find_gprog(const fs::path &profile) {
    check_ancestors(profile);
    fs::path result;
    for (fs::recursive_directory_iterator it(profile), end; it != end; ++it) {
        const auto &e = *it;
        auto name = lower(e.path().filename().string());
        if (name == "world_backups" || name.find(".bak") != std::string::npos ||
            name.find(".tmp") != std::string::npos) {
            it.disable_recursion_pending();
            continue;
        }
        require(!e.is_symlink(), "Symlink in profile");
        if (name == "gprog.dat") {
            require(result.empty(), "Multiple GPROG.DAT files in profile");
            result = e.path();
        }
    }
    require(!result.empty(), "GPROG.DAT not found in profile");
    return result;
}
void backup_write(const fs::path &file, const Bytes &original, const Bytes &modified) {
    // Never truncate an old .bak or follow a pre-existing link.
    fs::path bak = file;
    bak += ".bak";
    if (fs::exists(fs::symlink_status(bak)))
        bak += "." + unique_suffix();
    write_exclusive(bak, original);
    atomic_write(file, modified);
}
fs::path find_build_container(const fs::path &profile, size_t *out_max_bytes = nullptr) {
    auto gprog = find_gprog(profile);
    std::error_code ec;
    const auto gsz = fs::file_size(gprog, ec);
    if (!ec && gsz == 0x16B38u) {
        fs::path design = gprog.parent_path() / "DESIGN.DAT";
        auto st = fs::symlink_status(design, ec);
        require(!ec && fs::exists(st) && !fs::is_symlink(st) && fs::is_regular_file(st),
                "DESIGN.DAT not found alongside Verdict Day GPROG.DAT");
        if (out_max_bytes) *out_max_bytes = acvd_design_file_size;
        return design;
    }
    if (out_max_bytes) *out_max_bytes = 0x38510u;
    return gprog;
}
fs::path find_unac_file(const fs::path &profile, int slot) {
    require(slot >= 0 && slot < acvd_unac_slot_count, "UNAC slot out of range (expected 0..8)");
    auto gprog = find_gprog(profile);
    std::error_code ec;
    const auto gsz = fs::file_size(gprog, ec);
    require(!ec && gsz == 0x16B38u, "UNAC share codes require a Verdict Day save profile");
    char fname[16];
    std::snprintf(fname, sizeof(fname), "AI%03d.DAT", slot);
    fs::path unac = gprog.parent_path() / fname;
    auto st = fs::symlink_status(unac, ec);
    require(!ec && fs::exists(st) && !fs::is_symlink(st) && fs::is_regular_file(st),
            std::string(fname) + " not found alongside Verdict Day GPROG.DAT");
    return unac;
}
AcBuild extract_build(const Bytes &g) {
    if (g.size() == acvd_design_file_size) {
        check_acvd_design_bytes(g);
        AcBuild b;
        std::copy_n(g.begin() + acvd_names_off, 192, b.names.begin());
        std::copy_n(g.begin() + acvd_design_off, kShareDesignBytes, b.design.begin());
        /* ACVD stores 3-axis weapon growth inline at design+0x6C..0x75; zero donor
         * weapon UIDs at +0x78..0x9F so the build imports cleanly without WORG tables. */
        std::fill_n(b.design.begin() + 0x78, 5 * 8, uint8_t(0));
        validate_build(b);
        clean_design(b);
        return b;
    }
    require(g.size() == 0x38510u, "Not an ACV GPROG.DAT");
    require_valid_gprog(g);
    AcBuild b;
    std::copy_n(g.begin() + 0x1d098, 192, b.names.begin());
    std::copy_n(g.begin() + design_off, kShareDesignBytes, b.design.begin());
    std::map<uint64_t, uint64_t> normalized;
    for (uint8_t i = 0; i < 4; ++i) {
        uint64_t uid = be64(g.data() + design_off + 0x80 + 8 * i);
        if (!uid)
            continue;
        const uint8_t *found = nullptr;
        for (size_t j = 0; j < be32(g.data() + 0x7508); ++j) {
            const uint8_t *record = g.data() + 0x7510 + j * kShareWorgBytes;
            if (be64(record + 8) == uid) {
                require(!found, "Duplicate source WORG UID");
                found = record;
            }
        }
        require(found != nullptr, "Equipped weapon UID missing from WORG");
        auto [it, inserted] = normalized.emplace(uid, normalized.size() + 1);
        (void)inserted;
        BuildTuningRecord record;
        record.uid_position = i;
        std::copy_n(found, kShareWorgBytes, record.bytes.begin());
        put_be(record.bytes.data() + 8, it->second, 8);
        put_be(b.design.data() + 0x80 + 8 * i, it->second, 8);
        b.tuning.push_back(record);
    }
    validate_build(b);
    clean_design(b);
    return b;
}
void apply_build(Bytes &g, const AcBuild &b) {
    if (g.size() == acvd_design_file_size) {
        check_acvd_design_bytes(g);
        validate_build(b);
        require(b.tuning.empty(),
                "Legacy ACV WORG weapon tuning records cannot be imported into Verdict Day DESIGN.DAT");
        Bytes work = g;
        auto design = b.design;
        std::fill_n(design.begin() + 0x78, 5 * 8, uint8_t(0));
        std::copy(b.names.begin(), b.names.end(), work.begin() + acvd_names_off);
        std::copy(design.begin(), design.end(), work.begin() + acvd_design_off);
        check_acvd_design_bytes(work);
        g.swap(work);
        return;
    }
    require(g.size() == 0x38510u, "Not an ACV GPROG.DAT");
    require_valid_gprog(g);
    validate_build(b);
    Bytes work = g;
    auto design = b.design;
    uint32_t wc = be32(g.data() + 0x7508), ic = be32(g.data() + 0x27778),
             cap = be32(g.data() + 0x2d54c);
    cap = std::min(cap ? cap : 1500u, 1500u);
    std::set<uint64_t> used;
    for (size_t i = 0; i < wc; ++i)
        used.insert(be64(g.data() + 0x7510 + i * kShareWorgBytes + 8));
    for (size_t i = 0; i < ic; ++i)
        used.insert(be64(g.data() + 0x27780 + i * 16 + 8));
    for (size_t i = 0; i < 4; ++i)
        used.insert(be64(g.data() + design_off + 0x80 + i * 8));
    std::map<uint64_t, uint64_t> remap;
    std::map<uint64_t, uint16_t> parts;
    uint64_t next = 1;
    for (const auto &r : b.tuning) {
        uint64_t donor = be64(r.bytes.data() + 8);
        uint16_t part = be16(b.design.data() + 2 * weapon_parts[r.uid_position]);
        auto old = remap.find(donor);
        uint64_t uid;
        if (old == remap.end()) {
            require(wc < 999 && ic < cap, "Target tuning/inventory capacity exhausted");
            while (used.contains(next)) {
                require(next < std::numeric_limits<uint64_t>::max(), "No weapon UIDs available");
                ++next;
            }
            uid = next;
            used.insert(uid);
            remap[donor] = uid;
            parts[donor] = part;
            uint8_t *record = work.data() + 0x7510 + size_t(wc++) * kShareWorgBytes;
            std::copy(r.bytes.begin(), r.bytes.end(), record);
            put_be(record + 8, uid, 8);
            uint8_t *inv = work.data() + 0x27780 + size_t(ic++) * 16;
            std::copy_n(r.bytes.data(), 16, inv);
            inv[1] |= 0xc0;
            put_be(inv + 8, uid, 8);
        } else {
            uid = old->second;
            require(parts.at(donor) == part, "One tuned UID refers to different parts");
        }
        put_be(design.data() + 0x80 + 8 * r.uid_position, uid, 8);
    }
    // Garage is ordered by category, part ID, UID, as in the existing save
    // editor.
    std::vector<std::array<uint8_t, 16>> inventory(ic);
    for (size_t i = 0; i < ic; ++i)
        std::copy_n(work.data() + 0x27780 + i * 16, 16, inventory[i].begin());
    std::stable_sort(inventory.begin(), inventory.end(), [](const auto &a, const auto &c) {
        if (a[0] != c[0])
            return a[0] < c[0];
        auto ap = be16(a.data() + 2), cp = be16(c.data() + 2);
        return ap != cp ? ap < cp : be64(a.data() + 8) < be64(c.data() + 8);
    });
    for (size_t i = 0; i < ic; ++i)
        std::copy(inventory[i].begin(), inventory[i].end(), work.data() + 0x27780 + i * 16);
    put_be(work.data() + 0x7508, wc, 4);
    put_be(work.data() + 0x27778, ic, 4);
    std::copy(b.names.begin(), b.names.end(), work.begin() + 0x1d098);
    std::copy(design.begin(), design.end(), work.begin() + design_off);
    // Keep the secondary/offline Workshop mirror slot in sync with the active AC.
    std::copy(b.names.begin(), b.names.end(), work.begin() + secondary_names_off);
    std::copy(design.begin(), design.end(), work.begin() + secondary_design_off);
    require_valid_gprog(work);
    g.swap(work);
}
} // namespace
bool encode_emblem_share_code(const ShareEmblem &e, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto v = local_emblem(e);
        *out = encode("OVEM", Bytes(v.begin(), v.end()));
    });
}
bool decode_emblem_share_code(const std::string &s, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto p = decode(s, "OVEM", kShareEmblemBytes, kShareEmblemBytes);
        ShareEmblem e;
        std::copy(p.begin(), p.end(), e.begin());
        *out = local_emblem(e);
    });
}
bool encode_ac_build_share_code(const AcBuild &b, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        *out = encode("OVAC", serialize(b));
    });
}
bool decode_ac_build_share_code(const std::string &s, AcBuild *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = parse_build(decode(s, "OVAC", build_base, build_max));
        *out = std::move(b);
    });
}
bool read_paint_emblem(const Bytes &b, int slot, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        validate_paint(b);
        size_t off = slot_offset(slot);
        ShareEmblem e;
        std::copy_n(b.begin() + static_cast<ptrdiff_t>(off), e.size(), e.begin());
        *out = local_emblem(e);
    });
}
bool write_paint_emblem(Bytes &b, int slot, const ShareEmblem &e, std::string *err) {
    return save_detail::attempt(err, [&] {
        validate_paint(b);
        size_t off = slot_offset(slot);
        auto v = local_emblem(e);
        std::copy(v.begin(), v.end(), b.begin() + static_cast<ptrdiff_t>(off));
    });
}
bool encode_acvd_build_share_code(const AcBuild &build, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        require(build.tuning.empty(), "Verdict Day AC builds do not carry ACV WORG tuning records");
        AcBuild clean = build;
        validate_build(clean);
        clean_design(clean);
        *out = encode("OVAC", serialize(clean), 2);
    });
}
bool decode_acvd_build_share_code(const std::string &code, AcBuild *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        const uint8_t ver = code.starts_with("OVAC2-") ? 2 : 1;
        auto b = parse_build(decode(code, "OVAC", build_base, build_max, ver));
        require(b.tuning.empty(),
                "Legacy ACV WORG weapon tuning records cannot be imported into Verdict Day");
        *out = std::move(b);
    });
}
bool encode_unac_share_code(const ShareUnac &unac, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        check_acvd_unac_bytes(unac);
        *out = encode("OVUN", unac, 1);
    });
}
bool decode_unac_share_code(const std::string &code, ShareUnac *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        Bytes raw = decode(code, "OVUN", kShareUnacBytes, kShareUnacBytes, 1);
        check_acvd_unac_bytes(raw);
        *out = std::move(raw);
    });
}
bool encode_unac_chips_share_code(const ShareUnacChips &chips, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        check_acvd_unac_chips_bytes(chips);
        *out = encode("OVUC", chips, 1);
    });
}
bool decode_unac_chips_share_code(const std::string &code, ShareUnacChips *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        Bytes raw = decode(code, "OVUC", kShareUnacChipsBytes, kShareUnacChipsBytes, 1);
        check_acvd_unac_chips_bytes(raw);
        *out = std::move(raw);
    });
}
bool extract_unac_chips(const ShareUnac &unac, ShareUnacChips *out_chips, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out_chips != nullptr, "Missing output");
        check_acvd_unac_bytes(unac);
        ShareUnacChips chips(unac.begin() + static_cast<ptrdiff_t>(kShareUnacChipsOffset),
                             unac.end());
        check_acvd_unac_chips_bytes(chips);
        *out_chips = std::move(chips);
    });
}
bool apply_unac_chips(ShareUnac &unac, const ShareUnacChips &chips, std::string *err) {
    return save_detail::attempt(err, [&] {
        check_acvd_unac_bytes(unac);
        check_acvd_unac_chips_bytes(chips);
        Bytes work = unac;
        std::copy(chips.begin(), chips.end(),
                  work.begin() + static_cast<ptrdiff_t>(kShareUnacChipsOffset));
        check_acvd_unac_bytes(work);
        unac.swap(work);
    });
}
bool extract_unac_ac_build(const ShareUnac &unac, AcBuild *out_build, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out_build != nullptr, "Missing output");
        check_acvd_unac_bytes(unac);
        AcBuild b;
        std::copy_n(unac.begin() + static_cast<ptrdiff_t>(acvd_unac_names_off), 192,
                    b.names.begin());
        std::copy_n(unac.begin() + static_cast<ptrdiff_t>(acvd_unac_design_off),
                    kShareDesignBytes, b.design.begin());
        std::fill_n(b.design.begin() + 0x78, 5 * 8, uint8_t(0));
        validate_build(b);
        clean_design(b);
        *out_build = std::move(b);
    });
}
bool apply_unac_ac_build(ShareUnac &unac, const AcBuild &build, std::string *err) {
    return save_detail::attempt(err, [&] {
        check_acvd_unac_bytes(unac);
        validate_build(build);
        require(build.tuning.empty(),
                "Legacy ACV WORG weapon tuning records cannot be imported into Verdict Day UNACs");
        Bytes work = unac;
        auto design = build.design;
        std::fill_n(design.begin() + 0x78, 5 * 8, uint8_t(0));
        std::copy(build.names.begin(), build.names.end(),
                  work.begin() + static_cast<ptrdiff_t>(acvd_unac_names_off));
        std::copy(design.begin(), design.end(),
                  work.begin() + static_cast<ptrdiff_t>(acvd_unac_design_off));
        check_acvd_unac_bytes(work);
        unac.swap(work);
    });
}
bool read_equipped_emblem(const Bytes &b, ShareEmblem *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        ShareEmblem e;
        if (b.size() == acvd_design_file_size) {
            check_acvd_design_bytes(b);
            std::copy_n(b.begin() + acvd_emblem_off, e.size(), e.begin());
        } else {
            require(b.size() == 0x38510u, "Not an ACV GPROG.DAT");
            require_valid_gprog(b);
            std::copy_n(b.begin() + emblem_off, e.size(), e.begin());
        }
        *out = local_emblem(e);
    });
}
bool write_equipped_emblem(Bytes &b, const ShareEmblem &e, std::string *err) {
    return save_detail::attempt(err, [&] {
        auto v = local_emblem(e);
        Bytes copy = b;
        if (b.size() == acvd_design_file_size) {
            check_acvd_design_bytes(b);
            std::copy(v.begin(), v.end(), copy.begin() + acvd_emblem_off);
            check_acvd_design_bytes(copy);
        } else {
            require(b.size() == 0x38510u, "Not an ACV GPROG.DAT");
            require_valid_gprog(b);
            std::copy(v.begin(), v.end(), copy.begin() + emblem_off);
            std::copy(v.begin(), v.end(), copy.begin() + secondary_emblem_off);
            require_valid_gprog(copy);
        }
        b.swap(copy);
    });
}
bool export_ac_build(const Bytes &b, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        const uint8_t ver = (b.size() == acvd_design_file_size) ? 2 : 1;
        *out = encode("OVAC", serialize(extract_build(b)), ver);
    });
}
bool import_ac_build(Bytes &b, const std::string &s, std::string *err) {
    return save_detail::attempt(err, [&] {
        const bool is_acvd = (b.size() == acvd_design_file_size);
        if (!is_acvd && s.starts_with("OVAC2-")) {
            require(false, "Verdict Day OVAC2 share codes cannot be imported into Armored Core V");
        }
        const uint8_t ver = (is_acvd && s.starts_with("OVAC2-")) ? 2 : 1;
        auto build = parse_build(decode(s, "OVAC", build_base, build_max, ver));
        apply_build(b, build);
    });
}
bool export_ac_build(const fs::path &dir, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        size_t max_bytes = 0;
        auto p = find_build_container(dir, &max_bytes);
        auto b = read_file(p, max_bytes);
        const uint8_t ver = (b.size() == acvd_design_file_size) ? 2 : 1;
        *out = encode("OVAC", serialize(extract_build(b)), ver);
    });
}
bool import_ac_build(const fs::path &dir, const std::string &s, std::string *err) {
    return save_detail::attempt(err, [&] {
        size_t max_bytes = 0;
        auto p = find_build_container(dir, &max_bytes);
        auto original = read_file(p, max_bytes);
        const bool is_acvd = (original.size() == acvd_design_file_size);
        if (!is_acvd && s.starts_with("OVAC2-")) {
            require(false, "Verdict Day OVAC2 share codes cannot be imported into Armored Core V");
        }
        const uint8_t ver = (is_acvd && s.starts_with("OVAC2-")) ? 2 : 1;
        auto build = parse_build(decode(s, "OVAC", build_base, build_max, ver));
        auto b = original;
        apply_build(b, build);
        backup_write(p, original, b);
    });
}
bool export_unac_slot(const fs::path &dir, int slot, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto p = find_unac_file(dir, slot);
        auto raw = read_file(p, kShareUnacBytes);
        check_acvd_unac_bytes(raw);
        *out = encode("OVUN", raw, 1);
    });
}
bool import_unac_slot(const fs::path &dir, int slot, const std::string &code, std::string *err) {
    return save_detail::attempt(err, [&] {
        Bytes decoded = decode(code, "OVUN", kShareUnacBytes, kShareUnacBytes, 1);
        check_acvd_unac_bytes(decoded);
        auto p = find_unac_file(dir, slot);
        auto original = read_file(p, kShareUnacBytes);
        backup_write(p, original, decoded);
    });
}
bool export_unac_chips_slot(const fs::path &dir, int slot, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto p = find_unac_file(dir, slot);
        auto raw = read_file(p, kShareUnacBytes);
        ShareUnacChips chips;
        std::string failure;
        require(extract_unac_chips(raw, &chips, &failure), failure);
        *out = encode("OVUC", chips, 1);
    });
}
bool import_unac_chips_slot(const fs::path &dir, int slot, const std::string &code,
                            std::string *err) {
    return save_detail::attempt(err, [&] {
        ShareUnacChips chips;
        std::string failure;
        require(decode_unac_chips_share_code(code, &chips, &failure), failure);
        auto p = find_unac_file(dir, slot);
        auto original = read_file(p, kShareUnacBytes);
        auto work = original;
        require(apply_unac_chips(work, chips, &failure), failure);
        backup_write(p, original, work);
    });
}
bool import_unac_ac_build_slot(const fs::path &dir, int slot, const std::string &code,
                               std::string *err) {
    return save_detail::attempt(err, [&] {
        AcBuild build;
        std::string failure;
        require(decode_acvd_build_share_code(code, &build, &failure), failure);
        auto p = find_unac_file(dir, slot);
        auto original = read_file(p, kShareUnacBytes);
        auto work = original;
        require(apply_unac_ac_build(work, build, &failure), failure);
        backup_write(p, original, work);
    });
}
bool export_paint_emblem(const fs::path &path, int slot, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        auto b = read_file(path, 0x1c618);
        ShareEmblem e;
        std::string failure;
        require(read_paint_emblem(b, slot, &e, &failure), failure);
        auto v = local_emblem(e);
        *out = encode("OVEM", Bytes(v.begin(), v.end()));
    });
}
bool import_paint_emblem(const fs::path &path, int slot, const std::string &code,
                         std::string *err) {
    return save_detail::attempt(err, [&] {
        ShareEmblem e;
        std::string failure;
        require(decode_emblem_share_code(code, &e, &failure), failure);
        auto original = read_file(path, 0x1c618);
        auto b = original;
        require(write_paint_emblem(b, slot, e, &failure), failure);
        backup_write(path, original, b);
    });
}
bool export_equipped_emblem(const fs::path &dir, std::string *out, std::string *err) {
    return save_detail::attempt(err, [&] {
        require(out != nullptr, "Missing output");
        size_t max_bytes = 0;
        auto p = find_build_container(dir, &max_bytes);
        auto b = read_file(p, max_bytes);
        ShareEmblem e;
        std::string failure;
        require(read_equipped_emblem(b, &e, &failure), failure);
        *out = encode("OVEM", Bytes(e.begin(), e.end()));
    });
}
bool import_equipped_emblem(const fs::path &dir, const std::string &code, std::string *err) {
    return save_detail::attempt(err, [&] {
        ShareEmblem e;
        std::string failure;
        require(decode_emblem_share_code(code, &e, &failure), failure);
        size_t max_bytes = 0;
        auto p = find_build_container(dir, &max_bytes);
        auto original = read_file(p, max_bytes);
        auto b = original;
        require(write_equipped_emblem(b, e, &failure), failure);
        backup_write(p, original, b);
    });
}
std::vector<int> list_paint_emblem_slots(const fs::path &path, std::string *err) {
    std::vector<int> out;
    save_detail::attempt(err, [&] {
        auto b = read_file(path, 0x1c618);
        validate_paint(b);
        for (int i = 0; i < 64; ++i)
            if (populated(b, i))
                out.push_back(i);
    });
    return out;
}
int find_first_empty_emblem_slot(const fs::path &path, std::string *err) {
    int result = -1;
    save_detail::attempt(err, [&] {
        auto b = read_file(path, 0x1c618);
        validate_paint(b);
        for (int i = 0; i < 64; ++i)
            if (!populated(b, i)) {
                result = i;
                break;
            }
    });
    return result;
}
} // namespace acv
