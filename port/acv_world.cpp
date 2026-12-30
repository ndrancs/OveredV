#include "acv_world.h"
#include "overed_title.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>
#include <vector>

#ifndef _WIN32
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#else
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#ifndef ACV_WORLD_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
#  include "acv_game_calls.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_indirect_call(ppu_context* ctx);
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
}
#endif

namespace acv {

namespace {

constexpr size_t   kMinPemBytes    = 64u;
constexpr size_t   kMaxPemBytes    = 4096u;
constexpr size_t   kMaxHostLen     = 253u;
constexpr size_t   kMaxSaveBytes   = 16u * 1024u * 1024u;

/* Pinned PKCS#1 RSA-2048 public key for the official v.overed.link:50017 ACVSV Gate. */
constexpr const char kOfficialOveredWorldPubKeyPem[] =
    "-----BEGIN RSA PUBLIC KEY-----\n"
    "MIIBCgKCAQEAuaUTozdRArcsQhcMlxqWP8xUgwLgSS3FI3KCxP+STsJe+xh1JYkz\n"
    "i/2nO2ZK28vL0LDr0cOsxyKyrEmbOJnjfXp9Ik0CnnOEQJIPXPztsf803cgs6KUk\n"
    "aRYYJ8VScvBiu/aQG1tkFOK+vfCJzuUEwqo9HEVgbgDLR8amxPOCgWP363xqn2ij\n"
    "/9Lhz5ULFeuWJm23fV9qHF5jTs/5FLDjkpBtzBdGYntGR8CoAS9QdsDk/3GwBG+y\n"
    "/M3DdVITzcednlKPI5ou4+gM9EtE/9KTKs7oAg7JXv+3b/wkQwQm4XtmStpo129O\n"
    "rgvrK7WxeB98d82MJlOfh0/zC07T2PfviQIDAQAB\n"
    "-----END RSA PUBLIC KEY-----\n";

/* Pinned PKCS#1 RSA-2048 public key for the official vd.overed.link:50011 ACVD Gate
 * and Regulation CDN (426B PKCS#1 PEM; fits BLUS31194 0x01B6B130 431B slot in-place). */
constexpr const char kOfficialOveredAcvdWorldPubKeyPem[] =
    "-----BEGIN RSA PUBLIC KEY-----\n"
    "MIIBCgKCAQEAso9rkBDv0Wi6g0mmDjEX7lCKUeCFH+AEi1kMs0TAfL4PgqRmteVw\n"
    "9a3Pdb5HMF3qWSedtK8ZHqS86rqc6m7RajPGK7phQtAhCOTd1s7pQsiSlckhHh+W\n"
    "eS+t5Qk8FR10hhBo1MLcp9HmGAn80Z49ducfPX0Miag1KAeVsnZGwA62THncbBGA\n"
    "JM6dgcF8unypCiKlV0QS02a+RdpjBq7Gc3vFJ13jgiURpu9lbkutFHgGBihkUIYF\n"
    "U5KrRMoXYfZ1kA8BHnzKMN4wnNGmh+UZA6eL8I2Q8Emmc8JtRMSlsMoxMaa97y2L\n"
    "Tvn8NaBU9JPRQ8756YcVzgY9tUbhPTqy1QIDAQAB\n"
    "-----END RSA PUBLIC KEY-----\n";

bool is_official_overed_acvd_host(const std::string& host)
{
    std::string h = host;
    for (char& c : h) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    while (!h.empty() && h.back() == '.') h.pop_back();
    return h == "vd.overed.link";
}

bool is_official_overed_world_host(const std::string& host)
{
    std::string h = host;
    for (char& c : h) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    while (!h.empty() && h.back() == '.') h.pop_back();
    return h == "v.overed.link" || h == "vd.overed.link" || h == "overed.link";
}

bool validate_world_regulation_url(const std::string& url)
{
    if (url.empty() || url.size() > 71u) return false;
    const bool http_ok = (url.rfind("http://", 0) == 0) || (url.rfind("https://", 0) == 0);
    if (!http_ok) return false;
    for (unsigned char c : url) {
        if (c < 0x21u || c > 0x7Eu) return false;
    }
    return true;
}

bool env_is_one(const char* name)
{
    const char* v = std::getenv(name);
    return v && (v[0] == '1' || v[0] == 'y' || v[0] == 'Y' || v[0] == 't' || v[0] == 'T');
}

bool is_valid_host_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '.' || c == '-';
}

#ifdef _WIN32
std::wstring utf8_to_wide_world(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8_world(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}
#endif

std::filesystem::path u8_to_path_world(const std::string& s)
{
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wide_world(s));
#else
    return std::filesystem::path(s);
#endif
}

std::string path_to_u8_world(const std::filesystem::path& p)
{
#ifdef _WIN32
    return wide_to_utf8_world(p.native());
#else
    return p.native();
#endif
}

bool read_file_bounded(const char* path, size_t max_bytes, std::string& out)
{
    out.clear();
    if (!path || !path[0]) return false;
#ifndef _WIN32
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return false;
    }
    char buf[512];
    size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            out.clear();
            return false;
        }
        if (n == 0) break;
        total += static_cast<size_t>(n);
        if (total > max_bytes) {
            close(fd);
            out.clear();
            return false;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return !out.empty();
#else
    const auto fpath = u8_to_path_world(path);
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(fpath, ec);
    if (ec || !std::filesystem::exists(st) || std::filesystem::is_symlink(st) ||
        !std::filesystem::is_regular_file(st)) {
        return false;
    }
    std::ifstream f(fpath, std::ios::in | std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    char buf[512];
    size_t total = 0;
    while (f.read(buf, sizeof(buf)) || f.gcount() > 0) {
        const auto got = static_cast<size_t>(f.gcount());
        total += got;
        if (total > max_bytes) {
            return false;
        }
        ss.write(buf, static_cast<std::streamsize>(got));
        if (!f) break;
    }
    out = ss.str();
    return !out.empty();
#endif
}

} // namespace

bool parse_world_server_endpoint(const char* raw,
                                 std::string& host_out,
                                 uint16_t& port_out)
{
    host_out.clear();
    port_out = 0;
    if (!raw || !raw[0]) return false;

    const std::string s(raw);
    const size_t colon = s.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= s.size()) {
        return false;
    }
    /* Reject multiple colons (e.g. IPv6 literals — ACV Gate uses IPv4/DNS). */
    if (s.find(':') != colon) return false;

    const std::string host = s.substr(0, colon);
    const std::string port_str = s.substr(colon + 1);
    if (host.empty() || host.size() > kMaxHostLen) return false;
    if (host.front() == '-' || host.back() == '-' || host.front() == '.' || host.back() == '.') {
        return false;
    }
    if (host.find("..") != std::string::npos) return false;
    for (unsigned char c : host) {
        if (!is_valid_host_char(c)) return false;
    }

    if (port_str.empty() || port_str.size() > 5) return false;
    if (port_str.size() > 1 && port_str[0] == '0') return false;
    uint32_t port_val = 0;
    for (unsigned char c : port_str) {
        if (c < '0' || c > '9') return false;
        port_val = port_val * 10u + static_cast<uint32_t>(c - '0');
    }
    if (port_val == 0u || port_val > 65535u) return false;

    host_out = host;
    port_out = static_cast<uint16_t>(port_val);
    return true;
}

bool validate_world_pubkey_pem(const std::string& pem)
{
    if (pem.size() < kMinPemBytes || pem.size() > kMaxPemBytes) return false;
    /* Reject embedded NUL bytes (OpenSSL BIO_new_mem_buf / PEM reader expects text)
     * and never accept files containing private key blocks. */
    if (pem.find('\0') != std::string::npos) return false;
    if (pem.find("PRIVATE KEY") != std::string::npos) return false;

    const auto spki_beg = pem.find("-----BEGIN PUBLIC KEY-----");
    const auto spki_end = pem.find("-----END PUBLIC KEY-----");
    const bool has_spki = spki_beg != std::string::npos &&
                          spki_end != std::string::npos &&
                          spki_beg < spki_end;

    const auto rsa_beg = pem.find("-----BEGIN RSA PUBLIC KEY-----");
    const auto rsa_end = pem.find("-----END RSA PUBLIC KEY-----");
    const bool has_rsa = rsa_beg != std::string::npos &&
                         rsa_end != std::string::npos &&
                         rsa_beg < rsa_end;

    return has_spki || has_rsa;
}

const char* official_overed_world_pubkey_pem()
{
    return kOfficialOveredWorldPubKeyPem;
}

const char* official_overed_acvd_world_pubkey_pem()
{
    return kOfficialOveredAcvdWorldPubKeyPem;
}

WorldModeConfig load_world_config_from_env()
{
    WorldModeConfig cfg;
    cfg.trace = env_is_one("ACV_WORLD_TRACE");

    const char* raw_server = std::getenv("ACV_WORLD_SERVER");
    const char* raw_pubkey = std::getenv("ACV_WORLD_PUBKEY");
    if (!raw_server || !raw_server[0]) {
        return cfg;
    }

    if (!parse_world_server_endpoint(raw_server, cfg.gate_host, cfg.gate_port)) {
        std::fprintf(stderr,
                     "[acv-world] ignoring invalid ACV_WORLD_SERVER value (expected host:port)\n");
        return cfg;
    }

    if (!raw_pubkey || !raw_pubkey[0]) {
        std::fprintf(stderr,
                     "[acv-world] ACV_WORLD_SERVER set without ACV_WORLD_PUBKEY; World Mode stays OFF\n");
        cfg.gate_host.clear();
        cfg.gate_port = 0;
        return cfg;
    }

    if (std::strcmp(raw_pubkey, "builtin:overed") == 0) {
        if (!is_official_overed_world_host(cfg.gate_host)) {
            std::fprintf(stderr,
                         "[acv-world] builtin:overed pubkey is only permitted for v.overed.link / vd.overed.link; World Mode stays OFF\n");
            cfg.gate_host.clear();
            cfg.gate_port = 0;
            return cfg;
        }
        const bool use_acvd_key = is_official_overed_acvd_host(cfg.gate_host) ||
                                  overed::active_title_from_env() == overed::TitleId::Acvd;
        cfg.pubkey_pem = use_acvd_key ? kOfficialOveredAcvdWorldPubKeyPem
                                      : kOfficialOveredWorldPubKeyPem;
    } else if (!read_file_bounded(raw_pubkey, kMaxPemBytes, cfg.pubkey_pem) ||
               !validate_world_pubkey_pem(cfg.pubkey_pem)) {
        std::fprintf(stderr,
                     "[acv-world] failed to load valid RSA PEM public key from ACV_WORLD_PUBKEY; World Mode stays OFF\n");
        cfg.gate_host.clear();
        cfg.gate_port = 0;
        cfg.pubkey_pem.clear();
        return cfg;
    }

    if (const char* raw_reg = std::getenv("ACV_WORLD_REGULATION_URL"); raw_reg && raw_reg[0]) {
        std::string cand(raw_reg);
        if (validate_world_regulation_url(cand)) {
            cfg.regulation_url = std::move(cand);
        } else {
            std::fprintf(stderr,
                         "[acv-world] ignoring invalid ACV_WORLD_REGULATION_URL (must be http(s):// and <=71 chars)\n");
        }
    }

    cfg.enabled = true;
    return cfg;
}

