#include "acv_diagnostics.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <sstream>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#endif
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
extern char** environ;
#endif

namespace acv {
namespace {
namespace fs = std::filesystem;
std::mutex last_run_crash_mtx;
LastRunCrashInfo last_run_crash;
fs::path path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string utf8(const fs::path& p) {
    auto s = p.u8string();
    return {s.begin(), s.end()};
}
unsigned long process_id() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}
bool alive(unsigned long pid) {
    if (!pid || pid > 0x7ffffffful) return false;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    DWORD code = 0;
    bool result = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return result;
#else
    return kill(static_cast<pid_t>(pid), 0) == 0;
#endif
}
#ifdef _WIN32
HANDLE g_session_lock = INVALID_HANDLE_VALUE;
bool try_acquire_session_lock(const fs::path& dir) {
    if (g_session_lock != INVALID_HANDLE_VALUE) { CloseHandle(g_session_lock); g_session_lock = INVALID_HANDLE_VALUE; }
    const fs::path p = dir / "session_active.lock";
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true; // Fail open on read-only/unusual fs
    OVERLAPPED ov{};
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
        CloseHandle(h);
        return false;
    }
    g_session_lock = h;
    return true;
}
void release_session_lock() {
    if (g_session_lock != INVALID_HANDLE_VALUE) { CloseHandle(g_session_lock); g_session_lock = INVALID_HANDLE_VALUE; }
}
#else
int g_session_lock_fd = -1;
bool try_acquire_session_lock(const fs::path& dir) {
    if (g_session_lock_fd >= 0) { close(g_session_lock_fd); g_session_lock_fd = -1; }
    const fs::path p = dir / "session_active.lock";
    int fd = open(p.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return true; // Fail open on read-only/unusual fs
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int e = errno;
        close(fd);
        return !(e == EWOULDBLOCK || e == EAGAIN);
    }
    g_session_lock_fd = fd;
    return true;
}
void release_session_lock() {
    if (g_session_lock_fd >= 0) { close(g_session_lock_fd); g_session_lock_fd = -1; }
}
#endif
// All diagnostics reads are bounded, regular-file-only, and never follow a final symlink.
std::string read_tail(const fs::path& p, std::size_t cap) {
    std::string out(cap, '\0');
#ifdef _WIN32
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER size{};
    if (!GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !GetFileSizeEx(h, &size)) { CloseHandle(h); return {}; }
    LARGE_INTEGER pos{};
    pos.QuadPart = std::max<LONGLONG>(0, size.QuadPart - static_cast<LONGLONG>(cap));
    DWORD got = 0;
    if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) ||
        !ReadFile(h, out.data(), static_cast<DWORD>(cap), &got, nullptr)) got = 0;
    CloseHandle(h);
    out.resize(got);
#else
    int fd = open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return {};
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return {}; }
    const off_t start = std::max<off_t>(0, st.st_size - static_cast<off_t>(cap));
    std::size_t used = 0;
    while (used < cap) {
        ssize_t n = pread(fd, out.data() + used, cap - used, start + static_cast<off_t>(used));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += static_cast<std::size_t>(n);
    }
    close(fd);
    out.resize(used);
#endif
    return out;
}
bool write_marker(const fs::path& dir, const std::string& text) {
    static std::atomic<unsigned long> seq{0};
    const std::string tmp = ".session-" + std::to_string(process_id()) + "-" + std::to_string(seq++) + ".tmp";
#ifdef _WIN32
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    const fs::path p = dir / tmp;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &count, nullptr) &&
              count == text.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok) ok = MoveFileExW(p.c_str(), (dir / "session_active.marker").c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) DeleteFileW(p.c_str());
    return ok;
#else
    int d = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    int fd = openat(d, tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { close(d); return false; }
    std::size_t used = 0;
    while (used < text.size()) {
        ssize_t n = write(fd, text.data() + used, text.size() - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += static_cast<std::size_t>(n);
    }
    bool ok = used == text.size() && fsync(fd) == 0;
    if (close(fd)) ok = false;
    if (ok) ok = renameat(d, tmp.c_str(), d, "session_active.marker") == 0;
    if (!ok) unlinkat(d, tmp.c_str(), 0);
    close(d);
    return ok;
#endif
}
std::string encode(const std::string& s) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}
}

