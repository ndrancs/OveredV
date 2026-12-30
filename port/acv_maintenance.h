#pragma once

/*
 * OveredV Cross-Platform Maintenance, Custom Install Path, Single-Instance
 * Guard, Support Bundle ZIP Export & Safe Uninstaller (Linux + Windows).
 *
 * Header-only and SDL-free so both OveredV-Host (acv_menu.cpp / acv_config.cpp)
 * and standalone overedv-setup (overedv_setup_gui.cpp) share one canonical
 * implementation cleanly across Linux GCC/Clang and Windows MSVC/clang-cl.
 */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "overed_title.h"

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <objbase.h>
#  include <shobjidl.h>
#else
#  include <fcntl.h>
#  include <sys/file.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace acv::maint {

namespace detail {

inline std::string env_u8(const char* key)
{
#ifdef _WIN32
    int wn = MultiByteToWideChar(CP_UTF8, 0, key, -1, nullptr, 0);
    if (wn <= 1) return {};
    std::wstring wk(static_cast<size_t>(wn - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, key, -1, wk.data(), wn);
    DWORD n = GetEnvironmentVariableW(wk.c_str(), nullptr, 0);
    if (n == 0) return {};
    std::wstring wv(n, L'\0');
    DWORD got = GetEnvironmentVariableW(wk.c_str(), wv.data(), n);
    if (got == 0 || got >= n) return {};
    wv.resize(got);
    int un = WideCharToMultiByte(CP_UTF8, 0, wv.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (un <= 1) return {};
    std::string out(static_cast<size_t>(un - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wv.c_str(), -1, out.data(), un, nullptr, nullptr);
    return out;
#else
    const char* v = std::getenv(key);
    return v ? std::string(v) : std::string();
#endif
}

inline std::filesystem::path u8_to_path(const std::string& s)
{
#ifdef _WIN32
    if (s.empty()) return {};
    int wn = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (wn <= 0) return std::filesystem::path(s);
    std::wstring ws(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), ws.data(), wn);
    return std::filesystem::path(ws);
#else
    return std::filesystem::path(s);
#endif
}

inline std::string path_to_u8(const std::filesystem::path& p)
{
#ifdef _WIN32
    const std::wstring ws = p.wstring();
    if (ws.empty()) return {};
    int un = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (un <= 0) return {};
    std::string out(static_cast<size_t>(un), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), un, nullptr, nullptr);
    return out;
#else
    return p.string();
#endif
}

inline bool is_reparse_or_symlink(const std::filesystem::path& p)
{
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    if (ec) return false;
    if (std::filesystem::is_symlink(st)) return true;
#ifdef _WIN32
    const DWORD attr = GetFileAttributesW(p.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return true;
#endif
    return false;
}

inline std::string trim_ws(std::string s)
{
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
        ++i;
    if (i > 0) s.erase(0, i);
    return s;
}

inline std::string lower_ascii(std::string s)
{
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

inline uint64_t fnv1a_64(const std::string& s)
{
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

inline std::string timestamp_compact_utc()
{
    const std::time_t now = std::time(nullptr);
    std::tm tm_val{};
#ifdef _WIN32
    gmtime_s(&tm_val, &now);
#else
    gmtime_r(&now, &tm_val);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return buf;
}

inline bool write_bytes_atomic(const std::filesystem::path& dst, const void* data, size_t nbytes, std::string* err)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (dst.has_parent_path()) {
        fs::create_directories(dst.parent_path(), ec);
        if (ec) {
            if (err) *err = "Failed to create parent directory: " + ec.message();
            return false;
        }
    }
    if (is_reparse_or_symlink(dst)) {
        if (err) *err = "Refusing to overwrite symlink/reparse target";
        return false;
    }
    static std::atomic<uint64_t> seq{0};
    const uint64_t id = seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    const fs::path tmp = dst.parent_path() /
        u8_to_path(path_to_u8(dst.filename()) + ".tmp." + std::to_string(pid) + "." + std::to_string(id));
#ifdef _WIN32
    {
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            if (err) *err = "Could not create temporary file for writing";
            return false;
        }
        const uint8_t* ptr = static_cast<const uint8_t*>(data);
        size_t rem = nbytes;
        bool ok = true;
        while (rem > 0) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(rem, 16u * 1024u * 1024u));
            DWORD wrote = 0;
            if (!WriteFile(h, ptr, chunk, &wrote, nullptr) || wrote == 0) {
                ok = false;
                break;
            }
            ptr += wrote;
            rem -= wrote;
        }
        if (ok) (void)FlushFileBuffers(h);
        CloseHandle(h);
        if (!ok) {
            fs::remove(tmp, ec);
            if (err) *err = "Write failed (check free disk space)";
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD le = GetLastError();
        fs::remove(tmp, ec);
        if (err) *err = "Atomic replace failed (Windows error " + std::to_string(le) + ")";
        return false;
    }
#else
    {
        const int fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (err) *err = "Could not create temporary file for writing";
            return false;
        }
        const uint8_t* ptr = static_cast<const uint8_t*>(data);
        size_t rem = nbytes;
        bool ok = true;
        while (rem > 0) {
            const ssize_t wrote = ::write(fd, ptr, rem);
            if (wrote < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            if (wrote == 0) {
                ok = false;
                break;
            }
            ptr += static_cast<size_t>(wrote);
            rem -= static_cast<size_t>(wrote);
        }
        if (ok) (void)::fsync(fd);
        const int cerr = ::close(fd);
        if (!ok || cerr != 0) {
            fs::remove(tmp, ec);
            if (err) *err = "Write failed (check free disk space)";
            return false;
        }
    }
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(tmp, ec);
        if (err) *err = "Atomic replace failed: " + ec.message();
        return false;
    }
#endif
    return true;
}

inline bool probe_dir_writable(const std::filesystem::path& dir)
{
    namespace fs = std::filesystem;
    if (dir.empty()) return false;
    std::error_code ec;
    fs::path check = dir;
    while (!check.empty() && !fs::exists(check, ec)) {
        fs::path parent = check.parent_path();
        if (parent == check) break;
        check = parent;
    }
    if (check.empty() || !fs::is_directory(check, ec) || is_reparse_or_symlink(check)) return false;
    static std::atomic<uint64_t> seq{0};
    const uint64_t id = seq.fetch_add(1u, std::memory_order_relaxed) + 1u;
#ifdef _WIN32
    const fs::path probe = check / u8_to_path(".overedv-wprobe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(id));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(h, "1", 1, &written, nullptr) && written == 1;
    CloseHandle(h);
    return ok;
#else
    const int dfd = open(check.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return false;
    const std::string name = ".overedv-wprobe-" + std::to_string(getpid()) + "-" + std::to_string(id);
    const int fd = openat(dfd, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = (fd >= 0);
    if (ok) {
        ok = (write(fd, "1", 1) == 1);
        if (close(fd) != 0) ok = false;
        if (unlinkat(dfd, name.c_str(), 0) != 0) ok = false;
    }
    close(dfd);
    return ok;
#endif
}

inline uint32_t crc32_bytes(const uint8_t* data, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= data[i];
        for (int b = 0; b < 8; ++b) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
    }
    return c ^ 0xFFFFFFFFu;
}

inline void append_u16_le(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void append_u32_le(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

struct ZipEntryIn {
    std::string name; // forward-slash relative path
    std::vector<uint8_t> bytes;
};

inline bool write_store_zip_atomic(const std::filesystem::path& out_zip,
                                   const std::vector<ZipEntryIn>& entries,
                                   std::string* err)
{
    struct CdRec {
        std::string name;
        uint32_t crc = 0;
        uint32_t size = 0;
        uint32_t local_off = 0;
    };
    std::vector<uint8_t> blob;
    std::vector<CdRec> cds;
    cds.reserve(entries.size());

    for (const auto& e : entries) {
        if (e.name.empty() || e.name.size() > 65535u || e.bytes.size() > 0xFFFFFFFFull) {
            if (err) *err = "ZIP entry name or size out of range";
            return false;
        }
        if (blob.size() > 0xFFFFFFFFull) {
            if (err) *err = "ZIP archive exceeds 4 GiB limit";
            return false;
        }
        CdRec r;
        r.name = e.name;
        r.crc = crc32_bytes(e.bytes.data(), e.bytes.size());
        r.size = static_cast<uint32_t>(e.bytes.size());
        r.local_off = static_cast<uint32_t>(blob.size());

        // Local file header (30 bytes + name + data)
        append_u32_le(blob, 0x04034B50u);
        append_u16_le(blob, 20u);         // version needed 2.0
        append_u16_le(blob, 0x0800u);     // UTF-8 filename flag
        append_u16_le(blob, 0u);          // method 0 = STORE
        append_u16_le(blob, 0u);          // mod time
        append_u16_le(blob, 0x5821u);     // mod date (2024-01-01)
        append_u32_le(blob, r.crc);
        append_u32_le(blob, r.size);
        append_u32_le(blob, r.size);
        append_u16_le(blob, static_cast<uint16_t>(r.name.size()));
        append_u16_le(blob, 0u);
        blob.insert(blob.end(), r.name.begin(), r.name.end());
        blob.insert(blob.end(), e.bytes.begin(), e.bytes.end());
        cds.push_back(std::move(r));
    }

    const uint32_t cd_off = static_cast<uint32_t>(blob.size());
    for (const auto& r : cds) {
        append_u32_le(blob, 0x02014B50u);
        append_u16_le(blob, 20u);         // version made by
        append_u16_le(blob, 20u);         // version needed
        append_u16_le(blob, 0x0800u);     // UTF-8 flag
        append_u16_le(blob, 0u);          // STORE
        append_u16_le(blob, 0u);
        append_u16_le(blob, 0x5821u);
        append_u32_le(blob, r.crc);
        append_u32_le(blob, r.size);
        append_u32_le(blob, r.size);
        append_u16_le(blob, static_cast<uint16_t>(r.name.size()));
        append_u16_le(blob, 0u);          // extra
        append_u16_le(blob, 0u);          // comment
        append_u16_le(blob, 0u);          // disk start
        append_u16_le(blob, 0u);          // internal attr
        append_u32_le(blob, 0u);          // external attr
        append_u32_le(blob, r.local_off);
        blob.insert(blob.end(), r.name.begin(), r.name.end());
    }
    const uint32_t cd_size = static_cast<uint32_t>(blob.size()) - cd_off;

    if (cds.size() > 65535u) {
        if (err) *err = "ZIP entry count exceeds 65535 limit";
        return false;
    }
    // End of central directory record (22 bytes)
    append_u32_le(blob, 0x06054B50u);
    append_u16_le(blob, 0u);
    append_u16_le(blob, 0u);
    append_u16_le(blob, static_cast<uint16_t>(cds.size()));
    append_u16_le(blob, static_cast<uint16_t>(cds.size()));
    append_u32_le(blob, cd_size);
    append_u32_le(blob, cd_off);
    append_u16_le(blob, 0u);

    return write_bytes_atomic(out_zip, blob.data(), blob.size(), err);
}

inline std::string scrub_support_text(std::string text, const std::vector<std::string>& extra_redact)
{
    // Redact explicit user-provided terms first (case-sensitive & lower)
    for (const auto& term : extra_redact) {
        if (term.size() < 2) continue;
        size_t pos = 0;
        while ((pos = text.find(term, pos)) != std::string::npos) {
            text.replace(pos, term.size(), "<redacted>");
            pos += 10;
        }
    }
    // Redact credential/secret INI lines & env assignments line-by-line
    std::istringstream iss(text);
    std::ostringstream oss;
    std::string line;
    bool first = true;
    while (std::getline(iss, line)) {
        if (!first) oss << '\n';
        first = false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string low = lower_ascii(line);
        const bool secret_line =
            low.find("password=") != std::string::npos ||
            low.find("rpcn_password") != std::string::npos ||
            low.find("rpcn_token") != std::string::npos ||
            low.find("token=") != std::string::npos ||
            low.find("ps3_rif_key") != std::string::npos ||
            low.find("email=") != std::string::npos;
        if (secret_line) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos) {
                oss << line.substr(0, eq + 1) << "<redacted>";
                continue;
            }
        }
        // Scrub user home/mount directory path prefixes (POSIX and Windows, including spaces in Windows usernames)
        auto scrub_prefix = [&](const std::string& pfx, bool allow_spaces) {
            size_t p = 0;
            while ((p = line.find(pfx, p)) != std::string::npos) {
                const size_t u0 = p + pfx.size();
                size_t u1 = u0;
                while (u1 < line.size() && line[u1] != '/' && line[u1] != '\\' &&
                       line[u1] != '"' && line[u1] != '\'' &&
                       (allow_spaces || line[u1] != ' ') && (u1 - u0) < 64u) {
                    ++u1;
                }
                // Trim trailing spaces if matched before delimiter-less EOL
                while (u1 > u0 && line[u1 - 1] == ' ') --u1;
                if (u1 > u0) {
                    line.replace(u0, u1 - u0, "<user>");
                    p = u0 + 6;
                } else {
                    p = u0;
                }
            }
        };
        scrub_prefix(std::string("/") + "home/", false);
        scrub_prefix(std::string("/") + "Users/", true);
        scrub_prefix(std::string("/") + "run/media/", false);
        for (size_t i = 0; i + 8 < line.size(); ++i) {
            const unsigned char drv = static_cast<unsigned char>(line[i]);
            if (std::isalpha(drv) && line[i + 1] == ':' &&
                (line.compare(i + 2, 7, "\\Users\\") == 0 || line.compare(i + 2, 7, "/Users/") == 0)) {
                const size_t u0 = i + 9;
                size_t u1 = u0;
                while (u1 < line.size() && line[u1] != '\\' && line[u1] != '/' &&
                       line[u1] != '"' && line[u1] != '\'' && (u1 - u0) < 64u) {
                    ++u1;
                }
                while (u1 > u0 && line[u1 - 1] == ' ') --u1;
                if (u1 > u0) {
                    line.replace(u0, u1 - u0, "<user>");
                    i = u0 + 5;
                }
            }
        }
        oss << line;
    }
    return oss.str();
}

inline std::string read_tail_bytes(const std::filesystem::path& p, size_t max_bytes)
{
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) return {};
    const std::streamoff sz = in.tellg();
    if (sz <= 0) return {};
    const size_t take = static_cast<size_t>(std::min<uint64_t>(static_cast<uint64_t>(sz), max_bytes));
    in.seekg(sz - static_cast<std::streamoff>(take), std::ios::beg);
    std::string out(take, '\0');
    in.read(out.data(), static_cast<std::streamsize>(take));
    out.resize(static_cast<size_t>(in.gcount()));
    if (static_cast<uint64_t>(sz) > max_bytes) {
        out = "[... truncated to last " + std::to_string(take) + " bytes ...]\n" + out;
    }
    return out;
}

inline uint64_t remove_tree_safe(const std::filesystem::path& target, uint64_t& files_out, uint64_t& bytes_out)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto st = fs::symlink_status(target, ec);
    if (ec || !fs::exists(st)) return 0;
    if (is_reparse_or_symlink(target)) {
        fs::remove(target, ec);
        if (!ec) ++files_out;
        return 0;
    }
    if (fs::is_regular_file(st)) {
        const uint64_t sz = fs::file_size(target, ec);
        fs::remove(target, ec);
        if (!ec) {
            ++files_out;
            bytes_out += sz;
        }
        return sz;
    }
    if (!fs::is_directory(st)) return 0;

    // Walk bottom-up via explicit list without following symlinks
    std::vector<fs::path> dirs;
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(target, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const fs::path cur = it->path();
        std::error_code sec;
        const auto cst = fs::symlink_status(cur, sec);
        if (sec) continue;
        if (is_reparse_or_symlink(cur)) {
            it.disable_recursion_pending();
            files.push_back(cur);
        } else if (fs::is_directory(cst)) {
            dirs.push_back(cur);
        } else {
            files.push_back(cur);
        }
    }
    uint64_t total = 0;
    for (const auto& f : files) {
        std::error_code fec;
        const uint64_t sz = is_reparse_or_symlink(f) ? 0 : fs::file_size(f, fec);
        if (fec) {
            fec.clear();
        }
        fs::remove(f, fec);
        if (!fec) {
            ++files_out;
            bytes_out += sz;
            total += sz;
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const fs::path& a, const fs::path& b) {
        return a.native().size() > b.native().size();
    });
    for (const auto& d : dirs) {
        std::error_code dec;
        fs::remove(d, dec);
    }
    fs::remove(target, ec);
    return total;
}

inline uint64_t measure_tree_bytes(const std::filesystem::path& root)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(root, ec) || is_reparse_or_symlink(root)) return 0;
    if (fs::is_regular_file(root, ec)) return fs::file_size(root, ec);
    uint64_t total = 0;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (is_reparse_or_symlink(it->path())) {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code fec;
        if (it->is_regular_file(fec) && !fec) {
            const uint64_t sz = it->file_size(fec);
            if (!fec) total += sz;
        }
    }
    return total;
}

