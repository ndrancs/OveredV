#include "acv_updater.h"
#include "acv_update_archive.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace acv {
namespace {
constexpr std::size_t max_response = 128U * 1024U;
constexpr std::string_view release_prefix = "https://github.com/shameless-vibecoder/OveredV/";
#ifndef _WIN32
constexpr const char* api_url = "https://api.github.com/repos/shameless-vibecoder/OveredV/"
                                "releases?per_page=5";
#endif
using Clock = std::chrono::steady_clock;
std::filesystem::path utf8_path(const std::string& value) {
    return std::filesystem::path(std::u8string(value.begin(), value.end()));
}
std::string path_utf8(const std::filesystem::path& value) {
    auto bytes = value.u8string();
    return std::string(bytes.begin(), bytes.end());
}

bool digit(char c) { return c >= '0' && c <= '9'; }
bool alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
int lexical(std::string_view a, std::string_view b) {
    return a < b ? -1 : (a > b ? 1 : 0);
}
bool numeric(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) if (!digit(c)) return false;
    return true;
}
int number_compare(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return lexical(a, b);
}
struct Version {
    std::array<std::string_view, 3> core;
    std::vector<std::string_view> pre;
};
bool identifiers(std::string_view s, bool prerelease,
                 std::vector<std::string_view>& out) {
    for (;;) {
        const auto dot = s.find('.');
        const auto part = s.substr(0, dot);
        if (part.empty()) return false;
        for (char c : part) if (!alpha(c) && !digit(c) && c != '-') return false;
        if (prerelease && numeric(part) && part.size() > 1 && part.front() == '0')
            return false;
        out.push_back(part);
        if (dot == std::string_view::npos) return true;
        s.remove_prefix(dot + 1);
    }
}
bool parse_version(std::string_view s, Version& v) {
    if (s.starts_with('v')) s.remove_prefix(1);
    const auto plus = s.find('+');
    if (plus != std::string_view::npos) {
        std::vector<std::string_view> build;
        if (!identifiers(s.substr(plus + 1), false, build)) return false;
        s = s.substr(0, plus);
    }
    const auto dash = s.find('-');
    if (dash != std::string_view::npos) {
        if (!identifiers(s.substr(dash + 1), true, v.pre)) return false;
        s = s.substr(0, dash);
    }
    for (std::size_t i = 0; i < v.core.size(); ++i) {
        const auto dot = s.find('.');
        if ((i < 2) == (dot == std::string_view::npos)) return false;
        const auto part = s.substr(0, dot);
        if (!numeric(part) || (part.size() > 1 && part.front() == '0')) return false;
        v.core[i] = part;
        if (i < 2) s.remove_prefix(dot + 1);
    }
    return true;
}

bool safe_url(std::string_view url) {
    const std::size_t scheme =
        url.starts_with("https://") ? 8U : (url.starts_with("http://") ? 7U : 0U);
    if (scheme == 0 || url.size() <= scheme || url.size() > 8192)
        return false;
    const auto host_end = url.find_first_of("/?#", scheme);
    const auto authority =
        url.substr(scheme, host_end == std::string_view::npos ? host_end : host_end - scheme);
    if (authority.empty() || authority.front() == ':' ||
        authority.find('@') != std::string_view::npos)
        return false;
    for (char character : url) {
        const auto c = static_cast<unsigned char>(character);
        if (c <= 0x20 || c >= 0x7f)
            return false;
        // Conservative ASCII URL alphabet. Ampersands are required by signed
        // GitHub CDN queries; all callers pass URLs without involving a shell.
        if (!alpha(static_cast<char>(c)) && !digit(static_cast<char>(c)) &&
            std::string_view("-._~:/?#%=+,&").find(static_cast<char>(c)) == std::string_view::npos)
            return false;
    }
    return true;
}

// Small, bounded recursive-descent JSON reader. Unknown fields are still fully
// validated; matching text inside nested objects or strings is never a field.
class Json {
  public:
    explicit Json(std::string_view input) : text_(input) {}
    bool release(std::string& tag, std::string& url) {
        if (!take('{'))
            return false;
        bool got_tag = false, got_url = false;
        if (!take('}')) {
            do {
                std::string key;
                if (!string(key) || !take(':'))
                    return false;
                if (key == "tag_name" || key == "html_url") {
                    bool& seen = key == "tag_name" ? got_tag : got_url;
                    if (seen || !string(key == "tag_name" ? tag : url))
                        return false;
                    seen = true;
                } else if (!value(1))
                    return false;
                if (take('}'))
                    break;
                if (!take(','))
                    return false;
            } while (true);
        }
        whitespace();
        return pos_ == text_.size() && got_tag && got_url && !tag.empty() &&
               url.starts_with(release_prefix) && safe_url(url);
    }
    bool releases(std::vector<ReleaseAssetInfo>& out) {
        if (take('[')) {
            if (!take(']'))
                for (;;) {
                    ReleaseAssetInfo r;
                    if (!release_info(r))
                        return false;
                    out.push_back(std::move(r));
                    if (take(']'))
                        break;
                    if (!take(','))
                        return false;
                }
        } else {
            ReleaseAssetInfo r;
            if (!release_info(r))
                return false;
            out.push_back(std::move(r));
        }
        whitespace();
        return pos_ == text_.size();
    }
    bool world_status(ServerLiveStatus& st) {
        if (!take('{'))
            return false;
        std::set<std::string> seen;
        bool got_enabled = false, got_online = false, got_fallback_pilots = false;
        bool enabled_val = false;
        int online_val = 0, fallback_val = 0;
        std::string notice_title;
        if (!take('}')) {
            for (;;) {
                std::string k;
                if (!string(k) || !take(':') || !seen.insert(k).second)
                    return false;
                if (k == "enabled") {
                    if (!boolean(enabled_val))
                        return false;
                    got_enabled = true;
                } else if (k == "online_pilots") {
                    if (!nonneg_int(online_val))
                        return false;
                    got_online = true;
                } else if (k == "total_pilots" || k == "active_sessions") {
                    int v = 0;
                    if (!nonneg_int(v))
                        return false;
                    if (!got_fallback_pilots || k == "total_pilots") {
                        fallback_val = v;
                        got_fallback_pilots = true;
                    }
                } else if (k == "announcement") {
                    whitespace();
                    if (pos_ < text_.size() && text_[pos_] == '{') {
                        take('{');
                        std::set<std::string> akeys;
                        if (!take('}')) {
                            for (;;) {
                                std::string ak;
                                if (!string(ak) || !take(':') || !akeys.insert(ak).second)
                                    return false;
                                if (ak == "title") {
                                    if (!string(notice_title))
                                        return false;
                                } else if (!value(2)) {
                                    return false;
                                }
                                if (take('}'))
                                    break;
                                if (!take(','))
                                    return false;
                            }
                        }
                    } else if (!value(1)) {
                        return false;
                    }
                } else if (!value(1)) {
                    return false;
                }
                if (take('}'))
                    break;
                if (!take(','))
                    return false;
            }
        }
        whitespace();
        if (pos_ != text_.size())
            return false;
        if (!got_enabled && !got_online && !got_fallback_pilots)
            return false;
        if (got_enabled) {
            st.world_known = true;
            st.world_available = enabled_val;
        }
        if (got_online || got_fallback_pilots) {
            st.pilot_count_known = true;
            st.online_pilots = got_online ? online_val : fallback_val;
        }
        if (!notice_title.empty())
            st.announcement_title = std::move(notice_title);
        return true;
    }

  private:
    bool nonneg_int(int& out) {
        whitespace();
        if (pos_ >= text_.size() || !digit(text_[pos_]))
            return false;
        const std::size_t start = pos_;
        long long acc = 0;
        while (pos_ < text_.size() && digit(text_[pos_])) {
            acc = acc * 10 + (text_[pos_] - '0');
            if (acc > 100000000LL)
                return false;
            ++pos_;
        }
        if ((pos_ - start) > 1 && text_[start] == '0')
            return false;
        if (pos_ < text_.size() && (text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E'))
            return false;
        out = static_cast<int>(acc);
        return true;
    }
    bool boolean(bool& b) {
        whitespace();
        for (auto v : {std::string_view("true"), std::string_view("false")})
            if (text_.substr(pos_, v.size()) == v) {
                pos_ += v.size();
                b = v == "true";
                return true;
            }
        return false;
    }
    bool release_info(ReleaseAssetInfo& r) {
        if (!take('{'))
            return false;
        std::set<std::string> seen;
        std::vector<std::pair<std::string, std::string>> assets;
        if (!take('}'))
            for (;;) {
                std::string k;
                if (!string(k) || !take(':') || !seen.insert(k).second)
                    return false;
                if (k == "tag_name") {
                    if (!string(r.tag))
                        return false;
                } else if (k == "html_url") {
                    if (!string(r.html_url))
                        return false;
                } else if (k == "draft") {
                    if (!boolean(r.draft))
                        return false;
                } else if (k == "prerelease") {
                    if (!boolean(r.prerelease))
                        return false;
                } else if (k == "assets") {
                    if (!take('['))
                        return false;
                    if (!take(']'))
                        for (;;) {
                            if (!take('{'))
                                return false;
                            std::string name, url;
                            std::set<std::string> keys;
                            if (!take('}'))
                                for (;;) {
                                    std::string a;
                                    if (!string(a) || !take(':') || !keys.insert(a).second)
                                        return false;
                                    if (a == "name") {
                                        if (!string(name))
                                            return false;
                                    } else if (a == "browser_download_url") {
                                        if (!string(url))
                                            return false;
                                    } else if (!value(3))
                                        return false;
                                    if (take('}'))
                                        break;
                                    if (!take(','))
                                        return false;
                                }
                            assets.emplace_back(name, url);
                            if (take(']'))
                                break;
                            if (!take(','))
                                return false;
                        }
                } else if (!value(1))
                    return false;
                if (take('}'))
                    break;
                if (!take(','))
                    return false;
            }
        for (const auto& [name, url] : assets) {
            std::string* dst = name == "OveredV-x86_64.AppImage" ? &r.linux_appimage_url
                               : name == "OveredV-win64.zip"     ? &r.win64_zip_url
                               : name == "SHA256SUMS.txt"        ? &r.sha256sums_url
                                                                 : nullptr;
            if (!dst)
                continue;
            const std::string expected =
                std::string(release_prefix) + "releases/download/" + r.tag + "/" + name;
            if (!dst->empty() || url != expected || !safe_url(url))
                return false;
            *dst = url;
        }
        return true;
    }
    std::string_view text_;
    std::size_t pos_ = 0;
    void whitespace() {
        while (pos_ < text_.size() &&
               std::string_view(" \t\r\n").find(text_[pos_]) != std::string_view::npos)
            ++pos_;
    }
    bool take(char c) {
        whitespace();
        if (pos_ == text_.size() || text_[pos_] != c) return false;
        ++pos_;
        return true;
    }
    bool hex4(std::uint32_t& result) {
        result = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos_ == text_.size()) return false;
            const char c = text_[pos_++];
            unsigned int n = 0;
            if (digit(c)) n = static_cast<unsigned int>(c - '0');
            else if (c >= 'a' && c <= 'f') n = static_cast<unsigned int>(c - 'a') + 10U;
            else if (c >= 'A' && c <= 'F') n = static_cast<unsigned int>(c - 'A') + 10U;
            else return false;
            result = result * 16U + n;
        }
        return true;
    }
    static void utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7f) out += static_cast<char>(cp);
        else {
            if (cp > 0xffff) out += static_cast<char>(0xf0U | (cp >> 18U));
            else if (cp > 0x7ff) out += static_cast<char>(0xe0U | (cp >> 12U));
            else out += static_cast<char>(0xc0U | (cp >> 6U));
            if (cp > 0xffff) out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3fU));
            if (cp > 0x7ff) out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3fU));
            out += static_cast<char>(0x80U | (cp & 0x3fU));
        }
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        out.clear();
        while (pos_ < text_.size()) {
            const auto c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos_ == text_.size()) return false;
                const char escape = text_[pos_++];
                switch (escape) {
                case '"': case '\\': case '/': out += escape; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (text_.substr(pos_, 2) != "\\u") return false;
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                        cp = 0x10000U + ((cp - 0xd800U) << 10U) + low - 0xdc00U;
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                    utf8(out, cp);
                    break;
                }
                default: return false;
                }
            } else if (c < 0x80) out += static_cast<char>(c);
            else {
                unsigned int remaining = 0;
                std::uint32_t cp = 0, minimum = 0;
                if (c >= 0xc2 && c <= 0xdf) { remaining = 1; cp = c & 0x1fU; minimum = 0x80; }
                else if (c >= 0xe0 && c <= 0xef) { remaining = 2; cp = c & 0x0fU; minimum = 0x800; }
                else if (c >= 0xf0 && c <= 0xf4) { remaining = 3; cp = c & 0x07U; minimum = 0x10000; }
                else return false;
                for (unsigned int i = 0; i < remaining; ++i) {
                    if (pos_ == text_.size()) return false;
                    const auto next = static_cast<unsigned char>(text_[pos_++]);
                    if ((next & 0xc0U) != 0x80U) return false;
                    cp = (cp << 6U) | (next & 0x3fU);
                }
                if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
                    return false;
                utf8(out, cp);
            }
        }
        return false;
    }
    bool value(unsigned int depth) {
        if (depth > 64) return false;
        whitespace();
        if (pos_ == text_.size()) return false;
        if (text_[pos_] == '"') { std::string ignored; return string(ignored); }
        if (take('{')) {
            if (take('}')) return true;
            do {
                std::string key;
                if (!string(key) || !take(':') || !value(depth + 1)) return false;
                if (take('}')) return true;
            } while (take(','));
            return false;
        }
        if (take('[')) {
            if (take(']')) return true;
            do {
                if (!value(depth + 1)) return false;
                if (take(']')) return true;
            } while (take(','));
            return false;
        }
        for (std::string_view literal : {"true", "false", "null"}) {
            if (text_.substr(pos_, literal.size()) == literal) {
                pos_ += literal.size();
                return true;
            }
        }
        if (text_[pos_] == '-') ++pos_;
        if (pos_ == text_.size() || !digit(text_[pos_])) return false;
        if (text_[pos_] == '0') ++pos_;
        else while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            const auto start = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (start == pos_) return false;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const auto start = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (start == pos_) return false;
        }
        return true;
    }
};

