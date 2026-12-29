#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace acv
{
// Windows archive names are ASCII, case-insensitive, and cannot use ADS, device
// names, trailing-dot aliases, or data/runtime paths, even below an allowed tree.
inline bool update_archive_path_allowed(const std::string &raw)
{
    if (raw.empty() || raw.size() > 240 || raw.front() == '/' || raw.front() == '\\')
        return false;
    std::string s = raw;
    for (char &c : s)
    {
        if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126 || c == '\\' ||
            c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return false;
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    if (s.find("//") != std::string::npos)
        return false;
    const bool directory = s.back() == '/';
    if (directory)
        s.pop_back();
    size_t off = 0;
    while (off < s.size())
    {
        size_t end = s.find('/', off);
        if (end == std::string::npos)
            end = s.size();
        const std::string part = s.substr(off, end - off);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ')
            return false;
        const std::string base = part.substr(0, part.find('.'));
        if (base == "con" || base == "prn" || base == "aux" || base == "nul" ||
            (base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) && base[3] >= '0' &&
             base[3] <= '9'))
            return false;
        for (const char *denied :
             {"overedv_game.dll", "overedv_game.so", "overedvd_game.dll", "overedvd_game.so",
              "build_manifest.json", "gamedata", "world_backups", "portable.txt",
              "acv_launcher.ini", "rpcn_account.ini", "overedv.log", "overedv.prev.log"})
            if (part == denied)
                return false;
        if (off == 0) {
            for (const char *top_denied : {"acvd", "work", "tools", "shader_cache"})
                if (part == top_denied)
                    return false;
        }
        off = end + 1;
    }
    if (s.empty() || s.find("//") != std::string::npos)
        return false;
    const size_t slash = s.find('/');
    const std::string top = s.substr(0, slash);
    for (const char *tree : {"bin", "scripts", "port", "ps3recomp", "licenses"})
        if (top == tree)
            return slash != std::string::npos || directory;
    if (directory || slash != std::string::npos)
        return false;
    return top == "overedv.exe" || top == "sdl2.dll" || top == "readme.txt" || top == "license" ||
           top == "third_party_notices.md";
}

// Validate both central and local names before extraction. Reject links,
// alternate Unicode-path extras, multidisk/ZIP64/encrypted archives and aliases.
// Bounds keep a signed but malformed release from consuming unbounded resources.
inline bool update_archive_preflight_path(const std::filesystem::path &zip_path)
{
    std::ifstream in(zip_path, std::ios::binary | std::ios::ate);
    if (!in)
        return false;
    const auto size = in.tellg();
    if (size < 22 || size > 256 * 1024 * 1024)
        return false;
    std::vector<uint8_t> b(static_cast<size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char *>(b.data()), size))
        return false;
    auto u16 = [&](size_t p) -> uint32_t { return uint32_t(b[p]) | (uint32_t(b[p + 1]) << 8); };
    auto u32 = [&](size_t p) -> uint32_t { return u16(p) | (u16(p + 2) << 16); };
    size_t e = b.size() - 22;
    const size_t min = e > 65535 ? e - 65535 : 0;
    while (u32(e) != 0x06054b50u)
    {
        if (e == min)
            return false;
        --e;
    }
    if (e + 22 + u16(e + 20) != b.size() || u16(e + 4) || u16(e + 6) || u16(e + 8) != u16(e + 10))
        return false;
    const size_t count = u16(e + 10), end = u32(e + 16) + uint64_t(u32(e + 12));
    size_t p = u32(e + 16);
    if (!count || count > 20000 || end != e || p > end)
        return false;
    std::set<std::string> seen;
    uint64_t expanded = 0;
    auto safe_extra = [&](size_t pos, size_t length)
    {
        const size_t stop = pos + length;
        while (pos < stop)
        {
            if (stop - pos < 4)
                return false;
            const auto type = u16(pos), n = u16(pos + 2);
            pos += 4;
            if (n > stop - pos || (type != 0x5455 && type != 0x7875 && type != 0x000a))
                return false;
            pos += n;
        }
        return pos == stop;
    };
    for (size_t i = 0; i < count; ++i)
    {
        if (p + 46 > end || u32(p) != 0x02014b50u)
            return false;
        const auto flags = u16(p + 8), method = u16(p + 10), n = u16(p + 28), extra = u16(p + 30),
                   comment = u16(p + 32);
        if (p + 46 + n + extra + comment > end || !n || u16(p + 34) || (flags & ~0x80Eu) ||
            (method != 0 && method != 8))
            return false;
        const uint32_t attr = u32(p + 38), mode = (attr >> 16) & 0170000u;
        if ((attr & 0x400u) || (mode && mode != 0100000u && mode != 0040000u))
            return false;
        std::string name(reinterpret_cast<const char *>(b.data() + p + 46), n);
        if (!update_archive_path_allowed(name) || !safe_extra(p + 46 + n, extra))
            return false;
        std::string key = name;
        for (char &c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        if (!seen.insert(key).second)
            return false;
        expanded += u32(p + 24);
        if (expanded > 512ull * 1024 * 1024)
            return false;
        const size_t local = u32(p + 42);
        if (local + 30 > u32(e + 16) || u32(local) != 0x04034b50u || u16(local + 6) != flags ||
            u16(local + 8) != method)
            return false;
        const size_t ln = u16(local + 26), le = u16(local + 28);
        if (ln != n || local + 30 + ln + le > u32(e + 16) ||
            std::string(reinterpret_cast<const char *>(b.data() + local + 30), ln) != name ||
            !safe_extra(local + 30 + ln, le))
            return false;
        if (uint64_t(local) + 30 + ln + le + u32(p + 20) > u32(e + 16))
            return false;
        p += 46 + n + extra + comment;
    }
    return p == end && seen.contains("overedv.exe");
}

inline bool update_archive_preflight(const std::string &filename)
{
    return update_archive_preflight_path(
        std::filesystem::path(std::u8string(filename.begin(), filename.end())));
}

namespace detail_zip
{
inline uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

struct Huff15
{
    std::vector<uint16_t> lut;
    bool build(const uint8_t *lens, size_t count)
    {
        lut.assign(1u << 15, 0u);
        std::array<int, 16> bl_count{};
        for (size_t i = 0; i < count; ++i)
        {
            if (lens[i] > 15u)
                return false;
            if (lens[i])
                ++bl_count[lens[i]];
        }
        int left = 1;
        for (int bits = 1; bits <= 15; ++bits)
        {
            left <<= 1;
            left -= bl_count[bits];
            if (left < 0)
                return false;
        }
        std::array<uint32_t, 16> next_code{};
        uint32_t code = 0;
        for (int bits = 1; bits <= 15; ++bits)
        {
            code = (code + static_cast<uint32_t>(bl_count[bits - 1])) << 1;
            next_code[bits] = code;
        }
        for (size_t sym = 0; sym < count; ++sym)
        {
            const uint8_t L = lens[sym];
            if (!L)
                continue;
            uint32_t c = next_code[L]++;
            uint32_t rev = 0;
            for (uint8_t b = 0; b < L; ++b)
            {
                rev = (rev << 1) | (c & 1u);
                c >>= 1;
            }
            const uint16_t packed = static_cast<uint16_t>((uint32_t(L) << 9) | uint32_t(sym));
            for (uint32_t idx = rev; idx < (1u << 15); idx += (1u << L))
                lut[idx] = packed;
        }
        return true;
    }
};

inline bool inflate_raw(const uint8_t *src, size_t src_len, size_t expected_out, std::vector<uint8_t> &out)
{
    out.clear();
    out.reserve(expected_out);
    size_t pos = 0;
    uint64_t bitbuf = 0;
    int bitcnt = 0;
    auto fill = [&](int need) {
        while (bitcnt < need && pos < src_len)
        {
            bitbuf |= uint64_t(src[pos++]) << bitcnt;
            bitcnt += 8;
        }
    };
    auto read_bits = [&](int n, uint32_t &v) -> bool {
        if (n == 0)
        {
            v = 0;
            return true;
        }
        fill(n);
        if (bitcnt < n)
            return false;
        v = static_cast<uint32_t>(bitbuf & ((1ull << n) - 1ull));
        bitbuf >>= n;
        bitcnt -= n;
        return true;
    };
    auto decode_sym = [&](const Huff15 &h, uint32_t &sym) -> bool {
        fill(15);
        const uint16_t e = h.lut[static_cast<size_t>(bitbuf & 0x7FFFu)];
        const int L = static_cast<int>(e >> 9);
        if (!L || bitcnt < L)
            return false;
        sym = e & 0x1FFu;
        bitbuf >>= L;
        bitcnt -= L;
        return true;
    };

    static constexpr uint16_t len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr uint8_t cl_order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    uint32_t bfinal = 0;
    do
    {
        uint32_t btype = 0;
        if (!read_bits(1, bfinal) || !read_bits(2, btype) || btype == 3u)
            return false;
        if (btype == 0u)
        {
            const int drop = bitcnt & 7;
            bitbuf >>= drop;
            bitcnt -= drop;
            uint32_t len = 0, nlen = 0;
            if (!read_bits(16, len) || !read_bits(16, nlen) || ((len ^ nlen) & 0xFFFFu) != 0xFFFFu)
                return false;
            while (bitcnt >= 8 && len > 0)
            {
                if (out.size() >= expected_out)
                    return false;
                out.push_back(static_cast<uint8_t>(bitbuf & 0xFFu));
                bitbuf >>= 8;
                bitcnt -= 8;
                --len;
            }
            if (bitcnt != 0 || len > src_len - pos || out.size() + len > expected_out)
                return false;
            out.insert(out.end(), src + pos, src + pos + len);
            pos += len;
            continue;
        }

        Huff15 lit_h, dist_h;
        if (btype == 1u)
        {
            std::array<uint8_t, 288> ll{};
            std::fill(ll.begin(), ll.begin() + 144, 8u);
            std::fill(ll.begin() + 144, ll.begin() + 256, 9u);
            std::fill(ll.begin() + 256, ll.begin() + 280, 7u);
            std::fill(ll.begin() + 280, ll.end(), 8u);
            std::array<uint8_t, 32> dl{};
            dl.fill(5u);
            if (!lit_h.build(ll.data(), ll.size()) || !dist_h.build(dl.data(), dl.size()))
                return false;
        }
        else
        {
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            if (!read_bits(5, hlit) || !read_bits(5, hdist) || !read_bits(4, hclen))
                return false;
            hlit += 257u;
            hdist += 1u;
            hclen += 4u;
            if (hlit > 286u || hdist > 32u)
                return false;
            std::array<uint8_t, 19> cl_lens{};
            for (uint32_t i = 0; i < hclen; ++i)
            {
                uint32_t v = 0;
                if (!read_bits(3, v))
                    return false;
                cl_lens[cl_order[i]] = static_cast<uint8_t>(v);
            }
            Huff15 cl_h;
            if (!cl_h.build(cl_lens.data(), cl_lens.size()))
                return false;
            std::vector<uint8_t> lens(hlit + hdist, 0u);
            for (size_t i = 0; i < lens.size();)
            {
                uint32_t sym = 0, rep = 0;
                if (!decode_sym(cl_h, sym))
                    return false;
                if (sym <= 15u)
                {
                    lens[i++] = static_cast<uint8_t>(sym);
                }
                else if (sym == 16u)
                {
                    if (i == 0 || !read_bits(2, rep))
                        return false;
                    rep += 3u;
                    if (i + rep > lens.size())
                        return false;
                    const uint8_t prev = lens[i - 1];
                    for (uint32_t k = 0; k < rep; ++k)
                        lens[i++] = prev;
                }
                else if (sym == 17u || sym == 18u)
                {
                    if (!read_bits(sym == 17u ? 3 : 7, rep))
                        return false;
                    rep += (sym == 17u ? 3u : 11u);
                    if (i + rep > lens.size())
                        return false;
                    for (uint32_t k = 0; k < rep; ++k)
                        lens[i++] = 0u;
                }
                else
                {
                    return false;
                }
            }
            if (!lens[256] || !lit_h.build(lens.data(), hlit) || !dist_h.build(lens.data() + hlit, hdist))
                return false;
        }

        for (;;)
        {
            uint32_t sym = 0;
            if (!decode_sym(lit_h, sym))
                return false;
            if (sym < 256u)
            {
                if (out.size() >= expected_out)
                    return false;
                out.push_back(static_cast<uint8_t>(sym));
            }
            else if (sym == 256u)
            {
                break;
            }
            else
            {
                const uint32_t li = sym - 257u;
                if (li >= 29u)
                    return false;
                uint32_t eb = 0, dsym = 0, deb = 0;
                if (!read_bits(len_extra[li], eb) || !decode_sym(dist_h, dsym) || dsym >= 30u ||
                    !read_bits(dist_extra[dsym], deb))
                    return false;
                const size_t match_len = size_t(len_base[li]) + eb;
                const size_t match_dist = size_t(dist_base[dsym]) + deb;
                if (match_dist == 0 || match_dist > out.size() || out.size() + match_len > expected_out)
                    return false;
                for (size_t k = 0; k < match_len; ++k)
                    out.push_back(out[out.size() - match_dist]);
            }
        }
    } while (!bfinal);

    return out.size() == expected_out;
}
} // namespace detail_zip

// Self-contained preflight + allowlist + CRC-32 verified ZIP extractor (STORE & DEFLATE).
// Zero external shell/tar/PowerShell dependencies; refuses symlinks anywhere below dest_dir.
inline bool update_archive_extract_verified(const std::filesystem::path &zip_path,
                                            const std::filesystem::path &dest_dir,
                                            std::string *err = nullptr)
{
    namespace fs = std::filesystem;
    auto fail = [&](const char *msg) {
        if (err)
            *err = msg;
        return false;
    };
    if (!update_archive_preflight_path(zip_path))
        return fail("Update ZIP failed archive preflight checks");

    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(zip_path, ec)) || ec)
        return fail("Update ZIP is a symbolic link or unreadable");
    fs::create_directories(dest_dir, ec);
    if (ec || fs::is_symlink(fs::symlink_status(dest_dir, ec)))
        return fail("Cannot prepare extraction directory");

    std::vector<uint8_t> b;
    {
        std::ifstream in(zip_path, std::ios::binary | std::ios::ate);
        if (!in)
            return fail("Cannot open update ZIP");
        const auto size = in.tellg();
        if (size < 22 || size > 256 * 1024 * 1024)
            return fail("Update ZIP size out of bounds");
        b.resize(static_cast<size_t>(size));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char *>(b.data()), size))
            return fail("Cannot read update ZIP");
    }

    auto u16 = [&](size_t p) -> uint32_t { return uint32_t(b[p]) | (uint32_t(b[p + 1]) << 8); };
    auto u32 = [&](size_t p) -> uint32_t { return u16(p) | (u16(p + 2) << 16); };
    size_t e = b.size() - 22;
    while (u32(e) != 0x06054b50u)
        --e;
    const size_t count = u16(e + 10);
    size_t p = u32(e + 16);
    std::vector<uint8_t> decoded;

    for (size_t i = 0; i < count; ++i)
    {
        const uint32_t method = u16(p + 10);
        const uint32_t exp_crc = u32(p + 16);
        const size_t comp_sz = u32(p + 20);
        const size_t uncomp_sz = u32(p + 24);
        const size_t n = u16(p + 28), extra = u16(p + 30), comment = u16(p + 32);
        const size_t local = u32(p + 42);
        const size_t ln = u16(local + 26), le = u16(local + 28);
        const size_t data_off = local + 30 + ln + le;
        const std::string name(reinterpret_cast<const char *>(b.data() + p + 46), n);
        p += 46 + n + extra + comment;

        if (!update_archive_path_allowed(name))
            return fail("Disallowed path in update ZIP");
        if (name.back() == '/')
        {
            std::string dir_rel = name.substr(0, name.size() - 1);
            const fs::path out_d = dest_dir / fs::path(std::u8string(dir_rel.begin(), dir_rel.end()));
            fs::create_directories(out_d, ec);
            if (ec || fs::is_symlink(fs::symlink_status(out_d, ec)))
                return fail("Unsafe directory in extraction tree");
            continue;
        }

        const uint8_t *raw_ptr = b.data() + data_off;
        const uint8_t *out_ptr = nullptr;
        if (method == 0u)
        {
            if (comp_sz != uncomp_sz)
                return fail("Corrupt STORED entry size in update ZIP");
            out_ptr = raw_ptr;
        }
        else if (method == 8u)
        {
            if (!detail_zip::inflate_raw(raw_ptr, comp_sz, uncomp_sz, decoded))
                return fail("Corrupt DEFLATE stream in update ZIP");
            out_ptr = decoded.data();
        }
        else
        {
            return fail("Unsupported compression method in update ZIP");
        }

        if (detail_zip::crc32_ieee(out_ptr, uncomp_sz) != exp_crc)
            return fail("CRC-32 mismatch in update ZIP entry");

        const fs::path rel_p(std::u8string(name.begin(), name.end()));
        const fs::path dst = dest_dir / rel_p;
        fs::create_directories(dst.parent_path(), ec);
        if (ec)
            return fail("Cannot create parent directory during extraction");
        fs::path walk = dest_dir;
        for (const auto &part : rel_p.parent_path())
        {
            if (part.empty() || part == ".")
                continue;
            walk /= part;
            if (fs::is_symlink(fs::symlink_status(walk, ec)) || ec)
                return fail("Symlink detected inside extraction tree");
        }
        if (fs::exists(fs::symlink_status(dst, ec)))
            return fail("Duplicate extracted destination path");

        std::ofstream out(dst, std::ios::binary | std::ios::trunc);
        if (!out)
            return fail("Cannot write extracted file");
        if (uncomp_sz > 0)
            out.write(reinterpret_cast<const char *>(out_ptr), static_cast<std::streamsize>(uncomp_sz));
        out.flush();
        if (!out)
            return fail("Short write while extracting update file");
    }
    return true;
}
} // namespace acv