namespace {

WorldModeConfig g_world_cfg;
std::once_flag  g_world_once;

void ensure_loaded()
{
    std::call_once(g_world_once, []() {
        g_world_cfg = load_world_config_from_env();
    });
}

} // namespace

bool world_is_enabled()
{
    ensure_loaded();
    return g_world_cfg.enabled;
}

const WorldModeConfig& world_config()
{
    ensure_loaded();
    return g_world_cfg;
}

namespace {

/* Strictly match GPROG_YYYYMMDD_HHMMSS_NNNN.DAT (exact length 30) so user-named
 * files in world_backups/ are never touched or pruned. */
bool is_managed_backup_name(const std::string& name)
{
    if (name.size() != 30u) return false;
    if (name.compare(0, 6, "GPROG_") != 0) return false;
    if (name[14] != '_' || name[21] != '_') return false;
    if (name.compare(26, 4, ".DAT") != 0) return false;
    auto all_digits = [&](size_t pos, size_t len) {
        for (size_t i = 0; i < len; ++i) {
            if (name[pos + i] < '0' || name[pos + i] > '9') return false;
        }
        return true;
    };
    return all_digits(6, 8) && all_digits(15, 6) && all_digits(22, 4);
}

bool write_backup_atomic_nofollow(const std::filesystem::path& dst,
                                  const std::filesystem::path& backup_dir,
                                  const std::string& payload)
{
    static std::atomic<uint64_t> s_bak_seq{0};
#ifndef _WIN32
    const unsigned long pid = static_cast<unsigned long>(getpid());
    const std::string dst_str = dst.native();
    std::string tmp_str;
    int fd = -1;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint64_t seq = s_bak_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_str = dst_str + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        fd = open(tmp_str.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) return false;
    }
    if (fd < 0) return false;
    size_t written = 0;
    while (written < payload.size()) {
        ssize_t n = write(fd, payload.data() + written, payload.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_str.c_str());
            return false;
        }
        if (n == 0) {
            close(fd);
            unlink(tmp_str.c_str());
            return false;
        }
        written += static_cast<size_t>(n);
    }
    const int sync_rc = fsync(fd);
    const int close_rc = close(fd);
    if (sync_rc != 0 || close_rc != 0) {
        unlink(tmp_str.c_str());
        return false;
    }
    if (rename(tmp_str.c_str(), dst_str.c_str()) != 0) {
        unlink(tmp_str.c_str());
        return false;
    }
    int dfd = open(backup_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
    return true;
#else
    (void)backup_dir;
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    const std::wstring dst_w = dst.native();
    std::wstring tmp_w;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint64_t seq = s_bak_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_w = dst_w + L"." + std::to_wstring(pid) + L"." + std::to_wstring(seq) + L".tmp";
        h = CreateFileW(tmp_w.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) return false;
    }
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) &&
              written == static_cast<DWORD>(payload.size()) &&
              FlushFileBuffers(h);
    CloseHandle(h);
    const DWORD dst_attr = GetFileAttributesW(dst_w.c_str());
    if (dst_attr != INVALID_FILE_ATTRIBUTES && (dst_attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        DeleteFileW(tmp_w.c_str());
        return false;
    }
    if (!ok || !MoveFileExW(tmp_w.c_str(), dst_w.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_w.c_str());
        return false;
    }
    return true;
#endif
}


bool marker_account_valid(const std::string& s)
{
    auto alpha = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    if (s.size() < 3 || s.size() > 16 || !alpha(s[0])) return false;
    for (char c : s)
        if (!alpha(c) && !(c >= '0' && c <= '9') && c != '_' && c != '-') return false;
    return true;
}

bool marker_host_valid(const std::string& s)
{
    if (s.empty() || s.size() > 253 || s.front() == '-' || s.back() == '-' ||
        s.front() == '.' || s.back() == '.' || s.find("..") != std::string::npos) return false;
    for (char c : s)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && c != '.' && c != '-') return false;
    return true;
}