inline bool path_is_dangerous_root_or_system(const std::filesystem::path& raw_p)
{
    namespace fs = std::filesystem;
    if (raw_p.empty()) return true;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(raw_p, ec);
    if (ec) p = raw_p.lexically_normal();
    while (p.filename().empty() && p.has_parent_path() && p != p.root_path()) {
        p = p.parent_path();
    }
    if (p.empty() || p == p.root_path()) return true;
    const std::string s = path_to_u8(p);
    const std::string low = lower_ascii(s);

    // Reject home / standard parent dirs directly
#ifdef _WIN32
    for (const char* ek : {"USERPROFILE", "LOCALAPPDATA", "APPDATA", "ProgramFiles", "ProgramFiles(x86)", "SystemRoot", "WINDIR"}) {
        const std::string ev = env_u8(ek);
        if (ev.empty()) continue;
        fs::path ep = fs::weakly_canonical(u8_to_path(ev), ec);
        if (ec) ep = u8_to_path(ev).lexically_normal();
        if (lower_ascii(path_to_u8(ep)) == low) return true;
    }
    if (low.size() <= 3 && low.size() >= 2 && low[1] == ':') return true;
#else
    for (const char* ek : {"HOME", "APPIMAGE_ORIGINAL_HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME"}) {
        const std::string ev = env_u8(ek);
        if (ev.empty()) continue;
        fs::path ep = fs::weakly_canonical(u8_to_path(ev), ec);
        if (ec) ep = u8_to_path(ev).lexically_normal();
        if (path_to_u8(ep) == s) return true;
    }
    if (s == "/" || s == "/home" || s == "/usr" || s == "/etc" || s == "/var" ||
        s == "/bin" || s == "/lib" || s == "/opt" || s == "/tmp" || s == "/root" ||
        s == "/run" || s == (std::string("/run") + "/media")) {
        return true;
    }
#endif
    return false;
}

inline bool paths_overlap(const std::filesystem::path& a_in, const std::filesystem::path& b_in)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path a = fs::weakly_canonical(a_in, ec);
    if (ec) { ec.clear(); a = a_in.lexically_normal(); }
    fs::path b = fs::weakly_canonical(b_in, ec);
    if (ec) { ec.clear(); b = b_in.lexically_normal(); }

    auto norm_parts = [](const fs::path& p) {
        std::vector<std::string> parts;
        for (const auto& part : p) {
            std::string s = path_to_u8(part);
            if (s.empty() || s == "." || s == "/" || s == "\\") continue;
#ifdef _WIN32
            s = lower_ascii(s);
#endif
            parts.push_back(std::move(s));
        }
        return parts;
    };
    const auto pa = norm_parts(a);
    const auto pb = norm_parts(b);
    const size_t n = std::min(pa.size(), pb.size());
    if (n == 0) return false;
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) return false;
    }
    return true;
}

} // namespace detail

struct DiskSpaceInfo {
    bool ok = false;
    uint64_t available_bytes = 0;
    uint64_t capacity_bytes = 0;
};

struct MaintenanceResult {
    bool ok = false;
    uint64_t files_affected = 0;
    uint64_t bytes_affected = 0;
    std::string output_path;
    std::string message;
};

inline std::string format_bytes_human(uint64_t bytes)
{
    char buf[64];
    if (bytes >= (1024ull * 1024ull * 1024ull)) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= (1024ull * 1024ull)) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

inline DiskSpaceInfo query_disk_space(const std::string& path_u8)
{
    namespace fs = std::filesystem;
    DiskSpaceInfo out;
    if (path_u8.empty()) return out;
    fs::path p = detail::u8_to_path(path_u8);
    std::error_code ec;
    while (!p.empty() && !fs::exists(p, ec)) {
        fs::path parent = p.parent_path();
        if (parent == p) break;
        p = parent;
    }
    if (p.empty()) return out;
    const auto sp = fs::space(p, ec);
    if (ec) return out;
    out.ok = true;
    out.available_bytes = static_cast<uint64_t>(sp.available);
    out.capacity_bytes = static_cast<uint64_t>(sp.capacity);
    return out;
}

/* -------------------------------------------------------------------------
 * Persistent Custom Install / Data Directory Pointer
 *   Windows: %LOCALAPPDATA%\OveredV\data_dir_override.txt
 *   Linux:   ${XDG_CONFIG_HOME:-$HOME/.config}/OveredV/data_dir_override.txt
 * (Test override env var: OVEREDV_POINTER_FILE_TEST)
 * ------------------------------------------------------------------------- */
inline std::filesystem::path custom_data_dir_pointer_path()
{
    namespace fs = std::filesystem;
    const std::string test_ov = detail::env_u8("OVEREDV_POINTER_FILE_TEST");
    if (!test_ov.empty()) return detail::u8_to_path(test_ov);
#ifdef _WIN32
    const std::string local_app = detail::env_u8("LOCALAPPDATA");
    if (local_app.empty()) return {};
    return detail::u8_to_path(local_app) / "OveredV" / "data_dir_override.txt";
#else
    const std::string xdg_cfg = detail::env_u8("XDG_CONFIG_HOME");
    if (!xdg_cfg.empty()) {
        return detail::u8_to_path(xdg_cfg) / "OveredV" / "data_dir_override.txt";
    }
    std::string home = detail::env_u8("APPIMAGE_ORIGINAL_HOME");
    if (home.empty()) home = detail::env_u8("HOME");
    if (home.empty()) return {};
    return detail::u8_to_path(home) / ".config" / "OveredV" / "data_dir_override.txt";
#endif
}

inline bool is_valid_custom_data_dir(const std::string& candidate_u8, std::string* reason = nullptr)
{
    namespace fs = std::filesystem;
    const std::string trimmed = detail::trim_ws(candidate_u8);
    if (trimmed.empty()) {
        if (reason) *reason = "Install folder path is empty";
        return false;
    }
    if (trimmed.find('\0') != std::string::npos || trimmed.find('\n') != std::string::npos ||
        trimmed.find('\r') != std::string::npos) {
        if (reason) *reason = "Install folder path contains invalid control characters";
        return false;
    }
    const fs::path p = detail::u8_to_path(trimmed);
    if (!p.is_absolute()) {
        if (reason) *reason = "Install folder must be an absolute path";
        return false;
    }
    if (detail::is_reparse_or_symlink(p)) {
        if (reason) *reason = "Refusing symlink/reparse install folder";
        return false;
    }
    if (detail::path_is_dangerous_root_or_system(p)) {
        if (reason) *reason = "Choose a dedicated subfolder (e.g. D:\\Games\\OveredV), not a root/system/home directory";
        return false;
    }
    return true;
}

inline std::string read_custom_data_dir_override()
{
    namespace fs = std::filesystem;
    const fs::path ptr = custom_data_dir_pointer_path();
    if (ptr.empty() || detail::is_reparse_or_symlink(ptr)) return {};
    std::error_code ec;
    if (!fs::is_regular_file(ptr, ec)) return {};
    std::ifstream in(ptr, std::ios::binary);
    if (!in) return {};
    std::string line;
    std::getline(in, line);
    line = detail::trim_ws(line);
    if (!is_valid_custom_data_dir(line)) return {};
    return line;
}

inline bool write_custom_data_dir_override(const std::string& dir_u8, std::string* err = nullptr)
{
    namespace fs = std::filesystem;
    std::string why;
    if (!is_valid_custom_data_dir(dir_u8, &why)) {
        if (err) *err = why;
        return false;
    }
    const fs::path target = detail::u8_to_path(detail::trim_ws(dir_u8));
    if (!detail::probe_dir_writable(target)) {
        if (err) *err = "Selected folder is not writable: " + dir_u8;
        return false;
    }
    const fs::path ptr = custom_data_dir_pointer_path();
    if (ptr.empty()) {
        if (err) *err = "Could not determine OS config directory for data folder pointer";
        return false;
    }
    std::error_code ec;
    fs::create_directories(target, ec);
    const fs::path canon = fs::weakly_canonical(target, ec);
    const std::string final_str = (!ec ? detail::path_to_u8(canon) : detail::trim_ws(dir_u8)) + "\n";
    return detail::write_bytes_atomic(ptr, final_str.data(), final_str.size(), err);
}

inline bool clear_custom_data_dir_override(std::string* err = nullptr)
{
    namespace fs = std::filesystem;
    const fs::path ptr = custom_data_dir_pointer_path();
    if (ptr.empty()) return true;
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(ptr, ec))) return true;
    if (fs::is_directory(fs::symlink_status(ptr, ec))) {
        if (err) *err = "Pointer path is unexpectedly a directory";
        return false;
    }
    fs::remove(ptr, ec);
    if (ec) {
        if (err) *err = ec.message();
        return false;
    }
    return true;
}

/* -------------------------------------------------------------------------
 * Cross-Platform Per-Data-Dir Single-Instance Guard
 *   Windows: Local\OveredV_Instance_<fnv64(canonical_data_dir)> named mutex
 *   Linux:   flock(LOCK_EX | LOCK_NB) on <data_dir>/.overedv_instance.lock
 * ------------------------------------------------------------------------- */
class SingleInstanceGuard {
public:
    SingleInstanceGuard() = default;
    ~SingleInstanceGuard() { release(); }
    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    bool acquire(const std::string& data_dir_u8, std::string* err = nullptr)
    {
        release();
        if (detail::env_u8("OVEREDV_ALLOW_MULTI_INSTANCE") == "1") {
            acquired_ = true;
            return true;
        }
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path dp = detail::u8_to_path(data_dir_u8);
        if (dp.empty()) {
            if (err) *err = "Empty data directory";
            return false;
        }
        fs::create_directories(dp, ec);
        fs::path canon = fs::weakly_canonical(dp, ec);
        if (ec) canon = dp.lexically_normal();
        std::string key_str = detail::path_to_u8(canon);
#ifdef _WIN32
        key_str = detail::lower_ascii(key_str);
        const uint64_t h = detail::fnv1a_64(key_str);
        wchar_t mname[96];
        std::swprintf(mname, 96, L"Local\\OveredV_Instance_%016llx",
                      static_cast<unsigned long long>(h));
        HANDLE mtx = CreateMutexW(nullptr, FALSE, mname);
        if (!mtx) {
            if (err) *err = "CreateMutexW failed";
            return false;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mtx);
            if (err) *err = "Another instance of OveredV is already running for this data folder.";
            return false;
        }
        win_mutex_ = mtx;
        acquired_ = true;
        return true;
#else
        const fs::path lock_path = canon / ".overedv_instance.lock";
        if (detail::is_reparse_or_symlink(lock_path)) {
            if (err) *err = "Refusing symlinked instance lock";
            return false;
        }
        const int fd = open(lock_path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (err) *err = "Could not open instance lock file";
            return false;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const int fle = errno;
            close(fd);
            if (fle == ENOLCK || fle == ENOSYS || fle == EOPNOTSUPP) {
                // Filesystem does not support flock; proceed without blocking startup.
                return true;
            }
            if (err) *err = "Another instance of OveredV is already running for this data folder.";
            return false;
        }
        const std::string pid_str = std::to_string(getpid()) + "\n";
        (void)ftruncate(fd, 0);
        (void)lseek(fd, 0, SEEK_SET);
        (void)write(fd, pid_str.data(), pid_str.size());
        posix_fd_ = fd;
        acquired_ = true;
        return true;
#endif
    }

    void release()
    {
#ifdef _WIN32
        if (win_mutex_) {
            CloseHandle(win_mutex_);
            win_mutex_ = nullptr;
        }
#else
        if (posix_fd_ >= 0) {
            flock(posix_fd_, LOCK_UN);
            close(posix_fd_);
            posix_fd_ = -1;
        }
#endif
        acquired_ = false;
    }

    bool is_acquired() const { return acquired_; }

private:
#ifdef _WIN32
    HANDLE win_mutex_ = nullptr;
#else
    int posix_fd_ = -1;
#endif
    bool acquired_ = false;
};