#ifdef _WIN32
struct InternetHandle {
    HINTERNET handle;
    explicit InternetHandle(HINTERNET h) : handle(h) {}
    ~InternetHandle() { if (handle) WinHttpCloseHandle(handle); }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
};
bool fetch(std::string& body, const std::atomic<bool>& stop) {
    HINTERNET raw = WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!raw) raw = WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    InternetHandle session(raw);
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 3000, 3000, 3000, 3000))
        return false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS,
                          &protocols, sizeof(protocols))) return false;
    InternetHandle connection(WinHttpConnect(session.handle, L"api.github.com",
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection.handle || stop.load()) return false;
    InternetHandle request(WinHttpOpenRequest(connection.handle, L"GET",
        L"/repos/shameless-vibecoder/OveredV/releases?per_page=5", nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.handle) return false;
    DWORD redirect = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE,
                          &redirect, sizeof(redirect))) return false;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    if (stop.load() || !WinHttpSendRequest(request.handle,
            L"Accept: application/vnd.github+json\r\n", static_cast<DWORD>(-1L),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || stop.load() ||
        !WinHttpReceiveResponse(request.handle, nullptr)) return false;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE |
                            WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200)
        return false;
    std::array<char, 4096> buffer{};
    while (!stop.load() && Clock::now() < deadline) {
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) return false;
        if (read == 0) return true;
        if (read > max_response - body.size()) return false;
        body.append(buffer.data(), read);
    }
    return false;
}
#else
// Prepare the environment before fork: no allocator or setenv calls in children
// of this multithreaded process. Match overedv_setup_gui.cpp's AppImage contract.
struct HostEnvironment {
    std::vector<std::string> entries;
    std::vector<char*> pointers;
    HostEnvironment() {
        const char* marker = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
        const char* original = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
        std::string resolved_home;
        if (const char* env_orig = std::getenv("APPIMAGE_ORIGINAL_HOME"); env_orig && *env_orig) {
            resolved_home = env_orig;
        } else if (const char* cur_home = std::getenv("HOME");
                   cur_home && std::string_view(cur_home).ends_with(".home")) {
            // AppImage type2-runtime rewrites HOME to <AppImage>.home without setting
            // APPIMAGE_ORIGINAL_HOME; recover the real user home via passwd entry so
            // xdg-open launches the user's real browser profile instead of a blank one.
            struct passwd pwd{}, *res = nullptr;
            char pwbuf[4096];
            if (getpwuid_r(getuid(), &pwd, pwbuf, sizeof(pwbuf), &res) == 0 &&
                res && res->pw_dir && *res->pw_dir) {
                resolved_home = res->pw_dir;
            }
        }
        const char* orig_home = resolved_home.empty() ? nullptr : resolved_home.c_str();
        for (char** e = environ; *e; ++e) {
            std::string_view sv(*e);
            if (marker && sv.starts_with("LD_LIBRARY_PATH=")) continue;
            if (sv.starts_with("RPCN_PASSWORD=") || sv.starts_with("RPCN_TOKEN=") ||
                sv.starts_with("PS3_RIF_KEY=") || sv.starts_with("OVEREDV_") ||
                sv.starts_with("APPIMAGE=") || sv.starts_with("APPDIR=") ||
                sv.starts_with("ARGV0=")) continue;
            if (orig_home && *orig_home && sv.starts_with("HOME=")) continue;
            entries.emplace_back(*e);
        }
        if (orig_home && *orig_home)
            entries.emplace_back(std::string("HOME=") + orig_home);
        if (marker && std::strcmp(marker, "1") == 0 && original && *original)
            entries.emplace_back(std::string("LD_LIBRARY_PATH=") + original);
        for (auto& entry : entries) pointers.push_back(entry.data());
        pointers.push_back(nullptr);
    }
};
// Keep bookkeeping descriptors out of stdin/stdout/stderr, even when the host
// application started with one or more standard descriptors closed.
int private_fd(int fd) {
    if (fd < 0 || fd > STDERR_FILENO) return fd;
    const int moved = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    close(fd);
    return moved;
}
bool make_pipe(int (&fds)[2]) {
    if (pipe(fds) != 0) return false;
    fds[0] = private_fd(fds[0]);
    fds[1] = private_fd(fds[1]);
    if (fds[0] < 0 || fds[1] < 0) {
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        return false;
    }
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) == -1 ||
        fcntl(fds[1], F_SETFD, FD_CLOEXEC) == -1) {
        close(fds[0]); close(fds[1]); return false;
    }
    return true;
}
bool redirect_fd(int from, int to) {
    if (from == to) return fcntl(to, F_SETFD, 0) != -1;
    return dup2(from, to) != -1;
}
pid_t wait_child(pid_t pid, int* status, int options) {
    pid_t result;
    do { result = waitpid(pid, status, options); } while (result < 0 && errno == EINTR);
    return result;
}
bool fetch(std::string& body, const std::atomic<bool>& stop) {
    HostEnvironment environment;
    int fds[2];
    if (!make_pipe(fds)) return false;
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null_fd < 0) { close(fds[0]); close(fds[1]); return false; }
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        if (!redirect_fd(fds[1], STDOUT_FILENO) ||
            !redirect_fd(null_fd, STDIN_FILENO) || !redirect_fd(null_fd, STDERR_FILENO))
            _exit(127);
        if (fds[1] > STDERR_FILENO) close(fds[1]);
        if (null_fd > STDERR_FILENO) close(null_fd);
        for (int fd = 3; fd < 1024; ++fd) close(fd);
        environ = environment.pointers.data();
        const char* args[] = {"curl", "-q", "-fsS", "--proto", "=https", "--tlsv1.2",
            "--connect-timeout", "3", "--max-time", "4",
            "-A", "OveredV-Updater", "-H", "Accept: application/vnd.github+json", api_url, nullptr};
        execvp(args[0], const_cast<char* const*>(args));
        _exit(127);
    }
    close(fds[1]); close(null_fd);
    if (pid < 0) { close(fds[0]); return false; }
    bool ok = fcntl(fds[0], F_SETFL, O_NONBLOCK) != -1;
    bool eof = false, reaped = false, owned = true;
    int status = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    std::array<char, 4096> buffer{};
    while (ok && !stop.load() && Clock::now() < deadline) {
        if (!eof) {
            pollfd descriptor{fds[0], POLLIN, 0};
            const int ready = poll(&descriptor, 1, 25);
            if (ready < 0 && errno != EINTR) { ok = false; break; }
            if (ready > 0) {
                const ssize_t count = read(fds[0], buffer.data(), buffer.size());
                if (count > 0) {
                    const auto bytes = static_cast<std::size_t>(count);
                    if (bytes > max_response - body.size()) { ok = false; break; }
                    body.append(buffer.data(), bytes);
                } else if (count == 0) eof = true;
                else if (errno != EINTR && errno != EAGAIN) { ok = false; break; }
            }
        } else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!reaped) {
            const pid_t result = wait_child(pid, &status, WNOHANG);
            if (result == pid) reaped = true;
            else if (result < 0) {
                // A host SIGCHLD handler may have reaped the child. Never signal
                // that PID after ownership has been lost; it could be reused.
                owned = false;
                ok = false;
                break;
            }
        }
        if (eof && reaped) break;
    }
    close(fds[0]);
    if (!reaped && owned) {
        kill(pid, SIGKILL);
        reaped = wait_child(pid, &status, 0) == pid;
    }
    return ok && !stop.load() && eof && reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

struct Updater {
    std::mutex lifecycle;
    std::mutex status_mutex;
    UpdateStatus status;
    std::atomic<bool> stop{false};
    bool started = false;
    std::atomic<bool> installer_active{false};
    std::atomic<bool> install_stop{false};
    std::thread worker;
    std::thread installer;
    void shutdown() {
        std::lock_guard lock(lifecycle);
        stop.store(true);
        install_stop.store(true);
        if (worker.joinable())
            worker.join();
        if (installer.joinable())
            installer.join();
    }
    ~Updater() { shutdown(); }
};
Updater& updater() {
    static Updater instance;
    return instance;
}
} // namespace

int updater_compare_versions(const std::string& a, const std::string& b) {
    Version av, bv;
    const bool a_valid = parse_version(a, av), b_valid = parse_version(b, bv);
    if (!a_valid || !b_valid) {
        if (a_valid != b_valid) return a_valid ? 1 : -1;
        return lexical(a, b);
    }
    for (std::size_t i = 0; i < av.core.size(); ++i) {
        const int comparison = number_compare(av.core[i], bv.core[i]);
        if (comparison != 0) return comparison;
    }
    if (av.pre.empty() != bv.pre.empty()) return av.pre.empty() ? 1 : -1;
    for (std::size_t i = 0; i < av.pre.size() && i < bv.pre.size(); ++i) {
        const bool an = numeric(av.pre[i]), bn = numeric(bv.pre[i]);
        const int comparison = an != bn ? (an ? -1 : 1) :
            (an ? number_compare(av.pre[i], bv.pre[i]) : lexical(av.pre[i], bv.pre[i]));
        if (comparison != 0) return comparison;
    }
    return av.pre.size() < bv.pre.size() ? -1 : (av.pre.size() > bv.pre.size() ? 1 : 0);
}

bool updater_parse_github_release_json(const std::string& json,
                                       std::string& out_tag, std::string& out_html_url) {
    std::string tag, url;
    const bool ok = json.size() <= max_response && Json(json).release(tag, url);
    out_tag.clear(); out_html_url.clear();
    if (!ok || &out_tag == &out_html_url) return false;
    out_tag = std::move(tag); out_html_url = std::move(url);
    return true;
}