std::string marker_lower(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string marker_trim(const std::string& s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

bool marker_title_valid(const std::string& s)
{
    const std::string lo = marker_lower(s);
    return lo == "acv" || lo == "acvd";
}

std::string effective_marker_title(const std::string& s)
{
    return marker_lower(s) == "acvd" ? std::string("acvd") : std::string("acv");
}

// Marker reads are bounded and never follow a final symlink.
void read_world_marker_fields(const std::filesystem::path& marker,
                              std::string& account,
                              std::string& host,
                              std::string* title_out = nullptr)
{
    char buf[4096];
    size_t count = 0;
#ifndef _WIN32
    int fd = open(marker.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return; }
    while (count < sizeof(buf)) {
        ssize_t n = read(fd, buf + count, sizeof(buf) - count);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        count += static_cast<size_t>(n);
    }
    close(fd);
#else
    HANDLE h = CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION info{};
    DWORD n = 0;
    if (GetFileInformationByHandle(h, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        ReadFile(h, buf, sizeof(buf), &n, nullptr)) count = n;
    CloseHandle(h);
#endif
    std::string data(buf, count);
    size_t start = 0;
    while (start < data.size()) {
        size_t end = data.find('\n', start);
        if (end == std::string::npos) {
            if (count == sizeof(buf)) break; // Ignore a potentially truncated final field.
            end = data.size();
        }
        std::string line = data.substr(start, end - start);
        size_t eq = line.find('=');
        if (eq != std::string::npos) {
            std::string key = marker_trim(line.substr(0, eq));
            std::string val = marker_trim(line.substr(eq + 1));
            if (key == "world_account" && marker_account_valid(val)) account = val;
            if (key == "world_host" && marker_host_valid(val)) host = marker_lower(val);
            if (key == "world_title" && title_out && marker_title_valid(val)) *title_out = marker_lower(val);
        }
        start = end + 1;
    }
}

void write_world_synced_marker(const std::filesystem::path& root, bool is_acvd)
{
    std::error_code ec;
    const auto rst = std::filesystem::symlink_status(root, ec);
    if (ec || !std::filesystem::exists(rst) || std::filesystem::is_symlink(rst) ||
        !std::filesystem::is_directory(rst)) {
        return;
    }
    const std::filesystem::path marker = root / "world_synced.marker";
    const auto mst = std::filesystem::symlink_status(marker, ec);
    const bool marker_exists = (!ec && std::filesystem::exists(mst));
    if (marker_exists &&
        (std::filesystem::is_symlink(mst) || !std::filesystem::is_regular_file(mst))) {
        return;
    }
    if (ec && ec != std::errc::no_such_file_or_directory) return;
    std::string account, host, title;
    if (marker_exists) {
        read_world_marker_fields(marker, account, host, &title);
    }
    const std::string want_title = is_acvd ? std::string("acvd") : std::string("acv");
    if (marker_exists && effective_marker_title(title) != want_title) {
        // Never overwrite an existing marker bound to the other title (ACV vs ACVD).
        return;
    }
    const char* raw_account = std::getenv("ACV_WORLD_ACCOUNT");
    if (raw_account && marker_account_valid(raw_account)) {
        // Never silently overwrite an existing marker bound to a different account.
        if (!account.empty() && marker_lower(account) != marker_lower(raw_account)) {
            return;
        }
        account = raw_account;
    }
    std::string runtime_host;
    uint16_t port = 0;
    if (!parse_world_server_endpoint(std::getenv("ACV_WORLD_SERVER"), runtime_host, port))
        runtime_host = world_config().gate_host;
    if (marker_host_valid(runtime_host)) {
        if (!host.empty() && marker_lower(host) != marker_lower(runtime_host)) {
            return;
        }
        host = marker_lower(runtime_host);
    }
    if (is_acvd) {
        title = "acvd";
    }
    std::string data = "world_synced=1\n";
    if (!account.empty()) data += "world_account=" + account + "\n";
    if (!host.empty()) data += "world_host=" + host + "\n";
    if (!title.empty()) data += "world_title=" + title + "\n";
    (void)write_backup_atomic_nofollow(marker, root, data);
}

} // namespace

WorldBackupStatus backup_world_savedata_ex(const std::string& savedata_root,
                                           std::string* backup_path_out,
                                           size_t max_keep)
{
    if (backup_path_out) backup_path_out->clear();
    if (savedata_root.empty() || max_keep == 0u) return WorldBackupStatus::Error;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = u8_to_path_world(savedata_root);

    const auto root_st = fs::symlink_status(root, ec);
    if (ec || !fs::exists(root_st)) {
        return WorldBackupStatus::NoSave;
    }
    if (fs::is_symlink(root_st) || !fs::is_directory(root_st)) {
        return WorldBackupStatus::Error;
    }

    const overed::SkuDescriptor& acv_sku  = overed::active_sku_for_title(overed::TitleId::Acv);
    const overed::SkuDescriptor& acvd_sku = overed::active_sku_for_title(overed::TitleId::Acvd);
    const fs::path acv_dir  = root / acv_sku.save_game_dir;
    const fs::path acvd_dir = root / acvd_sku.save_game_dir;
    auto has_dir_entry = [&](const fs::path& p) {
        std::error_code sec;
        const auto st = fs::symlink_status(p, sec);
        return !sec && fs::exists(st);
    };
    const bool acv_present  = has_dir_entry(acv_dir);
    const bool acvd_present = has_dir_entry(acvd_dir);
    const bool env_acvd     = (overed::active_title_from_env() == overed::TitleId::Acvd);
    const bool is_acvd      = (acvd_present && (!acv_present || env_acvd));

    const fs::path save_dir = is_acvd ? acvd_dir : acv_dir;
    const fs::path src = save_dir / "GPROG.DAT";

    const auto dir_st = fs::symlink_status(save_dir, ec);
    if (ec || !fs::exists(dir_st)) {
        return WorldBackupStatus::NoSave;
    }
    if (fs::is_symlink(dir_st) || !fs::is_directory(dir_st)) {
        return WorldBackupStatus::Error;
    }
    const auto src_st = fs::symlink_status(src, ec);
    if (ec || !fs::exists(src_st)) {
        return WorldBackupStatus::NoSave;
    }
    if (fs::is_symlink(src_st) || !fs::is_regular_file(src_st)) {
        return WorldBackupStatus::Error;
    }

    std::string payload;
    {
        std::ifstream in(src, std::ios::in | std::ios::binary);
        if (!in) return WorldBackupStatus::Error;
        char buf[8192];
        while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
            const auto got = static_cast<size_t>(in.gcount());
            if (payload.size() + got > kMaxSaveBytes) return WorldBackupStatus::Error;
            payload.append(buf, got);
            if (!in) break;
        }
        if (payload.empty()) return WorldBackupStatus::Error;
    }

    const fs::path backup_dir = root / "world_backups";
    const auto bdir_st = fs::symlink_status(backup_dir, ec);
    if (!ec && fs::exists(bdir_st)) {
        if (fs::is_symlink(bdir_st) || !fs::is_directory(bdir_st)) {
            return WorldBackupStatus::Error;
        }
    } else {
        fs::create_directories(backup_dir, ec);
        if (ec) return WorldBackupStatus::Error;
    }

    const std::string my_pid_tag =
#ifdef _WIN32
        "." + std::to_string(static_cast<unsigned long>(GetCurrentProcessId())) + ".";
#else
        "." + std::to_string(static_cast<unsigned long>(getpid())) + ".";
#endif

    auto collect_backups = [&]() {
        std::vector<fs::path> list;
        std::error_code it_ec;
        for (const auto& entry : fs::directory_iterator(backup_dir, it_ec)) {
            if (it_ec) break;
            std::error_code st_ec;
            const auto st = entry.symlink_status(st_ec);
            if (st_ec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
            const std::string name = path_to_u8_world(entry.path().filename());
            if (is_managed_backup_name(name)) {
                list.push_back(entry.path());
            } else if (name.size() > 10u && name.rfind("GPROG_", 0) == 0 &&
                       name.compare(name.size() - 4u, 4u, ".tmp") == 0) {
                // Only clean up temp files belonging to this process or stale (>5 min old).
                bool stale = (name.find(my_pid_tag) != std::string::npos);
                if (!stale) {
                    std::error_code tm_ec;
                    const auto wt = fs::last_write_time(entry.path(), tm_ec);
                    if (!tm_ec) {
                        const auto now_ft = fs::file_time_type::clock::now();
                        if (now_ft > wt && (now_ft - wt) > std::chrono::minutes(5)) {
                            stale = true;
                        }
                    }
                }
                if (stale) {
                    std::error_code rm_ec;
                    fs::remove(entry.path(), rm_ec);
                }
            }
        }
        std::sort(list.begin(), list.end(), [](const fs::path& a, const fs::path& b) {
            return path_to_u8_world(a.filename()) < path_to_u8_world(b.filename());
        });
        return list;
    };

    /* Read optional sibling companion saves up front (ACV: BLUS30516PAINT014 /
     * BLUS30516ASSMBLY064 / BLUS30516DESDOC; ACVD: BLUS31194PAINT2014 /
     * BLUS31194DESIGN2064 / BLUS31194ASSMB2064 / BLUS31194UNAC064) so emblem-,
     * schematic-, or UNAC-only edits still trigger a paired backup. */
    std::string paint_bytes, desdoc_bytes, unac_bytes;
    {
        auto read_companion = [&](const fs::path& subfile, std::string& out) {
            std::error_code st_ec;
            const auto st = fs::symlink_status(subfile, st_ec);
            if (st_ec || fs::is_symlink(st) || !fs::is_regular_file(st)) return;
            std::ifstream cin(subfile, std::ios::in | std::ios::binary);
            if (!cin) return;
            std::string cbytes;
            char cbuf[8192];
            while (cin.read(cbuf, sizeof(cbuf)) || cin.gcount() > 0) {
                const auto got = static_cast<size_t>(cin.gcount());
                if (cbytes.size() + got > kMaxSaveBytes) { cbytes.clear(); break; }
                cbytes.append(cbuf, got);
                if (!cin) break;
            }
            if (!cbytes.empty()) out = std::move(cbytes);
        };
        std::error_code it_ec;
        for (const auto& entry : fs::directory_iterator(root, it_ec)) {
            if (it_ec) break;
            const std::string dn = path_to_u8_world(entry.path().filename());
            if (!is_acvd) {
                if (paint_bytes.empty() && dn.rfind(acv_sku.save_paint_dir, 0) == 0) {
                    read_companion(entry.path() / "PAINT.DAT", paint_bytes);
                } else if (desdoc_bytes.empty() &&
                           (dn.rfind(acv_sku.save_design_dir, 0) == 0 ||
                            dn.rfind(acv_sku.save_design_alt_prefix, 0) == 0)) {
                    read_companion(entry.path() / "DESDOC.DAT", desdoc_bytes);
                }
            } else {
                if (paint_bytes.empty() && dn.rfind(acvd_sku.save_paint_dir, 0) == 0) {
                    read_companion(entry.path() / "PAINT.DAT", paint_bytes);
                } else if (desdoc_bytes.empty() &&
                           (dn.rfind(acvd_sku.save_design_dir, 0) == 0 ||
                            dn.rfind(acvd_sku.save_design_alt_prefix, 0) == 0)) {
                    read_companion(entry.path() / "DESDOC.DAT", desdoc_bytes);
                } else if (unac_bytes.empty() && acvd_sku.save_unac_dir[0] != '\0' &&
                           dn.rfind(acvd_sku.save_unac_dir, 0) == 0) {
                    read_companion(entry.path() / "UNAC.DAT", unac_bytes);
                }
            }
        }
    }

    auto file_bytes_equal = [&](const fs::path& p, const std::string& expected) -> bool {
        if (expected.empty()) return true;
        std::error_code sz_ec;
        if (fs::file_size(p, sz_ec) != expected.size() || sz_ec) return false;
        std::ifstream prev(p, std::ios::in | std::ios::binary);
        if (!prev) return false;
        std::string prev_bytes(expected.size(), '\0');
        prev.read(prev_bytes.data(), static_cast<std::streamsize>(prev_bytes.size()));
        return prev && static_cast<size_t>(prev.gcount()) == prev_bytes.size() &&
               prev_bytes == expected;
    };

    auto existing = collect_backups();
    if (!existing.empty()) {
        const fs::path& latest = existing.back();
        const std::string latest_stem = path_to_u8_world(latest.filename());
        const std::string latest_sfx =
            (latest_stem.size() == 30u && latest_stem.rfind("GPROG_", 0) == 0)
                ? latest_stem.substr(6) : std::string();
        if (file_bytes_equal(latest, payload) &&
            !latest_sfx.empty() &&
            file_bytes_equal(backup_dir / ("PAINT_" + latest_sfx), paint_bytes) &&
            file_bytes_equal(backup_dir / ("DESDOC_" + latest_sfx), desdoc_bytes) &&
            file_bytes_equal(backup_dir / ("UNAC_" + latest_sfx), unac_bytes)) {
            write_world_synced_marker(root, is_acvd);
            if (backup_path_out) *backup_path_out = path_to_u8_world(latest);
            return WorldBackupStatus::BackedUp;
        }
    }

    const std::time_t now_t = std::time(nullptr);
    std::tm tm_buf{};
    bool time_ok = (now_t != static_cast<std::time_t>(-1));
#ifdef _WIN32
    if (time_ok) time_ok = (gmtime_s(&tm_buf, &now_t) == 0);
#else
    if (time_ok) time_ok = (gmtime_r(&now_t, &tm_buf) != nullptr);
#endif
    char stamp[32];
    if (time_ok) {
        std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d_%02d%02d%02d",
                      tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                      tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    } else {
        std::snprintf(stamp, sizeof(stamp), "00000000_000000");
    }

    unsigned start_seq = 0u;
    const std::string stamp_prefix = std::string("GPROG_") + stamp + "_";
    if (!existing.empty()) {
        const std::string latest_name = path_to_u8_world(existing.back().filename());
        if (latest_name.rfind(stamp_prefix, 0) == 0 && latest_name.size() == 30u) {
            unsigned parsed = 0u;
            for (size_t i = 22u; i < 26u; ++i) {
                parsed = parsed * 10u + static_cast<unsigned>(latest_name[i] - '0');
            }
            if (parsed < 9999u) start_seq = parsed + 1u;
        }
    }

    fs::path dst;
    for (unsigned seq = start_seq; seq < 10000u; ++seq) {
        char fname[64];
        std::snprintf(fname, sizeof(fname), "GPROG_%s_%04u.DAT", stamp, seq);
        fs::path cand = backup_dir / fname;
        std::error_code ex_ec;
        if (!fs::exists(cand, ex_ec)) {
            dst = cand;
            break;
        }
    }
    if (dst.empty()) return WorldBackupStatus::Error;

    if (!write_backup_atomic_nofollow(dst, backup_dir, payload)) {
        return WorldBackupStatus::Error;
    }

    /* Paired companion atomic snapshot of sibling PAINT014 / DESDOC files
     * alongside GPROG_<stamp>_<seq>.DAT so emblems & AC designs stay paired.
     * Fail closed if a companion write fails rather than reporting success with unpaired data. */
    {
        const std::string stem = path_to_u8_world(dst.filename());
        const std::string suffix = (stem.size() == 30u && stem.rfind("GPROG_", 0) == 0)
            ? stem.substr(6) : std::string();
        if (!suffix.empty()) {
            const fs::path paint_dst  = backup_dir / ("PAINT_" + suffix);
            const fs::path desdoc_dst = backup_dir / ("DESDOC_" + suffix);
            const fs::path unac_dst   = backup_dir / ("UNAC_" + suffix);
            if (!paint_bytes.empty() && !write_backup_atomic_nofollow(paint_dst, backup_dir, paint_bytes)) {
                std::error_code rm_ec;
                fs::remove(dst, rm_ec);
                return WorldBackupStatus::Error;
            }
            if (!desdoc_bytes.empty() && !write_backup_atomic_nofollow(desdoc_dst, backup_dir, desdoc_bytes)) {
                std::error_code rm_ec;
                fs::remove(dst, rm_ec);
                fs::remove(paint_dst, rm_ec);
                return WorldBackupStatus::Error;
            }
            if (!unac_bytes.empty() && !write_backup_atomic_nofollow(unac_dst, backup_dir, unac_bytes)) {
                std::error_code rm_ec;
                fs::remove(dst, rm_ec);
                fs::remove(paint_dst, rm_ec);
                fs::remove(desdoc_dst, rm_ec);
                return WorldBackupStatus::Error;
            }
        }
    }

    /* Re-verify backup_dir is still a real directory before pruning, and NEVER prune dst
     * (protects against backwards system clock jumps). */
    const auto bdir_post = fs::symlink_status(backup_dir, ec);
    if (!ec && fs::exists(bdir_post) && !fs::is_symlink(bdir_post) && fs::is_directory(bdir_post)) {
        existing = collect_backups();
        for (auto it = existing.begin(); existing.size() > max_keep && it != existing.end(); ) {
            const std::string fn = path_to_u8_world(it->filename());
            if (fn == path_to_u8_world(dst.filename())) {
                ++it;
                continue;
            }
            std::error_code rm_ec;
            fs::remove(*it, rm_ec);
            if (fn.size() == 30u && fn.rfind("GPROG_", 0) == 0) {
                const std::string sfx = fn.substr(6);
                fs::remove(backup_dir / ("PAINT_" + sfx), rm_ec);
                fs::remove(backup_dir / ("DESDOC_" + sfx), rm_ec);
                fs::remove(backup_dir / ("UNAC_" + sfx), rm_ec);
            }
            it = existing.erase(it);
        }
    }

    write_world_synced_marker(root, is_acvd);
    if (backup_path_out) *backup_path_out = path_to_u8_world(dst);
    return WorldBackupStatus::BackedUp;
}

bool backup_world_savedata(const std::string& savedata_root,
                           std::string* backup_path_out,
                           size_t max_keep)
{
    return backup_world_savedata_ex(savedata_root, backup_path_out, max_keep) ==
           WorldBackupStatus::BackedUp;
}

bool restore_clobbered_settings_preserve_voice(
    const uint8_t saved_ctrl[0x44],
    const uint8_t saved_opt[0x0C],
    const uint8_t saved_ext[0x0C],
    uint8_t cur_ctrl[0x44],
    uint8_t cur_opt[0x0C],
    uint8_t cur_ext[0x0C])
{
    bool clobbered = (std::memcmp(cur_ctrl, saved_ctrl, 0x44u) != 0) ||
                     (std::memcmp(cur_ext, saved_ext, 0x0Cu) != 0);
    if (!clobbered) {
        for (size_t i = 0; i < 0x0Cu; ++i) {
            if (i == 6u) continue;
            if (cur_opt[i] != saved_opt[i]) {
                clobbered = true;
                break;
            }
        }
    }
    if (!clobbered) return false;
    const uint8_t safe_voice = cur_opt[6];
    std::memcpy(cur_ctrl, saved_ctrl, 0x44u);
    std::memcpy(cur_opt, saved_opt, 0x0Cu);
    cur_opt[6] = safe_voice;
    std::memcpy(cur_ext, saved_ext, 0x0Cu);
    return true;
}

namespace {

constexpr size_t kBulletParamSize  = 0x9Cu;
constexpr size_t kExplodeParamSize = 0x24u;

inline uint32_t read_be32_buf(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline float read_be_f32_buf(const uint8_t* p)
{
    const uint32_t bits = read_be32_buf(p);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

} // namespace

bool is_all_zero_bytes(const uint8_t* buf, size_t len)
{
    if (!buf || len == 0u) return true;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != 0u) return false;
    }
    return true;
}

uint32_t weapon_param_offset_for_category(uint8_t category)
{
    switch (category) {
    case 10u: /* ArmUnit (PTSPRM_ARMUNIT_ST: PTSPRM_WEAPON_ST at +0x134) */
    case 11u: /* Back / Overed Weapon (PTSPRM_BACK_ST: PTSPRM_WEAPON_ST at +0x134) */
        return 0x134u;
    case 12u: /* Shoulder Unit (PTSPRM_SHOULDER_ST: PTSPRM_WEAPON_ST at +0x15C) */
        return 0x15Cu;
    default:
        return 0u;
    }
}

bool backfill_missing_weapon_params(uint8_t* dst_bp,
                                    uint8_t* dst_exp,
                                    const uint8_t* src_bp,
                                    const uint8_t* src_exp)
{
    bool changed = false;
    if (dst_bp && src_bp && is_all_zero_bytes(dst_bp, kBulletParamSize)) {
        std::memcpy(dst_bp, src_bp, kBulletParamSize);
        changed = true;
    }
    if (dst_exp && src_exp && is_all_zero_bytes(dst_exp, kExplodeParamSize)) {
        std::memcpy(dst_exp, src_exp, kExplodeParamSize);
        changed = true;
    }
    return changed;
}

bool heal_poisoned_blade_bullet_param(uint8_t bp[0x9C],
                                      const uint8_t base_bp[0x9C])
{
    if (!bp || !base_bp) return false;
    /* Binary-verified (BLUS30516 func_00448148): save_item+0x40 overwrites bp+0x08
     * unconditionally for ALL bullet types (1..11) before branching on bp->type == 5
     * (which additionally overwrites bp+0x24 blade width). Heal bp+0x08 across every
     * matching bullet type and bp+0x24 on BulletBlade (type == 5). */
    const uint32_t btype      = read_be32_buf(bp);
    const uint32_t base_btype = read_be32_buf(base_bp);
    if (btype == 0u || btype > 11u || btype != base_btype) {
        return false;
    }
    bool healed = false;
    const float cur_f08  = read_be_f32_buf(bp + 0x08u);
    const float base_f08 = read_be_f32_buf(base_bp + 0x08u);
    if (!(cur_f08 > 0.0f) && (base_f08 > 0.0f)) {
        std::memcpy(bp + 0x08u, base_bp + 0x08u, 4u);
        healed = true;
    }
    if (btype == 5u) {
        const float cur_wid  = read_be_f32_buf(bp + 0x24u);
        const float base_wid = read_be_f32_buf(base_bp + 0x24u);
        if (!(cur_wid > 0.0f) && (base_wid > 0.0f)) {
            std::memcpy(bp + 0x24u, base_bp + 0x24u, 4u);
            healed = true;
        }
    }
    return healed;
}

bool heal_poisoned_explode_param(uint8_t exp[0x24],
                                 const uint8_t base_exp[0x24])
{
    if (!exp || !base_exp) return false;
    if (is_all_zero_bytes(exp, kExplodeParamSize)) return false;
    /* func_00448234 overwrites exp+0x14 and exp+0x18 from GPROG.DAT+0x44.
     * When an earlier online save serialized all-zero ExplodeParam, both
     * floats become 0.0f while the base regulation row has positive radii. */
    const float cur_r1  = read_be_f32_buf(exp + 0x14u);
    const float cur_r2  = read_be_f32_buf(exp + 0x18u);
    const float base_r1 = read_be_f32_buf(base_exp + 0x14u);
    const float base_r2 = read_be_f32_buf(base_exp + 0x18u);
    if (!(cur_r1 > 0.0f) && !(cur_r2 > 0.0f) && ((base_r1 > 0.0f) || (base_r2 > 0.0f))) {
        std::memcpy(exp + 0x14u, base_exp + 0x14u, 4u);
        std::memcpy(exp + 0x18u, base_exp + 0x18u, 4u);
        return true;
    }
    return false;
}

#ifndef ACV_WORLD_UNIT_TEST

namespace {

void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        auto fn = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        fn(ctx);
    }
}

struct PpuVolSave {
    uint64_t gpr[13];
    uint64_t lr;
    uint64_t ctr;
    uint64_t xer;
    uint32_t fpscr;
    uint8_t  crf[8];
    double   fpr[14];
    ppu_vr   vr[20];
};

void save_ppu_volatiles(const ppu_context* ctx, PpuVolSave* s)
{
    std::memcpy(s->gpr, ctx->gpr, sizeof(s->gpr));
    s->lr    = ctx->lr;
    s->ctr   = ctx->ctr;
    s->xer   = ctx->xer;
    s->fpscr = ctx->fpscr;
    std::memcpy(s->crf, ctx->crf, sizeof(s->crf));
    std::memcpy(s->fpr, ctx->fpr, sizeof(s->fpr));
    std::memcpy(s->vr,  ctx->vr,  sizeof(s->vr));
}

void restore_ppu_volatiles(ppu_context* ctx, const PpuVolSave& s)
{
    std::memcpy(ctx->gpr, s.gpr, sizeof(s.gpr));
    ctx->lr    = s.lr;
    ctx->ctr   = s.ctr;
    ctx->xer   = s.xer;
    ctx->fpscr = s.fpscr;
    std::memcpy(ctx->crf, s.crf, sizeof(s.crf));
    std::memcpy(ctx->fpr, s.fpr, sizeof(s.fpr));
    std::memcpy(ctx->vr,  s.vr,  sizeof(s.vr));
}

constexpr uint32_t kGuestAddrLimit              = 0xE0000000u; /* covers 0xD0000000..0xDFFFFFFF PPU stack region */
inline const overed::SkuWorldTable& active_acv_world_table()
{
    return overed::active_sku_for_title(overed::TitleId::Acv).world;
}
#define kGlobalFlowObjPtr             (active_acv_world_table().global_flow_obj_ptr_ea)
#define kGlobalDesDocPtr              (active_acv_world_table().global_des_doc_ptr_ea)
#define kVtblPartHolderOwned          (active_acv_world_table().vtbl_part_holder_owned)
#define kVtblPartHolderShop           (active_acv_world_table().vtbl_part_holder_shop)
#define kVtblServerPartsParamImpl     (active_acv_world_table().vtbl_server_parts_param)
#define kAddrFlowObjGetActiveDoc      (active_acv_world_table().flow_obj_get_active_doc_ea)
#define kAddrSaveDlcValidate          (active_acv_world_table().save_dlc_validate_ea)
#define kAddrTitleFlowInit            (active_acv_world_table().title_flow_init_ea)
#define kAddrWorldSortieEnter         (active_acv_world_table().world_sortie_enter_ea)
#define kAddrVersusBriefingAction     (active_acv_world_table().versus_briefing_action_ea)
#define kAddrLobbyManagerEnter        (active_acv_world_table().lobby_manager_enter_ea)
#define kAddrSetupJobBuilder          (active_acv_world_table().setup_job_builder_ea)
#define kAddrServerIfaceInit          (active_acv_world_table().server_iface_init_ea)
#define kAddrPartHolderSetServerParam (active_acv_world_table().part_holder_set_server_param_ea)
#define kAddrServerGetItemData        (active_acv_world_table().server_get_item_data_ea)
#define kAddrServerClientInit         (active_acv_world_table().server_client_init_ea)
#define kAddrServerGetSingleItemData  (active_acv_world_table().server_get_single_item_data_ea)
#define kAddrServerGetJunkShopItem    (active_acv_world_table().server_get_junk_shop_item_ea)
#define kAddrServerGetPartsShopItem   (active_acv_world_table().server_get_parts_shop_item_ea)
#define kAddrServerGetShopSingleItem  (active_acv_world_table().server_get_shop_single_item_ea)
#define kAddrLoginTick                (active_acv_world_table().login_tick_ea)

inline bool guest_range(uint64_t va, uint64_t len)
{
    return vm_base != nullptr &&
           va >= 0x00010000ull &&
           va < kGuestAddrLimit &&
           len <= static_cast<uint64_t>(kGuestAddrLimit) - va;
}

/* Read a Dinkumware PS3 std::string with a 4-byte allocator prefix:
 *   +0x00: allocator ptr
 *   +0x04: 16-byte SSO buffer OR heap ptr (when cap > 0xF)
 *   +0x14: uint32 size
 *   +0x18: uint32 capacity */
std::string read_guest_dinkum_string(uint32_t str_ea)
{
    if (!guest_range(str_ea, 0x1Cu)) return {};
    const uint32_t len = vm_read32(str_ea + 0x14u);
    const uint32_t cap = vm_read32(str_ea + 0x18u);
    if (len == 0u || len > 512u) return {};
    const uint32_t data_ea = (cap > 0xFu) ? vm_read32(str_ea + 0x04u) : (str_ea + 0x04u);
    if (!guest_range(data_ea, len)) return {};
    return std::string(reinterpret_cast<const char*>(vm_base + data_ea), len);
}

std::atomic<uint32_t> g_last_login_state{0xFFFFFFFFu};

/* Arm the v01.03 online-mode flag S+0x98 = *(u32*)0x01F455D4 + 0xA4. */
bool arm_online_flag_from_global(const char* site)
{
    if (!g_world_cfg.enabled) return false;
    if (!guest_range(kGlobalFlowObjPtr, 4u)) return false;
    const uint32_t x_ea = vm_read32(kGlobalFlowObjPtr);
    if (!guest_range(x_ea, 0xACu)) return false;
    const uint32_t prev = vm_read32(x_ea + 0xA4u);
    if (prev == 0u) {
        vm_write32(x_ea + 0xA4u, 1u);
        std::fprintf(stderr,
                     "[acv-world] %s: armed online World Mode flag S+0x98 (X=0x%08x, %u -> 1)\n",
                     site, x_ea, prev);
    }
    return true;
}

/* Virtual Save DLC/Voice validation (0x001C75E0, direct_callers=0).
 * When a save has a DLC CPU voice (>4) without local PSN DLC packages installed,
 * func_001C75E0 shallow-copies doc+0x44 onto the stack and calls func_001B2388
 * to get the default voice ID — inadvertently wiping the live controls (68B),
 * options (12B: Auto-XYZ/HUD/audio), and extra options (12B) blocks because
 * the shallow copy still holds the live pointers! Preserve all settings while
 * allowing the validated safe CPU voice byte (opt_ea[6]) to take effect. */
thread_local bool g_in_save_dlc_validate = false;

void hook_world_sync_validate(ppu_context* ctx)
{
    if (g_in_save_dlc_validate) {
        ACV_LIFTED_FN(001C75E0)(ctx);
        drain_trampoline(ctx);
        return;
    }
    g_in_save_dlc_validate = true;
    struct Guard {
        ~Guard() { g_in_save_dlc_validate = false; }
    } guard;

    bool have_snapshot = false;
    uint32_t settings_ea = 0u;
    uint32_t ctrl_ea = 0u, opt_ea = 0u, ext_ea = 0u;
    uint8_t saved_ctrl[0x44]{};
    uint8_t saved_opt[0x0C]{};
    uint8_t saved_ext[0x0C]{};

    const uint32_t self_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint64_t saved_sp = ctx->gpr[1];
    if (guest_range(self_ea, 0x18u) &&
        saved_sp >= 0x00020000ull + 0x140ull &&
        saved_sp < kGuestAddrLimit) {
        const uint32_t holder_ea = vm_read32(self_ea + 0x14u);
        if (guest_range(holder_ea, 4u)) {
            const uint32_t vt = vm_read32(holder_ea);
            if (guest_range(vt, 4u)) {
                const uint32_t opd = vm_read32(vt);
                if (guest_range(opd, 8u)) {
                    const uint32_t fn = vm_read32(opd);
                    const uint32_t toc = vm_read32(opd + 4u);
                    if (fn >= 0x00010000u && fn < 0x01B00000u) {
                        PpuVolSave saved{};
                        save_ppu_volatiles(ctx, &saved);
                        const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
                        vm_write64(new_sp, saved_sp);
                        ctx->gpr[1] = new_sp;
                        ctx->gpr[2] = toc;
                        ctx->gpr[3] = holder_ea;
                        ctx->ctr    = fn;
                        ctx->lr     = 0x00010000ull;
                        ps3_indirect_call(ctx);
                        drain_trampoline(ctx);
                        const uint32_t doc_ea = static_cast<uint32_t>(ctx->gpr[3]);
                        restore_ppu_volatiles(ctx, saved);

                        if (guest_range(doc_ea, 0x54u)) {
                            settings_ea = doc_ea + 0x44u;
                            ctrl_ea = vm_read32(settings_ea + 0x04u);
                            opt_ea  = vm_read32(settings_ea + 0x08u);
                            ext_ea  = vm_read32(settings_ea + 0x0Cu);
                            if (guest_range(ctrl_ea, sizeof(saved_ctrl)) &&
                                guest_range(opt_ea,  sizeof(saved_opt)) &&
                                guest_range(ext_ea,  sizeof(saved_ext))) {
                                std::memcpy(saved_ctrl, vm_base + ctrl_ea, sizeof(saved_ctrl));
                                std::memcpy(saved_opt,  vm_base + opt_ea,  sizeof(saved_opt));
                                std::memcpy(saved_ext,  vm_base + ext_ea,  sizeof(saved_ext));
                                have_snapshot = true;
                            }
                        }
                    }
                }
            }
        }
    }

    ACV_LIFTED_FN(001C75E0)(ctx);
    drain_trampoline(ctx);

    if (have_snapshot &&
        guest_range(settings_ea, 0x10u) &&
        vm_read32(settings_ea + 0x04u) == ctrl_ea &&
        vm_read32(settings_ea + 0x08u) == opt_ea &&
        vm_read32(settings_ea + 0x0Cu) == ext_ea) {
        const uint8_t old_voice = saved_opt[6];
        const uint8_t new_voice = vm_read8(opt_ea + 6u);
        if (restore_clobbered_settings_preserve_voice(
                saved_ctrl, saved_opt, saved_ext,
                vm_base + ctrl_ea, vm_base + opt_ea, vm_base + ext_ea)) {
            std::fprintf(stderr,
                         "[acv-world] SaveDlcValidate(0x001C75E0): preserved controls/options "
                         "across DLC voice reset (cpu_voice %u -> %u)\n",
                         static_cast<unsigned>(old_voice),
                         static_cast<unsigned>(new_voice));
        }
    }
}

/* Virtual VersusBriefingScene::OnAction (0x0087B3A8, direct_callers=0).
 * r4==0 (Assembly) calls func_00442598(DesDoc) to clear DesDoc+0x08, whereas
 * r4==1 (AC Data) omits it. If DesDoc+0x08 is left non-zero from a prior visit,
 * DesDoc::StartLoad returns 0 immediately and DesignScene hangs forever behind
 * the loading overlay. Reset stale DesDoc before entering AC Data. */
void hook_versus_briefing_action(ppu_context* ctx)
{
    if (static_cast<uint32_t>(ctx->gpr[4]) == 1u &&
        guest_range(kGlobalDesDocPtr, 4u)) {
        const uint32_t desdoc_ea = vm_read32(kGlobalDesDocPtr);
        const uint64_t saved_sp  = ctx->gpr[1];
        if (guest_range(desdoc_ea, 0x10u) &&
            saved_sp >= 0x00020000ull + 0x140ull &&
            saved_sp < kGuestAddrLimit) {
            const uint32_t pre_state = vm_read32(desdoc_ea + 0x08u);
            if (pre_state != 0u) {
                PpuVolSave saved{};
                save_ppu_volatiles(ctx, &saved);
                const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
                vm_write64(new_sp, saved_sp);
                ctx->gpr[1] = new_sp;
                ctx->gpr[3] = desdoc_ea;
                ctx->lr     = 0x00010000ull;
                ACV_LIFTED_FN(00442598)(ctx);
                drain_trampoline(ctx);
                restore_ppu_volatiles(ctx, saved);
                const uint32_t post_state = vm_read32(desdoc_ea + 0x08u);
                std::fprintf(stderr,
                             "[acv-world] VersusBriefing(0x0087B3A8, r4=1 AC Data): reset stale "
                             "DesDoc 0x%08x (state %u -> %u)\n",
                             desdoc_ea, pre_state, post_state);
            }
        }
    }
    ACV_LIFTED_FN(0087B3A8)(ctx);
    drain_trampoline(ctx);
}

/* Virtual FlowObj::GetActiveDoc (X->vt[0], 0x001C3C54, direct_callers=0).
 * Arms S+0x98=1 BEFORE boot-time 0x0022F2F8 and CreateInitScene() ->
 * SquadMatchSessionInteraction(0x00F84C54) -> AcvMenuNetworkManager(0x00F29FC0)
 * permanently freeze SaveDoc* at mgr+0x43C30. Without this, mgr+0x43C30 stays
 * pinned to offline doc08 (Default Junk Midweight + default controls/voice)
 * for Mock Battles and Conquest/Territory sorties for the entire session.
 * Mirrors the exact 6-instruction lifted body so no game-module ABI change is needed. */
void hook_world_get_active_doc(ppu_context* ctx)
{
    const uint32_t x_ea = static_cast<uint32_t>(ctx->gpr[3]);
    if (g_world_cfg.enabled && guest_range(x_ea, 0xACu) &&
        vm_read32(x_ea + 0x04u) != 0u && vm_read32(x_ea + 0xA4u) == 0u) {
        vm_write32(x_ea + 0xA4u, 1u);
        std::fprintf(stderr,
                     "[acv-world] FlowObj::GetActiveDoc(0x001C3C54): armed S+0x98=1 "
                     "(X=0x%08x doc04=0x%08x)\n",
                     x_ea, vm_read32(x_ea + 0x04u));
        std::fflush(stderr);
    }
    const int32_t flag = guest_range(x_ea, 0xACu) ? static_cast<int32_t>(vm_read32(x_ea + 0xA4u)) : 0;
    ctx->gpr[0] = static_cast<uint64_t>(static_cast<uint32_t>(flag));
    ctx->crf[7] = static_cast<uint8_t>((flag < 0) ? 8 : (flag > 0) ? 4 : 2);
    ctx->gpr[3] = guest_range(x_ea, 0x0Cu)
                      ? static_cast<uint64_t>(vm_read32(x_ea + (flag != 0 ? 0x04u : 0x08u)))
                      : 0ull;
}

/* Virtual Title/Flow init (0x006DFDAC, direct_callers=0).
 * Calls 0x00777E74 -> 0x0097F5D8 which resets S+0x98=0 in v01.03.
 * Re-arm S+0x98=1 right after reset so Boot/WelcomeTips/Lobby all see online mode. */
void hook_world_title_flow_init(ppu_context* ctx)
{
    ACV_LIFTED_FN(006DFDAC)(ctx);
    drain_trampoline(ctx);
    arm_online_flag_from_global("TitleFlowInit(0x006DFDAC)");
}

/* Virtual WorldSortieScene::OnEnter (0x0082A2E4, direct_callers=0).
 * Re-arm S+0x98=1 before Mock Battle / Sortie Briefing checks it so
 * GetActiveDoc() stays on the active World Mode doc instead of splitting
 * Workshop (doc08) vs Briefing Assembly (doc04) into the default midweight. */
void hook_world_sortie_enter(ppu_context* ctx)
{
    arm_online_flag_from_global("WorldSortieEnter(0x0082A2E4)");
    ACV_LIFTED_FN(0082A2E4)(ctx);
    drain_trampoline(ctx);
}

/* Virtual LobbySceneManager::Enter (0x0088E368, direct_callers=0).
 * Calls 0x00777EA4 (builds online SetupJobs if S+0x98!=0) and 0x00778198
 * (selects online World Lobby vs ServerlessWorldMissionSelectScene). */
void hook_world_lobby_enter(ppu_context* ctx)
{
    arm_online_flag_from_global("LobbyEnter(0x0088E368)");
    if (g_world_cfg.trace) {
        const uint32_t x_ea = guest_range(kGlobalFlowObjPtr, 4u) ? vm_read32(kGlobalFlowObjPtr) : 0u;
        const uint32_t flag = (x_ea && guest_range(x_ea, 0xACu)) ? vm_read32(x_ea + 0xA4u) : 0u;
        std::fprintf(stderr,
                     "[acv-world] LobbySceneManager::Enter(0x0088E368, this=0x%08x) S+0x98=%u\n",
                     static_cast<uint32_t>(ctx->gpr[3]), flag);
    }
    ACV_LIFTED_FN(0088E368)(ctx);
    drain_trampoline(ctx);
}

/* Virtual SetupJob builder (0x009890A8, direct_callers=0). */
void hook_world_setup_job(ppu_context* ctx)
{
    if (g_world_cfg.enabled) {
        const uint32_t ctx_ea = static_cast<uint32_t>(ctx->gpr[3]);
        if (guest_range(ctx_ea, 8u)) {
            const uint32_t s_ea = vm_read32(ctx_ea + 4u);
            if (guest_range(s_ea, 0xA0u)) {
                const uint32_t prev = vm_read32(s_ea + 0x98u);
                if (prev == 0u) {
                    vm_write32(s_ea + 0x98u, 1u);
                    std::fprintf(stderr,
                                 "[acv-world] SetupJob(0x009890A8): re-armed online World Mode flag "
                                 "S+0x98 (S=0x%08x, 0 -> 1)\n",
                                 s_ea);
                }
                if (g_world_cfg.trace) {
                    std::fprintf(stderr,
                                 "[acv-world] SetupJob(0x009890A8) S=0x%08x S+0x98=%u\n",
                                 s_ea, vm_read32(s_ea + 0x98u));
                }
            }
        }
    }
    ACV_LIFTED_FN(009890A8)(ctx);
    drain_trampoline(ctx);
}

/* Virtual AcvServerInterface::Initialize (0x00FCF1E8, direct_callers=0). */
void hook_world_interface_init(ppu_context* ctx)
{
    if (g_world_cfg.trace) {
        std::fprintf(stderr,
                     "[acv-world] AcvServerInterface::Initialize(this=0x%08x, param=0x%08x)\n",
                     static_cast<uint32_t>(ctx->gpr[3]),
                     static_cast<uint32_t>(ctx->gpr[4]));
    }
    ACV_LIFTED_FN(00FCF1E8)(ctx);
    drain_trampoline(ctx);
    if (g_world_cfg.trace) {
        std::fprintf(stderr,
                     "[acv-world] AcvServerInterface::Initialize -> %u\n",
                     static_cast<uint32_t>(ctx->gpr[3]));
    }
}

/* Virtual AcvServerClient::Initialize (0x016F4F2C, vtable[2], direct_callers=0).
 * Overrides the stack-allocated login config struct at r4:
 *   +0x00 (0x1D): Gate hostname std::string
 *   +0x20 (u16):  Gate TCP port
 *   +0x24 (u32):  PublicKey.pem guest pointer
 *   +0x28 (u32):  PublicKey.pem byte length
 * AcvServerClient (0x0186AD40) deep-copies every field into its own heap buffers
 * before returning, so we temporarily patch r4 using a valid PPC64 stack frame
 * and restore the caller's original cfg bytes before returning to 0x00FCE6BC so
 * its Dinkumware std::string destructors free the exact original allocations. */
void hook_world_client_init(ppu_context* ctx)
{
    if (!g_world_cfg.enabled) {
        ACV_LIFTED_FN(016F4F2C)(ctx);
        drain_trampoline(ctx);
        return;
    }

    const uint32_t cfg_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint64_t saved_sp = ctx->gpr[1];
    const size_t host_len = g_world_cfg.gate_host.size();
    const size_t pem_len  = g_world_cfg.pubkey_pem.size();
    /* Leave 0x70 bytes at new_sp for PPC64 callee linkage/LR save area,
     * followed by 256 bytes for host string + PEM bytes. */
    const uint32_t frame_sz = static_cast<uint32_t>((0x70u + 256u + pem_len + 16u + 15u) & ~15u);

    if (!guest_range(cfg_ea, 0x80u) ||
        saved_sp < 0x00020000ull + frame_sz ||
        saved_sp >= kGuestAddrLimit) {
        std::fprintf(stderr,
                     "[acv-world] cannot override client config (cfg=0x%08x, sp=0x%08llx)\n",
                     cfg_ea, static_cast<unsigned long long>(saved_sp));
        ACV_LIFTED_FN(016F4F2C)(ctx);
        drain_trampoline(ctx);
        return;
    }

    if (g_world_cfg.trace) {
        const std::string orig_host = read_guest_dinkum_string(cfg_ea + 0x00u);
        const uint16_t orig_port    = vm_read16(cfg_ea + 0x20u);
        const uint32_t orig_pem_len = vm_read32(cfg_ea + 0x28u);
        const std::string orig_svc  = read_guest_dinkum_string(cfg_ea + 0x4Cu);
        const uint64_t orig_hdr     = vm_read64(cfg_ea + 0x70u);
        const uint32_t orig_78      = vm_read32(cfg_ea + 0x78u);
        const int32_t  orig_7c      = static_cast<int32_t>(vm_read32(cfg_ea + 0x7Cu));
        std::fprintf(stderr,
                     "[acv-world] stock cfg: host=\"%s\" port=%u pem=%uB svc=\"%s\" "
                     "hdr=0x%016llx f78=0x%08x f7c=%d\n",
                     orig_host.c_str(), static_cast<unsigned>(orig_port),
                     orig_pem_len, orig_svc.c_str(),
                     static_cast<unsigned long long>(orig_hdr), orig_78, orig_7c);
    }

    const uint64_t new_sp  = (saved_sp - frame_sz) & ~0xFull;
    if (!guest_range(new_sp, frame_sz)) {
        std::fprintf(stderr,
                     "[acv-world] guest stack range invalid for override (new_sp=0x%08llx, sz=%u)\n",
                     static_cast<unsigned long long>(new_sp), frame_sz);
        ACV_LIFTED_FN(016F4F2C)(ctx);
        drain_trampoline(ctx);
        return;
    }

    uint8_t saved_cfg[0x2Cu];
    std::memcpy(saved_cfg, vm_base + cfg_ea, sizeof(saved_cfg));

    struct CfgRestoreGuard {
        ppu_context* ctx;
        uint32_t     cfg_ea;
        uint64_t     saved_sp;
        const uint8_t* saved_cfg;
        size_t       saved_len;
        ~CfgRestoreGuard() {
            std::memcpy(vm_base + cfg_ea, saved_cfg, saved_len);
            ctx->gpr[1] = saved_sp;
        }
    } guard{ctx, cfg_ea, saved_sp, saved_cfg, sizeof(saved_cfg)};

    const uint32_t host_ea = static_cast<uint32_t>(new_sp + 0x70u);
    const uint32_t pem_ea  = static_cast<uint32_t>(new_sp + 0x170u);

    vm_write64(new_sp, saved_sp);
    std::memcpy(vm_base + host_ea, g_world_cfg.gate_host.data(), host_len);
    vm_base[host_ea + host_len] = 0u;
    std::memcpy(vm_base + pem_ea, g_world_cfg.pubkey_pem.data(), pem_len);
    vm_base[pem_ea + pem_len] = 0u;

    /* Preserve allocator pointer at cfg+0x00; replace string buffer/len/cap. */
    if (host_len <= 15u) {
        std::memset(vm_base + cfg_ea + 0x04u, 0, 16u);
        std::memcpy(vm_base + cfg_ea + 0x04u, g_world_cfg.gate_host.data(), host_len);
        vm_write32(cfg_ea + 0x14u, static_cast<uint32_t>(host_len));
        vm_write32(cfg_ea + 0x18u, 0xFu);
    } else {
        vm_write32(cfg_ea + 0x04u, host_ea);
        vm_write32(cfg_ea + 0x14u, static_cast<uint32_t>(host_len));
        vm_write32(cfg_ea + 0x18u, static_cast<uint32_t>(host_len | 0xFu));
    }
    vm_write8(cfg_ea + 0x1Cu, 0u);
    vm_write16(cfg_ea + 0x20u, g_world_cfg.gate_port);
    vm_write32(cfg_ea + 0x24u, pem_ea);
    vm_write32(cfg_ea + 0x28u, static_cast<uint32_t>(pem_len));

    ctx->gpr[1] = new_sp;
    std::fprintf(stderr,
                 "[acv-world] redirecting ACVSV Gate -> %s:%u (PublicKey.pem %zuB)\n",
                 g_world_cfg.gate_host.c_str(),
                 static_cast<unsigned>(g_world_cfg.gate_port),
                 pem_len);

    ACV_LIFTED_FN(016F4F2C)(ctx);
    drain_trampoline(ctx);

    if (g_world_cfg.trace) {
        std::fprintf(stderr,
                     "[acv-world] AcvServerClient::Initialize -> %u\n",
                     static_cast<uint32_t>(ctx->gpr[3]));
    }
}

/* Virtual AcvServerLogin::Tick (0x018B3730, direct_callers=0). */
void hook_world_login_tick(ppu_context* ctx)
{
    const uint32_t self_ea = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t pre_state = 0xFFFFFFFFu;
    if (g_world_cfg.trace && guest_range(self_ea, 0xC8u)) {
        pre_state = vm_read32(self_ea + 0x3Cu);
    }
    ACV_LIFTED_FN(018B3730)(ctx);
    drain_trampoline(ctx);
    if (g_world_cfg.trace && guest_range(self_ea, 0xC8u)) {
        const uint32_t post_state = vm_read32(self_ea + 0x3Cu);
        const uint32_t prev_logged = g_last_login_state.load(std::memory_order_relaxed);
        if (post_state != prev_logged || pre_state != post_state) {
            g_last_login_state.store(post_state, std::memory_order_relaxed);
            const uint32_t svc_status  = vm_read32(self_ea + 0x68u);
            const uint8_t  ticket_flag = vm_read8(self_ea + 0xC0u);
            const uint64_t session_id  = vm_read64(self_ea + 0x90u);
            const uint32_t game_ip     = vm_read32(self_ea + 0x98u);
            const uint16_t game_port   = vm_read16(self_ea + 0x9Cu);
            std::fprintf(stderr,
                         "[acv-world] Login_Tick state %u -> %u (svc=%u ticket=%u "
                         "session=0x%016llx game=%u.%u.%u.%u:%u)\n",
                         pre_state, post_state, svc_status,
                         static_cast<unsigned>(ticket_flag),
                         static_cast<unsigned long long>(session_id),
                         (game_ip >> 24) & 0xFFu, (game_ip >> 16) & 0xFFu,
                         (game_ip >> 8) & 0xFFu, game_ip & 0xFFu,
                         static_cast<unsigned>(game_port));
        }
    }
}

/* Defensive BulletParam (0x9C) / ExplodeParam (0x24) lookup via ACV's own
 * regulation.bnd param managers (func_00CD9AA8 / func_00CD8B38).
 *
 * When a World Mode server sends ACVItemData or PlayerShopForPartsLineupData
 * without optional F6 (BulletItem) or F7 (ExplodeData), ACV's unpackers leave
 * out+bp_off (0x9C) and out+exp_off (0x24) all zeros, which func_00FFD468 /
 * func_00FFEB9C copy directly into ServerPartsParamImpl+0x70 / +0x10C.
 * Because bp->type becomes 0 (BulletRigid) instead of 5 (Blade), 3 (Missile),
 * etc., Laser Blades spawn with beh74==NULL (no particles, no hitbox) and
 * explosive weapons lose their ExplodeParam.
 *
 * We backfill ONLY when the unpacked block is all zeros, preserving 100%
 * passthrough whenever a server supplies non-zero F6/F7 data. */
thread_local bool g_in_weapon_param_backfill = false;
std::atomic<uint32_t> g_server_bp_backfill_count{0u};
std::atomic<uint32_t> g_server_exp_backfill_count{0u};
std::atomic<uint32_t> g_save_heal_count{0u};

uint32_t lookup_guest_bullet_param(ppu_context* ctx, int32_t bul_id)
{
    if (bul_id <= 0) return 0u;
    const uint64_t saved_sp = ctx->gpr[1];
    if (saved_sp < 0x00020000ull + 0x140ull || saved_sp >= kGuestAddrLimit) return 0u;

    PpuVolSave saved{};
    save_ppu_volatiles(ctx, &saved);
    const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
    if (!guest_range(new_sp, 0x140u)) {
        restore_ppu_volatiles(ctx, saved);
        return 0u;
    }
    const uint32_t lookup_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, saved_sp);
    vm_write32(lookup_ea + 0x00u, 0u);
    vm_write32(lookup_ea + 0x04u, 0u);
    vm_write32(lookup_ea + 0x08u, 0u);
    vm_write32(lookup_ea + 0x0Cu, 0u);
    vm_write32(lookup_ea + 0x10u, static_cast<uint32_t>(bul_id));

    ctx->gpr[1] = new_sp;
    ctx->gpr[3] = lookup_ea;
    ctx->lr     = 0x00010000ull;
    ACV_LIFTED_FN(00CD9AA8)(ctx);
    drain_trampoline(ctx);
    const uint32_t res_ea = static_cast<uint32_t>(ctx->gpr[3]);
    restore_ppu_volatiles(ctx, saved);
    return guest_range(res_ea, kBulletParamSize) ? res_ea : 0u;
}