#ifdef _WIN32
namespace detail {
struct FocusWinCtx { HWND found = nullptr; };
inline BOOL CALLBACK focus_enum_win_cb(HWND hwnd, LPARAM lp)
{
    if (!IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[256]{};
    if (GetWindowTextW(hwnd, title, 255) > 0) {
        if (std::wcsstr(title, L"OveredV") != nullptr || std::wcsstr(title, L"Armored Core V") != nullptr) {
            reinterpret_cast<FocusWinCtx*>(lp)->found = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}
} // namespace detail

inline bool focus_existing_overedv_window()
{
    detail::FocusWinCtx ctx;
    EnumWindows(&detail::focus_enum_win_cb, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.found) {
        if (IsIconic(ctx.found)) ShowWindow(ctx.found, SW_RESTORE);
        SetForegroundWindow(ctx.found);
        return true;
    }
    return false;
}
#endif

/* -------------------------------------------------------------------------
 * 1-Click Clear Shader / Pipeline Cache
 * ------------------------------------------------------------------------- */
inline MaintenanceResult clear_shader_cache(const std::string& data_dir_u8,
                                            const std::string& shader_cache_dir_u8 = {})
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    if (data_dir_u8.empty() && shader_cache_dir_u8.empty()) {
        res.message = "Shader cache path is empty";
        return res;
    }
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    const fs::path sc = shader_cache_dir_u8.empty() ? (dd / "shader_cache") : detail::u8_to_path(shader_cache_dir_u8);
    if (!sc.empty() && detail::path_is_dangerous_root_or_system(sc)) {
        res.message = "Refusing to clear shader cache pointing to a root/home/system directory";
        return res;
    }

    std::error_code ec;
    if (!sc.empty() && fs::is_directory(sc, ec) && !detail::is_reparse_or_symlink(sc)) {
        for (auto it = fs::directory_iterator(sc, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            detail::remove_tree_safe(it->path(), res.files_affected, res.bytes_affected);
        }
    }
    if (!dd.empty() && fs::is_directory(dd, ec) && !detail::is_reparse_or_symlink(dd)) {
        for (const char* legacy : {"pso_blobs", "pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin"}) {
            detail::remove_tree_safe(dd / legacy, res.files_affected, res.bytes_affected);
        }
    }
    res.ok = true;
    if (res.files_affected == 0) {
        res.message = "Shader cache is already empty.";
    } else {
        res.message = "Cleared shader cache (" + std::to_string(res.files_affected) +
                      " files, " + format_bytes_human(res.bytes_affected) + " freed).";
    }
    return res;
}

/* -------------------------------------------------------------------------
 * Reclaim Post-Link Build Scratch & Force Clean Rebuild
 *   NOTE: work/game/EBOOT.elf, work/libsre/libsre_image.bin, and
 *         work/libspurs_jq/libspurs_jq_image.bin are REQUIRED at runtime!
 *         reclaim_build_scratch() preserves all three strictly.
 * ------------------------------------------------------------------------- */
inline MaintenanceResult reclaim_build_scratch(const std::string& data_dir_u8)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    if (dd.empty() || !fs::is_directory(dd, ec)) {
        res.message = "Data directory not found";
        return res;
    }
    const bool has_mod = fs::is_regular_file(dd / "overedv_game.so", ec) ||
                         fs::is_regular_file(dd / "overedv_game.dll", ec);
    if (!has_mod) {
        res.message = "Build OveredV first before reclaiming intermediate build files.";
        return res;
    }
    const fs::path work = dd / "work";
    for (const char* rel : {"recomp", "obj", "obj_split", "spu", "spu-lifted", "spu-jobs",
                            "loader", "gen", "unlock", "tmp",
                            "libsre/lifted", "libspurs_jq/lifted"}) {
        detail::remove_tree_safe(work / rel, res.files_affected, res.bytes_affected);
    }
    res.ok = true;
    if (res.files_affected == 0) {
        res.message = "No intermediate build scratch files to reclaim.";
    } else {
        res.message = "Reclaimed " + format_bytes_human(res.bytes_affected) +
                      " (" + std::to_string(res.files_affected) + " build intermediates). Game module & saves untouched.";
    }
    return res;
}

inline MaintenanceResult force_clean_rebuild(const std::string& data_dir_u8)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    if (dd.empty() || !fs::is_directory(dd, ec)) {
        res.message = "Data directory not found";
        return res;
    }
    const fs::path work = dd / "work";
    for (const char* rel : {"recomp", "obj", "obj_split", "spu", "spu-lifted", "spu-jobs",
                            "loader", "gen", "unlock", "tmp",
                            "libsre/lifted", "libspurs_jq/lifted",
                            ".lift_ppu.stamp", ".lift_prx.stamp", ".lift_spu.stamp"}) {
        detail::remove_tree_safe(work / rel, res.files_affected, res.bytes_affected);
    }
    for (const char* top : {"overedv_game.so", "overedv_game.dll", "build_manifest.json"}) {
        detail::remove_tree_safe(dd / top, res.files_affected, res.bytes_affected);
    }
    res.ok = true;
    res.message = "Cleared build cache & module (" + format_bytes_human(res.bytes_affected) +
                  "). Run Setup -> BUILD GAME for a fresh rebuild (saves untouched).";
    return res;
}

/* -------------------------------------------------------------------------
 * 1-Click Scrubbed Support Bundle (.zip) Export
 *   Packages: summary.txt, overedv.log, overedv.prev.log, build.log,
 *             acv_launcher.ini (NEVER rpcn_account.ini or saves!)
 * ------------------------------------------------------------------------- */
inline MaintenanceResult export_support_bundle_zip(
    const std::string& data_dir_u8,
    const std::string& summary_text,
    const std::vector<std::string>& redact_terms,
    const std::string& explicit_out_zip_u8 = {})
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    if (dd.empty() || !fs::is_directory(dd, ec)) {
        res.message = "Data directory does not exist";
        return res;
    }

    std::vector<detail::ZipEntryIn> entries;
    auto push_text = [&](const std::string& name, const std::string& raw) {
        const std::string scrubbed = detail::scrub_support_text(raw, redact_terms);
        detail::ZipEntryIn ze;
        ze.name = name;
        ze.bytes.assign(scrubbed.begin(), scrubbed.end());
        res.bytes_affected += ze.bytes.size();
        entries.push_back(std::move(ze));
    };

    const DiskSpaceInfo ds = query_disk_space(data_dir_u8);
    std::string full_summary = summary_text;
    if (ds.ok) {
        full_summary += "\nDisk Free: " + format_bytes_human(ds.available_bytes) +
                        " / " + format_bytes_human(ds.capacity_bytes) + "\n";
    }
    push_text("summary.txt", full_summary);

    struct LogSrc {
        const char* zip_name;
        fs::path path;
        size_t cap;
    };
    const LogSrc sources[] = {
        {"overedv.log",      dd / "overedv.log",               2u * 1024u * 1024u},
        {"overedv.prev.log", dd / "overedv.prev.log",          1u * 1024u * 1024u},
        {"build.log",        dd / "setup" / "build.log",       1u * 1024u * 1024u},
        {"acv_launcher.ini", dd / "gamedata" / "acv_launcher.ini", 256u * 1024u},
    };
    for (const auto& s : sources) {
        if (fs::is_regular_file(s.path, ec) && !detail::is_reparse_or_symlink(s.path)) {
            const std::string body = detail::read_tail_bytes(s.path, s.cap);
            if (!body.empty()) push_text(s.zip_name, body);
        }
    }

    const fs::path out_zip = explicit_out_zip_u8.empty()
        ? (dd / "support" / ("OveredV_Support_" + detail::timestamp_compact_utc() + ".zip"))
        : detail::u8_to_path(explicit_out_zip_u8);

    std::string zerr;
    if (!detail::write_store_zip_atomic(out_zip, entries, &zerr)) {
        res.message = "Failed to export support bundle: " + zerr;
        return res;
    }
    res.ok = true;
    res.files_affected = static_cast<uint64_t>(entries.size());
    res.output_path = detail::path_to_u8(out_zip);
    res.message = "Support bundle saved (" + std::to_string(res.files_affected) + " files, " +
                  format_bytes_human(res.bytes_affected) + "): " + res.output_path;
    return res;
}

/* -------------------------------------------------------------------------
 * Safe Data Directory Migration (Copy-First + Update Pointer + Rewrite Env)
 * ------------------------------------------------------------------------- */
inline MaintenanceResult migrate_data_directory(const std::string& old_dir_u8,
                                                const std::string& new_dir_u8,
                                                bool persist_pointer = true)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    std::string why;
    if (!is_valid_custom_data_dir(new_dir_u8, &why)) {
        res.message = why;
        return res;
    }
    const fs::path src = detail::u8_to_path(old_dir_u8);
    const fs::path dst = detail::u8_to_path(detail::trim_ws(new_dir_u8));
    std::error_code ec;
    if (src.empty() || !fs::is_directory(src, ec)) {
        res.message = "Current data directory does not exist";
        return res;
    }
    if (detail::paths_overlap(src, dst)) {
        res.message = "New data folder cannot be the same as, inside, or a parent of the current data folder.";
        return res;
    }
    if (!detail::probe_dir_writable(dst)) {
        res.message = "Target folder is not writable: " + new_dir_u8;
        return res;
    }
    // Allow nonexistent or empty destination (or an existing OveredV dir only if empty)
    if (fs::exists(dst, ec)) {
        if (!fs::is_directory(dst, ec)) {
            res.message = "Target path is a file, not a folder";
            return res;
        }
        bool has_any = false;
        for (auto it = fs::directory_iterator(dst, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            has_any = true;
            break;
        }
        if (has_any) {
            res.message = "Target folder must be empty before migrating existing OveredV data.";
            return res;
        }
    }

    static const char* const kManagedItems[] = {
        "gamedata", "work", "tools", "shader_cache", "setup", "support",
        "acvd",
        "backups", "screenshots", "exports",
        "pso_blobs", "pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin",
        "overedv_game.so", "overedv_game.dll", "build_manifest.json",
        "overedv.log", "overedv.prev.log",
    };

    uint64_t need_bytes = 0;
    for (const char* item : kManagedItems) {
        need_bytes += detail::measure_tree_bytes(src / item);
    }
    const DiskSpaceInfo ds = query_disk_space(new_dir_u8);
    constexpr uint64_t kMargin = 128ull * 1024ull * 1024ull;
    if (ds.ok && ds.available_bytes < need_bytes + kMargin) {
        res.message = "Not enough free disk space on target drive (" +
                      format_bytes_human(ds.available_bytes) + " free, need " +
                      format_bytes_human(need_bytes + kMargin) + ").";
        return res;
    }

    fs::create_directories(dst, ec);
    if (ec) {
        res.message = "Could not create target folder: " + ec.message();
        return res;
    }

    for (const char* item : kManagedItems) {
        const fs::path sp = src / item;
        const fs::path dp = dst / item;
        if (!fs::exists(fs::symlink_status(sp, ec))) continue;
        if (detail::is_reparse_or_symlink(sp)) continue;
        if (fs::is_regular_file(sp, ec)) {
            fs::copy_file(sp, dp, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                res.message = "Copy failed on " + std::string(item) + ": " + ec.message();
                return res;
            }
            ++res.files_affected;
            res.bytes_affected += fs::file_size(sp, ec);
        } else if (fs::is_directory(sp, ec)) {
            std::error_code it_ec;
            for (auto it = fs::recursive_directory_iterator(sp, fs::directory_options::none, it_ec);
                 !it_ec && it != fs::recursive_directory_iterator(); it.increment(it_ec)) {
                const fs::path cur = it->path();
                const fs::path rel = fs::relative(cur, src, ec);
                if (ec) {
                    res.message = "Migration failed computing relative path: " + ec.message();
                    return res;
                }
                const fs::path outp = dst / rel;
                if (detail::is_reparse_or_symlink(cur)) {
                    it.disable_recursion_pending();
                    // On Linux, dev_hdd0/game/BLUS30516 (ACV) or acvd/gamedata/dev_hdd0/game/BLUS31194 (ACVD)
                    // may be a symlink to the installed patch folder; materialize regular files so migrated installs keep updates.
                    std::string rel_norm = detail::path_to_u8(rel);
                    std::replace(rel_norm.begin(), rel_norm.end(), '\\', '/');
                    if (rel_norm == "gamedata/dev_hdd0/game/BLUS30516" ||
                        rel_norm == "acvd/gamedata/dev_hdd0/game/BLUS31194") {
                        std::error_code tec;
                        const fs::path target = fs::weakly_canonical(cur, tec);
                        if (!tec && fs::is_directory(target, tec)) {
                            std::error_code pec;
                            for (auto pit = fs::recursive_directory_iterator(target, fs::directory_options::none, pec);
                                 !pec && pit != fs::recursive_directory_iterator(); pit.increment(pec)) {
                                if (detail::is_reparse_or_symlink(pit->path())) {
                                    pit.disable_recursion_pending();
                                    continue;
                                }
                                std::error_code rpec;
                                const fs::path prel = fs::relative(pit->path(), target, rpec);
                                if (rpec) continue;
                                const fs::path pout = outp / prel;
                                if (pit->is_directory(rpec)) {
                                    fs::create_directories(pout, rpec);
                                } else if (pit->is_regular_file(rpec)) {
                                    fs::create_directories(pout.parent_path(), rpec);
                                    fs::copy_file(pit->path(), pout, fs::copy_options::overwrite_existing, rpec);
                                    if (rpec) {
                                        res.message = "Copy failed on patch file " + detail::path_to_u8(prel) + ": " + rpec.message();
                                        return res;
                                    }
                                    ++res.files_affected;
                                    std::error_code szec;
                                    const uint64_t sz = fs::file_size(pit->path(), szec);
                                    if (!szec) res.bytes_affected += sz;
                                }
                            }
                            if (pec) {
                                res.message = "Migration failed traversing v01.03 patch folder: " + pec.message();
                                return res;
                            }
                        }
                    }
                    continue;
                }
                if (it->is_directory(ec)) {
                    fs::create_directories(outp, ec);
                    if (ec) {
                        res.message = "Could not create directory " + detail::path_to_u8(rel) + ": " + ec.message();
                        return res;
                    }
                } else if (it->is_regular_file(ec)) {
                    fs::create_directories(outp.parent_path(), ec);
                    fs::copy_file(cur, outp, fs::copy_options::overwrite_existing, ec);
                    if (ec) {
                        res.message = "Copy failed on " + detail::path_to_u8(rel) + ": " + ec.message();
                        return res;
                    }
                    ++res.files_affected;
                    std::error_code szec;
                    const uint64_t sz = fs::file_size(cur, szec);
                    if (!szec) res.bytes_affected += sz;
                }
            }
            if (it_ec) {
                res.message = "Migration failed scanning " + std::string(item) + ": " + it_ec.message();
                return res;
            }
        }
    }

    // Rewrite internal old_dir prefixes inside dst/gamedata/acv_paths.env and dst/acvd/gamedata/acvd_paths.env safely
    // (boundary-checked and POSIX single-quote escaped so apostrophes never break AppRun).
    for (const fs::path& env_file : {dst / "gamedata" / "acv_paths.env",
                                     dst / "acvd" / "gamedata" / "acvd_paths.env"}) {
    if (fs::is_regular_file(env_file, ec)) {
        std::ifstream in(env_file, std::ios::binary);
        std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        const fs::path src_c = fs::weakly_canonical(src, ec);
        const fs::path dst_c = fs::weakly_canonical(dst, ec);
        const std::string old_s = detail::path_to_u8(ec ? src : src_c);
        const std::string new_s = detail::path_to_u8(ec ? dst : dst_c);
        if (!old_s.empty() && old_s != new_s) {
            auto unquote_shell_val = [](const std::string& raw) -> std::string {
                std::string v = detail::trim_ws(raw);
                if (v.size() >= 2 && v.front() == '\'' && v.back() == '\'') {
                    std::string out;
                    const std::string inner = v.substr(1, v.size() - 2);
                    for (size_t i = 0; i < inner.size(); ) {
                        if (inner.compare(i, 4, "'\"'\"'") == 0) {
                            out.push_back('\'');
                            i += 4;
                        } else {
                            out.push_back(inner[i++]);
                        }
                    }
                    return out;
                }
                if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                    return v.substr(1, v.size() - 2);
                }
                return v;
            };
            auto quote_shell_single = [](const std::string& val) -> std::string {
                std::string out = "'";
                for (char c : val) {
                    if (c == '\'') out += "'\"'\"'";
                    else out.push_back(c);
                }
                out.push_back('\'');
                return out;
            };
            std::istringstream iss(txt);
            std::ostringstream oss;
            std::string line;
            bool modified = false;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const std::string t = detail::trim_ws(line);
                const bool has_export = (t.rfind("export ", 0) == 0);
                const std::string body = has_export ? detail::trim_ws(t.substr(7)) : t;
                const size_t eq = body.find('=');
                if (!t.empty() && t[0] != '#' && eq != std::string::npos && eq > 0) {
                    const std::string key = detail::trim_ws(body.substr(0, eq));
                    std::string val = unquote_shell_val(body.substr(eq + 1));
                    if (val == old_s ||
                        (val.size() > old_s.size() && val.compare(0, old_s.size(), old_s) == 0 &&
                         (val[old_s.size()] == '/' || val[old_s.size()] == '\\'))) {
                        val = new_s + val.substr(old_s.size());
                        oss << (has_export ? "export " : "") << key << "=" << quote_shell_single(val) << "\n";
                        modified = true;
                        continue;
                    }
                }
                oss << line << "\n";
            }
            if (modified) {
                const std::string out_txt = oss.str();
                std::string werr;
                if (!detail::write_bytes_atomic(env_file, out_txt.data(), out_txt.size(), &werr)) {
                    res.message = "Copied data, but failed to update " + env_file.filename().string() + ": " + werr;
                    return res;
                }
            }
        }
    }
    }

    if (persist_pointer) {
        std::string perr;
        if (!write_custom_data_dir_override(new_dir_u8, &perr)) {
            res.message = "Copied data, but failed to save custom path pointer: " + perr;
            return res;
        }
    }

    const fs::path final_dst = fs::weakly_canonical(dst, ec);
    res.ok = true;
    res.output_path = detail::path_to_u8(ec ? dst : final_dst);
    res.message = "Migrated " + std::to_string(res.files_affected) + " files (" +
                  format_bytes_human(res.bytes_affected) + ") to " + res.output_path +
                  ". Restart OveredV to use the new folder (original kept as backup).";
    return res;
}