std::string scrub_diagnostic_text(const std::string& text, const std::vector<std::string>& redact, std::size_t cap) {
    // Bound work before regex processing; redact before applying the output cap.
    std::string s;
    std::istringstream bounded(text.substr(0, 65536));
    std::string line;
    // Avoid regex stack exhaustion or quadratic scans on malicious/binary logs.
    while (std::getline(bounded, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!s.empty()) s += '\n';
        s += line.size() > 2048 ? "[oversized diagnostic line omitted]" : line;
    }
    if (!text.empty() && text.back() == '\n') s += '\n';
    for (const auto& value : redact) {
        if (value.empty()) continue;
        std::size_t pos = 0;
        while ((pos = s.find(value, pos)) != std::string::npos) {
            s.replace(pos, value.size(), "<REDACTED>"); pos += 10;
        }
    }
    const auto replace = [&](const char* pattern, const char* replacement) {
        try {
            s = std::regex_replace(s, std::regex(pattern, std::regex::icase), replacement);
        } catch (const std::regex_error&) {
        }
    };
    replace("(/home/|/Users/|/run" "/media/|/media/)[^/\\s\\r\\n\"']+([/])", "<HOME>/");
    replace("(/home/|/Users/|/run" "/media/|/media/)[^/\\s\\r\\n\"']+(?=$|[\\s\"'`])", "<HOME>");
    replace(R"([A-Z]:[\\/]Users[\\/][^\\/\s\r\n"']+([\\/]))", "<HOME>/");
    replace(R"([A-Z]:[\\/]Users[\\/][^\\/\s\r\n"']+(?=$|[\s"'`]))", "<HOME>");
    replace(R"(((?:password|token|rpcn_password|rpcn_token|ps3_rif_key|cookie|set-cookie)\s*[:=]\s*|"[^"]*(?:password|token|cookie)[^"]*"\s*:\s*"?|--(?:password|token)\s+|Authorization\s*:\s*)[^\r\n",}]*)", "$1<REDACTED>");
    replace(R"([A-Z0-9._%+\-]+@[A-Z0-9.\-]+\.[A-Z]{2,})", "<EMAIL>");
    replace(R"(\?[^\s<>"']*)", "?<REDACTED>");
    // IPv4 tokens, preserving the two diagnostic local addresses.
    try {
        const std::regex ipv4(R"(\b[0-9]{1,3}(?:\.[0-9]{1,3}){3}\b)");
        std::string ipout;
        std::size_t cursor = 0;
        for (std::sregex_iterator i(s.begin(), s.end(), ipv4), end; i != end; ++i) {
            ipout.append(s, cursor, static_cast<std::size_t>(i->position()) - cursor);
            const std::string ip = i->str();
            ipout += (ip == "127.0.0.1" || ip == "0.0.0.0") ? ip : "<IP>";
            cursor = static_cast<std::size_t>(i->position() + i->length());
        }
        ipout.append(s, cursor, std::string::npos); s.swap(ipout);
    } catch (const std::regex_error&) {
    }
    // Redact bracketed IPv6 (must contain at least one colon so tags like [D3D12] survive),
    // compressed (::) IPv6, and full (>=4 colon) IPv6 literals,
    // without corrupting HH:MM:SS timestamps or C++ scope identifiers like std::runtime_error.
    replace(R"(\[[0-9a-f]*:[0-9a-f:]+(?:%[a-z0-9._-]+)?\])", "<IP>");
    replace(R"((^|[^A-Za-z0-9_])(?:[0-9a-f]{1,4}:){1,7}:[0-9a-f:.]*(?:%[a-z0-9._-]+)?(?=$|[^A-Za-z0-9_]))", "$1<IP>");
    replace(R"((^|[^A-Za-z0-9_])::[0-9a-f]{1,4}(?::[0-9a-f:.]*)?(?:%[a-z0-9._-]+)?(?=$|[^A-Za-z0-9_]))", "$1<IP>");
    replace(R"((^|[^A-Za-z0-9_])(?:[0-9a-f]{1,4}:){3,7}[0-9a-f]{1,4}(?:%[a-z0-9._-]+)?(?=$|[^A-Za-z0-9_]))", "$1<IP>");
    // Strip terminal/control sequences and retain ASCII for safe clipboard/URL use.
    replace("\x1b\\[[0-9;]*[A-Za-z]", "");
    for (char& c : s) if ((static_cast<unsigned char>(c) < 32 && c != '\n' && c != '\t') || static_cast<unsigned char>(c) >= 127) c = ' ';
    if (s.size() > cap) s.resize(cap);
    return s;
}

std::string build_github_bug_report_url(const std::string& version, const std::string& os,
                                      const std::string& logs, const std::vector<std::string>& redact) {
    std::string url = "https://github.com/shameless-vibecoder/OveredV/issues/new?template=bug_report.yml&version=" +
        encode(scrub_diagnostic_text(version, redact, 100)) + "&os=" + encode(scrub_diagnostic_text(os, redact, 100)) + "&logs=";
    const std::string safe = scrub_diagnostic_text(logs, redact, 3600);
    for (char c : safe) {
        std::string piece = encode(std::string(1, c));
        if (url.size() + piece.size() > 1950) break;
        url += piece;
    }
    return url;
}

#ifndef _WIN32
namespace
{
bool detached_open(const std::string &raw_target)
{
    // Prepare everything before fork; child only uses async-signal-safe operations.
    std::vector<std::string> entries;
    const char* marker = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
    const char* original = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
    const char* orig_home = std::getenv("APPIMAGE_ORIGINAL_HOME");
    for (char** e = environ; *e; ++e) {
        if ((marker || std::getenv("APPIMAGE") || std::getenv("APPDIR")) &&
            std::strncmp(*e, "LD_LIBRARY_PATH=", 16) == 0)
            continue;
        if (std::strncmp(*e, "APPIMAGE=", 9) == 0 || std::strncmp(*e, "APPDIR=", 7) == 0 ||
            std::strncmp(*e, "ARGV0=", 6) == 0 || std::strncmp(*e, "OVEREDV_", 8) == 0 ||
            std::strncmp(*e, "PS3_RIF_KEY=", 12) == 0)
            continue;
        if (orig_home && *orig_home && std::strncmp(*e, "HOME=", 5) == 0)
            continue;
        if (std::strncmp(*e, "RPCN_PASSWORD=", 14) == 0 || std::strncmp(*e, "RPCN_TOKEN=", 11) == 0) continue;
        entries.emplace_back(*e);
    }
    if (orig_home && *orig_home) entries.emplace_back(std::string("HOME=") + orig_home);
    if (marker && std::strcmp(marker, "1") == 0 && original) entries.emplace_back(std::string("LD_LIBRARY_PATH=") + original);
    std::vector<char*> env;
    for (auto& e : entries) env.push_back(e.data());
    env.push_back(nullptr);
    std::string target = raw_target;
    long fd_limit = sysconf(_SC_OPEN_MAX);
    if (fd_limit < 0 || fd_limit > 4096) fd_limit = 4096;
    int errors[2];
    if (pipe2(errors, O_CLOEXEC) != 0)
        return false;
    // Ensure the error channel survives even when the caller closed standard fds.
    for (int& fd : errors) {
        if (fd < 3) {
            int replacement = fcntl(fd, F_DUPFD_CLOEXEC, 3);
            if (replacement < 0)
            {
                close(errors[0]);
                close(errors[1]);
                return false;
            }
            close(fd); fd = replacement;
        }
    }
    int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (null_fd < 0)
    {
        close(errors[0]);
        close(errors[1]);
        return false;
    }
    pid_t pid = fork();
    if (pid == 0) {
        close(errors[0]);
        if (setsid() >= 0) {
            pid_t grandchild = fork();
            if (grandchild > 0) _exit(0);
            if (grandchild == 0) {
                for (int fd = 0; fd < 3; ++fd) {
                    if (dup2(null_fd, fd) < 0) {
                        const char failure = 1;
                        (void)!write(errors[1], &failure, 1);
                        _exit(127);
                    }
                }
                for (int fd = 3; fd < fd_limit; ++fd) if (fd != errors[1]) close(fd);
#if defined(__linux__) && defined(SYS_close_range)
                if (errors[1] >= fd_limit) {
                    (void)syscall(SYS_close_range, static_cast<unsigned>(fd_limit),
                                  static_cast<unsigned>(errors[1] - 1), 0u);
                    (void)syscall(SYS_close_range, static_cast<unsigned>(errors[1] + 1), ~0u, 0u);
                } else {
                    (void)syscall(SYS_close_range, static_cast<unsigned>(fd_limit), ~0u, 0u);
                }
#endif
                environ = env.data();
                char* args[] = {const_cast<char*>("xdg-open"), target.data(), nullptr};
                execvp(args[0], args);
            }
        }
        const char failure = 1;
        (void)!write(errors[1], &failure, 1);
        _exit(127);
    }
    close(errors[1]); close(null_fd);
    if (pid < 0)
    {
        close(errors[0]);
        return false;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    char failure = 0;
    ssize_t count;
    do { count = read(errors[0], &failure, 1); } while (count < 0 && errno == EINTR);
    close(errors[0]);
    return count == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
} // namespace
#endif

bool open_steamos_virtual_keyboard()
{
#ifdef _WIN32
    return false;
#else
    const char *steam = std::getenv("SteamGamepadUI");
    if (!steam || std::strcmp(steam, "1") != 0)
        return false;
    return detached_open("steam://open/keyboard");
#endif
}

OpenFolderResult open_folder_external(const std::string &dir, bool game_mode)
try
{
    if (dir.empty() || dir.size() > 4096 || dir.find_first_of(std::string("\0\r\n", 3)) != std::string::npos)
        return OpenFolderResult::InvalidPath;
    std::string lower = dir;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.starts_with("http://") || lower.starts_with("https://") || lower.starts_with("file://"))
        return OpenFolderResult::InvalidPath;
    std::error_code ec;
    fs::path absolute = fs::absolute(path(dir), ec);
    if (ec || !fs::is_directory(absolute, ec) || ec)
        return OpenFolderResult::InvalidPath;
    const char *steam = std::getenv("SteamGamepadUI");
    if (game_mode || (steam && std::strcmp(steam, "1") == 0) || std::getenv("GAMESCOPE_WAYLAND_DISPLAY"))
        return OpenFolderResult::CopiedForGameMode;
#ifdef _WIN32
    return reinterpret_cast<INT_PTR>(
               ShellExecuteW(nullptr, L"explore", absolute.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32
               ? OpenFolderResult::Opened
               : OpenFolderResult::Failed;
#else
    return detached_open(absolute.string()) ? OpenFolderResult::Opened : OpenFolderResult::Failed;
#endif
}
catch (const fs::filesystem_error &)
{
    return OpenFolderResult::InvalidPath;
}

LastRunCrashInfo diagnostics_begin_session(const std::string& data_dir, const std::string& version) {
    LastRunCrashInfo result;
    if (data_dir.empty()) return result;
    const fs::path dir = path(data_dir), marker = dir / "session_active.marker";
    const char* reexec = std::getenv("ACV_INTERNAL_REEXEC");
    bool intentional = reexec && std::strcmp(reexec, "1") == 0;
    if (intentional) {
#ifdef _WIN32
        _putenv_s("ACV_INTERNAL_REEXEC", "");
#else
        unsetenv("ACV_INTERNAL_REEXEC");
#endif
    }
    if (!try_acquire_session_lock(dir)) {
        std::lock_guard<std::mutex> lk(last_run_crash_mtx);
        last_run_crash = result;
        return result;
    }
    std::error_code ec;
    if (!intentional && fs::symlink_status(marker, ec).type() != fs::file_type::not_found && !ec) {
        std::istringstream input(read_tail(marker, 4096));
        unsigned long pid = 0;
        long long start_epoch = 0;
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.starts_with("pid=")) {
                try { std::size_t n = 0; auto value = line.substr(4); pid = std::stoul(value, &n); if (n != value.size()) pid = 0; } catch (...) { pid = 0; }
            }
            if (line.starts_with("start=")) {
                try { std::size_t n = 0; auto value = line.substr(6); start_epoch = std::stoll(value, &n); if (n != value.size()) start_epoch = 0; } catch (...) { start_epoch = 0; }
            }
            if (line.starts_with("version=")) result.prev_version = scrub_diagnostic_text(line.substr(8), {}, 100);
        }
        // A live sibling owns the shared marker. Leave it intact, including on clean exit.
        if (pid != process_id() && alive(pid)) {
            release_session_lock();
            std::lock_guard<std::mutex> lk(last_run_crash_mtx);
            last_run_crash = result;
            return result;
        }
        result.crashed = true;
        fs::path log = dir / "overedv.prev.log";
        if (fs::symlink_status(log, ec).type() == fs::file_type::not_found) log = dir / "overedv.log";
        bool log_fresh = true;
        if (start_epoch > 60) {
            std::error_code mt_ec;
            const auto wt = fs::last_write_time(log, mt_ec);
            if (!mt_ec) {
                const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                    wt - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
                const auto mtime_epoch = static_cast<long long>(std::chrono::system_clock::to_time_t(sctp));
                if (mtime_epoch + 5 < start_epoch) log_fresh = false;
            }
        }
        result.log_path = utf8(log);
        if (log_fresh) {
            std::string tail = read_tail(log, 16384);
            std::istringstream lines(tail);
            std::vector<std::string> all;
            while (std::getline(lines, line)) all.push_back(line);
            std::string summary;
            try {
                const std::regex error("signal|fatal|error|panic|assert|exception|exit", std::regex::icase);
                // Preserve the recent tail first so earlier errors cannot crowd it out.
                for (std::size_t i = 0; i < all.size(); ++i)
                    if (i + 20 >= all.size()) summary += all[i] + "\n";
                for (std::size_t i = 0; i + 20 < all.size(); ++i)
                    if (std::regex_search(all[i], error)) summary += all[i] + "\n";
            } catch (const std::regex_error&) {
                for (std::size_t i = (all.size() > 20 ? all.size() - 20 : 0); i < all.size(); ++i)
                    summary += all[i] + "\n";
            }
            result.scrubbed_summary = scrub_diagnostic_text(summary);
        }
    }
    std::string safe_version = version.substr(0, 100);
    for (char& c : safe_version) if (c == '\n' || c == '\r') c = ' ';
    (void)write_marker(dir, "pid=" + std::to_string(process_id()) + "\nversion=" + safe_version + "\nstart=" +
        std::to_string(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now())) + "\n");
    {
        std::lock_guard<std::mutex> lk(last_run_crash_mtx);
        last_run_crash = result;
    }
    return result;
}
LastRunCrashInfo diagnostics_last_run_crash_info() {
    std::lock_guard<std::mutex> lk(last_run_crash_mtx);
    return last_run_crash;
}
void diagnostics_dismiss_crash() {
    std::lock_guard<std::mutex> lk(last_run_crash_mtx);
    last_run_crash.crashed = false;
}
void diagnostics_end_session_clean(const std::string& data_dir) {
    if (data_dir.empty()) return;
    const fs::path marker = path(data_dir) / "session_active.marker";
    const std::string contents = read_tail(marker, 4096);
    const std::string pid_prefix = "pid=" + std::to_string(process_id());
    if (contents.starts_with(pid_prefix + "\n") || contents.starts_with(pid_prefix + "\r\n")) {
        std::error_code ec;
        fs::remove(marker, ec);
    }
    release_session_lock();
}

namespace {
bool is_key_diagnostic_line(const std::string& line) {
    if (line.empty()) return false;
    static const char* const kNeedles[] = {
        "[OveredV]", "[cellAudio]", "flashMP3", "cellMP3Decoder", "Multistream:",
        "[D3D12]", "PSO FAIL", "Device removed", "DXGI_ERROR",
        "[boot]", "[prx]", "Dantelion2 Panic", "DL_PANIC",
        "UNRES-guest", "ERROR:", "FATAL", "[acv-world]", "[acvd-world]",
    };
    for (const char* needle : kNeedles) {
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}

std::string scrub_large_log(const std::string& raw, const std::vector<std::string>& redact) {
    // Preserve both boot init (first 128 KB) and recent tail (last 384 KB) if log > 512 KB.
    constexpr std::size_t kHeadCap = 131072;
    constexpr std::size_t kTailCap = 393216;
    std::string combined;
    if (raw.size() <= kHeadCap + kTailCap) {
        combined = raw;
    } else {
        combined.reserve(kHeadCap + kTailCap + 64);
        combined.append(raw, 0, kHeadCap);
        combined += "\n... [middle truncated for bug report] ...\n";
        combined.append(raw, raw.size() - kTailCap, kTailCap);
    }
    // Scrub in 32 KB line-aligned chunks so scrub_diagnostic_text's 64 KB cap never truncates.
    std::string out;
    out.reserve(combined.size());
    std::size_t pos = 0;
    while (pos < combined.size()) {
        std::size_t end = std::min(combined.size(), pos + static_cast<std::size_t>(32768));
        if (end < combined.size()) {
            const std::size_t nl = combined.rfind('\n', end);
            if (nl != std::string::npos && nl > pos) end = nl + 1;
        }
        std::string chunk = scrub_diagnostic_text(combined.substr(pos, end - pos), redact, 65536);
        if (!out.empty() && !chunk.empty() && out.back() != '\n') out += '\n';
        out += chunk;
        pos = end;
    }
    return out;
}

std::string read_whole_file_capped(const fs::path& p, std::size_t max_bytes = 2u * 1024u * 1024u) {
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz == 0) return {};
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    if (sz <= max_bytes) {
        std::string buf(static_cast<std::size_t>(sz), '\0');
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        buf.resize(static_cast<std::size_t>(in.gcount()));
        return buf;
    }
    // Larger than 2 MB: read first 128 KB + last 384 KB directly.
    constexpr std::size_t kHead = 131072;
    constexpr std::size_t kTail = 393216;
    std::string head(kHead, '\0');
    in.read(head.data(), static_cast<std::streamsize>(kHead));
    head.resize(static_cast<std::size_t>(in.gcount()));
    in.seekg(static_cast<std::streamoff>(sz - kTail), std::ios::beg);
    std::string tail(kTail, '\0');
    in.read(tail.data(), static_cast<std::streamsize>(kTail));
    tail.resize(static_cast<std::size_t>(in.gcount()));
    return head + "\n... [middle truncated for bug report] ...\n" + tail;
}

fs::path pick_report_export_dir(const fs::path& fallback_dir) {
    std::error_code ec;
#ifdef _WIN32
    if (const char* up = std::getenv("USERPROFILE"); up && up[0]) {
        fs::path desk = path(up) / "Desktop";
        if (fs::is_directory(desk, ec)) return desk;
    }
#else
    if (const char* home = std::getenv("HOME"); home && home[0]) {
        fs::path desk = path(home) / "Desktop";
        if (fs::is_directory(desk, ec)) return desk;
    }
#endif
    return fallback_dir;
}
} // namespace

BugReportLogExport diagnostics_export_bug_report_log(
    const std::string& log_path,
    const std::string& prev_log_path,
    const std::string& summary_header,
    const std::vector<std::string>& redact) {
    BugReportLogExport out;
    const fs::path lp = log_path.empty() ? fs::path{} : path(log_path);
    const fs::path plp = prev_log_path.empty() ? fs::path{} : path(prev_log_path);
    std::string raw = !lp.empty() ? read_whole_file_capped(lp) : std::string{};
    if (raw.empty() && !plp.empty()) raw = read_whole_file_capped(plp);

    if (!raw.empty()) {
        std::istringstream iss(raw);
        std::string line, prev_line, excerpt;
        int count = 0;
        while (std::getline(iss, line) && count < 36 && excerpt.size() < 2400) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!is_key_diagnostic_line(line) || line == prev_line) continue;
            prev_line = line;
            if (!excerpt.empty()) excerpt += '\n';
            excerpt += line;
            ++count;
        }
        if (!excerpt.empty()) {
            out.key_excerpt = scrub_diagnostic_text(excerpt, redact, 2200);
        }
    }

    fs::path fallback = !lp.empty() ? lp.parent_path() : (!plp.empty() ? plp.parent_path() : fs::path{});
    fs::path dest_dir = pick_report_export_dir(fallback);
    if (!dest_dir.empty()) {
        fs::path dest = dest_dir / "overedv_bug_report.log";
        std::ofstream f(dest, std::ios::binary | std::ios::trunc);
        if (!f && dest_dir != fallback && !fallback.empty()) {
            dest_dir = fallback;
            dest = dest_dir / "overedv_bug_report.log";
            f.open(dest, std::ios::binary | std::ios::trunc);
        }
        if (f) {
            f << "=== OveredV Scrubbed Bug Report ===\n";
            if (!summary_header.empty()) f << scrub_diagnostic_text(summary_header, redact, 12000) << "\n";
            if (!raw.empty()) {
                f << "\n=== overedv.log (scrubbed) ===\n" << scrub_large_log(raw, redact) << "\n";
            }
            if (!plp.empty() && plp != lp) {
                std::string prev_tail = read_tail(plp, 65536);
                if (!prev_tail.empty()) {
                    f << "\n=== overedv.prev.log tail (scrubbed) ===\n"
                      << scrub_large_log(prev_tail, redact) << "\n";
                }
            }
            f.flush();
            if (f.good()) {
#ifdef _WIN32
                auto u8p = dest.u8string();
                auto u8d = dest_dir.u8string();
                out.exported_path.assign(reinterpret_cast<const char*>(u8p.data()), u8p.size());
                out.exported_dir.assign(reinterpret_cast<const char*>(u8d.data()), u8d.size());
#else
                out.exported_path = dest.string();
                out.exported_dir = dest_dir.string();
#endif
            }
        }
    }
    return out;
}
} // namespace acv