namespace {
// FIPS 180-4, sections 4.1.2, 4.2.2, 6.2: 512-bit blocks and big-endian words.
class Sha256 {
    std::array<uint32_t, 8> h{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> block{};
    size_t used = 0;
    uint64_t count = 0;
    static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
    void compress() {
        static constexpr uint32_t k[64] = {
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
        uint32_t w[64]{};
        for (size_t i = 0; i < 16; ++i)
            for (size_t j = 0; j < 4; ++j)
                w[i] = (w[i] << 8) | block[4 * i + j];
        for (size_t i = 16; i < 64; ++i) {
            uint32_t a = w[i - 15], b = w[i - 2];
            w[i] = w[i - 16] + (rotr(a, 7) ^ rotr(a, 18) ^ (a >> 3)) + w[i - 7] +
                   (rotr(b, 17) ^ rotr(b, 19) ^ (b >> 10));
        }
        auto v = h;
        for (size_t i = 0; i < 64; ++i) {
            uint32_t t1 = v[7] + (rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25)) +
                          ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
            uint32_t t2 = (rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22)) +
                          ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            for (size_t j = 7; j > 0; --j)
                v[j] = v[j - 1];
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (size_t i = 0; i < 8; ++i)
            h[i] += v[i];
    }

  public:
    void add(const void* ptr, size_t n) {
        auto p = static_cast<const unsigned char*>(ptr);
        count += n;
        while (n) {
            size_t take = std::min(n, 64 - used);
            std::memcpy(block.data() + used, p, take);
            used += take;
            p += take;
            n -= take;
            if (used == 64) {
                compress();
                used = 0;
            }
        }
    }
    std::string finish() {
        uint64_t bits = count * 8;
        unsigned char pad = 0x80, zero = 0;
        add(&pad, 1);
        while (used != 56)
            add(&zero, 1);
        unsigned char length[8];
        for (size_t i = 0; i < 8; ++i)
            length[7 - i] = static_cast<unsigned char>(bits >> (i * 8));
        add(length, 8);
        std::string out;
        for (auto word : h)
            for (int i = 7; i >= 0; --i)
                out += "0123456789abcdef"[(word >> (i * 4)) & 15];
        return out;
    }
};
bool hash_equal(const std::string& a, const std::string& b) {
    if (a.size() != 64 || b.size() != 64)
        return false;
    unsigned diff = 0;
    for (size_t i = 0; i < 64; ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}
bool filename_only(const std::string& name) {
    if (name.empty() || name == "." || name.find("..") != std::string::npos)
        return false;
    for (unsigned char c : name)
        if (c <= 32 || c >= 127 || c == '/' || c == '\\' || c == ':')
            return false;
    return true;
}
} // namespace

std::string updater_sha256_bytes(const void* data, size_t len) {
    Sha256 h;
    h.add(data, len);
    return h.finish();
}
bool updater_sha256_file(const std::string& path, std::string& out, uint64_t* size) {
    out.clear();
    if (size)
        *size = 0;
    std::ifstream f(utf8_path(path), std::ios::binary);
    if (!f)
        return false;
    Sha256 h;
    uint64_t total = 0;
    std::array<char, 65536> buf;
    while (f) {
        f.read(buf.data(), buf.size());
        auto n = f.gcount();
        h.add(buf.data(), static_cast<size_t>(n));
        total += static_cast<uint64_t>(n);
    }
    if (!f.eof())
        return false;
    out = h.finish();
    if (size)
        *size = total;
    return true;
}
bool updater_parse_sha256sums(const std::string& text, const std::string& name, std::string& out) {
    std::string found;
    auto fail = [&] {
        out.clear();
        return false;
    };
    if (text.size() > 65536 || !filename_only(name))
        return fail();
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.size() != 66 + name.size() || line.substr(66) != name)
            continue;
        if (line[64] != ' ' || (line[65] != ' ' && line[65] != '*'))
            return fail();
        std::string hex = line.substr(0, 64);
        for (char& c : hex) {
            if (c >= 'A' && c <= 'F')
                c = static_cast<char>(c - 'A' + 'a');
            if (!digit(c) && !(c >= 'a' && c <= 'f'))
                return fail();
        }
        if (!found.empty() && found != hex)
            return fail();
        found = hex;
    }
    out = found;
    return !out.empty();
}
bool updater_is_allowed_download_url(const std::string& url) {
    if (!url.starts_with("https://") || !safe_url(url))
        return false;
    auto end = url.find_first_of("/?#", 8);
    auto host = url.substr(8, end == std::string::npos ? end : end - 8);
    return host == "github.com" || host == "objects.githubusercontent.com" ||
           host == "release-assets.githubusercontent.com" ||
           host == "github-releases.githubusercontent.com";
}
bool updater_select_best_release_json(const std::string& json, const std::string& current,
                                      ReleaseAssetInfo& out) {
    std::vector<ReleaseAssetInfo> releases;
    Version v;
    ReleaseAssetInfo best;
    const bool ok =
        json.size() <= max_response && parse_version(current, v) && Json(json).releases(releases);
    if (ok)
        for (auto& r : releases) {
            Version rv;
            if (r.draft)
                continue;
            if (!parse_version(r.tag, rv) || (v.pre.empty() && (r.prerelease || !rv.pre.empty())) ||
                !r.html_url.starts_with(release_prefix) || !safe_url(r.html_url) ||
                updater_compare_versions(r.tag, current) <= 0)
                continue;
            if (best.tag.empty() || updater_compare_versions(r.tag, best.tag) > 0)
                best = std::move(r);
        }
    out = std::move(best);
    return ok && !out.tag.empty();
}
bool updater_validate_zip_entry_path(const std::string& path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string::npos ||
        path.find(':') != std::string::npos)
        return false;
    for (unsigned char c : path)
        if (c < 32 || c == 127)
            return false;
    size_t start = 0;
    while (start < path.size()) {
        auto end = path.find('/', start);
        auto part = path.substr(start, end == std::string::npos ? end : end - start);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ')
            return false;
        std::string lower = part;
        for (char& c : lower)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        for (auto denied : {"overedv_game.dll", "overedv_game.so", "overedvd_game.dll",
                            "overedvd_game.so", "build_manifest.json", "gamedata", "world_backups",
                            "portable.txt", "acv_launcher.ini", "rpcn_account.ini", "overedv.log",
                            "overedv.prev.log"})
            if (lower == denied)
                return false;
        if (start == 0) {
            for (auto top_denied : {"acvd", "work", "tools", "shader_cache"})
                if (lower == top_denied)
                    return false;
        }
        auto base = lower.substr(0, lower.find('.'));
        if (base == "con" || base == "prn" || base == "aux" || base == "nul" ||
            (base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) &&
             base[3] >= '1' && base[3] <= '9'))
            return false;
        if (part.find_first_of("<>\"|?*") != std::string::npos)
            return false;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    for (auto file : {"OveredV.exe", "SDL2.dll", "README.txt", "LICENSE", "THIRD_PARTY_NOTICES.md"})
        if (path == file)
            return true;
    for (auto dir : {"bin/", "scripts/", "port/", "ps3recomp/", "licenses/"})
        if (path.starts_with(dir))
            return true;
    return false;
}
bool updater_apply_linux_appimage_staged(const std::string& staged, const std::string& target,
                                         const std::string& expected, std::string* err) {
#ifdef _WIN32
    (void)staged;
    (void)target;
    (void)expected;
    if (err)
        *err = "AppImage apply is Linux-only";
    return false;
#else
    namespace fs = std::filesystem;
    if (err)
        err->clear();
    std::error_code ec;
    auto real = fs::canonical(target, ec);
    auto fail = [&](const char* msg) {
        // Never unlink the target, even if a caller accidentally aliases it.
        std::error_code ignored;
        if (!fs::equivalent(staged, target, ignored))
            fs::remove(staged, ignored);
        if (err)
            *err = msg;
        return false;
    };
    if (ec)
        return fail("Cannot resolve AppImage target");
    auto stage = fs::absolute(staged, ec);
    auto parent = fs::canonical(stage.parent_path(), ec);
    if (ec || parent != real.parent_path() || stage.filename() == real.filename())
        return fail("Update must be staged beside the AppImage");
    struct stat target_stat{}, stage_stat{}, dir_stat{};
    if (stat(real.c_str(), &target_stat) || lstat(staged.c_str(), &stage_stat) ||
        stat(parent.c_str(), &dir_stat) || !S_ISREG(target_stat.st_mode) ||
        !S_ISREG(stage_stat.st_mode) || stage_stat.st_nlink != 1 ||
        (stage_stat.st_dev == target_stat.st_dev && stage_stat.st_ino == target_stat.st_ino) ||
        !(target_stat.st_mode & 0222) || !(dir_stat.st_mode & 0222) || access(parent.c_str(), W_OK))
        return fail("AppImage location is not writable or staging is unsafe");
    std::string actual;
    if (!updater_sha256_file(staged, actual) || !hash_equal(actual, expected))
        return fail("SHA-256 verification failed — update aborted");
    int fd = open(staged.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return fail("Cannot open staged AppImage");
    struct stat opened{};
    bool ok = fstat(fd, &opened) == 0 && opened.st_ino == stage_stat.st_ino &&
              opened.st_dev == stage_stat.st_dev && fchmod(fd, 0755) == 0 && fsync(fd) == 0;
    close(fd);
    if (!ok)
        return fail("Cannot sync staged AppImage");
    int dir = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
        return fail("Cannot open AppImage directory");
    // Best-effort preserve previous AppImage at <real>.old for 1-click rollback.
    // Hardlink + atomic rename uses zero extra disk space on the same filesystem
    // and never blocks the update if unsupported.
    {
        fs::path old_target = real;
        old_target += ".old";
        fs::path old_tmp = real;
        old_tmp += ".old.tmp." + std::to_string(static_cast<long>(getpid()));
        struct stat old_st{};
        const bool old_safe = (lstat(old_target.c_str(), &old_st) != 0) ||
                              (S_ISREG(old_st.st_mode) && !S_ISLNK(old_st.st_mode));
        if (old_safe) {
            unlink(old_tmp.c_str());
            if (link(real.c_str(), old_tmp.c_str()) == 0) {
                if (rename(old_tmp.c_str(), old_target.c_str()) != 0)
                    unlink(old_tmp.c_str());
            }
        }
    }
    ok = rename(staged.c_str(), real.c_str()) == 0;
    if (ok)
        ok = fsync(dir) == 0;
    close(dir);
    if (!ok)
        return fail("Cannot atomically replace or sync AppImage");
    return true;
#endif
}

namespace {
using Progress = std::function<void(uint64_t, uint64_t)>;
struct Headers {
    int status = 0;
    uint64_t length = 0;
    std::string location;
};
#ifndef _WIN32
Headers read_headers(int fd) {
    std::array<char, 65537> buf{};
    auto n = pread(fd, buf.data(), buf.size() - 1, 0);
    Headers h;
    if (n <= 0)
        return h;
    std::istringstream input(std::string(buf.data(), static_cast<size_t>(n)));
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.starts_with("HTTP/")) {
            h = Headers{};
            std::istringstream status(line);
            std::string protocol;
            status >> protocol >> h.status;
            continue;
        }
        auto colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        std::string key = line.substr(0, colon);
        for (char& c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        auto value = line.substr(colon + 1);
        auto first = value.find_first_not_of(" \t");
        value = first == std::string::npos ? "" : value.substr(first);
        if (key == "location")
            h.location = value;
        if (key == "content-length") {
            h.length = 0;
            if (!numeric(value) || value.size() > 18) {
                h.length = UINT64_MAX;
                continue;
            }
            for (char c : value)
                h.length = h.length * 10 + static_cast<unsigned>(c - '0');
        }
    }
    return h;
}
#endif
bool download(std::string url, const std::string& path, uint64_t cap, int seconds,
              const std::atomic<bool>& stop, const Progress& progress, std::string& err) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    auto fail = [&](const std::string& message) {
        err = message;
        return false;
    };
    for (int hop = 0; hop <= 5; ++hop) {
        if (stop.load())
            return fail("Update cancelled");
        if (Clock::now() >= deadline)
            return fail("Download timed out");
        if (!updater_is_allowed_download_url(url))
            return fail("Untrusted update download URL");
#ifdef _WIN32
        std::wstring wide(url.begin(), url.end());
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwHostNameLength = static_cast<DWORD>(-1);
        parts.dwUrlPathLength = static_cast<DWORD>(-1);
        parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts))
            return fail("Invalid download URL");
        std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring resource(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength)
            resource.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        InternetHandle session(WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session.handle) {
            session.handle = WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
        if (!session.handle)
            return fail("WinHTTP unavailable");
        WinHttpSetTimeouts(session.handle, 10000, 10000, 15000, 30000);
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                              sizeof(protocols)))
            return fail("TLS 1.2 unavailable");
        InternetHandle conn(
            WinHttpConnect(session.handle, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!conn.handle)
            return fail("Cannot connect to update host");
        InternetHandle req(WinHttpOpenRequest(conn.handle, L"GET", resource.c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              WINHTTP_FLAG_SECURE));
        DWORD disable = WINHTTP_DISABLE_REDIRECTS;
        if (!req.handle ||
            !WinHttpSetOption(req.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disable,
                              sizeof(disable)) ||
            !WinHttpSendRequest(req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(req.handle, nullptr))
            return fail("HTTPS download failed");
        DWORD status = 0, size = sizeof(status);
        if (!WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                                 WINHTTP_NO_HEADER_INDEX))
            return fail("Missing HTTP status");
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            std::array<wchar_t, 8193> location{};
            size = static_cast<DWORD>(location.size() * sizeof(wchar_t));
            if (!WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_LOCATION,
                                     WINHTTP_HEADER_NAME_BY_INDEX, location.data(), &size,
                                     WINHTTP_NO_HEADER_INDEX))
                return fail("Missing redirect Location");
            std::wstring next(location.data());
            const int n_utf8 = WideCharToMultiByte(
                CP_UTF8, 0, next.c_str(), static_cast<int>(next.size()),
                nullptr, 0, nullptr, nullptr);
            if (n_utf8 <= 0)
                return fail("Invalid redirect Location");
            url.assign(static_cast<std::size_t>(n_utf8), '\0');
            WideCharToMultiByte(
                CP_UTF8, 0, next.c_str(), static_cast<int>(next.size()),
                url.data(), n_utf8, nullptr, nullptr);
            continue;
        }
        if (status != 200)
            return fail("Update host returned an HTTP error");
        DWORD length = 0;
        size = sizeof(length);
        WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &length, &size, WINHTTP_NO_HEADER_INDEX);
        if (length > cap)
            return fail("Download exceeds size limit");
        struct FileHandle {
            HANDLE handle;
            ~FileHandle() {
                if (handle != INVALID_HANDLE_VALUE)
                    CloseHandle(handle);
            }
        } output{CreateFileW(utf8_path(path).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        if (output.handle == INVALID_HANDLE_VALUE ||
            !GetFileInformationByHandle(output.handle, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            info.nNumberOfLinks != 1 || !SetEndOfFile(output.handle))
            return fail("Unsafe staged download file");
        uint64_t received = 0;
        std::array<char, 65536> buf;
        for (;;) {
            if (stop.load() || Clock::now() >= deadline)
                return fail("Download cancelled or timed out");
            DWORD n = 0;
            if (!WinHttpReadData(req.handle, buf.data(), static_cast<DWORD>(buf.size()), &n))
                return fail("Download read failed");
            if (!n)
                break;
            if (n > cap - received)
                return fail("Download exceeds size limit");
            DWORD written = 0;
            if (!WriteFile(output.handle, buf.data(), n, &written, nullptr) || written != n)
                return fail("Staging write failed");
            received += n;
            progress(received, length);
        }
        if (length && length != received)
            return fail("Truncated update download");
        if (!FlushFileBuffers(output.handle))
            return fail("Cannot sync staged download");
        progress(received, length);
        return true;
#else
        HostEnvironment environment;
        int output =
            open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (output < 0)
            return fail("Cannot create staged download");
        char header_name[] = "/tmp/overedv-headers-XXXXXX";
        int header = private_fd(mkstemp(header_name));
        if (header < 0) {
            close(output);
            return fail("Cannot stage HTTP headers");
        }
        unlink(header_name);
        fcntl(header, F_SETFD, FD_CLOEXEC);
        const std::string header_path = "/proc/self/fd/" + std::to_string(header);
        const std::string limit = std::to_string(cap), timeout = std::to_string(seconds);
        std::vector<const char*> args = {"curl",
                                         "-q",
                                         "-sS",
                                         "--proto",
                                         "=https",
                                         "--tlsv1.2",
                                         "--max-redirs",
                                         "0",
                                         "--connect-timeout",
                                         "10",
                                         "--max-time",
                                         timeout.c_str(),
                                         "--max-filesize",
                                         limit.c_str(),
                                         "-D",
                                         header_path.c_str(),
                                         "-A",
                                         "OveredV-Updater"};
        const char* cert = std::getenv("SSL_CERT_FILE");
        if (cert && *cert) {
            args.push_back("--cacert");
            args.push_back(cert);
        }
        args.push_back(url.c_str());
        args.push_back(nullptr);
        int fds[2];
        if (!make_pipe(fds)) {
            close(header);
            close(output);
            return fail("Cannot create download pipe");
        }
        int nullfd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
        if (nullfd < 0) {
            close(fds[0]);
            close(fds[1]);
            close(header);
            close(output);
            return fail("Cannot open null device");
        }
        pid_t pid = fork();
        if (pid == 0) {
            if (fcntl(header, F_SETFD, 0) < 0)
                _exit(127);
            close(fds[0]);
            if (!redirect_fd(fds[1], STDOUT_FILENO) || !redirect_fd(nullfd, STDERR_FILENO) ||
                !redirect_fd(nullfd, STDIN_FILENO))
                _exit(127);
            close(fds[1]);
            close(nullfd);
            for (int fd = 3; fd < 1024; ++fd)
                if (fd != header)
                    close(fd);
            environ = environment.pointers.data();
            execvp(args[0], const_cast<char* const*>(args.data()));
            _exit(127);
        }
        close(fds[1]);
        close(nullfd);
        bool ok = pid > 0 && fcntl(fds[0], F_SETFL, O_NONBLOCK) != -1;
        bool eof = false, reaped = false, owned = pid > 0;
        int status = 0;
        uint64_t received = 0;
        Headers headers;
        std::array<char, 65536> buf;
        while (ok && !stop.load() && Clock::now() < deadline) {
            struct stat hs{};
            if (fstat(header, &hs) || hs.st_size > 65536) {
                ok = false;
                break;
            }
            headers = read_headers(header);
            if (headers.length > cap) {
                ok = false;
                break;
            }
            pollfd pfd{fds[0], POLLIN, 0};
            int ready = poll(&pfd, 1, 25);
            if (ready < 0 && errno != EINTR) {
                ok = false;
                break;
            }
            if (ready > 0 && !eof) {
                auto n = read(fds[0], buf.data(), buf.size());
                if (n > 0) {
                    if (static_cast<uint64_t>(n) > cap - received) {
                        ok = false;
                        break;
                    }
                    ssize_t done = 0;
                    while (done < n) {
                        auto w = write(output, buf.data() + done, static_cast<size_t>(n - done));
                        if (w < 0 && errno == EINTR)
                            continue;
                        if (w <= 0) {
                            ok = false;
                            break;
                        }
                        done += w;
                    }
                    received += static_cast<uint64_t>(n);
                    progress(received, headers.length);
                } else if (n == 0)
                    eof = true;
                else if (errno != EINTR && errno != EAGAIN)
                    ok = false;
            }
            if (!reaped && owned) {
                auto result = wait_child(pid, &status, WNOHANG);
                if (result == pid)
                    reaped = true;
                else if (result < 0) {
                    owned = false;
                    ok = false;
                }
            }
            if (eof && reaped)
                break;
        }
        close(fds[0]);
        if (!reaped && owned) {
            kill(pid, SIGKILL);
            reaped = wait_child(pid, &status, 0) == pid;
        }
        headers = read_headers(header);
        close(header);
        if (close(output))
            ok = false;
        if (reaped && WIFEXITED(status) && WEXITSTATUS(status) == 127)
            return fail("curl is missing; install curl or open the release page");
        if (!ok || !eof || !reaped || !WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
            stop.load() || Clock::now() >= deadline)
            return fail("Download failed, exceeded size limit, or timed out");
        if (headers.status == 301 || headers.status == 302 || headers.status == 303 ||
            headers.status == 307 || headers.status == 308) {
            url = headers.location;
            continue;
        }
        if (headers.status != 200 || (headers.length && headers.length != received))
            return fail("Invalid or truncated HTTP response");
        progress(received, headers.length);
        return true;
#endif
    }
    return fail("Too many update redirects");
}
std::string install_target() {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifdef _WIN32
    std::array<wchar_t, 32768> module{};
    DWORD n = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!n || n >= module.size())
        return {};
    auto mod_dir = fs::path(module.data()).parent_path();
    auto install_root = mod_dir;
    if (mod_dir.filename() == L"bin" && fs::exists(mod_dir.parent_path() / L"OveredV.exe", ec))
        install_root = mod_dir.parent_path();
    auto target = install_root / L"OveredV.exe";
    auto probe =
        install_root / (L".overedv-write-probe-" + std::to_wstring(GetCurrentProcessId()));
    HANDLE f = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return {};
    CloseHandle(f);
    return path_utf8(target);
#else
    const char* app = std::getenv("APPIMAGE");
    if (!app || !*app)
        return {};
    auto target = fs::canonical(app, ec);
    if (ec)
        return {};
    struct stat st{}, ds{};
    if (stat(target.c_str(), &st) || !S_ISREG(st.st_mode) || !(st.st_mode & 0222) ||
        access(target.c_str(), W_OK) || stat(target.parent_path().c_str(), &ds) ||
        !(ds.st_mode & 0222))
        return {};
    std::string probe = (target.parent_path() / ".overedv-probe-XXXXXX").string();
    int fd = mkstemp(probe.data());
    if (fd < 0)
        return {};
    close(fd);
    unlink(probe.c_str());
    return path_utf8(target);
#endif
}
void install_assets(UpdateStatus& result, const ReleaseAssetInfo& release) {
    result.asset_name =
#ifdef _WIN32
        "OveredV-win64.zip";
    result.asset_url = release.win64_zip_url;
#else
        "OveredV-x86_64.AppImage";
    result.asset_url = release.linux_appimage_url;
#endif
    result.sha256sums_url = release.sha256sums_url;
    result.relaunch_path = install_target();
    result.can_self_update = !result.asset_url.empty() && !result.sha256sums_url.empty() &&
                             !result.relaunch_path.empty();
}
} // namespace