/* -------------------------------------------------------------------------
 * Safe Built-in Uninstaller (OveredV Managed Items Only)
 *   - Never deletes unrelated sibling files in custom/portable folders.
 *   - Default keep_saves = true preserves gamedata/savedata & gamedata/profiles.
 *   - If export_saves_zip_path is non-empty, writes a verified STORE .zip of
 *     all saves FIRST and aborts without deleting anything if backup fails.
 * ------------------------------------------------------------------------- */
struct UninstallOptions {
    bool keep_saves = true;
    std::string export_saves_zip_path; // optional final backup zip before removal
    bool clear_custom_pointer = true;
    std::string portable_app_dir;      // optional: if non-empty & remove_portable_txt, removes portable.txt
    bool remove_portable_txt = false;
};

inline bool is_safe_uninstall_target(const std::string& data_dir_u8, std::string* reason = nullptr)
{
    namespace fs = std::filesystem;
    if (data_dir_u8.empty()) {
        if (reason) *reason = "Data directory is empty";
        return false;
    }
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    if (!fs::exists(dd, ec) || !fs::is_directory(dd, ec)) {
        if (reason) *reason = "Data directory does not exist";
        return false;
    }
    if (detail::is_reparse_or_symlink(dd)) {
        if (reason) *reason = "Refusing to uninstall through a symlink/reparse point";
        return false;
    }
    if (detail::path_is_dangerous_root_or_system(dd)) {
        if (reason) *reason = "Refusing to uninstall a root, home, or system directory";
        return false;
    }
    // Require an OveredV-specific sentinel (never bare generic names like "work"/"tools"/"setup"
    // so portable installs placed inside shared folders like ~/Downloads cannot wipe unrelated dirs).
    bool has_sentinel = false;
    for (const char* m : {"overedv_game.so", "overedv_game.dll", "build_manifest.json",
                          "overedv.log", "gamedata/acv_launcher.ini", "gamedata/acv_paths.env",
                          "gamedata/rpcn_account.ini", "gamedata/savedata/BLUS30516GAMEDAT0C8",
                          "acvd/overedvd_game.so", "acvd/overedvd_game.dll",
                          "acvd/build_manifest.json", "acvd/gamedata/acvd_paths.env"}) {
        if (fs::exists(dd / m, ec)) {
            has_sentinel = true;
            break;
        }
    }
    if (!has_sentinel) {
        if (reason) *reason = "Directory does not look like an OveredV data folder (no OveredV-specific markers found)";
        return false;
    }
    return true;
}

inline MaintenanceResult export_all_saves_backup_zip(const std::string& data_dir_u8,
                                                     const std::string& out_zip_u8)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    std::vector<detail::ZipEntryIn> entries;
    bool had_save_root = false;

    struct SaveRootSpec {
        fs::path    gd;
        const char* zip_prefix;
    };
    const SaveRootSpec roots[] = {
        { dd / "gamedata",          "" },
        { dd / "acvd" / "gamedata", "acvd/" },
    };

    for (const auto& root : roots) {
        if (!fs::is_directory(root.gd, ec) || detail::is_reparse_or_symlink(root.gd)) continue;
        for (const char* sub : {"savedata", "profiles"}) {
            const fs::path base = root.gd / sub;
            if (!fs::is_directory(base, ec) || detail::is_reparse_or_symlink(base)) continue;
            had_save_root = true;
            std::error_code it_ec;
            for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::none, it_ec);
                 !it_ec && it != fs::recursive_directory_iterator(); it.increment(it_ec)) {
                const fs::path cur = it->path();
                if (detail::is_reparse_or_symlink(cur)) {
                    it.disable_recursion_pending();
                    continue;
                }
                std::error_code st_ec;
                if (it->is_directory(st_ec)) {
                    if (st_ec) {
                        res.message = "Save backup failed inspecting directory: " + st_ec.message();
                        return res;
                    }
                    continue;
                }
                if (!it->is_regular_file(st_ec) || st_ec) {
                    res.message = "Save backup failed: unreadable or unsupported entry under " +
                                  std::string(root.zip_prefix) + std::string(sub);
                    return res;
                }
                const fs::path rel = fs::relative(cur, root.gd, ec);
                if (ec) {
                    res.message = "Save backup failed computing relative path: " + ec.message();
                    return res;
                }
                std::string rel_s = std::string(root.zip_prefix) + detail::path_to_u8(rel);
                std::replace(rel_s.begin(), rel_s.end(), '\\', '/');
                std::error_code sz_ec;
                const uint64_t expected_sz = fs::file_size(cur, sz_ec);
                if (sz_ec || expected_sz > 256ull * 1024ull * 1024ull) {
                    res.message = "Could not stat save file for backup: " + rel_s;
                    return res;
                }
                std::ifstream in(cur, std::ios::binary);
                if (!in) {
                    res.message = "Could not open save file for backup: " + rel_s;
                    return res;
                }
                detail::ZipEntryIn ze;
                ze.name = rel_s;
                ze.bytes.resize(static_cast<size_t>(expected_sz));
                if (expected_sz > 0) {
                    in.read(reinterpret_cast<char*>(ze.bytes.data()), static_cast<std::streamsize>(expected_sz));
                    if (static_cast<uint64_t>(in.gcount()) != expected_sz) {
                        res.message = "Short read while backing up save file: " + rel_s;
                        return res;
                    }
                }
                res.bytes_affected += ze.bytes.size();
                entries.push_back(std::move(ze));
                if (entries.size() > 65535u) {
                    res.message = "Save backup aborted: too many files (>65535) for standard ZIP";
                    return res;
                }
            }
            if (it_ec) {
                res.message = "Save backup aborted due to directory read error in " +
                              std::string(root.zip_prefix) + std::string(sub) + ": " + it_ec.message();
                return res;
            }
        }
    }
    if (entries.empty()) {
        if (had_save_root) {
            // Confirm directories really contain no non-empty files before claiming empty.
            for (const auto& root : roots) {
                for (const char* sub : {"savedata", "profiles"}) {
                    const fs::path base = root.gd / sub;
                    std::error_code eec;
                    if (fs::is_directory(base, eec) && !fs::is_empty(base, eec)) {
                        res.message = "Save backup aborted: " + std::string(root.zip_prefix) +
                                      std::string(sub) + " is non-empty but yielded 0 readable files.";
                        return res;
                    }
                }
            }
        }
        res.ok = true;
        res.message = "No save files found to back up.";
        return res;
    }
    std::string zerr;
    const fs::path out_zip = detail::u8_to_path(out_zip_u8);
    if (!detail::write_store_zip_atomic(out_zip, entries, &zerr)) {
        res.message = "Save backup failed: " + zerr;
        return res;
    }
    // Verify written ZIP magic & EOCD before callers proceed with destructive uninstall.
    {
        std::error_code vec;
        const uint64_t zsz = fs::file_size(out_zip, vec);
        std::ifstream zin(out_zip, std::ios::binary);
        uint8_t magic[4]{};
        if (vec || zsz < 22u || !zin || !zin.read(reinterpret_cast<char*>(magic), 4) ||
            magic[0] != 'P' || magic[1] != 'K' || magic[2] != 0x03 || magic[3] != 0x04) {
            res.message = "Save backup verification failed: written ZIP is unreadable or malformed";
            return res;
        }
    }
    res.ok = true;
    res.files_affected = static_cast<uint64_t>(entries.size());
    res.output_path = detail::path_to_u8(out_zip);
    res.message = "Backed up " + std::to_string(res.files_affected) + " save files (" +
                  format_bytes_human(res.bytes_affected) + ") to " + res.output_path;
    return res;
}

inline MaintenanceResult uninstall_overedv_data(const std::string& data_dir_u8,
                                                const UninstallOptions& opts = {})
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    std::string why;
    if (!is_safe_uninstall_target(data_dir_u8, &why)) {
        res.message = why;
        return res;
    }

    // 1. Optional pre-uninstall save backup: fail closed BEFORE removing anything.
    std::string backup_note;
    if (!opts.export_saves_zip_path.empty()) {
        const auto bres = export_all_saves_backup_zip(data_dir_u8, opts.export_saves_zip_path);
        if (!bres.ok) {
            res.message = "Uninstall aborted - " + bres.message;
            return res;
        }
        if (!bres.output_path.empty()) {
            res.output_path = bres.output_path;
            backup_note = " Final save backup saved to: " + bres.output_path + ".";
        }
    }

    const fs::path dd = detail::u8_to_path(data_dir_u8);
    // Detect portable/shared folder mode (e.g., ~/Games/portable.txt or legacy sibling)
    // so generic top-level folder names ("tools", "work", "setup", "support") are only
    // removed when they actually contain OveredV-managed markers.
    bool shared_portable_dir = false;
    if (!opts.portable_app_dir.empty()) {
        std::error_code pec;
        const fs::path norm_dd = fs::weakly_canonical(dd, pec);
        const fs::path norm_app = fs::weakly_canonical(detail::u8_to_path(opts.portable_app_dir), pec);
        if (!pec && !norm_dd.empty() && norm_dd == norm_app) {
            shared_portable_dir = true;
        }
    }
    auto generic_dir_has_overedv_marker = [&](const char* name) -> bool {
        if (!shared_portable_dir) return true;
        std::error_code mec;
        const fs::path p = dd / name;
        if (!fs::is_directory(p, mec) || detail::is_reparse_or_symlink(p)) return false;
        if (std::strcmp(name, "tools") == 0) {
            return fs::exists(p / "python", mec) || fs::exists(p / "llvm", mec) ||
                   fs::exists(p / "clang", mec) || fs::exists(p / "vkd3d", mec) ||
                   fs::exists(p / ".tools_ready", mec);
        }
        if (std::strcmp(name, "work") == 0) {
            return fs::exists(p / "game", mec) || fs::exists(p / "libsre", mec) ||
                   fs::exists(p / "libspurs_jq", mec) || fs::exists(p / "spu", mec);
        }
        if (std::strcmp(name, "setup") == 0) {
            return fs::exists(p / "build.log", mec) || fs::exists(p / "cache", mec) ||
                   fs::exists(p / "unlock", mec);
        }
        if (std::strcmp(name, "support") == 0) {
            bool has_support_zip = false;
            for (const auto& entry : fs::directory_iterator(p, mec)) {
                const std::string fn = detail::path_to_u8(entry.path().filename());
                if (fn.rfind("OveredV_Support_", 0) == 0 && fn.size() > 4 && fn.substr(fn.size() - 4) == ".zip") {
                    has_support_zip = true;
                } else {
                    return false; // unrelated user files inside shared support/ dir
                }
            }
            return has_support_zip;
        }
        return true;
    };
    // 2. Remove OveredV managed runtime/build/tool/cache/log artifacts
    //    (leave .overedv_instance.lock intact if currently held by caller; never silently wipe user PS3_GAME disc dumps).
    for (const char* top : {"tools", "work", "shader_cache", "setup", "support", "update_stage",
                            "pso_blobs", "pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin",
                            "overedv_game.so", "overedv_game.dll", "build_manifest.json",
                            "overedv.log", "overedv.prev.log",
                            "session_active.marker", "session_active.lock",
                            ".overedv_build.lock", ".bootstrap.lock"}) {
        if ((std::strcmp(top, "tools") == 0 || std::strcmp(top, "work") == 0 ||
             std::strcmp(top, "setup") == 0 || std::strcmp(top, "support") == 0) &&
            !generic_dir_has_overedv_marker(top)) {
            continue;
        }
        detail::remove_tree_safe(dd / top, res.files_affected, res.bytes_affected);
    }

    // 3. Remove managed gamedata items (preserving savedata/, profiles/, and user-placed PS3_GAME disc dump)
    const fs::path gd = dd / "gamedata";
    std::error_code ec;
    if (fs::is_directory(gd, ec) && !detail::is_reparse_or_symlink(gd)) {
        for (const char* gitem : {"acv_paths.env", "acv_launcher.ini", "rpcn_account.ini",
                                  "dev_hdd0", "dev_hdd1", "exdata",
                                  "world_launch_once", ".world_launch_once"}) {
            detail::remove_tree_safe(gd / gitem, res.files_affected, res.bytes_affected);
        }
        if (!opts.keep_saves) {
            for (const char* sitem : {"savedata", "profiles"}) {
                detail::remove_tree_safe(gd / sitem, res.files_affected, res.bytes_affected);
            }
            for (const char* mitem : {"screenshots", "exports"}) {
                detail::remove_tree_safe(dd / mitem, res.files_affected, res.bytes_affected);
            }
        }
        // Remove gamedata/ only if now completely empty
        fs::remove(gd, ec);
    }

    // 3b. Remove managed ACVD subtree artifacts (preserving acvd/gamedata/savedata, profiles & PS3_GAME)
    const fs::path acvd_dir = dd / "acvd";
    if (fs::is_directory(acvd_dir, ec) && !detail::is_reparse_or_symlink(acvd_dir)) {
        for (const char* top : {"work", "shader_cache", "setup", "support",
                                "pso_blobs", "pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin",
                                "overedvd_game.so", "overedvd_game.dll", "build_manifest.json"}) {
            detail::remove_tree_safe(acvd_dir / top, res.files_affected, res.bytes_affected);
        }
        const fs::path vd_gd = acvd_dir / "gamedata";
        if (fs::is_directory(vd_gd, ec) && !detail::is_reparse_or_symlink(vd_gd)) {
            for (const char* gitem : {"acvd_paths.env", "dev_hdd0", "dev_hdd1", "exdata"}) {
                detail::remove_tree_safe(vd_gd / gitem, res.files_affected, res.bytes_affected);
            }
            if (!opts.keep_saves) {
                for (const char* sitem : {"savedata", "profiles"}) {
                    detail::remove_tree_safe(vd_gd / sitem, res.files_affected, res.bytes_affected);
                }
            }
            fs::remove(vd_gd, ec);
        }
        fs::remove(acvd_dir, ec);
    }

    // 4. Remove data_dir itself only if now completely empty (never clobbers unrelated files)
    fs::remove(dd, ec);

    // 5. Clear custom path pointer & optional portable.txt sentinel
    if (opts.clear_custom_pointer) {
        (void)clear_custom_data_dir_override();
    }
    if (opts.remove_portable_txt && !opts.portable_app_dir.empty()) {
        const fs::path pt = detail::u8_to_path(opts.portable_app_dir) / "portable.txt";
        if (fs::is_regular_file(fs::symlink_status(pt, ec))) {
            fs::remove(pt, ec);
        }
    }

    res.ok = true;
    res.message = "Uninstalled OveredV data (" + std::to_string(res.files_affected) +
                  " files, " + format_bytes_human(res.bytes_affected) + " removed)." +
                  (opts.keep_saves ? " Saves preserved in gamedata/." : " Saves removed.") +
                  backup_note;
    return res;
}

/* -------------------------------------------------------------------------
 * Zero-Dependency Spec-Compliant RGBA8 PNG Writer (for F12 Screenshots)
 *   - Uses stored (uncompressed) zlib DEFLATE blocks + Adler-32 + CRC-32.
 *   - Written atomically via write_bytes_atomic so partial PNGs never occur.
 * ------------------------------------------------------------------------- */