uint32_t lookup_guest_explode_param(ppu_context* ctx, int32_t exp_id)
{
    if (exp_id <= 0) return 0u;
    const uint64_t saved_sp = ctx->gpr[1];
    if (saved_sp < 0x00020000ull + 0x140ull || saved_sp >= kGuestAddrLimit) return 0u;

    PpuVolSave saved{};
    save_ppu_volatiles(ctx, &saved);
    const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
    if (!guest_range(new_sp, 0x140u)) {
        restore_ppu_volatiles(ctx, saved);
        return 0u;
    }
    const uint32_t lookup_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, saved_sp);
    vm_write32(lookup_ea + 0x00u, static_cast<uint32_t>(exp_id));
    vm_write32(lookup_ea + 0x04u, 0u);

    ctx->gpr[1] = new_sp;
    ctx->gpr[3] = lookup_ea;
    ctx->lr     = 0x00010000ull;
    ACV_LIFTED_FN(00CD8B38)(ctx);
    drain_trampoline(ctx);
    const uint32_t res_ea = static_cast<uint32_t>(ctx->gpr[3]);
    restore_ppu_volatiles(ctx, saved);
    return guest_range(res_ea, kExplodeParamSize) ? res_ea : 0u;
}

bool lookup_part_weapon_ids_from_db(ppu_context* ctx,
                                    uint8_t category,
                                    uint16_t parts_id,
                                    int32_t* bul_id_out,
                                    int32_t* exp_id_out)
{
    *bul_id_out = 0;
    *exp_id_out = 0;
    const uint32_t weapon_off = weapon_param_offset_for_category(category);
    if (weapon_off == 0u || category > 13u) return false;

    const uint64_t saved_sp = ctx->gpr[1];
    if (saved_sp < 0x00020000ull + 0x140ull || saved_sp >= kGuestAddrLimit) return false;

    PpuVolSave saved{};
    save_ppu_volatiles(ctx, &saved);
    const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
    if (!guest_range(new_sp, 0x140u)) {
        restore_ppu_volatiles(ctx, saved);
        return false;
    }
    vm_write64(new_sp, saved_sp);
    ctx->gpr[1] = new_sp;
    ctx->lr     = 0x00010000ull;
    ACV_LIFTED_FN(0044D220)(ctx);
    drain_trampoline(ctx);
    const uint32_t db_ea = static_cast<uint32_t>(ctx->gpr[3]);
    restore_ppu_volatiles(ctx, saved);

    if (!guest_range(db_ea, 0x28Cu + 14u * 12u)) return false;
    const uint32_t dir_ea = db_ea + 0x28Cu + static_cast<uint32_t>(category) * 12u;
    const uint32_t base   = vm_read32(dir_ea + 0x00u);
    const uint32_t stride = vm_read32(dir_ea + 0x04u);
    const uint32_t count  = vm_read32(dir_ea + 0x08u);
    if (stride < weapon_off + 0x14u || stride > 0x400u ||
        count == 0u || count > 1024u ||
        !guest_range(base, static_cast<uint64_t>(stride) * count)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t rec_ea = base + i * stride;
        if (vm_read16(rec_ea) == parts_id) {
            *bul_id_out = static_cast<int32_t>(vm_read32(rec_ea + weapon_off + 0x08u));
            *exp_id_out = static_cast<int32_t>(vm_read32(rec_ea + weapon_off + 0x10u));
            return true;
        }
    }
    return false;
}