bool updater_start_install(const std::string& data_dir) {
    auto& state = updater();
    std::lock_guard lifecycle(state.lifecycle);
    if (state.installer.joinable()) {
        if (state.installer_active.load())
            return false;
        state.installer.join();
    }
    UpdateStatus snapshot;
    {
        std::lock_guard lock(state.status_mutex);
        const bool can_start_state = (state.status.state == UpdateStatus::UpdateAvailable ||
                                      state.status.state == UpdateStatus::Failed);
        if (state.stop.load() || !can_start_state || !state.status.can_self_update ||
            updater_compare_versions(state.status.latest_version, state.status.current_version) <=
                0)
            return false;
        // Re-probe before downloading: the filesystem may have changed since
        // checking.
        if (install_target() != state.status.relaunch_path) {
            state.status.can_self_update = false;
            state.status.status_detail = "Install location is not writable; open the release page";
            return false;
        }
        snapshot = state.status;
        state.status.state = UpdateStatus::Downloading;
        state.status.downloaded_bytes = 0;
        state.status.total_bytes = 0;
        state.status.status_detail = "Downloading SHA256SUMS.txt";
    }
    state.install_stop.store(false);
    state.installer_active.store(true);
    try {
        state.installer = std::thread([&state, snapshot, data_dir] {
            struct ActiveGuard {
                std::atomic<bool>& flag;
                ~ActiveGuard() { flag.store(false); }
            } active_guard{state.installer_active};
            namespace fs = std::filesystem;
            fs::path stage, sums, pending_tmp;
            bool own_stage = false, own_sums = false, own_pending = false;
            auto publish = [&](UpdateStatus::State value, const std::string& detail) {
                std::lock_guard lock(state.status_mutex);
                state.status.state = value;
                state.status.status_detail = detail;
            };
            auto progress = [&](uint64_t bytes, uint64_t total) {
                std::lock_guard lock(state.status_mutex);
                state.status.downloaded_bytes = bytes;
                state.status.total_bytes = total;
            };
            try {
#ifdef _WIN32
                auto dir = utf8_path(data_dir) / "update_stage";
                fs::create_directories(dir);
                if (fs::is_symlink(fs::symlink_status(dir)))
                    throw std::runtime_error("Unsafe staging directory");
                stage = dir / "OveredV-win64.zip";
                sums = dir / "SHA256SUMS.txt";
                if (updater_has_pending_windows_update(data_dir))
                    throw std::runtime_error(
                        "An update is already staged; restart OveredV to apply");
                // Clean up stale leftovers from an interrupted prior download.
                std::error_code rm_ec;
                fs::remove(stage, rm_ec);
                fs::remove(sums, rm_ec);
                fs::remove(dir / "update.pending", rm_ec);
                fs::remove(dir / "update.pending.tmp", rm_ec);
#else
                (void)data_dir;
                stage = snapshot.relaunch_path + "." + std::to_string(getpid()) + ".update.tmp";
                sums = stage.string() + ".sums";
                for (const auto& path : {stage, sums}) {
                    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
                    if (fd < 0)
                        throw std::runtime_error("Cannot create exclusive update staging file");
                    close(fd);
                    if (path == stage)
                        own_stage = true;
                    else
                        own_sums = true;
                }
#endif
#ifdef _WIN32
                // Reserve names without replacing existing files or reparse points.
                for (const auto& path : {stage, sums}) {
                    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                           FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (f == INVALID_HANDLE_VALUE)
                        throw std::runtime_error("Cannot reserve staging file");
                    CloseHandle(f);
                    if (path == stage)
                        own_stage = true;
                    else
                        own_sums = true;
                }
#endif
                std::string error, expected;
                if (!download(snapshot.sha256sums_url, path_utf8(sums), 65536, 15, state.install_stop,
                              progress, error))
                    throw std::runtime_error(error);
                std::ifstream input(sums, std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(input)), {});
                input.close();
                if (!updater_parse_sha256sums(text, snapshot.asset_name, expected))
                    throw std::runtime_error("Missing or invalid asset SHA-256 checksum");
                fs::remove(sums);
                sums.clear();
                publish(UpdateStatus::Downloading, "Downloading " + snapshot.asset_name);
                progress(0, 0);
                if (!download(snapshot.asset_url, path_utf8(stage), 256ULL * 1024 * 1024, 300,
                              state.install_stop, progress, error))
                    throw std::runtime_error(error);
                publish(UpdateStatus::Verifying, "Verifying SHA-256");
                std::string actual;
                if (!updater_sha256_file(path_utf8(stage), actual) ||
                    !hash_equal(actual, expected)) {
                    fs::remove(stage);
                    stage.clear();
                    throw std::runtime_error("SHA-256 verification failed — update aborted");
                }
                if (state.install_stop.load())
                    throw std::runtime_error("Update cancelled");
                publish(UpdateStatus::Applying, "Applying verified update");
#ifdef _WIN32
                pending_tmp = stage.parent_path() / "update.pending.tmp";
                HANDLE metadata = CreateFileW(pending_tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (metadata == INVALID_HANDLE_VALUE)
                    throw std::runtime_error("Cannot reserve pending update metadata");
                own_pending = true;
                std::string content = "tag=" + snapshot.latest_version + "\nsha256=" + expected +
                                      "\nzip=OveredV-win64.zip\n";
                DWORD written = 0;
                bool committed = WriteFile(metadata, content.data(),
                                           static_cast<DWORD>(content.size()), &written, nullptr) &&
                                 written == content.size() && FlushFileBuffers(metadata);
                CloseHandle(metadata);
                if (!committed || !MoveFileExW(pending_tmp.c_str(),
                                               (stage.parent_path() / "update.pending").c_str(),
                                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                    throw std::runtime_error("Cannot commit pending update");
                pending_tmp.clear();
                stage.clear();
                publish(UpdateStatus::ReadyToRestart, "Downloaded & verified " +
                                                          snapshot.latest_version +
                                                          " — restart OveredV to apply");
#else
                if (!updater_apply_linux_appimage_staged(path_utf8(stage), snapshot.relaunch_path,
                                                         expected, &error))
                    throw std::runtime_error(error);
                stage.clear();
                publish(UpdateStatus::ReadyToRestart,
                        "Updated to " + snapshot.latest_version + " — restart to run new version");
#endif
            } catch (const std::exception& e) {
                std::error_code ignored;
                if (own_stage && !stage.empty())
                    fs::remove(stage, ignored);
                if (own_sums && !sums.empty())
                    fs::remove(sums, ignored);
                if (own_pending && !pending_tmp.empty())
                    fs::remove(pending_tmp, ignored);
                publish(UpdateStatus::Failed, e.what());
            } catch (...) {
                std::error_code ignored;
                if (own_stage && !stage.empty())
                    fs::remove(stage, ignored);
                if (own_sums && !sums.empty())
                    fs::remove(sums, ignored);
                if (own_pending && !pending_tmp.empty())
                    fs::remove(pending_tmp, ignored);
                publish(UpdateStatus::Failed, "Update failed");
            }
        });
    } catch (...) {
        state.installer_active.store(false);
        std::lock_guard lock(state.status_mutex);
        state.status.state = UpdateStatus::Failed;
        state.status.status_detail = "Cannot start update worker";
        return false;
    }
    return true;
}
bool updater_cancel_install()
{
    auto &state = updater();
    std::lock_guard lock(state.status_mutex);
    if (state.status.state != UpdateStatus::Downloading || !state.installer_active.load())
        return false;
    state.install_stop.store(true);
    return true;
}
bool updater_has_pending_windows_update(const std::string& dir, std::string* tag) {
    if (tag)
        tag->clear();
    auto root = utf8_path(dir) / "update_stage";
    std::error_code ec;
    auto pending = root / "update.pending";
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(root, ec)) ||
        std::filesystem::is_symlink(std::filesystem::symlink_status(pending, ec)) ||
        std::filesystem::file_size(pending, ec) > 1024 || ec)
        return false;
    std::ifstream input(pending, std::ios::binary);
    std::string t, h, z, extra;
    if (!std::getline(input, t) || !std::getline(input, h) || !std::getline(input, z) ||
        std::getline(input, extra) || !t.starts_with("tag=") || !h.starts_with("sha256=") ||
        z != "zip=OveredV-win64.zip")
        return false;
    Version v;
    if (!parse_version(t.substr(4), v) || h.size() != 71)
        return false;
    std::string expected = h.substr(7);
    for (char c : expected)
        if (!digit(c) && !(c >= 'a' && c <= 'f'))
            return false;
    auto zip = root / "OveredV-win64.zip";
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(zip, ec)) || ec)
        return false;
    std::string actual;
    uint64_t bytes = 0;
    if (std::filesystem::file_size(zip, ec) > 256ULL * 1024 * 1024 || ec ||
        !updater_sha256_file(path_utf8(zip), actual, &bytes) || !hash_equal(actual, expected))
        return false;
    if (tag)
        *tag = t.substr(4);
    return true;
}
bool updater_apply_pending_windows_update_to_dir(const std::string& data_dir,
                                                 const std::string& install_dir,
                                                 std::string* err) {
    namespace fs = std::filesystem;
    if (err)
        err->clear();
    if (data_dir.empty() || install_dir.empty()) {
        if (err) *err = "Missing data_dir or install_dir";
        return false;
    }

    const fs::path data_p = utf8_path(data_dir);
    const fs::path exe_dir = utf8_path(install_dir);
    const fs::path stage = data_p / "update_stage";
    const fs::path pending = stage / "update.pending";
    const fs::path backup = exe_dir / "OveredV.update.rollback";
    const fs::path old_exe = exe_dir / "OveredV.exe.old";

    auto is_link = [](const fs::path& p) {
        std::error_code ec;
#ifdef _WIN32
        const DWORD attr = GetFileAttributesW(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return true;
#endif
        return fs::is_symlink(fs::symlink_status(p, ec));
    };
    auto safe_ancestors = [&](fs::path p) {
        while (!p.empty() && p != p.root_path()) {
            if (is_link(p))
                return false;
            const auto parent = p.parent_path();
            if (parent == p)
                break;
            p = parent;
        }
        return true;
    };
    auto ascii_ieq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            char ca = a[i], cb = b[i];
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
            if (ca != cb) return false;
        }
        return true;
    };

    std::error_code ec;
    if (!fs::is_directory(exe_dir, ec) || ec || !safe_ancestors(exe_dir)) {
        if (err) *err = "Invalid or unsafe installation directory";
        return false;
    }

    auto cleanup_committed_backup = [&]() {
        std::error_code cec;
        if (!fs::is_regular_file(backup / "update.applied", cec) || is_link(backup / "update.applied"))
            return;
        bool complete = true;
        for (fs::directory_iterator it(backup, cec), end; !cec && it != end; it.increment(cec)) {
            if (it->path().filename() == "update.applied") continue;
            std::error_code rm_ec;
            fs::remove_all(it->path(), rm_ec);
            if (rm_ec) complete = false;
        }
        if (complete && !cec) {
            fs::remove(backup / "update.applied", cec);
            if (!cec) fs::remove(backup, cec);
        }
    };

    // 1. Self-heal any interrupted prior apply before inspecting update.pending.
    if (!is_link(backup) && fs::is_directory(backup, ec) && !fs::exists(backup / "update.applied", ec)) {
        bool heal_ok = true;
        std::error_code rec_ec;
        for (fs::recursive_directory_iterator it(backup, rec_ec), end; !rec_ec && it != end; it.increment(rec_ec)) {
            std::error_code iec;
            if (it->is_regular_file(iec) && !iec) {
                const fs::path rel = it->path().lexically_relative(backup);
                const fs::path dst = exe_dir / rel;
                fs::create_directories(dst.parent_path(), iec);
                iec.clear();
                if (fs::exists(dst, iec)) {
                    iec.clear();
                    fs::remove(dst, iec);
                }
                iec.clear();
                fs::rename(it->path(), dst, iec);
                if (iec) heal_ok = false;
            }
        }
        if (rec_ec) heal_ok = false;
        std::error_code exe_ec;
        if (!is_link(old_exe) && fs::is_regular_file(old_exe, exe_ec) &&
            !fs::exists(exe_dir / "OveredV.exe", exe_ec)) {
            exe_ec.clear();
            fs::rename(old_exe, exe_dir / "OveredV.exe", exe_ec);
            if (exe_ec) heal_ok = false;
        }
        if (heal_ok) {
            std::error_code rm_ec;
            fs::remove_all(backup, rm_ec);
        }
    }
    cleanup_committed_backup();
    if (!is_link(old_exe) && (!fs::exists(backup, ec) || fs::exists(backup / "update.applied", ec))) {
        fs::remove(old_exe, ec);
    }
    const fs::path old_sdl = exe_dir / "SDL2.dll.old";
    if (!is_link(old_sdl) && (!fs::exists(backup, ec) || fs::exists(backup / "update.applied", ec))) {
        fs::remove(old_sdl, ec);
    }

    // 2. Require an existing Windows install marker (OveredV.exe) in exe_dir.
    ec.clear();
    if (is_link(exe_dir / "OveredV.exe") || !fs::is_regular_file(exe_dir / "OveredV.exe", ec) || ec) {
        if (err) *err = "No active Windows OveredV.exe installation in target directory";
        return false;
    }

    std::string pending_tag;
    if (!updater_has_pending_windows_update(data_dir, &pending_tag)) {
        if (err) *err = "No valid pending update";
        return false;
    }
    if (!safe_ancestors(stage) || !safe_ancestors(backup) || is_link(pending)) {
        fs::remove(pending, ec);
        if (err) *err = "Refusing update: symlink or reparse point in stage or install path";
        return false;
    }

    const fs::path zip = stage / "OveredV-win64.zip";
    const fs::path unpacked = stage / "unpacked";
    bool rollback_ok = true, own_backup = false;
    std::vector<fs::path> installed, backed;

    auto fail = [&](const std::string& why) {
        for (auto it = installed.rbegin(); it != installed.rend(); ++it) {
            ec.clear();
            fs::remove(exe_dir / *it, ec);
            if (ec) rollback_ok = false;
        }
        for (auto it = backed.rbegin(); it != backed.rend(); ++it) {
            ec.clear();
            const std::string rel_s = path_utf8(*it);
            const fs::path from = ascii_ieq(rel_s, "OveredV.exe") ? old_exe : (backup / *it);
            fs::rename(from, exe_dir / *it, ec);
            if (ec) rollback_ok = false;
        }
        ec.clear();
        fs::remove(pending, ec);
        if (rollback_ok) {
            ec.clear();
            fs::remove_all(stage, ec);
            if (own_backup) {
                ec.clear();
                fs::remove_all(backup, ec);
            }
        }
        if (err) *err = why;
        return false;
    };

    if (fs::exists(unpacked, ec)) {
        if (is_link(unpacked))
            return fail("Update extraction directory is a symlink or reparse point");
        fs::remove_all(unpacked, ec);
    }
    if (fs::exists(backup, ec))
        return fail("Stale rollback directory could not be cleared");

    std::string extract_err;
    if (!update_archive_extract_verified(zip, unpacked, &extract_err))
        return fail(extract_err.empty() ? "Update ZIP extraction failed" : extract_err);

    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(unpacked, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path rel = it->path().lexically_relative(unpacked);
        const auto u = rel.generic_u8string();
        std::string name(u.begin(), u.end());
        const bool dir = it->is_directory(ec);
        if (dir) name += '/';
        if (is_link(it->path()) || !update_archive_path_allowed(name) ||
            (!dir && !it->is_regular_file(ec)))
            return fail("Unsafe path in extracted update");
        if (!dir) {
            const fs::path target = exe_dir / rel;
            if (!safe_ancestors(target))
                return fail("Installation destination is a symlink or reparse point");
            if (fs::exists(target, ec) && !fs::is_regular_file(target, ec))
                return fail("Installation destination is not a regular file");
            files.push_back(rel);
        }
    }
    if (ec || files.empty() || !fs::is_regular_file(unpacked / "OveredV.exe", ec))
        return fail("Update archive is missing OveredV.exe");

    own_backup = fs::create_directory(backup, ec) && !ec;
    if (!own_backup)
        return fail("Could not reserve rollback staging directory");

    for (const auto& rel : files) {
        const fs::path target = exe_dir / rel;
        fs::create_directories(target.parent_path(), ec);
        if (ec) return fail("Cannot create installation subdirectory");
        if (fs::exists(target, ec) && !ec) {
            const std::string rel_s = path_utf8(rel);
            const fs::path dst_bak = ascii_ieq(rel_s, "OveredV.exe") ? old_exe : (backup / rel);
            if (!ascii_ieq(rel_s, "OveredV.exe")) {
                fs::create_directories(dst_bak.parent_path(), ec);
                if (ec) return fail("Cannot create backup subdirectory");
            }
            fs::rename(target, dst_bak, ec);
            if (ec) return fail("Cannot move existing binary into rollback storage");
            backed.push_back(rel);
        }
        installed.push_back(rel);
        fs::copy_file(unpacked / rel, target, fs::copy_options::overwrite_existing, ec);
        if (ec) return fail("Cannot write updated binary into installation directory");
    }

    // Commit marker BEFORE removing update.pending or populating OveredV.rollback.
    {
        std::ofstream applied(backup / "update.applied", std::ios::binary | std::ios::trunc);
        applied << "applied\n";
        applied.flush();
        if (!applied) return fail("Cannot write update commit marker");
    }
    fs::remove(pending, ec);
    installed.clear();
    backed.clear();

    // Populate persistent 1-click rollback directory OveredV.rollback.
    {
        const fs::path prev_rb = exe_dir / "OveredV.rollback";
        std::error_code rbec;
        if (!is_link(prev_rb)) {
            fs::remove_all(prev_rb, rbec);
            rbec.clear();
            fs::create_directories(prev_rb, rbec);
            if (!rbec) {
                for (fs::recursive_directory_iterator it(backup, rbec), end; !rbec && it != end; it.increment(rbec)) {
                    if (is_link(it->path())) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    std::error_code iec;
                    if (it->is_regular_file(iec) && !iec) {
                        const fs::path rel = it->path().lexically_relative(backup);
                        if (rel.filename() == "update.applied") continue;
                        const fs::path dst = prev_rb / rel;
                        fs::create_directories(dst.parent_path(), iec);
                        iec.clear();
                        fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, iec);
                    }
                }
                if (!is_link(old_exe) && fs::is_regular_file(old_exe, rbec)) {
                    fs::copy_file(old_exe, prev_rb / "OveredV.exe", fs::copy_options::overwrite_existing, rbec);
                }
                std::ofstream meta(prev_rb / "rollback_meta.txt", std::ios::binary | std::ios::trunc);
                if (meta) {
                    meta << "replaced_by=" << (pending_tag.empty() ? "unknown" : pending_tag) << "\n";
                }
            }
        }
    }

    cleanup_committed_backup();
    if (!is_link(old_exe)) fs::remove(old_exe, ec);
    ec.clear();
    fs::remove_all(stage, ec);
    return true;
}