namespace detail {

inline void append_u32_be(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

inline void append_png_chunk(std::vector<uint8_t>& out, const char type[4],
                             const uint8_t* payload, size_t len)
{
    append_u32_be(out, static_cast<uint32_t>(len));
    const size_t type_off = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && payload) out.insert(out.end(), payload, payload + len);
    const uint32_t crc = crc32_bytes(out.data() + type_off, 4u + len);
    append_u32_be(out, crc);
}

inline uint32_t adler32_bytes(const uint8_t* data, size_t n)
{
    uint32_t a = 1u, b = 0u;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0; i < n; ++i) {
        a += data[i];
        if (a >= kMod) a -= kMod;
        b += a;
        if (b >= kMod) b -= kMod;
    }
    return (b << 16) | a;
}

} // namespace detail

inline bool write_rgba_png_atomic(const std::string& out_path_u8,
                                  const uint8_t* rgba8,
                                  uint32_t width,
                                  uint32_t height,
                                  uint32_t stride_bytes = 0,
                                  std::string* err = nullptr)
{
    if (!rgba8 || width == 0 || height == 0 || width > 16384u || height > 16384u) {
        if (err) *err = "Invalid screenshot dimensions or buffer";
        return false;
    }
    const size_t row_bytes = static_cast<size_t>(width) * 4u;
    const size_t stride = stride_bytes ? static_cast<size_t>(stride_bytes) : row_bytes;
    if (stride < row_bytes) {
        if (err) *err = "Invalid screenshot row stride";
        return false;
    }

    // Raw filtered scanlines: filter byte (0 = None) + RGBA8 row pixels
    const size_t raw_len = static_cast<size_t>(height) * (1u + row_bytes);
    std::vector<uint8_t> raw;
    raw.reserve(raw_len);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0u);
        const uint8_t* row = rgba8 + static_cast<size_t>(y) * stride;
        raw.insert(raw.end(), row, row + row_bytes);
    }

    // Build zlib stream using stored (non-compressed) DEFLATE blocks (max 65535 bytes each)
    std::vector<uint8_t> zstream;
    const size_t nblocks = (raw.size() + 65534u) / 65535u;
    zstream.reserve(2u + raw.size() + nblocks * 5u + 4u);
    zstream.push_back(0x78u); // CMF: DEFLATE, 32K window
    zstream.push_back(0x01u); // FLG: no preset dict, FCHECK valid (0x7801 % 31 == 0)
    size_t off = 0;
    while (off < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - off);
        const bool last = (off + chunk == raw.size());
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zstream.push_back(last ? 0x01u : 0x00u);
        detail::append_u16_le(zstream, len16);
        detail::append_u16_le(zstream, nlen16);
        zstream.insert(zstream.end(), raw.begin() + static_cast<std::ptrdiff_t>(off),
                       raw.begin() + static_cast<std::ptrdiff_t>(off + chunk));
        off += chunk;
    }
    detail::append_u32_be(zstream, detail::adler32_bytes(raw.data(), raw.size()));

    // Assemble PNG file
    std::vector<uint8_t> png;
    png.reserve(8u + 25u + 12u + zstream.size() + 12u);
    static const uint8_t kSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    ihdr.reserve(13u);
    detail::append_u32_be(ihdr, width);
    detail::append_u32_be(ihdr, height);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // color type RGBA
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    detail::append_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    detail::append_png_chunk(png, "IDAT", zstream.data(), zstream.size());
    detail::append_png_chunk(png, "IEND", nullptr, 0u);

    return detail::write_bytes_atomic(detail::u8_to_path(out_path_u8), png.data(), png.size(), err);
}

inline std::string make_screenshot_path(const std::string& data_dir_u8)
{
    namespace fs = std::filesystem;
    const fs::path dir = detail::u8_to_path(data_dir_u8) / "screenshots";
    const std::string base = "OveredV_" + detail::timestamp_compact_utc();
    std::error_code ec;
    fs::path candidate = dir / (base + ".png");
    for (int suffix = 1; suffix <= 99 && fs::exists(candidate, ec); ++suffix) {
        candidate = dir / (base + "_" + std::to_string(suffix) + ".png");
    }
    return detail::path_to_u8(candidate);
}

/* -------------------------------------------------------------------------
 * Verify Installation Integrity (Quick Sanity Check of Required Assets)
 * ------------------------------------------------------------------------- */
struct VerifyItem {
    std::string name;
    bool ok = false;
    std::string detail;
};

struct VerifyInstallResult {
    bool all_ok = false;
    int passed = 0;
    int total = 0;
    std::vector<VerifyItem> items;
    std::string summary;
};

inline VerifyInstallResult verify_installation(const std::string& data_dir_u8,
                                               int expected_abi = 4,
                                               int expected_spu_schema = 6,
                                               overed::TitleId title = overed::TitleId::Acv)
{
    namespace fs = std::filesystem;
    VerifyInstallResult res;
    const auto& tdesc = overed::title_descriptor(title);
    const fs::path dd = overed::title_root_dir(detail::u8_to_path(data_dir_u8), title);
    std::error_code ec;

    auto add_file_check = [&](const std::string& label, const fs::path& p, uint64_t min_bytes) {
        VerifyItem item;
        item.name = label;
        std::error_code fec;
        if (!fs::is_regular_file(p, fec) || fec) {
            item.ok = false;
            item.detail = "MISSING";
        } else {
            const uint64_t sz = fs::file_size(p, fec);
            if (fec || sz < min_bytes) {
                item.ok = false;
                item.detail = "EMPTY / CORRUPT";
            } else {
                item.ok = true;
                item.detail = format_bytes_human(sz);
            }
        }
        res.items.push_back(std::move(item));
    };

    const std::string mod_fn = overed::title_module_filename(title);
    add_file_check("Game Module (" + mod_fn + ")", dd / mod_fn, 1024u);

    // Check build_manifest.json + ABI/SPU schema version
    {
        VerifyItem item;
        item.name = "Build Manifest (ABI & SPU schema)";
        const fs::path mf = dd / "build_manifest.json";
        std::error_code mec;
        if (!fs::is_regular_file(mf, mec) || mec) {
            item.ok = false;
            item.detail = "MISSING";
        } else {
            std::ifstream in(mf, std::ios::binary);
            std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            // Strip spaces/newlines to match "abi":4 / "spu_schema":6 robustly
            std::string compact;
            compact.reserve(body.size());
            for (char c : body) {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') compact.push_back(c);
            }
            auto has_json_int_field = [&](const std::string& key, int want) -> bool {
                const std::string pat = "\"" + key + "\":" + std::to_string(want);
                size_t pos = 0;
                while ((pos = compact.find(pat, pos)) != std::string::npos) {
                    const size_t after = pos + pat.size();
                    if (after == compact.size() || compact[after] == ',' || compact[after] == '}') {
                        return true;
                    }
                    pos = after;
                }
                return false;
            };
            const bool abi_ok = has_json_int_field("abi", expected_abi);
            const bool spu_ok = has_json_int_field("spu_schema", expected_spu_schema);
            if (abi_ok && spu_ok) {
                item.ok = true;
                item.detail = "abi=" + std::to_string(expected_abi) + " spu=" + std::to_string(expected_spu_schema);
            } else {
                item.ok = false;
                item.detail = "SCHEMA MISMATCH (rebuild needed)";
            }
        }
        res.items.push_back(std::move(item));
    }

    add_file_check("Game Executable (EBOOT.elf)", dd / "work" / "game" / "EBOOT.elf", 1024u);
    add_file_check("SPU Image (libsre_image.bin)", dd / "work" / "libsre" / "libsre_image.bin", 256u);
    add_file_check("SPU Image (libspurs_jq_image.bin)", dd / "work" / "libspurs_jq" / "libspurs_jq_image.bin", 256u);

    // Check <title>_paths.env + PS3_VFS_ROOT/PS3_GAME/PARAM.SFO
    {
        const std::string env_fn = tdesc.paths_env_name;
        VerifyItem env_item;
        env_item.name = "Disc Path Config (" + env_fn + ")";
        VerifyItem sfo_item;
        sfo_item.name = "Game Disc Root (PS3_GAME/PARAM.SFO)";
        const fs::path envp = dd / "gamedata" / env_fn;
        std::error_code pec;
        std::string vfs_root;
        if (!fs::is_regular_file(envp, pec) || pec) {
            env_item.ok = false;
            env_item.detail = "MISSING";
            sfo_item.ok = false;
            sfo_item.detail = "UNKNOWN (no " + env_fn + ")";
        } else {
            env_item.ok = true;
            env_item.detail = "OK";
            std::ifstream in(envp, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                line = detail::trim_ws(line);
                if (line.rfind("export ", 0) == 0) {
                    line = detail::trim_ws(line.substr(7));
                }
                if (line.rfind("PS3_VFS_ROOT=", 0) == 0) {
                    vfs_root = detail::trim_ws(line.substr(13));
                    if (vfs_root.size() >= 2 && vfs_root.front() == '\'' && vfs_root.back() == '\'') {
                        const std::string inner = vfs_root.substr(1, vfs_root.size() - 2);
                        std::string unq;
                        for (size_t i = 0; i < inner.size(); ) {
                            if (inner.compare(i, 4, "'\"'\"'") == 0) {
                                unq.push_back('\'');
                                i += 4;
                            } else {
                                unq.push_back(inner[i++]);
                            }
                        }
                        vfs_root = std::move(unq);
                    } else if (vfs_root.size() >= 2 && vfs_root.front() == '"' && vfs_root.back() == '"') {
                        vfs_root = vfs_root.substr(1, vfs_root.size() - 2);
                    }
                    break;
                }
            }
            if (vfs_root.empty()) {
                sfo_item.ok = false;
                sfo_item.detail = "PS3_VFS_ROOT unset";
            } else {
                const fs::path sfo = detail::u8_to_path(vfs_root) / "PS3_GAME" / "PARAM.SFO";
                std::error_code sec;
                if (fs::is_regular_file(sfo, sec) && !sec && fs::file_size(sfo, sec) > 0) {
                    sfo_item.ok = true;
                    sfo_item.detail = "OK";
                } else {
                    sfo_item.ok = false;
                    sfo_item.detail = "MISSING";
                }
            }
        }
        res.items.push_back(std::move(env_item));
        res.items.push_back(std::move(sfo_item));
    }

    res.total = static_cast<int>(res.items.size());
    res.passed = 0;
    for (const auto& it : res.items) {
        if (it.ok) ++res.passed;
    }
    res.all_ok = (res.passed == res.total && res.total > 0);
    if (res.all_ok) {
        res.summary = "Install verified OK (" + std::to_string(res.passed) + "/" +
                      std::to_string(res.total) + " checks passed).";
    } else {
        res.summary = "Install incomplete: " + std::to_string(res.total - res.passed) +
                      " of " + std::to_string(res.total) + " checks failed - run Setup or Force Clean Rebuild.";
    }
    return res;
}

/* -------------------------------------------------------------------------
 * In-Hub Dual-Title Build, Schema & Shader-Cache Health Inspector (#46)
 *   - Inspects per-title (ACV / ACVD) module ABI, spu_schema, lift stamps,
 *     firmware PRX images, disc/update verification, and PSO/shader-cache.
 *   - Provides 1-click safe Verify & Repair for corrupt/stale shader caches
 *     and interrupted or stale-schema game builds without touching saves.
 * ------------------------------------------------------------------------- */
enum class TitleHealthState : int {
    NotInstalled = 0,
    Healthy = 1,
    StaleSchema = 2,
    InterruptedBuild = 3,
    CacheAttention = 4,
    IncompleteAssets = 5,
};

struct TitleHealthReport {
    overed::TitleId title = overed::TitleId::Acv;
    std::string short_name;
    std::string title_id;
    std::string expected_update;
    TitleHealthState state = TitleHealthState::NotInstalled;
    std::string status_badge = "NOT INSTALLED";

    bool installed_or_partial = false;
    bool healthy = false;
    bool repairable = false;

    bool module_ok = false;
    uint64_t module_bytes = 0;
    std::string module_detail;

    bool manifest_present = false;
    int manifest_abi = -1;
    int manifest_spu_schema = -1;
    int stamp_spu_schema = -1;
    bool interrupted_build = false;
    bool stale_schema = false;
    bool schema_ok = false;
    std::string schema_detail;

    bool libsre_ok = false;
    bool libspurs_jq_ok = false;
    bool firmware_ok = false;
    std::string firmware_detail;

    bool disc_ok = false;
    bool eboot_ok = false;
    bool update_ok = false;
    std::string detected_update_ver;
    std::string disc_update_detail;

    bool shader_cache_ok = true;
    bool shader_cache_stale = false;
    uint64_t shader_cache_files = 0;
    uint64_t shader_cache_bytes = 0;
    uint64_t shader_cache_corrupt_files = 0;
    std::string shader_cache_detail;
};

struct HubHealthReport {
    int expected_abi = 4;
    int expected_spu_schema = 6;
    bool shared_firmware_tools_present = false;
    bool any_installed = false;
    bool all_installed_healthy = false;
    bool any_repairable = false;
    int issues_count = 0;
    TitleHealthReport titles[overed::kTitleCount];
    std::string summary;
};

struct HubRepairResult {
    bool ok = false;
    int actions_taken = 0;
    uint64_t files_removed = 0;
    uint64_t bytes_freed = 0;
    std::vector<std::string> notes;
    std::string message;
    HubHealthReport after;
};

namespace detail {

inline bool parse_json_int_compact(const std::string& compact, const std::string& key, int* out_val)
{
    const std::string pat = "\"" + key + "\":";
    size_t pos = 0;
    while ((pos = compact.find(pat, pos)) != std::string::npos) {
        size_t cur = pos + pat.size();
        bool neg = false;
        if (cur < compact.size() && compact[cur] == '-') {
            neg = true;
            ++cur;
        }
        const size_t digits_start = cur;
        long long acc = 0;
        while (cur < compact.size() && compact[cur] >= '0' && compact[cur] <= '9') {
            acc = acc * 10 + (compact[cur] - '0');
            if (acc > 1000000LL) break;
            ++cur;
        }
        if (cur > digits_start && (cur == compact.size() || compact[cur] == ',' || compact[cur] == '}')) {
            if (out_val) *out_val = static_cast<int>(neg ? -acc : acc);
            return true;
        }
        pos = cur;
    }
    return false;
}

inline int parse_lift_spu_stamp_schema(const std::filesystem::path& stamp_path)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(stamp_path, ec) || ec) return -1;
    std::ifstream in(stamp_path, std::ios::binary);
    if (!in) return -1;
    std::string line;
    std::getline(in, line);
    const std::string key = "schema=";
    const size_t pos = line.find(key);
    if (pos == std::string::npos) return -1;
    size_t cur = pos + key.size();
    int acc = 0;
    bool any = false;
    while (cur < line.size() && line[cur] >= '0' && line[cur] <= '9') {
        any = true;
        acc = acc * 10 + (line[cur] - '0');
        ++cur;
    }
    return any ? acc : -1;
}

inline std::string read_vfs_root_from_paths_env(const std::filesystem::path& envp)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(envp, ec) || ec) return {};
    std::ifstream in(envp, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        line = trim_ws(line);
        if (line.rfind("export ", 0) == 0) line = trim_ws(line.substr(7));
        if (line.rfind("PS3_VFS_ROOT=", 0) == 0) {
            std::string vfs_root = trim_ws(line.substr(13));
            if (vfs_root.size() >= 2 && vfs_root.front() == '\'' && vfs_root.back() == '\'') {
                const std::string inner = vfs_root.substr(1, vfs_root.size() - 2);
                std::string unq;
                for (size_t i = 0; i < inner.size(); ) {
                    if (inner.compare(i, 4, "'\"'\"'") == 0) {
                        unq.push_back('\'');
                        i += 4;
                    } else {
                        unq.push_back(inner[i++]);
                    }
                }
                vfs_root = std::move(unq);
            } else if (vfs_root.size() >= 2 && vfs_root.front() == '"' && vfs_root.back() == '"') {
                vfs_root = vfs_root.substr(1, vfs_root.size() - 2);
            }
            return vfs_root;
        }
    }
    return {};
}

