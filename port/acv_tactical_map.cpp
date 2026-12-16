#include "acv_tactical_map.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#endif
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace acv {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t max_response = 128U * 1024U;
bool digit(char c) { return c >= '0' && c <= '9'; }
class Json {
    std::string_view text_;
    size_t pos_ = 0;
    void whitespace() {
        while (pos_ < text_.size() && std::string_view(" \t\r\n").find(text_[pos_]) != std::string_view::npos) ++pos_;
    }
    bool take(char c) {
        whitespace();
        if (pos_ == text_.size() || text_[pos_] != c) return false;
        ++pos_; return true;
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
                    if (cp == 0) return false;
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

    bool number(std::string_view& token, bool integer) {
        whitespace();
        const size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        if (pos_ == text_.size() || !digit(text_[pos_])) return false;
        if (text_[pos_] == '0') ++pos_;
        else while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        if (!integer && pos_ < text_.size() && text_[pos_] == '.') {
            const size_t first = ++pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (first == pos_) return false;
        }
        if (!integer && pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const size_t first = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (first == pos_) return false;
        }
        token = text_.substr(start, pos_ - start); return true;
    }
    template<class T> bool count(T& out) {
        std::string_view token;
        if (!number(token, true)) return false;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), out);
        return result.ec == std::errc{} && result.ptr == token.data() + token.size() && out >= 0;
    }
    bool coordinate(float& out, double limit) {
        std::string_view token;
        if (!number(token, false)) return false;
        double value = 0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size() ||
            !std::isfinite(value) || value < -limit || value > limit) return false;
        out = static_cast<float>(value); return true;
    }
    bool region(MapRegionDot& dot) {
        if (!take('{')) return false;
        unsigned seen = 0;
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            unsigned bit = key == "region" ? 1 : key == "lat" ? 2 : key == "lon" ? 4 :
                key == "pilots" ? 8 : key == "open_rooms" ? 16 : key == "in_match" ? 32 :
                key == "overed_pilots" ? 64 : key == "unranked_pilots" ? 128 :
                key == "independent_pilots" ? 256 : 0;
            if (!bit || (seen & bit)) return false;
            seen |= bit;
            bool ok = false;
            switch (bit) {
            case 1: ok = string(dot.region) && dot.region.size() <= 64; break;
            case 2: ok = coordinate(dot.lat, 90); break;
            case 4: ok = coordinate(dot.lon, 180); break;
            case 8: ok = count(dot.pilots); break;
            case 16: ok = count(dot.open_rooms); break;
            case 32: ok = count(dot.in_match); break;
            case 64: ok = count(dot.overed_pilots); break;
            case 128:
            case 256: {
                int v = 0;
                ok = count(v);
                if (ok) {
                    const unsigned other = (bit == 128) ? 256u : 128u;
                    if ((seen & other) && v != dot.independent_pilots) ok = false;
                    dot.independent_pilots = v;
                }
                break;
            }
            }
            if (!ok) return false;
            if (take('}')) return (seen & 63u) == 63u;
        } while (take(','));
        return false;
    }
    bool regions(std::vector<MapRegionDot>& dots) {
        if (!take('[')) return false;
        if (take(']')) return true;
        do {
            if (dots.size() == 128) return false;
            MapRegionDot dot;
            if (!region(dot)) return false;
            dots.push_back(std::move(dot));
            if (take(']')) return true;
        } while (take(','));
        return false;
    }
    bool skip_literal(std::string_view lit) {
        whitespace();
        if (text_.substr(pos_, lit.size()) != lit) return false;
        pos_ += lit.size();
        return true;
    }
    bool skip_value(int depth) {
        if (depth > 16) return false;
        whitespace();
        if (pos_ == text_.size()) return false;
        const char c = text_[pos_];
        if (c == '"') {
            std::string dummy;
            return string(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (take('}')) return true;
            do {
                std::string k;
                if (!string(k) || !take(':') || !skip_value(depth + 1)) return false;
                if (take('}')) return true;
            } while (take(','));
            return false;
        }
        if (c == '[') {
            ++pos_;
            if (take(']')) return true;
            do {
                if (!skip_value(depth + 1)) return false;
                if (take(']')) return true;
            } while (take(','));
            return false;
        }
        if (c == 't') return skip_literal("true");
        if (c == 'f') return skip_literal("false");
        if (c == 'n') return skip_literal("null");
        std::string_view num_tok;
        return number(num_tok, false);
    }
    static bool has_control_char(std::string_view s) {
        for (unsigned char ch : s) {
            if (ch < 0x20u || ch == 0x7fu) return true;
        }
        return false;
    }
    static std::string normalize_level(std::string_view s) {
        if (s == "event" || s == "EVENT") return "event";
        if (s == "warn" || s == "warning" || s == "alert" || s == "WARN") return "warn";
        if (s == "maint" || s == "maintenance" || s == "MAINT") return "maint";
        return "info";
    }
    static bool valid_http_url(std::string_view u) {
        if (u.empty() || u.size() > 256 || has_control_char(u)) return false;
        const bool is_https = u.starts_with("https://");
        const bool is_http  = u.starts_with("http://");
        if (!is_https && !is_http) return false;
        const size_t host_start = is_https ? 8u : 7u;
        if (host_start >= u.size()) return false;
        for (char ch : u) {
            if (ch == ' ' || ch == '\t' || ch == '"' || ch == '<' || ch == '>') return false;
        }
        return u[host_start] != '/' && u[host_start] != '?';
    }
    bool parse_announcement_obj(ServerAnnouncement& out, int64_t now_unix) {
        if (skip_literal("null")) {
            out = {};
            return true;
        }
        if (!take('{')) return false;
        ServerAnnouncement a;
        if (!take('}')) {
            do {
                std::string key;
                if (!string(key) || !take(':')) return false;
                if (key == "id") {
                    if (!string(a.id)) return false;
                } else if (key == "level") {
                    if (!string(a.level)) return false;
                } else if (key == "title") {
                    if (!string(a.title)) return false;
                } else if (key == "message") {
                    if (!string(a.message)) return false;
                } else if (key == "url") {
                    if (!string(a.url)) return false;
                } else if (key == "updated_unix") {
                    if (!count(a.updated_unix)) return false;
                } else if (key == "expires_unix") {
                    if (!count(a.expires_unix)) return false;
                } else {
                    if (!skip_value(1)) return false;
                }
                if (take('}')) break;
                if (!take(',')) return false;
            } while (true);
        }
        if (a.message.empty() || a.message.size() > 240 || has_control_char(a.message)) {
            out = {};
            return true;
        }
        if (a.title.size() > 64 || has_control_char(a.title)) a.title.clear();
        if (a.id.size() > 64 || has_control_char(a.id)) a.id.clear();
        if (a.id.empty()) a.id = a.message;
        a.level = normalize_level(a.level);
        if (!valid_http_url(a.url)) a.url.clear();
        if (now_unix > 0 && a.expires_unix > 0 && now_unix >= a.expires_unix) {
            out = {};
            return true;
        }
        a.active = true;
        out = std::move(a);
        return true;
    }
    bool parse_bool(bool& out) {
        if (skip_literal("true")) { out = true; return true; }
        if (skip_literal("false")) { out = false; return true; }
        return false;
    }
    bool parse_reset_result_obj(WorldResetSaveResult& out) {
        if (skip_literal("null")) return true;
        if (!take('{')) return false;
        if (take('}')) return true;
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            if (key == "existed") {
                if (!parse_bool(out.existed)) return false;
            } else if (key == "prev_money") {
                if (!count(out.prev_money)) return false;
            } else if (key == "prev_parts_count") {
                if (!count(out.prev_parts_count)) return false;
            } else if (key == "prev_grown_parts") {
                if (!count(out.prev_grown_parts)) return false;
            } else if (key == "prev_team_name") {
                if (!string(out.prev_team_name)) return false;
            } else if (key == "team_dissolved") {
                if (!parse_bool(out.team_dissolved)) return false;
            } else if (key == "backup_taken") {
                if (!parse_bool(out.backup_taken)) return false;
            } else {
                if (!skip_value(1)) return false;
            }
            if (take('}')) return true;
        } while (take(','));
        return false;
    }