bool updater_apply_windows_rollback_to_dir(const std::string& data_dir,
                                           const std::string& install_dir,
                                           bool cli_requested,
                                           std::string* err) {
    namespace fs = std::filesystem;
    if (err) err->clear();
    if (data_dir.empty() || install_dir.empty()) {
        if (err) *err = "Missing data_dir or install_dir";
        return false;
    }

    auto is_link = [](const fs::path& p) {
        std::error_code ec;
#ifdef _WIN32
        const DWORD attr = GetFileAttributesW(p.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return true;
#endif
        return fs::is_symlink(fs::symlink_status(p, ec));
    };

    std::error_code ec;
    const fs::path data_p = utf8_path(data_dir);
    const fs::path exe_dir = utf8_path(install_dir);
    const fs::path req = data_p / "update_stage" / "rollback.requested";
    const bool has_req = fs::is_regular_file(req, ec) && !ec && !is_link(req);
    if (!cli_requested && !has_req) {
        if (err) *err = "No rollback requested";
        return false;
    }
    fs::remove(req, ec);

    const fs::path rb = exe_dir / "OveredV.rollback";
    if (!fs::is_directory(rb, ec) || ec || is_link(rb) || is_link(exe_dir)) {
        if (err) *err = "No previous version backup (OveredV.rollback) was found";
        return false;
    }

    std::vector<fs::path> rel_files;
    for (fs::recursive_directory_iterator it(rb, ec), end; !ec && it != end; it.increment(ec)) {
        if (is_link(it->path())) {
            if (err) *err = "Refusing rollback: symlink or reparse point inside OveredV.rollback";
            return false;
        }
        std::error_code iec;
        if (!it->is_regular_file(iec) || iec) continue;
        const fs::path rel = it->path().lexically_relative(rb);
        if (rel.empty() || rel.is_absolute() || rel.filename() == "rollback_meta.txt") continue;
        for (const auto& part : rel) {
            if (part == ".." || part == ".") {
                if (err) *err = "Refusing rollback: path traversal in OveredV.rollback";
                return false;
            }
        }
        const auto rel_u8 = rel.generic_u8string();
        if (!update_archive_path_allowed(std::string(rel_u8.begin(), rel_u8.end()))) {
            if (err) *err = "Refusing rollback: disallowed file path in OveredV.rollback";
            return false;
        }
        rel_files.push_back(rel);
    }
    if (ec || rel_files.empty()) {
        if (err) *err = "OveredV.rollback backup is empty or unreadable";
        return false;
    }

    std::vector<std::pair<fs::path, fs::path>> moved_aside;
    std::vector<fs::path> newly_created;
    auto undo_all = [&]() {
        std::error_code uec;
        for (auto it = newly_created.rbegin(); it != newly_created.rend(); ++it) {
            fs::remove(*it, uec);
            uec.clear();
        }
        for (auto it = moved_aside.rbegin(); it != moved_aside.rend(); ++it) {
            fs::remove(it->first, uec);
            uec.clear();
            fs::rename(it->second, it->first, uec);
            uec.clear();
        }
    };

    bool all_ok = true;
    for (const auto& rel : rel_files) {
        const fs::path src = rb / rel;
        const fs::path dst = exe_dir / rel;
        std::error_code iec;
        if (is_link(dst)) {
            all_ok = false;
            break;
        }
        fs::create_directories(dst.parent_path(), iec);
        if (iec) {
            all_ok = false;
            break;
        }
        if (fs::exists(dst, iec) && !iec) {
            fs::path old_dst = dst;
            old_dst += ".old";
            fs::remove(old_dst, iec);
            iec.clear();
            fs::rename(dst, old_dst, iec);
            if (iec) {
                all_ok = false;
                break;
            }
            moved_aside.emplace_back(dst, old_dst);
        } else {
            newly_created.push_back(dst);
        }
        iec.clear();
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, iec);
        if (iec) {
            all_ok = false;
            break;
        }
    }
    if (!all_ok) {
        undo_all();
        if (err) *err = "Could not restore all previous binaries from OveredV.rollback";
        return false;
    }

    for (const auto& mv : moved_aside) {
        std::error_code rm_ec;
        fs::remove(mv.second, rm_ec);
    }
    fs::remove_all(rb, ec);
    return true;
}