bool resolve_holder_part_key(ppu_context* ctx,
                             uint32_t holder_ea,
                             uint8_t* category_out,
                             uint16_t* parts_id_out)
{
    *category_out = 0xFFu;
    *parts_id_out = 0u;
    if (!guest_range(holder_ea, 0x28u)) return false;
    const uint32_t vt = vm_read32(holder_ea);
    if (vt == kVtblPartHolderShop) {
        *parts_id_out = vm_read16(holder_ea + 0x14u);
        *category_out = vm_read8(holder_ea + 0x16u);
        return *category_out <= 13u;
    }
    if (vt != kVtblPartHolderOwned) return false;

    const uint64_t saved_sp = ctx->gpr[1];
    if (saved_sp < 0x00020000ull + 0x140ull || saved_sp >= kGuestAddrLimit) return false;

    PpuVolSave saved{};
    save_ppu_volatiles(ctx, &saved);
    const uint64_t new_sp = (saved_sp - 0x140ull) & ~0xFull;
    if (!guest_range(new_sp, 0x140u)) {
        restore_ppu_volatiles(ctx, saved);
        return false;
    }
    const uint32_t out_cat_ea = static_cast<uint32_t>(new_sp + 0x80ull);
    vm_write64(new_sp, saved_sp);
    vm_write8(out_cat_ea, 0xFFu);

    ctx->gpr[1] = new_sp;
    ctx->gpr[3] = out_cat_ea;
    ctx->gpr[4] = holder_ea + 0x10u;
    ctx->lr     = 0x00010000ull;
    ACV_LIFTED_FN(00442C6C)(ctx);
    drain_trampoline(ctx);
    const uint8_t cat = vm_read8(out_cat_ea);
    restore_ppu_volatiles(ctx, saved);

    *parts_id_out = vm_read16(holder_ea + 0x12u);
    *category_out = cat;
    return cat <= 13u;
}