public:
    explicit Json(std::string_view text) : text_(text) {}
    bool parse_pilot_probe(WorldPilotProbe& out) {
        out = {};
        if (!take('{')) return false;
        if (take('}')) { whitespace(); return pos_ == text_.size(); }
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            if (key == "found") {
                if (!parse_bool(out.found)) return false;
            } else if (key == "pilot" || key == "name") {
                if (!string(out.name)) return false;
            } else if (key == "team_name") {
                if (!string(out.team_name)) return false;
            } else if (key == "rank") {
                if (!count(out.rank)) return false;
            } else if (key == "parts_count") {
                if (!count(out.parts_count)) return false;
            } else if (key == "grown_parts") {
                if (!count(out.grown_parts)) return false;
            } else if (key == "last_seen_unix") {
                if (!count(out.last_seen_unix)) return false;
            } else {
                if (!skip_value(1)) return false;
            }
            if (take('}')) {
                whitespace();
                if (pos_ != text_.size()) return false;
                if (has_control_char(out.name) || out.name.size() > 64) out.name.clear();
                if (has_control_char(out.team_name) || out.team_name.size() > 64) out.team_name.clear();
                out.checked = true;
                out.ok = true;
                return true;
            }
        } while (take(','));
        return false;
    }
    bool parse_reset_save(WorldResetSaveResult& out) {
        out = {};
        if (!take('{')) return false;
        if (take('}')) { whitespace(); return pos_ == text_.size(); }
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            if (key == "ok") {
                if (!parse_bool(out.ok)) return false;
            } else if (key == "message") {
                if (!string(out.message)) return false;
            } else if (key == "error") {
                if (!string(out.error)) return false;
            } else if (key == "result") {
                if (!parse_reset_result_obj(out)) return false;
            } else {
                if (!skip_value(1)) return false;
            }
            if (take('}')) {
                whitespace();
                if (pos_ != text_.size()) return false;
                if (has_control_char(out.message) || out.message.size() > 240) out.message.clear();
                if (has_control_char(out.error) || out.error.size() > 240) out.error.clear();
                if (has_control_char(out.prev_team_name) || out.prev_team_name.size() > 64) out.prev_team_name.clear();
                return true;
            }
        } while (take(','));
        return false;
    }
    bool parse_world_status(ServerAnnouncement& out, int64_t now_unix) {
        out = {};
        if (!take('{')) return false;
        if (take('}')) { whitespace(); return pos_ == text_.size(); }
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            if (key == "announcement") {
                if (!parse_announcement_obj(out, now_unix)) return false;
            } else {
                if (!skip_value(1)) return false;
            }
            if (take('}')) { whitespace(); return pos_ == text_.size(); }
        } while (take(','));
        return false;
    }
    bool parse(TacticalMapSnapshot& out) {
        if (!take('{')) return false;
        unsigned seen = 0;
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            unsigned bit = key == "updated_unix" ? 1 : key == "total_pilots" ? 2 :
                key == "open_rooms" ? 4 : key == "in_match" ? 8 : key == "regions" ? 16 :
                key == "overed_pilots" ? 32 : key == "unranked_pilots" ? 64 :
                key == "independent_pilots" ? 128 : 0;
            if (!bit || (seen & bit)) return false;
            seen |= bit;
            bool ok = false;
            switch (bit) {
            case 1: ok = count(out.updated_unix); break;
            case 2: ok = count(out.total_pilots); break;
            case 4: ok = count(out.open_rooms); break;
            case 8: ok = count(out.in_match); break;
            case 16: ok = regions(out.regions); break;
            case 32: ok = count(out.overed_pilots); break;
            case 64:
            case 128: {
                int v = 0;
                ok = count(v);
                if (ok) {
                    const unsigned other = (bit == 64) ? 128u : 64u;
                    if ((seen & other) && v != out.independent_pilots) ok = false;
                    out.independent_pilots = v;
                }
                break;
            }
            }
            if (!ok) return false;
            if (take('}')) { whitespace(); return (seen & 31u) == 31u && pos_ == text_.size(); }
        } while (take(','));
        return false;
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
// Async WinHTTP lets the worker enforce one total deadline and safely cancel
// outstanding I/O. Callback state survives cancellation until HANDLE_CLOSING.
struct HttpCompletion {
    std::array<char, 4096> buffer{};
    std::string post_body; // Owned until HANDLE_CLOSING so async WinHttpSendRequest never UAFs on timeout.
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<DWORD> status{0}, bytes{0};
    ~HttpCompletion() {
        if (!post_body.empty()) {
            volatile char* p = post_body.data();
            for (size_t i = 0; i < post_body.size(); ++i) p[i] = '\0';
            post_body.clear();
        }
        if (event) CloseHandle(event);
    }
};
void CALLBACK http_complete(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD bytes) {
    if (!context) return;
    auto* owner = reinterpret_cast<std::shared_ptr<HttpCompletion>*>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) { delete owner; return; }
    if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE ||
        status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
        status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE ||
        status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        const auto completion = *owner;
        completion->bytes.store(bytes);
        completion->status.store(status);
        SetEvent(completion->event);
    }
}
bool fetch(const std::string& url, std::string& body, const std::atomic<bool>& stop) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    const std::wstring wide(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) return false;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring req_path_w;
    if (parts.lpszUrlPath && parts.dwUrlPathLength > 0)
        req_path_w.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo && parts.dwExtraInfoLength > 0)
        req_path_w.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (req_path_w.empty()) req_path_w = L"/";
    HINTERNET raw = WinHttpOpen(L"OveredV-TacticalMap", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!raw) raw = WinHttpOpen(L"OveredV-TacticalMap", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    InternetHandle session(raw);
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 5000, 5000, 5000, 5000)) return false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS,
                         &protocols, sizeof(protocols))) return false;
    InternetHandle connection(WinHttpConnect(session.handle, host.c_str(), parts.nPort, 0));
    if (!connection.handle) return false;
    const auto completion = std::make_shared<HttpCompletion>();
    if (!completion->event) return false;
    // Declared after completion, so it closes before the worker's state reference.
    InternetHandle request(WinHttpOpenRequest(connection.handle, L"GET", req_path_w.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!request.handle) return false;
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return false;
    DWORD autologon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_AUTOLOGON_POLICY,
                         &autologon, sizeof(autologon))) return false;
    auto callback_owner = std::make_unique<std::shared_ptr<HttpCompletion>>(completion);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(callback_owner.get());
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE,
                         &context, sizeof(context))) return false;
    if (WinHttpSetStatusCallback(request.handle, http_complete,
        WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
        0) == WINHTTP_INVALID_STATUS_CALLBACK) return false;
    callback_owner.release(); // HANDLE_CLOSING releases the callback's reference.
    const auto wait = [&](DWORD expected) {
        while (!stop.load() && Clock::now() < deadline) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            const DWORD timeout = static_cast<DWORD>(std::clamp<int64_t>(left, 1, 25));
            const DWORD result = WaitForSingleObject(completion->event, timeout);
            if (result == WAIT_OBJECT_0) return completion->status.load() == expected;
            if (result != WAIT_TIMEOUT) return false;
        }
        return false;
    };
    const auto started = [](BOOL result) { return result || GetLastError() == ERROR_IO_PENDING; };
    if (stop.load() || !started(WinHttpSendRequest(request.handle,
        L"Accept: application/json\r\nCache-Control: no-store\r\n", static_cast<DWORD>(-1L),
        WINHTTP_NO_REQUEST_DATA, 0, 0, context)) || !wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
        !started(WinHttpReceiveResponse(request.handle, nullptr)) ||
        !wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return false;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200) return false;
    // Async reads may still own their buffer after a deadline. Keep it in the
    // callback state rather than in the returning worker's stack frame.
    for (;;) {
        if (!started(WinHttpReadData(request.handle, completion->buffer.data(),
                static_cast<DWORD>(completion->buffer.size()), nullptr)) ||
            !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return false;
        const DWORD bytes = completion->bytes.load();
        if (!bytes) return true;
        if (bytes > max_response - body.size()) return false;
        body.append(completion->buffer.data(), bytes);
    }
}
bool http_post_json(const std::string& url, const std::string& json_body,
                    int& out_status, std::string& out_body) {
    out_status = 0;
    out_body.clear();
    const auto deadline = Clock::now() + std::chrono::seconds(8);
    const std::wstring wide(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) return false;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring req_path_w;
    if (parts.lpszUrlPath && parts.dwUrlPathLength > 0)
        req_path_w.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo && parts.dwExtraInfoLength > 0)
        req_path_w.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (req_path_w.empty()) req_path_w = L"/";
    HINTERNET raw = WinHttpOpen(L"OveredV-WorldClient", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!raw) raw = WinHttpOpen(L"OveredV-WorldClient", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    InternetHandle session(raw);
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 6000, 6000, 6000, 8000)) return false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) return false;
    InternetHandle connection(WinHttpConnect(session.handle, host.c_str(), parts.nPort, 0));
    if (!connection.handle) return false;
    const auto completion = std::make_shared<HttpCompletion>();
    if (!completion->event) return false;
    InternetHandle request(WinHttpOpenRequest(connection.handle, L"POST", req_path_w.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!request.handle) return false;
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return false;
    DWORD autologon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_AUTOLOGON_POLICY, &autologon, sizeof(autologon))) return false;
    auto callback_owner = std::make_unique<std::shared_ptr<HttpCompletion>>(completion);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(callback_owner.get());
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) return false;
    if (WinHttpSetStatusCallback(request.handle, http_complete,
        WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
        0) == WINHTTP_INVALID_STATUS_CALLBACK) return false;
    callback_owner.release();
    const auto wait = [&](DWORD expected) {
        while (Clock::now() < deadline) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            const DWORD timeout = static_cast<DWORD>(std::clamp<int64_t>(left, 1, 25));
            const DWORD result = WaitForSingleObject(completion->event, timeout);
            if (result == WAIT_OBJECT_0) return completion->status.load() == expected;
            if (result != WAIT_TIMEOUT) return false;
        }
        return false;
    };
    const auto started = [](BOOL result) { return result || GetLastError() == ERROR_IO_PENDING; };
    const DWORD body_len = static_cast<DWORD>(json_body.size());
    completion->post_body = json_body;
    const bool sent = started(WinHttpSendRequest(request.handle,
        L"Content-Type: application/json\r\nAccept: application/json\r\nCache-Control: no-store\r\n",
        static_cast<DWORD>(-1L),
        body_len ? static_cast<LPVOID>(completion->post_body.data()) : WINHTTP_NO_REQUEST_DATA,
        body_len, body_len, context)) &&
        wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE);
    if (!sent || !started(WinHttpReceiveResponse(request.handle, nullptr)) ||
        !wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return false;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return false;
    out_status = static_cast<int>(status);
    for (;;) {
        if (!started(WinHttpReadData(request.handle, completion->buffer.data(),
                static_cast<DWORD>(completion->buffer.size()), nullptr)) ||
            !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return false;
        const DWORD bytes = completion->bytes.load();
        if (!bytes) return true;
        if (bytes > max_response - out_body.size()) return false;
        out_body.append(completion->buffer.data(), bytes);
    }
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
        for (char** e = environ; *e; ++e) {
            if (marker && std::string_view(*e).starts_with("LD_LIBRARY_PATH=")) continue;
            entries.emplace_back(*e);
        }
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
bool fetch(const std::string& url, std::string& body, const std::atomic<bool>& stop) {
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
        environ = environment.pointers.data();
        const char* args[] = {"curl", "-q", "-fsS", "--proto", "=http,https", "--connect-timeout", "5",
            "--max-time", "5", "--max-filesize", "131072", "-A", "OveredV-TacticalMap",
            "-H", "Accept: application/json", "-H", "Cache-Control: no-store", "--", url.c_str(), nullptr};
        execvp(args[0], const_cast<char* const*>(args));
        _exit(127);
    }
    close(fds[1]); close(null_fd);
    if (pid < 0) { close(fds[0]); return false; }
    bool ok = fcntl(fds[0], F_SETFL, O_NONBLOCK) != -1;
    bool eof = false, reaped = false, owned = true;
    int status = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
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
bool http_post_json(const std::string& url, const std::string& json_body,
                    int& out_status, std::string& out_body) {
    out_status = 0;
    out_body.clear();
    HostEnvironment environment;
    int in_fds[2], out_fds[2];
    if (!make_pipe(in_fds)) return false;
    if (!make_pipe(out_fds)) { close(in_fds[0]); close(in_fds[1]); return false; }
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null_fd < 0) {
        close(in_fds[0]); close(in_fds[1]); close(out_fds[0]); close(out_fds[1]);
        return false;
    }
    const pid_t pid = fork();
    if (pid == 0) {
        close(in_fds[1]);
        close(out_fds[0]);
        if (!redirect_fd(in_fds[0], STDIN_FILENO) ||
            !redirect_fd(out_fds[1], STDOUT_FILENO) ||
            !redirect_fd(null_fd, STDERR_FILENO))
            _exit(127);
        if (in_fds[0] > STDERR_FILENO) close(in_fds[0]);
        if (out_fds[1] > STDERR_FILENO) close(out_fds[1]);
        if (null_fd > STDERR_FILENO) close(null_fd);
        environ = environment.pointers.data();
        const char* args[] = {"curl", "-q", "-sS", "-X", "POST", "--proto", "=http,https",
            "--connect-timeout", "6", "--max-time", "8", "--max-filesize", "65536",
            "-A", "OveredV-WorldClient",
            "-H", "Content-Type: application/json",
            "-H", "Accept: application/json",
            "-H", "Cache-Control: no-store",
            "--data-binary", "@-",
            "-w", "\n%{http_code}", "--", url.c_str(), nullptr};
        execvp(args[0], const_cast<char* const*>(args));
        _exit(127);
    }
    close(in_fds[0]);
    close(out_fds[1]);
    close(null_fd);
    if (pid < 0) { close(in_fds[1]); close(out_fds[0]); return false; }
    // Deliver JSON payload over stdin pipe (never argv) and close write end.
    size_t written = 0;
    while (written < json_body.size()) {
        const ssize_t n = write(in_fds[1], json_body.data() + written, json_body.size() - written);
        if (n > 0) { written += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    close(in_fds[1]);
    bool ok = (written == json_body.size()) && (fcntl(out_fds[0], F_SETFL, O_NONBLOCK) != -1);
    bool eof = false, reaped = false, owned = true;
    int status = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(9);
    std::array<char, 4096> buffer{};
    std::string raw;
    while (ok && Clock::now() < deadline) {
        if (!eof) {
            pollfd descriptor{out_fds[0], POLLIN, 0};
            const int ready = poll(&descriptor, 1, 25);
            if (ready < 0 && errno != EINTR) { ok = false; break; }
            if (ready > 0) {
                const ssize_t count = read(out_fds[0], buffer.data(), buffer.size());
                if (count > 0) {
                    const auto bytes = static_cast<std::size_t>(count);
                    if (bytes > max_response - raw.size()) { ok = false; break; }
                    raw.append(buffer.data(), bytes);
                } else if (count == 0) eof = true;
                else if (errno != EINTR && errno != EAGAIN) { ok = false; break; }
            }
        } else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!reaped) {
            const pid_t result = wait_child(pid, &status, WNOHANG);
            if (result == pid) reaped = true;
            else if (result < 0) { owned = false; ok = false; break; }
        }
        if (eof && reaped) break;
    }
    close(out_fds[0]);
    if (!reaped && owned) {
        kill(pid, SIGKILL);
        reaped = wait_child(pid, &status, 0) == pid;
    }
    if (!ok || !eof || !reaped || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return false;
    const size_t nl = raw.rfind('\n');
    if (nl == std::string::npos) return false;
    const std::string code_str = raw.substr(nl + 1);
    int http_code = 0;
    const auto cr = std::from_chars(code_str.data(), code_str.data() + code_str.size(), http_code);
    if (cr.ec != std::errc{} || cr.ptr != code_str.data() + code_str.size() || http_code < 100 || http_code > 599)
        return false;
    out_status = http_code;
    out_body = raw.substr(0, nl);
    return true;
}
#endif

struct Client {
    std::mutex mutex;
    std::condition_variable cv;
    TacticalMapSnapshot snapshot;
    std::map<std::string, Clock::time_point> attempts;
    std::string selected, pending;
    uint64_t generation = 0;
    std::atomic<bool> stop{false};
    std::thread worker;
    void run() {
        std::unique_lock lock(mutex);
        while (!stop.load()) {
            cv.wait(lock, [&] { return stop.load() || !pending.empty(); });
            if (stop.load()) break;
            const auto url = std::exchange(pending, {});
            const auto ticket = generation;
            attempts[url] = Clock::now();
            lock.unlock();
            TacticalMapSnapshot result;
            try {
                std::string body;
                if (!fetch(url, body, stop)) result.error = "Map request failed";
                else if (!tactical_map_parse_json(body, result)) result.error = "Invalid map response";
            } catch (...) { result = {}; result.error = "Map request failed"; }
            lock.lock();
            if (generation == ticket) snapshot = std::move(result);
        }
    }
    ~Client() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop.store(true);
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
};
Client& client() { static Client value; return value; }

struct AnnouncementClient {
    std::mutex mutex;
    std::condition_variable cv;
    ServerAnnouncement snapshot;
    std::map<std::string, Clock::time_point> attempts;
    std::string selected, pending;
    uint64_t generation = 0;
    std::atomic<bool> stop{false};
    std::thread worker;
    void run() {
        std::unique_lock lock(mutex);
        while (!stop.load()) {
            cv.wait(lock, [&] { return stop.load() || !pending.empty(); });
            if (stop.load()) break;
            const auto url = std::exchange(pending, {});
            const auto ticket = generation;
            attempts[url] = Clock::now();
            lock.unlock();
            ServerAnnouncement result;
            bool parsed_ok = false;
            try {
                std::string body;
                if (fetch(url, body, stop)) {
                    const auto now_s = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    parsed_ok = server_announcement_parse_json(body, result, now_s);
                }
            } catch (...) { parsed_ok = false; }
            lock.lock();
            if (generation == ticket && parsed_ok) snapshot = std::move(result);
        }
    }
    ~AnnouncementClient() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop.store(true);
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
};
AnnouncementClient& ann_client() { static AnnouncementClient value; return value; }

struct PilotProbeClient {
    std::mutex mutex;
    std::condition_variable cv;
    WorldPilotProbe snapshot;
    std::map<std::string, Clock::time_point> attempts;
    std::string selected, pending, pending_host, pending_callsign;
    uint64_t generation = 0;
    std::atomic<bool> stop{false};
    std::thread worker;
    void run() {
        std::unique_lock lock(mutex);
        while (!stop.load()) {
            cv.wait(lock, [&] { return stop.load() || !pending.empty(); });
            if (stop.load()) break;
            const auto url = std::exchange(pending, {});
            const auto host = pending_host;
            const auto callsign = pending_callsign;
            const auto ticket = generation;
            attempts[url] = Clock::now();
            lock.unlock();
            WorldPilotProbe result;
            result.host = host;
            result.callsign = callsign;
            try {
                std::string body;
                if (!fetch(url, body, stop)) {
                    result.checked = true;
                    result.ok = false;
                    result.error = "Could not reach server";
                } else if (!world_pilot_probe_parse_json(body, result)) {
                    result = {};
                    result.host = host;
                    result.callsign = callsign;
                    result.checked = true;
                    result.ok = false;
                    result.error = "Unexpected server response";
                } else {
                    result.host = host;
                    result.callsign = callsign;
                }
            } catch (...) {
                result = {};
                result.host = host;
                result.callsign = callsign;
                result.checked = true;
                result.ok = false;
                result.error = "Server probe failed";
            }
            lock.lock();
            if (generation == ticket) snapshot = std::move(result);
        }
    }
    ~PilotProbeClient() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stop.store(true);
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
};
PilotProbeClient& pilot_probe_client() { static PilotProbeClient value; return value; }

bool valid_callsign_query(const std::string& s) {
    if (s.size() < 3 || s.size() > 16) return false;
    for (unsigned char ch : s) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

std::string json_escape_string(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    out.push_back('"');
    for (unsigned char c : in) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c < 0x20 || c == 0x7f) continue;
        else out.push_back(static_cast<char>(c));
    }
    out.push_back('"');
    return out;
}

bool build_validated_url(const std::string& host, int port, bool https, const char* path, std::string& out) {
    // Copy first so callers may use the same string for input and output.
    const std::string name = host;
    out.clear();
    if (name.empty() || name.size() > 253 || (!https && (port < 1 || port > 65535))) return false;
    if (name.front() == '[') {
        if (name.back() != ']' || name.size() < 4) return false;
        // IPv6 only: eight hex groups, optionally one compressed run. No zone IDs.
        auto address = std::string_view(name).substr(1, name.size() - 2);
        const auto compression = address.find("::");
        if (compression != std::string_view::npos && address.find("::", compression + 2) != std::string_view::npos) return false;
        unsigned groups = 0;
        size_t pos = 0;
        while (pos < address.size()) {
            if (address[pos] == ':') { ++pos; continue; }
            const size_t start = pos;
            while (pos < address.size() && address[pos] != ':') {
                const char c = address[pos++];
                if (!digit(c) && !(c >= 'a' && c <= 'f') && !(c >= 'A' && c <= 'F')) return false;
            }
            if (pos - start > 4) return false;
            ++groups;
        }
        if (compression == std::string_view::npos) {
            if (groups != 8 || address.front() == ':' || address.back() == ':') return false;
        } else if (groups >= 8 || address.find(":::") != std::string_view::npos ||
                   (address.front() == ':' && !address.starts_with("::")) ||
                   (address.back() == ':' && !address.ends_with("::"))) return false;
    } else {
        size_t length = 0;
        char previous = 0;
        for (char c : name) {
            if (c == '.') {
                if (!length || previous == '-') return false;
                length = 0;
            } else {
                if (!digit(c) && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-') return false;
                if ((!length && c == '-') || ++length > 63) return false;
            }
            previous = c;
        }
        if (previous == '-') return false;
    }
    out = (https ? "https://" : "http://") + name + (https ? "" : ":" + std::to_string(port)) + path;
    return true;
}
} // namespace

bool tactical_map_parse_json(const std::string& text, TacticalMapSnapshot& out) {
    TacticalMapSnapshot parsed;
    const bool ok = text.size() <= max_response && Json(text).parse(parsed);
    out = ok ? std::move(parsed) : TacticalMapSnapshot{};
    out.valid = ok;
    return ok;
}

bool tactical_map_build_url(const std::string& host, int port, bool https, std::string& out) {
    return build_validated_url(host, port, https, "/api/map", out);
}

bool server_announcement_parse_json(const std::string& text, ServerAnnouncement& out, int64_t now_unix) {
    ServerAnnouncement parsed;
    const bool ok = text.size() <= max_response && Json(text).parse_world_status(parsed, now_unix);
    out = ok ? std::move(parsed) : ServerAnnouncement{};
    return ok;
}

bool server_announcement_build_url(const std::string& host, int port, bool https, std::string& out) {
    return build_validated_url(host, port, https, "/api/world/status", out);
}

void tactical_map_project(float lon, float lat, float x, float y, float w, float h,
                          float& out_x, float& out_y) {
    const auto axis = [](float origin, float extent, double t) {
        if (!std::isfinite(origin)) origin = 0;
        if (!std::isfinite(extent) || extent < 0) extent = 0;
        const double end = std::min(double(origin) + extent, double(std::numeric_limits<float>::max()));
        return static_cast<float>(std::clamp(double(origin) + (end - origin) * t, double(origin), end));
    };
    if (!std::isfinite(lon)) lon = 0;
    if (!std::isfinite(lat)) lat = 0;
    out_x = axis(x, w, (std::clamp(double(lon), -180.0, 180.0) + 180.0) / 360.0);
    out_y = axis(y, h, (90.0 - std::clamp(double(lat), -90.0, 90.0)) / 180.0);
}

void tactical_map_fit_viewport(float x, float y, float w, float h,
                               float& out_x, float& out_y, float& out_w, float& out_h) {
    if (!std::isfinite(x)) x = 0;
    if (!std::isfinite(y)) y = 0;
    if (!std::isfinite(w) || w < 0) w = 0;
    if (!std::isfinite(h) || h < 0) h = 0;
    constexpr double kAspect = 860.0 / 360.0; /* ~2.389:1, matches overed.link canvas */
    double fw = double(w);
    double fh = double(h);
    if (fw > fh * kAspect) {
        fw = fh * kAspect;
    } else {
        fh = fw / kAspect;
    }
    out_w = static_cast<float>(fw);
    out_h = static_cast<float>(fh);
    out_x = static_cast<float>(double(x) + (double(w) - fw) * 0.5);
    out_y = static_cast<float>(double(y) + (double(h) - fh) * 0.5);
}

void tactical_map_project_viewport(float lon, float lat, float x, float y, float w, float h,
                                   float& out_x, float& out_y) {
    float vx = 0, vy = 0, vw = 0, vh = 0;
    tactical_map_fit_viewport(x, y, w, h, vx, vy, vw, vh);
    constexpr double kLatMin = -56.0;
    constexpr double kLatMax =  84.0;
    if (!std::isfinite(lon)) lon = 0;
    if (!std::isfinite(lat)) lat = 0;
    const double tx = (std::clamp(double(lon), -180.0, 180.0) + 180.0) / 360.0;
    const double ty = (kLatMax - std::clamp(double(lat), kLatMin, kLatMax)) / (kLatMax - kLatMin);
    out_x = static_cast<float>(double(vx) + double(vw) * tx);
    out_y = static_cast<float>(double(vy) + double(vh) * ty);
}

void tactical_map_start_fetch(const std::string& host, int port, bool https, bool use_v2) {
    std::string url;
    const bool valid = tactical_map_build_url(host, port, https, url);
    if (valid && use_v2) url += "?v=2";
    auto& state = client();
    std::lock_guard lock(state.mutex);
    if (!valid) {
        if (state.snapshot.error != "Invalid map host or port") {
            ++state.generation; state.selected.clear(); state.pending.clear();
            state.snapshot = {}; state.snapshot.error = "Invalid map host or port";
        }
        return;
    }
    if (state.selected != url) {
        ++state.generation; state.selected = url; state.pending.clear(); state.snapshot = {};
    }
    const auto now = Clock::now();
    for (auto it = state.attempts.begin(); it != state.attempts.end();) {
        if (now - it->second >= std::chrono::seconds(15)) it = state.attempts.erase(it);
        else ++it;
    }
    if (state.attempts.contains(url)) return;
    // Bound retained host history even if a caller supplies arbitrary hosts per frame.
    if (state.attempts.size() >= 128) return;
    state.attempts[url] = now;
    ++state.generation;
    state.pending = url;
    state.snapshot.loading = true; state.snapshot.error.clear();
    try {
        if (!state.worker.joinable()) state.worker = std::thread([&state] { state.run(); });
        state.cv.notify_one();
    } catch (...) {
        state.pending.clear(); state.snapshot.loading = false; state.snapshot.error = "Cannot start map worker";
    }
}
void tactical_map_clear() {
    auto& state = client();
    std::lock_guard lock(state.mutex);
    ++state.generation; state.selected.clear(); state.pending.clear(); state.snapshot = {};
}
TacticalMapSnapshot tactical_map_snapshot() {
    auto& state = client();
    std::lock_guard lock(state.mutex);
    return state.snapshot;
}

void server_announcement_start_fetch(const std::string& host, int port, bool https) {
    std::string url;
    const bool valid = server_announcement_build_url(host, port, https, url);
    auto& state = ann_client();
    std::lock_guard lock(state.mutex);
    if (!valid) {
        ++state.generation;
        state.selected.clear();
        state.pending.clear();
        state.snapshot = {};
        return;
    }
    if (state.selected != url) {
        ++state.generation;
        state.selected = url;
        state.pending.clear();
        state.snapshot = {};
    }
    const auto now = Clock::now();
    for (auto it = state.attempts.begin(); it != state.attempts.end();) {
        if (now - it->second >= std::chrono::seconds(60)) it = state.attempts.erase(it);
        else ++it;
    }
    if (state.attempts.contains(url)) return;
    if (state.attempts.size() >= 128) return;
    state.attempts[url] = now;
    ++state.generation;
    state.pending = url;
    try {
        if (!state.worker.joinable()) state.worker = std::thread([&state] { state.run(); });
        state.cv.notify_one();
    } catch (...) {
        state.pending.clear();
    }
}

void server_announcement_clear() {
    auto& state = ann_client();
    std::lock_guard lock(state.mutex);
    ++state.generation;
    state.selected.clear();
    state.pending.clear();
    state.snapshot = {};
}

ServerAnnouncement server_announcement_snapshot() {
    auto& state = ann_client();
    std::lock_guard lock(state.mutex);
    auto snap = state.snapshot;
    if (snap.active && snap.expires_unix > 0) {
        const auto now_s = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (now_s >= snap.expires_unix) snap = {};
    }
    return snap;
}

bool world_pilot_probe_build_url(const std::string& host, int port, bool https,
                                 const std::string& callsign, std::string& out) {
    out.clear();
    if (!valid_callsign_query(callsign)) return false;
    const std::string path = "/api/pilot?name=" + callsign;
    return build_validated_url(host, port, https, path.c_str(), out);
}

bool world_pilot_probe_parse_json(const std::string& text, WorldPilotProbe& out) {
    WorldPilotProbe parsed;
    const bool ok = text.size() <= max_response && Json(text).parse_pilot_probe(parsed);
    out = ok ? std::move(parsed) : WorldPilotProbe{};
    return ok;
}

void world_pilot_probe_start(const std::string& host, int port, bool https,
                             const std::string& callsign, bool force) {
    std::string url;
    const bool valid = world_pilot_probe_build_url(host, port, https, callsign, url);
    auto& state = pilot_probe_client();
    std::lock_guard lock(state.mutex);
    if (!valid) {
        ++state.generation;
        state.selected.clear();
        state.pending.clear();
        state.snapshot = {};
        return;
    }
    if (state.selected != url) {
        ++state.generation;
        state.selected = url;
        state.pending.clear();
        state.snapshot = {};
        state.snapshot.host = host;
        state.snapshot.callsign = callsign;
    }
    const auto now = Clock::now();
    for (auto it = state.attempts.begin(); it != state.attempts.end();) {
        if (now - it->second >= std::chrono::seconds(30)) it = state.attempts.erase(it);
        else ++it;
    }
    if (!force && state.attempts.contains(url)) return;
    if (state.attempts.size() >= 128) state.attempts.clear();
    state.attempts[url] = now;
    ++state.generation;
    state.pending = url;
    state.pending_host = host;
    state.pending_callsign = callsign;
    state.snapshot.loading = true;
    state.snapshot.error.clear();
    try {
        if (!state.worker.joinable()) state.worker = std::thread([&state] { state.run(); });
        state.cv.notify_one();
    } catch (...) {
        state.pending.clear();
        state.snapshot.loading = false;
        state.snapshot.checked = true;
        state.snapshot.ok = false;
        state.snapshot.error = "Cannot start probe worker";
    }
}

void world_pilot_probe_clear() {
    auto& state = pilot_probe_client();
    std::lock_guard lock(state.mutex);
    ++state.generation;
    state.selected.clear();
    state.pending.clear();
    state.snapshot = {};
}

WorldPilotProbe world_pilot_probe_snapshot() {
    auto& state = pilot_probe_client();
    std::lock_guard lock(state.mutex);
    return state.snapshot;
}

bool world_reset_save_parse_json(const std::string& text, WorldResetSaveResult& out) {
    WorldResetSaveResult parsed;
    const bool ok = text.size() <= max_response && Json(text).parse_reset_save(parsed);
    out = ok ? std::move(parsed) : WorldResetSaveResult{};
    return ok;
}

bool world_reset_server_save(const std::string& host, int port, bool https,
                             const std::string& username, const std::string& password,
                             const std::string& confirm_username, WorldResetSaveResult& out) {
    out = {};
    std::string url;
    if (!build_validated_url(host, port, https, "/api/rpcn/world/reset-save", url)) {
        out.error = "Invalid World server host or port";
        return false;
    }
    std::string payload = "{\"username\":" + json_escape_string(username) +
                          ",\"password\":" + json_escape_string(password) +
                          ",\"confirm_username\":" + json_escape_string(confirm_username) + "}";
    int http_code = 0;
    std::string resp_body;
    const bool transport_ok = http_post_json(url, payload, http_code, resp_body);
    std::fill(payload.begin(), payload.end(), '\0');
    if (!transport_ok) {
        out.error = "Failed to contact server (check connection or server version)";
        return false;
    }
    WorldResetSaveResult parsed;
    if (world_reset_save_parse_json(resp_body, parsed)) {
        out = std::move(parsed);
        if (http_code == 200 && out.ok) return true;
        if (out.error.empty()) {
            out.error = "Server rejected reset (HTTP " + std::to_string(http_code) + ")";
        }
        out.ok = false;
        return false;
    }
    out.ok = false;
    if (http_code == 404) {
        out.error = "This server does not support save reset yet (update OveredLink)";
    } else {
        out.error = "Unexpected server response (HTTP " + std::to_string(http_code) + ")";
    }
    return false;
}

namespace {
// Earth coastlines derived from Natural Earth 110m (Public Domain / CC0).
// Simplified with Douglas-Peucker (0.75 deg) for crisp D3D12 vector rendering.
static constexpr MapPolyPoint ne_ring_0[] = {{-67.8f, -53.9f}, {-65.0f, -54.7f}, {-69.2f, -55.5f}, {-74.7f, -52.8f}, {-71.1f, -54.1f}, {-69.3f, -52.5f}, {-68.2f, -53.1f}, {-67.8f, -53.9f}};
static constexpr MapPolyPoint ne_ring_1[] = {{-58.5f, -51.1f}, {-58.0f, -51.9f}, {-61.2f, -51.9f}, {-59.1f, -51.5f}, {-58.5f, -51.1f}};
static constexpr MapPolyPoint ne_ring_2[] = {{145.4f, -40.8f}, {148.3f, -40.9f}, {147.9f, -43.2f}, {146.0f, -43.5f}, {144.7f, -40.7f}, {145.4f, -40.8f}};
static constexpr MapPolyPoint ne_ring_3[] = {{173.0f, -40.9f}, {174.2f, -41.3f}, {173.1f, -43.9f}, {169.3f, -46.6f}, {166.7f, -46.2f}, {172.8f, -40.5f}, {173.0f, -40.9f}};
static constexpr MapPolyPoint ne_ring_4[] = {{174.6f, -36.2f}, {176.0f, -37.6f}, {178.5f, -37.7f}, {175.2f, -41.7f}, {173.8f, -39.5f}, {174.7f, -37.4f}, {172.6f, -34.5f}, {174.3f, -35.3f}, {174.6f, -36.2f}};
static constexpr MapPolyPoint ne_ring_5[] = {{167.1f, -22.2f}, {164.0f, -20.1f}, {166.6f, -21.7f}, {167.1f, -22.2f}};
static constexpr MapPolyPoint ne_ring_6[] = {{50.1f, -13.6f}, {50.4f, -15.7f}, {47.1f, -24.9f}, {44.0f, -25.0f}, {43.3f, -22.1f}, {44.4f, -16.2f}, {47.7f, -14.6f}, {49.2f, -12.0f}, {49.8f, -12.9f}, {50.1f, -13.6f}};
static constexpr MapPolyPoint ne_ring_7[] = {{143.6f, -13.8f}, {145.4f, -15.0f}, {146.4f, -19.0f}, {152.9f, -25.3f}, {153.1f, -30.9f}, {150.0f, -37.4f}, {146.3f, -39.0f}, {145.0f, -37.9f}, {143.6f, -38.8f}, {140.6f, -38.0f}, {138.2f, -34.4f}, {136.8f, -35.3f}, {137.8f, -32.9f}, {136.0f, -34.9f}, {134.3f, -32.6f}, {131.3f, -31.5f}, {118.0f, -35.1f}, {115.0f, -34.2f}, {115.7f, -31.6f}, {113.3f, -26.1f}, {114.2f, -26.3f}, {113.4f, -24.4f}, {114.1f, -21.8f}, {120.9f, -19.7f}, {125.7f, -14.2f}, {129.6f, -15.0f}, {132.4f, -11.1f}, {136.5f, -11.9f}, {135.5f, -15.0f}, {140.2f, -17.7f}, {142.5f, -10.7f}, {143.6f, -13.4f}, {143.6f, -13.8f}};
static constexpr MapPolyPoint ne_ring_8[] = {{124.4f, -10.1f}, {123.5f, -10.2f}, {127.3f, -8.4f}, {125.1f, -9.4f}, {124.4f, -10.1f}};
static constexpr MapPolyPoint ne_ring_9[] = {{108.6f, -6.8f}, {112.6f, -6.9f}, {115.7f, -8.4f}, {105.4f, -6.9f}, {106.1f, -5.9f}, {108.5f, -6.4f}, {108.6f, -6.8f}};
static constexpr MapPolyPoint ne_ring_10[] = {{152.0f, -5.5f}, {148.3f, -5.7f}, {150.8f, -5.5f}, {151.5f, -4.2f}, {152.3f, -4.9f}, {152.0f, -5.5f}};
static constexpr MapPolyPoint ne_ring_11[] = {{134.1f, -1.2f}, {135.5f, -3.4f}, {138.3f, -1.7f}, {144.6f, -3.9f}, {150.7f, -10.6f}, {147.9f, -10.1f}, {144.7f, -7.6f}, {142.6f, -9.3f}, {137.6f, -8.4f}, {138.7f, -7.3f}, {137.9f, -5.4f}, {133.7f, -3.5f}, {133.0f, -4.1f}, {132.0f, -2.8f}, {133.7f, -2.2f}, {130.5f, -0.9f}, {134.0f, -0.8f}, {134.1f, -1.2f}};
static constexpr MapPolyPoint ne_ring_12[] = {{125.2f, 1.4f}, {123.7f, 0.2f}, {120.2f, 0.2f}, {120.9f, -1.4f}, {123.3f, -0.6f}, {121.5f, -1.9f}, {123.2f, -5.3f}, {121.7f, -4.9f}, {121.0f, -2.6f}, {120.4f, -5.5f}, {119.4f, -5.4f}, {118.8f, -2.8f}, {120.0f, 0.6f}, {125.1f, 1.6f}, {125.2f, 1.4f}};
static constexpr MapPolyPoint ne_ring_13[] = {{128.7f, 1.1f}, {128.1f, -0.9f}, {127.4f, 1.0f}, {127.9f, 2.2f}, {128.6f, 1.5f}, {128.7f, 1.1f}};
static constexpr MapPolyPoint ne_ring_14[] = {{105.8f, -5.9f}, {102.6f, -4.2f}, {95.3f, 5.5f}, {97.5f, 5.2f}, {102.5f, 1.4f}, {106.1f, -3.1f}, {105.9f, -4.3f}, {105.8f, -5.9f}};
static constexpr MapPolyPoint ne_ring_15[] = {{117.9f, 1.8f}, {119.0f, 0.9f}, {117.8f, 0.8f}, {116.1f, -4.0f}, {110.2f, -2.9f}, {109.1f, -0.5f}, {109.7f, 2.0f}, {113.0f, 3.1f}, {116.7f, 6.9f}, {119.2f, 5.4f}, {117.3f, 3.2f}, {118.0f, 2.3f}, {117.9f, 1.8f}};
static constexpr MapPolyPoint ne_ring_16[] = {{126.4f, 8.4f}, {125.4f, 5.6f}, {123.6f, 7.8f}, {121.9f, 7.2f}, {125.4f, 9.8f}, {126.3f, 8.8f}, {126.4f, 8.4f}};
static constexpr MapPolyPoint ne_ring_17[] = {{81.2f, 6.2f}, {79.9f, 6.8f}, {80.1f, 9.8f}, {81.6f, 6.5f}, {81.2f, 6.2f}};
static constexpr MapPolyPoint ne_ring_18[] = {{124.0f, 10.3f}, {123.0f, 9.0f}, {122.4f, 9.7f}, {124.1f, 11.2f}, {124.0f, 10.3f}};
static constexpr MapPolyPoint ne_ring_19[] = {{125.5f, 12.2f}, {124.8f, 10.1f}, {124.3f, 12.6f}, {125.2f, 12.5f}, {125.5f, 12.2f}};
static constexpr MapPolyPoint ne_ring_20[] = {{121.3f, 18.5f}, {122.5f, 17.1f}, {121.7f, 14.3f}, {124.0f, 13.8f}, {124.1f, 12.5f}, {120.6f, 13.9f}, {119.9f, 16.4f}, {120.7f, 18.5f}, {121.3f, 18.5f}};
static constexpr MapPolyPoint ne_ring_21[] = {{-72.6f, 19.9f}, {-68.3f, 18.6f}, {-71.4f, 17.6f}, {-74.5f, 18.3f}, {-72.3f, 18.7f}, {-73.2f, 19.9f}, {-72.6f, 19.9f}};
static constexpr MapPolyPoint ne_ring_22[] = {{110.3f, 18.7f}, {108.7f, 18.5f}, {108.6f, 19.4f}, {110.8f, 20.1f}, {110.6f, 19.3f}, {110.3f, 18.7f}};
static constexpr MapPolyPoint ne_ring_23[] = {{-79.7f, 22.8f}, {-74.2f, 20.3f}, {-77.8f, 19.9f}, {-77.1f, 20.4f}, {-78.7f, 21.6f}, {-81.8f, 22.6f}, {-85.0f, 21.9f}, {-80.6f, 23.1f}, {-79.7f, 22.8f}};
static constexpr MapPolyPoint ne_ring_24[] = {{121.2f, 22.8f}, {120.7f, 22.0f}, {120.1f, 23.6f}, {121.5f, 25.3f}, {121.8f, 24.4f}, {121.2f, 22.8f}};
static constexpr MapPolyPoint ne_ring_25[] = {{134.6f, 34.1f}, {132.4f, 33.0f}, {133.9f, 34.4f}, {134.6f, 34.1f}};
static constexpr MapPolyPoint ne_ring_26[] = {{15.5f, 38.2f}, {15.1f, 36.6f}, {12.4f, 37.6f}, {14.8f, 38.1f}, {15.5f, 38.2f}};
static constexpr MapPolyPoint ne_ring_27[] = {{9.2f, 41.2f}, {9.7f, 39.2f}, {8.8f, 38.9f}, {8.7f, 40.9f}, {9.2f, 41.2f}};
static constexpr MapPolyPoint ne_ring_28[] = {{141.0f, 37.1f}, {140.3f, 35.1f}, {135.8f, 33.5f}, {135.1f, 34.6f}, {131.0f, 33.9f}, {132.0f, 33.1f}, {130.2f, 31.4f}, {129.4f, 33.3f}, {132.6f, 35.4f}, {135.7f, 35.5f}, {136.7f, 37.3f}, {139.4f, 38.2f}, {139.9f, 40.6f}, {141.4f, 41.4f}, {141.9f, 39.2f}, {141.0f, 38.2f}, {141.0f, 37.1f}};
static constexpr MapPolyPoint ne_ring_29[] = {{143.9f, 44.2f}, {145.3f, 44.4f}, {145.5f, 43.3f}, {140.0f, 41.6f}, {142.0f, 45.6f}, {143.1f, 44.5f}, {143.9f, 44.2f}};
static constexpr MapPolyPoint ne_ring_30[] = {{-123.5f, 48.5f}, {-128.4f, 50.8f}, {-123.9f, 49.1f}, {-123.5f, 48.5f}};
static constexpr MapPolyPoint ne_ring_31[] = {{-56.1f, 50.7f}, {-56.8f, 49.8f}, {-53.1f, 48.7f}, {-53.1f, 46.7f}, {-54.2f, 47.8f}, {-55.4f, 46.9f}, {-59.3f, 47.6f}, {-57.4f, 50.7f}, {-55.6f, 51.3f}, {-56.1f, 50.7f}};
static constexpr MapPolyPoint ne_ring_32[] = {{-132.7f, 54.0f}, {-131.7f, 54.1f}, {-131.2f, 52.2f}, {-133.2f, 54.2f}, {-132.7f, 54.0f}};
static constexpr MapPolyPoint ne_ring_33[] = {{143.6f, 50.7f}, {144.7f, 49.0f}, {143.2f, 49.3f}, {143.5f, 46.1f}, {142.1f, 46.0f}, {141.6f, 51.9f}, {142.7f, 54.4f}, {143.2f, 51.8f}, {143.6f, 50.7f}};
static constexpr MapPolyPoint ne_ring_34[] = {{-6.8f, 52.3f}, {-10.0f, 51.8f}, {-9.7f, 53.9f}, {-6.7f, 55.2f}, {-6.0f, 53.2f}, {-6.8f, 52.3f}};
static constexpr MapPolyPoint ne_ring_35[] = {{-153.0f, 57.1f}, {-154.7f, 57.5f}, {-152.1f, 57.6f}, {-153.0f, 57.1f}};
static constexpr MapPolyPoint ne_ring_36[] = {{-3.0f, 58.6f}, {-4.1f, 57.6f}, {-2.0f, 57.7f}, {-3.1f, 56.0f}, {1.7f, 52.7f}, {1.4f, 51.3f}, {-5.2f, 50.0f}, {-3.4f, 51.4f}, {-5.3f, 52.0f}, {-4.2f, 52.3f}, {-4.6f, 53.5f}, {-2.9f, 54.0f}, {-5.6f, 55.3f}, {-6.1f, 56.8f}, {-4.2f, 58.6f}, {-3.0f, 58.6f}};
static constexpr MapPolyPoint ne_ring_37[] = {{-85.2f, 65.7f}, {-80.1f, 63.7f}, {-87.2f, 63.5f}, {-85.9f, 65.7f}, {-85.2f, 65.7f}};
static constexpr MapPolyPoint ne_ring_38[] = {{-14.5f, 66.5f}, {-13.6f, 65.1f}, {-18.7f, 63.5f}, {-22.8f, 64.0f}, {-21.8f, 64.4f}, {-24.0f, 64.9f}, {-22.2f, 65.4f}, {-24.3f, 65.6f}, {-16.2f, 66.5f}, {-14.5f, 66.5f}};
static constexpr MapPolyPoint ne_ring_39[] = {{-75.9f, 67.1f}, {-77.2f, 67.6f}, {-75.9f, 68.3f}, {-75.2f, 67.4f}, {-75.9f, 67.1f}};
static constexpr MapPolyPoint ne_ring_40[] = {{-175.0f, 66.6f}, {-169.9f, 66.0f}, {-173.0f, 64.3f}, {-178.7f, 66.1f}, {-180.0f, 65.0f}, {-180.0f, 69.0f}, {-174.9f, 67.2f}, {-175.0f, 66.6f}};
static constexpr MapPolyPoint ne_ring_41[] = {{-95.6f, 69.1f}, {-99.8f, 69.4f}, {-96.3f, 69.5f}, {-95.6f, 69.1f}};
static constexpr MapPolyPoint ne_ring_42[] = {{-90.5f, 69.5f}, {-90.6f, 68.5f}, {-89.2f, 69.3f}, {-87.4f, 67.2f}, {-85.5f, 69.9f}, {-82.6f, 69.7f}, {-81.3f, 69.2f}, {-81.3f, 67.6f}, {-85.8f, 66.6f}, {-93.2f, 62.0f}, {-94.7f, 58.9f}, {-93.2f, 58.8f}, {-92.3f, 57.1f}, {-82.3f, 55.1f}, {-82.1f, 53.3f}, {-79.9f, 51.2f}, {-78.6f, 52.6f}, {-79.8f, 54.7f}, {-76.5f, 56.5f}, {-78.5f, 58.8f}, {-77.3f, 59.9f}, {-78.1f, 62.3f}, {-73.8f, 62.4f}, {-69.6f, 61.1f}, {-69.3f, 59.0f}, {-67.6f, 58.2f}, {-64.6f, 60.3f}, {-61.8f, 56.3f}, {-57.3f, 54.6f}, {-55.7f, 52.1f}, {-60.0f, 50.2f}, {-66.4f, 50.2f}, {-71.1f, 46.8f}, {-65.1f, 49.2f}, {-64.2f, 48.7f}, {-65.1f, 48.1f}, {-64.5f, 46.2f}, {-61.5f, 45.9f}, {-60.5f, 47.0f}, {-59.8f, 45.9f}, {-65.4f, 43.5f}, {-66.2f, 44.5f}, {-64.4f, 45.3f}, {-70.1f, 43.7f}, {-70.8f, 42.3f}, {-70.0f, 41.6f}, {-74.0f, 40.8f}, {-75.9f, 37.2f}, {-76.3f, 39.2f}, {-77.0f, 38.2f}, {-75.7f, 35.6f}, {-81.3f, 31.4f}, {-80.4f, 25.2f}, {-84.1f, 30.1f}, {-89.2f, 30.3f}, {-90.2f, 29.1f}, {-93.2f, 29.8f}, {-96.6f, 28.3f}, {-97.9f, 22.4f}, {-96.3f, 19.3f}, {-94.4f, 18.1f}, {-91.4f, 18.9f}, {-89.6f, 21.3f}, {-86.8f, 21.3f}, {-88.9f, 15.9f}, {-83.1f, 15.0f}, {-83.9f, 11.4f}, {-82.2f, 9.0f}, {-79.0f, 9.6f}, {-76.8f, 8.6f}, {-74.9f, 11.1f}, {-71.8f, 12.4f}, {-71.7f, 9.1f}, {-69.9f, 12.2f}, {-68.2f, 10.6f}, {-61.9f, 10.7f}, {-62.4f, 9.9f}, {-58.5f, 6.8f}, {-51.3f, 4.2f}, {-50.0f, 1.7f}, {-50.4f, -0.1f}, {-44.9f, -1.6f}, {-44.6f, -2.7f}, {-40.0f, -2.9f}, {-35.6f, -5.1f}, {-34.7f, -7.3f}, {-39.0f, -13.8f}, {-40.9f, -21.9f}, {-47.6f, -24.9f}, {-48.9f, -28.7f}, {-53.8f, -34.4f}, {-56.2f, -34.9f}, {-58.4f, -33.9f}, {-56.8f, -36.9f}, {-57.7f, -38.2f}, {-62.3f, -38.8f}, {-62.1f, -40.7f}, {-65.1f, -41.1f}, {-63.5f, -42.6f}, {-67.6f, -46.3f}, {-65.6f, -47.2f}, {-66.0f, -48.1f}, {-69.1f, -50.7f}, {-68.2f, -52.3f}, {-71.4f, -53.9f}, {-74.9f, -52.3f}, {-75.6f, -48.7f}, {-74.1f, -46.9f}, {-75.6f, -46.6f}, {-74.4f, -44.1f}, {-73.2f, -44.5f}, {-72.7f, -42.4f}, {-74.3f, -43.2f}, {-73.6f, -37.2f}, {-71.4f, -32.4f}, {-70.2f, -19.8f}, {-70.4f, -18.3f}, {-76.0f, -14.6f}, {-81.2f, -6.1f}, {-79.8f, -2.7f}, {-80.9f, -1.1f}, {-77.1f, 3.8f}, {-78.2f, 8.3f}, {-79.6f, 8.9f}, {-80.9f, 7.2f}, {-85.7f, 9.9f}, {-87.5f, 13.3f}, {-103.5f, 18.3f}, {-105.5f, 19.9f}, {-106.0f, 22.8f}, {-111.8f, 28.5f}, {-113.1f, 31.2f}, {-114.8f, 31.8f}, {-114.7f, 30.2f}, {-109.4f, 23.2f}, {-112.2f, 24.7f}, {-112.3f, 26.0f}, {-115.1f, 27.7f}, {-114.2f, 28.6f}, {-117.3f, 33.0f}, {-120.6f, 34.6f}, {-124.4f, 40.3f}, {-124.7f, 48.2f}, {-122.6f, 47.1f}, {-122.8f, 49.0f}, {-127.4f, 50.8f}, {-134.1f, 58.1f}, {-147.1f, 60.9f}, {-151.7f, 59.2f}, {-150.6f, 61.3f}, {-158.4f, 56.0f}, {-164.8f, 54.4f}, {-158.7f, 57.0f}, {-157.0f, 58.9f}, {-162.0f, 58.7f}, {-161.9f, 59.6f}, {-166.1f, 61.5f}, {-164.6f, 63.1f}, {-160.8f, 63.8f}, {-160.8f, 64.8f}, {-165.0f, 64.4f}, {-168.1f, 65.7f}, {-161.7f, 66.1f}, {-166.8f, 68.4f}, {-156.6f, 71.4f}, {-136.5f, 68.9f}, {-124.4f, 70.2f}, {-124.3f, 69.4f}, {-121.5f, 69.8f}, {-108.9f, 67.4f}, {-108.2f, 68.7f}, {-106.2f, 68.8f}, {-101.5f, 67.6f}, {-97.7f, 68.6f}, {-96.1f, 67.3f}, {-94.2f, 69.1f}, {-96.5f, 70.1f}, {-95.2f, 71.9f}, {-91.5f, 70.2f}, {-92.4f, 69.7f}, {-90.5f, 69.5f}};
static constexpr MapPolyPoint ne_ring_43[] = {{-114.2f, 73.1f}, {-109.9f, 73.0f}, {-108.2f, 71.7f}, {-108.4f, 73.1f}, {-106.5f, 73.1f}, {-101.1f, 69.6f}, {-113.3f, 68.5f}, {-117.3f, 70.0f}, {-112.4f, 70.4f}, {-117.9f, 70.5f}, {-116.1f, 71.3f}, {-119.4f, 71.6f}, {-115.2f, 73.3f}, {-114.2f, 73.1f}};
static constexpr MapPolyPoint ne_ring_44[] = {{-76.3f, 73.1f}, {-80.9f, 73.3f}, {-78.1f, 73.7f}, {-76.3f, 73.1f}};
static constexpr MapPolyPoint ne_ring_45[] = {{-86.6f, 73.2f}, {-85.8f, 72.5f}, {-82.3f, 73.8f}, {-80.7f, 72.1f}, {-77.8f, 72.7f}, {-72.2f, 71.6f}, {-67.0f, 69.2f}, {-68.8f, 68.7f}, {-61.9f, 66.9f}, {-63.9f, 65.0f}, {-68.0f, 66.3f}, {-64.7f, 63.4f}, {-68.8f, 63.7f}, {-66.2f, 61.9f}, {-74.8f, 64.7f}, {-77.7f, 64.2f}, {-78.6f, 64.6f}, {-77.9f, 65.3f}, {-74.0f, 65.5f}, {-72.9f, 67.7f}, {-79.0f, 70.2f}, {-89.9f, 71.2f}, {-89.4f, 73.1f}, {-85.8f, 73.8f}, {-86.6f, 73.2f}};
static constexpr MapPolyPoint ne_ring_46[] = {{-100.4f, 73.8f}, {-97.4f, 73.8f}, {-98.1f, 73.0f}, {-96.5f, 72.6f}, {-96.7f, 71.7f}, {-102.5f, 72.5f}, {-100.4f, 72.7f}, {-101.5f, 73.4f}, {-100.4f, 73.8f}};
static constexpr MapPolyPoint ne_ring_47[] = {{143.6f, 73.2f}, {139.9f, 73.4f}, {143.5f, 73.5f}, {143.6f, 73.2f}};
static constexpr MapPolyPoint ne_ring_48[] = {{-93.2f, 72.8f}, {-95.4f, 72.1f}, {-96.0f, 73.4f}, {-90.5f, 73.9f}, {-92.0f, 73.0f}, {-93.2f, 72.8f}};
static constexpr MapPolyPoint ne_ring_49[] = {{-120.5f, 71.4f}, {-125.9f, 71.9f}, {-123.9f, 73.7f}, {-124.9f, 74.3f}, {-115.5f, 73.5f}, {-120.5f, 71.8f}, {-120.5f, 71.4f}};
static constexpr MapPolyPoint ne_ring_50[] = {{150.7f, 75.1f}, {146.1f, 75.2f}, {148.2f, 75.3f}, {150.7f, 75.1f}};
static constexpr MapPolyPoint ne_ring_51[] = {{-93.6f, 75.0f}, {-96.8f, 74.9f}, {-94.0f, 75.3f}, {-93.6f, 75.0f}};
static constexpr MapPolyPoint ne_ring_52[] = {{145.1f, 75.6f}, {139.0f, 74.6f}, {137.0f, 75.3f}, {141.5f, 76.1f}, {145.1f, 75.6f}};
static constexpr MapPolyPoint ne_ring_53[] = {{-98.5f, 76.7f}, {-98.2f, 75.0f}, {-102.5f, 75.6f}, {-98.6f, 76.6f}, {-98.5f, 76.7f}};
static constexpr MapPolyPoint ne_ring_54[] = {{-108.2f, 76.2f}, {-105.7f, 75.5f}, {-112.2f, 74.4f}, {-113.9f, 74.7f}, {-111.8f, 75.2f}, {-117.7f, 75.2f}, {-115.4f, 76.5f}, {-109.1f, 75.5f}, {-110.5f, 76.4f}, {-108.5f, 76.7f}, {-108.2f, 76.2f}};
static constexpr MapPolyPoint ne_ring_55[] = {{57.5f, 70.7f}, {51.5f, 72.0f}, {55.6f, 75.1f}, {68.9f, 76.5f}, {58.5f, 74.3f}, {55.4f, 72.4f}, {55.6f, 71.5f}, {57.5f, 70.7f}};
static constexpr MapPolyPoint ne_ring_56[] = {{-94.7f, 77.1f}, {-79.8f, 74.9f}, {-92.4f, 74.8f}, {-96.7f, 77.2f}, {-94.7f, 77.1f}};
static constexpr MapPolyPoint ne_ring_57[] = {{-116.2f, 77.6f}, {-117.1f, 76.5f}, {-122.9f, 76.1f}, {-117.6f, 77.5f}, {-116.2f, 77.6f}};
static constexpr MapPolyPoint ne_ring_58[] = {{107.0f, 77.0f}, {114.1f, 75.8f}, {109.4f, 74.2f}, {119.0f, 73.1f}, {127.0f, 73.6f}, {131.3f, 70.8f}, {132.3f, 71.8f}, {139.9f, 71.5f}, {139.1f, 72.4f}, {140.5f, 72.8f}, {159.0f, 70.9f}, {160.9f, 69.4f}, {167.8f, 69.6f}, {169.6f, 68.7f}, {170.8f, 69.0f}, {170.5f, 70.1f}, {175.7f, 69.9f}, {180.0f, 69.0f}, {180.0f, 65.0f}, {177.4f, 64.6f}, {179.2f, 62.3f}, {173.7f, 61.7f}, {170.3f, 59.9f}, {163.5f, 59.9f}, {162.0f, 58.2f}, {163.2f, 57.6f}, {163.1f, 56.2f}, {156.8f, 51.0f}, {155.9f, 56.8f}, {163.7f, 61.1f}, {164.5f, 62.6f}, {160.1f, 60.5f}, {159.3f, 61.8f}, {156.7f, 61.4f}, {154.2f, 59.8f}, {155.0f, 59.1f}, {142.2f, 59.0f}, {135.1f, 54.7f}, {139.9f, 54.2f}, {141.4f, 52.2f}, {140.1f, 48.4f}, {136.9f, 45.1f}, {133.5f, 42.8f}, {130.9f, 42.6f}, {127.5f, 39.8f}, {129.5f, 36.8f}, {129.1f, 35.1f}, {126.5f, 34.4f}, {126.1f, 36.7f}, {126.9f, 36.9f}, {124.7f, 38.1f}, {125.3f, 39.6f}, {121.1f, 38.9f}, {121.6f, 40.9f}, {118.0f, 39.2f}, {118.9f, 37.4f}, {122.4f, 37.5f}, {119.2f, 34.9f}, {121.9f, 31.7f}, {121.7f, 28.2f}, {115.9f, 22.8f}, {110.8f, 21.4f}, {110.4f, 20.3f}, {108.1f, 21.6f}, {105.9f, 19.8f}, {108.9f, 15.3f}, {109.2f, 11.7f}, {105.2f, 8.6f}, {105.1f, 9.9f}, {100.1f, 13.4f}, {99.2f, 9.2f}, {103.4f, 4.9f}, {104.2f, 1.3f}, {101.4f, 2.8f}, {100.1f, 6.5f}, {98.3f, 7.8f}, {98.8f, 11.4f}, {97.2f, 16.9f}, {94.2f, 16.0f}, {93.7f, 19.7f}, {91.4f, 22.8f}, {87.0f, 21.5f}, {80.3f, 15.9f}, {79.9f, 10.4f}, {77.5f, 8.0f}, {73.5f, 16.0f}, {72.6f, 21.4f}, {70.5f, 20.9f}, {66.4f, 25.4f}, {57.4f, 25.7f}, {57.0f, 27.0f}, {53.5f, 26.8f}, {50.1f, 30.1f}, {48.0f, 30.0f}, {50.8f, 24.8f}, {51.6f, 25.8f}, {51.8f, 24.0f}, {54.0f, 24.1f}, {56.4f, 26.4f}, {56.8f, 24.2f}, {59.8f, 22.3f}, {55.3f, 17.2f}, {43.5f, 12.6f}, {42.3f, 17.5f}, {34.6f, 28.1f}, {35.0f, 29.4f}, {33.9f, 27.6f}, {32.4f, 29.9f}, {36.9f, 22.0f}, {37.5f, 18.6f}, {43.1f, 12.7f}, {42.7f, 11.7f}, {44.6f, 10.4f}, {51.1f, 12.0f}, {51.0f, 10.6f}, {48.6f, 5.3f}, {39.2f, -4.7f}, {40.8f, -14.7f}, {34.8f, -19.8f}, {35.5f, -24.1f}, {32.6f, -25.7f}, {32.2f, -28.8f}, {25.8f, -33.9f}, {18.4f, -34.1f}, {18.2f, -31.7f}, {15.2f, -27.1f}, {14.3f, -22.1f}, {11.8f, -18.1f}, {13.7f, -10.7f}, {11.9f, -5.0f}, {8.8f, -1.1f}, {9.8f, 3.1f}, {8.5f, 4.8f}, {5.9f, 4.3f}, {4.3f, 6.3f}, {-2.0f, 4.7f}, {-9.0f, 4.8f}, {-16.7f, 12.4f}, {-17.6f, 14.7f}, {-16.1f, 18.1f}, {-17.0f, 21.9f}, {-14.4f, 26.3f}, {-9.6f, 29.9f}, {-9.3f, 32.6f}, {-5.9f, 35.8f}, {-2.2f, 35.2f}, {9.5f, 37.4f}, {11.1f, 36.9f}, {10.3f, 33.8f}, {19.1f, 30.3f}, {21.5f, 32.8f}, {28.9f, 30.9f}, {33.8f, 31.0f}, {36.2f, 36.7f}, {29.7f, 36.1f}, {27.6f, 36.7f}, {26.2f, 39.5f}, {33.5f, 42.0f}, {38.3f, 40.9f}, {41.7f, 42.0f}, {36.7f, 45.2f}, {39.1f, 47.3f}, {35.0f, 46.3f}, {36.3f, 45.1f}, {33.9f, 44.4f}, {32.5f, 45.3f}, {33.6f, 45.9f}, {30.7f, 46.6f}, {27.7f, 42.6f}, {28.8f, 41.1f}, {22.6f, 40.3f}, {24.0f, 37.7f}, {22.5f, 36.4f}, {19.4f, 40.3f}, {19.4f, 41.9f}, {13.1f, 45.7f}, {12.6f, 44.1f}, {18.5f, 40.2f}, {16.9f, 40.4f}, {16.1f, 38.0f}, {15.4f, 40.0f}, {8.9f, 44.4f}, {3.1f, 43.1f}, {-2.1f, 36.7f}, {-5.4f, 35.9f}, {-8.9f, 36.9f}, {-9.4f, 43.0f}, {-1.4f, 44.0f}, {-1.2f, 46.0f}, {-4.6f, 48.7f}, {-1.6f, 48.6f}, {-1.9f, 49.8f}, {1.3f, 50.1f}, {4.7f, 53.1f}, {8.1f, 53.5f}, {8.5f, 57.1f}, {10.6f, 57.7f}, {9.7f, 55.5f}, {10.9f, 54.0f}, {19.7f, 54.4f}, {21.3f, 55.2f}, {21.6f, 57.4f}, {24.1f, 57.0f}, {24.4f, 58.4f}, {23.3f, 59.2f}, {29.1f, 60.0f}, {22.9f, 59.8f}, {21.3f, 60.7f}, {21.5f, 63.2f}, {25.4f, 65.1f}, {22.2f, 65.7f}, {17.8f, 62.7f}, {17.1f, 61.3f}, {18.8f, 60.1f}, {16.8f, 58.7f}, {15.9f, 56.1f}, {12.9f, 55.4f}, {10.4f, 59.5f}, {8.4f, 58.3f}, {5.7f, 58.6f}, {5.0f, 62.0f}, {16.4f, 68.6f}, {24.5f, 71.0f}, {28.2f, 71.2f}, {41.1f, 67.5f}, {38.4f, 66.0f}, {33.2f, 66.6f}, {34.8f, 65.9f}, {34.9f, 64.4f}, {37.0f, 63.8f}, {37.2f, 65.1f}, {39.6f, 64.5f}, {42.1f, 66.5f}, {43.9f, 66.1f}, {43.5f, 68.6f}, {46.3f, 68.3f}, {46.3f, 66.7f}, {53.7f, 68.9f}, {59.9f, 68.3f}, {61.1f, 68.9f}, {60.6f, 69.9f}, {68.5f, 68.1f}, {69.2f, 68.6f}, {66.9f, 69.5f}, {66.7f, 71.0f}, {69.2f, 72.8f}, {72.6f, 72.8f}, {71.8f, 71.4f}, {73.7f, 68.4f}, {71.3f, 66.3f}, {72.4f, 66.2f}, {75.1f, 67.8f}, {73.1f, 71.4f}, {74.7f, 72.8f}, {75.3f, 71.3f}, {77.6f, 72.3f}, {81.5f, 71.8f}, {80.5f, 73.6f}, {106.1f, 77.4f}, {104.7f, 77.1f}, {107.0f, 77.0f}};
static constexpr MapPolyPoint ne_ring_59[] = {{-110.2f, 77.7f}, {-113.5f, 77.7f}, {-109.9f, 78.0f}, {-110.2f, 77.7f}};
static constexpr MapPolyPoint ne_ring_60[] = {{24.7f, 77.9f}, {20.7f, 77.7f}, {23.3f, 78.1f}, {24.7f, 77.9f}};
static constexpr MapPolyPoint ne_ring_61[] = {{-95.8f, 78.1f}, {-98.6f, 78.9f}, {-95.6f, 78.4f}, {-95.8f, 78.1f}};
static constexpr MapPolyPoint ne_ring_62[] = {{-100.1f, 78.3f}, {-105.2f, 78.4f}, {-104.2f, 78.7f}, {-105.5f, 79.3f}, {-100.8f, 78.8f}, {-100.1f, 78.3f}};
static constexpr MapPolyPoint ne_ring_63[] = {{105.1f, 78.3f}, {99.4f, 77.9f}, {101.3f, 79.2f}, {105.4f, 78.7f}, {105.1f, 78.3f}};
static constexpr MapPolyPoint ne_ring_64[] = {{18.3f, 79.7f}, {21.5f, 79.0f}, {15.9f, 76.8f}, {10.4f, 79.7f}, {17.0f, 80.1f}, {18.3f, 79.7f}};
static constexpr MapPolyPoint ne_ring_65[] = {{25.4f, 80.4f}, {27.4f, 80.1f}, {23.0f, 79.4f}, {17.4f, 80.3f}, {22.9f, 80.7f}, {25.4f, 80.4f}};
static constexpr MapPolyPoint ne_ring_66[] = {{51.1f, 80.5f}, {44.8f, 80.6f}, {51.5f, 80.7f}, {51.1f, 80.5f}};
static constexpr MapPolyPoint ne_ring_67[] = {{99.9f, 78.9f}, {91.2f, 80.3f}, {95.9f, 81.3f}, {100.2f, 79.8f}, {99.9f, 78.9f}};
static constexpr MapPolyPoint ne_ring_68[] = {{-87.0f, 79.7f}, {-85.8f, 79.3f}, {-92.9f, 78.3f}, {-94.0f, 78.8f}, {-93.1f, 79.4f}, {-96.7f, 80.2f}, {-92.4f, 81.3f}, {-87.8f, 80.3f}, {-87.0f, 79.7f}};
static constexpr MapPolyPoint ne_ring_69[] = {{-68.5f, 83.1f}, {-61.9f, 82.4f}, {-76.9f, 79.3f}, {-75.4f, 78.5f}, {-80.6f, 76.2f}, {-89.5f, 76.5f}, {-87.8f, 77.2f}, {-88.3f, 77.9f}, {-85.0f, 77.5f}, {-88.0f, 78.4f}, {-85.1f, 79.3f}, {-86.9f, 80.3f}, {-81.8f, 80.5f}, {-87.6f, 80.5f}, {-91.6f, 81.9f}, {-70.7f, 83.2f}, {-68.5f, 83.1f}};
static constexpr MapPolyPoint ne_ring_70[] = {{-27.1f, 83.5f}, {-20.8f, 82.7f}, {-31.9f, 82.2f}, {-12.2f, 81.3f}, {-20.0f, 80.2f}, {-17.7f, 80.1f}, {-19.7f, 78.8f}, {-18.5f, 77.0f}, {-21.7f, 76.6f}, {-19.8f, 76.1f}, {-19.6f, 75.2f}, {-20.7f, 75.2f}, {-19.4f, 74.3f}, {-23.6f, 73.3f}, {-22.3f, 72.2f}, {-24.8f, 72.3f}, {-21.8f, 70.7f}, {-25.5f, 71.4f}, {-26.4f, 70.2f}, {-22.3f, 70.1f}, {-39.8f, 65.5f}, {-42.8f, 62.7f}, {-43.4f, 60.1f}, {-48.3f, 60.9f}, {-51.6f, 63.6f}, {-54.0f, 67.2f}, {-50.9f, 69.9f}, {-54.7f, 69.6f}, {-54.4f, 70.8f}, {-51.4f, 70.6f}, {-55.8f, 71.7f}, {-54.7f, 72.6f}, {-58.6f, 75.5f}, {-68.5f, 76.1f}, {-71.4f, 77.0f}, {-66.8f, 77.4f}, {-73.3f, 78.0f}, {-65.7f, 79.4f}, {-68.0f, 80.1f}, {-62.7f, 81.8f}, {-44.5f, 81.7f}, {-46.8f, 82.6f}, {-35.1f, 83.6f}, {-27.1f, 83.5f}};
static constexpr MapPolyline outlines[] = {
    {ne_ring_0, sizeof(ne_ring_0) / sizeof(ne_ring_0[0])},
    {ne_ring_1, sizeof(ne_ring_1) / sizeof(ne_ring_1[0])},
    {ne_ring_2, sizeof(ne_ring_2) / sizeof(ne_ring_2[0])},
    {ne_ring_3, sizeof(ne_ring_3) / sizeof(ne_ring_3[0])},
    {ne_ring_4, sizeof(ne_ring_4) / sizeof(ne_ring_4[0])},
    {ne_ring_5, sizeof(ne_ring_5) / sizeof(ne_ring_5[0])},
    {ne_ring_6, sizeof(ne_ring_6) / sizeof(ne_ring_6[0])},
    {ne_ring_7, sizeof(ne_ring_7) / sizeof(ne_ring_7[0])},
    {ne_ring_8, sizeof(ne_ring_8) / sizeof(ne_ring_8[0])},
    {ne_ring_9, sizeof(ne_ring_9) / sizeof(ne_ring_9[0])},
    {ne_ring_10, sizeof(ne_ring_10) / sizeof(ne_ring_10[0])},
    {ne_ring_11, sizeof(ne_ring_11) / sizeof(ne_ring_11[0])},
    {ne_ring_12, sizeof(ne_ring_12) / sizeof(ne_ring_12[0])},
    {ne_ring_13, sizeof(ne_ring_13) / sizeof(ne_ring_13[0])},
    {ne_ring_14, sizeof(ne_ring_14) / sizeof(ne_ring_14[0])},
    {ne_ring_15, sizeof(ne_ring_15) / sizeof(ne_ring_15[0])},
    {ne_ring_16, sizeof(ne_ring_16) / sizeof(ne_ring_16[0])},
    {ne_ring_17, sizeof(ne_ring_17) / sizeof(ne_ring_17[0])},
    {ne_ring_18, sizeof(ne_ring_18) / sizeof(ne_ring_18[0])},
    {ne_ring_19, sizeof(ne_ring_19) / sizeof(ne_ring_19[0])},
    {ne_ring_20, sizeof(ne_ring_20) / sizeof(ne_ring_20[0])},
    {ne_ring_21, sizeof(ne_ring_21) / sizeof(ne_ring_21[0])},
    {ne_ring_22, sizeof(ne_ring_22) / sizeof(ne_ring_22[0])},
    {ne_ring_23, sizeof(ne_ring_23) / sizeof(ne_ring_23[0])},
    {ne_ring_24, sizeof(ne_ring_24) / sizeof(ne_ring_24[0])},
    {ne_ring_25, sizeof(ne_ring_25) / sizeof(ne_ring_25[0])},
    {ne_ring_26, sizeof(ne_ring_26) / sizeof(ne_ring_26[0])},
    {ne_ring_27, sizeof(ne_ring_27) / sizeof(ne_ring_27[0])},
    {ne_ring_28, sizeof(ne_ring_28) / sizeof(ne_ring_28[0])},
    {ne_ring_29, sizeof(ne_ring_29) / sizeof(ne_ring_29[0])},
    {ne_ring_30, sizeof(ne_ring_30) / sizeof(ne_ring_30[0])},
    {ne_ring_31, sizeof(ne_ring_31) / sizeof(ne_ring_31[0])},
    {ne_ring_32, sizeof(ne_ring_32) / sizeof(ne_ring_32[0])},
    {ne_ring_33, sizeof(ne_ring_33) / sizeof(ne_ring_33[0])},
    {ne_ring_34, sizeof(ne_ring_34) / sizeof(ne_ring_34[0])},
    {ne_ring_35, sizeof(ne_ring_35) / sizeof(ne_ring_35[0])},
    {ne_ring_36, sizeof(ne_ring_36) / sizeof(ne_ring_36[0])},
    {ne_ring_37, sizeof(ne_ring_37) / sizeof(ne_ring_37[0])},
    {ne_ring_38, sizeof(ne_ring_38) / sizeof(ne_ring_38[0])},
    {ne_ring_39, sizeof(ne_ring_39) / sizeof(ne_ring_39[0])},
    {ne_ring_40, sizeof(ne_ring_40) / sizeof(ne_ring_40[0])},
    {ne_ring_41, sizeof(ne_ring_41) / sizeof(ne_ring_41[0])},
    {ne_ring_42, sizeof(ne_ring_42) / sizeof(ne_ring_42[0])},
    {ne_ring_43, sizeof(ne_ring_43) / sizeof(ne_ring_43[0])},
    {ne_ring_44, sizeof(ne_ring_44) / sizeof(ne_ring_44[0])},
    {ne_ring_45, sizeof(ne_ring_45) / sizeof(ne_ring_45[0])},
    {ne_ring_46, sizeof(ne_ring_46) / sizeof(ne_ring_46[0])},
    {ne_ring_47, sizeof(ne_ring_47) / sizeof(ne_ring_47[0])},
    {ne_ring_48, sizeof(ne_ring_48) / sizeof(ne_ring_48[0])},
    {ne_ring_49, sizeof(ne_ring_49) / sizeof(ne_ring_49[0])},
    {ne_ring_50, sizeof(ne_ring_50) / sizeof(ne_ring_50[0])},
    {ne_ring_51, sizeof(ne_ring_51) / sizeof(ne_ring_51[0])},
    {ne_ring_52, sizeof(ne_ring_52) / sizeof(ne_ring_52[0])},
    {ne_ring_53, sizeof(ne_ring_53) / sizeof(ne_ring_53[0])},
    {ne_ring_54, sizeof(ne_ring_54) / sizeof(ne_ring_54[0])},
    {ne_ring_55, sizeof(ne_ring_55) / sizeof(ne_ring_55[0])},
    {ne_ring_56, sizeof(ne_ring_56) / sizeof(ne_ring_56[0])},
    {ne_ring_57, sizeof(ne_ring_57) / sizeof(ne_ring_57[0])},
    {ne_ring_58, sizeof(ne_ring_58) / sizeof(ne_ring_58[0])},
    {ne_ring_59, sizeof(ne_ring_59) / sizeof(ne_ring_59[0])},
    {ne_ring_60, sizeof(ne_ring_60) / sizeof(ne_ring_60[0])},
    {ne_ring_61, sizeof(ne_ring_61) / sizeof(ne_ring_61[0])},
    {ne_ring_62, sizeof(ne_ring_62) / sizeof(ne_ring_62[0])},
    {ne_ring_63, sizeof(ne_ring_63) / sizeof(ne_ring_63[0])},
    {ne_ring_64, sizeof(ne_ring_64) / sizeof(ne_ring_64[0])},
    {ne_ring_65, sizeof(ne_ring_65) / sizeof(ne_ring_65[0])},
    {ne_ring_66, sizeof(ne_ring_66) / sizeof(ne_ring_66[0])},
    {ne_ring_67, sizeof(ne_ring_67) / sizeof(ne_ring_67[0])},
    {ne_ring_68, sizeof(ne_ring_68) / sizeof(ne_ring_68[0])},
    {ne_ring_69, sizeof(ne_ring_69) / sizeof(ne_ring_69[0])},
    {ne_ring_70, sizeof(ne_ring_70) / sizeof(ne_ring_70[0])},
};
} // namespace
const MapPolyline* tactical_map_world_outlines(size_t& out_count) {
    out_count = sizeof(outlines) / sizeof(outlines[0]);
    return outlines;
}

bool tactical_map_rasterize_grey_earth(int w, int h, std::vector<uint8_t>& out_rgba) {
    if (w < 64 || h < 32 || w > 4096 || h > 2048) return false;
    out_rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

    constexpr double kLatMin = -56.0;
    constexpr double kLatMax =  84.0;
    const size_t n_rings = sizeof(outlines) / sizeof(outlines[0]);

    struct Edge { double x0, y0, x1, y1; };
    std::vector<Edge> edges;
    edges.reserve(2048);
    for (size_t r = 0; r < n_rings; ++r) {
        const MapPolyline& pl = outlines[r];
        if (!pl.pts || pl.count < 3) continue;
        for (size_t i = 0; i < pl.count; ++i) {
            const MapPolyPoint& a = pl.pts[i];
            const MapPolyPoint& b = pl.pts[(i + 1) % pl.count];
            /* Skip antimeridian wrap jumps */
            if (std::fabs(static_cast<double>(b.lon) - static_cast<double>(a.lon)) > 170.0) continue;
            const double x0 = ((std::clamp(static_cast<double>(a.lon), -180.0, 180.0) + 180.0) / 360.0) * w;
            const double y0 = ((kLatMax - std::clamp(static_cast<double>(a.lat), kLatMin, kLatMax)) / (kLatMax - kLatMin)) * h;
            const double x1 = ((std::clamp(static_cast<double>(b.lon), -180.0, 180.0) + 180.0) / 360.0) * w;
            const double y1 = ((kLatMax - std::clamp(static_cast<double>(b.lat), kLatMin, kLatMax)) / (kLatMax - kLatMin)) * h;
            edges.push_back({x0, y0, x1, y1});
        }
    }

    /* 4x vertical x exact fractional horizontal coverage anti-aliased scanline fill */
    std::vector<float> cov(static_cast<size_t>(w) * static_cast<size_t>(h), 0.0f);
    std::vector<double> xs;
    xs.reserve(64);
    for (int y = 0; y < h; ++y) {
        float* row = cov.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int sub = 0; sub < 4; ++sub) {
            const double sy = static_cast<double>(y) + (static_cast<double>(sub) + 0.5) * 0.25;
            xs.clear();
            for (const Edge& e : edges) {
                if ((e.y0 <= sy && e.y1 > sy) || (e.y1 <= sy && e.y0 > sy)) {
                    const double t = (sy - e.y0) / (e.y1 - e.y0);
                    xs.push_back(e.x0 + t * (e.x1 - e.x0));
                }
            }
            if (xs.size() < 2) continue;
            std::sort(xs.begin(), xs.end());
            for (size_t k = 0; k + 1 < xs.size(); k += 2) {
                const double x0 = std::clamp(xs[k], 0.0, static_cast<double>(w));
                const double x1 = std::clamp(xs[k + 1], 0.0, static_cast<double>(w));
                if (x1 <= x0) continue;
                const int ix0 = std::clamp(static_cast<int>(std::floor(x0)), 0, w - 1);
                const int ix1 = std::clamp(static_cast<int>(std::floor(x1)), 0, w - 1);
                if (ix0 == ix1) {
                    row[ix0] += static_cast<float>(x1 - x0) * 0.25f;
                } else {
                    row[ix0] += static_cast<float>(static_cast<double>(ix0 + 1) - x0) * 0.25f;
                    for (int x = ix0 + 1; x < ix1; ++x) {
                        row[x] += 0.25f;
                    }
                    const double tail = x1 - static_cast<double>(ix1);
                    if (tail > 0.0) row[ix1] += static_cast<float>(tail) * 0.25f;
                }
            }
        }
    }

    /* Softly smooth coverage slightly (1px Gaussian blur) for silky anti-aliased coastlines */
    std::vector<float> smooth_cov(cov.size(), 0.0f);
    for (int y = 0; y < h; ++y) {
        const int ym = std::max(0, y - 1);
        const int yp = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            const int xm = std::max(0, x - 1);
            const int xp = std::min(w - 1, x + 1);
            const float c0 = cov[static_cast<size_t>(y) * w + x] * 4.0f;
            const float c1 = (cov[static_cast<size_t>(y) * w + xm] + cov[static_cast<size_t>(y) * w + xp] +
                              cov[static_cast<size_t>(ym) * w + x] + cov[static_cast<size_t>(yp) * w + x]) * 2.0f;
            const float c2 = cov[static_cast<size_t>(ym) * w + xm] + cov[static_cast<size_t>(ym) * w + xp] +
                             cov[static_cast<size_t>(yp) * w + xm] + cov[static_cast<size_t>(yp) * w + xp];
            smooth_cov[static_cast<size_t>(y) * w + x] = (c0 + c1 + c2) * (1.0f / 16.0f);
        }
    }

    /* Composite matte gunmetal-grey ACVD-style tactical atlas + smooth anti-aliased coastline rim */
    for (int y = 0; y < h; ++y) {
        const double ny = (static_cast<double>(y) / static_cast<double>(h)) - 0.5;
        const double lat = kLatMax - (static_cast<double>(y) / static_cast<double>(h)) * (kLatMax - kLatMin);
        const double lat_mod = std::fabs(std::fmod(lat + 180.0 + 15.0, 30.0) - 15.0);
        const float lat_grid = std::clamp(1.0f - static_cast<float>(lat_mod / (160.0 / h)), 0.0f, 1.0f) * 0.45f;
        for (int x = 0; x < w; ++x) {
            const double nx = (static_cast<double>(x) / static_cast<double>(w)) - 0.5;
            const double vig = std::clamp(1.0 - (nx * nx * 1.10 + ny * ny * 1.40), 0.36, 1.0);
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
            const float land = std::clamp(smooth_cov[idx], 0.0f, 1.0f);

            /* Smooth gradient coastline rim (zero 1-bit pixel stair-stepping) */
            float edge = 0.0f;
            if (x > 0 && x + 1 < w && y > 0 && y + 1 < h) {
                const float gx = smooth_cov[idx + 1] - smooth_cov[idx - 1];
                const float gy = smooth_cov[idx + w] - smooth_cov[idx - w];
                edge = std::clamp(std::sqrt(gx * gx + gy * gy) * 1.25f, 0.0f, 1.0f);
            }

            float r = 10.0f, g = 13.0f, b = 17.0f;
            if (land > 0.001f) {
                const float lr = 43.0f;
                const float lg = 48.0f;
                const float lb = 55.0f;
                r = r * (1.0f - land) + lr * land;
                g = g * (1.0f - land) + lg * land;
                b = b * (1.0f - land) + lb * land;
            }
            if (edge > 0.001f) {
                const float ea = edge * 0.52f;
                r = r * (1.0f - ea) + 96.0f * ea;
                g = g * (1.0f - ea) + 106.0f * ea;
                b = b * (1.0f - ea) + 118.0f * ea;
            }
            const double lon = (static_cast<double>(x) / static_cast<double>(w)) * 360.0 - 180.0;
            const double lon_mod = std::fabs(std::fmod(lon + 180.0 + 15.0, 30.0) - 15.0);
            const float lon_grid = std::clamp(1.0f - static_cast<float>(lon_mod / (380.0 / w)), 0.0f, 1.0f) * 0.45f;
            const float grid = std::max(lat_grid, lon_grid);
            if (grid > 0.001f) {
                r += 7.0f * grid; g += 9.0f * grid; b += 11.0f * grid;
            }
            r = std::clamp(r * static_cast<float>(vig), 0.0f, 255.0f);
            g = std::clamp(g * static_cast<float>(vig), 0.0f, 255.0f);
            b = std::clamp(b * static_cast<float>(vig), 0.0f, 255.0f);

            uint8_t* p = out_rgba.data() + idx * 4u;
            p[0] = static_cast<uint8_t>(r);
            p[1] = static_cast<uint8_t>(g);
            p[2] = static_cast<uint8_t>(b);
            p[3] = 255u;
        }
    }
    return true;
}
} // namespace acv