bool updater_apply_pending_windows_update(const std::string& dir, std::string* err) {
    if (!updater_has_pending_windows_update(dir)) {
        if (err) *err = "No valid pending update";
        return false;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string install_dir;
    if (const char* app_env = std::getenv("OVEREDV_APP_DIR"); app_env && *app_env) {
        const fs::path p = utf8_path(app_env);
        if (fs::is_regular_file(p / "OveredV.exe", ec) && !ec)
            install_dir = app_env;
    }
#ifdef _WIN32
    if (install_dir.empty()) {
        wchar_t mod_buf[4096]{};
        const DWORD n = GetModuleFileNameW(nullptr, mod_buf, 4095);
        if (n > 0 && n < 4095) {
            fs::path mod_dir = fs::path(mod_buf).parent_path();
            if (mod_dir.filename() == L"bin") mod_dir = mod_dir.parent_path();
            if (fs::is_regular_file(mod_dir / L"OveredV.exe", ec) && !ec)
                install_dir = path_utf8(mod_dir);
        }
    }
#endif
    if (install_dir.empty()) {
        const fs::path dp = utf8_path(dir);
        if (fs::is_regular_file(dp / "OveredV.exe", ec) && !ec)
            install_dir = dir;
    }
    if (install_dir.empty()) {
        if (err) *err = "Verified update pending; no active Windows OveredV.exe installation in target directory";
        return false;
    }
    return updater_apply_pending_windows_update_to_dir(dir, install_dir, err);
}

void updater_start_check(const char* current_version, bool enabled) {
    if (!enabled)
        return;
    auto& state = updater();
    std::lock_guard lifecycle_lock(state.lifecycle);
    if (state.started || state.stop.load())
        return;
    state.started = true;
    {
        std::lock_guard status_lock(state.status_mutex);
        state.status.current_version = current_version ? current_version : "";
        state.status.state = UpdateStatus::Checking;
    }
    try {
        state.worker = std::thread([&state] {
            UpdateStatus result;
            {
                std::lock_guard lock(state.status_mutex);
                result.current_version = state.status.current_version;
            }
            result.state = UpdateStatus::Failed;
            try {
                std::string body;
                Version current;
                if (fetch(body, state.stop) && parse_version(result.current_version, current)) {
                    std::vector<ReleaseAssetInfo> releases;
                    if (Json(body).releases(releases)) {
                        ReleaseAssetInfo best;
                        if (updater_select_best_release_json(body, result.current_version, best)) {
                            result.latest_version = best.tag;
                            result.release_url = best.html_url;
                            install_assets(result, best);
                            result.state = UpdateStatus::UpdateAvailable;
                        } else {
                            bool valid = false;
                            for (const auto& r : releases) {
                                Version v;
                                if (!r.draft && parse_version(r.tag, v) &&
                                    r.html_url.starts_with(release_prefix) &&
                                    safe_url(r.html_url)) {
                                    valid = true;
                                    if (result.latest_version.empty() ||
                                        updater_compare_versions(r.tag, result.latest_version) >
                                            0) {
                                        result.latest_version = r.tag;
                                        result.release_url = r.html_url;
                                    }
                                }
                            }
                            if (valid || releases.empty())
                                result.state = UpdateStatus::UpToDate;
                        }
                    }
                }
                if (result.state == UpdateStatus::Failed)
                    result.status_detail = "Release check failed; check connectivity and "
                                           "that curl is installed (Linux)";
            } catch (...) { /* A failed check must never terminate the application. */
            }
            std::lock_guard lock(state.status_mutex);
            state.status = std::move(result);
        });
    } catch (...) {
        std::lock_guard lock(state.status_mutex);
        state.status.state = UpdateStatus::Failed;
    }
}
UpdateStatus updater_get_status() {
    auto& state = updater();
    std::lock_guard lock(state.status_mutex);
    return state.status;
}
void updater_shutdown() { updater().shutdown(); }

bool open_url_external(const char* url) {
    if (!url || !safe_url(url)) return false;
    // Allow '&' only inside the query string (e.g. pre-filled GitHub Issue URLs),
    // never in the authority or path.
    const char* amp = std::strchr(url, '&');
    const char* q = std::strchr(url, '?');
    if (amp && (!q || amp < q)) return false;
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, nullptr, 0);
    if (length <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, wide.data(), length))
        return false;
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(),
                                                 nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#else
    HostEnvironment environment;
    int error_pipe[2];
    if (!make_pipe(error_pipe)) return false;
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null_fd < 0) { close(error_pipe[0]); close(error_pipe[1]); return false; }
    const pid_t pid = fork();
    if (pid == 0) {
        close(error_pipe[0]);
        if (setsid() >= 0) {
            const pid_t grandchild = fork();
            if (grandchild > 0) _exit(0);
            if (grandchild == 0) {
                if (redirect_fd(null_fd, STDIN_FILENO) && redirect_fd(null_fd, STDOUT_FILENO) &&
                    redirect_fd(null_fd, STDERR_FILENO)) {
                    if (null_fd > STDERR_FILENO) close(null_fd);
                    for (int fd = 3; fd < 1024; ++fd)
                        if (fd != error_pipe[1]) close(fd);
                    environ = environment.pointers.data();
                    const char* args[] = {"xdg-open", url, nullptr};
                    execvp(args[0], const_cast<char* const*>(args));
                }
            }
        }
        const char error = 1;
        const auto ignored = write(error_pipe[1], &error, 1);
        (void)ignored;
        _exit(127);
    }
    close(error_pipe[1]); close(null_fd);
    if (pid < 0) { close(error_pipe[0]); return false; }
    int status = 0;
    const bool reaped = wait_child(pid, &status, 0) == pid;
    char error = 0;
    ssize_t count;
    do { count = read(error_pipe[0], &error, 1); } while (count < 0 && errno == EINTR);
    close(error_pipe[0]);
    return reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0 && count == 0;
#endif
}