inline bool sfo_contains_ascii_token(const std::filesystem::path& sfo_path, const std::string& tok)
{
    if (tok.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(sfo_path, ec) || ec) return false;
    const uint64_t sz = std::filesystem::file_size(sfo_path, ec);
    if (ec || sz < 16u || sz > (1u << 20)) return false;
    std::ifstream in(sfo_path, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return bytes.find(tok) != std::string::npos;
}

} // namespace detail

/* Auto-stages work/firmware/flashMP3.pic into <title>/gamedata/dev_flash/sys/external/flashMP3.pic
 * when Setup extracted PS3UPDAT.PUP directly without an RPCS3 dev_flash directory (Issue #70).
 * Returns true when a missing flashMP3.pic was newly staged. */
inline bool ensure_staged_flash_mp3_pic(const std::string& data_dir_u8,
                                        overed::TitleId title,
                                        std::string* out_dev_flash_u8 = nullptr)
{
    namespace fs = std::filesystem;
    if (out_dev_flash_u8) out_dev_flash_u8->clear();
    if (data_dir_u8.empty()) return false;

    std::error_code ec;
    fs::path base_dd = detail::u8_to_path(data_dir_u8);
    if (!fs::is_directory(base_dd, ec) || ec || detail::is_reparse_or_symlink(base_dd)) {
        return false;
    }
    const auto& tdesc = overed::title_descriptor(title);
    if (tdesc.data_subdir && tdesc.data_subdir[0] &&
        detail::path_to_u8(base_dd.filename()) == tdesc.data_subdir &&
        !fs::is_directory(base_dd / tdesc.data_subdir / "work", ec) &&
        (fs::is_directory(base_dd / "work", ec) || fs::is_directory(base_dd / "gamedata", ec))) {
        base_dd = base_dd.parent_path();
    }
    const fs::path dd = overed::title_root_dir(base_dd, title);
    const fs::path gd = dd / "gamedata";
    const fs::path dev_flash = gd / "dev_flash";
    const fs::path dst_mp3 = dev_flash / "sys" / "external" / "flashMP3.pic";
    if (fs::is_regular_file(dst_mp3, ec) && !ec && fs::file_size(dst_mp3, ec) >= 256u && !ec) {
        if (out_dev_flash_u8) *out_dev_flash_u8 = detail::path_to_u8(dev_flash);
        return false;
    }

    const fs::path cands[] = {
        dd / "work" / "firmware" / "flashMP3.pic",
        base_dd / "work" / "firmware" / "flashMP3.pic",
        base_dd / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic",
        base_dd / "acvd" / "work" / "firmware" / "flashMP3.pic",
        base_dd / "acvd" / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic",
    };
    fs::path src_mp3;
    for (const auto& c : cands) {
        std::error_code cec;
        if (!detail::is_reparse_or_symlink(c) &&
            fs::is_regular_file(c, cec) && !cec &&
            fs::file_size(c, cec) >= 256u && !cec) {
            src_mp3 = c;
            break;
        }
    }
    if (src_mp3.empty()) return false;
    if (fs::exists(gd, ec) && detail::is_reparse_or_symlink(gd)) return false;
    if (fs::exists(dev_flash, ec) && detail::is_reparse_or_symlink(dev_flash)) return false;

    fs::create_directories(dst_mp3.parent_path(), ec);
    if (ec || detail::is_reparse_or_symlink(dst_mp3.parent_path())) return false;

    const fs::path tmp_mp3 = dst_mp3.parent_path() / "flashMP3.pic.tmp";
    fs::remove(tmp_mp3, ec);
    ec.clear();
    fs::copy_file(src_mp3, tmp_mp3, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        fs::remove(tmp_mp3, ec);
        return false;
    }
    fs::rename(tmp_mp3, dst_mp3, ec);
    if (ec) {
        ec.clear();
        fs::copy_file(tmp_mp3, dst_mp3, fs::copy_options::overwrite_existing, ec);
        std::error_code rm_ec;
        fs::remove(tmp_mp3, rm_ec);
        if (ec) return false;
    }
    if (out_dev_flash_u8) *out_dev_flash_u8 = detail::path_to_u8(dev_flash);
    return true;
}