void backfill_unpacked_server_item(ppu_context* ctx,
                                   uint32_t out_ea,
                                   uint32_t bp_off,
                                   uint32_t exp_off,
                                   const char* site)
{
    if (g_in_weapon_param_backfill) return;
    if (!guest_range(out_ea, exp_off + static_cast<uint32_t>(kExplodeParamSize))) return;

    const uint8_t  category   = vm_read8(out_ea + 0x0Cu);
    const uint32_t weapon_off = weapon_param_offset_for_category(category);
    if (weapon_off == 0u || !guest_range(out_ea, weapon_off + 0x14u)) return;

    uint8_t* const dst_bp  = vm_base + out_ea + bp_off;
    uint8_t* const dst_exp = vm_base + out_ea + exp_off;
    const bool need_bp  = is_all_zero_bytes(dst_bp,  kBulletParamSize);
    const bool need_exp = is_all_zero_bytes(dst_exp, kExplodeParamSize);
    if (!need_bp && !need_exp) return;

    g_in_weapon_param_backfill = true;
    struct Guard {
        ~Guard() { g_in_weapon_param_backfill = false; }
    } guard;

    const int32_t bul_id = static_cast<int32_t>(vm_read32(out_ea + weapon_off + 0x08u));
    const int32_t exp_id = static_cast<int32_t>(vm_read32(out_ea + weapon_off + 0x10u));
    const uint32_t src_bp_ea  = (need_bp  && bul_id > 0) ? lookup_guest_bullet_param(ctx, bul_id)  : 0u;
    const uint32_t src_exp_ea = (need_exp && exp_id > 0) ? lookup_guest_explode_param(ctx, exp_id) : 0u;
    if (src_bp_ea == 0u && src_exp_ea == 0u) return;

    const bool did_bp  = (src_bp_ea  != 0u);
    const bool did_exp = (src_exp_ea != 0u);
    backfill_missing_weapon_params(
        did_bp  ? dst_bp  : nullptr,
        did_exp ? dst_exp : nullptr,
        did_bp  ? (vm_base + src_bp_ea)  : nullptr,
        did_exp ? (vm_base + src_exp_ea) : nullptr);

    const uint32_t bp_n  = did_bp  ? (g_server_bp_backfill_count.fetch_add(1u, std::memory_order_relaxed) + 1u)
                                   : g_server_bp_backfill_count.load(std::memory_order_relaxed);
    const uint32_t exp_n = did_exp ? (g_server_exp_backfill_count.fetch_add(1u, std::memory_order_relaxed) + 1u)
                                   : g_server_exp_backfill_count.load(std::memory_order_relaxed);
    if (g_world_cfg.trace || (did_bp && bp_n == 1u) || (did_exp && exp_n == 1u)) {
        const uint16_t parts_id = vm_read16(out_ea);
        const uint32_t btype = did_bp ? vm_read32(out_ea + bp_off) : 0u;
        std::fprintf(stderr,
                     "[acv-world] %s: backfilled omitted server weapon params "
                     "(cat=%u pid=%u bul_id=%d type=%u exp_id=%d; totals bp=%u exp=%u)\n",
                     site, static_cast<unsigned>(category), static_cast<unsigned>(parts_id),
                     bul_id, btype, exp_id, bp_n, exp_n);
    }
}