NetSelfTestResult net_self_test_overedlink(const std::string& raw_host,
                                           int rpcn_port,
                                           int udp_port)
{
    NetSelfTestResult res;
    std::string host = raw_host;
    while (!host.empty() && (host.front() == ' ' || host.front() == '\t')) host.erase(host.begin());
    while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.pop_back();
    if (host.empty() || host.size() > 253u) {
        res.summary = "Invalid server host.";
        return res;
    }
    for (char c : host) {
        if (!alpha(c) && !digit(c) && c != '.' && c != '-') {
            res.summary = "Invalid characters in server host.";
            return res;
        }
    }
    if (rpcn_port <= 0 || rpcn_port > 65535) rpcn_port = 31313;
    if (udp_port <= 0 || udp_port > 65535) udp_port = 36100;

    // 1. HTTPS /api/world/status probe (TLS + HTTP status + latency)
    {
        const auto t0 = Clock::now();
#ifdef _WIN32
        HINTERNET raw = WinHttpOpen(L"OveredV-NetTest", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!raw) raw = WinHttpOpen(L"OveredV-NetTest", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        InternetHandle sess(raw);
        int wlen = MultiByteToWideChar(CP_UTF8, 0, host.c_str(), -1, nullptr, 0);
        std::wstring whost(wlen > 0 ? static_cast<size_t>(wlen - 1) : 0u, L'\0');
        if (wlen > 1) MultiByteToWideChar(CP_UTF8, 0, host.c_str(), -1, whost.data(), wlen);
        if (sess.handle && !whost.empty()) {
            WinHttpSetTimeouts(sess.handle, 3000, 3000, 3000, 4000);
            DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(sess.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
            InternetHandle conn(WinHttpConnect(sess.handle, whost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
            if (conn.handle) {
                InternetHandle req(WinHttpOpenRequest(conn.handle, L"GET", L"/api/world/status",
                                                      nullptr, WINHTTP_NO_REFERER,
                                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
                if (req.handle &&
                    WinHttpSendRequest(req.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(req.handle, nullptr)) {
                    DWORD status_code = 0, sz = sizeof(status_code);
                    if (WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                            WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sz,
                                            WINHTTP_NO_HEADER_INDEX)) {
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
                        res.https_ms = static_cast<int>(ms);
                        res.https_ok = (status_code >= 200u && status_code < 400u);
                        res.https_detail = "HTTP " + std::to_string(status_code) + " (" + std::to_string(res.https_ms) + "ms)";
                    }
                }
            }
        }
        if (res.https_detail.empty()) res.https_detail = "TLS/HTTPS unreachable";
#else
        const std::string url = "https://" + host + "/api/world/status";
        HostEnvironment environment;
        int pfd[2];
        if (make_pipe(pfd)) {
            const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
            const pid_t pid = fork();
            if (pid == 0) {
                close(pfd[0]);
                if (null_fd >= 0) {
                    redirect_fd(null_fd, STDIN_FILENO);
                    redirect_fd(null_fd, STDERR_FILENO);
                    if (null_fd > STDERR_FILENO) close(null_fd);
                }
                redirect_fd(pfd[1], STDOUT_FILENO);
                if (pfd[1] > STDERR_FILENO) close(pfd[1]);
                for (int fd = 3; fd < 1024; ++fd) close(fd);
                environ = environment.pointers.data();
                const char* args[] = {
                    "curl", "-q", "-sS", "--proto", "=https", "--tlsv1.2",
                    "--connect-timeout", "3", "--max-time", "5",
                    "-o", "/dev/null", "-w", "%{http_code}", url.c_str(), nullptr
                };
                execvp(args[0], const_cast<char* const*>(args));
                _exit(127);
            }
            close(pfd[1]);
            if (null_fd >= 0) close(null_fd);
            std::string out_code;
            if (pid > 0) {
                char buf[32]{};
                ssize_t n = 0;
                while ((n = read(pfd[0], buf, sizeof(buf) - 1)) > 0) {
                    out_code.append(buf, static_cast<size_t>(n));
                    if (out_code.size() >= 16) break;
                }
                int st = 0;
                wait_child(pid, &st, 0);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
                int code = 0;
                if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && !out_code.empty()) {
                    code = std::atoi(out_code.c_str());
                }
                if (code >= 200 && code < 400) {
                    res.https_ok = true;
                    res.https_ms = static_cast<int>(ms);
                    res.https_detail = "HTTP " + std::to_string(code) + " (" + std::to_string(res.https_ms) + "ms)";
                } else if (code > 0) {
                    res.https_ms = static_cast<int>(ms);
                    res.https_detail = "HTTP " + std::to_string(code);
                } else {
                    res.https_detail = "TLS/HTTPS unreachable";
                }
            }
            close(pfd[0]);
        }
        if (res.https_detail.empty()) res.https_detail = "TLS/HTTPS check failed";
#endif
    }

    // 2. TCP reachability to RPCN port + 3. UDP route check to relay port
    {
#ifdef _WIN32
        WSADATA wsa{};
        const bool wsa_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
        // TCP non-blocking connect (3s timeout)
        {
            const auto t0 = Clock::now();
            struct addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            struct addrinfo* ai = nullptr;
            const std::string pstr = std::to_string(rpcn_port);
            if (getaddrinfo(host.c_str(), pstr.c_str(), &hints, &ai) == 0 && ai) {
                for (struct addrinfo* cur = ai; cur && !res.rpcn_tcp_ok; cur = cur->ai_next) {
#ifdef _WIN32
                    SOCKET s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
                    if (s == INVALID_SOCKET) continue;
                    u_long nb = 1;
                    ioctlsocket(s, FIONBIO, &nb);
                    int rc = connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen));
                    if (rc == 0) {
                        res.rpcn_tcp_ok = true;
                    } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
                        fd_set wfds;
                        FD_ZERO(&wfds);
                        FD_SET(s, &wfds);
                        timeval tv{3, 0};
                        if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                            int so_err = 0;
                            int elen = sizeof(so_err);
                            if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &elen) == 0 && so_err == 0) {
                                res.rpcn_tcp_ok = true;
                            }
                        }
                    }
                    closesocket(s);
#else
                    int s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
                    if (s < 0) continue;
                    int fl = fcntl(s, F_GETFL, 0);
                    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
                    int rc = connect(s, cur->ai_addr, cur->ai_addrlen);
                    if (rc == 0) {
                        res.rpcn_tcp_ok = true;
                    } else if (errno == EINPROGRESS) {
                        struct pollfd pfd{};
                        pfd.fd = s;
                        pfd.events = POLLOUT;
                        if (poll(&pfd, 1, 3000) > 0 && (pfd.revents & POLLOUT)) {
                            int so_err = 0;
                            socklen_t elen = sizeof(so_err);
                            if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0) {
                                res.rpcn_tcp_ok = true;
                            }
                        }
                    }
                    close(s);
#endif
                }
                freeaddrinfo(ai);
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
                if (res.rpcn_tcp_ok) {
                    res.rpcn_tcp_ms = static_cast<int>(ms);
                    res.rpcn_detail = "TCP :" + std::to_string(rpcn_port) + " OK (" + std::to_string(res.rpcn_tcp_ms) + "ms)";
                } else {
                    res.rpcn_detail = "TCP :" + std::to_string(rpcn_port) + " blocked/timeout";
                }
            } else {
                res.rpcn_detail = "DNS failed";
            }
        }

        // UDP route probe
        {
            struct addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_DGRAM;
            struct addrinfo* ai = nullptr;
            const std::string pstr = std::to_string(udp_port);
            if (getaddrinfo(host.c_str(), pstr.c_str(), &hints, &ai) == 0 && ai) {
                for (struct addrinfo* cur = ai; cur && !res.udp_ok; cur = cur->ai_next) {
#ifdef _WIN32
                    SOCKET s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
                    if (s == INVALID_SOCKET) continue;
                    const char ping[4] = {'O', 'V', 'P', '1'};
                    if (connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen)) == 0 &&
                        send(s, ping, 4, 0) == 4) {
                        res.udp_ok = true;
                    }
                    closesocket(s);
#else
                    int s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
                    if (s < 0) continue;
                    const char ping[4] = {'O', 'V', 'P', '1'};
                    if (connect(s, cur->ai_addr, cur->ai_addrlen) == 0 &&
                        send(s, ping, 4, 0) == 4) {
                        res.udp_ok = true;
                    }
                    close(s);
#endif
                }
                freeaddrinfo(ai);
                res.udp_detail = res.udp_ok ? ("UDP :" + std::to_string(udp_port) + " route OK")
                                            : ("UDP :" + std::to_string(udp_port) + " send failed");
            } else {
                res.udp_detail = "UDP DNS failed";
            }
        }
#ifdef _WIN32
        if (wsa_ok) WSACleanup();
#endif
    }

    res.ok = res.https_ok && res.rpcn_tcp_ok;
    res.summary = (res.ok ? "OVEREDLINK OK - " : "OVEREDLINK ISSUE - ") +
                  std::string("API: ") + res.https_detail +
                  " | RPCN: " + res.rpcn_detail +
                  " | Relay: " + res.udp_detail;
    return res;
}

bool parse_overedlink_world_status_json(const std::string& json, ServerLiveStatus& io_status)
{
    if (json.empty() || json.size() > max_response)
        return false;
    ServerLiveStatus parsed = io_status;
    if (!Json(json).world_status(parsed))
        return false;
    parsed.api_ok = true;
    io_status = std::move(parsed);
    return true;
}

namespace {

bool is_clean_probe_host(const std::string& host)
{
    if (host.empty() || host.size() > 253u) return false;
    if (host.front() == '.' || host.front() == '-' || host.back() == '-') return false;
    for (char c : host) {
        if (!alpha(c) && !digit(c) && c != '.' && c != '-') return false;
    }
    return true;
}

bool is_loopback_probe_host(const std::string& raw)
{
    std::string h = raw;
    while (!h.empty() && h.back() == '.') h.pop_back();
    for (char& c : h) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return h == "localhost" || h == "127.0.0.1" || h.rfind("127.", 0) == 0;
}

bool tcp_connect_probe_ms(const std::string& host, int port, int timeout_ms, int& out_ms)
{
    out_ms = -1;
    if (port <= 0 || port > 65535 || !is_clean_probe_host(host)) return false;
    const auto t0 = Clock::now();
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* ai = nullptr;
    const std::string pstr = std::to_string(port);
    if (getaddrinfo(host.c_str(), pstr.c_str(), &hints, &ai) != 0 || !ai) return false;
    bool ok = false;
    for (struct addrinfo* cur = ai; cur && !ok; cur = cur->ai_next) {
#ifdef _WIN32
        SOCKET s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen));
        if (rc == 0) {
            ok = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{ timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
            if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                int so_err = 0;
                int elen = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &elen) == 0 && so_err == 0) {
                    ok = true;
                }
            }
        }
        closesocket(s);
#else
        int s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s < 0) continue;
        int fl = fcntl(s, F_GETFL, 0);
        if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(s, cur->ai_addr, cur->ai_addrlen);
        if (rc == 0) {
            ok = true;
        } else if (errno == EINPROGRESS) {
            struct pollfd pfd{};
            pfd.fd = s;
            pfd.events = POLLOUT;
            if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLOUT)) {
                int so_err = 0;
                socklen_t elen = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0) {
                    ok = true;
                }
            }
        }
        close(s);
#endif
    }
    freeaddrinfo(ai);
    if (ok) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        out_ms = std::max(0, static_cast<int>(ms));
    }
    return ok;
}