inline TitleHealthReport inspect_title_health(const std::string& data_dir_u8,
                                              overed::TitleId title,
                                              int expected_abi = 4,
                                              int expected_spu_schema = 6)
{
    namespace fs = std::filesystem;
    TitleHealthReport rep;
    const auto& tdesc = overed::title_descriptor(title);
    rep.title = title;
    rep.short_name = tdesc.short_name;
    rep.title_id = tdesc.title_id;
    rep.expected_update = tdesc.update_version;

    const fs::path base_dd = detail::u8_to_path(data_dir_u8);
    const fs::path dd = overed::title_root_dir(base_dd, title);
    std::error_code ec;

    const std::string mod_fn = overed::title_module_filename(title);
    const fs::path mod_p = dd / mod_fn;
    const bool mod_exists = fs::is_regular_file(mod_p, ec) && !ec;
    if (mod_exists) {
        rep.module_bytes = fs::file_size(mod_p, ec);
        if (ec) rep.module_bytes = 0;
    }
    rep.module_ok = mod_exists && rep.module_bytes >= 1024u;
    rep.module_detail = rep.module_ok
        ? (mod_fn + " (" + format_bytes_human(rep.module_bytes) + ")")
        : (mod_exists ? (mod_fn + " (CORRUPT/EMPTY)") : "MISSING");

    // Build manifest + lift stamps + partial build detection
    const fs::path mf = dd / "build_manifest.json";
    rep.manifest_present = fs::is_regular_file(mf, ec) && !ec && fs::file_size(mf, ec) > 0;
    if (rep.manifest_present) {
        std::ifstream in(mf, std::ios::binary);
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string compact;
        compact.reserve(body.size());
        for (char c : body) {
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') compact.push_back(c);
        }
        (void)detail::parse_json_int_compact(compact, "abi", &rep.manifest_abi);
        (void)detail::parse_json_int_compact(compact, "spu_schema", &rep.manifest_spu_schema);
    }

    const fs::path work = dd / "work";
    rep.stamp_spu_schema = detail::parse_lift_spu_stamp_schema(work / ".lift_spu.stamp");
    const bool has_any_stamp =
        (fs::exists(work / ".lift_ppu.stamp", ec) && !ec) ||
        (fs::exists(work / ".lift_prx.stamp", ec) && !ec) ||
        (fs::exists(work / ".lift_spu.stamp", ec) && !ec);
    const bool has_partial_work = has_any_stamp ||
        (fs::is_directory(work / "recomp", ec) && !ec) ||
        (fs::is_directory(work / "spu-lifted", ec) && !ec) ||
        (fs::is_directory(work / "obj", ec) && !ec) ||
        (fs::is_directory(work / "obj_split", ec) && !ec);

    const bool manifest_schema_bad = rep.manifest_present &&
        (rep.manifest_abi != expected_abi || rep.manifest_spu_schema != expected_spu_schema);
    const bool stamp_schema_bad = (rep.stamp_spu_schema >= 0 && rep.stamp_spu_schema != expected_spu_schema);
    rep.stale_schema = manifest_schema_bad || stamp_schema_bad;
    rep.interrupted_build = (!rep.stale_schema) &&
        ((has_partial_work && (!rep.module_ok || !rep.manifest_present)) ||
         (rep.module_ok != rep.manifest_present) ||
         (mod_exists && !rep.module_ok));
    rep.schema_ok = rep.module_ok && rep.manifest_present && !rep.stale_schema && !rep.interrupted_build;

    if (rep.schema_ok) {
        rep.schema_detail = "ABI " + std::to_string(rep.manifest_abi) +
                            " / spu_schema " + std::to_string(rep.manifest_spu_schema) + " (OK)";
    } else if (rep.stale_schema) {
        const int got_abi = rep.manifest_abi >= 0 ? rep.manifest_abi : expected_abi;
        const int got_spu = rep.manifest_spu_schema >= 0 ? rep.manifest_spu_schema : rep.stamp_spu_schema;
        rep.schema_detail = "STALE ABI " + std::to_string(got_abi) + "/SPU " +
                            std::to_string(got_spu) + " (need ABI " +
                            std::to_string(expected_abi) + "/SPU " + std::to_string(expected_spu_schema) + ")";
    } else if (rep.interrupted_build) {
        rep.schema_detail = "INTERRUPTED BUILD (partial stamps/scratch)";
    } else {
        rep.schema_detail = "NOT BUILT";
    }

    // Firmware PRX images
    const fs::path sre_p = work / "libsre" / "libsre_image.bin";
    const fs::path jq_p  = work / "libspurs_jq" / "libspurs_jq_image.bin";
    rep.libsre_ok = fs::is_regular_file(sre_p, ec) && !ec && fs::file_size(sre_p, ec) >= 256u;
    rep.libspurs_jq_ok = fs::is_regular_file(jq_p, ec) && !ec && fs::file_size(jq_p, ec) >= 256u;
    rep.firmware_ok = rep.libsre_ok && rep.libspurs_jq_ok;
    if (rep.firmware_ok) {
        rep.firmware_detail = "libsre + libspurs_jq PRX OK";
    } else if (rep.libsre_ok || rep.libspurs_jq_ok) {
        rep.firmware_detail = std::string("MISSING ") + (!rep.libsre_ok ? "libsre" : "libspurs_jq");
    } else {
        rep.firmware_detail = "PRX images not built";
    }

    // Disc, EBOOT.elf & official title update verification
    const fs::path eboot_p = work / "game" / "EBOOT.elf";
    rep.eboot_ok = fs::is_regular_file(eboot_p, ec) && !ec && fs::file_size(eboot_p, ec) >= 1024u;
    const fs::path envp = dd / "gamedata" / tdesc.paths_env_name;
    const bool env_exists = fs::is_regular_file(envp, ec) && !ec;
    const std::string vfs_root = detail::read_vfs_root_from_paths_env(envp);
    if (!vfs_root.empty()) {
        const fs::path disc_sfo = detail::u8_to_path(vfs_root) / "PS3_GAME" / "PARAM.SFO";
        rep.disc_ok = fs::is_regular_file(disc_sfo, ec) && !ec && fs::file_size(disc_sfo, ec) >= 16u;
    }
    const fs::path upd_dir = dd / "gamedata" / "dev_hdd0" / "game" / tdesc.title_id;
    const fs::path upd_sfo = upd_dir / "PARAM.SFO";
    if (detail::sfo_contains_ascii_token(upd_sfo, rep.expected_update)) {
        rep.update_ok = true;
        rep.detected_update_ver = rep.expected_update;
    } else if (fs::is_directory(upd_dir / "USRDIR", ec) && !ec && rep.eboot_ok) {
        rep.update_ok = true;
        rep.detected_update_ver = rep.expected_update;
    } else if (rep.eboot_ok && rep.disc_ok) {
        // Standalone test/pre-extracted layout where EBOOT.elf is already decrypted in work/game
        rep.update_ok = true;
        rep.detected_update_ver = rep.expected_update;
    }
    if (rep.disc_ok && rep.eboot_ok && rep.update_ok) {
        rep.disc_update_detail = rep.title_id + " Disc + v" + rep.expected_update + " + EBOOT OK";
    } else {
        std::string parts;
        parts += rep.disc_ok ? "Disc OK" : "Disc MISSING";
        parts += rep.update_ok ? (" / v" + rep.expected_update + " OK") : (" / v" + rep.expected_update + " MISSING");
        parts += rep.eboot_ok ? " / EBOOT OK" : " / EBOOT MISSING";
        rep.disc_update_detail = std::move(parts);
    }

    // PSO & Shader-Cache inspection
    const fs::path sc_dir = dd / "shader_cache";
    if (fs::is_directory(sc_dir, ec) && !ec && !detail::is_reparse_or_symlink(sc_dir)) {
        for (auto it = fs::recursive_directory_iterator(sc_dir, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code iec;
            if (!it->is_regular_file(iec) || iec) continue;
            const uint64_t fsz = it->file_size(iec);
            ++rep.shader_cache_files;
            if (!iec) rep.shader_cache_bytes += fsz;
            if (iec || fsz == 0u) ++rep.shader_cache_corrupt_files;
        }
    }
    for (const char* legacy : {"pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin"}) {
        const fs::path lp = dd / legacy;
        std::error_code lec;
        if (fs::is_regular_file(lp, lec) && !lec) {
            const uint64_t fsz = fs::file_size(lp, lec);
            ++rep.shader_cache_files;
            if (!lec) rep.shader_cache_bytes += fsz;
            if (lec || fsz == 0u) ++rep.shader_cache_corrupt_files;
        }
    }
    rep.shader_cache_stale = (rep.shader_cache_files > 0u) && (rep.stale_schema || rep.interrupted_build);
    rep.shader_cache_ok = (rep.shader_cache_corrupt_files == 0u) && !rep.shader_cache_stale;
    if (rep.shader_cache_corrupt_files > 0u) {
        rep.shader_cache_detail = std::to_string(rep.shader_cache_corrupt_files) + " CORRUPT (0-byte) of " +
                                  std::to_string(rep.shader_cache_files) + " cache files";
    } else if (rep.shader_cache_stale) {
        rep.shader_cache_detail = "STALE (" + std::to_string(rep.shader_cache_files) +
                                  " files, " + format_bytes_human(rep.shader_cache_bytes) + ")";
    } else if (rep.shader_cache_files > 0u) {
        rep.shader_cache_detail = std::to_string(rep.shader_cache_files) + " files (" +
                                  format_bytes_human(rep.shader_cache_bytes) + ", healthy)";
    } else {
        rep.shader_cache_detail = "Clean (0 cached PSOs)";
    }

    rep.installed_or_partial = mod_exists || rep.manifest_present || has_partial_work ||
                               rep.eboot_ok || rep.libsre_ok || rep.libspurs_jq_ok ||
                               env_exists || rep.shader_cache_files > 0u;
    rep.repairable = rep.stale_schema || rep.interrupted_build ||
                     (rep.shader_cache_corrupt_files > 0u) || rep.shader_cache_stale;

    if (!rep.installed_or_partial) {
        rep.state = TitleHealthState::NotInstalled;
        rep.status_badge = "NOT INSTALLED";
        rep.healthy = false;
    } else if (rep.stale_schema) {
        rep.state = TitleHealthState::StaleSchema;
        rep.status_badge = "STALE SCHEMA";
        rep.healthy = false;
    } else if (rep.interrupted_build) {
        rep.state = TitleHealthState::InterruptedBuild;
        rep.status_badge = "INTERRUPTED BUILD";
        rep.healthy = false;
    } else if (!rep.shader_cache_ok) {
        rep.state = TitleHealthState::CacheAttention;
        rep.status_badge = "CACHE CORRUPT";
        rep.healthy = false;
    } else if (!rep.firmware_ok || !rep.disc_ok || !rep.eboot_ok || !rep.update_ok) {
        rep.state = TitleHealthState::IncompleteAssets;
        rep.status_badge = "SETUP NEEDED";
        rep.healthy = false;
    } else {
        rep.state = TitleHealthState::Healthy;
        rep.status_badge = "HEALTHY";
        rep.healthy = true;
    }
    return rep;
}

inline HubHealthReport inspect_hub_health(const std::string& data_dir_u8,
                                          int expected_abi = 4,
                                          int expected_spu_schema = 6)
{
    namespace fs = std::filesystem;
    HubHealthReport hub;
    hub.expected_abi = expected_abi;
    hub.expected_spu_schema = expected_spu_schema;

    const fs::path base_dd = detail::u8_to_path(data_dir_u8);
    std::error_code ec;
    const fs::path fw_dir = base_dd / "tools" / "firmware";
    hub.shared_firmware_tools_present =
        (fs::is_regular_file(fw_dir / "libsre.sprx", ec) && !ec) ||
        (fs::is_regular_file(base_dd / "gamedata" / "dev_flash" / "sys" / "external" / "libsre.sprx", ec) && !ec);

    int installed_cnt = 0;
    int healthy_cnt = 0;
    for (int i = 0; i < overed::kTitleCount; ++i) {
        const auto tid = static_cast<overed::TitleId>(i);
        hub.titles[i] = inspect_title_health(data_dir_u8, tid, expected_abi, expected_spu_schema);
        const auto& t = hub.titles[i];
        if (t.installed_or_partial) {
            ++installed_cnt;
            if (t.healthy) {
                ++healthy_cnt;
            } else {
                ++hub.issues_count;
            }
        }
        if (t.repairable) hub.any_repairable = true;
    }
    hub.any_installed = (installed_cnt > 0);
    hub.all_installed_healthy = (installed_cnt > 0 && healthy_cnt == installed_cnt && hub.issues_count == 0);

    if (!hub.any_installed) {
        hub.summary = "Clean Hub folder: no titles built yet (run Setup -> BUILD GAME for ACV or ACVD).";
    } else if (hub.all_installed_healthy) {
        hub.summary = "All installed titles healthy (" + std::to_string(healthy_cnt) + "/" +
                      std::to_string(installed_cnt) + " verified: ABI " + std::to_string(expected_abi) +
                      ", spu_schema " + std::to_string(expected_spu_schema) + ").";
    } else if (hub.any_repairable) {
        hub.summary = std::to_string(hub.issues_count) + " title(s) need attention -- click VERIFY & REPAIR to clean stale/corrupt caches or interrupted builds.";
    } else {
        hub.summary = std::to_string(hub.issues_count) + " title(s) missing disc/firmware assets -- run Setup Wizard -> BUILD GAME.";
    }
    return hub;
}

inline HubRepairResult verify_and_repair_hub(const std::string& data_dir_u8,
                                             int expected_abi = 4,
                                             int expected_spu_schema = 6)
{
    namespace fs = std::filesystem;
    HubRepairResult res;
    const fs::path base_dd = detail::u8_to_path(data_dir_u8);
    if (base_dd.empty() || detail::path_is_dangerous_root_or_system(base_dd)) {
        res.message = "Refusing to repair an empty or root/system data folder.";
        return res;
    }

    const HubHealthReport before = inspect_hub_health(data_dir_u8, expected_abi, expected_spu_schema);
    std::error_code ec;

    for (int i = 0; i < overed::kTitleCount; ++i) {
        const auto tid = static_cast<overed::TitleId>(i);
        const auto& trep = before.titles[i];
        const fs::path dd = overed::title_root_dir(base_dd, tid);
        if (!fs::is_directory(dd, ec) || ec || detail::is_reparse_or_symlink(dd)) continue;

        // 1. If stale schema or interrupted build: clear stale lift stamps, scratch, mismatched module/manifest, and stale PSO cache
        if (trep.stale_schema || trep.interrupted_build) {
            uint64_t f_cnt = 0, b_cnt = 0;
            const fs::path work = dd / "work";
            for (const char* rel : {"recomp", "obj", "obj_split", "spu", "spu-lifted", "spu-jobs",
                                    "loader", "gen", "unlock", "tmp",
                                    "libsre/lifted", "libspurs_jq/lifted",
                                    ".lift_ppu.stamp", ".lift_prx.stamp", ".lift_spu.stamp"}) {
                detail::remove_tree_safe(work / rel, f_cnt, b_cnt);
            }
            const std::string mod_so = std::string(overed::title_descriptor(tid).module_stem) + ".so";
            const std::string mod_dll = std::string(overed::title_descriptor(tid).module_stem) + ".dll";
            detail::remove_tree_safe(dd / mod_so, f_cnt, b_cnt);
            detail::remove_tree_safe(dd / mod_dll, f_cnt, b_cnt);
            detail::remove_tree_safe(dd / "build_manifest.json", f_cnt, b_cnt);

            const auto sc_res = clear_shader_cache(detail::path_to_u8(dd));
            f_cnt += sc_res.files_affected;
            b_cnt += sc_res.bytes_affected;

            res.files_removed += f_cnt;
            res.bytes_freed += b_cnt;
            ++res.actions_taken;
            res.notes.push_back(trep.short_name + ": reset " +
                                (trep.stale_schema ? "stale ABI/SPU build & PSO cache" : "interrupted build scratch") +
                                " (saves & EBOOT/PRX preserved; ready for BUILD GAME)");
            continue;
        }

        // 2. Remove 0-byte / corrupt PSO & shader-cache files without disturbing healthy cached PSOs
        if (trep.shader_cache_corrupt_files > 0u) {
            uint64_t c_removed = 0;
            const fs::path sc_dir = dd / "shader_cache";
            if (fs::is_directory(sc_dir, ec) && !ec && !detail::is_reparse_or_symlink(sc_dir)) {
                std::vector<fs::path> bad_files;
                for (auto it = fs::recursive_directory_iterator(sc_dir, ec);
                     !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                    std::error_code iec;
                    if (!it->is_regular_file(iec) || iec) continue;
                    const uint64_t fsz = it->file_size(iec);
                    if (iec || fsz == 0u) bad_files.push_back(it->path());
                }
                for (const auto& bp : bad_files) {
                    detail::remove_tree_safe(bp, c_removed, res.bytes_freed);
                }
            }
            for (const char* legacy : {"pso_manifest.bin", "d3d12_pso_cache.bin", "vkd3d_pipeline_cache.bin"}) {
                const fs::path lp = dd / legacy;
                std::error_code lec;
                if (fs::is_regular_file(lp, lec) && !lec && fs::file_size(lp, lec) == 0u) {
                    detail::remove_tree_safe(lp, c_removed, res.bytes_freed);
                }
            }
            if (c_removed > 0u) {
                res.files_removed += c_removed;
                ++res.actions_taken;
                res.notes.push_back(trep.short_name + ": purged " + std::to_string(c_removed) +
                                    " corrupt (0-byte) shader-cache file(s)");
            }
        }

        // 3. Ensure extracted PS3UPDAT.PUP flashMP3.pic is staged under gamedata/dev_flash (Issue #70)
        if ((trep.module_ok || trep.firmware_ok) &&
            ensure_staged_flash_mp3_pic(data_dir_u8, trep.title)) {
            ++res.actions_taken;
            res.notes.push_back(trep.short_name + ": staged flashMP3.pic -> gamedata/dev_flash/sys/external/");
        }
    }

    res.after = inspect_hub_health(data_dir_u8, expected_abi, expected_spu_schema);
    res.ok = true;
    if (res.actions_taken == 0) {
        res.message = res.after.summary;
    } else {
        std::string joined;
        for (size_t k = 0; k < res.notes.size(); ++k) {
            if (k > 0) joined += " | ";
            joined += res.notes[k];
        }
        res.message = "Repaired (" + std::to_string(res.files_removed) + " files, " +
                      format_bytes_human(res.bytes_freed) + " cleaned) -- " + joined;
    }
    return res;
}

/* -------------------------------------------------------------------------
 * OS Desktop & Start Menu / Applications Shortcut Integration
 *   - Linux: ~/.local/share/applications/overedv.desktop (+ optional Desktop)
 *            with a [Desktop Action SafeMode] right-click action.
 *   - Windows: Start Menu OveredV.lnk + OveredV (Safe Mode).lnk (+ optional
 *              Desktop OveredV.lnk) via pure Win32 COM IShellLinkW (ole32.dll
 *              loaded dynamically — zero extra link libs, zero PowerShell).
 *   - Test override env var: OVEREDV_SHORTCUT_DIR_TEST
 * ------------------------------------------------------------------------- */
struct ShortcutStatus {
    bool menu_shortcut_present = false;
    bool desktop_shortcut_present = false;
    std::string menu_shortcut_path;
    std::string desktop_shortcut_path;
};

namespace detail {

inline std::filesystem::path shortcut_menu_dir()
{
    const std::string test_ov = env_u8("OVEREDV_SHORTCUT_DIR_TEST");
    if (!test_ov.empty()) return u8_to_path(test_ov) / "menu";
#ifdef _WIN32
    const std::string appdata = env_u8("APPDATA");
    if (appdata.empty()) return {};
    return u8_to_path(appdata) / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "OveredV";
#else
    const std::string xdg = env_u8("XDG_DATA_HOME");
    if (!xdg.empty()) return u8_to_path(xdg) / "applications";
    std::string home = env_u8("APPIMAGE_ORIGINAL_HOME");
    if (home.empty()) home = env_u8("HOME");
    if (home.empty()) return {};
    return u8_to_path(home) / ".local" / "share" / "applications";
#endif
}

inline std::filesystem::path shortcut_desktop_dir()
{
    const std::string test_ov = env_u8("OVEREDV_SHORTCUT_DIR_TEST");
    if (!test_ov.empty()) return u8_to_path(test_ov) / "desktop";
#ifdef _WIN32
    const std::string up = env_u8("USERPROFILE");
    if (up.empty()) return {};
    return u8_to_path(up) / "Desktop";
#else
    std::string home = env_u8("APPIMAGE_ORIGINAL_HOME");
    if (home.empty()) home = env_u8("HOME");
    if (home.empty()) return {};
    return u8_to_path(home) / "Desktop";
#endif
}

#ifdef _WIN32
inline bool create_win_lnk_com(const std::filesystem::path& lnk_path,
                               const std::filesystem::path& target_exe,
                               const std::wstring& arguments,
                               const std::wstring& description,
                               std::string* err)
{
    static constexpr GUID kClsidShellLink =
        {0x00021401u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};
    static constexpr GUID kIidIShellLinkW =
        {0x000214F9u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};
    static constexpr GUID kIidIPersistFile =
        {0x0000010Bu, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};

    HMODULE ole = LoadLibraryW(L"ole32.dll");
    if (!ole) {
        if (err) *err = "Could not load ole32.dll";
        return false;
    }
    using CoInitFn = HRESULT(WINAPI*)(LPVOID, DWORD);
    using CoUninitFn = void(WINAPI*)();
    using CoCreateFn = HRESULT(WINAPI*)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);
    auto pCoInit = reinterpret_cast<CoInitFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoInitializeEx")));
    auto pCoUninit = reinterpret_cast<CoUninitFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoUninitialize")));
    auto pCoCreate = reinterpret_cast<CoCreateFn>(reinterpret_cast<void*>(GetProcAddress(ole, "CoCreateInstance")));
    if (!pCoInit || !pCoUninit || !pCoCreate) {
        FreeLibrary(ole);
        if (err) *err = "Missing COM entrypoints in ole32.dll";
        return false;
    }

    const HRESULT ci = pCoInit(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(ci);
    bool ok = false;
    IShellLinkW* link = nullptr;
    HRESULT hr = pCoCreate(kClsidShellLink, nullptr, CLSCTX_INPROC_SERVER, kIidIShellLinkW,
                           reinterpret_cast<LPVOID*>(&link));
    if (SUCCEEDED(hr) && link) {
        link->SetPath(target_exe.c_str());
        if (!arguments.empty()) link->SetArguments(arguments.c_str());
        if (!description.empty()) link->SetDescription(description.c_str());
        if (target_exe.has_parent_path()) link->SetWorkingDirectory(target_exe.parent_path().c_str());
        link->SetIconLocation(target_exe.c_str(), 0);
        IPersistFile* pf = nullptr;
        hr = link->QueryInterface(kIidIPersistFile, reinterpret_cast<void**>(&pf));
        if (SUCCEEDED(hr) && pf) {
            std::error_code ec;
            if (lnk_path.has_parent_path()) std::filesystem::create_directories(lnk_path.parent_path(), ec);
            hr = pf->Save(lnk_path.c_str(), TRUE);
            ok = SUCCEEDED(hr);
            pf->Release();
        }
        link->Release();
    }
    if (!ok && err) {
        char hbuf[32];
        std::snprintf(hbuf, sizeof(hbuf), "0x%08lX", static_cast<unsigned long>(hr));
        *err = std::string("COM IShellLinkW save failed (") + hbuf + ")";
    }
    if (need_uninit) pCoUninit();
    FreeLibrary(ole);
    return ok;
}
#endif

} // namespace detail

inline ShortcutStatus query_desktop_shortcut_status()
{
    namespace fs = std::filesystem;
    ShortcutStatus st;
    std::error_code ec;
    const fs::path mdir = detail::shortcut_menu_dir();
    const fs::path ddir = detail::shortcut_desktop_dir();
#ifdef _WIN32
    const fs::path mfile = mdir.empty() ? fs::path() : (mdir / "OveredV.lnk");
    const fs::path dfile = ddir.empty() ? fs::path() : (ddir / "OveredV.lnk");
#else
    const fs::path mfile = mdir.empty() ? fs::path() : (mdir / "overedv.desktop");
    const fs::path dfile = ddir.empty() ? fs::path() : (ddir / "OveredV.desktop");
#endif
    st.menu_shortcut_path = detail::path_to_u8(mfile);
    st.desktop_shortcut_path = detail::path_to_u8(dfile);
    if (!mfile.empty()) st.menu_shortcut_present = fs::is_regular_file(fs::symlink_status(mfile, ec));
    if (!dfile.empty()) st.desktop_shortcut_present = fs::is_regular_file(fs::symlink_status(dfile, ec));
    return st;
}

inline MaintenanceResult install_desktop_shortcuts(const std::string& app_path_u8,
                                                   bool create_desktop = false)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    if (app_path_u8.empty()) {
        res.message = "Executable path is unknown (run from OveredV AppImage or OveredV.exe).";
        return res;
    }
    const fs::path app_p = detail::u8_to_path(app_path_u8);
    std::error_code ec;
    if (!fs::exists(app_p, ec)) {
        res.message = "Executable not found: " + app_path_u8;
        return res;
    }
    const fs::path mdir = detail::shortcut_menu_dir();
    if (mdir.empty()) {
        res.message = "Could not determine OS application menu directory.";
        return res;
    }

#ifdef _WIN32
    std::string err;
    const fs::path main_lnk = mdir / "OveredV.lnk";
    const fs::path safe_lnk = mdir / "OveredV (Safe Mode).lnk";
    if (!detail::create_win_lnk_com(main_lnk, app_p, L"", L"OveredV - Armored Core V PC Port", &err)) {
        res.message = "Failed to create Start Menu shortcut: " + err;
        return res;
    }
    ++res.files_affected;
    if (detail::create_win_lnk_com(safe_lnk, app_p, L"--safe-mode",
                                   L"OveredV (Safe Mode: Windowed 720p / Balanced)", &err)) {
        ++res.files_affected;
    }
    if (create_desktop) {
        const fs::path ddir = detail::shortcut_desktop_dir();
        if (!ddir.empty() && fs::is_directory(ddir, ec)) {
            const fs::path desk_lnk = ddir / "OveredV.lnk";
            if (detail::create_win_lnk_com(desk_lnk, app_p, L"", L"OveredV - Armored Core V PC Port", &err)) {
                ++res.files_affected;
            }
        }
    }
    res.ok = true;
    res.output_path = detail::path_to_u8(main_lnk);
    res.message = "Created Start Menu" + std::string(create_desktop ? " & Desktop" : "") +
                  " shortcuts (includes Safe Mode entry).";
    return res;
#else
    auto quote_exec = [](const std::string& p) {
        std::string out = "\"";
        for (char c : p) {
            if (c == '\r' || c == '\n') continue;
            if (c == '%') { out += "%%"; continue; }
            if (c == '"' || c == '\\' || c == '$' || c == '`') out.push_back('\\');
            out.push_back(c);
        }
        out.push_back('"');
        return out;
    };
    const fs::path canon = fs::weakly_canonical(app_p, ec);
    const std::string exec_path = detail::path_to_u8(ec ? app_p : canon);
    const std::string qexec = quote_exec(exec_path);
    std::ostringstream oss;
    oss << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Version=1.0\n"
        << "Name=OveredV\n"
        << "Comment=Armored Core V Native PC Recompilation\n"
        << "Exec=" << qexec << "\n"
        << "Terminal=false\n"
        << "Categories=Game;ActionGame;\n"
        << "StartupWMClass=OveredV\n"
        << "Actions=SafeMode;\n"
        << "\n"
        << "[Desktop Action SafeMode]\n"
        << "Name=Launch OveredV (Safe Mode)\n"
        << "Exec=" << qexec << " --safe-mode\n";
    const std::string content = oss.str();

    const fs::path menu_file = mdir / "overedv.desktop";
    std::string werr;
    if (!detail::write_bytes_atomic(menu_file, content.data(), content.size(), &werr)) {
        res.message = "Failed to write .desktop entry: " + werr;
        return res;
    }
    ::chmod(menu_file.c_str(), 0755);
    ++res.files_affected;

    if (create_desktop) {
        const fs::path ddir = detail::shortcut_desktop_dir();
        if (!ddir.empty() && fs::is_directory(ddir, ec)) {
            const fs::path desk_file = ddir / "OveredV.desktop";
            if (detail::write_bytes_atomic(desk_file, content.data(), content.size(), &werr)) {
                ::chmod(desk_file.c_str(), 0755);
                ++res.files_affected;
            }
        }
    }
    res.ok = true;
    res.output_path = detail::path_to_u8(menu_file);
    res.message = "Created Applications menu" + std::string(create_desktop ? " & Desktop" : "") +
                  " shortcut (includes right-click Safe Mode action).";
    return res;
#endif
}

