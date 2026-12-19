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
#include <cctype>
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
    static uint64_t seq = 0;
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
    const fs::path tmp = dst.parent_path() /
        (path_to_u8(dst.filename()) + ".tmp." + std::to_string(pid) + "." + std::to_string(++seq));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (err) *err = "Could not open temporary file for writing";
            return false;
        }
        if (nbytes > 0) out.write(static_cast<const char*>(data), static_cast<std::streamsize>(nbytes));
        out.flush();
        if (!out.good()) {
            out.close();
            fs::remove(tmp, ec);
            if (err) *err = "Write failed (check free disk space)";
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD le = GetLastError();
        fs::remove(tmp, ec);
        if (err) *err = "Atomic replace failed (Windows error " + std::to_string(le) + ")";
        return false;
    }
#else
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
    static uint64_t seq = 0;
#ifdef _WIN32
    const fs::path probe = check / (".overedv-wprobe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++seq));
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
    const std::string name = ".overedv-wprobe-" + std::to_string(getpid()) + "-" + std::to_string(++seq);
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
        // Scrub user home directory path prefixes (POSIX and Windows)
        auto scrub_prefix = [&](const std::string& pfx, char sep) {
            size_t p = 0;
            while ((p = line.find(pfx, p)) != std::string::npos) {
                const size_t u0 = p + pfx.size();
                size_t u1 = u0;
                while (u1 < line.size() && line[u1] != sep && line[u1] != '/' &&
                       line[u1] != '\\' && line[u1] != ' ' && line[u1] != '"' && line[u1] != '\'') {
                    ++u1;
                }
                if (u1 > u0) {
                    line.replace(u0, u1 - u0, "<user>");
                    p = u0 + 6;
                } else {
                    p = u0;
                }
            }
        };
        scrub_prefix(std::string("/") + "home/", '/');
        scrub_prefix(std::string("/") + "Users/", '/');
        scrub_prefix(std::string("C") + ":\\Users\\", '\\');
        scrub_prefix(std::string("c") + ":\\Users\\", '\\');
        scrub_prefix(std::string("C:/") + "Users/", '/');
        scrub_prefix(std::string("c:/") + "Users/", '/');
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
            close(fd);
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
    for (const char* rel : {"recomp", "obj", "spu-lifted", "loader", "gen", "unlock", "tmp",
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
    for (const char* rel : {"recomp", "obj", "spu-lifted", "loader", "gen", "unlock", "tmp",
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
            for (auto it = fs::recursive_directory_iterator(sp, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                const fs::path cur = it->path();
                if (detail::is_reparse_or_symlink(cur)) {
                    it.disable_recursion_pending();
                    continue;
                }
                const fs::path rel = fs::relative(cur, src, ec);
                if (ec) continue;
                const fs::path outp = dst / rel;
                if (it->is_directory(ec)) {
                    fs::create_directories(outp, ec);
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
        }
    }

    // Rewrite internal old_dir prefixes inside dst/gamedata/acv_paths.env
    const fs::path env_file = dst / "gamedata" / "acv_paths.env";
    if (fs::is_regular_file(env_file, ec)) {
        std::ifstream in(env_file, std::ios::binary);
        std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        const fs::path src_c = fs::weakly_canonical(src, ec);
        const fs::path dst_c = fs::weakly_canonical(dst, ec);
        const std::string old_s = detail::path_to_u8(ec ? src : src_c);
        const std::string new_s = detail::path_to_u8(ec ? dst : dst_c);
        if (!old_s.empty() && old_s != new_s) {
            size_t pos = 0;
            while ((pos = txt.find(old_s, pos)) != std::string::npos) {
                txt.replace(pos, old_s.size(), new_s);
                pos += new_s.size();
            }
            std::string werr;
            (void)detail::write_bytes_atomic(env_file, txt.data(), txt.size(), &werr);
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
    bool has_sentinel = false;
    for (const char* m : {"gamedata", "work", "tools", "shader_cache", "setup",
                          "overedv_game.so", "overedv_game.dll", "build_manifest.json", "overedv.log"}) {
        if (fs::exists(dd / m, ec)) {
            has_sentinel = true;
            break;
        }
    }
    if (!has_sentinel) {
        if (reason) *reason = "Directory does not look like an OveredV data folder (no OveredV files found)";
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
    const fs::path gd = dd / "gamedata";
    std::error_code ec;
    std::vector<detail::ZipEntryIn> entries;

    for (const char* sub : {"savedata", "profiles"}) {
        const fs::path base = gd / sub;
        if (!fs::is_directory(base, ec) || detail::is_reparse_or_symlink(base)) continue;
        for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const fs::path cur = it->path();
            if (detail::is_reparse_or_symlink(cur)) {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            const fs::path rel = fs::relative(cur, gd, ec);
            if (ec) continue;
            std::string rel_s = detail::path_to_u8(rel);
            std::replace(rel_s.begin(), rel_s.end(), '\\', '/');
            std::ifstream in(cur, std::ios::binary);
            if (!in) {
                res.message = "Could not read save file for backup: " + rel_s;
                return res;
            }
            detail::ZipEntryIn ze;
            ze.name = rel_s;
            ze.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (!in.eof() && in.fail()) {
                res.message = "Read error while backing up: " + rel_s;
                return res;
            }
            res.bytes_affected += ze.bytes.size();
            entries.push_back(std::move(ze));
        }
    }
    if (entries.empty()) {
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
    // 2. Remove OveredV managed runtime/build/tool/cache/log artifacts
    for (const char* top : {"tools", "work", "shader_cache", "setup", "support",
                            "pso_blobs", "pso_manifest.bin", "d3d12_pso_cache.bin",
                            "overedv_game.so", "overedv_game.dll", "build_manifest.json",
                            "overedv.log", "overedv.prev.log",
                            "session_active.marker", "session_active.lock",
                            ".overedv_instance.lock", ".bootstrap.lock"}) {
        detail::remove_tree_safe(dd / top, res.files_affected, res.bytes_affected);
    }

    // 3. Remove managed gamedata items (preserving savedata/ & profiles/ if keep_saves)
    const fs::path gd = dd / "gamedata";
    std::error_code ec;
    if (fs::is_directory(gd, ec) && !detail::is_reparse_or_symlink(gd)) {
        for (const char* gitem : {"acv_paths.env", "acv_launcher.ini", "rpcn_account.ini",
                                  "dev_hdd0", "dev_hdd1", "PS3_GAME", "exdata",
                                  "world_launch_once", ".world_launch_once"}) {
            detail::remove_tree_safe(gd / gitem, res.files_affected, res.bytes_affected);
        }
        if (!opts.keep_saves) {
            for (const char* sitem : {"savedata", "profiles"}) {
                detail::remove_tree_safe(gd / sitem, res.files_affected, res.bytes_affected);
            }
        }
        // Remove gamedata/ only if now completely empty
        fs::remove(gd, ec);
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
                                               int expected_spu_schema = 5)
{
    namespace fs = std::filesystem;
    VerifyInstallResult res;
    const fs::path dd = detail::u8_to_path(data_dir_u8);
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

#ifdef _WIN32
    add_file_check("Game Module (overedv_game.dll)", dd / "overedv_game.dll", 1024u);
#else
    add_file_check("Game Module (overedv_game.so)", dd / "overedv_game.so", 1024u);
#endif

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
            // Strip spaces/newlines to match "abi":4 / "spu_schema":5 robustly
            std::string compact;
            compact.reserve(body.size());
            for (char c : body) {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') compact.push_back(c);
            }
            const bool abi_ok = compact.find("\"abi\":" + std::to_string(expected_abi)) != std::string::npos;
            const bool spu_ok = compact.find("\"spu_schema\":" + std::to_string(expected_spu_schema)) != std::string::npos;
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

    // Check acv_paths.env + PS3_VFS_ROOT/PS3_GAME/PARAM.SFO
    {
        VerifyItem env_item;
        env_item.name = "Disc Path Config (acv_paths.env)";
        VerifyItem sfo_item;
        sfo_item.name = "Game Disc Root (PS3_GAME/PARAM.SFO)";
        const fs::path envp = dd / "gamedata" / "acv_paths.env";
        std::error_code pec;
        std::string vfs_root;
        if (!fs::is_regular_file(envp, pec) || pec) {
            env_item.ok = false;
            env_item.detail = "MISSING";
            sfo_item.ok = false;
            sfo_item.detail = "UNKNOWN (no acv_paths.env)";
        } else {
            env_item.ok = true;
            env_item.detail = "OK";
            std::ifstream in(envp, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                line = detail::trim_ws(line);
                if (line.rfind("PS3_VFS_ROOT=", 0) == 0) {
                    vfs_root = detail::trim_ws(line.substr(13));
                    if (vfs_root.size() >= 2 &&
                        ((vfs_root.front() == '"' && vfs_root.back() == '"') ||
                         (vfs_root.front() == '\'' && vfs_root.back() == '\''))) {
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
           key_lower == "online_id";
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

    // Preserve local active_profile / online_id / [world_profile_bindings] and back up current INI.
    if (fs::is_regular_file(dst, ec) && !detail::is_reparse_or_symlink(dst)) {
        std::ifstream cur_in(dst, std::ios::binary);
        std::string cur_body((std::istreambuf_iterator<char>(cur_in)), std::istreambuf_iterator<char>());
        cur_in.close();
        fs::path bak = dst;
        bak += ".bak";
        std::string berr;
        (void)detail::write_bytes_atomic(bak, cur_body.data(), cur_body.size(), &berr);

        // Preserve local profile, online_id, and world_bind.* keys inside [launcher]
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
            if (t.rfind("active_profile=", 0) == 0 ||
                t.rfind("online_id=", 0) == 0 ||
                t.rfind("world_bind.", 0) == 0) {
                local_hdr += t + "\n";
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
    res.message = "Imported " + std::to_string(valid_pairs) +
                  " setting entries (prior config saved as acv_launcher.ini.bak).";
    return res;
}

} // namespace acv::maint