void hook_world_get_item_data(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[5]);
    ACV_LIFTED_FN(016F3730)(ctx);
    drain_trampoline(ctx);
    if ((ctx->gpr[3] & 0xFFull) != 0ull) {
        backfill_unpacked_server_item(ctx, out_ea, 0x1D4u, 0x270u, "GetItemData(0x016F3730)");
    }
}

void hook_world_get_single_item_data(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[4]);
    ACV_LIFTED_FN(016F6FC8)(ctx);
    drain_trampoline(ctx);
    if ((ctx->gpr[3] & 0xFFull) != 0ull) {
        backfill_unpacked_server_item(ctx, out_ea, 0x1D4u, 0x270u, "GetSingleItemData(0x016F6FC8)");
    }
}

void hook_world_get_junk_shop_item(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[5]);
    ACV_LIFTED_FN(016F7020)(ctx);
    drain_trampoline(ctx);
    if ((ctx->gpr[3] & 0xFFull) != 0ull) {
        backfill_unpacked_server_item(ctx, out_ea, 0x354u, 0x3F0u, "GetJunkShopItem(0x016F7020)");
    }
}

void hook_world_get_parts_shop_item(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[5]);
    ACV_LIFTED_FN(016F704C)(ctx);
    drain_trampoline(ctx);
    if ((ctx->gpr[3] & 0xFFull) != 0ull) {
        backfill_unpacked_server_item(ctx, out_ea, 0x354u, 0x3F0u, "GetPartsShopItem(0x016F704C)");
    }
}