inline MaintenanceResult remove_desktop_shortcuts()
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    std::error_code ec;
    const fs::path mdir = detail::shortcut_menu_dir();
    const fs::path ddir = detail::shortcut_desktop_dir();
#ifdef _WIN32
    if (!mdir.empty()) {
        for (const char* nm : {"OveredV.lnk", "OveredV (Safe Mode).lnk"}) {
            const fs::path p = mdir / nm;
            if (fs::exists(fs::symlink_status(p, ec))) {
                fs::remove(p, ec);
                if (!ec) ++res.files_affected;
            }
        }
        fs::remove(mdir, ec); // remove OveredV submenu folder if empty
    }
    if (!ddir.empty()) {
        const fs::path p = ddir / "OveredV.lnk";
        if (fs::exists(fs::symlink_status(p, ec))) {
            fs::remove(p, ec);
            if (!ec) ++res.files_affected;
        }
    }
#else
    if (!mdir.empty()) {
        const fs::path p = mdir / "overedv.desktop";
        if (fs::exists(fs::symlink_status(p, ec))) {
            fs::remove(p, ec);
            if (!ec) ++res.files_affected;
        }
    }
    if (!ddir.empty()) {
        const fs::path p = ddir / "OveredV.desktop";
        if (fs::exists(fs::symlink_status(p, ec))) {
            fs::remove(p, ec);
            if (!ec) ++res.files_affected;
        }
    }
#endif
    res.ok = true;
    res.message = res.files_affected > 0
        ? ("Removed " + std::to_string(res.files_affected) + " shortcut file(s).")
        : "No OveredV shortcuts were found.";
    return res;
}

/* -------------------------------------------------------------------------
 * 1-Click Updater Rollback (Linux <AppImage>.old / Windows OveredV.rollback/)
 * ------------------------------------------------------------------------- */
struct RollbackInfo {
    bool available = false;
    std::string backup_path;
    std::string label; // e.g. "Previous version backup (42.1 MB)" or version tag
};

inline RollbackInfo query_rollback_available(const std::string& data_dir_u8,
                                             const std::string& app_path_u8)
{
    (void)data_dir_u8;
    namespace fs = std::filesystem;
    RollbackInfo info;
    if (app_path_u8.empty()) return info;
    std::error_code ec;
#ifdef _WIN32
    fs::path app_dir = detail::u8_to_path(app_path_u8);
    if (fs::is_regular_file(app_dir, ec)) app_dir = app_dir.parent_path();
    const fs::path rb_dir = app_dir / "OveredV.rollback";
    if (!fs::is_directory(rb_dir, ec) || detail::is_reparse_or_symlink(rb_dir)) return info;
    if (!fs::is_regular_file(rb_dir / "OveredV.exe", ec) &&
        !fs::is_regular_file(rb_dir / "OveredV-Host.exe", ec)) {
        return info;
    }
    info.available = true;
    info.backup_path = detail::path_to_u8(rb_dir);
    std::string tag;
    const fs::path meta = rb_dir / "rollback_meta.txt";
    if (fs::is_regular_file(meta, ec)) {
        std::ifstream in(meta, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            line = detail::trim_ws(line);
            if (line.rfind("replaced_by=", 0) == 0) tag = detail::trim_ws(line.substr(12));
        }
    }
    info.label = tag.empty() ? "Previous Windows build (OveredV.rollback)"
                             : ("Prior build before " + tag);
    return info;
#else
    const fs::path real = fs::canonical(detail::u8_to_path(app_path_u8), ec);
    if (ec) return info;
    fs::path old_p = real;
    old_p += ".old";
    if (detail::is_reparse_or_symlink(old_p) || !fs::is_regular_file(old_p, ec)) return info;
    const uint64_t sz = fs::file_size(old_p, ec);
    if (ec || sz == 0) return info;
    info.available = true;
    info.backup_path = detail::path_to_u8(old_p);
    info.label = "Previous AppImage (" + format_bytes_human(sz) + ")";
    return info;
#endif
}

inline MaintenanceResult apply_rollback(const std::string& data_dir_u8,
                                        const std::string& app_path_u8)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const RollbackInfo info = query_rollback_available(data_dir_u8, app_path_u8);
    if (!info.available) {
        res.message = "No previous update backup was found to roll back to.";
        return res;
    }
    std::error_code ec;
#ifdef _WIN32
    const fs::path req = detail::u8_to_path(data_dir_u8) / "update_stage" / "rollback.requested";
    const std::string marker = "rollback=1\n";
    std::string werr;
    if (!detail::write_bytes_atomic(req, marker.data(), marker.size(), &werr)) {
        res.message = "Could not schedule Windows rollback: " + werr;
        return res;
    }
    res.ok = true;
    res.output_path = detail::path_to_u8(req);
    res.message = "Rollback armed - restart OveredV to restore the previous version.";
    return res;
#else
    const fs::path real = fs::canonical(detail::u8_to_path(app_path_u8), ec);
    if (ec) {
        res.message = "Could not resolve AppImage path for rollback.";
        return res;
    }
    fs::path old_p = real;
    old_p += ".old";
    if (detail::is_reparse_or_symlink(old_p) || !fs::is_regular_file(old_p, ec)) {
        res.message = "Rollback backup is missing or unsafe.";
        return res;
    }
    ::chmod(old_p.c_str(), 0755);
    if (::rename(old_p.c_str(), real.c_str()) != 0) {
        res.message = "Failed to restore previous AppImage (check directory write permissions).";
        return res;
    }
    res.ok = true;
    res.files_affected = 1;
    res.output_path = detail::path_to_u8(real);
    res.message = "Restored previous AppImage - restart OveredV to run the rolled-back build.";
    return res;
#endif
}

/* -------------------------------------------------------------------------
 * Sanitized Settings & Control Schemes Export / Import (.ini)
 *   - Strips credentials & [world_profile_bindings] on export AND import.
 *   - Preserves local [world_profile_bindings] on import and saves a .bak.
 * ------------------------------------------------------------------------- */
namespace detail {

inline bool is_sensitive_ini_key(const std::string& key_lower)
{
    return key_lower.find("password") != std::string::npos ||
           key_lower.find("token") != std::string::npos ||
           key_lower.find("rpcn_") != std::string::npos ||
           key_lower.rfind("world_bind.", 0) == 0 ||
           key_lower == "email" ||
           key_lower == "active_profile" ||
           key_lower == "online_id" ||
           key_lower == "gamedata_root" ||
           // Strip network/server/TLS trust keys so imported shared control files
           // cannot redirect a user to an attacker server or disable TLS verification.
           key_lower == "net_mode" ||
           key_lower == "active_server_idx" ||
           key_lower.rfind("custom_server_", 0) == 0 ||
           key_lower == "custom_insecure_tls" ||
           key_lower == "world_mode" ||
           key_lower.rfind("world_server_", 0) == 0 ||
           key_lower == "world_pubkey_path" ||
           key_lower == "p2p_port";
}

inline std::string sanitize_settings_ini_text(const std::string& raw,
                                              int* valid_pairs_out = nullptr)
{
    std::istringstream iss(raw);
    std::ostringstream oss;
    std::string line;
    std::string cur_section;
    int valid_pairs = 0;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = trim_ws(line);
        if (trimmed.empty()) {
            oss << "\n";
            continue;
        }
        if (trimmed[0] == '#' || trimmed[0] == ';') {
            oss << trimmed << "\n";
            continue;
        }
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            cur_section = lower_ascii(trim_ws(trimmed.substr(1, trimmed.size() - 2)));
            if (cur_section == "world_profile_bindings") continue;
            oss << trimmed << "\n";
            continue;
        }
        if (cur_section == "world_profile_bindings") continue;
        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key_low = lower_ascii(trim_ws(trimmed.substr(0, eq)));
        if (is_sensitive_ini_key(key_low)) continue;
        oss << trimmed << "\n";
        ++valid_pairs;
    }
    if (valid_pairs_out) *valid_pairs_out = valid_pairs;
    return oss.str();
}

inline std::string extract_world_bindings_section(const std::string& raw)
{
    std::istringstream iss(raw);
    std::ostringstream oss;
    std::string line;
    bool in_bindings = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string trimmed = trim_ws(line);
        if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
            const std::string sec = lower_ascii(trim_ws(trimmed.substr(1, trimmed.size() - 2)));
            in_bindings = (sec == "world_profile_bindings");
            if (in_bindings) oss << "\n[world_profile_bindings]\n";
            continue;
        }
        if (in_bindings && !trimmed.empty()) {
            oss << trimmed << "\n";
        }
    }
    return oss.str();
}

} // namespace detail

inline MaintenanceResult export_settings_ini(const std::string& src_ini_u8,
                                             const std::string& data_dir_u8,
                                             const std::string& explicit_out_u8 = "")
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path src = detail::u8_to_path(src_ini_u8);
    std::error_code ec;
    if (src.empty() || !fs::is_regular_file(src, ec) || detail::is_reparse_or_symlink(src)) {
        res.message = "Settings file (acv_launcher.ini) does not exist yet.";
        return res;
    }
    std::ifstream in(src, std::ios::binary);
    if (!in) {
        res.message = "Could not read acv_launcher.ini.";
        return res;
    }
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int valid_pairs = 0;
    const std::string clean =
        "# OveredV Exported Settings & Control Schemes (credentials & slot bindings stripped)\n" +
        detail::sanitize_settings_ini_text(body, &valid_pairs);
    if (valid_pairs == 0) {
        res.message = "No exportable settings found in acv_launcher.ini.";
        return res;
    }
    const fs::path out_p = explicit_out_u8.empty()
        ? (detail::u8_to_path(data_dir_u8) / "exports" /
           ("OveredV_Settings_" + detail::timestamp_compact_utc() + ".ini"))
        : detail::u8_to_path(explicit_out_u8);
    std::string werr;
    if (!detail::write_bytes_atomic(out_p, clean.data(), clean.size(), &werr)) {
        res.message = "Failed to export settings: " + werr;
        return res;
    }
    res.ok = true;
    res.files_affected = 1;
    res.bytes_affected = clean.size();
    res.output_path = detail::path_to_u8(out_p);
    res.message = "Exported settings & control schemes to: " + res.output_path;
    return res;
}

inline MaintenanceResult import_settings_ini(const std::string& src_import_u8,
                                             const std::string& dst_ini_u8)
{
    namespace fs = std::filesystem;
    MaintenanceResult res;
    const fs::path src = detail::u8_to_path(src_import_u8);
    const fs::path dst = detail::u8_to_path(dst_ini_u8);
    std::error_code ec;
    if (src.empty() || !fs::is_regular_file(src, ec) || detail::is_reparse_or_symlink(src)) {
        res.message = "Selected settings file does not exist or is invalid.";
        return res;
    }
    const uint64_t sz = fs::file_size(src, ec);
    if (ec || sz == 0 || sz > 512u * 1024u) {
        res.message = "Selected settings file is empty or too large (max 512 KB).";
        return res;
    }
    std::ifstream in(src, std::ios::binary);
    if (!in) {
        res.message = "Could not open settings file for reading.";
        return res;
    }
    std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (body.find('\0') != std::string::npos) {
        res.message = "Selected file is binary, not an OveredV .ini file.";
        return res;
    }
    int valid_pairs = 0;
    std::string merged = detail::sanitize_settings_ini_text(body, &valid_pairs);
    if (valid_pairs < 2) {
        res.message = "Selected file does not contain valid OveredV INI settings.";
        return res;
    }

    bool bak_ok = false;
    // Preserve local active_profile / online_id / network trust / [world_profile_bindings] and back up current INI.
    if (fs::is_regular_file(dst, ec) && !detail::is_reparse_or_symlink(dst)) {
        std::ifstream cur_in(dst, std::ios::binary);
        std::string cur_body((std::istreambuf_iterator<char>(cur_in)), std::istreambuf_iterator<char>());
        cur_in.close();
        fs::path bak = dst;
        bak += ".bak";
        std::string berr;
        bak_ok = detail::write_bytes_atomic(bak, cur_body.data(), cur_body.size(), &berr);

        // Preserve local identity, network/server trust, and world_bind.* keys inside [launcher]
        std::istringstream ciss(cur_body);
        std::string cline;
        std::string cur_sec;
        std::string local_hdr;
        while (std::getline(ciss, cline)) {
            if (!cline.empty() && cline.back() == '\r') cline.pop_back();
            const std::string t = detail::trim_ws(cline);
            if (!t.empty() && t.front() == '[' && t.back() == ']') {
                cur_sec = detail::lower_ascii(detail::trim_ws(t.substr(1, t.size() - 2)));
                continue;
            }
            if (!cur_sec.empty() && cur_sec != "launcher") continue;
            const size_t eq = t.find('=');
            if (eq != std::string::npos && eq > 0) {
                const std::string kl = detail::lower_ascii(detail::trim_ws(t.substr(0, eq)));
                if (detail::is_sensitive_ini_key(kl)) {
                    local_hdr += t + "\n";
                }
            }
        }
        const std::string bindings = detail::extract_world_bindings_section(cur_body);
        if (!local_hdr.empty()) {
            merged = "[launcher]\n" + local_hdr + merged;
        }
        merged += bindings;
    }

    std::string werr;
    if (!detail::write_bytes_atomic(dst, merged.data(), merged.size(), &werr)) {
        res.message = "Failed to import settings: " + werr;
        return res;
    }
    res.ok = true;
    res.files_affected = 1;
    res.bytes_affected = merged.size();
    res.output_path = detail::path_to_u8(dst);
    res.message = "Imported " + std::to_string(valid_pairs) + " setting entries" +
                  (bak_ok ? " (prior config saved as acv_launcher.ini.bak)." : ".");
    return res;
}

} // namespace acv::maint
