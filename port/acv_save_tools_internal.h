#pragma once
// Private, dependency-free primitives shared by the save tools. No launcher
// state.
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
namespace acv::save_detail {
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
inline void require(bool b, const std::string &msg) {
    if (!b)
        throw std::runtime_error(msg);
}
inline uint16_t be16(const uint8_t *p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
inline uint32_t be32(const uint8_t *p) { return (uint32_t(be16(p)) << 16) | be16(p + 2); }
inline uint64_t be64(const uint8_t *p) { return (uint64_t(be32(p)) << 32) | be32(p + 4); }
inline void put_be(uint8_t *p, uint64_t v, size_t n) {
    while (n) {
        p[--n] = uint8_t(v);
        v >>= 8;
    }
}
inline uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }
inline uint32_t le32(const uint8_t *p) { return uint32_t(le16(p)) | (uint32_t(le16(p + 2)) << 16); }
inline void append_le(Bytes &b, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        b.push_back(uint8_t(v));
        v >>= 8;
    }
}
inline uint32_t crc32(std::span<const uint8_t> b, uint32_t crc = 0) {
    crc = ~crc;
    for (uint8_t v : b) {
        crc ^= v;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
inline std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return s;
}
// ASCII-only portable names avoid differing Unicode normalization/case rules.
inline bool safe_path(const std::string &s) {
    if (s.empty() || s.size() > 240 || s.back() == '/')
        return false;
    for (unsigned char c : s)
        if (c < 32 || c > 126 || std::string("\\:*?\"<>|").find(char(c)) != std::string::npos)
            return false;
    size_t off = 0;
    while (off < s.size()) {
        size_t end = s.find('/', off);
        if (end == std::string::npos)
            end = s.size();
        auto p = lower(s.substr(off, end - off));
        if (p.empty() || p == "." || p == ".." || p.back() == '.' || p.back() == ' ')
            return false;
        auto base = p.substr(0, p.find('.'));
        if (!base.empty() && base.back() == ' ')
            return false;
        if (base == "con" || base == "prn" || base == "aux" || base == "nul" ||
            (base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) &&
             base[3] >= '1' && base[3] <= '9'))
            return false;
        off = end + 1;
    }
    return true;
}
inline std::string unique_suffix() {
    static std::atomic<uint64_t> seq{0};
    return std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) +
           "." + std::to_string(seq.fetch_add(1));
}
inline std::string path_u8(const fs::path &p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}
inline void check_ancestors(const fs::path &p) {
    fs::path abs = fs::absolute(p).lexically_normal();
    fs::path walk = abs.root_path();
    if (!walk.empty()) {
        auto st = fs::symlink_status(walk);
        if (!(fs::is_directory(st) && !fs::is_symlink(st))) {
            require(false, "Unsafe directory: " + path_u8(walk));
        }
    }
    for (const auto &part : abs.relative_path()) {
        if (part.empty() || part == ".")
            continue;
        walk /= part;
        auto st = fs::symlink_status(walk);
        if (!(fs::is_directory(st) && !fs::is_symlink(st))) {
            require(false, "Unsafe directory: " + path_u8(walk));
        }
#ifdef _WIN32
        DWORD attr = GetFileAttributesW(walk.c_str());
        require(attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_REPARSE_POINT),
                "Reparse directory");
#endif
    }
}
#ifndef _WIN32
struct Fd {
    int n;
    explicit Fd(int v) : n(v) {}
    ~Fd() {
        if (n >= 0)
            close(n);
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
};
inline int open_dir(const fs::path &path) {
    Fd fd(open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    require(fd.n >= 0, "Cannot open filesystem root");
    for (const auto &part : fs::absolute(path).lexically_normal().relative_path()) {
        if (part.empty() || part == ".")
            continue;
        int next = openat(fd.n, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        require(next >= 0, "Cannot open directory without following links");
        close(fd.n);
        fd.n = next;
    }
    int result = fd.n;
    fd.n = -1;
    return result;
}
#endif
inline Bytes read_file(const fs::path &p, uint64_t limit) {
#ifndef _WIN32
    Fd parent(open_dir(p.parent_path().empty() ? fs::path(".") : p.parent_path()));
    Fd fd(openat(parent.n, p.filename().c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (fd.n < 0)
        require(false, "Cannot read file: " + path_u8(p));
    struct stat st{};
    require(fstat(fd.n, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
                uint64_t(st.st_size) <= limit,
            "Invalid file type or size");
    Bytes b(static_cast<size_t>(st.st_size));
    size_t at = 0;
    while (at < b.size()) {
        ssize_t n = read(fd.n, b.data() + at, b.size() - at);
        if (n < 0 && errno == EINTR)
            continue;
        require(n > 0, "Short file read");
        at += size_t(n);
    }
    uint8_t tail = 0;
    require(read(fd.n, &tail, 1) == 0, "File changed during read");
    return b;
#else
    check_ancestors(p.parent_path().empty() ? fs::path(".") : p.parent_path());
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(h != INVALID_HANDLE_VALUE, "Cannot open file");
    struct Guard {
        HANDLE h;
        ~Guard() { CloseHandle(h); }
    } guard{h};
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER n{};
    require(
        GetFileInformationByHandle(h, &info) &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
            GetFileSizeEx(h, &n) && n.QuadPart >= 0 && uint64_t(n.QuadPart) <= limit,
        "Invalid file type or size");
    Bytes b(static_cast<size_t>(n.QuadPart));
    size_t at = 0;
    while (at < b.size()) {
        DWORD got = 0;
        DWORD ask = static_cast<DWORD>(std::min<size_t>(b.size() - at, 1u << 20));
        require(ReadFile(h, b.data() + at, ask, &got, nullptr) && got > 0, "Short file read");
        at += got;
    }
    return b;
#endif
}
inline void write_exclusive(const fs::path &p, std::span<const uint8_t> b) {
#ifndef _WIN32
    Fd parent(open_dir(p.parent_path().empty() ? fs::path(".") : p.parent_path()));
    Fd fd(openat(parent.n, p.filename().c_str(),
                 O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (fd.n < 0)
        require(false, "Cannot exclusively create file: " + path_u8(p));
    struct Cleanup {
        int parent;
        fs::path name;
        bool keep = false;
        ~Cleanup() {
            if (!keep)
                unlinkat(parent, name.c_str(), 0);
        }
    } cleanup{parent.n, p.filename()};
    size_t at = 0;
    while (at < b.size()) {
        ssize_t n = write(fd.n, b.data() + at, b.size() - at);
        if (n < 0 && errno == EINTR)
            continue;
        require(n > 0, "Short file write");
        at += size_t(n);
    }
    require(fsync(fd.n) == 0, "Cannot flush file");
    cleanup.keep = true;
#else
    check_ancestors(p.parent_path().empty() ? fs::path(".") : p.parent_path());
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(h != INVALID_HANDLE_VALUE, "Cannot exclusively create file");
    struct Guard {
        HANDLE h;
        bool keep = false;
        ~Guard() {
            if (!keep) {
                FILE_DISPOSITION_INFO disposition{};
                disposition.DeleteFile = TRUE;
                SetFileInformationByHandle(h, FileDispositionInfo, &disposition,
                                           sizeof(disposition));
            }
            CloseHandle(h);
        }
    } guard{h};
    size_t at = 0;
    while (at < b.size()) {
        DWORD got = 0;
        DWORD ask = static_cast<DWORD>(std::min<size_t>(b.size() - at, 1u << 20));
        require(WriteFile(h, b.data() + at, ask, &got, nullptr) && got > 0, "Short file write");
        at += got;
    }
    require(FlushFileBuffers(h) != 0, "Cannot flush file");
    guard.keep = true;
#endif
}
inline void atomic_write(const fs::path &p, std::span<const uint8_t> b) {
    fs::path tmp = p;
    tmp += "." + unique_suffix() + ".tmp";
    bool created = false;
    try {
        write_exclusive(tmp, b);
        created = true;
        auto st = fs::symlink_status(p);
        require(!fs::exists(st) || fs::is_regular_file(st), "Unsafe destination");
#ifdef _WIN32
        require(MoveFileExW(tmp.c_str(), p.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0,
                "Cannot publish file");
#else
        fs::rename(tmp, p);
#endif
    } catch (...) {
        std::error_code ec;
        if (created)
            fs::remove(tmp, ec);
        throw;
    }
}
inline bool utf16_name(const uint8_t *p, size_t units) {
    for (size_t i = 0; i < units; ++i) {
        uint16_t v = be16(p + 2 * i);
        if (!v)
            return true;
        if (v >= 0xd800 && v <= 0xdbff) {
            if (++i >= units)
                return false;
            v = be16(p + 2 * i);
            if (v < 0xdc00 || v > 0xdfff)
                return false;
        } else if (v >= 0xdc00 && v <= 0xdfff)
            return false;
    }
    return false;
}
// Same structural bounds as verify_gprog_bytes, kept independent of launcher
// linkage. Supports both Armored Core: Verdict Day (BLUS31194, 0x16B38) and
// Armored Core V (BLUS30516, 0x38510).
inline void check_acvd_gprog_bytes(const Bytes &b) {
    require(b.size() == 0x16B38u, "Invalid Verdict Day GPROG size");
    bool any_nonzero = false;
    for (uint8_t c : b) {
        if (c != 0u) {
            any_nonzero = true;
            break;
        }
    }
    require(any_nonzero, "Empty Verdict Day GPROG.DAT");
    require(b[0x0003u] <= 2u, "Invalid Verdict Day save mode");
    require(be32(b.data() + 0x0014u) <= 999999999u && be32(b.data() + 0x0018u) <= 999999999u,
            "Invalid Verdict Day money");
    require(be32(b.data() + 0x0950u) <= 3000u && be32(b.data() + 0xC4ECu) <= 3000u,
            "Invalid Verdict Day inventory count");
    require(be32(b.data() + 0x122B0u) <= 2048u && be32(b.data() + 0x142B4u) <= 32u &&
                be32(b.data() + 0x142B8u) <= 2048u,
            "Invalid Verdict Day unlock counts");
}
inline void check_acvd_design_bytes(const Bytes &b) {
    require(b.size() == 0xA698u, "Invalid Verdict Day DESIGN.DAT size");
    require(utf16_name(b.data() + 0x0008u, 48) && utf16_name(b.data() + 0x0068u, 48),
            "Invalid Verdict Day AC UTF-16BE names");
    require(be64(b.data() + 0x00C8u) < 0x0400000000000000ULL,
            "Invalid Verdict Day DESIGN.DAT timestamp");
}
inline void check_acvd_unac_chips_bytes(std::span<const uint8_t> b) {
    require(b.size() == 0x2C58u, "Invalid Verdict Day UNAC AI chip block size");
    bool any_nonzero = false;
    for (uint8_t c : b) {
        if (c != 0u) {
            any_nonzero = true;
            break;
        }
    }
    require(any_nonzero, "Empty Verdict Day UNAC AI chip block");
    require(be32(b.data()) <= 0xFFFFu, "Invalid Verdict Day UNAC AI header");
    require(utf16_name(b.data() + 0x0010u, 32),
            "Invalid Verdict Day UNAC AI chip-set UTF-16BE name");
}
inline void check_acvd_unac_bytes(const Bytes &b) {
    require(b.size() == 0xD338u, "Invalid Verdict Day UNAC (AI00x.DAT) size");
    bool any_nonzero = false;
    for (uint8_t c : b) {
        if (c != 0u) {
            any_nonzero = true;
            break;
        }
    }
    require(any_nonzero, "Empty Verdict Day UNAC file");
    require(utf16_name(b.data() + 0x0018u, 24),
            "Invalid Verdict Day UNAC category UTF-16BE string");
    require(utf16_name(b.data() + 0x0050u, 48) && utf16_name(b.data() + 0x00B0u, 48),
            "Invalid Verdict Day UNAC AC/pilot UTF-16BE names");
    require(be64(b.data() + 0x0110u) < 0x0400000000000000ULL,
            "Invalid Verdict Day UNAC timestamp");
    require(be32(b.data() + 0xA6E0u) <= 0xFFFFu,
            "Invalid Verdict Day UNAC AI header");
    require(utf16_name(b.data() + 0xA6F0u, 32),
            "Invalid Verdict Day UNAC AI chip-set UTF-16BE name");
}
inline void check_gprog_bytes(const Bytes &b) {
    if (b.size() == 0x16B38u) {
        check_acvd_gprog_bytes(b);
        return;
    }
    require(b.size() == 0x38510u, "Invalid GPROG size");
    require(std::memcmp(b.data() + 0x7500, "WORG", 4) == 0 && be32(b.data() + 0x7504) == 0x9000 &&
                be32(b.data() + 0x7508) <= 999,
            "Invalid WORG");
    require(be32(b.data() + 0x3410) <= 2048 && be32(b.data() + 0x5414) <= 32 &&
                be32(b.data() + 0x5418) <= 2048,
            "Invalid unlock counts");
    uint32_t count = be32(b.data() + 0x27778), cap = be32(b.data() + 0x2d54c);
    require(count <= 1500 && (!cap || count <= cap), "Invalid inventory count");
    require(utf16_name(b.data() + 0x27728, 32) && utf16_name(b.data() + 0x1d04c, 32),
            "Invalid pilot strings");
    float pt = std::bit_cast<float>(be32(b.data() + 0x27770));
    require(std::isfinite(pt) && pt >= 0 && be32(b.data() + 0x27768) <= 999999999 &&
                be32(b.data() + 0x383ac) <= 999,
            "Invalid player statistics");
}
inline std::string sha256(std::span<const uint8_t> data) {
    constexpr std::array<uint32_t, 64> k = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    std::array<uint32_t, 8> h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t blocks = (data.size() + 9 + 63) / 64;
    for (size_t block = 0; block < blocks; ++block) {
        std::array<uint8_t, 64> bytes{};
        for (size_t j = 0; j < 64; ++j) {
            size_t pos = block * 64 + j;
            if (pos < data.size())
                bytes[j] = data[pos];
            else if (pos == data.size())
                bytes[j] = 0x80;
        }
        if (block + 1 == blocks)
            put_be(bytes.data() + 56, uint64_t(data.size()) * 8, 8);
        std::array<uint32_t, 64> w{};
        for (size_t i = 0; i < 16; ++i)
            w[i] = be32(bytes.data() + 4 * i);
        for (size_t i = 16; i < 64; ++i) {
            auto a = w[i - 15], b = w[i - 2];
            w[i] = w[i - 16] + (std::rotr(a, 7) ^ std::rotr(a, 18) ^ (a >> 3)) + w[i - 7] +
                   (std::rotr(b, 17) ^ std::rotr(b, 19) ^ (b >> 10));
        }
        auto v = h;
        for (size_t i = 0; i < 64; ++i) {
            uint32_t t = v[7] + (std::rotr(v[4], 6) ^ std::rotr(v[4], 11) ^ std::rotr(v[4], 25)) +
                         ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
            uint32_t u = (std::rotr(v[0], 2) ^ std::rotr(v[0], 13) ^ std::rotr(v[0], 22)) +
                         ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            for (size_t j = 7; j > 0; --j)
                v[j] = v[j - 1];
            v[4] += t;
            v[0] = t + u;
        }
        for (size_t i = 0; i < 8; ++i)
            h[i] += v[i];
    }
    std::string out;
    constexpr char hex[] = "0123456789abcdef";
    for (auto v : h)
        for (int s = 28; s >= 0; s -= 4)
            out += hex[(v >> s) & 15];
    return out;
}
template <class F> bool attempt(std::string *err, F &&f) {
    if (err)
        err->clear();
    try {
        f();
        return true;
    } catch (const std::exception &e) {
        if (err)
            *err = e.what();
        return false;
    }
}
} // namespace acv::save_detail

namespace acv {
// Header-only structural validator: no dependency on launcher/config linkage.
// Matches verify_gprog_bytes bounds; additionally accepts well-formed UTF-16 pairs.
inline std::string validate_gprog_bytes(const std::vector<uint8_t> &bytes) {
    try {
        save_detail::check_gprog_bytes(bytes);
        return {};
    } catch (const std::exception &e) {
        return e.what();
    }
}
} // namespace acv
namespace acv::save_detail {
inline void require_valid_gprog(const Bytes &bytes) {
    const std::string error = acv::validate_gprog_bytes(bytes);
    require(error.empty(), error);
}
// Backup import validator: accepts structurally valid Verdict Day (BLUS31194,
// 92984-byte GPROG.DAT) and Armored Core V (BLUS30516, 230672-byte GPROG.DAT).
inline void require_valid_backup_gprog(const Bytes &bytes) {
    require_valid_gprog(bytes);
}
} // namespace acv::save_detail