void hook_world_get_shop_single_item(ppu_context* ctx)
{
    const uint32_t out_ea = static_cast<uint32_t>(ctx->gpr[4]);
    ACV_LIFTED_FN(016F7078)(ctx);
    drain_trampoline(ctx);
    if ((ctx->gpr[3] & 0xFFull) != 0ull) {
        backfill_unpacked_server_item(ctx, out_ea, 0x354u, 0x3F0u, "GetShopSingleItem(0x016F7078)");
    }
}

/* Virtual PartHolder::SetServerPartsParam (0x01000440, direct_callers=0).
 * Mode-independent guard (active in Offline, Independent, and World Mode):
 * heals ServerPartsParamImpl objects whose embedded BulletParam (+0x70) or
 * ExplodeParam (+0x10C) was zeroed by an older online session (either still
 * all-zero, or poisoned in GPROG.DAT where func_00448148 / func_00448234
 * overwrote blade length/width or explosion radii with 0.0f). */
void hook_part_holder_set_server_param(ppu_context* ctx)
{
    const uint32_t holder_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t spp_ea    = static_cast<uint32_t>(ctx->gpr[4]);

    if (!g_in_weapon_param_backfill &&
        guest_range(holder_ea, 0x28u) &&
        guest_range(spp_ea, 0x134u) &&
        vm_read32(spp_ea) == kVtblServerPartsParamImpl) {
        uint8_t* const bp  = vm_base + spp_ea + 0x70u;
        uint8_t* const exp = vm_base + spp_ea + 0x10Cu;

        const bool bp_all_zero  = is_all_zero_bytes(bp, kBulletParamSize);
        const uint32_t bp_type  = bp_all_zero ? 0u : read_be32_buf(bp);
        const bool bp_poisoned  = !bp_all_zero && bp_type >= 1u && bp_type <= 11u &&
                                  (!(read_be_f32_buf(bp + 0x08u) > 0.0f) ||
                                   (bp_type == 5u && !(read_be_f32_buf(bp + 0x24u) > 0.0f)));
        const bool exp_all_zero = is_all_zero_bytes(exp, kExplodeParamSize);
        const bool exp_zero_rad = !exp_all_zero &&
                                  !(read_be_f32_buf(exp + 0x14u) > 0.0f) &&
                                  !(read_be_f32_buf(exp + 0x18u) > 0.0f);

        if (bp_all_zero || bp_poisoned || exp_all_zero || exp_zero_rad) {
            g_in_weapon_param_backfill = true;
            struct Guard {
                ~Guard() { g_in_weapon_param_backfill = false; }
            } guard;

            uint8_t  category = 0xFFu;
            uint16_t parts_id = 0u;
            int32_t  bul_id   = 0;
            int32_t  exp_id   = 0;
            if (resolve_holder_part_key(ctx, holder_ea, &category, &parts_id) &&
                lookup_part_weapon_ids_from_db(ctx, category, parts_id, &bul_id, &exp_id)) {
                bool healed = false;
                if (bul_id > 0 && (bp_all_zero || bp_poisoned)) {
                    const uint32_t src_bp_ea = lookup_guest_bullet_param(ctx, bul_id);
                    if (src_bp_ea != 0u) {
                        if (bp_all_zero) {
                            healed |= backfill_missing_weapon_params(bp, nullptr, vm_base + src_bp_ea, nullptr);
                        } else if (bp_poisoned) {
                            healed |= heal_poisoned_blade_bullet_param(bp, vm_base + src_bp_ea);
                        }
                    }
                }
                if (exp_id > 0 && (exp_all_zero || exp_zero_rad)) {
                    const uint32_t src_exp_ea = lookup_guest_explode_param(ctx, exp_id);
                    if (src_exp_ea != 0u) {
                        if (exp_all_zero) {
                            healed |= backfill_missing_weapon_params(nullptr, exp, nullptr, vm_base + src_exp_ea);
                        } else if (exp_zero_rad) {
                            healed |= heal_poisoned_explode_param(exp, vm_base + src_exp_ea);
                        }
                    }
                }
                if (healed) {
                    const uint32_t n = g_save_heal_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
                    if (g_world_cfg.trace || n <= 3u) {
                        std::fprintf(stderr,
                                     "[acv-world] SetServerPartsParam(0x01000440): healed weapon params "
                                     "(cat=%u pid=%u bul_id=%d exp_id=%d bp0=%d bp_pois=%d exp0=%d exp_rad0=%d; total=%u)\n",
                                     static_cast<unsigned>(category), static_cast<unsigned>(parts_id),
                                     bul_id, exp_id, bp_all_zero ? 1 : 0, bp_poisoned ? 1 : 0,
                                     exp_all_zero ? 1 : 0, exp_zero_rad ? 1 : 0, n);
                    }
                }
            }
        }
    }

    ACV_LIFTED_FN(01000440)(ctx);
    drain_trampoline(ctx);
}

} // namespace

bool world_guard_and_backup_savedata(WorldModeConfig& cfg, bool active_acvd)
{
    try {
        const char* save_root = std::getenv("PS3_SAVEDATA_ROOT");
        const std::string root_str = (save_root && save_root[0]) ? save_root : "./gamedata/savedata";
        const std::filesystem::path root_path = u8_to_path_world(root_str);
        const std::filesystem::path marker_path = root_path / "world_synced.marker";
        std::string bound_account, bound_host, bound_title;
        read_world_marker_fields(marker_path, bound_account, bound_host, &bound_title);
        const std::string want_title = active_acvd ? std::string("acvd") : std::string("acv");
        if (!bound_title.empty() && effective_marker_title(bound_title) != want_title) {
            std::fprintf(stderr,
                         "[acv-world] REFUSING to arm World Mode on foreign-title save slot (bound=%s, active=%s)\n",
                         bound_title.c_str(), want_title.c_str());
            cfg.enabled = false;
            g_world_cfg.enabled = false;
            return false;
        }
        const char* raw_account = std::getenv("ACV_WORLD_ACCOUNT");
        const std::string req_account = (raw_account && marker_account_valid(raw_account)) ? raw_account : "";
        const std::string req_host = marker_lower(cfg.gate_host);
        if (!bound_account.empty() &&
            (req_account.empty() || marker_lower(bound_account) != marker_lower(req_account))) {
            std::fprintf(stderr,
                         "[acv-world] REFUSING to arm World Mode on foreign/unbound save slot (bound=%s, active=%s)\n",
                         bound_account.c_str(), req_account.empty() ? "<unset>" : req_account.c_str());
            cfg.enabled = false;
            g_world_cfg.enabled = false;
            return false;
        }
        if (!bound_host.empty() && !req_host.empty() &&
            marker_lower(bound_host) != req_host) {
            std::fprintf(stderr,
                         "[acv-world] REFUSING to arm World Mode on foreign-host save slot (bound=%s, active=%s)\n",
                         bound_host.c_str(), req_host.c_str());
            cfg.enabled = false;
            g_world_cfg.enabled = false;
            return false;
        }
        std::string backup_path;
        const WorldBackupStatus bst = backup_world_savedata_ex(root_str, &backup_path);
        if (bst == WorldBackupStatus::BackedUp) {
            std::fprintf(stderr, "[acv-world] GPROG.DAT pre-session backup ready: %s\n",
                         backup_path.c_str());
        } else if (bst == WorldBackupStatus::NoSave) {
            /* Fresh/empty profile entering World Mode: still mark it World-synced. */
            write_world_synced_marker(root_path, active_acvd);
        } else {
            std::fprintf(stderr,
                         "[acv-world] ERROR: pre-session GPROG.DAT backup failed; REFUSING to arm World Mode to protect local save\n");
            cfg.enabled = false;
            g_world_cfg.enabled = false;
            return false;
        }
    } catch (...) {
        std::fprintf(stderr,
                     "[acv-world] ERROR: exception during pre-session GPROG.DAT backup; REFUSING to arm World Mode\n");
        cfg.enabled = false;
        g_world_cfg.enabled = false;
        return false;
    }
    return true;
}

void world_install_hooks()
{
    const auto& sku = overed::active_sku_for_title(overed::TitleId::Acv);
    if (!sku.hooks_ready) return;
    ensure_loaded();
    /* Mode-independent EBOOT bug fixes (active in Offline, Independent, and World Mode). */
    ppu_register_function(kAddrSaveDlcValidate,          hook_world_sync_validate);
    ppu_register_function(kAddrVersusBriefingAction,     hook_versus_briefing_action);
    ppu_register_function(kAddrPartHolderSetServerParam, hook_part_holder_set_server_param);
    if (!g_world_cfg.enabled) {
        return;
    }
    const bool active_acvd = (overed::active_title_from_env() == overed::TitleId::Acvd);
    if (!world_guard_and_backup_savedata(g_world_cfg, active_acvd)) {
        return;
    }
    std::fprintf(stderr,
                 "[acv-world] experimental World Mode enabled: gate=%s:%u trace=%d\n",
                 g_world_cfg.gate_host.c_str(),
                 static_cast<unsigned>(g_world_cfg.gate_port),
                 g_world_cfg.trace ? 1 : 0);
    ppu_register_function(kAddrFlowObjGetActiveDoc, hook_world_get_active_doc);
    ppu_register_function(kAddrTitleFlowInit,       hook_world_title_flow_init);
    ppu_register_function(kAddrWorldSortieEnter,  hook_world_sortie_enter);
    ppu_register_function(kAddrLobbyManagerEnter, hook_world_lobby_enter);
    ppu_register_function(kAddrSetupJobBuilder,   hook_world_setup_job);
    ppu_register_function(kAddrServerIfaceInit,         hook_world_interface_init);
    ppu_register_function(kAddrServerClientInit,        hook_world_client_init);
    ppu_register_function(kAddrServerGetItemData,       hook_world_get_item_data);
    ppu_register_function(kAddrServerGetSingleItemData, hook_world_get_single_item_data);
    ppu_register_function(kAddrServerGetJunkShopItem,   hook_world_get_junk_shop_item);
    ppu_register_function(kAddrServerGetPartsShopItem,  hook_world_get_parts_shop_item);
    ppu_register_function(kAddrServerGetShopSingleItem, hook_world_get_shop_single_item);
    if (g_world_cfg.trace) {
        ppu_register_function(kAddrLoginTick, hook_world_login_tick);
    }
}

#endif // ACV_WORLD_UNIT_TEST

} // namespace acv