// Direct non-blocking socket HTTP/1.1 GET for loopback / LAN self-hosted OveredLink status ports.
bool http_plain_get_body(const std::string& host, int port, const std::string& path,
                         int timeout_ms, std::string& out_body, int* out_ms = nullptr)
{
    out_body.clear();
    if (out_ms) *out_ms = -1;
    if (port <= 0 || port > 65535 || !is_clean_probe_host(host) || path.empty() || path[0] != '/')
        return false;
    const auto t0 = Clock::now();
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* ai = nullptr;
    const std::string pstr = std::to_string(port);
    if (getaddrinfo(host.c_str(), pstr.c_str(), &hints, &ai) != 0 || !ai) return false;

    std::string raw_resp;
    bool connected = false;
    for (struct addrinfo* cur = ai; cur && !connected; cur = cur->ai_next) {
#ifdef _WIN32
        SOCKET s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen));
        if (rc == 0) {
            connected = true;
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{ timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
            if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                int so_err = 0, elen = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &elen) == 0 && so_err == 0)
                    connected = true;
            }
        }
        if (connected) {
            if (out_ms) {
                *out_ms = std::max(0, static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
            }
            const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + pstr +
                                    "\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
            std::size_t sent = 0;
            const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
            while (sent < req.size() && Clock::now() < deadline) {
                int n = send(s, req.data() + sent, static_cast<int>(req.size() - sent), 0);
                if (n > 0) sent += static_cast<std::size_t>(n);
                else if (WSAGetLastError() == WSAEWOULDBLOCK) {
                    fd_set wf; FD_ZERO(&wf); FD_SET(s, &wf);
                    timeval tv{0, 50000};
                    select(0, nullptr, &wf, nullptr, &tv);
                } else break;
            }
            char buf[4096];
            while (sent == req.size() && Clock::now() < deadline && raw_resp.size() < max_response) {
                fd_set rf; FD_ZERO(&rf); FD_SET(s, &rf);
                timeval tv{0, 100000};
                int sr = select(0, &rf, nullptr, nullptr, &tv);
                if (sr > 0) {
                    int n = recv(s, buf, sizeof(buf), 0);
                    if (n > 0) raw_resp.append(buf, static_cast<std::size_t>(n));
                    else if (n == 0) break;
                    else if (WSAGetLastError() != WSAEWOULDBLOCK) break;
                } else if (sr < 0) break;
            }
        }
        closesocket(s);
#else
        int s = socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s < 0) continue;
        int fl = fcntl(s, F_GETFL, 0);
        if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
        int rc = connect(s, cur->ai_addr, cur->ai_addrlen);
        if (rc == 0) {
            connected = true;
        } else if (errno == EINPROGRESS) {
            struct pollfd pfd{ s, POLLOUT, 0 };
            if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLOUT)) {
                int so_err = 0; socklen_t elen = sizeof(so_err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0)
                    connected = true;
            }
        }
        if (connected) {
            if (out_ms) {
                *out_ms = std::max(0, static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
            }
            const std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + pstr +
                                    "\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
            std::size_t sent = 0;
            const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
            while (sent < req.size() && Clock::now() < deadline) {
                ssize_t n = send(s, req.data() + sent, req.size() - sent,
#ifdef MSG_NOSIGNAL
                                 MSG_NOSIGNAL
#else
                                 0
#endif
                );
                if (n > 0) sent += static_cast<std::size_t>(n);
                else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                    struct pollfd pfd{ s, POLLOUT, 0 };
                    poll(&pfd, 1, 50);
                } else break;
            }
            char buf[4096];
            while (sent == req.size() && Clock::now() < deadline && raw_resp.size() < max_response) {
                struct pollfd pfd{ s, POLLIN, 0 };
                int pr = poll(&pfd, 1, 100);
                if (pr > 0) {
                    ssize_t n = recv(s, buf, sizeof(buf), 0);
                    if (n > 0) raw_resp.append(buf, static_cast<std::size_t>(n));
                    else if (n == 0) break;
                    else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
                } else if (pr < 0 && errno != EINTR) break;
            }
        }
        close(s);
#endif
    }
    freeaddrinfo(ai);
    if (raw_resp.empty()) return false;
    const auto hdr_end = raw_resp.find("\r\n\r\n");
    if (hdr_end == std::string::npos) return false;
    const std::string_view status_line(raw_resp.data(), raw_resp.find("\r\n"));
    if (status_line.find(" 200") == std::string_view::npos) return false;
    std::string body = raw_resp.substr(hdr_end + 4);
    /* Handle simple Transfer-Encoding: chunked if a reverse proxy chunks small JSON. */
    const std::string_view headers(raw_resp.data(), hdr_end);
    if (headers.find("chunked") != std::string_view::npos ||
        headers.find("Chunked") != std::string_view::npos) {
        std::string unchunked;
        std::size_t p = 0;
        while (p < body.size()) {
            const auto crlf = body.find("\r\n", p);
            if (crlf == std::string::npos) break;
            std::size_t csz = 0;
            bool hex_ok = (crlf > p);
            for (std::size_t k = p; k < crlf && hex_ok; ++k) {
                const char c = body[k];
                if (c == ';') break;
                unsigned v = 0;
                if (digit(c)) v = static_cast<unsigned>(c - '0');
                else if (c >= 'a' && c <= 'f') v = static_cast<unsigned>(c - 'a') + 10u;
                else if (c >= 'A' && c <= 'F') v = static_cast<unsigned>(c - 'A') + 10u;
                else { hex_ok = false; break; }
                csz = (csz << 4u) + v;
                if (csz > max_response) { hex_ok = false; break; }
            }
            if (!hex_ok) break;
            p = crlf + 2;
            if (csz == 0) { body = std::move(unchunked); break; }
            if (p + csz > body.size()) break;
            unchunked.append(body, p, csz);
            p += csz;
            if (p + 2 <= body.size() && body[p] == '\r' && body[p + 1] == '\n') p += 2;
        }
    }
    out_body = std::move(body);
    return !out_body.empty();
}

bool https_get_status_body(const std::string& host, int port, const std::string& path,
                           bool insecure_tls, std::string& out_body, int* out_ms = nullptr)
{
    out_body.clear();
    if (out_ms) *out_ms = -1;
    if (!is_clean_probe_host(host) || port <= 0 || port > 65535 || path.empty() || path[0] != '/')
        return false;
    const auto t0 = Clock::now();
#ifdef _WIN32
    HINTERNET raw = WinHttpOpen(L"OveredV-StatusBrowser", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!raw) raw = WinHttpOpen(L"OveredV-StatusBrowser", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    InternetHandle sess(raw);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, host.c_str(), -1, nullptr, 0);
    int plen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (!sess.handle || wlen <= 1 || plen <= 1) return false;
    std::wstring whost(static_cast<size_t>(wlen - 1), L'\0');
    std::wstring wpath(static_cast<size_t>(plen - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, host.c_str(), -1, whost.data(), wlen);
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), plen);
    WinHttpSetTimeouts(sess.handle, 2000, 2000, 2000, 2500);
    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(sess.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
    InternetHandle conn(WinHttpConnect(sess.handle, whost.c_str(), static_cast<INTERNET_PORT>(port), 0));
    if (!conn.handle) return false;
    InternetHandle req(WinHttpOpenRequest(conn.handle, L"GET", wpath.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          WINHTTP_FLAG_SECURE));
    if (!req.handle) return false;
    if (insecure_tls) {
        DWORD sec = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                    SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        WinHttpSetOption(req.handle, WINHTTP_OPTION_SECURITY_FLAGS, &sec, sizeof(sec));
    }
    if (!WinHttpSendRequest(req.handle, L"Accept: application/json\r\n", static_cast<DWORD>(-1L),
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.handle, nullptr)) {
        return false;
    }
    DWORD status_code = 0, sz = sizeof(status_code);
    if (!WinHttpQueryHeaders(req.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sz, WINHTTP_NO_HEADER_INDEX) ||
        status_code != 200u) {
        return false;
    }
    if (out_ms) {
        *out_ms = std::max(0, static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
    }
    std::array<char, 4096> buf{};
    for (;;) {
        DWORD rd = 0;
        if (!WinHttpReadData(req.handle, buf.data(), static_cast<DWORD>(buf.size()), &rd)) return false;
        if (rd == 0) return !out_body.empty();
        if (rd > max_response - out_body.size()) return false;
        out_body.append(buf.data(), rd);
    }
#else
    const std::string url = "https://" + host + (port == 443 ? "" : (":" + std::to_string(port))) + path;
    if (!safe_url(url)) return false;
    HostEnvironment environment;
    int pfd[2];
    if (!make_pipe(pfd)) return false;
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    const pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        if (null_fd >= 0) {
            redirect_fd(null_fd, STDIN_FILENO);
            redirect_fd(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        redirect_fd(pfd[1], STDOUT_FILENO);
        if (pfd[1] > STDERR_FILENO) close(pfd[1]);
        for (int fd = 3; fd < 1024; ++fd) close(fd);
        environ = environment.pointers.data();
        if (insecure_tls) {
            const char* args[] = {
                "curl", "-q", "-fsS", "-k", "--proto", "=https", "--tlsv1.2",
                "--connect-timeout", "2", "--max-time", "3",
                "-H", "Accept: application/json", url.c_str(), nullptr
            };
            execvp(args[0], const_cast<char* const*>(args));
        } else {
            const char* args[] = {
                "curl", "-q", "-fsS", "--proto", "=https", "--tlsv1.2",
                "--connect-timeout", "2", "--max-time", "3",
                "-H", "Accept: application/json", url.c_str(), nullptr
            };
            execvp(args[0], const_cast<char* const*>(args));
        }
        _exit(127);
    }
    close(pfd[1]);
    if (null_fd >= 0) close(null_fd);
    if (pid <= 0) { close(pfd[0]); return false; }
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(pfd[0], buf, sizeof(buf))) > 0) {
        if (static_cast<std::size_t>(n) > max_response - out_body.size()) {
            out_body.clear();
            break;
        }
        out_body.append(buf, static_cast<std::size_t>(n));
    }
    close(pfd[0]);
    int st = 0;
    wait_child(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || out_body.empty()) {
        out_body.clear();
        return false;
    }
    if (out_ms) {
        *out_ms = std::max(0, static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count()));
    }
    return true;
#endif
}

} // namespace

ServerLiveStatus probe_custom_server_status(const std::string& raw_host,
                                            int game_port,
                                            const std::string& raw_world_host,
                                            int world_port,
                                            int status_port,
                                            bool allow_insecure_or_http,
                                            const char* title_slug)
{
    ServerLiveStatus st;
    st.checked = true;
    auto trim = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        return s;
    };
    const std::string host = trim(raw_host);
    const std::string api_host = is_clean_probe_host(trim(raw_world_host)) ? trim(raw_world_host) : host;
    if (!is_clean_probe_host(host)) {
        st.summary = "Invalid server hostname";
        return st;
    }
    const std::string tslug = (title_slug && std::strcmp(title_slug, "acvd") == 0) ? "acvd" : "acv";
    const std::string status_path = "/api/world/status?title=" + tslug;
    const bool allow_plain_http = allow_insecure_or_http || is_loopback_probe_host(api_host);

#ifdef _WIN32
    WSADATA wsa{};
    const bool wsa_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif

    // 1. Live TCP ping to primary game port (or world_port fallback if primary is UDP-only PSNR)
    int tcp_ms = -1;
    if (game_port >= 1 && game_port <= 65535 && tcp_connect_probe_ms(host, game_port, 1800, tcp_ms)) {
        st.tcp_ok = true;
        st.ping_ms = tcp_ms;
    } else if (world_port >= 1 && world_port <= 65535 && tcp_connect_probe_ms(api_host, world_port, 1500, tcp_ms)) {
        st.ping_ms = tcp_ms;
    }

    // 2. Live OveredLink /api/world/status probe (online pilot count + World Mode availability)
    std::string body;
    int api_ms = -1;
    if (status_port >= 1 && status_port <= 65535) {
        if (allow_plain_http && http_plain_get_body(api_host, status_port, status_path, 2000, body, &api_ms)) {
            parse_overedlink_world_status_json(body, st);
        }
        if (!st.api_ok && https_get_status_body(api_host, status_port, status_path, allow_insecure_or_http, body, &api_ms)) {
            parse_overedlink_world_status_json(body, st);
        }
    } else {
        if (https_get_status_body(api_host, 443, status_path, allow_insecure_or_http, body, &api_ms)) {
            parse_overedlink_world_status_json(body, st);
        }
        if (!st.api_ok && allow_plain_http) {
            if (http_plain_get_body(api_host, 8080, status_path, 1500, body, &api_ms)) {
                parse_overedlink_world_status_json(body, st);
            } else if (world_port >= 1 && world_port <= 65535 &&
                       http_plain_get_body(api_host, world_port, status_path, 1500, body, &api_ms)) {
                parse_overedlink_world_status_json(body, st);
            }
        }
    }

    if (st.ping_ms < 0 && api_ms >= 0) {
        st.ping_ms = api_ms;
    }
    st.reachable = st.tcp_ok || st.api_ok || st.ping_ms >= 0;

#ifdef _WIN32
    if (wsa_ok) WSACleanup();
#endif

    if (!st.reachable) {
        st.summary = "OFFLINE / UNREACHABLE";
        return st;
    }
    std::string sum = (st.ping_ms >= 0) ? (std::to_string(st.ping_ms) + " ms") : std::string("ONLINE");
    if (st.pilot_count_known) {
        sum += "  |  " + std::to_string(st.online_pilots) +
               (st.online_pilots == 1 ? " Pilot" : " Pilots");
    } else {
        sum += "  |  Pilots: N/A";
    }
    if (st.world_known) {
        sum += st.world_available ? "  |  World: ONLINE" : "  |  World: OFF";
    } else {
        sum += "  |  World: N/A";
    }
    st.summary = std::move(sum);
    return st;
}

} // namespace acv
