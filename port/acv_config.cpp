#include "acv_config.h"
#include "acv_input.h"
#include "acv_maintenance.h"
#include "overed_sku.h"
#include "overed_title.h"
#ifdef ACV_DIAGNOSTICS_RUNTIME
#include "acv_diagnostics.h"
#endif

#include <thread>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <locale>
#include <sstream>
#include <system_error>
#include <filesystem>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#else
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
#if defined(_MSC_VER)
#  pragma comment(lib, "advapi32.lib")
#endif
#endif

extern "C" void ps3_setenv(const char* name, const char* value);

namespace fs = std::filesystem;

namespace acv {

namespace {

#ifdef _WIN32
std::wstring utf8_to_wide_cfg(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8_cfg(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}
#endif

std::string path_to_u8(const fs::path& p)
{
#ifdef _WIN32
    return wide_to_utf8_cfg(p.native());
#else
    return p.native();
#endif
}

fs::path u8_to_path(const std::string& s)
{
#ifdef _WIN32
    return fs::path(utf8_to_wide_cfg(s));
#else
    return fs::path(s);
#endif
}

bool is_ascii_alpha(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_ascii_alnum(unsigned char c)
{
    return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

std::string to_lower_ascii(const std::string& s)
{
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string trim_ascii(const std::string& s)
{
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

bool is_reserved_name(const std::string& lower)
{
    if (lower == "default" || lower == "con" || lower == "prn" || lower == "aux" || lower == "nul")
        return true;
    if (lower.size() == 4 && (lower.rfind("com", 0) == 0 || lower.rfind("lpt", 0) == 0) &&
        lower[3] >= '1' && lower[3] <= '9')
        return true;
    return false;
}

std::string format_time(std::time_t t)
{
    if (t <= 0) return "Empty";
    std::tm tm_buf{};
#ifdef _WIN32
    if (localtime_s(&tm_buf, &t) != 0) return "Unknown";
#else
    if (!localtime_r(&t, &tm_buf)) return "Unknown";
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min);
    return buf;
}

std::time_t file_time_to_time_t(fs::file_time_type ft)
{
    using namespace std::chrono;
    auto sctp = time_point_cast<system_clock::duration>(
        ft - fs::file_time_type::clock::now() + system_clock::now());
    return system_clock::to_time_t(sctp);
}


const overed::TitleDescriptor& active_title_desc(const LauncherConfig& cfg)
{
    return overed::title_descriptor(cfg.save_title_is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
}

std::string effective_world_title(const std::string& raw)
{
    return to_lower_ascii(raw) == "acvd" ? std::string("acvd") : std::string("acv");
}

std::string world_binding_key(bool is_acvd, const std::string& acct_l, const std::string& host_l)
{
    return is_acvd ? ("acvd:" + acct_l + "@" + host_l) : (acct_l + "@" + host_l);
}

bool world_binding_key_matches_title(const std::string& key, bool is_acvd)
{
    const bool key_is_acvd = (key.rfind("acvd:", 0) == 0);
    return key_is_acvd == is_acvd;
}

// Marker reads are bounded and never follow a final symlink.
void read_world_marker_fields(const fs::path& marker, std::string& account, std::string& host,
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
            std::string key = trim_ascii(line.substr(0, eq));
            std::string val = trim_ascii(line.substr(eq + 1));
            if (key == "world_account" && validate_online_id(val)) account = val;
            if (key == "world_host" && validate_server_host(val)) host = to_lower_ascii(val);
            if (key == "world_title" && title_out) {
                const std::string tlo = to_lower_ascii(val);
                if (tlo == "acv" || tlo == "acvd") *title_out = tlo;
            }
        }
        start = end + 1;
    }
}

void inspect_profile_dir(SaveProfileInfo& info)
{
    info.has_save = false;
    info.world_synced = false;
    info.world_account.clear();
    info.world_host.clear();
    info.world_title.clear();
    info.pilot_name.clear();
    info.gprog_world_bound = false;
    info.money_au = 0;
    info.playtime_sec = 0.0f;
    info.online_pilot_name.clear();
    info.online_money_au = 0;
    info.online_playtime_sec = 0.0f;
    info.file_count = 0;
    info.total_bytes = 0;
    info.mtime = 0;
    info.mtime_str = "Empty";

    std::error_code ec;
    const fs::path info_path = u8_to_path(info.path);
    const auto root_st = fs::symlink_status(info_path, ec);
    if (ec || !fs::exists(root_st) || fs::is_symlink(root_st) || !fs::is_directory(root_st)) {
        info.display_name = info.is_default ? "Default" : info.id;
        return;
    }

    // Check explicit World Mode marker file (written on World Mode entry/backup).
    {
        std::error_code mk_ec;
        const auto mk_st = fs::symlink_status(info_path / "world_synced.marker", mk_ec);
        if (!mk_ec && fs::exists(mk_st) && !fs::is_symlink(mk_st) && fs::is_regular_file(mk_st)) {
            info.world_synced = true;
            read_world_marker_fields(info_path / "world_synced.marker",
                                     info.world_account, info.world_host, &info.world_title);
        }
    }
    // Also detect prior World Mode sessions via non-empty world_backups/ directory.
    if (!info.world_synced) {
        std::error_code bd_ec;
        const fs::path bdir = info_path / "world_backups";
        const auto bd_st = fs::symlink_status(bdir, bd_ec);
        if (!bd_ec && fs::exists(bd_st) && !fs::is_symlink(bd_st) && fs::is_directory(bd_st)) {
            for (const auto& be : fs::directory_iterator(bdir, bd_ec)) {
                if (bd_ec) break;
                std::error_code bst_ec;
                const auto bst = be.symlink_status(bst_ec);
                if (!bst_ec && !fs::is_symlink(bst) && fs::is_regular_file(bst)) {
                    const std::string bfn = to_lower_ascii(path_to_u8(be.path().filename()));
                    if (bfn.size() >= 4 && bfn.compare(bfn.size() - 4, 4, ".dat") == 0) {
                        info.world_synced = true;
                        break;
                    }
                }
            }
        }
    }

    fs::recursive_directory_iterator it(
        info_path, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code st_ec;
        auto st = it->symlink_status(st_ec);
        const std::string fn = to_lower_ascii(path_to_u8(it->path().filename()));
        if (!st_ec && fs::is_directory(st) && fn == "world_backups") {
            // Skip entire world_backups/ subtree (including nested pre_force_upload_* dirs).
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        if (!st_ec && fs::is_regular_file(st)) {
            // Ignore launcher bookkeeping marker when counting live save files.
            if (fn != "world_synced.marker") {
                info.file_count++;
                auto sz = it->file_size(st_ec);
                if (!st_ec) info.total_bytes += sz;
                auto wt = it->last_write_time(st_ec);
                if (!st_ec) {
                    std::time_t mt = file_time_to_time_t(wt);
                    if (mt > info.mtime) info.mtime = mt;
                }
                if (fn == "gprog.dat" || fn == "param.sfo" || (fn.size() >= 4 && fn.compare(fn.size() - 4, 4, ".dat") == 0)) {
                    info.has_save = true;
                }
            }
        }
        it.increment(ec);
    }
    if (info.has_save) {
        info.mtime_str = format_time(info.mtime);
        GprogSaveSummary gs;
        if (read_gprog_save_summary(info.path, gs) && gs.valid) {
            info.gprog_world_bound = gs.world_bound;
            info.online_pilot_name = gs.online_pilot;
            info.online_money_au = gs.online_au;
            info.online_playtime_sec = gs.online_playtime;
            const bool use_online =
                (gs.world_bound && !gs.online_pilot.empty() &&
                 (gs.offline_pilot.empty() || info.world_synced || gs.online_playtime >= gs.offline_playtime)) ||
                (gs.offline_pilot.empty() && !gs.online_pilot.empty());
            if (use_online) {
                info.pilot_name = gs.online_pilot;
                info.money_au = gs.online_au;
                info.playtime_sec = gs.online_playtime;
            } else {
                info.pilot_name = gs.offline_pilot;
                info.money_au = gs.offline_au;
                info.playtime_sec = gs.offline_playtime;
            }
        }
    }
    if (!info.pilot_name.empty()) {
        if (info.is_default || to_lower_ascii(info.id) == to_lower_ascii(info.pilot_name)) {
            info.display_name = info.pilot_name;
        } else {
            info.display_name = info.pilot_name + " (" + info.id + ")";
        }
    } else {
        info.display_name = info.is_default ? "Default" : info.id;
    }
}

bool is_path_strictly_inside(const fs::path& child, const fs::path& parent)
{
    std::error_code ec;
    fs::path cp = fs::weakly_canonical(child, ec);
    if (ec) return false;
    fs::path pp = fs::weakly_canonical(parent, ec);
    if (ec) return false;
    auto ci = cp.begin();
    auto pi = pp.begin();
    for (; pi != pp.end(); ++pi, ++ci) {
        if (ci == cp.end() || *ci != *pi) return false;
    }
    // Must be strictly inside (at least one component below parent)
    return ci != cp.end();
}

void init_default_servers(LauncherConfig& cfg)
{
    cfg.servers.clear();
    cfg.servers.push_back({
        "OFFLINE",
        NetMode::Offline,
        "",
        0,
        "Solo campaign & garage - no network",
        true
    });
    cfg.servers.push_back({
        "OVERED",
        NetMode::Overed,
        "v.overed.link",
        31313,
        "Accounts, Friends, World Beta & RPCS3",
        true
    });
    cfg.servers.push_back({
        "INDEPENDENT",
        NetMode::Independent,
        "v.overed.link",
        36100,
        "No login - instant Free Battle relay",
        true
    });
    cfg.servers.push_back({
        "CUSTOM / LAN",
        NetMode::Custom,
        cfg.custom_server_host,
        cfg.custom_server_port,
        "Self-hosted or LAN OveredLink server",
        true
    });
}

void sync_custom_server_preset(LauncherConfig& cfg)
{
    if (cfg.servers.size() >= 4) {
        cfg.servers[3].host = cfg.custom_server_host;
        cfg.servers[3].port = cfg.custom_server_port;
    }
}

#ifdef _WIN32
struct WinOwnerOnlySA {
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    WinOwnerOnlySA() {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return;
        DWORD need = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &need);
        if (need > 0 && need < 4096) {
            std::vector<unsigned char> buf(need);
            if (GetTokenInformation(tok, TokenUser, buf.data(), need, &need)) {
                auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
                LPWSTR sid_str = nullptr;
                if (ConvertSidToStringSidW(tu->User.Sid, &sid_str) && sid_str) {
                    std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid_str) + L")(A;;GA;;;SY)";
                    LocalFree(sid_str);
                    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                            sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
                        sa.nLength = sizeof(sa);
                        sa.lpSecurityDescriptor = sd;
                        sa.bInheritHandle = FALSE;
                    }
                }
            }
        }
        CloseHandle(tok);
    }
    ~WinOwnerOnlySA() { if (sd) LocalFree(sd); }
    LPSECURITY_ATTRIBUTES ptr() { return sd ? &sa : nullptr; }
};
#endif

bool write_file_atomic(const std::string& target_path, const std::string& data, std::string* err,
                       bool private_file = false)
{
    std::error_code ec;
    fs::path p = u8_to_path(target_path);
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }

    static std::atomic<uint64_t> s_tmp_seq{0};
    std::string tmp_path;

#ifndef _WIN32
    (void)private_file; /* POSIX always creates atomic temp files with mode 0600 */
    const unsigned long pid = static_cast<unsigned long>(getpid());
    int fd = -1;
    for (int attempt = 0; attempt < 32; attempt++) {
        uint64_t seq = s_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_path = target_path + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) break;
    }
    if (fd < 0) {
        if (err) *err = "Cannot create temporary config file";
        return false;
    }
    size_t written = 0;
    while (written < data.size()) {
        ssize_t n = write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path.c_str());
            if (err) *err = "Failed writing config file";
            return false;
        }
        written += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp_path.c_str());
        if (err) *err = "Failed syncing config file";
        return false;
    }
    if (rename(tmp_path.c_str(), target_path.c_str()) != 0) {
        unlink(tmp_path.c_str());
        if (err) *err = "Failed committing config file";
        return false;
    }
#else
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    const std::wstring dst_w = utf8_to_wide_cfg(target_path);
    std::wstring tmp_w;
    WinOwnerOnlySA owner_sa;
    LPSECURITY_ATTRIBUTES sa_ptr = private_file ? owner_sa.ptr() : nullptr;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 32; attempt++) {
        uint64_t seq = s_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_path = target_path + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        tmp_w = utf8_to_wide_cfg(tmp_path);
        h = CreateFileW(tmp_w.c_str(), GENERIC_WRITE, 0, sa_ptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot create temporary config file";
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, NULL) &&
              written == static_cast<DWORD>(data.size()) &&
              FlushFileBuffers(h);
    CloseHandle(h);
    BOOL moved = FALSE;
    if (ok) {
        for (int r = 0; r < 10; ++r) {
            if (MoveFileExW(tmp_w.c_str(), dst_w.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                moved = TRUE;
                break;
            }
            const DWORD le = GetLastError();
            if (le != ERROR_ACCESS_DENIED && le != ERROR_SHARING_VIOLATION) break;
            Sleep(30u * static_cast<DWORD>(r + 1));
        }
    }
    if (!ok || !moved) {
        DeleteFileW(tmp_w.c_str());
        if (err) *err = ok ? "Failed committing config file" : "Failed writing config file";
        return false;
    }
#endif
    return true;
}

void load_rpcn_account_file(LauncherConfig& cfg)
{
    if (cfg.rpcn_ini_path.empty()) return;
    std::ifstream in(u8_to_path(cfg.rpcn_ini_path));
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        std::string trimmed = trim_ascii(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';' || trimmed[0] == '[') continue;
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_ascii(line.substr(0, eq));
        std::string raw_val = line.substr(eq + 1);
        std::string val = trim_ascii(raw_val);
        if (key == "rpcn_username") {
            if (val.empty() || validate_online_id(val)) cfg.rpcn_username = val;
        } else if (key == "rpcn_password") {
            if (raw_val.empty() || validate_rpcn_password(raw_val)) cfg.rpcn_password = raw_val;
        } else if (key == "rpcn_email") {
            if (val.empty() || validate_email_basic(val)) cfg.rpcn_email = val;
        } else if (key == "rpcn_token") {
            if (val.empty() || validate_rpcn_token(val)) cfg.rpcn_token = val;
        } else if (key == "rpcn_cred_host") {
            if (!val.empty() && validate_server_host(val)) cfg.rpcn_cred_host = val;
        } else if (key == "rpcn_verified") {
            cfg.rpcn_verified = (val == "1" || val == "true" || val == "yes");
        }
    }
}

bool save_rpcn_account_file(const LauncherConfig& cfg, std::string* err)
{
    if (cfg.rpcn_ini_path.empty() || cfg.rpcn_env_creds) return true;
    const bool has_any = !cfg.rpcn_username.empty() || !cfg.rpcn_password.empty() ||
                         !cfg.rpcn_email.empty() || !cfg.rpcn_token.empty();
    std::error_code ec;
    if (!has_any && !fs::exists(u8_to_path(cfg.rpcn_ini_path), ec)) {
        return true;
    }
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "# Private OveredV RPCN account credentials (DO NOT SHARE THIS FILE)\n";
    oss << "[rpcn]\n";
    oss << "rpcn_username=" << cfg.rpcn_username << "\n";
    oss << "rpcn_password=" << cfg.rpcn_password << "\n";
    oss << "rpcn_email=" << cfg.rpcn_email << "\n";
    oss << "rpcn_token=" << cfg.rpcn_token << "\n";
    oss << "rpcn_cred_host=" << (cfg.rpcn_cred_host.empty() ? "v.overed.link" : cfg.rpcn_cred_host) << "\n";
    oss << "rpcn_verified=" << (cfg.rpcn_verified ? "1" : "0") << "\n";
    return write_file_atomic(cfg.rpcn_ini_path, oss.str(), err, /*private_file=*/true);
}

bool is_steam_deck_hardware()
{
#if defined(__linux__)
    static const bool s_is_deck_hw = []() {
        auto read_small = [](const char* path) -> std::string {
            std::ifstream f(path);
            if (!f.is_open()) return {};
            std::string s;
            std::getline(f, s);
            return to_lower_ascii(trim_ascii(s));
        };
        const std::string vendor = read_small("/sys/devices/virtual/dmi/id/sys_vendor");
        const std::string prod   = read_small("/sys/devices/virtual/dmi/id/product_name");
        return vendor == "valve" && (prod == "jupiter" || prod == "galileo");
    }();
    return s_is_deck_hw;
#else
    return false;
#endif
}

bool is_explicit_steam_deck_env()
{
    auto env_one = [](const char* k) {
        const char* v = std::getenv(k);
        return v && std::strcmp(v, "1") == 0;
    };
    return env_one("SteamDeck") || env_one("STEAM_DECK") || env_one("SteamGamepadUI") ||
           is_steam_deck_hardware();
}

} // namespace

std::string format_profile_save_badge(const SaveProfileInfo& prof)
{
    if (prof.world_synced)
        return prof.world_account.empty() ? "WORLD" : "WORLD: " + prof.world_account;
    return prof.has_save ? "INDEP" : "";
}

bool write_profile_world_marker(const std::string& profile_dir, const std::string& account,
                                const std::string& host, const std::string& title)
{
    const std::string t_in = to_lower_ascii(title);
    if ((!account.empty() && !validate_online_id(account)) ||
        (!host.empty() && !validate_server_host(host)) ||
        (!t_in.empty() && t_in != "acv" && t_in != "acvd")) return false;
    std::error_code ec;
    const fs::path root = u8_to_path(profile_dir);
    const auto rst = fs::symlink_status(root, ec);
    if (ec || fs::is_symlink(rst) || !fs::is_directory(rst)) return false;
    const fs::path marker = root / "world_synced.marker";
    const auto st = fs::symlink_status(marker, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return false;
    if (!ec && fs::exists(st) && (fs::is_symlink(st) || !fs::is_regular_file(st))) return false;
    std::string a, h, t;
    read_world_marker_fields(marker, a, h, &t);
    if (!account.empty()) a = account;
    if (!host.empty()) h = to_lower_ascii(host);
    if (t_in == "acvd") t = "acvd";
    else if (t_in == "acv" && !t.empty()) t = "acv";
    std::string data = "world_synced=1\n";
    if (!a.empty()) data += "world_account=" + a + "\n";
    if (!h.empty()) data += "world_host=" + h + "\n";
    if (!t.empty()) data += "world_title=" + t + "\n";
    return write_file_atomic(path_to_u8(marker), data, nullptr);
}

std::string active_world_account(const LauncherConfig& cfg)
{
    const auto ep = active_server_endpoint(cfg);
    std::string account;
    if (ep.mode == NetMode::Overed || (ep.mode == NetMode::Custom && ep.protocol == ServerProtocol::Rpcn))
        account = cfg.rpcn_username;
    else if (ep.mode == NetMode::Custom && ep.protocol == ServerProtocol::Psnr)
        account = cfg.online_id;
    return validate_online_id(account) ? account : "";
}

std::string active_world_host(const LauncherConfig& cfg)
{
    const auto mode = active_server_endpoint(cfg).mode;
    if (mode == NetMode::Overed) return active_title_desc(cfg).default_server_host;
    return mode == NetMode::Custom ? to_lower_ascii(cfg.world_server_host) : "";
}

void bind_world_profile_for_account(LauncherConfig& cfg, const std::string& account,
                                    const std::string& host, const std::string& profile_id)
{
    if (!validate_online_id(account)) return;
    if (profile_id != "default" && !validate_profile_name(profile_id)) return;
    const std::string acct_l = to_lower_ascii(account);
    const std::string host_l = (!host.empty() && validate_server_host(host)) ? to_lower_ascii(host) : "";
    cfg.world_profile_bindings[world_binding_key(cfg.save_title_is_acvd, acct_l, host_l)] = profile_id;
}

int find_world_profile_for_account(const LauncherConfig& cfg, const std::string& account,
                                   const std::string& host)
{
    if (account.empty()) return -1;
    const std::string want_acct = to_lower_ascii(account);
    const std::string want_host = to_lower_ascii(host);
    const std::string want_title = cfg.save_title_is_acvd ? std::string("acvd") : std::string("acv");

    // 1. Honor explicit persisted title-scoped binding first (S4) so restored
    //    World backups are never silently shadowed by "default" and ACV/ACVD never collide.
    auto try_binding_key = [&](const std::string& bkey) -> int {
        const auto bit = cfg.world_profile_bindings.find(bkey);
        if (bit == cfg.world_profile_bindings.end() || bit->second.empty()) return -1;
        for (size_t i = 0; i < cfg.profiles.size(); ++i) {
            const auto& p = cfg.profiles[i];
            if (p.id != bit->second) continue;
            if (!p.world_synced || to_lower_ascii(p.world_account) != want_acct) return -1;
            if (effective_world_title(p.world_title) != want_title) return -1;
            const std::string phost = to_lower_ascii(p.world_host);
            if (!want_host.empty() && !phost.empty() && phost != want_host) return -1;
            return static_cast<int>(i);
        }
        return -1;
    };
    if (!want_host.empty()) {
        const int bound = try_binding_key(world_binding_key(cfg.save_title_is_acvd, want_acct, want_host));
        if (bound >= 0) return bound;
    }
    if (const int bound_legacy = try_binding_key(world_binding_key(cfg.save_title_is_acvd, want_acct, "")); bound_legacy >= 0) {
        return bound_legacy;
    }

    // 2. Otherwise pick the best matching profile, preferring newer mtime and dedicated
    //    non-default slots over "default" on ties.
    auto better = [&](int cur, int cand) -> bool {
        if (cur < 0) return true;
        const auto& a = cfg.profiles[static_cast<size_t>(cur)];
        const auto& b = cfg.profiles[static_cast<size_t>(cand)];
        if (b.has_save != a.has_save) return b.has_save;
        if (b.mtime != a.mtime) return b.mtime > a.mtime;
        if (b.is_default != a.is_default) return !b.is_default;
        return false;
    };

    int exact_match = -1;
    int legacy_match = -1;
    for (size_t i = 0; i < cfg.profiles.size(); ++i) {
        const auto& p = cfg.profiles[i];
        if (!p.world_synced || to_lower_ascii(p.world_account) != want_acct) continue;
        if (effective_world_title(p.world_title) != want_title) continue;
        const std::string phost = to_lower_ascii(p.world_host);
        if (!want_host.empty() && phost == want_host) {
            if (better(exact_match, static_cast<int>(i))) exact_match = static_cast<int>(i);
        } else if (want_host.empty() || phost.empty()) {
            if (better(legacy_match, static_cast<int>(i))) legacy_match = static_cast<int>(i);
        }
    }
    return exact_match >= 0 ? exact_match : legacy_match;
}

bool auto_select_world_profile_for_account(LauncherConfig& cfg)
{
    if (!cfg.world_mode) return false;
    int idx = find_world_profile_for_account(cfg, active_world_account(cfg), active_world_host(cfg));
    if (idx < 0 || cfg.active_profile == cfg.profiles[static_cast<size_t>(idx)].id) return false;
    cfg.active_profile = cfg.profiles[static_cast<size_t>(idx)].id;
    return true;
}

std::string world_profile_id_for(const std::string& account, const std::string& host)
{
    auto sanitize = [](const std::string& raw, size_t max_len) {
        std::string out;
        for (unsigned char ch : raw) {
            if (std::isalnum(ch) || ch == '_' || ch == '-') {
                out.push_back(static_cast<char>(ch));
            } else {
                out.push_back('_');
            }
            if (out.size() >= max_len) break;
        }
        while (!out.empty() && (out.back() == '_' || out.back() == '-')) out.pop_back();
        return out;
    };
    const std::string acct = sanitize(account, 18);
    const std::string hlow = to_lower_ascii(host);
    std::string id = "world";
    if (!hlow.empty() && hlow != "v.overed.link" && hlow != "vd.overed.link") {
        const std::string hpart = sanitize(hlow, 8);
        if (!hpart.empty()) id += "_" + hpart;
    }
    if (!acct.empty()) id += "_" + acct;
    if (id.size() > 32) id.resize(32);
    while (!id.empty() && (id.back() == '_' || id.back() == '-')) id.pop_back();
    if (!validate_profile_name(id)) id = "world_slot";
    return id;
}

bool ensure_isolated_world_profile(LauncherConfig& cfg, const std::string& seed_profile_id,
                                   std::string* out_id, std::string* err)
{
    if (out_id) out_id->clear();
    const std::string acct = active_world_account(cfg);
    const std::string host = active_world_host(cfg);
    if (acct.empty()) {
        if (err) *err = "No active account for World save slot";
        return false;
    }
    const int existing = find_world_profile_for_account(cfg, acct, host);
    if (existing >= 0) {
        cfg.active_profile = cfg.profiles[static_cast<size_t>(existing)].id;
        if (out_id) *out_id = cfg.active_profile;
        return true;
    }
    std::string base = world_profile_id_for(acct, host);
    std::string target = base;
    for (int n = 2; n <= 99; ++n) {
        bool taken = false;
        for (const auto& p : cfg.profiles) {
            if (to_lower_ascii(p.id) == to_lower_ascii(target)) {
                taken = true;
                break;
            }
        }
        if (!taken) break;
        const std::string suf = "_" + std::to_string(n);
        std::string trimmed = base;
        if (trimmed.size() + suf.size() > 32) trimmed.resize(32 - suf.size());
        target = trimmed + suf;
    }
    bool ok = false;
    if (seed_profile_id.empty()) {
        ok = profile_create(cfg, target, err);
    } else {
        ok = profile_clone(cfg, seed_profile_id, target, err);
    }
    if (!ok) return false;
    const int tidx = active_profile_index(cfg);
    const std::string wtitle = cfg.save_title_is_acvd ? std::string("acvd") : std::string("acv");
    if (tidx < 0 || tidx >= static_cast<int>(cfg.profiles.size()) ||
        !write_profile_world_marker(cfg.profiles[static_cast<size_t>(tidx)].path, acct, host, wtitle)) {
        if (err) *err = "Failed to bind World Mode marker for profile '" + target + "'";
        return false;
    }
    profiles_refresh(cfg);
    bind_world_profile_for_account(cfg, acct, host, target);
    cfg.active_profile = target;
    if (out_id) *out_id = target;
    return true;
}

namespace {
bool find_gprog_file_in_profile(const fs::path& root, fs::path& out_gprog)
{
    out_gprog.clear();
    std::error_code ec;
    const auto root_st = fs::symlink_status(root, ec);
    if (ec || !fs::exists(root_st) || fs::is_symlink(root_st) || !fs::is_directory(root_st)) {
        return false;
    }
    auto check_save_file = [&](const fs::path& dir, const fs::path& file) -> bool {
        std::error_code sec;
        const auto dst = fs::symlink_status(dir, sec);
        if (sec || !fs::exists(dst) || fs::is_symlink(dst) || !fs::is_directory(dst)) return false;
        const auto fst = fs::symlink_status(file, sec);
        if (sec || !fs::exists(fst) || fs::is_symlink(fst) || !fs::is_regular_file(fst)) return false;
        const auto sz = fs::file_size(file, sec);
        return !sec && (sz == 0x16B38u || (sz >= 0x38510u && sz <= 16u * 1024u * 1024u));
    };
    fs::path gprog = root / "BLUS31194GAME20C8" / "GPROG.DAT";
    if (check_save_file(root / "BLUS31194GAME20C8", gprog)) {
        out_gprog = gprog;
        return true;
    }
    gprog = root / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
    if (check_save_file(root / "BLUS30516GAMEDAT0C8", gprog)) {
        out_gprog = gprog;
        return true;
    }
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (ec) break;
        std::error_code sec;
        const auto st = entry.symlink_status(sec);
        if (sec || fs::is_symlink(st) || !fs::is_directory(st)) continue;
        const std::string dname = to_lower_ascii(path_to_u8(entry.path().filename()));
        if (dname == "world_backups") continue;
        fs::path cand = entry.path() / "GPROG.DAT";
        if (check_save_file(entry.path(), cand)) {
            out_gprog = cand;
            return true;
        }
    }
    return false;
}

bool prepare_gprog_for_offline_to_online_upload(const fs::path& gprog_path, std::string* err)
{
    std::error_code ec;
    const auto st = fs::symlink_status(gprog_path, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        if (err) *err = "GPROG.DAT not found in target World slot";
        return false;
    }
    const auto sz = fs::file_size(gprog_path, ec);
    if (ec || sz < 0x38510u || sz > 16u * 1024u * 1024u) {
        if (err) *err = "GPROG.DAT size out of expected bounds";
        return false;
    }
    std::vector<unsigned char> data(static_cast<size_t>(sz));
    {
        std::ifstream in(gprog_path, std::ios::in | std::ios::binary);
        if (!in.is_open() || !in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(sz))) {
            if (err) *err = "Failed reading GPROG.DAT for upload preparation";
            return false;
        }
    }
    // 1. Clear the 8-byte World sync timestamp @ 0x1D028..0x1D02F so ACV treats this copy
    //    as an unsynced local save ready for offline->online upload (1073 -> 1145 -> 1144).
    std::memset(data.data() + 0x1D028u, 0, 8u);

    // 2. If the offline pilot block (0x27728) has an empty name while the online block
    //    (0x074B0) holds pilot data, mirror name (64 B), Au (4 B), and playtime (4 B) into
    //    the offline block so ACV uploads the real pilot name & Au instead of blanks.
    const bool off_name_empty = (data[0x27728u] == 0u && data[0x27729u] == 0u);
    const bool on_name_present = (data[0x074B0u] != 0u || data[0x074B1u] != 0u);
    if (off_name_empty && on_name_present) {
        std::memcpy(data.data() + 0x27728u, data.data() + 0x074B0u, 64u);
        std::memcpy(data.data() + 0x27768u, data.data() + 0x074F0u, 4u);
        std::memcpy(data.data() + 0x27770u, data.data() + 0x074F8u, 4u);
    }

    static std::atomic<uint64_t> s_gprog_tmp_seq{0};
    const uint64_t seq = s_gprog_tmp_seq.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    const fs::path tmp = gprog_path.parent_path() /
                         ("GPROG.DAT." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp");
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Failed creating temporary prepared World GPROG.DAT";
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(sz), &written, nullptr) &&
              written == static_cast<DWORD>(sz) &&
              FlushFileBuffers(h);
    CloseHandle(h);
    // Atomic replace without ever unlinking live GPROG.DAT beforehand.
    if (!ok || !MoveFileExW(tmp.c_str(), gprog_path.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        if (err) *err = "Failed atomically replacing prepared World GPROG.DAT";
        return false;
    }
    return true;
#else
    const unsigned long pid = static_cast<unsigned long>(getpid());
    const fs::path tmp = gprog_path.parent_path() /
                         ("GPROG.DAT." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp");
    const std::string tmp_s = tmp.native();
    const int fd = open(tmp_s.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (err) *err = "Failed creating temporary prepared World GPROG.DAT";
        return false;
    }
    size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_s.c_str());
            if (err) *err = "Failed writing prepared World GPROG.DAT";
            return false;
        }
        if (n == 0) {
            close(fd);
            unlink(tmp_s.c_str());
            if (err) *err = "Short write preparing World GPROG.DAT";
            return false;
        }
        written += static_cast<size_t>(n);
    }
    const int sync_rc = fsync(fd);
    const int close_rc = close(fd);
    if (sync_rc != 0 || close_rc != 0) {
        unlink(tmp_s.c_str());
        if (err) *err = "Failed syncing prepared World GPROG.DAT";
        return false;
    }
    if (rename(tmp_s.c_str(), gprog_path.c_str()) != 0) {
        unlink(tmp_s.c_str());
        if (err) *err = "Failed replacing prepared World GPROG.DAT";
        return false;
    }
    const int dfd = open(gprog_path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
    return true;
#endif
}

bool backup_profile_save_files(const fs::path& src_root, const fs::path& backup_dir, std::string* err)
{
    std::error_code ec;
    fs::create_directories(backup_dir, ec);
    if (ec) {
        if (err) *err = "Failed creating World backup folder";
        return false;
    }
    bool copied_gprog = false;
    fs::recursive_directory_iterator it(src_root, ec);
    if (ec) {
        if (err) *err = "Failed scanning existing World save for backup";
        return false;
    }
    fs::recursive_directory_iterator end;
    while (it != end) {
        std::error_code sec;
        const auto st = it->symlink_status(sec);
        if (sec) {
            if (err) *err = "Failed inspecting file during World save backup";
            return false;
        }
        const fs::path rel = fs::relative(it->path(), src_root, sec);
        if (sec || rel.empty()) {
            if (err) *err = "Failed resolving relative path during World save backup";
            return false;
        }
        const std::string first_comp = to_lower_ascii(path_to_u8(rel.begin()->filename()));
        if (fs::is_directory(st) && first_comp == "world_backups") {
            it.disable_recursion_pending();
            it.increment(ec);
            if (ec) {
                if (err) *err = "Failed traversing World save during backup";
                return false;
            }
            continue;
        }
        if (!fs::is_symlink(st) && fs::is_regular_file(st)) {
            const std::string fn = to_lower_ascii(path_to_u8(it->path().filename()));
            if (first_comp != "world_backups" && fn != "world_synced.marker") {
                const fs::path dst = backup_dir / rel;
                fs::create_directories(dst.parent_path(), sec);
                if (sec) {
                    if (err) *err = "Failed creating directory inside World save backup";
                    return false;
                }
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, sec);
                if (sec) {
                    if (err) *err = "Failed backing up existing World save";
                    return false;
                }
                if (fn == "gprog.dat") copied_gprog = true;
            }
        }
        it.increment(ec);
        if (ec) {
            if (err) *err = "Failed scanning existing World save for backup";
            return false;
        }
    }
    if (!copied_gprog) {
        if (err) *err = "Existing World save backup did not capture GPROG.DAT";
        return false;
    }
    return true;
}
} // namespace

bool validate_profile_gprog_for_force_upload(const LauncherConfig& cfg,
                                             const std::string& src_profile_id,
                                             std::string* err)
{
    int src_idx = -1;
    for (size_t i = 0; i < cfg.profiles.size(); ++i) {
        if (cfg.profiles[i].id == src_profile_id) {
            src_idx = static_cast<int>(i);
            break;
        }
    }
    if (src_idx < 0) {
        if (err) *err = "Source save profile '" + src_profile_id + "' not found";
        return false;
    }
    const fs::path src_root = u8_to_path(cfg.profiles[static_cast<size_t>(src_idx)].path);
    fs::path src_gprog;
    if (!find_gprog_file_in_profile(src_root, src_gprog)) {
        if (err) *err = "Selected save profile has no GPROG.DAT to upload";
        return false;
    }
    std::error_code ec;
    const auto st = fs::symlink_status(src_gprog, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        if (err) *err = "Source GPROG.DAT is missing or not a regular file";
        return false;
    }
    const auto sz = fs::file_size(src_gprog, ec);
    if (ec || sz < 0x38510u || sz > 16u * 1024u * 1024u) {
        if (err) *err = "Source GPROG.DAT size is invalid (" + std::to_string(sz) + " bytes)";
        return false;
    }
    std::ifstream in(src_gprog, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        if (err) *err = "Cannot open source GPROG.DAT for reading";
        return false;
    }
    // Verify readability through at least the standard GPROG.DAT header + WORG magic @ 0x7500.
    std::vector<unsigned char> head(0x7510u);
    if (!in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()))) {
        if (err) *err = "Failed reading source GPROG.DAT";
        return false;
    }
    if (std::memcmp(head.data() + 0x7500u, "WORG", 4u) != 0) {
        if (err) *err = "Source GPROG.DAT failed structural check (missing WORG header)";
        return false;
    }
    return true;
}

bool prepare_world_slot_for_force_upload(LauncherConfig& cfg, const std::string& src_profile_id,
                                         std::string* out_id, std::string* err)
{
    if (out_id) out_id->clear();
    const std::string acct = active_world_account(cfg);
    const std::string host = active_world_host(cfg);
    if (acct.empty() || host.empty()) {
        if (err) *err = "Sign in to an OveredV/World account first";
        return false;
    }
    int src_idx = -1;
    for (size_t i = 0; i < cfg.profiles.size(); ++i) {
        if (cfg.profiles[i].id == src_profile_id) {
            src_idx = static_cast<int>(i);
            break;
        }
    }
    if (src_idx < 0) {
        if (err) *err = "Source save profile '" + src_profile_id + "' not found";
        return false;
    }
    const fs::path src_root = u8_to_path(cfg.profiles[static_cast<size_t>(src_idx)].path);
    fs::path src_gprog;
    if (!find_gprog_file_in_profile(src_root, src_gprog)) {
        if (err) *err = "Selected save profile has no GPROG.DAT to upload";
        return false;
    }

    const int existing = find_world_profile_for_account(cfg, acct, host);
    std::string target_id;
    fs::path target_root;

    if (existing < 0) {
        // Fresh isolated World slot cloned from src_profile_id (src stays 100% untouched).
        if (!ensure_isolated_world_profile(cfg, src_profile_id, &target_id, err)) return false;
        const int tidx = active_profile_index(cfg);
        if (tidx < 0 || tidx >= static_cast<int>(cfg.profiles.size())) {
            if (err) *err = "Isolated World profile vanished after creation";
            return false;
        }
        target_root = u8_to_path(cfg.profiles[static_cast<size_t>(tidx)].path);
    } else {
        target_id = cfg.profiles[static_cast<size_t>(existing)].id;
        target_root = u8_to_path(cfg.profiles[static_cast<size_t>(existing)].path);
        const bool same_slot = (target_id == src_profile_id);

        // Always back up the existing World slot before replacing/modifying it — even if
        // GPROG.DAT is missing or damaged so sibling PAINT.DAT / DESDOC.DAT are never lost.
        const std::time_t now_t = std::time(nullptr);
        char ts[32];
        std::snprintf(ts, sizeof(ts), "%lld", static_cast<long long>(now_t));
        const fs::path backup_dir = target_root / "world_backups" / (std::string("pre_force_upload_") + ts);
        fs::path existing_gprog;
        if (find_gprog_file_in_profile(target_root, existing_gprog)) {
            if (!backup_profile_save_files(target_root, backup_dir, err)) return false;
        } else {
            // Preserve any non-backup files (e.g. PAINT.DAT / DESDOC.DAT) when GPROG is missing.
            std::error_code b_ec;
            bool copied_any = false;
            for (fs::recursive_directory_iterator it(target_root, b_ec), end; !b_ec && it != end; it.increment(b_ec)) {
                std::error_code ie;
                const std::string nm = to_lower_ascii(path_to_u8(it->path().filename()));
                if (nm == "world_backups" || nm == "world_synced.marker") {
                    if (it->is_directory(ie)) it.disable_recursion_pending();
                    continue;
                }
                const auto st = it->symlink_status(ie);
                if (ie || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
                const fs::path rel = fs::relative(it->path(), target_root, ie);
                if (ie || rel.empty()) continue;
                const fs::path dst = backup_dir / rel;
                fs::create_directories(dst.parent_path(), ie);
                if (ie) { if (err) *err = "Failed backing up existing World slot"; return false; }
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, ie);
                if (ie) { if (err) *err = "Failed backing up existing World slot"; return false; }
                copied_any = true;
            }
            if (b_ec && !copied_any) {
                if (err) *err = "Failed scanning existing World slot before backup";
                return false;
            }
        }

        if (!same_slot) {
            // Clear existing save files inside the isolated World slot (preserving world_backups/),
            // then copy src_profile_id's save files in cleanly (src stays completely untouched).
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(target_root, ec)) {
                if (ec) break;
                const std::string name = to_lower_ascii(path_to_u8(entry.path().filename()));
                if (name == "world_backups" || name == "world_synced.marker") continue;
                std::error_code rec;
                fs::remove_all(entry.path(), rec);
            }
            std::error_code rec_ec;
            for (fs::recursive_directory_iterator it(src_root, fs::directory_options::skip_permission_denied, rec_ec), end;
                 !rec_ec && it != end; it.increment(rec_ec)) {
                std::error_code sec;
                const auto st = it->symlink_status(sec);
                if (sec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
                const fs::path rel = fs::relative(it->path(), src_root, sec);
                if (sec || rel.empty()) continue;
                const std::string first_comp = to_lower_ascii(path_to_u8(rel.begin()->filename()));
                const std::string fn = to_lower_ascii(path_to_u8(it->path().filename()));
                if (first_comp == "world_backups" || fn == "world_synced.marker") continue;
                const fs::path dst = target_root / rel;
                fs::create_directories(dst.parent_path(), sec);
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, sec);
                if (sec) {
                    if (err) *err = "Failed copying local save into World slot";
                    return false;
                }
            }
            if (rec_ec) {
                if (err) *err = "Failed reading source save directory during Force Upload prep";
                return false;
            }
        }
        const std::string wtitle = cfg.save_title_is_acvd ? std::string("acvd") : std::string("acv");
        if (!write_profile_world_marker(path_to_u8(target_root), acct, host, wtitle)) {
            if (err) *err = "Failed writing World Mode marker";
            return false;
        }
    }

    fs::path target_gprog;
    if (!find_gprog_file_in_profile(target_root, target_gprog)) {
        if (err) *err = "Prepared World slot is missing GPROG.DAT";
        return false;
    }
    if (!prepare_gprog_for_offline_to_online_upload(target_gprog, err)) return false;

    profiles_refresh(cfg);
    bind_world_profile_for_account(cfg, acct, host, target_id);
    cfg.active_profile = target_id;
    if (out_id) *out_id = target_id;
    return true;
}

WorldSaveGuardResult evaluate_world_save_launch_guard(const LauncherConfig& cfg,
                                                      bool server_record_known_found)
{
    WorldSaveGuardResult r;
    const auto mode = active_server_endpoint(cfg).mode;
    if (!cfg.world_mode || mode == NetMode::Offline || mode == NetMode::Independent) return r;
    r.active_account = active_world_account(cfg);
    r.active_world_host = active_world_host(cfg);
    r.server_record_known_found = server_record_known_found;
    const int idx = active_profile_index(cfg);
    const SaveProfileInfo empty;
    const auto& p = idx >= 0 ? cfg.profiles[static_cast<size_t>(idx)] : empty;
    r.active_profile_has_save = p.has_save;
    r.save_bound_account = p.world_account;
    const int existing = find_world_profile_for_account(cfg, r.active_account, r.active_world_host);
    auto set_existing = [&]() {
        if (existing >= 0) {
            const auto& ep = cfg.profiles[static_cast<size_t>(existing)];
            r.existing_world_profile_id = ep.id;
            r.existing_world_profile_name = ep.display_name;
            r.existing_world_has_save = ep.has_save;
        }
    };
    const bool any_other_local_save = [&]() {
        for (size_t i = 0; i < cfg.profiles.size(); ++i) {
            if (static_cast<int>(i) == idx) continue;
            if (cfg.profiles[i].has_save && !cfg.profiles[i].world_synced) return true;
        }
        return false;
    }();
    const std::string want_title = cfg.save_title_is_acvd ? std::string("acvd") : std::string("acv");
    if (p.world_synced && effective_world_title(p.world_title) != want_title) {
        r.kind = WorldSaveGuardKind::ForeignWorldSave;
        set_existing();
    } else if (p.world_synced && !p.world_account.empty() &&
        (r.active_account.empty() || to_lower_ascii(p.world_account) != to_lower_ascii(r.active_account) ||
         (!p.world_host.empty() && !r.active_world_host.empty() &&
          to_lower_ascii(p.world_host) != to_lower_ascii(r.active_world_host)))) {
        r.kind = WorldSaveGuardKind::ForeignWorldSave;
        set_existing();
    } else if (p.world_synced && !p.world_account.empty() &&
               to_lower_ascii(p.world_account) == to_lower_ascii(r.active_account) &&
               (p.world_host.empty() || r.active_world_host.empty() ||
                to_lower_ascii(p.world_host) == to_lower_ascii(r.active_world_host))) {
        if (!p.has_save && (server_record_known_found || any_other_local_save)) {
            /* Bound World slot exists on disk but has NO GPROG.DAT yet (empty slot from
             * an aborted setup or fresh machine): never silently drop the player into a
             * blank Lv1 save when they have a local save or an existing server record. */
            r.kind = WorldSaveGuardKind::NewMachineServerOverwrite;
            set_existing();
        }
        return r;
    } else if (existing >= 0 && existing != idx) {
        set_existing();
        if (!r.existing_world_has_save && p.has_save && !p.world_synced) {
            /* Existing bound World slot is empty while active slot has a real local save:
             * give the user explicit Copy / Force Upload / Blank choices instead of blindly
             * switching to an empty slot. */
            r.kind = WorldSaveGuardKind::FirstBindFromIndep;
        } else {
            r.kind = WorldSaveGuardKind::SwitchToExistingWorldSave;
        }
    } else if (p.world_synced && p.world_account.empty()) {
        return r;
    } else if (p.has_save && !p.world_synced) {
        /* Existing offline/RPCS3/[INDEP] save: NEVER silently overwrite or bind in-place;
         * offer isolated per-account World slot creation (fresh, copy, or force upload)
         * so the user's local/default save remains completely untouched. */
        r.kind = WorldSaveGuardKind::FirstBindFromIndep;
    } else if (!p.has_save && !r.active_account.empty() &&
               (server_record_known_found || any_other_local_save)) {
        /* No local GPROG.DAT in active profile, but either the server already holds a World
         * record for this account (new PC) or another local profile has save data. */
        r.kind = WorldSaveGuardKind::NewMachineServerOverwrite;
    }
    return r;
}

bool is_steam_deck_env()
{
    if (is_explicit_steam_deck_env()) return true;
    const char* gs = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
    return gs && gs[0] != '\0';
}

bool read_gprog_save_summary(const std::string& profile_dir, GprogSaveSummary& out)
{
    out = {};
    if (profile_dir.empty()) return false;

    fs::path gprog;
    if (!find_gprog_file_in_profile(u8_to_path(profile_dir), gprog)) return false;

    std::error_code sz_ec;
    const auto gprog_sz = fs::file_size(gprog, sz_ec);
    if (sz_ec) return false;

    auto decode_utf16be = [](const unsigned char* buf, size_t max_bytes) -> std::string {
        std::string name;
        for (size_t i = 0; i + 1u < max_bytes; i += 2u) {
            const uint16_t ch = static_cast<uint16_t>((static_cast<uint16_t>(buf[i]) << 8) | buf[i + 1u]);
            if (ch == 0u) break;
            if (ch >= 0x20u && ch <= 0x7Eu) {
                name.push_back(static_cast<char>(ch));
            } else if (ch >= 0xFF01u && ch <= 0xFF5Eu) {
                name.push_back(static_cast<char>(ch - 0xFEE0u));
            } else if (ch == 0x3000u) {
                name.push_back(' ');
            }
        }
        return trim_ascii(name);
    };

    std::ifstream in(gprog, std::ios::in | std::ios::binary);
    if (!in.is_open()) return false;

    /* ACVD (BLUS31194) GPROG.DAT = 0x16B38 bytes: online Au @ 0x14, offline Au @ 0x18;
     * pilot name in sibling SETTING.DAT @ 0x00 (fallback to AC name in DESIGN.DAT @ 0x08). */
    if (gprog_sz == 0x16B38u) {
        unsigned char hdr[0x20] = {};
        if (!in.read(reinterpret_cast<char*>(hdr), sizeof(hdr)) ||
            in.gcount() != static_cast<std::streamsize>(sizeof(hdr))) {
            return false;
        }
        const uint32_t on_au = (static_cast<uint32_t>(hdr[0x14]) << 24) |
                               (static_cast<uint32_t>(hdr[0x15]) << 16) |
                               (static_cast<uint32_t>(hdr[0x16]) << 8)  |
                                static_cast<uint32_t>(hdr[0x17]);
        const uint32_t off_au = (static_cast<uint32_t>(hdr[0x18]) << 24) |
                                (static_cast<uint32_t>(hdr[0x19]) << 16) |
                                (static_cast<uint32_t>(hdr[0x1A]) << 8)  |
                                 static_cast<uint32_t>(hdr[0x1B]);
        auto read_sibling_utf16 = [&](const char* fname, std::streamoff off) -> std::string {
            const fs::path sp = gprog.parent_path() / fname;
            std::error_code sec;
            const auto st = fs::symlink_status(sp, sec);
            if (sec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return {};
            std::ifstream sf(sp, std::ios::in | std::ios::binary);
            if (!sf.is_open()) return {};
            unsigned char sb[64] = {};
            sf.seekg(off, std::ios::beg);
            if (!sf.read(reinterpret_cast<char*>(sb), sizeof(sb))) return {};
            return decode_utf16be(sb, sizeof(sb));
        };
        std::string pilot = read_sibling_utf16("SETTING.DAT", 0x00);
        if (pilot.empty()) pilot = read_sibling_utf16("DESIGN.DAT", 0x08);
        const float acvd_pt = read_acvd_playtime_sidecar(profile_dir);
        out.offline_pilot = pilot;
        out.offline_au = (off_au > 0u) ? off_au : on_au;
        out.offline_playtime = acvd_pt;
        out.online_au = on_au;
        out.online_playtime = acvd_pt;
        out.world_bound = false;
        out.valid = true;
        return true;
    }

    auto read_block = [&](std::streamoff base_off, std::string& name_out,
                          uint32_t& au_out, float& pt_out) -> bool {
        constexpr size_t kChunkLen = 0x4C;
        unsigned char buf[kChunkLen] = {};
        in.clear();
        in.seekg(base_off, std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(kChunkLen)) ||
            in.gcount() != static_cast<std::streamsize>(kChunkLen)) {
            return false;
        }
        name_out = decode_utf16be(buf, 64u);
        au_out = (static_cast<uint32_t>(buf[0x40]) << 24) |
                 (static_cast<uint32_t>(buf[0x41]) << 16) |
                 (static_cast<uint32_t>(buf[0x42]) << 8)  |
                  static_cast<uint32_t>(buf[0x43]);
        const uint32_t pt_bits = (static_cast<uint32_t>(buf[0x48]) << 24) |
                                 (static_cast<uint32_t>(buf[0x49]) << 16) |
                                 (static_cast<uint32_t>(buf[0x4A]) << 8)  |
                                  static_cast<uint32_t>(buf[0x4B]);
        float pt = 0.0f;
        std::memcpy(&pt, &pt_bits, sizeof(pt));
        pt_out = (std::isfinite(pt) && pt > 0.0f && pt < 1.0e9f) ? pt : 0.0f;
        return true;
    };

    // Offline block (0x27728..0x27774) and Online block (0x074B0..0x074FC).
    if (!read_block(0x27728, out.offline_pilot, out.offline_au, out.offline_playtime)) return false;
    (void)read_block(0x074B0, out.online_pilot, out.online_au, out.online_playtime);

    // World sync timestamp @ 0x1D028 (BE u64).
    unsigned char ts_buf[8] = {};
    in.clear();
    in.seekg(0x1D028, std::ios::beg);
    if (in.read(reinterpret_cast<char*>(ts_buf), 8) && in.gcount() == 8) {
        uint64_t ts = 0;
        for (int i = 0; i < 8; ++i) ts = (ts << 8) | static_cast<uint64_t>(ts_buf[i]);
        out.sync_ts = ts;
        out.world_bound = (ts != 0u);
    }
    out.valid = true;
    return true;
}

bool read_gprog_pilot_info(const std::string& profile_dir, std::string& pilot_name,
                           uint32_t& money_au, float& playtime_sec)
{
    pilot_name.clear();
    money_au = 0;
    playtime_sec = 0.0f;
    GprogSaveSummary gs;
    if (!read_gprog_save_summary(profile_dir, gs) || !gs.valid) return false;
    const bool use_online =
        (gs.world_bound && !gs.online_pilot.empty() &&
         (gs.offline_pilot.empty() || gs.online_playtime >= gs.offline_playtime)) ||
        (gs.offline_pilot.empty() && !gs.online_pilot.empty());
    if (use_online) {
        pilot_name = gs.online_pilot;
        money_au = gs.online_au;
        playtime_sec = gs.online_playtime;
    } else {
        pilot_name = gs.offline_pilot;
        money_au = gs.offline_au;
        playtime_sec = gs.offline_playtime;
    }
    return true;
}

float read_acvd_playtime_sidecar(const std::string& profile_dir)
{
    if (profile_dir.empty()) return 0.0f;
    std::error_code ec;
    const fs::path p = fs::path(reinterpret_cast<const char8_t*>(profile_dir.c_str())) /
                       "overedv_playtime.txt";
    const auto st = fs::symlink_status(p, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return 0.0f;
    std::ifstream in(p, std::ios::in);
    if (!in.is_open()) return 0.0f;
    double secs = 0.0;
    if (!(in >> secs) || !std::isfinite(secs) || secs <= 0.0 || secs >= 1.0e9) return 0.0f;
    return static_cast<float>(secs);
}

bool add_acvd_playtime_sidecar(const std::string& profile_dir, double delta_sec)
{
    if (profile_dir.empty() || !std::isfinite(delta_sec) || delta_sec <= 0.0 || delta_sec > 86400.0 * 30.0) {
        return false;
    }
    std::error_code ec;
    const fs::path dir = fs::path(reinterpret_cast<const char8_t*>(profile_dir.c_str()));
    fs::create_directories(dir, ec);
    if (ec) return false;
    const fs::path p = dir / "overedv_playtime.txt";
    const auto st = fs::symlink_status(p, ec);
    if (!ec && fs::exists(st) && fs::is_symlink(st)) return false;

    const double prev = static_cast<double>(read_acvd_playtime_sidecar(profile_dir));
    const double total = prev + delta_sec;
    if (!std::isfinite(total) || total <= 0.0 || total >= 1.0e9) return false;

    const fs::path tmp = dir / "overedv_playtime.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::out | std::ios::trunc);
        if (!out.is_open()) return false;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.1f\n", total);
        out << buf;
        out.flush();
        if (!out.good()) return false;
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        std::error_code ec2;
        fs::remove(p, ec2);
        ec.clear();
        fs::rename(tmp, p, ec);
        if (ec) {
            fs::remove(tmp, ec2);
            return false;
        }
    }
    return true;
}

std::string make_unique_profile_name(const LauncherConfig& cfg, const std::string& base_name,
                                     const std::string& suffix)
{
    std::string clean;
    for (char c : base_name) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (is_ascii_alnum(uc) || c == '_' || c == '-') {
            if (clean.empty() && !is_ascii_alnum(uc)) continue;
            clean.push_back(c);
        } else if (c == ' ' && !clean.empty() && clean.back() != '_') {
            clean.push_back('_');
        }
    }
    while (!clean.empty() && (clean.back() == '_' || clean.back() == '-')) clean.pop_back();
    if (clean.empty() || is_reserved_name(to_lower_ascii(clean))) {
        clean = "Pilot";
    }

    auto exists_ci = [&](const std::string& cand) {
        const std::string lc = to_lower_ascii(cand);
        for (const auto& p : cfg.profiles) {
            if (to_lower_ascii(p.id) == lc) return true;
        }
        return false;
    };

    const size_t max_base = (suffix.size() < 28u) ? (28u - suffix.size()) : 4u;
    if (clean.size() > max_base) clean.resize(max_base);
    std::string cand = clean + suffix;
    if (validate_profile_name(cand) && !exists_ci(cand)) {
        return cand;
    }
    for (int n = 2; n <= 999; ++n) {
        const std::string num = std::to_string(n);
        const size_t lim = (suffix.size() + num.size() < 32u) ? (32u - suffix.size() - num.size()) : 1u;
        std::string pref = clean;
        if (pref.size() > lim) pref.resize(lim);
        cand = pref + suffix + num;
        if (validate_profile_name(cand) && !exists_ci(cand)) {
            return cand;
        }
    }
    return "Pilot_world";
}

bool validate_profile_name(const std::string& name, std::string* err)
{
    if (name.empty() || name.size() > 32) {
        if (err) *err = "Name must be 1-32 characters";
        return false;
    }
    if (!is_ascii_alnum(static_cast<unsigned char>(name[0]))) {
        if (err) *err = "Name must start with a letter or digit";
        return false;
    }
    for (char c : name) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(is_ascii_alnum(uc) || c == '_' || c == '-')) {
            if (err) *err = "Use only letters, digits, '_' or '-'";
            return false;
        }
    }
    if (is_reserved_name(to_lower_ascii(name))) {
        if (err) *err = "Reserved profile name";
        return false;
    }
    return true;
}

bool validate_online_id(const std::string& id, std::string* err)
{
    if (id.size() < 3 || id.size() > 16) {
        if (err) *err = "Online ID must be 3-16 characters";
        return false;
    }
    if (!is_ascii_alpha(static_cast<unsigned char>(id[0]))) {
        if (err) *err = "Online ID must start with a letter";
        return false;
    }
    for (char c : id) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(is_ascii_alnum(uc) || c == '_' || c == '-')) {
            if (err) *err = "Online ID allows letters, digits, '_' or '-'";
            return false;
        }
    }
    return true;
}

bool validate_rpcn_password(const std::string& pass, std::string* err)
{
    if (pass.size() < 4 || pass.size() > 64) {
        if (err) *err = "Password must be 4-64 characters";
        return false;
    }
    for (char c : pass) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc >= 0x7F) {
            if (err) *err = "Password allows printable ASCII characters only";
            return false;
        }
    }
    return true;
}

bool validate_email_basic(const std::string& email, std::string* err)
{
    if (email.size() < 5 || email.size() > 128) {
        if (err) *err = "Email must be 5-128 characters";
        return false;
    }
    size_t at = email.find('@');
    if (at == std::string::npos || at == 0 || at + 3 >= email.size() || email.find('@', at + 1) != std::string::npos) {
        if (err) *err = "Enter a valid email address (e.g. pilot@example.com)";
        return false;
    }
    size_t dot = email.find('.', at + 1);
    if (dot == std::string::npos || dot == at + 1 || dot + 1 >= email.size()) {
        if (err) *err = "Email domain must contain a '.' (e.g. pilot@example.com)";
        return false;
    }
    for (char c : email) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc <= 0x20 || uc >= 0x7F) {
            if (err) *err = "Email cannot contain spaces or control characters";
            return false;
        }
    }
    return true;
}

bool validate_server_host(const std::string& host, std::string* err)
{
    if (host.empty() || host.size() > 128) {
        if (err) *err = "Host must be 1-128 characters";
        return false;
    }
    if (host.front() == '-' || host.back() == '-' || host.front() == '.' || host.back() == '.' ||
        host.find("..") != std::string::npos) {
        if (err) *err = "Invalid hostname syntax";
        return false;
    }
    for (char c : host) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok) {
            if (err) *err = "Host must contain letters, digits, '.' or '-' only";
            return false;
        }
    }
    return true;
}

bool validate_world_pubkey_path(const std::string& path, std::string* err)
{
    if (path.size() > 512) {
        if (err) *err = "Path must be at most 512 characters";
        return false;
    }
    for (unsigned char c : path) {
        if (c < 0x20 || c == 0x7F) {
            if (err) *err = "Path contains invalid control characters";
            return false;
        }
    }
    if (to_lower_ascii(trim_ascii(path)).rfind("builtin:", 0) == 0) {
        if (err) *err = "Reserved builtin: key identifier is not allowed for custom servers";
        return false;
    }
    return true;
}

const char* server_protocol_label(ServerProtocol proto)
{
    return (proto == ServerProtocol::Rpcn) ? "RPCN (TLS)" : "PSNR (Relay)";
}

bool validate_rpcn_token(const std::string& tok, std::string* err)
{
    if (tok.size() > 64) {
        if (err) *err = "Token must be at most 64 characters";
        return false;
    }
    for (unsigned char c : tok) {
        if (c <= 0x20 || c >= 0x7f) {
            if (err) *err = "Token must contain printable non-whitespace ASCII only";
            return false;
        }
    }
    return true;
}

bool is_official_overed_host(const std::string& host)
{
    std::string h = to_lower_ascii(trim_ascii(host));
    while (!h.empty() && h.back() == '.') h.pop_back();
    if (h == "overed.link") return true;
    static constexpr const char kSuffix[] = ".overed.link";
    constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
    return h.size() > kSuffixLen &&
           h.compare(h.size() - kSuffixLen, kSuffixLen, kSuffix) == 0;
}

bool is_local_or_rfc1918_host(const std::string& host)
{
    std::string h = to_lower_ascii(trim_ascii(host));
    while (!h.empty() && h.back() == '.') h.pop_back();
    if (h == "localhost" || h == "::1" || h == "[::1]") return true;
    /* Strict dotted-quad decimal parser: rejects octal leading zeros (e.g. 010.1.1.1). */
    unsigned oct[4] = {};
    size_t pos = 0;
    for (int i = 0; i < 4; ++i) {
        if (pos >= h.size()) return false;
        size_t start = pos;
        while (pos < h.size() && h[pos] >= '0' && h[pos] <= '9') ++pos;
        size_t len = pos - start;
        if (len == 0 || len > 3 || (len > 1 && h[start] == '0')) return false;
        unsigned v = 0;
        for (size_t k = start; k < pos; ++k) v = v * 10u + static_cast<unsigned>(h[k] - '0');
        if (v > 255u) return false;
        oct[i] = v;
        if (i < 3) {
            if (pos >= h.size() || h[pos] != '.') return false;
            ++pos;
        }
    }
    if (pos != h.size()) return false;
    if (oct[0] == 127 || oct[0] == 10) return true;
    if (oct[0] == 192 && oct[1] == 168) return true;
    if (oct[0] == 172 && oct[1] >= 16 && oct[1] <= 31) return true;
    if (oct[0] == 169 && oct[1] == 254) return true;
    return false;
}

ActiveServerEndpoint active_server_endpoint(const LauncherConfig& cfg)
{
    ActiveServerEndpoint ep;
    int sidx = cfg.active_server_idx;
    if (sidx < 0 || sidx >= static_cast<int>(cfg.servers.size())) sidx = 0;
    const NetMode m = cfg.servers.empty() ? NetMode::Offline : cfg.servers[static_cast<size_t>(sidx)].mode;
    ep.mode = m;
    switch (m) {
    case NetMode::Overed:
        ep.protocol = ServerProtocol::Rpcn;
        ep.mode_tag = "OVERED";
        ep.host = "v.overed.link";
        ep.port = 31313;
        ep.insecure_tls = false; /* ALWAYS strict Let's Encrypt verification for official OVERED */
        break;
    case NetMode::Independent:
        ep.protocol = ServerProtocol::Psnr;
        ep.mode_tag = "INDEPENDENT";
        ep.host = "v.overed.link";
        ep.port = 36100;
        ep.insecure_tls = false;
        break;
    case NetMode::Custom:
        ep.protocol = cfg.custom_server_proto;
        ep.mode_tag = "CUSTOM";
        ep.host = cfg.custom_server_host.empty() ? std::string("127.0.0.1") : cfg.custom_server_host;
        ep.port = (cfg.custom_server_port >= 1 && cfg.custom_server_port <= 65535)
                      ? cfg.custom_server_port
                      : (cfg.custom_server_proto == ServerProtocol::Rpcn ? 31313 : 36100);
        /* Always enforce strict TLS on official *.overed.link (incl. trailing dot);
         * auto-allow self-signed certs on loopback/RFC1918 LAN. */
        ep.insecure_tls = is_official_overed_host(ep.host)
                              ? false
                              : (cfg.custom_insecure_tls || is_local_or_rfc1918_host(ep.host));
        break;
    case NetMode::Offline:
    default:
        ep.protocol = ServerProtocol::Psnr;
        ep.mode_tag = "OFFLINE";
        ep.host.clear();
        ep.port = 0;
        ep.insecure_tls = false;
        break;
    }
    return ep;
}

bool parse_port_strict(const std::string& s, int min_port, int max_port, int& out)
{
    if (s.empty() || s.size() > 5) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    errno = 0;
    char* endp = nullptr;
    long v = std::strtol(s.c_str(), &endp, 10);
    if (errno != 0 || !endp || *endp != '\0') return false;
    if (v < min_port || v > max_port) return false;
    out = static_cast<int>(v);
    return true;
}

const char* rsx_scale_label(int scale)
{
    switch (scale) {
    case 150: return "1080p";
    case 200: return "1440p";
    case 300: return "4K";
    case 100:
    default:  return "720p";
    }
}

const char* rsx_aa_label(int aa)
{
    switch (aa) {
    case 1:  return "FXAA";
    case 2:  return "SMAA";
    default: return "OFF";
    }
}

const char* rsx_outfilter_label(int filter)
{
    switch (filter) {
    case 1:  return "Sharp (Bicubic)";
    case 2:  return "FSR 1.0";
    case 3:  return "CAS Sharpen";
    default: return "Bilinear";
    }
}

const char* rsx_aniso_label(int aniso)
{
    switch (aniso) {
    case 4:  return "4x";
    case 8:  return "8x";
    case 16: return "16x";
    default: return "Auto";
    }
}

const char* window_mode_label(int mode)
{
    switch (mode) {
    case 1:  return "Borderless";
    case 2:  return "Fullscreen";
    default: return "Windowed";
    }
}

const char* window_mode_to_ini(int mode)
{
    switch (mode) {
    case 1:  return "borderless";
    case 2:  return "fullscreen";
    default: return "windowed";
    }
}

const char* graphics_preset_label(int preset)
{
    switch (preset) {
    case kGraphicsPresetSteamDeck: return "Steam Deck";
    case kGraphicsPresetBalanced:  return "Balanced";
    case kGraphicsPresetHigh:      return "High";
    default:                       return "Custom";
    }
}

const char* shadow_scale_label(int scale)
{
    switch (scale) {
    case 50:  return "50%";
    case 200: return "200%";
    default:  return "100%";
    }
}

const char* performance_mode_label(int mode, bool is_acvd)
{
    switch (mode) {
    case 1:  return is_acvd ? "Fast (No Velocity)" : "Fast (No Cast Shadows)";
    case 2:  return "Max FPS (Minimal VFX)";
    default: return "Full (Shadows + VFX)";
    }
}

const char* detail_level_label(int level)
{
    switch (level) {
    case 1:  return "HIGH (1.5x)";
    case 2:  return "MAX (2.0x)";
    default: return "VANILLA";
    }
}

std::string mip_bias_label(int bias)
{
    const int b = std::clamp(bias, -100, 100);
    char buf[16];
    if (b == 0) return "0.00";
    std::snprintf(buf, sizeof(buf), "%c%d.%02d", b < 0 ? '-' : '+', std::abs(b) / 100, std::abs(b) % 100);
    return buf;
}

std::string display_index_label(int index)
{
    if (!valid_display_index(index) || index < 0) return "Auto";
    return std::to_string(index + 1);
}

const char* perf_overlay_label(int level)
{
    switch (level) {
    case kPerfOverlayFps:      return "FPS";
    case kPerfOverlayCompact:  return "Compact";
    case kPerfOverlayDetailed: return "Detailed";
    default:                   return "Off";
    }
}

const char* perf_overlay_to_ini(int level)
{
    switch (level) {
    case kPerfOverlayFps:      return "fps";
    case kPerfOverlayCompact:  return "compact";
    case kPerfOverlayDetailed: return "detailed";
    default:                   return "off";
    }
}

int perf_overlay_from_ini(const char* s)
{
    if (!s || !*s) return kPerfOverlayOff;
    const std::string lv = to_lower_ascii(trim_ascii(s));
    if (lv == "1" || lv == "fps" || lv == "minimal" || lv == "simple") return kPerfOverlayFps;
    if (lv == "2" || lv == "compact" || lv == "medium")                return kPerfOverlayCompact;
    if (lv == "3" || lv == "detailed" || lv == "full" || lv == "all")  return kPerfOverlayDetailed;
    return kPerfOverlayOff;
}

bool valid_window_mode(int mode)       { return mode >= 0 && mode <= 2; }
bool valid_window_res(int res)         { return res >= 0 && res <= 3; }
bool valid_ui_scale(int scale)         { return scale == 90 || scale == 100 || scale == 115 || scale == 125; }
static std::string normalize_ui_language_code(const std::string& raw)
{
    std::string lv = to_lower_ascii(trim_ascii(raw));
    for (char& ch : lv) if (ch == '_') ch = '-';
    if (lv == "zh-cn" || lv == "zh-hans" || lv == "zh-sg" || lv == "zh" || lv == "cn" || lv == "chs") {
        return "zh-CN";
    }
    return "en";
}
bool valid_display_index(int index)    { return index >= -1 && index <= 15; }
bool valid_shadow_scale(int scale)     { return scale == 50 || scale == 100 || scale == 200; }
bool valid_mip_bias(int bias)          { return bias >= -100 && bias <= 100 && bias % 25 == 0; }
bool valid_graphics_preset(int preset) { return preset >= 0 && preset <= 3; }
bool valid_perf_overlay(int level)     { return level >= kPerfOverlayOff && level <= kPerfOverlayDetailed; }
bool valid_geometry_threads(int threads) { return threads >= -1 && threads <= 8; }

const char* window_res_label(int res)
{
    switch (res) {
    case 1:  return "1600x900";
    case 2:  return "1920x1080";
    case 3:  return "2560x1440";
    default: return "Auto (1280x720)";
    }
}

void window_res_dimensions(int res, int& out_w, int& out_h)
{
    switch (res) {
    case 1:  out_w = 1600; out_h = 900;  return;
    case 2:  out_w = 1920; out_h = 1080; return;
    case 3:  out_w = 2560; out_h = 1440; return;
    default: out_w = 1280; out_h = 720;  return;
    }
}

std::string sanitize_single_line_device_name(const std::string& raw, size_t max_len)
{
    std::string out;
    out.reserve(std::min(raw.size(), max_len));
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\0' || c < 0x20u) continue;
        out.push_back(static_cast<char>(c));
        if (out.size() >= max_len) break;
    }
    return trim_ascii(out);
}

void config_reset_all_settings(LauncherConfig& cfg)
{
    // Preserve save profiles, active_profile, World bindings, online_id, server selection & RPCN credentials.
    cfg.rsx_scale = 100;
    cfg.rsx_aa = 0;
    cfg.rsx_outfilter = 0;
    cfg.aspect_mode = 0;
    cfg.fov_offset = 0;
    config_set_window_mode(cfg, 0);
    cfg.window_res = 0;
    cfg.display_index = -1;
    cfg.gpu_adapter.clear();
    cfg.ui_scale = 100;
    cfg.vsync = 1;
    apply_graphics_preset(cfg, is_steam_deck_env() ? kGraphicsPresetSteamDeck : kGraphicsPresetBalanced);
    cfg.perf_overlay = kPerfOverlayOff;
    cfg.fps_60 = false;
    cfg.fps_90 = false;
    cfg.fps_120 = false;
    cfg.master_volume = 100;
    cfg.audio_device.clear();
    cfg.audio_lag_blocks = 2;
    cfg.mute_unfocused = false;
    cfg.preferred_controller.clear();
    cfg.rumble_enabled = true;
    cfg.stick_deadzone = 15;
    cfg.spurs_boost = 4;
    cfg.geometry_threads = -1;
    cfg.skip_menu_on_boot = false;
    cfg.skip_boot_nags = true;
    cfg.check_updates = true;
    cfg.scan_tint = 0;
    cfg.screen_distortion = 0;
    cfg.performance_mode = 0;
    cfg.detail_level = 0;
    cfg.discord_rpc = true;
    cfg.share_map_region = true;
    cfg.acv_voice_language = "auto";
    cfg.acv_text_language = "auto";
    cfg.acvd_voice_language = "auto";
    cfg.acvd_text_language = "auto";
    const bool on_deck = is_steam_deck_env();
    cfg.kbm_enabled = !on_deck;
    cfg.kbm_preset = 0;
    cfg.pad_keys_custom.clear();
    cfg.active_control_scheme = "builtin:classic";
    control_schemes_init_builtins(cfg);
    control_scheme_sync_legacy_fields(cfg);
    cfg.mouse_look = true;
    cfg.mouse_aim_mode = MouseAimMode::ChaseReticle;
    cfg.reticle_style = ReticleStyle::FcsBox;
    cfg.reticle_color = ReticleColor::Cyan;
    cfg.reticle_opacity = 65;
    cfg.chase_elasticity = 100;
    cfg.mouse_deadzone = 30;
    cfg.mouse_gamma = 62;
    cfg.mouse_menus = true;
    cfg.mouse_sensitivity = 100;
    cfg.zoom_sensitivity = 100;
    cfg.mouse_y_scale = 100;
    cfg.mouse_invert_y = false;
    cfg.gyro_mode = 0;
    cfg.gyro_sensitivity = 100;
    cfg.gyro_invert_y = false;
    cfg.button_glyphs = on_deck ? ButtonGlyphMode::SteamDeck : ButtonGlyphMode::Auto;
    cfg.virtual_keyboard = VirtualKeyboardMode::Auto;
    cfg.overlay_pad_shortcut = OverlayPadShortcut::HoldStartSelect;
    // Explicit Reset All Settings exits Safe Mode so clean defaults persist on save.
    cfg.safe_mode_active = false;
}

void apply_safe_mode_overrides(LauncherConfig& cfg)
{
    cfg.safe_mode_active = true;
    config_set_window_mode(cfg, 0);
    cfg.window_res = 0;
    cfg.display_index = -1;
    cfg.gpu_adapter.clear();
    cfg.ui_scale = 100;
    cfg.rsx_scale = 100;
    cfg.rsx_aa = 0;
    cfg.rsx_outfilter = 0;
    cfg.aspect_mode = 0;
    cfg.vsync = 1;
    cfg.fps_60 = false;
    cfg.fps_90 = false;
    cfg.fps_120 = false;
    apply_graphics_preset(cfg, kGraphicsPresetBalanced);
    cfg.audio_device.clear();
    cfg.skip_menu_on_boot = false;
}

int resolve_auto_geometry_threads(unsigned hw_threads)
{
    const unsigned hw = hw_threads ? hw_threads : std::thread::hardware_concurrency();
    return hw >= 16 ? 6 : hw >= 12 ? 5 : hw >= 8 ? 3 : hw >= 6 ? 2 : 0;
}

std::string geometry_threads_label(int threads, unsigned hw_threads)
{
    if (threads < 0) {
        const int g = resolve_auto_geometry_threads(hw_threads);
        return g > 0 ? ("Auto (" + std::to_string(g) + ")") : "Auto (Off)";
    }
    if (threads == 0) return "Off";
    return std::to_string(std::clamp(threads, 1, 8));
}

int config_window_mode(const LauncherConfig& cfg)
{
    const int mode = valid_window_mode(cfg.window_mode) ? cfg.window_mode : 0;
    if (cfg.borderless != (mode != 0)) return cfg.borderless ? 1 : 0;
    return mode;
}

void config_set_window_mode(LauncherConfig& cfg, int mode)
{
    cfg.window_mode = std::clamp(mode, 0, 2);
    cfg.borderless  = (cfg.window_mode != 0);
}

int runtime_window_mode(const LauncherConfig& cfg)
{
    const int mode = config_window_mode(cfg);
    return (mode == 2 && is_steam_deck_env()) ? 1 : mode;
}

namespace {
struct GraphicsPresetValues { int aniso; int shadow; int mip; };
constexpr GraphicsPresetValues kGraphicsPresets[3] = {
    { 4,  100,  50 },  // Steam Deck
    { 8,  100,   0 },  // Balanced
    { 16, 200, -50 },  // High
};

int detect_graphics_preset_values(int aniso, int shadow, int mip)
{
    for (int i = kGraphicsPresetSteamDeck; i <= kGraphicsPresetHigh; i++) {
        const GraphicsPresetValues& v = kGraphicsPresets[i];
        if (aniso == v.aniso && shadow == v.shadow && mip == v.mip) return i;
    }
    return kGraphicsPresetCustom;
}

// Strict signed decimal integer: optional '-' or '+', digits only, no whitespace or junk.
bool parse_int_strict(const char* s, int& out)
{
    if (!s || !*s) return false;
    const char* p = s;
    const bool neg = (*p == '-');
    if (*p == '-' || *p == '+') ++p;
    if (!*p) return false;
    long v = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (*p - '0');
        if (v > 1000000) return false;
    }
    out = static_cast<int>(neg ? -v : v);
    return true;
}
} // namespace

void apply_graphics_preset(LauncherConfig& cfg, int preset)
{
    if (preset < kGraphicsPresetSteamDeck || preset > kGraphicsPresetHigh) {
        cfg.graphics_preset = kGraphicsPresetCustom;
        return;
    }
    const GraphicsPresetValues& v = kGraphicsPresets[preset];
    cfg.rsx_aniso       = v.aniso;
    cfg.shadow_scale    = v.shadow;
    cfg.mip_bias        = v.mip;
    cfg.graphics_preset = preset;
}

int detect_graphics_preset(const LauncherConfig& cfg)
{
    return detect_graphics_preset_values(cfg.rsx_aniso, cfg.shadow_scale, cfg.mip_bias);
}

const char* reticle_color_label(ReticleColor c)
{
    switch (c) {
    case ReticleColor::Blue:   return "Blue";
    case ReticleColor::Green:  return "Green";
    case ReticleColor::Orange: return "Orange";
    case ReticleColor::White:  return "White";
    case ReticleColor::Cyan:
    default:                   return "Cyan";
    }
}

const char* reticle_style_label(ReticleStyle s)
{
    switch (s) {
    case ReticleStyle::Crosshair: return "Crosshair";
    case ReticleStyle::Off:       return "Off";
    case ReticleStyle::FcsBox:
    default:                      return "FCS Box";
    }
}

const char* overlay_pad_shortcut_label(OverlayPadShortcut mode)
{
    switch (mode) {
    case OverlayPadShortcut::Off:      return "Off (ESC / F1 Only)";
    case OverlayPadShortcut::HoldL3R3: return "Hold L3+R3";
    case OverlayPadShortcut::TapL3R3:  return "L3+R3 (Tap)";
    case OverlayPadShortcut::HoldStartSelect:
    default:                           return "Hold Start+Select";
    }
}

const char* overlay_pad_shortcut_short_hint(OverlayPadShortcut mode, bool ps_glyphs)
{
    switch (mode) {
    case OverlayPadShortcut::Off:      return "ESC / F1";
    case OverlayPadShortcut::HoldL3R3: return ps_glyphs ? "Hold L3+R3" : "Hold LS+RS";
    case OverlayPadShortcut::TapL3R3:  return ps_glyphs ? "L3+R3" : "LS+RS";
    case OverlayPadShortcut::HoldStartSelect:
    default:                           return ps_glyphs ? "Hold START+SEL" : "Hold MENU+VIEW";
    }
}

const char* virtual_keyboard_mode_label(VirtualKeyboardMode mode)
{
    switch (mode) {
    case VirtualKeyboardMode::AlwaysOn: return "Always ON";
    case VirtualKeyboardMode::Off:      return "OFF";
    case VirtualKeyboardMode::Auto:
    default:                            return "Auto (Gamepad)";
    }
}

const char* chase_elasticity_desc(int pct)
{
    if (pct <= 65)  return "Tight";
    if (pct <= 125) return "Balanced";
    return "Elastic";
}

const char* mouse_gamma_desc(int gamma_100)
{
    if (gamma_100 <= 55) return "Snappy";
    if (gamma_100 <= 78) return "Balanced";
    return "Linear";
}

int step_preset_int(int cur, const int* steps, int count, int dir)
{
    if (!steps || count <= 0) return cur;
    if (dir < 0) {
        for (int i = count - 1; i >= 0; --i) {
            if (steps[i] < cur) return steps[i];
        }
        return steps[count - 1];
    }
    for (int i = 0; i < count; ++i) {
        if (steps[i] > cur) return steps[i];
    }
    return steps[0];
}

bool is_online_session(const LauncherConfig& cfg)
{
    if (cfg.online_without_psnr) return true;
    return active_server_endpoint(cfg).mode != NetMode::Offline;
}

bool is_competitive_online(const LauncherConfig& cfg)
{
    if (!cfg.competitive_rules_locked) return false;
    return is_online_session(cfg);
}

static int desired_unclamped_target_fps(const LauncherConfig& cfg)
{
    if (!cfg.fps_60) return 30;
    if (cfg.fps_120) return is_online_session(cfg) ? 90 : 120;
    if (cfg.fps_90)  return 90;
    return 60;
}

int effective_target_fps(const LauncherConfig& cfg)
{
    int fps = desired_unclamped_target_fps(cfg);
    if (is_competitive_online(cfg)) {
        if (fps > 90) fps = 90;
        const uint8_t mask = cfg.competitive_fps_mask & kCompetitiveFpsOnlineAll;
        if (mask != 0) {
            auto allowed = [&](int candidate) -> bool {
                if (candidate == 30) return (mask & kCompetitiveFps30) != 0;
                if (candidate == 60) return (mask & kCompetitiveFps60) != 0;
                if (candidate == 90) return (mask & kCompetitiveFps90) != 0;
                return false;
            };
            if (!allowed(fps)) {
                /* Prefer stepping down to the nearest allowed tier first, then up if needed. */
                if (fps >= 90 && allowed(60)) fps = 60;
                else if (fps >= 60 && allowed(30)) fps = 30;
                else if (allowed(60)) fps = 60;
                else if (allowed(90)) fps = 90;
                else fps = 30;
            }
        }
    }
    return fps;
}

bool effective_60fps(const LauncherConfig& cfg)
{
    return effective_target_fps(cfg) >= 60;
}

int effective_vblank_mhz(const LauncherConfig& cfg)
{
    const int fps = effective_target_fps(cfg);
    if (fps >= 120) return 120000;
    if (fps >= 90)  return 90000;
    return 0;
}

bool effective_90fps(const LauncherConfig& cfg)
{
    return effective_target_fps(cfg) == 90;
}

bool effective_120fps(const LauncherConfig& cfg)
{
    /* 120 FPS (Unstable) is restricted to Offline Singleplayer only;
     * online sessions cap at 90 FPS. */
    return effective_target_fps(cfg) == 120;
}

int effective_fov_offset(const LauncherConfig& cfg)
{
    if (is_competitive_online(cfg)) {
        if (cfg.competitive_rule_flags == 0 || (cfg.competitive_rule_flags & kCompetitiveRuleVanillaFov) != 0)
            return 0;
    }
    return std::clamp(cfg.fov_offset, -10, 25);
}

int effective_scan_tint(const LauncherConfig& cfg)
{
    if (is_competitive_online(cfg)) {
        if (cfg.competitive_rule_flags == 0 || (cfg.competitive_rule_flags & kCompetitiveRuleVanillaScan) != 0)
            return 0;
    }
    return std::clamp(cfg.scan_tint, 0, 3);
}

int effective_reticle_opacity(const LauncherConfig& cfg)
{
    if (is_competitive_online(cfg)) {
        if (cfg.competitive_rule_flags == 0 || (cfg.competitive_rule_flags & kCompetitiveRuleReticleOff) != 0)
            return 0;
    }
    if (cfg.reticle_style == ReticleStyle::Off) return 0;
    if (cfg.reticle_opacity <= 0) return 0;
    return std::clamp(cfg.reticle_opacity, 25, 100);
}

bool encode_competitive_ruleset(const CompetitiveRoomRuleset& rs, uint8_t out_blob[kCompetitiveWireBlobLen])
{
    if (!out_blob) return false;
    constexpr uint8_t kKnownRules = kCompetitiveRuleVanillaFov | kCompetitiveRuleVanillaScan |
                                    kCompetitiveRuleReticleOff | kCompetitiveRuleRequireRegHash |
                                    kCompetitiveRuleAllowStockRpcs3;
    if (rs.allowed_fps_tiers == 0 || (rs.allowed_fps_tiers & ~kCompetitiveFpsOnlineAll) != 0) return false;
    if ((rs.rule_flags & ~kKnownRules) != 0) return false;
    out_blob[0] = 'O'; out_blob[1] = 'V'; out_blob[2] = 'C'; out_blob[3] = 'P';
    out_blob[4] = 1;
    out_blob[5] = rs.allowed_fps_tiers;
    out_blob[6] = rs.rule_flags;
    out_blob[7] = 0;
    std::memcpy(out_blob + 8, rs.regulation_sha1, 20);
    return true;
}

bool decode_competitive_ruleset(const uint8_t* data, size_t len, CompetitiveRoomRuleset& out)
{
    if (!data || len != kCompetitiveWireBlobLen) return false;
    if (data[0] != 'O' || data[1] != 'V' || data[2] != 'C' || data[3] != 'P' || data[4] != 1 || data[7] != 0)
        return false;
    constexpr uint8_t kKnownRules = kCompetitiveRuleVanillaFov | kCompetitiveRuleVanillaScan |
                                    kCompetitiveRuleReticleOff | kCompetitiveRuleRequireRegHash |
                                    kCompetitiveRuleAllowStockRpcs3;
    if (data[5] == 0 || (data[5] & ~kCompetitiveFpsOnlineAll) != 0) return false;
    if ((data[6] & ~kKnownRules) != 0) return false;
    out.allowed_fps_tiers = data[5];
    out.rule_flags = data[6];
    std::memcpy(out.regulation_sha1, data + 8, 20);
    return true;
}

void apply_competitive_room_ruleset(LauncherConfig& cfg, const CompetitiveRoomRuleset* rs)
{
    if (!rs) {
        cfg.competitive_rules_locked = false;
        cfg.competitive_fps_mask = 0;
        cfg.competitive_rule_flags = 0;
        return;
    }
    cfg.competitive_rules_locked = true;
    cfg.competitive_fps_mask = rs->allowed_fps_tiers & kCompetitiveFpsOnlineAll;
    cfg.competitive_rule_flags = rs->rule_flags;
}

CompetitiveMemberAttestation build_competitive_attestation(
    const LauncherConfig& cfg, const uint8_t reg_sha1[20], bool modded_or_devtools)
{
    CompetitiveMemberAttestation ca;
    ca.active_fps = static_cast<uint8_t>(std::clamp(effective_target_fps(cfg), 0, 255));
    ca.fov_offset = static_cast<int8_t>(std::clamp(effective_fov_offset(cfg), -128, 127));
    ca.scan_tint = static_cast<uint8_t>(std::clamp(effective_scan_tint(cfg), 0, 3));
    ca.reticle_visible = effective_reticle_opacity(cfg) > 0;
    ca.modded_or_devtools = modded_or_devtools || are_vfs_mods_active(cfg);
    if (reg_sha1) std::memcpy(ca.regulation_sha1, reg_sha1, 20);
    return ca;
}

void encode_competitive_attestation(const CompetitiveMemberAttestation& ca, uint8_t out_blob[kCompetitiveWireBlobLen])
{
    if (!out_blob) return;
    out_blob[0] = 'O'; out_blob[1] = 'V'; out_blob[2] = 'C'; out_blob[3] = 'A';
    out_blob[4] = 1;
    out_blob[5] = ca.active_fps;
    out_blob[6] = static_cast<uint8_t>(ca.fov_offset);
    uint8_t vf = static_cast<uint8_t>(ca.scan_tint & 0x0Fu);
    if (ca.reticle_visible) vf |= 0x10u;
    if (ca.modded_or_devtools) vf |= 0x20u;
    out_blob[7] = vf;
    std::memcpy(out_blob + 8, ca.regulation_sha1, 20);
}

bool decode_competitive_attestation(const uint8_t* data, size_t len, CompetitiveMemberAttestation& out)
{
    if (!data || len != kCompetitiveWireBlobLen) return false;
    if (data[0] != 'O' || data[1] != 'V' || data[2] != 'C' || data[3] != 'A' || data[4] != 1)
        return false;
    const uint8_t vf = data[7];
    if ((vf & ~0x3Fu) != 0 || (vf & 0x0Fu) > 3) return false;
    out.active_fps = data[5];
    out.fov_offset = static_cast<int8_t>(data[6]);
    out.scan_tint = vf & 0x0Fu;
    out.reticle_visible = (vf & 0x10u) != 0;
    out.modded_or_devtools = (vf & 0x20u) != 0;
    std::memcpy(out.regulation_sha1, data + 8, 20);
    return true;
}

bool is_valid_mod_pack_slug(const std::string& slug)
{
    if (slug.empty() || slug.size() > 64) return false;
    if (slug.front() == '.' || slug.front() == ' ' || slug.back() == '.' || slug.back() == ' ')
        return false;
    for (unsigned char c : slug) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ' ';
        if (!ok) return false;
    }
    if (slug.find("..") != std::string::npos) return false;
    std::string stem = slug;
    const auto dot = stem.find('.');
    if (dot != std::string::npos) stem.resize(dot);
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    const std::string up = [&] {
        std::string r = stem;
        for (char& ch : r) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
        return r;
    }();
    if (up == "CON" || up == "PRN" || up == "AUX" || up == "NUL") return false;
    if (up.size() == 4 && (up.rfind("COM", 0) == 0 || up.rfind("LPT", 0) == 0) &&
        up[3] >= '0' && up[3] <= '9') {
        return false;
    }
    return true;
}

static std::vector<std::string> parse_mod_pack_list_str(const std::string& raw)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < raw.size() && out.size() < 32) {
        size_t end = raw.find_first_of(",|", pos);
        std::string tok = trim_ascii(raw.substr(pos, end == std::string::npos ? std::string::npos : (end - pos)));
        if (is_valid_mod_pack_slug(tok) &&
            std::find(out.begin(), out.end(), tok) == out.end()) {
            out.push_back(tok);
        }
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return out;
}

static std::string format_mod_pack_list_str(const std::vector<std::string>& packs)
{
    std::string out;
    size_t count = 0;
    std::vector<std::string> seen;
    for (const auto& p : packs) {
        if (count >= 32) break;
        const std::string clean = trim_ascii(p);
        if (!is_valid_mod_pack_slug(clean)) continue;
        if (std::find(seen.begin(), seen.end(), clean) != seen.end()) continue;
        seen.push_back(clean);
        if (!out.empty()) out.push_back(',');
        out += clean;
        ++count;
    }
    return out;
}

std::string active_mods_root_dir(const LauncherConfig& cfg)
{
    if (cfg.gamedata_root.empty()) return "";
    const fs::path gd = u8_to_path(cfg.gamedata_root);
    const std::string leaf = to_lower_ascii(path_to_u8(gd.filename()));
    if (leaf == "gamedata" && !gd.parent_path().empty()) {
        return path_to_u8(gd.parent_path() / "mods");
    }
    return path_to_u8(gd / "mods");
}

bool are_vfs_mods_permitted(const LauncherConfig& cfg)
{
    if (cfg.online_without_psnr) return false;
    if (is_competitive_online(cfg)) return false;
    const ActiveServerEndpoint ep = active_server_endpoint(cfg);
    if (ep.mode == NetMode::Offline) return true;
    if (ep.mode == NetMode::Custom) {
        if (is_official_overed_host(ep.host)) return false;
        if (cfg.world_mode && is_official_overed_host(cfg.world_server_host)) return false;
        return true;
    }
    /* Official OVERED (RPCN + World Mode) and public INDEPENDENT lobbies always lock out local mods. */
    return false;
}

std::vector<ModPackInfo> scan_mod_packs(const LauncherConfig& cfg)
{
    std::vector<ModPackInfo> out;
    const std::string root_str = active_mods_root_dir(cfg);
    if (root_str.empty()) return out;
    const fs::path root = u8_to_path(root_str);
    std::error_code ec;
    const fs::file_status root_st = fs::symlink_status(root, ec);
    if (ec || fs::is_symlink(root_st) || !fs::is_directory(root_st)) return out;

    const auto& enabled_list = cfg.save_title_is_acvd ? cfg.enabled_mods_acvd : cfg.enabled_mods_acv;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code st_ec;
        const fs::file_status st = it->symlink_status(st_ec);
        if (st_ec || fs::is_symlink(st) || !fs::is_directory(st)) continue;
        const std::string id = path_to_u8(it->path().filename());
        if (!is_valid_mod_pack_slug(id)) continue;

        ModPackInfo info;
        info.id = id;
        info.display_name = id;
        info.path = path_to_u8(it->path());
        info.enabled = std::find(enabled_list.begin(), enabled_list.end(), id) != enabled_list.end();

        const fs::path mod_ini = it->path() / "mod.ini";
        std::error_code ini_ec;
        const fs::file_status ini_st = fs::symlink_status(mod_ini, ini_ec);
        if (!ini_ec && !fs::is_symlink(ini_st) && fs::is_regular_file(ini_st)) {
            std::ifstream f(mod_ini);
            std::string line;
            while (std::getline(f, line)) {
                line = trim_ascii(line);
                if (line.rfind("name=", 0) == 0) {
                    const std::string nm = sanitize_single_line_device_name(trim_ascii(line.substr(5)), 48);
                    if (!nm.empty()) info.display_name = nm;
                    break;
                }
            }
        }

        std::error_code walk_ec;
        for (fs::recursive_directory_iterator rit(it->path(), walk_ec), rend;
             !walk_ec && rit != rend; rit.increment(walk_ec)) {
            std::error_code entry_ec;
            const fs::file_status est = rit->symlink_status(entry_ec);
            if (entry_ec || fs::is_symlink(est)) {
                rit.disable_recursion_pending();
                continue;
            }
            if (!fs::is_regular_file(est)) continue;
            const std::string fn = to_lower_ascii(path_to_u8(rit->path().filename()));
            if (fn == "mod.ini" || fn == "eboot.bin" || fn == "param.sfo") continue;
            ++info.file_count;
            if (fn == "regulation.bnd" || fn == "patch.bnd" || fn == "acvparts.bin") {
                info.has_regulation = true;
            }
        }
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const ModPackInfo& a, const ModPackInfo& b) {
        return to_lower_ascii(a.id) < to_lower_ascii(b.id);
    });
    return out;
}

std::vector<std::string> resolve_active_mod_overlay_dirs(const LauncherConfig& cfg)
{
    std::vector<std::string> dirs;
    if (!cfg.vfs_mods_enabled || !are_vfs_mods_permitted(cfg)) return dirs;
    const std::string root_str = active_mods_root_dir(cfg);
    if (root_str.empty()) return dirs;
    const fs::path root = u8_to_path(root_str);
    std::error_code ec;
    const fs::file_status root_st = fs::symlink_status(root, ec);
    if (ec || fs::is_symlink(root_st) || !fs::is_directory(root_st)) return dirs;

    const auto& enabled_list = cfg.save_title_is_acvd ? cfg.enabled_mods_acvd : cfg.enabled_mods_acv;
    std::vector<std::string> seen;
    for (const auto& raw_id : enabled_list) {
        if (dirs.size() >= 32) break;
        const std::string id = trim_ascii(raw_id);
        if (!is_valid_mod_pack_slug(id)) continue;
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
        const fs::path pack_p = root / u8_to_path(id);
        std::error_code pec;
        const fs::file_status pst = fs::symlink_status(pack_p, pec);
        if (pec || fs::is_symlink(pst) || !fs::is_directory(pst)) continue;
        seen.push_back(id);
        dirs.push_back(path_to_u8(pack_p));
    }
    return dirs;
}

bool are_vfs_mods_active(const LauncherConfig& cfg)
{
    return !resolve_active_mod_overlay_dirs(cfg).empty();
}

std::vector<ModPackInfo> list_ordered_mod_packs(const LauncherConfig& cfg)
{
    const auto scanned = scan_mod_packs(cfg);
    std::vector<ModPackInfo> ordered;
    ordered.reserve(scanned.size());
    const auto& enabled_list = cfg.save_title_is_acvd ? cfg.enabled_mods_acvd : cfg.enabled_mods_acv;
    for (const auto& id : enabled_list) {
        const std::string clean = trim_ascii(id);
        for (const auto& m : scanned) {
            if (m.id == clean) {
                ordered.push_back(m);
                break;
            }
        }
    }
    for (const auto& m : scanned) {
        const bool already = std::any_of(ordered.begin(), ordered.end(),
                                         [&](const ModPackInfo& o) { return o.id == m.id; });
        if (!already) ordered.push_back(m);
    }
    return ordered;
}

bool set_mod_pack_enabled(LauncherConfig& cfg, const std::string& pack_id, bool enabled)
{
    const std::string clean = trim_ascii(pack_id);
    if (!is_valid_mod_pack_slug(clean)) return false;
    auto& list = cfg.save_title_is_acvd ? cfg.enabled_mods_acvd : cfg.enabled_mods_acv;
    const auto it = std::find(list.begin(), list.end(), clean);
    if (enabled) {
        if (it == list.end()) {
            if (list.size() >= 32) return false;
            list.push_back(clean);
        }
    } else if (it != list.end()) {
        list.erase(it);
    }
    return true;
}

bool move_mod_pack_priority(LauncherConfig& cfg, const std::string& pack_id, int delta)
{
    if (delta == 0) return false;
    const std::string clean = trim_ascii(pack_id);
    auto& list = cfg.save_title_is_acvd ? cfg.enabled_mods_acvd : cfg.enabled_mods_acv;
    const auto it = std::find(list.begin(), list.end(), clean);
    if (it == list.end()) return false;
    const int idx = static_cast<int>(std::distance(list.begin(), it));
    const int dst = std::clamp(idx + (delta < 0 ? -1 : 1), 0, static_cast<int>(list.size()) - 1);
    if (dst == idx) return false;
    std::swap(list[static_cast<size_t>(idx)], list[static_cast<size_t>(dst)]);
    return true;
}

std::string normalize_voice_language_code(const std::string& raw)
{
    std::string s = to_lower_ascii(trim_ascii(raw));
    for (char& c : s) if (c == '_') c = '-';
    if (s == "en" || s == "en-us" || s == "en-gb" || s == "eng" || s == "english") return "en";
    if (s == "jp" || s == "ja" || s == "ja-jp" || s == "jpn" || s == "japanese") return "jp";
    return "auto";
}

std::string normalize_text_language_code(const std::string& raw)
{
    std::string s = to_lower_ascii(trim_ascii(raw));
    for (char& c : s) if (c == '_') c = '-';
    if (s == "en" || s == "en-us" || s == "en-gb" || s == "eng" || s == "english") return "en";
    if (s == "jp" || s == "ja" || s == "ja-jp" || s == "jpn" || s == "japanese") return "jp";
    if (s == "cn" || s == "zh" || s == "zh-tw" || s == "zh-hk" || s == "zh-cn" ||
        s == "zh-hant" || s == "zh-hans" || s == "chinese") return "cn";
    if (s == "kr" || s == "ko" || s == "ko-kr" || s == "kor" || s == "korean") return "kr";
    if (s == "fr" || s == "fr-fr" || s == "fre" || s == "french") return "fr";
    if (s == "sp" || s == "es" || s == "es-es" || s == "spa" || s == "spanish") return "sp";
    if (s == "ge" || s == "de" || s == "de-de" || s == "ger" || s == "german") return "ge";
    if (s == "it" || s == "it-it" || s == "ita" || s == "italian") return "it";
    return "auto";
}

const char* voice_language_label(const std::string& code)
{
    const std::string c = normalize_voice_language_code(code);
    if (c == "en") return "English";
    if (c == "jp") return "Japanese";
    return "Auto (Disc Default)";
}

const char* text_language_label(const std::string& code)
{
    const std::string c = normalize_text_language_code(code);
    if (c == "en") return "English";
    if (c == "jp") return "Japanese";
    if (c == "cn") return "Traditional Chinese";
    if (c == "kr") return "Korean";
    if (c == "fr") return "French";
    if (c == "sp") return "Spanish";
    if (c == "ge") return "German";
    if (c == "it") return "Italian";
    return "Auto (Disc Default)";
}

std::string cycle_voice_language_code(const std::string& cur, int dir)
{
    static const char* const kCodes[] = { "auto", "en", "jp" };
    constexpr int kN = 3;
    const std::string norm = normalize_voice_language_code(cur);
    int idx = 0;
    for (int i = 0; i < kN; ++i) {
        if (norm == kCodes[i]) { idx = i; break; }
    }
    const int step = (dir < 0) ? -1 : 1;
    idx = (idx + step + kN) % kN;
    return kCodes[idx];
}

std::string cycle_text_language_code(const std::string& cur, int dir)
{
    static const char* const kCodes[] = {
        "auto", "en", "jp", "cn", "kr", "fr", "sp", "ge", "it"
    };
    constexpr int kN = 9;
    const std::string norm = normalize_text_language_code(cur);
    int idx = 0;
    for (int i = 0; i < kN; ++i) {
        if (norm == kCodes[i]) { idx = i; break; }
    }
    const int step = (dir < 0) ? -1 : 1;
    idx = (idx + step + kN) % kN;
    return kCodes[idx];
}

bool validate_secondary_disc_path_syntax(const std::string& path, std::string* err)
{
    if (path.size() > 512) {
        if (err) *err = "Secondary disc path must be 512 characters or fewer";
        return false;
    }
    for (unsigned char ch : path) {
        if (ch < 0x20u || ch == 0x7Fu) {
            if (err) *err = "Secondary disc path cannot contain control characters";
            return false;
        }
    }
    return true;
}

namespace {

bool is_non_symlink_dir_cfg(const fs::path& p)
{
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    return !ec && fs::exists(st) && !fs::is_symlink(st) && fs::is_directory(st);
}

bool is_non_symlink_reg_cfg(const fs::path& p)
{
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    return !ec && fs::exists(st) && !fs::is_symlink(st) && fs::is_regular_file(st);
}

bool check_file_magic4_cfg(const fs::path& p, const char* m1, const char* m2 = nullptr)
{
    if (!is_non_symlink_reg_cfg(p)) return false;
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return false;
    char hdr[4] = {};
    in.read(hdr, 4);
    if (in.gcount() != 4) return false;
    if (m1 && std::memcmp(hdr, m1, 4) == 0) return true;
    if (m2 && std::memcmp(hdr, m2, 4) == 0) return true;
    return false;
}

bool parse_param_sfo_serial_cfg(const fs::path& sfo_path, std::string& out_serial)
{
    out_serial.clear();
    if (!is_non_symlink_reg_cfg(sfo_path)) return false;
    std::ifstream in(sfo_path, std::ios::binary);
    if (!in.is_open()) return false;
    std::vector<uint8_t> buf(16384, 0);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const size_t n = static_cast<size_t>(in.gcount());
    if (n < 4) return false;
    buf.resize(n);

    auto rd_le16 = [&](size_t off) -> uint16_t {
        return static_cast<uint16_t>(buf[off] | (static_cast<uint16_t>(buf[off + 1]) << 8));
    };
    auto rd_le32 = [&](size_t off) -> uint32_t {
        return static_cast<uint32_t>(buf[off]) |
               (static_cast<uint32_t>(buf[off + 1]) << 8) |
               (static_cast<uint32_t>(buf[off + 2]) << 16) |
               (static_cast<uint32_t>(buf[off + 3]) << 24);
    };

    /* Standard binary PS3 PARAM.SFO ("\0PSF") key/data table lookup */
    if (n >= 20 && buf[0] == 0x00 && buf[1] == 'P' && buf[2] == 'S' && buf[3] == 'F') {
        const uint32_t key_off  = rd_le32(8);
        const uint32_t data_off = rd_le32(12);
        const uint32_t count    = rd_le32(16);
        if (count <= 256 && key_off < n && data_off <= n && 20u + count * 16u <= n) {
            for (uint32_t i = 0; i < count; ++i) {
                const size_t eoff = 20u + static_cast<size_t>(i) * 16u;
                const uint16_t koff = rd_le16(eoff + 0);
                const uint32_t dlen = rd_le32(eoff + 4);
                const uint32_t doff = rd_le32(eoff + 12);
                if (key_off + koff >= n || data_off + doff >= n) continue;
                std::string key;
                for (size_t k = key_off + koff; k < n && buf[k] != 0 && key.size() < 64; ++k) {
                    key.push_back(static_cast<char>(buf[k]));
                }
                if (key == "TITLE_ID" || key == "DISC_ID") {
                    const size_t dstart = data_off + doff;
                    const size_t dend = std::min(n, dstart + static_cast<size_t>(dlen));
                    std::string val;
                    for (size_t d = dstart; d < dend && buf[d] != 0; ++d) {
                        val.push_back(static_cast<char>(buf[d]));
                    }
                    char s9[10] = {};
                    if (overed_extract_ps3_serial_c(val.c_str(), s9)) {
                        out_serial = s9;
                        return true;
                    }
                }
            }
        }
    }

    /* Fallback for compact synthetic test PARAM.SFO fixtures starting with PSF */
    if ((buf[0] == 'P' && buf[1] == 'S' && buf[2] == 'F') ||
        (buf[0] == 0x00 && buf[1] == 'P' && buf[2] == 'S' && buf[3] == 'F')) {
        std::string flat;
        flat.reserve(n);
        for (uint8_t b : buf) {
            flat.push_back((b >= 0x20u && b <= 0x7Eu) ? static_cast<char>(b) : ' ');
        }
        char s9[10] = {};
        if (overed_extract_ps3_serial_c(flat.c_str(), s9)) {
            out_serial = s9;
            return true;
        }
    }
    return true; /* file existed, even if out_serial is empty */
}

fs::path locate_usrdir_under_root_cfg(const fs::path& root)
{
    if (!is_non_symlink_dir_cfg(root)) return {};
    const fs::path p1 = root / "PS3_GAME";
    const fs::path p1u = p1 / "USRDIR";
    if (is_non_symlink_dir_cfg(p1) && is_non_symlink_dir_cfg(p1u)) return p1u;
    const fs::path p2u = root / "USRDIR";
    if (is_non_symlink_dir_cfg(p2u)) return p2u;
    if (is_non_symlink_dir_cfg(root / "sound") || is_non_symlink_dir_cfg(root / "lang")) return root;
    return {};
}

bool usrdir_has_lang_text_fmg_cfg(const fs::path& usrdir, const std::string& lang_code)
{
    if (usrdir.empty() || lang_code.empty()) return false;
    const fs::path ldir = usrdir / "lang";
    const fs::path lgd = ldir / u8_to_path(lang_code);
    const fs::path tdir = lgd / "text";
    if (!is_non_symlink_dir_cfg(ldir) || !is_non_symlink_dir_cfg(lgd) || !is_non_symlink_dir_cfg(tdir))
        return false;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(tdir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code sec;
        const fs::file_status st = it->symlink_status(sec);
        if (sec || fs::is_symlink(st)) {
            it.disable_recursion_pending();
            continue;
        }
        if (!fs::is_regular_file(st)) continue;
        const std::string fn = to_lower_ascii(path_to_u8(it->path().filename()));
        if (fn.size() > 4 && fn.compare(fn.size() - 4, 4, ".fmg") == 0) return true;
    }
    return false;
}

std::string read_vfs_root_from_paths_env_cfg(const LauncherConfig& cfg)
{
    if (cfg.gamedata_root.empty()) return {};
    const fs::path env_file = u8_to_path(cfg.gamedata_root) /
                              (cfg.save_title_is_acvd ? "acvd_paths.env" : "acv_paths.env");
    if (!is_non_symlink_reg_cfg(env_file)) return {};
    std::ifstream in(env_file);
    std::string line;
    while (std::getline(in, line)) {
        line = trim_ascii(line);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("export ", 0) == 0) line = trim_ascii(line.substr(7));
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim_ascii(line.substr(0, eq));
        if (key != "PS3_VFS_ROOT") continue;
        std::string val = trim_ascii(line.substr(eq + 1));
        if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') ||
                                (val.front() == '\'' && val.back() == '\''))) {
            val = val.substr(1, val.size() - 2);
        }
        return trim_ascii(val);
    }
    return {};
}

} // namespace

SecondaryDiscValidation validate_secondary_disc_for_title(bool is_acvd, const std::string& raw_path)
{
    SecondaryDiscValidation out;
    const std::string trimmed = trim_ascii(raw_path);
    if (trimmed.empty()) {
        out.status_summary = "No secondary regional disc configured";
        return out;
    }
    out.configured = true;
    std::string syn_err;
    if (!validate_secondary_disc_path_syntax(trimmed, &syn_err)) {
        out.status_summary = syn_err;
        return out;
    }

    const fs::path root = u8_to_path(trimmed);
    std::error_code ec;
    const fs::file_status rst = fs::symlink_status(root, ec);
    if (ec || !fs::exists(rst)) {
        out.status_summary = "Secondary disc folder not found";
        return out;
    }
    if (fs::is_symlink(rst)) {
        out.status_summary = "Symlink or reparse-point root is not permitted";
        return out;
    }
    if (!fs::is_directory(rst)) {
        out.status_summary = "Secondary disc path is not a directory";
        return out;
    }
    out.root_dir = path_to_u8(root);

    /* Inspect PARAM.SFO if present at <root>/PS3_GAME/PARAM.SFO, <root>/PARAM.SFO,
     * or parent of a directly-selected USRDIR folder. */
    fs::path sfo_cand;
    if (is_non_symlink_dir_cfg(root / "PS3_GAME") && is_non_symlink_reg_cfg(root / "PS3_GAME" / "PARAM.SFO")) {
        sfo_cand = root / "PS3_GAME" / "PARAM.SFO";
    } else if (is_non_symlink_reg_cfg(root / "PARAM.SFO")) {
        sfo_cand = root / "PARAM.SFO";
    } else if (to_lower_ascii(path_to_u8(root.filename())) == "usrdir" &&
               !root.parent_path().empty() &&
               is_non_symlink_dir_cfg(root.parent_path()) &&
               is_non_symlink_reg_cfg(root.parent_path() / "PARAM.SFO")) {
        sfo_cand = root.parent_path() / "PARAM.SFO";
    }

    if (!sfo_cand.empty()) {
        std::string serial;
        if (!parse_param_sfo_serial_cfg(sfo_cand, serial) || serial.empty()) {
            out.status_summary = "PARAM.SFO is missing a valid PS3 TITLE_ID";
            return out;
        }
        out.detected_serial = serial;
        const OveredSkuDescriptorC* sku = overed_find_sku_by_serial_c(serial.c_str());
        if (!sku) {
            out.wrong_title = true;
            out.status_summary = "Unsupported PS3 title serial " + serial;
            return out;
        }
        out.detected_region = sku->region_code ? sku->region_code : "";
        const int want_tid = is_acvd ? OVERED_TITLE_ACVD : OVERED_TITLE_ACV;
        if (sku->title_id != want_tid) {
            out.wrong_title = true;
            out.status_summary = std::string("Title mismatch: ") + sku->serial +
                                 " belongs to " + (sku->display_name ? sku->display_name : "another title");
            return out;
        }
        if (out.detected_region == "JP" || out.detected_region == "JP-PSN") {
            out.inferred_voice_lang = "jp";
        } else if (out.detected_region == "ASIA") {
            out.inferred_voice_lang = "any";
        } else {
            out.inferred_voice_lang = "en";
        }
    } else {
        out.inferred_voice_lang = "any";
    }

    const fs::path usrdir = locate_usrdir_under_root_cfg(root);
    if (usrdir.empty()) {
        out.status_summary = "USRDIR (with sound/ or lang/) not found inside folder";
        return out;
    }
    out.usrdir_path = path_to_u8(usrdir);

    /* Title-exclusive voice FEV sentinel check catches cross-title folders even without PARAM.SFO */
    const fs::path snd_dir = usrdir / "sound";
    if (is_non_symlink_dir_cfg(snd_dir)) {
        const fs::path want_fev  = snd_dir / (is_acvd ? "acv2_voice.fev" : "acv_voice.fev");
        const fs::path other_fev = snd_dir / (is_acvd ? "acv_voice.fev" : "acv2_voice.fev");
        const fs::path voice_fsb = snd_dir / "voice.fsb";
        if (!is_non_symlink_reg_cfg(want_fev) && is_non_symlink_reg_cfg(other_fev)) {
            out.wrong_title = true;
            out.status_summary = is_acvd
                ? "Title mismatch: folder contains Armored Core V voice banks (acv_voice.fev)"
                : "Title mismatch: folder contains Verdict Day voice banks (acv2_voice.fev)";
            return out;
        }
        if (check_file_magic4_cfg(want_fev, "FEV1", "RIFF") &&
            check_file_magic4_cfg(voice_fsb, "FSB4", "FSB5")) {
            out.has_voice_banks = true;
        }
    }

    static const char* const kAllDantelionLangs[] = {
        "en", "jp", "cn", "kr", "fr", "sp", "ge", "it"
    };
    for (const char* lg : kAllDantelionLangs) {
        if (usrdir_has_lang_text_fmg_cfg(usrdir, lg)) {
            out.has_text_fmgs = true;
            break;
        }
    }

    if (!out.has_voice_banks && !out.has_text_fmgs) {
        out.status_summary = "No valid FEV1/FSB4 voice banks or FMG text binders found";
        return out;
    }

    out.valid = true;
    std::string tag = !out.detected_serial.empty()
        ? (out.detected_serial + (out.detected_region.empty() ? "" : (" [" + out.detected_region + "]")))
        : std::string("USRDIR");
    if (out.has_voice_banks && out.has_text_fmgs) {
        out.status_summary = tag + " verified (Voice FEV1/FSB4 + Text FMGs)";
    } else if (out.has_voice_banks) {
        out.status_summary = tag + " verified (Voice FEV1/FSB4)";
    } else {
        out.status_summary = tag + " verified (Text FMGs only - no voice banks)";
    }
    return out;
}

DualAudioMountPlan resolve_dual_audio_mount_plan(const LauncherConfig& cfg,
                                                 const std::string& primary_disc_override)
{
    DualAudioMountPlan plan;
    plan.is_acvd = cfg.save_title_is_acvd;
    plan.primary_serial = plan.is_acvd ? "BLUS31194" : "BLUS30516";
    plan.primary_voice_lang = "en";
    plan.primary_base_lang = "en";

    std::string prim_root_str = trim_ascii(primary_disc_override);
    if (prim_root_str.empty()) {
        prim_root_str = read_vfs_root_from_paths_env_cfg(cfg);
    }
    if (prim_root_str.empty()) {
        if (const char* env_vfs = std::getenv("PS3_VFS_ROOT"); env_vfs && *env_vfs) {
            prim_root_str = trim_ascii(env_vfs);
        }
    }

    fs::path prim_usrdir;
    if (!prim_root_str.empty()) {
        const fs::path pr = u8_to_path(prim_root_str);
        prim_usrdir = locate_usrdir_under_root_cfg(pr);
        fs::path psfo;
        if (is_non_symlink_dir_cfg(pr / "PS3_GAME") && is_non_symlink_reg_cfg(pr / "PS3_GAME" / "PARAM.SFO")) {
            psfo = pr / "PS3_GAME" / "PARAM.SFO";
        } else if (is_non_symlink_reg_cfg(pr / "PARAM.SFO")) {
            psfo = pr / "PARAM.SFO";
        }
        std::string pser;
        if (!psfo.empty() && parse_param_sfo_serial_cfg(psfo, pser) && !pser.empty()) {
            const OveredSkuDescriptorC* psku = overed_find_sku_by_serial_c(pser.c_str());
            const int want_tid = plan.is_acvd ? OVERED_TITLE_ACVD : OVERED_TITLE_ACV;
            if (psku && psku->title_id == want_tid) {
                plan.primary_serial = psku->serial;
                const std::string preg = psku->region_code ? psku->region_code : "";
                if (preg == "JP" || preg == "JP-PSN") {
                    plan.primary_voice_lang = "jp";
                    plan.primary_base_lang = "jp";
                }
            }
        }
    }

    plan.requested_voice_lang = normalize_voice_language_code(
        plan.is_acvd ? cfg.acvd_voice_language : cfg.acv_voice_language);
    plan.requested_text_lang = normalize_text_language_code(
        plan.is_acvd ? cfg.acvd_text_language : cfg.acv_text_language);
    const std::string& sec_raw = plan.is_acvd ? cfg.acvd_secondary_disc_path : cfg.acv_secondary_disc_path;
    plan.secondary = validate_secondary_disc_for_title(plan.is_acvd, sec_raw);

    plan.effective_sysutil_lang = plan.primary_base_lang;
    plan.effective_vfs_base_lang = plan.primary_base_lang;

    auto append_reason = [&](const std::string& r) {
        if (r.empty()) return;
        if (!plan.fallback_reason.empty()) plan.fallback_reason += " | ";
        plan.fallback_reason += r;
    };

    /* 1. Voice Dubbing Mount Decision */
    if (plan.requested_voice_lang != "auto" &&
        plan.requested_voice_lang != plan.primary_voice_lang) {
        if (!plan.secondary.configured) {
            plan.voice_fell_back = true;
            append_reason("Secondary regional disc path not set; falling back to native disc voice audio");
        } else if (!plan.secondary.valid) {
            plan.voice_fell_back = true;
            append_reason(plan.secondary.status_summary + "; falling back to native disc voice audio");
        } else if (!plan.secondary.has_voice_banks) {
            plan.voice_fell_back = true;
            append_reason("Secondary disc has no valid FEV1/FSB4 voice banks; falling back to native disc voice audio");
        } else if (!plan.secondary.inferred_voice_lang.empty() &&
                   plan.secondary.inferred_voice_lang != "any" &&
                   plan.secondary.inferred_voice_lang != plan.requested_voice_lang) {
            plan.voice_fell_back = true;
            append_reason("Secondary disc " + plan.secondary.detected_serial + " carries '" +
                          plan.secondary.inferred_voice_lang + "' voice audio (requested '" +
                          plan.requested_voice_lang + "'); falling back to native disc voice audio");
        } else {
            plan.effective_vfs_voice_root = plan.secondary.root_dir;
            plan.voice_routed = true;
        }
    }

    /* 2. In-Game Text & Subtitles FMG Mount Decision */
    if (plan.requested_text_lang != "auto" &&
        plan.requested_text_lang != plan.primary_base_lang) {
        const bool sec_has_lang =
            plan.secondary.valid &&
            usrdir_has_lang_text_fmg_cfg(u8_to_path(plan.secondary.usrdir_path), plan.requested_text_lang);
        const bool have_prim_usrdir = !prim_usrdir.empty();
        const bool prim_has_lang =
            have_prim_usrdir && usrdir_has_lang_text_fmg_cfg(prim_usrdir, plan.requested_text_lang);

        if (sec_has_lang) {
            plan.effective_vfs_text_lang = plan.requested_text_lang;
            plan.effective_vfs_text_root = plan.secondary.root_dir;
            plan.text_routed = true;
        } else if (prim_has_lang) {
            plan.effective_vfs_text_lang = plan.requested_text_lang;
            plan.text_routed = true;
        } else if (have_prim_usrdir || plan.secondary.configured) {
            plan.text_fell_back = true;
            append_reason("Text FMGs for '" + plan.requested_text_lang +
                          "' not found on installed disc(s); falling back to native '" +
                          plan.primary_base_lang + "' text");
        } else {
            /* Primary disc path not yet configured in paths.env: export target lang
             * and rely on vfs_lang_router.h per-file existence fallback at runtime. */
            plan.effective_vfs_text_lang = plan.requested_text_lang;
            plan.text_routed = true;
        }
    } else if (plan.requested_text_lang == plan.primary_base_lang &&
               plan.secondary.valid &&
               usrdir_has_lang_text_fmg_cfg(u8_to_path(plan.secondary.usrdir_path), plan.requested_text_lang)) {
        /* Primary disc already uses this base language; leave native unless secondary overrides needed */
    }

    return plan;
}

bool is_directory_writable_probe(const std::string& dir)
{
    if (dir.empty()) return false;
    static std::atomic<unsigned long> seq{0};
    const fs::path root = u8_to_path(dir);
#ifndef _WIN32
    int d = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    const std::string name = ".overedv-probe-" + std::to_string(getpid()) + "-" + std::to_string(seq++);
    int fd = openat(d, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = fd >= 0;
    if (ok) {
        ok = write(fd, "1", 1) == 1;
        if (close(fd)) ok = false;
        if (unlinkat(d, name.c_str(), 0)) ok = false;
    }
    close(d);
    return ok;
#else
    DWORD attr = GetFileAttributesW(root.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    const fs::path probe = root / (".overedv-probe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(seq++));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    bool ok = WriteFile(h, "1", 1, &count, nullptr) && count == 1;
    CloseHandle(h);
    return ok;
#endif
}

bool set_portable_mode_sentinel(const std::string& app_dir, bool enable, std::string* err)
{
    if (app_dir.empty()) { if (err) *err = "Application directory is empty"; return false; }
    const fs::path sentinel = u8_to_path(app_dir) / "portable.txt";
    if (!enable) {
        std::error_code ec;
        // Never remove a directory even when it happens to be named portable.txt.
        if (fs::is_directory(fs::symlink_status(sentinel, ec))) {
            if (err) *err = "portable.txt is a directory";
            return false;
        }
        ec.clear();
        fs::remove(sentinel, ec);
        if (ec && err) *err = ec.message();
        return !ec;
    }
    if (!is_directory_writable_probe(app_dir)) {
        if (err) *err = "Application directory is not writable";
        return false;
    }
    return write_file_atomic(path_to_u8(sentinel),
        "OveredV Portable Mode: store player data beside the application.\nRemove only this file to use the standard data directory on next launch.\n", err);
}

ActivePathsInfo resolve_active_paths(const LauncherConfig& cfg)
{
    auto env = [](const char* name) {
#ifdef _WIN32
        const auto key = utf8_to_wide_cfg(name);
        DWORD n = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
        if (!n) return std::string();
        std::wstring value(n, L'\0');
        DWORD got = GetEnvironmentVariableW(key.c_str(), value.data(), n);
        if (!got || got >= n) return std::string();
        value.resize(got);
        return wide_to_utf8_cfg(value);
#else
        const char* e = std::getenv(name);
        return e ? std::string(e) : std::string();
#endif
    };
    DataDirInputs in;
    in.env_override = env("OVEREDV_DATA_DIR");
    in.app_dir = env("OVEREDV_APP_DIR");
    std::error_code ec;
    if (in.app_dir.empty()) {
#ifdef _WIN32
        wchar_t exe[32768]{};
        DWORD n = GetModuleFileNameW(nullptr, exe, 32768);
        if (n && n < 32768) {
            fs::path ed = fs::path(exe).parent_path();
            if (ed.filename() == L"bin" && fs::exists(ed.parent_path() / L"OveredV.exe", ec))
                ed = ed.parent_path();
            in.app_dir = path_to_u8(ed);
        }
#else
        const std::string image = env("APPIMAGE");
        fs::path exe = image.empty() ? fs::read_symlink("/proc/self/exe", ec) : fs::canonical(u8_to_path(image), ec);
        if (!ec) in.app_dir = path_to_u8(exe.parent_path());
#endif
    }
    const fs::path app = u8_to_path(in.app_dir);
    in.portable_txt = fs::is_regular_file(app / "portable.txt", ec);
#ifdef _WIN32
    in.standard_dir = path_to_u8(u8_to_path(env("LOCALAPPDATA")) / "OveredV");
    in.legacy_sibling = fs::is_regular_file(app / "overedv_game.dll", ec);
#else
    const std::string xdg = env("XDG_DATA_HOME");
    std::string host_home = env("APPIMAGE_ORIGINAL_HOME");
    if (host_home.empty()) host_home = env("HOME");
    in.standard_dir = path_to_u8((xdg.empty() ? u8_to_path(host_home) / ".local/share" : u8_to_path(xdg)) / "OveredV");
    in.legacy_sibling = fs::is_regular_file(app / "overedv_game.so", ec) || fs::is_regular_file(app / "gamedata/acv_paths.env", ec);
    const std::string image = env("APPIMAGE");
    if (!image.empty()) {
        fs::path real = fs::canonical(u8_to_path(image), ec);
        fs::path home = real; home += ".home";
        if (!ec && fs::is_directory(home, ec)) {
            if (!fs::is_regular_file(home / "overedv_game.so", ec) && !fs::is_directory(home / "gamedata", ec)) home /= "OveredV";
            in.appimage_home_dir = path_to_u8(home);
        }
    }
#endif
    in.portable_cli = env("OVEREDV_PORTABLE_MODE") == "cli";
    in.custom_override_dir = acv::maint::read_custom_data_dir_override();
    in.custom_target_writable = !in.custom_override_dir.empty() &&
                                acv::maint::detail::probe_dir_writable(u8_to_path(in.custom_override_dir));
    in.portable_target_writable = is_directory_writable_probe(in.app_dir);
    const bool app_writable = in.portable_target_writable;
    if (!in.portable_cli && !in.portable_txt && !in.appimage_home_dir.empty()) {
        fs::path home = u8_to_path(in.appimage_home_dir);
        if (!fs::is_directory(home, ec)) home = home.parent_path();
        in.portable_target_writable = is_directory_writable_probe(path_to_u8(home));
    }
    ActivePathsInfo out = resolve_data_dir_precedence(in);
    out.portable_dir_writable = app_writable;
    // Launchers have already resolved precedence and exported their exact mode.
    const std::string mode = env("OVEREDV_PORTABLE_MODE");
    if (!in.env_override.empty() && (mode == "cli" || mode == "portable_txt" || mode == "appimage_home" || mode == "legacy_sibling")) {
        out.portable_mode = mode; out.is_portable = true;
    } else if (!in.env_override.empty() && mode == "custom") {
        out.portable_mode = "custom"; out.is_custom_data_dir = true;
    }
    out.portable_fallback = out.portable_fallback || env("OVEREDV_PORTABLE_FALLBACK") == "1";
    out.savedata_dir = cfg.default_savedata_dir;
    if (out.savedata_dir.empty()) out.savedata_dir = path_to_u8(u8_to_path(out.data_dir) / "gamedata/savedata");
    out.profiles_dir = cfg.profiles_root;
    if (out.profiles_dir.empty()) out.profiles_dir = path_to_u8(u8_to_path(out.data_dir) / "gamedata/profiles");
    out.config_dir = cfg.ini_path.empty() ? path_to_u8(u8_to_path(out.data_dir) / "gamedata") : path_to_u8(u8_to_path(cfg.ini_path).parent_path());
    out.log_path = env("OVEREDV_LOG_PATH");
    if (out.log_path.empty()) out.log_path = path_to_u8(u8_to_path(out.data_dir) / "overedv.log");
    out.prev_log_path = env("OVEREDV_PREV_LOG_PATH");
    if (out.prev_log_path.empty()) out.prev_log_path = path_to_u8(u8_to_path(out.data_dir) / "overedv.prev.log");
    out.shader_cache_dir = env("PS3_SHADER_CACHE");
    if (out.shader_cache_dir.empty()) out.shader_cache_dir = path_to_u8(u8_to_path(out.data_dir) / "shader_cache");
    return out;
}

bool is_acvd_title_subdir(const fs::path& candidate)
{
    if (candidate.filename() != "acvd" || !candidate.has_parent_path()) return false;
    const fs::path hub_root = candidate.parent_path();
    if (hub_root.empty() || hub_root == candidate) return false;
    std::error_code ec;
    if (const char* dd = std::getenv("OVEREDV_DATA_DIR"); dd && dd[0]) {
        fs::path dd_p = u8_to_path(dd).lexically_normal();
        if (dd_p.filename().empty() && dd_p.has_parent_path()) dd_p = dd_p.parent_path();
        if (dd_p == candidate || (fs::exists(dd_p, ec) && fs::exists(candidate, ec) && fs::equivalent(dd_p, candidate, ec))) {
            return false;
        }
        if (dd_p == hub_root || (fs::exists(dd_p, ec) && fs::exists(hub_root, ec) && fs::equivalent(dd_p, hub_root, ec))) {
            return true;
        }
    }
    if (overed::active_title_from_env() == overed::TitleId::Acvd) return true;
    return fs::exists(candidate / "overedvd_game.so", ec) ||
           fs::exists(candidate / "overedvd_game.dll", ec) ||
           fs::exists(candidate / "gamedata" / "acvd_paths.env", ec) ||
           fs::exists(candidate / "build_manifest.json", ec) ||
           fs::exists(hub_root / "gamedata", ec) ||
           fs::exists(hub_root / "overedv_game.so", ec) ||
           fs::exists(hub_root / "overedv_game.dll", ec);
}

void config_init(LauncherConfig& cfg, const char* base_savedata_dir)
{
    const char* canonical_base = std::getenv("ACV_DEFAULT_SAVEDATA_ROOT");
    std::string base = (canonical_base && canonical_base[0]) ? canonical_base
                     : (base_savedata_dir && base_savedata_dir[0]) ? base_savedata_dir
                     : path_to_u8(u8_to_path(resolve_active_paths(cfg).data_dir) / "gamedata/savedata");
    fs::path save_p = u8_to_path(base);
    std::error_code ec;
    save_p = save_p.lexically_normal();
    if (save_p.filename().empty() && save_p.has_parent_path()) {
        save_p = save_p.parent_path();
    }
    fs::path gd_root = save_p.has_parent_path() ? save_p.parent_path() : fs::path("./gamedata");

    if (!(canonical_base && canonical_base[0]) &&
        gd_root.filename() == "gamedata" &&
        gd_root.has_parent_path() &&
        is_acvd_title_subdir(gd_root.parent_path())) {
        const fs::path acv_gd = gd_root.parent_path().parent_path() / "gamedata";
        cfg.default_savedata_dir = path_to_u8(save_p);
        cfg.gamedata_root = path_to_u8(gd_root);
        cfg.profiles_root = path_to_u8(gd_root / "profiles");
        cfg.acv_gamedata_root = path_to_u8(acv_gd);
        cfg.acv_default_savedata_dir = path_to_u8(acv_gd / "savedata");
        cfg.acv_profiles_root = path_to_u8(acv_gd / "profiles");
        cfg.save_title_is_acvd = true;
        cfg.ini_path = path_to_u8(acv_gd / "acv_launcher.ini");
        cfg.rpcn_ini_path = path_to_u8(acv_gd / "rpcn_account.ini");
    } else {
        cfg.default_savedata_dir = path_to_u8(save_p);
        cfg.gamedata_root = path_to_u8(gd_root);
        cfg.profiles_root = path_to_u8(gd_root / "profiles");
        cfg.acv_gamedata_root = cfg.gamedata_root;
        cfg.acv_default_savedata_dir = cfg.default_savedata_dir;
        cfg.acv_profiles_root = cfg.profiles_root;
        cfg.save_title_is_acvd = false;
        cfg.ini_path = path_to_u8(gd_root / "acv_launcher.ini");
        cfg.rpcn_ini_path = path_to_u8(gd_root / "rpcn_account.ini");
    }

#ifdef ACV_DIAGNOSTICS_RUNTIME
    // Start once per host process; profile refreshes/config reloads are not new sessions.
    static const std::string session_data = resolve_active_paths(cfg).data_dir;
    static const bool session_started = [] {
        (void)diagnostics_begin_session(session_data, OVEREDV_VERSION_STR);
        std::atexit([] { diagnostics_end_session_clean(session_data); });
        return true;
    }();
    (void)session_started;
#endif

    // Seed defaults from current env vars so run.sh defaults are respected on first launch.
    if (const char* e = std::getenv("AUDIO_LAG_BLOCKS"); e && *e) {
        int al = std::atoi(e);
        if (al >= 1 && al <= 4) cfg.audio_lag_blocks = al;
    }
    if (const char* e = std::getenv("SPURS_BOOST_MULTI_SPUS"); e && *e) {
        cfg.spurs_boost = std::atoi(e) > 0 ? 4 : 0;
    }

    // Preserve explicit user PAD_KEYS env override (including explicit empty PAD_KEYS=""),
    // while ignoring a launcher-generated PAD_KEYS inherited across in-process re-exec.
    const char* pk = std::getenv("PAD_KEYS");
    const char* pk_owned = std::getenv("ACV_LAUNCHER_PAD_KEYS");
    const bool launcher_owned_pk =
        (pk_owned && std::strcmp(pk_owned, "1") == 0 && pk != nullptr);
    if (pk != nullptr && !launcher_owned_pk) {
        cfg.user_pad_keys_override = true;
    }
    const char* pm = std::getenv("PAD_MAP");
    const char* pm_owned = std::getenv("ACV_LAUNCHER_PAD_MAP");
    const bool launcher_owned_pm =
        (pm_owned && std::strcmp(pm_owned, "1") == 0 && pm != nullptr);
    if (pm != nullptr && !launcher_owned_pm) {
        cfg.user_pad_map_override = true;
    }
    const char* ws_env = std::getenv("ACV_WORLD_SERVER");
    const char* ws_owned = std::getenv("ACV_LAUNCHER_WORLD");
    const bool launcher_owned_ws = (ws_owned && std::strcmp(ws_owned, "1") == 0);
    if (ws_env && ws_env[0] && !launcher_owned_ws) {
        cfg.user_world_override = true;
    }
    const char* ar_env = std::getenv("RSX_ASPECT");
    const char* ar_owned = std::getenv("ACV_LAUNCHER_ASPECT");
    const bool launcher_owned_ar = (ar_owned && std::strcmp(ar_owned, "1") == 0);
    if (ar_env && ar_env[0] && !launcher_owned_ar) {
        cfg.user_rsx_aspect_override = true;
    }
    const char* jq_env = std::getenv("ACV_JQ_NATIVE");
    const char* jq_owned = std::getenv("ACV_LAUNCHER_JQ_NATIVE");
    const bool launcher_owned_jq = (jq_owned && std::strcmp(jq_owned, "1") == 0);
    if (jq_env && jq_env[0] && !launcher_owned_jq) {
        cfg.user_jq_native_override = true;
    }
    const char* vlang_owned = std::getenv("ACV_LAUNCHER_VFS_LANG");
    const bool launcher_owned_vlang = (vlang_owned && std::strcmp(vlang_owned, "1") == 0);
    const char* vroot_env = std::getenv("PS3_VFS_VOICE_ROOT");
    const char* tlang_env = std::getenv("PS3_VFS_TEXT_LANG");
    const char* slang_env = std::getenv("PS3_SYSUTIL_LANG");
    if (!launcher_owned_vlang &&
        ((vroot_env && vroot_env[0]) || (tlang_env && tlang_env[0]) || (slang_env && slang_env[0]))) {
        cfg.user_vfs_lang_override = true;
    }

    init_default_servers(cfg);
    control_schemes_init_builtins(cfg);
    // On Steam Deck hardware / SteamOS Gaming Mode, default fresh configs to native controller
    // controls & Steam Deck glyphs (persisted acv_launcher.ini overrides this if the user prefers KB+M).
    if (is_explicit_steam_deck_env()) {
        cfg.kbm_enabled = false;
        cfg.button_glyphs = ButtonGlyphMode::SteamDeck;
    }
    // Fresh configs start on a graphics preset (a saved acv_launcher.ini wins).
    apply_graphics_preset(cfg, is_explicit_steam_deck_env() ? kGraphicsPresetSteamDeck
                                                            : kGraphicsPresetBalanced);
    config_load(cfg);

    // Explicit CLI overrides not defaulted by run.sh win over saved INI values.
    if (const char* e = std::getenv("RSX_SCALE"); e && *e) {
        int sc = std::atoi(e);
        if (sc == 100 || sc == 150 || sc == 200 || sc == 300) cfg.rsx_scale = sc;
    }
    if (const char* e = std::getenv("RSX_AA"); e && *e) {
        int aa = std::atoi(e);
        if (aa >= 0 && aa <= 2) cfg.rsx_aa = aa;
    }
    if (const char* e = std::getenv("RSX_OUTFILTER"); e && *e) {
        int f = std::atoi(e);
        if (f >= 0 && f <= 3) cfg.rsx_outfilter = f;
    }
    // Display / graphics knobs this launcher exported itself (ACV_LAUNCHER_GFX=1, e.g. across a
    // relaunch) are not user overrides: the saved INI stays authoritative for them.
    const char* gfx_owned = std::getenv("ACV_LAUNCHER_GFX");
    if (!(gfx_owned && std::strcmp(gfx_owned, "1") == 0)) {
        if (const char* e = std::getenv("RSX_ANISO"); e && *e) {
            int an = std::atoi(e);
            if (an == 0 || an == 4 || an == 8 || an == 16) cfg.rsx_aniso = an;
        }
        if (const char* e = std::getenv("RSX_SHADOW_SCALE"); e && *e) {
            int ss = std::atoi(e);
            if (valid_shadow_scale(ss)) cfg.shadow_scale = ss;
        }
        if (const char* e = std::getenv("RSX_MIP_BIAS"); e && *e) {
            int mb = 0;
            if (parse_int_strict(e, mb) && valid_mip_bias(mb)) cfg.mip_bias = mb;
        }
        if (const char* e = std::getenv("RSX_VSYNC"); e && *e) {
            // 2..4 (hold n refreshes, native DXGI only) stay an env-only override; see config_apply_env.
            int vs = std::atoi(e);
            if (vs == 0 || vs == 1) cfg.vsync = vs;
        }
        if (const char* e = std::getenv("RSX_DISPLAY"); e && *e) {
            int di = 0;
            if (parse_int_strict(e, di) && valid_display_index(di)) cfg.display_index = di;
        }
        if (const char* e = std::getenv("RSX_WINDOW_MODE"); e && *e) {
            int wm = 0;
            if (parse_int_strict(e, wm) && valid_window_mode(wm)) config_set_window_mode(cfg, wm);
        }
    }
    if (const char* e = std::getenv("ACV_PERF_OVERLAY"); e && *e) {
        cfg.perf_overlay = perf_overlay_from_ini(e);
    }
    // Explicit overrides that no longer match the preset make it Custom.
    if (cfg.graphics_preset != kGraphicsPresetCustom &&
        detect_graphics_preset(cfg) != cfg.graphics_preset) {
        cfg.graphics_preset = kGraphicsPresetCustom;
    }
    if (const char* e = std::getenv("ACV_60FPS"); e && *e) {
        cfg.fps_60 = (std::strcmp(e, "1") == 0 || to_lower_ascii(e) == "true");
    } else if (const char* e2 = std::getenv("ACV_SP_60FPS"); e2 && *e2) {
        cfg.fps_60 = (std::strcmp(e2, "1") == 0 || to_lower_ascii(e2) == "true");
    }
    if (const char* e90 = std::getenv("ACV_90FPS"); e90 && *e90) {
        cfg.fps_90 = (std::strcmp(e90, "1") == 0 || to_lower_ascii(e90) == "true");
        if (cfg.fps_90) {
            cfg.fps_60 = true;
            cfg.fps_120 = false;
        }
    }
    if (const char* e120 = std::getenv("ACV_120FPS"); e120 && *e120) {
        cfg.fps_120 = (std::strcmp(e120, "1") == 0 || to_lower_ascii(e120) == "true");
        if (cfg.fps_120) {
            cfg.fps_60 = true;
            cfg.fps_90 = false;
        }
    }
    if (const char* e = std::getenv("PS3_NP_ONLINE_ID"); e && *e) {
        if (validate_online_id(e)) cfg.online_id = e;
    }
    if (const char* e = std::getenv("PS3_NET_P2P_PORT"); e && *e) {
        int pv = 0;
        if (parse_port_strict(e, 1024, 65535, pv)) {
            cfg.p2p_port = pv;
        }
    }
    // Preserve explicit RPCN_* / PSNR_SERVER / PS3_NET_ONLINE env overrides.
    bool got_env_rpcn_creds = false;
    if (const char* e = std::getenv("RPCN_USERNAME"); e && *e) {
        if (validate_online_id(e)) {
            cfg.rpcn_username = e;
            got_env_rpcn_creds = true;
        }
    }
    if (const char* e = std::getenv("RPCN_PASSWORD"); e && *e) {
        if (validate_rpcn_password(e)) {
            cfg.rpcn_password = e;
            got_env_rpcn_creds = true;
        }
    }
    if (const char* e = std::getenv("RPCN_TOKEN"); e && *e) {
        if (validate_rpcn_token(e)) {
            cfg.rpcn_token = e;
            got_env_rpcn_creds = true;
        }
    }
    const char* env_online = std::getenv("PS3_NET_ONLINE");
    const bool explicit_offline = (env_online && std::strcmp(env_online, "0") == 0);
    const bool explicit_online  = (env_online && *env_online && std::strcmp(env_online, "0") != 0);
    cfg.online_without_psnr = false;
    if (explicit_offline) {
        cfg.active_server_idx = static_cast<int>(NetMode::Offline);
    } else if (const char* rpcn = std::getenv("RPCN_SERVER"); rpcn && *rpcn) {
        std::string spec(rpcn);
        std::string host = spec;
        int port = 31313;
        auto colon = spec.rfind(':');
        if (colon != std::string::npos && spec.find(':') == colon) {
            host = spec.substr(0, colon);
            int pv = 0;
            if (parse_port_strict(spec.substr(colon + 1), 1, 65535, pv)) port = pv;
        }
        if (validate_server_host(host)) {
            std::string hlow = to_lower_ascii(host);
            while (!hlow.empty() && hlow.back() == '.') hlow.pop_back();
            if ((hlow == "v.overed.link" || hlow == "vd.overed.link") && port == 31313) {
                cfg.active_server_idx = static_cast<int>(NetMode::Overed);
            } else {
                cfg.custom_server_host = host;
                cfg.custom_server_port = port;
                cfg.custom_server_proto = ServerProtocol::Rpcn;
                if (const char* ins = std::getenv("RPCN_INSECURE_TLS"); ins && std::strcmp(ins, "1") == 0) {
                    cfg.custom_insecure_tls = true;
                }
                cfg.active_server_idx = static_cast<int>(NetMode::Custom);
            }
            if (got_env_rpcn_creds) {
                cfg.rpcn_cred_host = host;
                cfg.rpcn_env_creds = true;
            }
        }
    } else if (const char* psnr = std::getenv("PSNR_SERVER"); psnr && *psnr) {
        std::string spec(psnr);
        std::string host = spec;
        int port = 36100;
        auto colon = spec.rfind(':');
        if (colon != std::string::npos && spec.find(':') == colon) {
            host = spec.substr(0, colon);
            int pv = 0;
            if (parse_port_strict(spec.substr(colon + 1), 1, 65535, pv)) {
                port = pv;
            }
        }
        if (validate_server_host(host)) {
            std::string hlow = to_lower_ascii(host);
            while (!hlow.empty() && hlow.back() == '.') hlow.pop_back();
            if ((hlow == "v.overed.link" || hlow == "vd.overed.link") && port == 36100) {
                cfg.active_server_idx = static_cast<int>(NetMode::Independent);
            } else {
                cfg.custom_server_host = host;
                cfg.custom_server_port = port;
                cfg.custom_server_proto = ServerProtocol::Psnr;
                cfg.active_server_idx = static_cast<int>(NetMode::Custom);
            }
        }
    } else if (explicit_online) {
        cfg.online_without_psnr = true;
    }

    sync_custom_server_preset(cfg);
    if (got_env_rpcn_creds) {
        cfg.rpcn_env_creds = true;
    }
    if (const char* sm = std::getenv("OVEREDV_SAFE_MODE");
        sm && (std::strcmp(sm, "1") == 0 || to_lower_ascii(sm) == "true")) {
        apply_safe_mode_overrides(cfg);
        std::fprintf(stderr, "[ACV-CFG] Safe Mode active (Windowed 1280x720, Primary Monitor, Balanced, 30 FPS, Default GPU/Audio)\n");
    }
    profiles_refresh(cfg);
    if (!cfg.save_title_is_acvd) cfg.acv_active_profile = cfg.active_profile;
}

void config_set_save_title(LauncherConfig& cfg, bool is_acvd)
{
    if (cfg.acv_gamedata_root.empty() && !cfg.save_title_is_acvd) {
        cfg.acv_gamedata_root = cfg.gamedata_root;
        cfg.acv_default_savedata_dir = cfg.default_savedata_dir;
        cfg.acv_profiles_root = cfg.profiles_root;
    }
    if (cfg.save_title_is_acvd) {
        cfg.acvd_active_profile = cfg.active_profile.empty() ? "default" : cfg.active_profile;
    } else {
        cfg.acv_active_profile = cfg.active_profile.empty() ? "default" : cfg.active_profile;
    }
    cfg.save_title_is_acvd = is_acvd;
    if (is_acvd) {
        const fs::path acv_gd = u8_to_path(cfg.acv_gamedata_root.empty() ? cfg.gamedata_root : cfg.acv_gamedata_root);
        fs::path data_root = acv_gd.has_parent_path() ? acv_gd.parent_path() : u8_to_path(resolve_active_paths(cfg).data_dir);
        if (is_acvd_title_subdir(data_root)) {
            data_root = data_root.parent_path();
            const fs::path canonical_acv_gd = data_root / "gamedata";
            cfg.acv_gamedata_root = path_to_u8(canonical_acv_gd);
            cfg.acv_default_savedata_dir = path_to_u8(canonical_acv_gd / "savedata");
            cfg.acv_profiles_root = path_to_u8(canonical_acv_gd / "profiles");
        }
        const fs::path vd_gd = data_root / "acvd" / "gamedata";
        cfg.gamedata_root = path_to_u8(vd_gd);
        cfg.default_savedata_dir = path_to_u8(vd_gd / "savedata");
        cfg.profiles_root = path_to_u8(vd_gd / "profiles");
        cfg.active_profile = cfg.acvd_active_profile.empty() ? "default" : cfg.acvd_active_profile;
    } else {
        cfg.gamedata_root = cfg.acv_gamedata_root;
        cfg.default_savedata_dir = cfg.acv_default_savedata_dir;
        cfg.profiles_root = cfg.acv_profiles_root;
        cfg.active_profile = cfg.acv_active_profile.empty() ? "default" : cfg.acv_active_profile;
    }
    profiles_refresh(cfg);
    if (cfg.save_title_is_acvd) cfg.acvd_active_profile = cfg.active_profile;
    else cfg.acv_active_profile = cfg.active_profile;
}

std::string active_profile_savedata_dir(const LauncherConfig& cfg)
{
    const int idx = active_profile_index(cfg);
    if (idx >= 0 && idx < static_cast<int>(cfg.profiles.size()) &&
        !cfg.profiles[static_cast<size_t>(idx)].path.empty()) {
        return cfg.profiles[static_cast<size_t>(idx)].path;
    }
    return cfg.default_savedata_dir;
}

std::vector<SaveProfileInfo> list_acv_carryover_profiles(const LauncherConfig& cfg)
{
    std::vector<SaveProfileInfo> out;
    const std::string acv_def = !cfg.acv_default_savedata_dir.empty()
        ? cfg.acv_default_savedata_dir
        : path_to_u8(u8_to_path(resolve_active_paths(cfg).data_dir) / "gamedata" / "savedata");
    const std::string acv_profs = !cfg.acv_profiles_root.empty()
        ? cfg.acv_profiles_root
        : path_to_u8(u8_to_path(resolve_active_paths(cfg).data_dir) / "gamedata" / "profiles");

    auto try_add = [&](const std::string& id, const std::string& path, bool is_default) {
        const fs::path gp = u8_to_path(path) / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
        std::error_code ec;
        const auto st = fs::symlink_status(gp, ec);
        if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return;
        const auto sz = fs::file_size(gp, ec);
        if (ec || sz != 0x38510u) return;
        SaveProfileInfo info;
        info.id = id;
        info.display_name = is_default ? "Default" : id;
        info.path = path;
        info.is_default = is_default;
        inspect_profile_dir(info);
        out.push_back(std::move(info));
    };

    try_add("default", acv_def, true);
    std::error_code ec;
    const fs::path proot = u8_to_path(acv_profs);
    if (fs::is_directory(proot, ec)) {
        std::vector<SaveProfileInfo> custom;
        for (const auto& entry : fs::directory_iterator(proot, ec)) {
            if (ec) break;
            std::error_code sec;
            const auto st = entry.symlink_status(sec);
            if (sec || fs::is_symlink(st) || !fs::is_directory(st)) continue;
            const std::string name = path_to_u8(entry.path().filename());
            if (!validate_profile_name(name)) continue;
            const fs::path gp = entry.path() / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
            const auto gst = fs::symlink_status(gp, sec);
            if (sec || !fs::exists(gst) || fs::is_symlink(gst) || !fs::is_regular_file(gst)) continue;
            const auto sz = fs::file_size(gp, sec);
            if (sec || sz != 0x38510u) continue;
            SaveProfileInfo info;
            info.id = name;
            info.display_name = name;
            info.path = path_to_u8(entry.path());
            info.is_default = false;
            inspect_profile_dir(info);
            custom.push_back(std::move(info));
        }
        std::sort(custom.begin(), custom.end(), [](const SaveProfileInfo& a, const SaveProfileInfo& b) {
            return to_lower_ascii(a.id) < to_lower_ascii(b.id);
        });
        for (auto& p : custom) out.push_back(std::move(p));
    }
    return out;
}

bool import_acv_save_into_acvd_profile(const std::string& acv_profile_dir,
                                       const std::string& acvd_profile_dir,
                                       AcvToAcvdImportSummary* out_summary,
                                       std::string* err)
{
    if (out_summary) *out_summary = {};
    if (acv_profile_dir.empty() || acvd_profile_dir.empty()) {
        if (err) *err = "Source ACV or target ACVD save directory is empty";
        return false;
    }
    const fs::path src_root = u8_to_path(acv_profile_dir);
    const fs::path dst_root = u8_to_path(acvd_profile_dir);
    std::error_code ec;
    const auto src_st = fs::symlink_status(src_root, ec);
    if (ec || !fs::exists(src_st) || fs::is_symlink(src_st) || !fs::is_directory(src_st)) {
        if (err) *err = "ACV source save profile directory not found";
        return false;
    }
    const fs::path src_game = src_root / "BLUS30516GAMEDAT0C8";
    const fs::path src_gprog = src_game / "GPROG.DAT";
    const auto gp_st = fs::symlink_status(src_gprog, ec);
    if (ec || !fs::exists(gp_st) || fs::is_symlink(gp_st) || !fs::is_regular_file(gp_st)) {
        if (err) *err = "Selected ACV profile does not contain BLUS30516GAMEDAT0C8/GPROG.DAT";
        return false;
    }
    const auto gp_sz = fs::file_size(src_gprog, ec);
    if (ec || gp_sz != 0x38510u) {
        if (err) *err = "ACV GPROG.DAT has unexpected size (expected 230672 bytes)";
        return false;
    }
    const auto dst_st = fs::symlink_status(dst_root, ec);
    if (!ec && fs::exists(dst_st) && (fs::is_symlink(dst_st) || !fs::is_directory(dst_st))) {
        if (err) *err = "Target ACVD save directory is not a regular directory";
        return false;
    }
    fs::create_directories(dst_root, ec);
    if (ec) {
        if (err) *err = "Failed to initialize target ACVD save directory";
        return false;
    }

    AcvToAcvdImportSummary sum{};
    {
        uint32_t au = 0;
        float pt = 0.0f;
        read_gprog_pilot_info(acv_profile_dir, sum.pilot_name, au, pt);
    }

    auto copy_acv_slot = [&](const std::string& slot_name) -> bool {
        /* Never touch any BLUS31194* ACVD save folder; strictly copy BLUS30516* only. */
        if (slot_name.rfind("BLUS30516", 0) != 0) return true;
        const fs::path sdir = src_root / slot_name;
        std::error_code sec;
        const auto sst = fs::symlink_status(sdir, sec);
        if (sec || !fs::exists(sst) || fs::is_symlink(sst) || !fs::is_directory(sst)) return true;
        const fs::path ddir = dst_root / slot_name;
        const auto dst_slot_st = fs::symlink_status(ddir, sec);
        if (!sec && fs::exists(dst_slot_st) && fs::is_symlink(dst_slot_st)) return false;
        fs::create_directories(ddir, sec);
        if (sec) return false;
        int copied_here = 0;
        for (fs::directory_iterator it(sdir, sec); !sec && it != fs::directory_iterator(); it.increment(sec)) {
            std::error_code fe;
            const auto fst = it->symlink_status(fe);
            if (fe || fs::is_symlink(fst) || !fs::is_regular_file(fst)) continue;
            fs::copy_file(it->path(), ddir / it->path().filename(),
                          fs::copy_options::overwrite_existing, fe);
            if (fe) return false;
            copied_here++;
        }
        if (sec) return false;
        if (copied_here > 0) {
            sum.folders_copied++;
            sum.files_copied += copied_here;
        }
        return true;
    };

    if (!copy_acv_slot("BLUS30516GAMEDAT0C8") || !copy_acv_slot("BLUS30516PAINT014")) {
        if (err) *err = "Failed copying ACV save files into ACVD profile";
        return false;
    }
    for (fs::directory_iterator it(src_root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code de;
        if (!it->is_directory(de) || it->is_symlink(de)) continue;
        const std::string nm = path_to_u8(it->path().filename());
        if (nm == "BLUS30516GAMEDAT0C8" || nm == "BLUS30516PAINT014") continue;
        if (nm.rfind("BLUS30516ASSMBLY064", 0) == 0 ||
            nm.rfind("BLUS30516DESDOC", 0) == 0 ||
            nm.rfind("BLUS30516PAINT014", 0) == 0) {
            if (!copy_acv_slot(nm)) {
                if (err) *err = "Failed copying ACV companion schematic/paint folder: " + nm;
                return false;
            }
        }
    }
    ensure_acv_import_slot_metadata(acvd_profile_dir);
    if (out_summary) *out_summary = std::move(sum);
    return true;
}

bool is_acvd_profile_registered(const std::string& acvd_profile_dir, bool* out_has_gprog)
{
    if (out_has_gprog) *out_has_gprog = false;
    if (acvd_profile_dir.empty()) return false;
    const fs::path gprog = u8_to_path(acvd_profile_dir) / "BLUS31194GAME20C8" / "GPROG.DAT";
    std::error_code ec;
    const auto st = fs::symlink_status(gprog, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const auto sz = fs::file_size(gprog, ec);
    if (ec || sz < 0x16B38u) return false;
    if (out_has_gprog) *out_has_gprog = true;
    std::ifstream in(gprog, std::ios::binary);
    if (!in) return false;
    uint8_t hdr[16] = {};
    in.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (in.gcount() < 16) return false;
    auto be32 = [](const uint8_t* p) -> uint32_t {
        return (static_cast<uint32_t>(p[0]) << 24) |
               (static_cast<uint32_t>(p[1]) << 16) |
               (static_cast<uint32_t>(p[2]) << 8)  |
               static_cast<uint32_t>(p[3]);
    };
    /* BLUS31194 boot gate (0x008BE348 -> 0x008BED54 -> 0x00F43958):
     * +0x04 = online pilot registration timestamp, +0x0C = offline registration timestamp. */
    const uint32_t ts_online  = be32(hdr + 0x04);
    const uint32_t ts_offline = be32(hdr + 0x0C);
    return ts_offline != 0u || ts_online != 0u;
}

bool ensure_acv_import_slot_metadata(const std::string& acv_profile_dir)
{
    if (acv_profile_dir.empty()) return false;
    const fs::path root = u8_to_path(acv_profile_dir);
    std::error_code ec;
    const auto rst = fs::symlink_status(root, ec);
    if (ec || !fs::exists(rst) || fs::is_symlink(rst) || !fs::is_directory(rst)) return false;

    struct SlotMeta { const char* dir; const char* dat; const char* subtitle; };
    static constexpr SlotMeta kSlots[] = {
        { "BLUS30516GAMEDAT0C8", "GPROG.DAT",  "Play Data" },
        { "BLUS30516ASSMBLY064", "DESDOC.DAT", "AC Data" },
        { "BLUS30516PAINT014",   "PAINT.DAT",  "Paint & Emblem Data" },
    };
    bool ok = true;
    for (const auto& s : kSlots) {
        const fs::path sdir = root / s.dir;
        const auto dst = fs::symlink_status(sdir, ec);
        if (ec || !fs::exists(dst) || fs::is_symlink(dst) || !fs::is_directory(dst)) continue;
        const fs::path dat = sdir / s.dat;
        const auto dat_st = fs::symlink_status(dat, ec);
        if (ec || !fs::exists(dat_st) || fs::is_symlink(dat_st) || !fs::is_regular_file(dat_st)) continue;
        const fs::path sfo = sdir / "PARAM.SFO";
        const auto sfo_st = fs::symlink_status(sfo, ec);
        if (!ec && fs::exists(sfo_st)) continue; /* never overwrite existing PARAM.SFO */
        std::ostringstream oss;
        oss << "TITLE=ARMORED CORE V\n"
            << "SUB_TITLE=" << s.subtitle << "\n"
            << "DETAIL=\n"
            << "ATTRIBUTE=0\n"
            << "LIST_PARAM=\n";
        std::string werr;
        if (!write_file_atomic(path_to_u8(sfo), oss.str(), &werr)) {
            ok = false;
            continue;
        }
    }
    return ok;
}

AcvCarryoverStatus inspect_acv_carryover_status(const LauncherConfig& cfg,
                                                const std::string& acvd_profile_dir)
{
    AcvCarryoverStatus st{};
    st.acvd_registered = is_acvd_profile_registered(acvd_profile_dir, &st.acvd_has_gprog);

    const std::string pref = to_lower_ascii(cfg.acvd_carryover_profile);
    if (pref == "none" || pref == "off") {
        st.disabled = true;
        return st;
    }

    const auto acv_profs = list_acv_carryover_profiles(cfg);
    if (acv_profs.empty()) return st;

    const SaveProfileInfo* chosen = nullptr;
    if (!cfg.acvd_carryover_profile.empty()) {
        for (const auto& p : acv_profs) {
            if (p.id == cfg.acvd_carryover_profile) { chosen = &p; break; }
        }
    }
    if (!chosen && !cfg.acv_active_profile.empty()) {
        for (const auto& p : acv_profs) {
            if (p.id == cfg.acv_active_profile) { chosen = &p; break; }
        }
    }
    if (!chosen) chosen = &acv_profs.front();

    st.has_acv_source = true;
    st.source_profile_id = chosen->id;
    st.source_display_name = chosen->display_name;
    st.source_dir = chosen->path;

    auto has_regular_file = [](const fs::path& p) -> bool {
        std::error_code ec;
        const auto fst = fs::symlink_status(p, ec);
        return !ec && fs::exists(fst) && !fs::is_symlink(fst) && fs::is_regular_file(fst) &&
               fs::file_size(p, ec) > 0u && !ec;
    };
    const fs::path sroot = u8_to_path(chosen->path);
    st.has_acv_designs = has_regular_file(sroot / "BLUS30516ASSMBLY064" / "DESDOC.DAT");
    st.has_acv_paint   = has_regular_file(sroot / "BLUS30516PAINT014" / "PAINT.DAT");
    return st;
}

bool create_acvd_profile_for_carryover(LauncherConfig& cfg,
                                       const std::string& acv_profile_id,
                                       std::string* created_id_out,
                                       std::string* err)
{
    if (created_id_out) created_id_out->clear();
    if (!cfg.save_title_is_acvd) {
        if (err) *err = "ACV carryover profile creation requires ACVD save scope";
        return false;
    }
    const auto acv_profs = list_acv_carryover_profiles(cfg);
    const SaveProfileInfo* src = nullptr;
    if (!acv_profile_id.empty()) {
        for (const auto& p : acv_profs) {
            if (p.id == acv_profile_id) { src = &p; break; }
        }
    }
    if (!src && !acv_profs.empty()) src = &acv_profs.front();
    if (!src) {
        if (err) *err = "No valid Armored Core V (BLUS30516) save profile found";
        return false;
    }

    const std::string base = !src->pilot_name.empty() ? src->pilot_name
                           : (!src->id.empty() && src->id != "default" ? src->id : std::string("acv_import"));
    const std::string new_name = make_unique_profile_name(cfg, base, "_vd");
    if (!profile_create(cfg, new_name, err)) {
        return false;
    }
    cfg.active_profile = new_name;
    cfg.acvd_active_profile = new_name;
    cfg.acvd_carryover_profile = src->id;
    ensure_acv_import_slot_metadata(src->path);
    profiles_refresh(cfg);
    if (created_id_out) *created_id_out = new_name;
    return true;
}

void profiles_refresh(LauncherConfig& cfg)
{
    cfg.profiles.clear();

    SaveProfileInfo def;
    def.id = "default";
    def.display_name = "Default";
    def.path = cfg.default_savedata_dir;
    def.is_default = true;
    inspect_profile_dir(def);
    cfg.profiles.push_back(std::move(def));

    std::error_code ec;
    const fs::path prof_root = u8_to_path(cfg.profiles_root);
    if (fs::exists(prof_root, ec) && fs::is_directory(prof_root, ec)) {
        std::vector<SaveProfileInfo> custom;
        for (const auto& entry : fs::directory_iterator(prof_root, ec)) {
            if (ec) break;
            std::error_code st_ec;
            auto st = entry.symlink_status(st_ec);
            if (st_ec || !fs::is_directory(st) || fs::is_symlink(st)) continue;
            std::string name = path_to_u8(entry.path().filename());
            if (!validate_profile_name(name)) continue;

            SaveProfileInfo p;
            p.id = name;
            p.display_name = name;
            p.path = path_to_u8(entry.path());
            p.is_default = false;
            inspect_profile_dir(p);
            custom.push_back(std::move(p));
        }
        std::sort(custom.begin(), custom.end(), [](const SaveProfileInfo& a, const SaveProfileInfo& b) {
            return to_lower_ascii(a.id) < to_lower_ascii(b.id);
        });
        for (auto& p : custom) cfg.profiles.push_back(std::move(p));
    }

    // Ensure active_profile exists; fall back to default.
    bool found = false;
    for (const auto& p : cfg.profiles) {
        if (p.id == cfg.active_profile) { found = true; break; }
    }
    if (!found) cfg.active_profile = "default";
}

int active_profile_index(const LauncherConfig& cfg)
{
    for (size_t i = 0; i < cfg.profiles.size(); i++) {
        if (cfg.profiles[i].id == cfg.active_profile) return static_cast<int>(i);
    }
    return cfg.profiles.empty() ? -1 : 0;
}

bool profile_create(LauncherConfig& cfg, const std::string& name, std::string* err)
{
    if (!validate_profile_name(name, err)) return false;

    std::error_code ec;
    fs::create_directories(cfg.profiles_root, ec);
    if (ec) {
        if (err) *err = "Failed to create profiles directory";
        return false;
    }

    fs::path dst = fs::path(cfg.profiles_root) / name;
    if (!is_path_strictly_inside(dst, cfg.profiles_root)) {
        if (err) *err = "Invalid profile path";
        return false;
    }
    if (fs::exists(dst, ec)) {
        if (err) *err = "Profile already exists";
        return false;
    }
    if (!fs::create_directory(dst, ec) || ec) {
        if (err) *err = "Could not create profile directory";
        return false;
    }
    cfg.active_profile = name;
    profiles_refresh(cfg);
    return true;
}

bool profile_clone(LauncherConfig& cfg, const std::string& src_id, const std::string& dst_name,
                   std::string* err)
{
    if (!validate_profile_name(dst_name, err)) return false;

    std::string src_path;
    for (const auto& p : cfg.profiles) {
        if (p.id == src_id) { src_path = p.path; break; }
    }
    if (src_path.empty()) {
        if (err) *err = "Source profile not found";
        return false;
    }

    std::error_code ec;
    fs::create_directories(cfg.profiles_root, ec);
    if (ec) {
        if (err) *err = "Failed to create profiles directory";
        return false;
    }
    fs::path dst = fs::path(cfg.profiles_root) / dst_name;
    if (!is_path_strictly_inside(dst, cfg.profiles_root)) {
        if (err) *err = "Invalid destination path";
        return false;
    }
    if (fs::exists(dst, ec)) {
        if (err) *err = "Target profile already exists";
        return false;
    }
    if (!fs::create_directory(dst, ec) || ec) {
        if (err) *err = "Could not create target directory";
        return false;
    }

    // Safely copy regular files & directories without following symlinks.
    // Any I/O, permission, or directory error rolls back the entire clone so
    // an incomplete profile is never activated.
    auto rollback = [&](const char* msg) -> bool {
        std::error_code rm_ec;
        fs::remove_all(dst, rm_ec);
        if (err) *err = msg;
        return false;
    };

    auto src_st = fs::symlink_status(src_path, ec);
    if (ec) {
        return rollback("Cannot inspect source profile directory");
    }
    if (!fs::exists(src_st)) {
        if (src_id != "default") {
            return rollback("Source profile directory does not exist");
        }
    } else {
        if (fs::is_symlink(src_st) || !fs::is_directory(src_st)) {
            return rollback("Source profile is not a regular directory");
        }
        fs::path src_root(src_path);
        fs::recursive_directory_iterator it(src_root, fs::directory_options::none, ec);
        if (ec) {
            return rollback("Failed reading source profile directory");
        }
        fs::recursive_directory_iterator end;
        while (it != end) {
            std::error_code st_ec;
            auto st = it->symlink_status(st_ec);
            if (st_ec) {
                return rollback("Failed inspecting source profile entry");
            }
            if (!fs::is_symlink(st)) {
                fs::path rel = fs::relative(it->path(), src_root, st_ec);
                if (st_ec || rel.empty()) {
                    return rollback("Failed resolving relative save path");
                }
                const std::string top = to_lower_ascii(path_to_u8(*rel.begin()));
                if (top == "world_backups" || top == "world_synced.marker") {
                    if (fs::is_directory(st)) it.disable_recursion_pending();
                    it.increment(ec);
                    if (ec) {
                        return rollback("Failed traversing source profile directory");
                    }
                    continue;
                }
                fs::path out_p = dst / rel;
                if (!is_path_strictly_inside(out_p, dst)) {
                    return rollback("Refusing to write outside target profile");
                }
                if (fs::is_directory(st)) {
                    fs::create_directories(out_p, st_ec);
                    if (st_ec) return rollback("Failed creating cloned subdirectory");
                } else if (fs::is_regular_file(st)) {
                    fs::create_directories(out_p.parent_path(), st_ec);
                    if (st_ec) return rollback("Failed creating cloned parent directory");
                    fs::copy_file(it->path(), out_p, fs::copy_options::overwrite_existing, st_ec);
                    if (st_ec) return rollback("Failed copying save files");
                }
            }
            it.increment(ec);
            if (ec) {
                return rollback("Failed traversing source profile directory");
            }
        }
    }

    cfg.active_profile = dst_name;
    profiles_refresh(cfg);
    return true;
}

bool profile_delete(LauncherConfig& cfg, const std::string& id, std::string* err,
                    std::string* trash_path_out)
{
    if (trash_path_out) trash_path_out->clear();
    if (id == "default") {
        if (err) *err = "Default profile cannot be deleted";
        return false;
    }
    if (!validate_profile_name(id, err)) return false;

    const fs::path prof_root = u8_to_path(cfg.profiles_root);
    const fs::path target = prof_root / id;
    std::error_code ec;
    auto st = fs::symlink_status(target, ec);
    if (ec || !fs::exists(st)) {
        if (err) *err = "Profile does not exist";
        return false;
    }
    if (fs::is_symlink(st) || !fs::is_directory(st)) {
        if (err) *err = "Refusing to delete non-directory or symlink";
        return false;
    }
    if (!is_path_strictly_inside(target, cfg.profiles_root)) {
        if (err) *err = "Refusing to delete path outside profiles root";
        return false;
    }

    // Move to recoverable trash under <profiles_root>/.trash/<id>_<timestamp>/ (S5)
    // instead of unrecoverable fs::remove_all.
    const fs::path trash_root = prof_root / ".trash";
    const auto tst = fs::symlink_status(trash_root, ec);
    if (!ec && fs::exists(tst) && (fs::is_symlink(tst) || !fs::is_directory(tst))) {
        if (err) *err = "Refusing to use symlink or non-directory .trash path";
        return false;
    }
    ec.clear();
    fs::create_directories(trash_root, ec);
    if (ec) {
        if (err) *err = "Failed creating recoverable profile .trash directory";
        return false;
    }

    const std::time_t now_t = std::time(nullptr);
    char ts_buf[32];
    std::snprintf(ts_buf, sizeof(ts_buf), "%lld", static_cast<long long>(now_t));
    fs::path trash_dst = trash_root / (id + "_" + ts_buf);
    for (int seq = 1; seq <= 999; ++seq) {
        std::error_code check_ec;
        if (!fs::exists(fs::symlink_status(trash_dst, check_ec))) break;
        trash_dst = trash_root / (id + "_" + ts_buf + "_" + std::to_string(seq));
    }

    fs::rename(target, trash_dst, ec);
    if (ec) {
        // Cross-device / locked rename fallback: copy cleanly first, then remove source only on full success.
        std::error_code copy_ec;
        fs::create_directories(trash_dst, copy_ec);
        bool copy_ok = !copy_ec;
        if (copy_ok) {
            for (fs::recursive_directory_iterator it(target, fs::directory_options::skip_permission_denied, copy_ec);
                 !copy_ec && it != fs::recursive_directory_iterator(); it.increment(copy_ec)) {
                std::error_code sec;
                const auto est = it->symlink_status(sec);
                if (sec || fs::is_symlink(est)) continue;
                const fs::path rel = fs::relative(it->path(), target, sec);
                if (sec || rel.empty()) { copy_ok = false; break; }
                const fs::path out_p = trash_dst / rel;
                if (fs::is_directory(est)) {
                    fs::create_directories(out_p, sec);
                    if (sec) { copy_ok = false; break; }
                } else if (fs::is_regular_file(est)) {
                    fs::create_directories(out_p.parent_path(), sec);
                    if (sec) { copy_ok = false; break; }
                    fs::copy_file(it->path(), out_p, fs::copy_options::overwrite_existing, sec);
                    if (sec) { copy_ok = false; break; }
                }
            }
            if (copy_ec) copy_ok = false;
        }
        if (!copy_ok) {
            std::error_code clean_ec;
            fs::remove_all(trash_dst, clean_ec);
            if (err) *err = "Failed moving profile into recoverable .trash directory";
            return false;
        }
        std::error_code rm_ec;
        fs::remove_all(target, rm_ec);
        if (rm_ec) {
            if (err) *err = "Copied profile to .trash but failed removing original directory";
            return false;
        }
    }

    for (auto it = cfg.world_profile_bindings.begin(); it != cfg.world_profile_bindings.end(); ) {
        if (world_binding_key_matches_title(it->first, cfg.save_title_is_acvd) && it->second == id) {
            it = cfg.world_profile_bindings.erase(it);
        } else {
            ++it;
        }
    }
    if (trash_path_out) *trash_path_out = path_to_u8(trash_dst);
    if (cfg.active_profile == id) cfg.active_profile = "default";
    profiles_refresh(cfg);
    return true;
}

bool profile_reset_default(LauncherConfig& cfg, bool backup_first,
                           std::string* backup_path_out, std::string* err)
{
    if (backup_path_out) backup_path_out->clear();
    if (cfg.default_savedata_dir.empty()) {
        if (err) *err = "Default savedata directory is not configured";
        return false;
    }
    const fs::path root = u8_to_path(cfg.default_savedata_dir);
    std::error_code ec;
    const auto rst = fs::symlink_status(root, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        if (err) *err = "Cannot inspect default savedata directory";
        return false;
    }
    if (!fs::exists(rst)) {
        fs::create_directories(root, ec);
        if (ec) {
            if (err) *err = "Failed to initialize default savedata directory";
            return false;
        }
        profiles_refresh(cfg);
        return true;
    }
    if (fs::is_symlink(rst) || !fs::is_directory(rst)) {
        if (err) *err = "Refusing to reset symlink or non-directory savedata root";
        return false;
    }

    bool has_entries = false;
    for (fs::directory_iterator it(root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        has_entries = true;
        break;
    }
    if (ec) {
        if (err) *err = "Failed reading default savedata directory";
        return false;
    }

    if (backup_first && has_entries) {
        const fs::path base_dir = !cfg.gamedata_root.empty() ? u8_to_path(cfg.gamedata_root) : root.parent_path();
        const fs::path backups_dir = base_dir / "backups";
        fs::create_directories(backups_dir, ec);
        if (ec) {
            if (err) *err = "Failed creating backups directory before reset";
            return false;
        }
        std::time_t now = std::time(nullptr);
        std::tm tmv{};
#ifdef _WIN32
        localtime_s(&tmv, &now);
#else
        localtime_r(&now, &tmv);
#endif
        char ts[32];
        std::snprintf(ts, sizeof(ts), "%04d%02d%02d_%02d%02d%02d",
                      tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                      tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
        fs::path bdir = backups_dir / (std::string("default_pre_reset_") + ts);
        for (int n = 2; fs::exists(bdir, ec) && n < 100; ++n) {
            bdir = backups_dir / (std::string("default_pre_reset_") + ts + "_" + std::to_string(n));
        }
        fs::create_directory(bdir, ec);
        if (ec) {
            if (err) *err = "Failed creating pre-reset backup folder";
            return false;
        }
        fs::recursive_directory_iterator it(root, fs::directory_options::none, ec);
        if (ec) {
            if (err) *err = "Failed scanning default save for backup";
            return false;
        }
        for (fs::recursive_directory_iterator end; it != end; it.increment(ec)) {
            if (ec) {
                if (err) *err = "Failed traversing default save during backup";
                return false;
            }
            std::error_code st_ec;
            const auto st = it->symlink_status(st_ec);
            if (st_ec || fs::is_symlink(st)) continue;
            const fs::path rel = fs::relative(it->path(), root, st_ec);
            if (st_ec || rel.empty()) continue;
            const fs::path dst = bdir / rel;
            if (!is_path_strictly_inside(dst, bdir)) continue;
            if (fs::is_directory(st)) {
                fs::create_directories(dst, st_ec);
            } else if (fs::is_regular_file(st)) {
                fs::create_directories(dst.parent_path(), st_ec);
                fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, st_ec);
            }
            if (st_ec) {
                if (err) *err = "Failed copying save files to pre-reset backup";
                return false;
            }
        }
        if (backup_path_out) *backup_path_out = path_to_u8(bdir);
    }

    std::vector<fs::path> entries;
    for (fs::directory_iterator it(root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        entries.push_back(it->path());
    }
    if (ec) {
        if (err) *err = "Failed listing default savedata entries";
        return false;
    }
    for (const auto& entry : entries) {
        if (!is_path_strictly_inside(entry, root)) {
            if (err) *err = "Refusing to remove entry outside default savedata directory";
            return false;
        }
        fs::remove_all(entry, ec);
        if (ec) {
            if (err) *err = "Failed clearing default savedata directory";
            return false;
        }
    }
    for (auto it = cfg.world_profile_bindings.begin(); it != cfg.world_profile_bindings.end(); ) {
        if (world_binding_key_matches_title(it->first, cfg.save_title_is_acvd) && it->second == "default") {
            it = cfg.world_profile_bindings.erase(it);
        } else {
            ++it;
        }
    }
    profiles_refresh(cfg);
    return true;
}

std::vector<Rpcs3SaveCandidate> discover_rpcs3_saves(const LauncherConfig& cfg,
                                                     const std::string& extra_rpcs3_dir)
{
    std::vector<fs::path> rpcs3_roots;
    auto push_root = [&](const fs::path& p) {
        std::error_code ec;
        if (p.empty() || !fs::is_directory(p, ec)) return;
        const fs::path canon = fs::weakly_canonical(p, ec);
        const fs::path key = ec ? p : canon;
        for (const auto& ex : rpcs3_roots) {
            if (ex == key) return;
        }
        rpcs3_roots.push_back(key);
    };

    if (!extra_rpcs3_dir.empty()) {
        fs::path hint = u8_to_path(extra_rpcs3_dir);
        std::error_code hec;
        if (fs::is_regular_file(hint, hec)) {
            const fs::path app_home = u8_to_path(extra_rpcs3_dir + ".home");
            push_root(app_home / ".config" / "rpcs3");
            push_root(app_home);
            hint = hint.parent_path();
        }
        push_root(hint);
        push_root(hint / ".config" / "rpcs3");
    }
    if (const char* env_r = std::getenv("RPCS3_DIR"); env_r && env_r[0]) {
        push_root(u8_to_path(env_r));
    }
    if (!cfg.gamedata_root.empty()) {
        const fs::path gd = u8_to_path(cfg.gamedata_root);
        auto scan_env = [&](const fs::path& ep) {
            std::ifstream ef(ep);
            std::string line;
            while (std::getline(ef, line)) {
                while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
                if (line.rfind("export ", 0) == 0) {
                    line = line.substr(7);
                    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
                }
                if (line.rfind("RPCS3_DIR=", 0) == 0) {
                    std::string val = line.substr(10);
                    while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) val.pop_back();
                    if (val.size() >= 2 && val.front() == '\'' && val.back() == '\'') {
                        const std::string inner = val.substr(1, val.size() - 2);
                        std::string unq;
                        for (size_t i = 0; i < inner.size(); ) {
                            if (inner.compare(i, 4, "'\"'\"'") == 0) {
                                unq.push_back('\'');
                                i += 4;
                            } else {
                                unq.push_back(inner[i++]);
                            }
                        }
                        val = std::move(unq);
                    } else if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
                        val = val.substr(1, val.size() - 2);
                    }
                    if (!val.empty()) push_root(u8_to_path(val));
                }
            }
        };
        if (cfg.save_title_is_acvd) scan_env(gd / "acvd_paths.env");
        scan_env(gd / "acv_paths.env");
        if (!cfg.acv_gamedata_root.empty() && cfg.acv_gamedata_root != cfg.gamedata_root) {
            scan_env(u8_to_path(cfg.acv_gamedata_root) / "acv_paths.env");
        }
    }
#ifdef _WIN32
    if (const char* app = std::getenv("APPDATA"); app && app[0]) push_root(u8_to_path(app) / "rpcs3");
    if (const char* up = std::getenv("USERPROFILE"); up && up[0]) {
        push_root(u8_to_path(up) / "Documents" / "rpcs3");
        push_root(u8_to_path(up) / "Desktop" / "rpcs3");
    }
#else
    if (const char* home = std::getenv("HOME"); home && home[0]) {
        const fs::path h = u8_to_path(home);
        push_root(h / ".config" / "rpcs3");
        push_root(h / ".var" / "app" / "net.rpcs3.RPCS3" / "config" / "rpcs3");
    }
#endif

    const char* primary_dir = cfg.save_title_is_acvd ? "BLUS31194GAME20C8" : "BLUS30516GAMEDAT0C8";
    const char* paint_dir   = cfg.save_title_is_acvd ? "BLUS31194PAINT2014" : "BLUS30516PAINT014";
    std::vector<Rpcs3SaveCandidate> out;
    std::vector<fs::path> seen_dirs;
    for (const auto& r : rpcs3_roots) {
        const fs::path home_dir = r / "dev_hdd0" / "home";
        std::error_code ec;
        if (!fs::is_directory(home_dir, ec)) continue;
        for (fs::directory_iterator it(home_dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            const fs::path sv_root = it->path() / "savedata";
            const fs::path gprog = sv_root / primary_dir / "GPROG.DAT";
            if (!fs::is_regular_file(gprog, ec)) continue;
            const fs::path canon = fs::weakly_canonical(sv_root, ec);
            const fs::path key = ec ? sv_root : canon;
            bool dup = false;
            for (const auto& s : seen_dirs) {
                if (s == key) { dup = true; break; }
            }
            if (dup) continue;
            seen_dirs.push_back(key);

            Rpcs3SaveCandidate cand;
            cand.savedata_root = path_to_u8(sv_root);
            cand.user_id = path_to_u8(it->path().filename());
            read_gprog_pilot_info(cand.savedata_root, cand.pilot_name, cand.money_au, cand.playtime_sec);
            cand.has_paint = fs::is_directory(sv_root / paint_dir, ec);
            out.push_back(std::move(cand));
        }
    }
    std::sort(out.begin(), out.end(), [](const Rpcs3SaveCandidate& a, const Rpcs3SaveCandidate& b) {
        const bool a01 = (a.user_id == "00000001");
        const bool b01 = (b.user_id == "00000001");
        if (a01 != b01) return a01;
        return a.user_id < b.user_id;
    });
    return out;
}

bool import_rpcs3_save_profile(LauncherConfig& cfg,
                               const std::string& src_savedata_root,
                               const std::string& dst_name,
                               std::string* created_id_out,
                               std::string* err)
{
    if (created_id_out) created_id_out->clear();
    if (src_savedata_root.empty()) {
        if (err) *err = "No RPCS3 savedata source directory provided";
        return false;
    }
    fs::path src_root = u8_to_path(src_savedata_root);
    std::error_code ec;
    const bool is_acvd = cfg.save_title_is_acvd;
    const char* primary_dir = is_acvd ? "BLUS31194GAME20C8" : "BLUS30516GAMEDAT0C8";
    const uintmax_t expect_sz = is_acvd ? 0x16B38u : 0x38510u;
    if (src_root.filename() == primary_dir) {
        src_root = src_root.parent_path();
    }
    const fs::path src_game = src_root / primary_dir;
    const fs::path src_gprog = src_game / "GPROG.DAT";
    if (!fs::is_regular_file(src_gprog, ec) || fs::is_symlink(src_gprog, ec)) {
        if (err) *err = std::string("Selected RPCS3 folder does not contain ") + primary_dir + "/GPROG.DAT";
        return false;
    }
    const auto gprog_sz = fs::file_size(src_gprog, ec);
    if (ec || gprog_sz != expect_sz) {
        if (err) *err = is_acvd
            ? "RPCS3 Verdict Day GPROG.DAT has unexpected size (expected 92984 bytes)"
            : "RPCS3 GPROG.DAT has unexpected size (expected 230672 bytes)";
        return false;
    }

    std::string target_name = dst_name;
    if (target_name.empty()) {
        std::string pname;
        uint32_t au = 0;
        float pt = 0.0f;
        read_gprog_pilot_info(path_to_u8(src_root), pname, au, pt);
        target_name = make_unique_profile_name(cfg, pname.empty() ? std::string("rpcs3") : pname, "rpcs3");
    }
    if (!validate_profile_name(target_name, err)) {
        return false;
    }
    const fs::path dst_dir = u8_to_path(cfg.profiles_root) / u8_to_path(target_name);
    if (fs::exists(dst_dir, ec)) {
        if (err) *err = "Profile already exists: " + target_name;
        return false;
    }
    fs::create_directories(dst_dir, ec);
    if (ec) {
        if (err) *err = "Failed to create destination profile directory";
        return false;
    }

    auto copy_slot_dir = [&](const char* slot_name) -> bool {
        const fs::path sdir = src_root / slot_name;
        std::error_code sec;
        const auto sst = fs::symlink_status(sdir, sec);
        if (sec || !fs::exists(sst) || fs::is_symlink(sst) || !fs::is_directory(sst)) return true;
        const fs::path ddir = dst_dir / slot_name;
        fs::create_directories(ddir, sec);
        if (sec) return false;
        for (fs::directory_iterator it(sdir, sec); !sec && it != fs::directory_iterator(); it.increment(sec)) {
            std::error_code fe;
            const auto fst = it->symlink_status(fe);
            if (fe || fs::is_symlink(fst) || !fs::is_regular_file(fst)) continue;
            fs::copy_file(it->path(), ddir / it->path().filename(),
                          fs::copy_options::overwrite_existing, fe);
            if (fe) return false;
        }
        return !sec;
    };

    if (is_acvd) {
        static const char* const kAcvdSlots[] = {
            "BLUS31194GAME20C8",
            "BLUS31194PAINT2014",
            "BLUS31194DESIGN2064",
            "BLUS31194UNAC064",
            "BLUS31194CUSMAP064",
            "BLUS31194VSLOG064",
            "BLUS31194SSIMAGE064",
        };
        for (const char* s : kAcvdSlots) {
            if (!copy_slot_dir(s)) {
                fs::remove_all(dst_dir, ec);
                if (err) *err = std::string("Failed copying RPCS3 ACVD save folder: ") + s;
                return false;
            }
        }
    } else {
        if (!copy_slot_dir("BLUS30516GAMEDAT0C8") || !copy_slot_dir("BLUS30516PAINT014")) {
            fs::remove_all(dst_dir, ec);
            if (err) *err = "Failed copying RPCS3 save files into new profile";
            return false;
        }
        /* Copy optional companion schematic/emblem dirs (BLUS30516ASSMBLY064*, legacy BLUS30516DESDOC*, BLUS30516PAINT014*) */
        for (fs::directory_iterator it(src_root, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code de;
            if (!it->is_directory(de) || it->is_symlink(de)) continue;
            const std::string nm = path_to_u8(it->path().filename());
            if (nm == "BLUS30516GAMEDAT0C8" || nm == "BLUS30516PAINT014") continue;
            if (nm.rfind("BLUS30516ASSMBLY064", 0) == 0 ||
                nm.rfind("BLUS30516DESDOC", 0) == 0 ||
                nm.rfind("BLUS30516PAINT014", 0) == 0) {
                copy_slot_dir(nm.c_str());
            }
        }
        ensure_acv_import_slot_metadata(path_to_u8(dst_dir));
    }
    profiles_refresh(cfg);
    cfg.active_profile = target_name;
    if (cfg.save_title_is_acvd) cfg.acvd_active_profile = target_name;
    else cfg.acv_active_profile = target_name;
    if (created_id_out) *created_id_out = target_name;
    return true;
}

static std::time_t fs_file_mtime_sec(const fs::path& p)
{
    std::error_code ec;
    const auto ftime = fs::last_write_time(p, ec);
    if (ec) return 0;
    const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    return std::chrono::system_clock::to_time_t(sctp);
}

static std::string format_mtime_short(std::time_t t)
{
    if (t <= 0) return "";
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char out[32];
    std::snprintf(out, sizeof(out), "%04d-%02d-%02d %02d:%02d",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min);
    return out;
}

std::vector<RestoreBackupEntry> enumerate_restore_backups(const LauncherConfig& cfg)
{
    std::vector<RestoreBackupEntry> out;
    std::error_code ec;
    const auto paths = resolve_active_paths(cfg);

    /* 1. Exported .zip archives in <data_dir>/backups/ (or <data_dir>/acvd/backups/ for ACVD) */
    if (!paths.data_dir.empty()) {
        const fs::path zdir = cfg.save_title_is_acvd
            ? (u8_to_path(paths.data_dir) / "acvd" / "backups")
            : (u8_to_path(paths.data_dir) / "backups");
        if (fs::is_directory(zdir, ec)) {
            for (fs::directory_iterator it(zdir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                std::error_code fe;
                if (it->is_symlink(fe) || !it->is_regular_file(fe)) continue;
                const std::string ext = to_lower_ascii(path_to_u8(it->path().extension()));
                if (ext != ".zip") continue;
                RestoreBackupEntry e;
                e.kind = RestoreBackupKind::ZipArchive;
                e.path = path_to_u8(it->path());
                e.label = "[ZIP] " + path_to_u8(it->path().filename());
                e.mtime = fs_file_mtime_sec(it->path());
                e.detail = "Backup archive  |  " + format_mtime_short(e.mtime);
                out.push_back(std::move(e));
            }
        }
    }

    /* 2. Per-profile world_backups/GPROG_*.DAT snapshots across default + all profiles */
    auto scan_world_backups = [&](const fs::path& prof_dir, const std::string& slot_id) {
        std::error_code wec;
        const fs::path wb = prof_dir / "world_backups";
        if (!fs::is_directory(wb, wec)) return;
        for (fs::directory_iterator it(wb, wec); !wec && it != fs::directory_iterator(); it.increment(wec)) {
            std::error_code fe;
            if (it->is_symlink(fe)) continue;
            const std::string nm = path_to_u8(it->path().filename());
            if (it->is_directory(fe) && nm.rfind("pre_force_upload_", 0) == 0) {
                RestoreBackupEntry e;
                e.kind = RestoreBackupKind::PreForceUpload;
                e.path = path_to_u8(it->path());
                e.source_slot = slot_id;
                e.mtime = fs_file_mtime_sec(it->path());
                e.label = "[PRE-UPLOAD] " + slot_id + "  (" + nm.substr(17) + ")";
                e.detail = "World pre-Force-Upload backup  |  " + format_mtime_short(e.mtime);
                out.push_back(std::move(e));
                continue;
            }
            if (!it->is_regular_file(fe)) continue;
            if (nm.rfind("GPROG_", 0) != 0 || nm.size() < 11 || nm.substr(nm.size() - 4) != ".DAT") continue;
            RestoreBackupEntry e;
            e.kind = RestoreBackupKind::WorldAutoBackup;
            e.path = path_to_u8(it->path());
            e.source_slot = slot_id;
            e.mtime = fs_file_mtime_sec(it->path());
            e.label = "[WORLD SNAP] " + slot_id + "  (" + nm.substr(6, nm.size() - 10) + ")";
            e.detail = "Pre-session World snapshot  |  " + format_mtime_short(e.mtime);
            out.push_back(std::move(e));
        }
    };
    if (!cfg.default_savedata_dir.empty()) {
        scan_world_backups(u8_to_path(cfg.default_savedata_dir), "default");
    }
    if (!cfg.profiles_root.empty()) {
        const fs::path proot = u8_to_path(cfg.profiles_root);
        if (fs::is_directory(proot, ec)) {
            for (fs::directory_iterator it(proot, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                std::error_code de;
                if (it->is_symlink(de) || !it->is_directory(de)) continue;
                const std::string nm = path_to_u8(it->path().filename());
                if (nm == ".trash") {
                    /* 3. Recoverable deleted profiles in profiles/.trash/ */
                    std::error_code tec;
                    for (fs::directory_iterator tit(it->path(), tec); !tec && tit != fs::directory_iterator(); tit.increment(tec)) {
                        std::error_code tde;
                        if (tit->is_symlink(tde) || !tit->is_directory(tde)) continue;
                        RestoreBackupEntry e;
                        e.kind = RestoreBackupKind::TrashedProfile;
                        e.path = path_to_u8(tit->path());
                        e.source_slot = path_to_u8(tit->path().filename());
                        e.mtime = fs_file_mtime_sec(tit->path());
                        e.label = "[TRASH] " + e.source_slot;
                        e.detail = "Deleted profile recovery  |  " + format_mtime_short(e.mtime);
                        out.push_back(std::move(e));
                    }
                    continue;
                }
                scan_world_backups(it->path(), nm);
            }
        }
    }

    /* 4. Directory backups in <gamedata>/backups/ (default_pre_reset_*, pre_force_upload_*) */
    if (!cfg.gamedata_root.empty()) {
        const fs::path gd_bak = u8_to_path(cfg.gamedata_root) / "backups";
        if (fs::is_directory(gd_bak, ec)) {
            for (fs::directory_iterator it(gd_bak, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                std::error_code de;
                if (it->is_symlink(de) || !it->is_directory(de)) continue;
                const std::string nm = path_to_u8(it->path().filename());
                RestoreBackupEntry e;
                if (nm.rfind("default_pre_reset_", 0) == 0) {
                    e.kind = RestoreBackupKind::DefaultPreReset;
                    e.label = "[PRE-RESET] " + nm;
                    e.detail = "Default save pre-reset backup  |  ";
                } else if (nm.rfind("pre_force_upload_", 0) == 0) {
                    e.kind = RestoreBackupKind::PreForceUpload;
                    e.label = "[PRE-UPLOAD] " + nm;
                    e.detail = "World pre-Force-Upload backup  |  ";
                } else {
                    continue;
                }
                e.path = path_to_u8(it->path());
                e.source_slot = nm;
                e.mtime = fs_file_mtime_sec(it->path());
                e.detail += format_mtime_short(e.mtime);
                out.push_back(std::move(e));
            }
        }
    }

    std::sort(out.begin(), out.end(), [](const RestoreBackupEntry& a, const RestoreBackupEntry& b) {
        if (a.mtime != b.mtime) return a.mtime > b.mtime;
        return a.label < b.label;
    });
    return out;
}

bool restore_backup_as_new_profile(LauncherConfig& cfg,
                                   const RestoreBackupEntry& entry,
                                   std::string* created_id_out,
                                   std::string* err)
{
    if (created_id_out) created_id_out->clear();
    if (entry.path.empty()) {
        if (err) *err = "Backup entry path is empty";
        return false;
    }
    const fs::path src = u8_to_path(entry.path);
    std::error_code ec;

    if (entry.kind == RestoreBackupKind::WorldAutoBackup) {
        if (!fs::is_regular_file(src, ec) || fs::is_symlink(src, ec)) {
            if (err) *err = "World snapshot GPROG file not found";
            return false;
        }
        const std::string base = entry.source_slot.empty() ? "world_restore" : entry.source_slot;
        const std::string dst_name = make_unique_profile_name(cfg, base, "_restored");
        const fs::path dst_dir = u8_to_path(cfg.profiles_root) / u8_to_path(dst_name);
        std::error_code sz_ec;
        const auto src_sz = fs::file_size(src, sz_ec);
        const bool is_acvd_bak = cfg.save_title_is_acvd || (!sz_ec && src_sz == 0x16B38u);
        const char* game_subdir   = is_acvd_bak ? "BLUS31194GAME20C8"   : "BLUS30516GAMEDAT0C8";
        const char* paint_subdir  = is_acvd_bak ? "BLUS31194PAINT2014"  : "BLUS30516PAINT014";
        const char* design_subdir = is_acvd_bak ? "BLUS31194DESIGN2064" : "BLUS30516ASSMBLY064";
        const fs::path dst_game = dst_dir / game_subdir;
        fs::create_directories(dst_game, ec);
        if (ec) {
            if (err) *err = "Failed to create restored profile directory";
            return false;
        }
        fs::copy_file(src, dst_game / "GPROG.DAT", fs::copy_options::overwrite_existing, ec);
        if (ec) {
            fs::remove_all(dst_dir, ec);
            if (err) *err = "Failed copying GPROG snapshot";
            return false;
        }
        /* Restore paired companion PAINT_<stamp>.DAT, DESDOC_<stamp>.DAT, and (ACVD) UNAC_<stamp>.DAT if present. */
        const std::string fn = path_to_u8(src.filename());
        if (fn.rfind("GPROG_", 0) == 0) {
            const std::string suffix = fn.substr(6);
            auto copy_companion = [&](const fs::path& bak, const char* subdir, const char* file) -> bool {
                std::error_code cec;
                if (!fs::is_regular_file(bak, cec) || cec || fs::is_symlink(bak, cec) || cec) return true;
                fs::create_directories(dst_dir / subdir, cec);
                if (cec) return false;
                fs::copy_file(bak, dst_dir / subdir / file, fs::copy_options::overwrite_existing, cec);
                return !cec;
            };
            bool companions_ok =
                copy_companion(src.parent_path() / ("PAINT_" + suffix), paint_subdir, "PAINT.DAT") &&
                copy_companion(src.parent_path() / ("DESDOC_" + suffix), design_subdir, "DESDOC.DAT");
            if (companions_ok && is_acvd_bak) {
                companions_ok = copy_companion(src.parent_path() / ("UNAC_" + suffix), "BLUS31194UNAC064", "UNAC.DAT");
            }
            if (!companions_ok) {
                std::error_code rm_ec;
                fs::remove_all(dst_dir, rm_ec);
                if (err) *err = "Failed copying companion emblem/schematic snapshot";
                return false;
            }
        }
        if (!is_acvd_bak) {
            ensure_acv_import_slot_metadata(path_to_u8(dst_dir));
        }
        profiles_refresh(cfg);
        cfg.active_profile = dst_name;
        if (created_id_out) *created_id_out = dst_name;
        return true;
    }

    /* Directory-based backups (.trash, default_pre_reset, pre_force_upload) */
    if (!fs::is_directory(src, ec) || fs::is_symlink(src, ec)) {
        if (err) *err = "Backup directory not found";
        return false;
    }
    const std::string base = entry.source_slot.empty() ? "backup" : entry.source_slot;
    const std::string dst_name = make_unique_profile_name(cfg, base, "_restored");
    const fs::path dst_dir = u8_to_path(cfg.profiles_root) / u8_to_path(dst_name);
    fs::create_directories(dst_dir, ec);
    if (ec) {
        if (err) *err = "Failed to create destination profile directory";
        return false;
    }
    bool copied_any = false;
    bool copy_failed = false;
    for (fs::recursive_directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ie;
        const std::string nm = to_lower_ascii(path_to_u8(it->path().filename()));
        /* Skip world markers & nested world_backups so restored profile is a clean Independent save. */
        if (nm == "world_backups" || nm == "world_synced.marker" ||
            nm == ".overed_world_synced" || nm == ".world_synced") {
            if (it->is_directory(ie)) it.disable_recursion_pending();
            continue;
        }
        if (it->is_symlink(ie)) continue;
        const fs::path rel = fs::relative(it->path(), src, ie);
        if (ie || rel.empty()) { copy_failed = true; break; }
        const fs::path out_p = dst_dir / rel;
        if (it->is_directory(ie)) {
            fs::create_directories(out_p, ie);
            if (ie) { copy_failed = true; break; }
        } else if (it->is_regular_file(ie)) {
            fs::create_directories(out_p.parent_path(), ie);
            if (ie) { copy_failed = true; break; }
            fs::copy_file(it->path(), out_p, fs::copy_options::overwrite_existing, ie);
            if (ie) { copy_failed = true; break; }
            copied_any = true;
        }
    }
    if (ec || copy_failed || !copied_any) {
        std::error_code rm_ec;
        fs::remove_all(dst_dir, rm_ec);
        if (err) {
            *err = (ec || copy_failed) ? "Failed copying one or more files from backup directory"
                                       : "Backup directory contained no restorable save files";
        }
        return false;
    }
    profiles_refresh(cfg);
    cfg.active_profile = dst_name;
    if (created_id_out) *created_id_out = dst_name;
    return true;
}

static constexpr size_t kMaxCustomControlSchemes = 16;

static bool is_valid_control_scheme_slug(const std::string& s)
{
    if (s.empty() || s.size() > 32) return false;
    const std::string low = to_lower_ascii(s);
    if (low.rfind("builtin:", 0) == 0 || low == "launcher") return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static int parse_kbm_preset_str(const std::string& val)
{
    const std::string lv = to_lower_ascii(val);
    if (lv == "ac6" || lv == "ac6_modern" || lv == "1") return 1;
    if (lv == "ijkl" || lv == "ijkl_left" || lv == "left" || lv == "2") return 2;
    return 0;
}

static const char* kbm_preset_ini_token(int preset)
{
    if (preset == 1) return "ac6";
    if (preset == 2) return "ijkl";
    return "type_a";
}

bool validate_control_scheme_name(const std::string& name, std::string* err)
{
    const std::string t = trim_ascii(name);
    if (t.empty()) {
        if (err) *err = "Scheme name cannot be empty.";
        return false;
    }
    if (t.size() > 28) {
        if (err) *err = "Scheme name must be 28 characters or fewer.";
        return false;
    }
    for (unsigned char c : t) {
        if (c < 0x20u || c > 0x7Eu || c == '=' || c == '[' || c == ']' || c == '\\' || c == '/') {
            if (err) *err = "Use printable ASCII without = [ ] / \\.";
            return false;
        }
    }
    return true;
}

void control_schemes_init_builtins(LauncherConfig& cfg)
{
    std::vector<ControlScheme> custom;
    for (const auto& s : cfg.control_schemes) {
        if (!s.builtin && is_valid_control_scheme_slug(s.id)) {
            custom.push_back(s);
            if (custom.size() >= kMaxCustomControlSchemes) break;
        }
    }
    cfg.control_schemes.clear();
    cfg.control_schemes.push_back(ControlScheme{
        "builtin:classic", "ACV Classic (Type-A)", true, 0, "", ""
    });
    cfg.control_schemes.push_back(ControlScheme{
        "builtin:ac6", "Armored Core VI", true, 1, "", ""
    });
    cfg.control_schemes.push_back(ControlScheme{
        "builtin:ijkl", "IJKL Left-Handed", true, 2, "", ""
    });
    for (auto& s : custom) {
        cfg.control_schemes.push_back(std::move(s));
    }
    if (cfg.active_control_scheme.empty()) {
        cfg.active_control_scheme = "builtin:classic";
    }
}

static int find_control_scheme_index_ci(const LauncherConfig& cfg, const std::string& id)
{
    const std::string want = to_lower_ascii(id);
    for (size_t i = 0; i < cfg.control_schemes.size(); ++i) {
        if (to_lower_ascii(cfg.control_schemes[i].id) == want) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int active_control_scheme_index(const LauncherConfig& cfg)
{
    if (cfg.control_schemes.empty()) return -1;
    const int idx = find_control_scheme_index_ci(cfg, cfg.active_control_scheme);
    return (idx >= 0) ? idx : 0;
}

const ControlScheme& active_control_scheme_const(const LauncherConfig& cfg)
{
    static const ControlScheme kFallback{
        "builtin:classic", "ACV Classic (Type-A)", true, 0, "", ""
    };
    const int idx = active_control_scheme_index(cfg);
    if (idx < 0 || idx >= static_cast<int>(cfg.control_schemes.size())) return kFallback;
    return cfg.control_schemes[static_cast<size_t>(idx)];
}

void control_scheme_sync_legacy_fields(LauncherConfig& cfg)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const ControlScheme& s = active_control_scheme_const(cfg);
    cfg.active_control_scheme = s.id;
    cfg.kbm_preset = std::clamp(s.base_preset, 0, 2);
    cfg.pad_keys_custom = sanitize_pad_keys_custom(s.pad_keys_overrides);
}

bool control_scheme_select(LauncherConfig& cfg, const std::string& id)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const int idx = find_control_scheme_index_ci(cfg, id);
    if (idx < 0) return false;
    cfg.active_control_scheme = cfg.control_schemes[static_cast<size_t>(idx)].id;
    control_scheme_sync_legacy_fields(cfg);
    return true;
}

static std::string make_unique_scheme_slug(const LauncherConfig& cfg, const std::string& display_name)
{
    std::string base;
    for (char ch : display_name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            base.push_back(ch);
        } else if (ch >= 'A' && ch <= 'Z') {
            base.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else if (ch == ' ' && !base.empty() && base.back() != '_') {
            base.push_back('_');
        }
        if (base.size() >= 24) break;
    }
    while (!base.empty() && (base.back() == '_' || base.back() == '-')) base.pop_back();
    if (base.empty() || !is_valid_control_scheme_slug(base)) base = "custom";
    if (find_control_scheme_index_ci(cfg, base) < 0) return base;
    for (int n = 2; n < 1000; ++n) {
        std::string cand = base.substr(0, 24) + "_" + std::to_string(n);
        if (is_valid_control_scheme_slug(cand) && find_control_scheme_index_ci(cfg, cand) < 0) {
            return cand;
        }
    }
    return "custom_scheme";
}

static size_t count_custom_schemes(const LauncherConfig& cfg)
{
    size_t n = 0;
    for (const auto& s : cfg.control_schemes) if (!s.builtin) ++n;
    return n;
}

bool control_scheme_create(LauncherConfig& cfg, const std::string& name, int base_preset,
                           std::string* err)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    if (count_custom_schemes(cfg) >= kMaxCustomControlSchemes) {
        if (err) *err = "Maximum of 16 custom control schemes reached.";
        return false;
    }
    const std::string trimmed = trim_ascii(name);
    if (!validate_control_scheme_name(trimmed, err)) return false;
    for (const auto& s : cfg.control_schemes) {
        if (to_lower_ascii(s.name) == to_lower_ascii(trimmed)) {
            if (err) *err = "A control scheme with that name already exists.";
            return false;
        }
    }
    ControlScheme ns{};
    ns.id          = make_unique_scheme_slug(cfg, trimmed);
    ns.name        = trimmed;
    ns.builtin     = false;
    ns.base_preset = std::clamp(base_preset, 0, 2);
    cfg.control_schemes.push_back(ns);
    cfg.active_control_scheme = ns.id;
    control_scheme_sync_legacy_fields(cfg);
    return true;
}

bool control_scheme_clone(LauncherConfig& cfg, const std::string& src_id, const std::string& new_name,
                          std::string* err)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const int src_idx = find_control_scheme_index_ci(cfg, src_id);
    if (src_idx < 0) {
        if (err) *err = "Source control scheme not found.";
        return false;
    }
    const ControlScheme src = cfg.control_schemes[static_cast<size_t>(src_idx)];
    if (!control_scheme_create(cfg, new_name, src.base_preset, err)) return false;
    auto& dst = cfg.control_schemes.back();
    dst.pad_keys_overrides = sanitize_pad_keys_custom(src.pad_keys_overrides);
    dst.pad_map            = sanitize_pad_map(src.pad_map);
    control_scheme_sync_legacy_fields(cfg);
    return true;
}

bool control_scheme_rename(LauncherConfig& cfg, const std::string& id, const std::string& new_name,
                           std::string* err)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const int idx = find_control_scheme_index_ci(cfg, id);
    if (idx < 0) {
        if (err) *err = "Control scheme not found.";
        return false;
    }
    if (cfg.control_schemes[static_cast<size_t>(idx)].builtin) {
        if (err) *err = "Built-in presets cannot be renamed (clone it first).";
        return false;
    }
    const std::string trimmed = trim_ascii(new_name);
    if (!validate_control_scheme_name(trimmed, err)) return false;
    for (size_t i = 0; i < cfg.control_schemes.size(); ++i) {
        if (static_cast<int>(i) != idx &&
            to_lower_ascii(cfg.control_schemes[i].name) == to_lower_ascii(trimmed)) {
            if (err) *err = "A control scheme with that name already exists.";
            return false;
        }
    }
    cfg.control_schemes[static_cast<size_t>(idx)].name = trimmed;
    return true;
}

bool control_scheme_delete(LauncherConfig& cfg, const std::string& id, std::string* err)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const int idx = find_control_scheme_index_ci(cfg, id);
    if (idx < 0) {
        if (err) *err = "Control scheme not found.";
        return false;
    }
    if (cfg.control_schemes[static_cast<size_t>(idx)].builtin) {
        if (err) *err = "Built-in presets cannot be deleted.";
        return false;
    }
    const bool was_active = (to_lower_ascii(cfg.active_control_scheme) ==
                             to_lower_ascii(cfg.control_schemes[static_cast<size_t>(idx)].id));
    cfg.control_schemes.erase(cfg.control_schemes.begin() + idx);
    if (was_active) {
        cfg.active_control_scheme = "builtin:classic";
    }
    control_scheme_sync_legacy_fields(cfg);
    return true;
}

int control_scheme_ensure_editable(LauncherConfig& cfg, std::string* err)
{
    if (cfg.control_schemes.empty()) control_schemes_init_builtins(cfg);
    const int idx = active_control_scheme_index(cfg);
    if (idx >= 0 && !cfg.control_schemes[static_cast<size_t>(idx)].builtin) {
        return idx;
    }
    const ControlScheme src = active_control_scheme_const(cfg);
    std::string base_lbl = "Classic Custom";
    if (src.base_preset == 1) base_lbl = "AC6 Custom";
    else if (src.base_preset == 2) base_lbl = "IJKL Custom";

    std::string candidate = base_lbl;
    for (int n = 2; n < 100; ++n) {
        bool clash = false;
        for (const auto& s : cfg.control_schemes) {
            if (to_lower_ascii(s.name) == to_lower_ascii(candidate)) { clash = true; break; }
        }
        if (!clash) break;
        candidate = base_lbl + " " + std::to_string(n);
    }
    if (!control_scheme_clone(cfg, src.id, candidate, err)) return -1;
    return active_control_scheme_index(cfg);
}

std::string effective_pad_keys_for_config(const LauncherConfig& cfg)
{
    if (!cfg.kbm_enabled) return {};
    if (cfg.control_schemes.empty()) {
        return build_effective_pad_keys(static_cast<KbmPreset>(std::clamp(cfg.kbm_preset, 0, 2)),
                                        cfg.pad_keys_custom);
    }
    const ControlScheme& s = active_control_scheme_const(cfg);
    if (s.builtin && (!cfg.pad_keys_custom.empty() || std::clamp(cfg.kbm_preset, 0, 2) != s.base_preset)) {
        return build_effective_pad_keys(static_cast<KbmPreset>(std::clamp(cfg.kbm_preset, 0, 2)),
                                        cfg.pad_keys_custom);
    }
    return build_effective_pad_keys(static_cast<KbmPreset>(std::clamp(s.base_preset, 0, 2)),
                                    s.pad_keys_overrides);
}

std::string effective_pad_map_for_config(const LauncherConfig& cfg)
{
    if (cfg.control_schemes.empty()) return {};
    const ControlScheme& s = active_control_scheme_const(cfg);
    return sanitize_pad_map(s.pad_map);
}

static constexpr size_t kMaxCustomServerBookmarks = 16;

static bool is_valid_server_bookmark_slug(const std::string& s)
{
    if (s.empty() || s.size() > 32) return false;
    const std::string low = to_lower_ascii(s);
    if (low == "overed" || low == "official" || low == "launcher" || low.rfind("builtin:", 0) == 0)
        return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool validate_server_bookmark_name(const std::string& name, std::string* err)
{
    const std::string t = trim_ascii(name);
    if (t.empty()) {
        if (err) *err = "Bookmark name cannot be empty.";
        return false;
    }
    if (t.size() > 28) {
        if (err) *err = "Bookmark name must be 28 characters or fewer.";
        return false;
    }
    for (unsigned char c : t) {
        if (c < 0x20u || c > 0x7Eu || c == '=' || c == '[' || c == ']' || c == '\\' || c == '/') {
            if (err) *err = "Use printable ASCII without = [ ] / \\.";
            return false;
        }
    }
    return true;
}

int find_server_bookmark_index(const LauncherConfig& cfg, const std::string& id)
{
    if (id.empty()) return -1;
    const std::string want = to_lower_ascii(id);
    for (size_t i = 0; i < cfg.custom_server_bookmarks.size(); ++i) {
        if (to_lower_ascii(cfg.custom_server_bookmarks[i].id) == want) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

static bool bookmark_matches_active_custom_fields(const LauncherConfig& cfg,
                                                  const CustomServerBookmark& bm)
{
    return to_lower_ascii(bm.host) == to_lower_ascii(cfg.custom_server_host) &&
           bm.port == cfg.custom_server_port &&
           bm.proto == cfg.custom_server_proto &&
           bm.insecure_tls == cfg.custom_insecure_tls &&
           bm.status_port == cfg.custom_status_port &&
           bm.world_mode == cfg.world_mode &&
           to_lower_ascii(bm.world_host) == to_lower_ascii(cfg.world_server_host) &&
           bm.world_port == cfg.world_server_port &&
           bm.world_pubkey_path == cfg.world_pubkey_path;
}

int active_server_bookmark_index(const LauncherConfig& cfg)
{
    const int idx = find_server_bookmark_index(cfg, cfg.active_custom_bookmark);
    if (idx >= 0 &&
        bookmark_matches_active_custom_fields(cfg, cfg.custom_server_bookmarks[static_cast<size_t>(idx)])) {
        return idx;
    }
    for (size_t i = 0; i < cfg.custom_server_bookmarks.size(); ++i) {
        if (bookmark_matches_active_custom_fields(cfg, cfg.custom_server_bookmarks[i])) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

static std::string make_unique_server_bookmark_slug(const LauncherConfig& cfg,
                                                    const std::string& display_name)
{
    std::string base;
    for (char ch : display_name) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            base.push_back(ch);
        } else if (ch >= 'A' && ch <= 'Z') {
            base.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else if ((ch == ' ' || ch == '.' || ch == ':') && !base.empty() && base.back() != '_') {
            base.push_back('_');
        }
        if (base.size() >= 24) break;
    }
    while (!base.empty() && (base.back() == '_' || base.back() == '-')) base.pop_back();
    if (base.empty() || !is_valid_server_bookmark_slug(base)) base = "server";
    if (find_server_bookmark_index(cfg, base) < 0) return base;
    for (int n = 2; n < 1000; ++n) {
        std::string cand = base.substr(0, 24) + "_" + std::to_string(n);
        if (is_valid_server_bookmark_slug(cand) && find_server_bookmark_index(cfg, cand) < 0) {
            return cand;
        }
    }
    return "custom_server";
}

bool server_bookmark_save_current(LauncherConfig& cfg, const std::string& name,
                                  std::string* out_id, std::string* err)
{
    if (out_id) out_id->clear();
    const std::string trimmed = trim_ascii(name);
    if (!validate_server_bookmark_name(trimmed, err)) return false;
    if (!validate_server_host(cfg.custom_server_host, err)) return false;
    if (cfg.custom_server_port < 1 || cfg.custom_server_port > 65535) {
        if (err) *err = "Custom server port must be 1..65535.";
        return false;
    }
    if (cfg.custom_status_port < 0 || cfg.custom_status_port > 65535) {
        if (err) *err = "Custom status port must be 0..65535.";
        return false;
    }
    const std::string eff_world_host = cfg.world_server_host.empty()
        ? cfg.custom_server_host : cfg.world_server_host;
    if (!validate_server_host(eff_world_host, err)) return false;
    if (cfg.world_server_port < 1 || cfg.world_server_port > 65535) {
        if (err) *err = "World Gate port must be 1..65535.";
        return false;
    }
    if (!validate_world_pubkey_path(cfg.world_pubkey_path, err)) return false;
    if (is_official_overed_host(cfg.custom_server_host)) {
        if (err) *err = "Official overed.link servers already have dedicated launcher cards.";
        return false;
    }

    int existing_idx = -1;
    for (size_t i = 0; i < cfg.custom_server_bookmarks.size(); ++i) {
        if (to_lower_ascii(cfg.custom_server_bookmarks[i].name) == to_lower_ascii(trimmed)) {
            existing_idx = static_cast<int>(i);
            break;
        }
    }
    if (existing_idx < 0 && cfg.custom_server_bookmarks.size() >= kMaxCustomServerBookmarks) {
        if (err) *err = "Maximum of 16 custom server bookmarks reached.";
        return false;
    }

    CustomServerBookmark bm{};
    bm.id = (existing_idx >= 0)
        ? cfg.custom_server_bookmarks[static_cast<size_t>(existing_idx)].id
        : make_unique_server_bookmark_slug(cfg, trimmed);
    bm.name              = trimmed;
    bm.host              = cfg.custom_server_host;
    bm.port              = cfg.custom_server_port;
    bm.proto             = cfg.custom_server_proto;
    bm.insecure_tls      = cfg.custom_insecure_tls;
    bm.status_port       = cfg.custom_status_port;
    bm.world_mode        = cfg.world_mode;
    bm.world_host        = eff_world_host;
    bm.world_port        = cfg.world_server_port;
    bm.world_pubkey_path = cfg.world_pubkey_path;

    if (existing_idx >= 0) {
        cfg.custom_server_bookmarks[static_cast<size_t>(existing_idx)] = bm;
    } else {
        cfg.custom_server_bookmarks.push_back(bm);
    }
    cfg.active_custom_bookmark = bm.id;
    if (out_id) *out_id = bm.id;
    return true;
}

bool server_bookmark_select(LauncherConfig& cfg, const std::string& id, std::string* err)
{
    const int idx = find_server_bookmark_index(cfg, id);
    if (idx < 0) {
        if (err) *err = "Server bookmark not found.";
        return false;
    }
    const CustomServerBookmark& bm = cfg.custom_server_bookmarks[static_cast<size_t>(idx)];
    if (!validate_server_host(bm.host, err)) return false;
    if (!validate_world_pubkey_path(bm.world_pubkey_path, err)) return false;

    if (cfg.servers.empty()) init_default_servers(cfg);
    cfg.active_server_idx      = static_cast<int>(NetMode::Custom);
    cfg.online_without_psnr    = false;
    cfg.custom_server_host     = bm.host;
    cfg.custom_server_port     = (bm.port >= 1 && bm.port <= 65535)
        ? bm.port : (bm.proto == ServerProtocol::Rpcn ? 31313 : 36100);
    cfg.custom_server_proto    = bm.proto;
    cfg.custom_insecure_tls    = is_official_overed_host(bm.host) ? false : bm.insecure_tls;
    cfg.custom_status_port     = (bm.status_port >= 0 && bm.status_port <= 65535) ? bm.status_port : 0;
    cfg.world_mode             = bm.world_mode && !bm.world_pubkey_path.empty();
    cfg.world_server_host      = validate_server_host(bm.world_host) ? bm.world_host : bm.host;
    cfg.world_server_port      = (bm.world_port >= 1 && bm.world_port <= 65535) ? bm.world_port : 50017;
    /* Strict RSA public-key isolation: always overwrite (or clear) world_pubkey_path. */
    cfg.world_pubkey_path      = bm.world_pubkey_path;
    cfg.active_custom_bookmark = bm.id;
    sync_custom_server_preset(cfg);

    /* Strict RPCN session host isolation: never inherit verified status across distinct hosts. */
    if (to_lower_ascii(cfg.rpcn_cred_host) != to_lower_ascii(bm.host)) {
        cfg.rpcn_verified = false;
    }
    if (cfg.world_mode) {
        (void)auto_select_world_profile_for_account(cfg);
    }
    return true;
}

bool server_bookmark_delete(LauncherConfig& cfg, const std::string& id, std::string* err)
{
    const int idx = find_server_bookmark_index(cfg, id);
    if (idx < 0) {
        if (err) *err = "Server bookmark not found.";
        return false;
    }
    const bool was_active =
        (to_lower_ascii(cfg.active_custom_bookmark) ==
         to_lower_ascii(cfg.custom_server_bookmarks[static_cast<size_t>(idx)].id));
    cfg.custom_server_bookmarks.erase(cfg.custom_server_bookmarks.begin() + idx);
    if (was_active) {
        cfg.active_custom_bookmark.clear();
    }
    return true;
}

bool config_load(LauncherConfig& cfg)
{
    control_schemes_init_builtins(cfg);
    cfg.custom_server_bookmarks.clear();
    load_rpcn_account_file(cfg);

    std::ifstream in(u8_to_path(cfg.ini_path));
    if (!in.is_open()) return false;

    bool saw_net_mode = false;
    bool saw_window_mode = false;
    bool saw_borderless = false;
    bool saw_graphics_preset = false;
    bool saw_shadow_scale = false;
    bool saw_mip_bias = false;
    bool saw_active_scheme = false;
    bool migrated_from_local = false;
    std::string legacy_local_host = "127.0.0.1";
    int legacy_local_port = 36100;
    ServerProtocol legacy_local_proto = ServerProtocol::Psnr;
    int raw_server_idx = -1;
    std::string section = "launcher";
    int cur_scheme_idx = -1;
    int cur_bookmark_idx = -1;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_ascii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t[0] == '[') {
            auto rb = t.find(']');
            if (rb != std::string::npos && rb > 1) {
                section = trim_ascii(t.substr(1, rb - 1));
                cur_scheme_idx = -1;
                cur_bookmark_idx = -1;
                if (section.rfind("scheme.", 0) == 0) {
                    const std::string sid = section.substr(7);
                    if (is_valid_control_scheme_slug(sid)) {
                        int existing = find_control_scheme_index_ci(cfg, sid);
                        if (existing >= 0 && !cfg.control_schemes[static_cast<size_t>(existing)].builtin) {
                            cur_scheme_idx = existing;
                        } else if (existing < 0 && count_custom_schemes(cfg) < kMaxCustomControlSchemes) {
                            ControlScheme ns{};
                            ns.id = sid;
                            ns.name = sid;
                            ns.builtin = false;
                            cfg.control_schemes.push_back(ns);
                            cur_scheme_idx = static_cast<int>(cfg.control_schemes.size()) - 1;
                        }
                    }
                } else if (section.rfind("server_bookmark.", 0) == 0) {
                    const std::string bid = section.substr(16);
                    if (is_valid_server_bookmark_slug(bid)) {
                        int existing = find_server_bookmark_index(cfg, bid);
                        if (existing >= 0) {
                            cur_bookmark_idx = existing;
                        } else if (cfg.custom_server_bookmarks.size() < kMaxCustomServerBookmarks) {
                            CustomServerBookmark nb{};
                            nb.id = bid;
                            nb.name = bid;
                            cfg.custom_server_bookmarks.push_back(nb);
                            cur_bookmark_idx = static_cast<int>(cfg.custom_server_bookmarks.size()) - 1;
                        }
                    }
                }
            }
            continue;
        }
        auto eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_ascii(t.substr(0, eq));
        std::string val = trim_ascii(t.substr(eq + 1));

        if (section.rfind("scheme.", 0) == 0) {
            if (cur_scheme_idx >= 0 && cur_scheme_idx < static_cast<int>(cfg.control_schemes.size())) {
                auto& sc = cfg.control_schemes[static_cast<size_t>(cur_scheme_idx)];
                if (key == "name") {
                    if (validate_control_scheme_name(val)) sc.name = trim_ascii(val);
                } else if (key == "base") {
                    sc.base_preset = parse_kbm_preset_str(val);
                } else if (key == "pad_keys") {
                    sc.pad_keys_overrides = sanitize_pad_keys_custom(val);
                } else if (key == "pad_map") {
                    sc.pad_map = sanitize_pad_map(val);
                }
            }
            continue;
        }
        if (section.rfind("server_bookmark.", 0) == 0) {
            if (cur_bookmark_idx >= 0 && cur_bookmark_idx < static_cast<int>(cfg.custom_server_bookmarks.size())) {
                auto& bm = cfg.custom_server_bookmarks[static_cast<size_t>(cur_bookmark_idx)];
                if (key == "name") {
                    if (validate_server_bookmark_name(val)) bm.name = trim_ascii(val);
                } else if (key == "host") {
                    if (validate_server_host(val) && !is_official_overed_host(val)) bm.host = val;
                } else if (key == "port") {
                    int p = 0;
                    if (parse_port_strict(val, 1, 65535, p)) bm.port = p;
                } else if (key == "proto") {
                    const std::string lv = to_lower_ascii(val);
                    bm.proto = (lv == "rpcn" || lv == "0") ? ServerProtocol::Rpcn : ServerProtocol::Psnr;
                } else if (key == "insecure_tls") {
                    bm.insecure_tls = (val == "1" || to_lower_ascii(val) == "true");
                } else if (key == "status_port") {
                    int sp = 0;
                    if (val == "0") bm.status_port = 0;
                    else if (parse_port_strict(val, 1, 65535, sp)) bm.status_port = sp;
                } else if (key == "world_mode") {
                    bm.world_mode = (val == "1" || to_lower_ascii(val) == "true");
                } else if (key == "world_host") {
                    if (validate_server_host(val)) bm.world_host = val;
                } else if (key == "world_port") {
                    int wp = 0;
                    if (parse_port_strict(val, 1, 65535, wp)) bm.world_port = wp;
                } else if (key == "world_pubkey_path") {
                    if (validate_world_pubkey_path(val)) bm.world_pubkey_path = val;
                }
            }
            continue;
        }
        if (to_lower_ascii(section) != "launcher") continue;

        if (key == "active_profile") {
            if (val == "default" || validate_profile_name(val)) {
                cfg.acv_active_profile = val;
                if (!cfg.save_title_is_acvd) cfg.active_profile = val;
            }
        } else if (key == "acvd_active_profile") {
            if (val == "default" || validate_profile_name(val)) {
                cfg.acvd_active_profile = val;
                if (cfg.save_title_is_acvd) cfg.active_profile = val;
            }
        } else if (key == "acvd_carryover_profile") {
            const std::string lv = to_lower_ascii(val);
            if (val.empty() || lv == "default" || lv == "none" || lv == "off" || validate_profile_name(val)) {
                cfg.acvd_carryover_profile = (lv == "off") ? std::string("none") : val;
            }
        } else if (key.rfind("world_bind.", 0) == 0) {
            std::string bkey = to_lower_ascii(key.substr(11));
            bool is_acvd_bind = false;
            if (bkey.rfind("acvd:", 0) == 0) {
                is_acvd_bind = true;
                bkey = bkey.substr(5);
            } else if (bkey.rfind("acv:", 0) == 0) {
                bkey = bkey.substr(4);
            }
            const size_t at = bkey.find('@');
            if (at != std::string::npos && at > 0 &&
                (val == "default" || validate_profile_name(val))) {
                const std::string acct = bkey.substr(0, at);
                const std::string host = bkey.substr(at + 1);
                if (validate_online_id(acct) && (host.empty() || validate_server_host(host))) {
                    cfg.world_profile_bindings[world_binding_key(is_acvd_bind, acct, host)] = val;
                }
            }
        } else if (key == "net_mode") {
            saw_net_mode = true;
            std::string lv = to_lower_ascii(val);
            if (lv == "overed" || lv == "nest" || lv == "rpcn") cfg.active_server_idx = static_cast<int>(NetMode::Overed);
            else if (lv == "independent" || lv == "unranked" || lv == "quick") cfg.active_server_idx = static_cast<int>(NetMode::Independent);
            else if (lv == "local" || lv == "lan") {
                migrated_from_local = true;
                cfg.active_server_idx = static_cast<int>(NetMode::Custom);
            } else if (lv == "custom") cfg.active_server_idx = static_cast<int>(NetMode::Custom);
            else cfg.active_server_idx = static_cast<int>(NetMode::Offline);
        } else if (key == "active_server_idx") {
            int v = std::atoi(val.c_str());
            raw_server_idx = v;
            if (!saw_net_mode && v >= 0) {
                if (v == 4) v = static_cast<int>(NetMode::Custom);
                if (v < static_cast<int>(cfg.servers.size())) {
                    cfg.active_server_idx = v;
                }
            }
        } else if (key == "custom_server_host") {
            if (validate_server_host(val)) cfg.custom_server_host = val;
        } else if (key == "custom_server_port") {
            int p = 0;
            if (parse_port_strict(val, 1, 65535, p)) cfg.custom_server_port = p;
        } else if (key == "custom_server_proto") {
            std::string lv = to_lower_ascii(val);
            cfg.custom_server_proto = (lv == "rpcn" || lv == "0") ? ServerProtocol::Rpcn : ServerProtocol::Psnr;
        } else if (key == "custom_insecure_tls") {
            cfg.custom_insecure_tls = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "custom_status_port") {
            int sp = 0;
            if (val == "0") cfg.custom_status_port = 0;
            else if (parse_port_strict(val, 1, 65535, sp)) cfg.custom_status_port = sp;
        } else if (key == "active_custom_bookmark") {
            if (val.empty() || is_valid_server_bookmark_slug(val)) cfg.active_custom_bookmark = val;
        } else if (key == "local_server_host") {
            if (validate_server_host(val)) legacy_local_host = val;
        } else if (key == "local_server_port") {
            int p = 0;
            if (parse_port_strict(val, 1, 65535, p)) legacy_local_port = p;
        } else if (key == "local_server_proto") {
            std::string lv = to_lower_ascii(val);
            legacy_local_proto = (lv == "rpcn" || lv == "0") ? ServerProtocol::Rpcn : ServerProtocol::Psnr;
        } else if (key == "p2p_port") {
            int p = 0;
            if (parse_port_strict(val, 1024, 65535, p)) cfg.p2p_port = p;
        } else if (key == "world_mode") {
            cfg.world_mode = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "world_server_host") {
            if (validate_server_host(val)) cfg.world_server_host = val;
        } else if (key == "world_server_port") {
            int p = 0;
            if (parse_port_strict(val, 1, 65535, p)) cfg.world_server_port = p;
        } else if (key == "world_pubkey_path") {
            if (validate_world_pubkey_path(val)) cfg.world_pubkey_path = val;
        } else if (key == "online_id") {
            if (validate_online_id(val)) cfg.online_id = val;
        } else if (key == "rsx_scale") {
            int s = std::atoi(val.c_str());
            if (s == 100 || s == 150 || s == 200 || s == 300) cfg.rsx_scale = s;
        } else if (key == "rsx_aa") {
            int aa = std::atoi(val.c_str());
            if (aa >= 0 && aa <= 2) cfg.rsx_aa = aa;
        } else if (key == "rsx_outfilter") {
            int f = std::atoi(val.c_str());
            if (f >= 0 && f <= 3) cfg.rsx_outfilter = f;
        } else if (key == "rsx_aniso") {
            int an = std::atoi(val.c_str());
            if (an == 0 || an == 4 || an == 8 || an == 16) cfg.rsx_aniso = an;
        } else if (key == "aspect_mode") {
            std::string lv = to_lower_ascii(val);
            if (lv == "16:9" || lv == "16x9" || lv == "native" || lv == "1") cfg.aspect_mode = 1;
            else if (lv == "16:10" || lv == "16x10" || lv == "deck" || lv == "2") cfg.aspect_mode = 2;
            else if (lv == "21:9" || lv == "21x9" || lv == "ultra" || lv == "3") cfg.aspect_mode = 3;
            else if (lv == "32:9" || lv == "32x9" || lv == "super" || lv == "4") cfg.aspect_mode = 4;
            else cfg.aspect_mode = 0;
        } else if (key == "fov_offset") {
            int fv = std::atoi(val.c_str());
            if (fv >= -10 && fv <= 25) cfg.fov_offset = fv;
        } else if (key == "borderless") {
            cfg.borderless = (val == "1" || to_lower_ascii(val) == "true");
            saw_borderless = true;
        } else if (key == "window_mode") {
            const std::string lv = to_lower_ascii(val);
            int wm = -1;
            if (lv == "windowed" || lv == "0") wm = 0;
            else if (lv == "borderless" || lv == "1") wm = 1;
            else if (lv == "fullscreen" || lv == "exclusive" || lv == "2") wm = 2;
            if (wm >= 0) { cfg.window_mode = wm; saw_window_mode = true; }
        } else if (key == "display_index") {
            int di = 0;
            if (to_lower_ascii(val) == "auto") cfg.display_index = -1;
            else if (parse_int_strict(val.c_str(), di) && valid_display_index(di)) cfg.display_index = di;
        } else if (key == "vsync") {
            const std::string lv = to_lower_ascii(val);
            if (lv == "1" || lv == "true" || lv == "on") cfg.vsync = 1;
            else if (lv == "0" || lv == "false" || lv == "off") cfg.vsync = 0;
        } else if (key == "graphics_preset") {
            const std::string lv = to_lower_ascii(val);
            int gp = -1;
            if (lv == "deck" || lv == "steamdeck" || lv == "steam_deck" || lv == "0") gp = kGraphicsPresetSteamDeck;
            else if (lv == "balanced" || lv == "1") gp = kGraphicsPresetBalanced;
            else if (lv == "high" || lv == "2") gp = kGraphicsPresetHigh;
            else if (lv == "custom" || lv == "3") gp = kGraphicsPresetCustom;
            if (gp >= 0) { cfg.graphics_preset = gp; saw_graphics_preset = true; }
        } else if (key == "shadow_scale") {
            int ss = 0;
            if (parse_int_strict(val.c_str(), ss) && valid_shadow_scale(ss)) {
                cfg.shadow_scale = ss;
                saw_shadow_scale = true;
            }
        } else if (key == "mip_bias") {
            int mb = 0;
            if (parse_int_strict(val.c_str(), mb) && valid_mip_bias(mb)) {
                cfg.mip_bias = mb;
                saw_mip_bias = true;
            }
        } else if (key == "perf_overlay") {
            cfg.perf_overlay = perf_overlay_from_ini(val.c_str());
        } else if (key == "fps_60" || key == "sp_60fps_test") {
            cfg.fps_60 = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "fps_90") {
            cfg.fps_90 = (val == "1" || to_lower_ascii(val) == "true");
            if (cfg.fps_90) {
                cfg.fps_60 = true;
                cfg.fps_120 = false;
            }
        } else if (key == "fps_120") {
            cfg.fps_120 = (val == "1" || to_lower_ascii(val) == "true");
            if (cfg.fps_120) {
                cfg.fps_60 = true;
                cfg.fps_90 = false;
            }
        } else if (key == "audio_lag_blocks") {
            int a = std::atoi(val.c_str());
            if (a >= 1 && a <= 4) cfg.audio_lag_blocks = a;
        } else if (key == "window_res") {
            int wr = 0;
            if (parse_int_strict(val.c_str(), wr) && valid_window_res(wr)) cfg.window_res = wr;
            else {
                const std::string lv = to_lower_ascii(val);
                if (lv == "1600x900" || lv == "900p") cfg.window_res = 1;
                else if (lv == "1920x1080" || lv == "1080p") cfg.window_res = 2;
                else if (lv == "2560x1440" || lv == "1440p") cfg.window_res = 3;
                else cfg.window_res = 0;
            }
        } else if (key == "gpu_adapter") {
            const std::string clean = sanitize_single_line_device_name(val, 120);
            cfg.gpu_adapter = (to_lower_ascii(clean) == "auto") ? "" : clean;
        } else if (key == "ui_scale") {
            int us = 0;
            if (parse_int_strict(val.c_str(), us) && valid_ui_scale(us)) cfg.ui_scale = us;
        } else if (key == "ui_language") {
            cfg.ui_language = normalize_ui_language_code(val);
        } else if (key == "master_volume") {
            int mv = 0;
            if (parse_int_strict(val.c_str(), mv)) cfg.master_volume = std::clamp(mv, 0, 100);
        } else if (key == "audio_device") {
            const std::string clean = sanitize_single_line_device_name(val, 120);
            const std::string lv = to_lower_ascii(clean);
            cfg.audio_device = (lv == "auto" || lv == "default") ? "" : clean;
        } else if (key == "preferred_controller") {
            const std::string clean = sanitize_single_line_device_name(val, 32);
            const std::string lv = to_lower_ascii(clean);
            cfg.preferred_controller = (lv == "auto" || lv == "default") ? "" : lv;
        } else if (key == "rumble_enabled") {
            cfg.rumble_enabled = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "stick_deadzone") {
            int sd = 0;
            if (parse_int_strict(val.c_str(), sd)) cfg.stick_deadzone = std::clamp(sd, 5, 40);
        } else if (key == "mute_unfocused") {
            cfg.mute_unfocused = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "spurs_boost") {
            int b = std::atoi(val.c_str());
            cfg.spurs_boost = (b > 0) ? 4 : 0;
        } else if (key == "geometry_threads") {
            int g = std::atoi(val.c_str());
            cfg.geometry_threads = (g >= 0 && g <= 8) ? g : -1;
        } else if (key == "skip_menu_on_boot") {
            cfg.skip_menu_on_boot = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "skip_boot_nags") {
            cfg.skip_boot_nags = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "check_updates") {
            cfg.check_updates = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "scan_tint") {
            std::string lv = to_lower_ascii(val);
            if (lv == "subtle" || lv == "1") cfg.scan_tint = 1;
            else if (lv == "clean" || lv == "2") cfg.scan_tint = 2;
            else if (lv == "monochrome" || lv == "mono" || lv == "uav" || lv == "3") cfg.scan_tint = 3;
            else cfg.scan_tint = 0;
        } else if (key == "screen_distortion") {
            std::string lv = to_lower_ascii(val);
            if (lv == "reduced" || lv == "1") cfg.screen_distortion = 1;
            else if (lv == "off" || lv == "2") cfg.screen_distortion = 2;
            else cfg.screen_distortion = 0;
        } else if (key == "performance_mode") {
            std::string lv = to_lower_ascii(val);
            if (lv == "balanced" || lv == "fast" || lv == "1") cfg.performance_mode = 1;
            else if (lv == "max" || lv == "max_fps" || lv == "2") cfg.performance_mode = 2;
            else if (lv == "full" || lv == "off" || lv == "vanilla" || lv == "0") cfg.performance_mode = 0;
            else cfg.performance_mode = 0;
        } else if (key == "detail_level") {
            std::string lv = to_lower_ascii(val);
            if (lv == "high" || lv == "1") cfg.detail_level = 1;
            else if (lv == "max" || lv == "2") cfg.detail_level = 2;
            else cfg.detail_level = 0;
        } else if (key == "discord_rpc") {
            cfg.discord_rpc = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "share_map_region") {
            cfg.share_map_region = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "vfs_mods_enabled") {
            cfg.vfs_mods_enabled = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "enabled_mods_acv") {
            cfg.enabled_mods_acv = parse_mod_pack_list_str(val);
        } else if (key == "enabled_mods_acvd") {
            cfg.enabled_mods_acvd = parse_mod_pack_list_str(val);
        } else if (key == "acv_voice_language") {
            cfg.acv_voice_language = normalize_voice_language_code(val);
        } else if (key == "acv_text_language") {
            cfg.acv_text_language = normalize_text_language_code(val);
        } else if (key == "acv_secondary_disc_path") {
            if (validate_secondary_disc_path_syntax(val)) cfg.acv_secondary_disc_path = val;
        } else if (key == "acvd_voice_language") {
            cfg.acvd_voice_language = normalize_voice_language_code(val);
        } else if (key == "acvd_text_language") {
            cfg.acvd_text_language = normalize_text_language_code(val);
        } else if (key == "acvd_secondary_disc_path") {
            if (validate_secondary_disc_path_syntax(val)) cfg.acvd_secondary_disc_path = val;
        } else if (key == "kbm_enabled") {
            cfg.kbm_enabled = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "kbm_preset") {
            cfg.kbm_preset = parse_kbm_preset_str(val);
        } else if (key == "pad_keys_custom") {
            cfg.pad_keys_custom = sanitize_pad_keys_custom(val);
        } else if (key == "active_control_scheme") {
            if (!val.empty() && val.size() <= 40) {
                cfg.active_control_scheme = val;
                saw_active_scheme = true;
            }
        } else if (key == "mouse_look") {
            cfg.mouse_look = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "mouse_aim_mode") {
            std::string lv = to_lower_ascii(val);
            if (lv == "direct" || lv == "1") cfg.mouse_aim_mode = MouseAimMode::DirectStick;
            else cfg.mouse_aim_mode = MouseAimMode::ChaseReticle;
        } else if (key == "reticle_style") {
            std::string lv = to_lower_ascii(val);
            if (lv == "crosshair" || lv == "cross" || lv == "1") cfg.reticle_style = ReticleStyle::Crosshair;
            else if (lv == "off" || lv == "none" || lv == "2") cfg.reticle_style = ReticleStyle::Off;
            else cfg.reticle_style = ReticleStyle::FcsBox;
        } else if (key == "reticle_color") {
            std::string lv = to_lower_ascii(val);
            if (lv == "blue" || lv == "1") cfg.reticle_color = ReticleColor::Blue;
            else if (lv == "green" || lv == "2") cfg.reticle_color = ReticleColor::Green;
            else if (lv == "orange" || lv == "3") cfg.reticle_color = ReticleColor::Orange;
            else if (lv == "white" || lv == "4") cfg.reticle_color = ReticleColor::White;
            else cfg.reticle_color = ReticleColor::Cyan;
        } else if (key == "reticle_opacity") {
            int ro = std::atoi(val.c_str());
            if (ro == 0 || (ro >= 25 && ro <= 100)) cfg.reticle_opacity = ro;
        } else if (key == "overlay_pad_shortcut") {
            std::string lv = to_lower_ascii(val);
            if (lv == "off" || lv == "none" || lv == "1") cfg.overlay_pad_shortcut = OverlayPadShortcut::Off;
            else if (lv == "l3_r3_hold" || lv == "hold_l3_r3" || lv == "2") cfg.overlay_pad_shortcut = OverlayPadShortcut::HoldL3R3;
            else if (lv == "l3_r3_tap" || lv == "l3_r3" || lv == "3") cfg.overlay_pad_shortcut = OverlayPadShortcut::TapL3R3;
            else cfg.overlay_pad_shortcut = OverlayPadShortcut::HoldStartSelect;
        } else if (key == "chase_elasticity") {
            int ce = std::atoi(val.c_str());
            if (ce >= 25 && ce <= 200) cfg.chase_elasticity = ce;
        } else if (key == "mouse_deadzone") {
            int dz = std::atoi(val.c_str());
            if (dz >= 15 && dz <= 45) cfg.mouse_deadzone = dz;
        } else if (key == "mouse_gamma") {
            int mg = std::atoi(val.c_str());
            if (mg >= 40 && mg <= 100) cfg.mouse_gamma = mg;
        } else if (key == "button_glyphs") {
            std::string lv = to_lower_ascii(val);
            if (lv == "kbm" || lv == "kb" || lv == "1") cfg.button_glyphs = ButtonGlyphMode::Kbm;
            else if (lv == "ps3" || lv == "ps" || lv == "playstation" || lv == "pad" || lv == "2") cfg.button_glyphs = ButtonGlyphMode::PlayStation;
            else if (lv == "xbox360" || lv == "xbox" || lv == "360" || lv == "3") cfg.button_glyphs = ButtonGlyphMode::Xbox360;
            else if (lv == "steamdeck" || lv == "deck" || lv == "steam" || lv == "4") cfg.button_glyphs = ButtonGlyphMode::SteamDeck;
            else cfg.button_glyphs = ButtonGlyphMode::Auto;
        } else if (key == "virtual_keyboard") {
            std::string lv = to_lower_ascii(val);
            if (lv == "on" || lv == "always" || lv == "1") cfg.virtual_keyboard = VirtualKeyboardMode::AlwaysOn;
            else if (lv == "off" || lv == "0") cfg.virtual_keyboard = VirtualKeyboardMode::Off;
            else cfg.virtual_keyboard = VirtualKeyboardMode::Auto;
        } else if (key == "mouse_menus") {
            cfg.mouse_menus = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "mouse_sensitivity") {
            int ms = std::atoi(val.c_str());
            if (ms >= 25 && ms <= 300) cfg.mouse_sensitivity = ms;
        } else if (key == "zoom_sensitivity") {
            int zs = std::atoi(val.c_str());
            if (zs >= 25 && zs <= 200) cfg.zoom_sensitivity = zs;
        } else if (key == "mouse_y_scale") {
            int mys = std::atoi(val.c_str());
            if (mys >= 50 && mys <= 200) cfg.mouse_y_scale = mys;
        } else if (key == "mouse_invert_y") {
            cfg.mouse_invert_y = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "gyro_mode") {
            std::string lv = to_lower_ascii(val);
            if (lv == "aim" || lv == "l2" || lv == "1") cfg.gyro_mode = 1;
            else if (lv == "scan" || lv == "zoom" || lv == "2") cfg.gyro_mode = 2;
            else if (lv == "always" || lv == "on" || lv == "3") cfg.gyro_mode = 3;
            else cfg.gyro_mode = 0;
        } else if (key == "gyro_sensitivity") {
            int gs = std::atoi(val.c_str());
            if (gs >= 25 && gs <= 300) cfg.gyro_sensitivity = gs;
        } else if (key == "gyro_invert_y") {
            cfg.gyro_invert_y = (val == "1" || to_lower_ascii(val) == "true");
        }
    }
    // Seamless migration of legacy v0.2.x net_mode=local into the unified CUSTOM / LAN mode.
    if (migrated_from_local) {
        cfg.custom_server_host = legacy_local_host;
        cfg.custom_server_port = legacy_local_port;
        cfg.custom_server_proto = legacy_local_proto;
    }
    // Migrate pre-v0.2 2-mode INIs (which lack net_mode) cleanly into the 4-mode layout.
    if (!saw_net_mode && raw_server_idx == 1) {
        const std::string lh = to_lower_ascii(cfg.custom_server_host);
        if (lh == "v.overed.link" && cfg.custom_server_port == 36100) {
            cfg.active_server_idx = static_cast<int>(NetMode::Independent);
        } else {
            cfg.custom_server_proto = ServerProtocol::Psnr;
            cfg.active_server_idx = static_cast<int>(NetMode::Custom);
        }
    }
    // window_mode is authoritative; a legacy INI with only `borderless` migrates to 1 / 0.
    if (saw_window_mode) {
        cfg.borderless = (cfg.window_mode != 0);
    } else if (saw_borderless) {
        cfg.window_mode = cfg.borderless ? 1 : 0;
    } else {
        config_set_window_mode(cfg, config_window_mode(cfg));
    }
    // An INI from before graphics presets keeps exactly what it had (neutral shadow / LOD
    // unless present) and is labelled by whichever preset its values happen to match.
    if (!saw_graphics_preset) {
        if (!saw_shadow_scale) cfg.shadow_scale = 100;
        if (!saw_mip_bias) cfg.mip_bias = 0;
        cfg.graphics_preset = detect_graphics_preset(cfg);
    } else if (cfg.graphics_preset != kGraphicsPresetCustom &&
               detect_graphics_preset(cfg) != cfg.graphics_preset) {
        // The named preset is authoritative over stale or hand-edited individual values.
        apply_graphics_preset(cfg, cfg.graphics_preset);
    }
    sync_custom_server_preset(cfg);
    // Migrate legacy v0.2.x kbm_preset + pad_keys_custom cleanly into named control schemes.
    if (!saw_active_scheme) {
        if (!cfg.pad_keys_custom.empty()) {
            ControlScheme legacy{};
            legacy.id = "custom";
            legacy.name = "Custom";
            legacy.builtin = false;
            legacy.base_preset = std::clamp(cfg.kbm_preset, 0, 2);
            legacy.pad_keys_overrides = cfg.pad_keys_custom;
            const int ex = find_control_scheme_index_ci(cfg, legacy.id);
            if (ex >= 0 && !cfg.control_schemes[static_cast<size_t>(ex)].builtin) {
                cfg.control_schemes[static_cast<size_t>(ex)] = legacy;
            } else if (ex < 0 && count_custom_schemes(cfg) < kMaxCustomControlSchemes) {
                cfg.control_schemes.push_back(legacy);
            }
            cfg.active_control_scheme = "custom";
        } else {
            if (cfg.kbm_preset == 1) cfg.active_control_scheme = "builtin:ac6";
            else if (cfg.kbm_preset == 2) cfg.active_control_scheme = "builtin:ijkl";
            else cfg.active_control_scheme = "builtin:classic";
        }
    }
    control_scheme_sync_legacy_fields(cfg);
    return true;
}

bool config_save(const LauncherConfig& cfg, std::string* err)
{
    // Safe Mode overrides display/GPU/audio/60FPS for the current recovery session only;
    // never clobber the user's saved acv_launcher.ini while Safe Mode is active.
    if (cfg.safe_mode_active) {
        return true;
    }
    const ActiveServerEndpoint ep = active_server_endpoint(cfg);
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "# Armored Core V (ps3recomp) launcher configuration\n";
    oss << "[launcher]\n";
    const std::string acv_prof_save = cfg.save_title_is_acvd
        ? (cfg.acv_active_profile.empty() ? std::string("default") : cfg.acv_active_profile)
        : (cfg.active_profile.empty() ? std::string("default") : cfg.active_profile);
    const std::string acvd_prof_save = cfg.save_title_is_acvd
        ? (cfg.active_profile.empty() ? std::string("default") : cfg.active_profile)
        : (cfg.acvd_active_profile.empty() ? std::string("default") : cfg.acvd_active_profile);
    oss << "active_profile=" << acv_prof_save << "\n";
    if (!acvd_prof_save.empty() && acvd_prof_save != "default") {
        oss << "acvd_active_profile=" << acvd_prof_save << "\n";
    }
    if (!cfg.acvd_carryover_profile.empty()) {
        oss << "acvd_carryover_profile=" << cfg.acvd_carryover_profile << "\n";
    }
    oss << "net_mode=" << to_lower_ascii(ep.mode_tag) << "\n";
    oss << "active_server_idx=" << cfg.active_server_idx << "\n";
    oss << "custom_server_host=" << cfg.custom_server_host << "\n";
    oss << "custom_server_port=" << cfg.custom_server_port << "\n";
    oss << "custom_server_proto=" << (cfg.custom_server_proto == ServerProtocol::Rpcn ? "rpcn" : "psnr") << "\n";
    oss << "custom_insecure_tls=" << (cfg.custom_insecure_tls ? 1 : 0) << "\n";
    if (cfg.custom_status_port > 0 && cfg.custom_status_port <= 65535) {
        oss << "custom_status_port=" << cfg.custom_status_port << "\n";
    }
    if (!cfg.active_custom_bookmark.empty() && is_valid_server_bookmark_slug(cfg.active_custom_bookmark)) {
        oss << "active_custom_bookmark=" << cfg.active_custom_bookmark << "\n";
    }
    oss << "p2p_port=" << cfg.p2p_port << "\n";
    oss << "world_mode=" << (cfg.world_mode ? 1 : 0) << "\n";
    oss << "world_server_host=" << cfg.world_server_host << "\n";
    oss << "world_server_port=" << cfg.world_server_port << "\n";
    if (!cfg.world_pubkey_path.empty()) {
        oss << "world_pubkey_path=" << cfg.world_pubkey_path << "\n";
    }
    for (const auto& kv : cfg.world_profile_bindings) {
        if (!kv.first.empty() && !kv.second.empty()) {
            oss << "world_bind." << kv.first << "=" << kv.second << "\n";
        }
    }
    oss << "online_id=" << cfg.online_id << "\n";
    oss << "rsx_scale=" << cfg.rsx_scale << "\n";
    oss << "rsx_aa=" << cfg.rsx_aa << "\n";
    oss << "rsx_outfilter=" << cfg.rsx_outfilter << "\n";
    oss << "rsx_aniso=" << cfg.rsx_aniso << "\n";
    const char* ar_str = "auto";
    if (cfg.aspect_mode == 1) ar_str = "16:9";
    else if (cfg.aspect_mode == 2) ar_str = "16:10";
    else if (cfg.aspect_mode == 3) ar_str = "21:9";
    else if (cfg.aspect_mode == 4) ar_str = "32:9";
    oss << "aspect_mode=" << ar_str << "\n";
    oss << "fov_offset=" << std::clamp(cfg.fov_offset, -10, 25) << "\n";
    const int window_mode = config_window_mode(cfg);
    oss << "borderless=" << (window_mode != 0 ? 1 : 0) << "\n";   // read by builds before window_mode
    oss << "window_mode=" << window_mode_to_ini(window_mode) << "\n";
    oss << "window_res=" << (valid_window_res(cfg.window_res) ? cfg.window_res : 0) << "\n";
    oss << "display_index=" << (valid_display_index(cfg.display_index) ? cfg.display_index : -1) << "\n";
    oss << "gpu_adapter=" << sanitize_single_line_device_name(cfg.gpu_adapter, 120) << "\n";
    oss << "ui_scale=" << (valid_ui_scale(cfg.ui_scale) ? cfg.ui_scale : 100) << "\n";
    oss << "ui_language=" << normalize_ui_language_code(cfg.ui_language) << "\n";
    oss << "vsync=" << (cfg.vsync ? 1 : 0) << "\n";
    const int shadow_scale = valid_shadow_scale(cfg.shadow_scale) ? cfg.shadow_scale : 100;
    const int mip_bias     = valid_mip_bias(cfg.mip_bias) ? cfg.mip_bias : 0;
    {
        // Values changed by hand since the preset was chosen make it Custom.
        const int detected = detect_graphics_preset_values(cfg.rsx_aniso, shadow_scale, mip_bias);
        const int preset = (valid_graphics_preset(cfg.graphics_preset) && cfg.graphics_preset == detected)
            ? cfg.graphics_preset : detected;
        static const char* const kPresetIni[4] = { "deck", "balanced", "high", "custom" };
        oss << "graphics_preset=" << kPresetIni[preset] << "\n";
    }
    oss << "shadow_scale=" << shadow_scale << "\n";
    oss << "mip_bias=" << mip_bias << "\n";
    oss << "perf_overlay=" << perf_overlay_to_ini(valid_perf_overlay(cfg.perf_overlay) ? cfg.perf_overlay : kPerfOverlayOff) << "\n";
    oss << "fps_60=" << (cfg.fps_60 ? 1 : 0) << "\n";
    oss << "fps_90=" << ((cfg.fps_60 && cfg.fps_90 && !cfg.fps_120) ? 1 : 0) << "\n";
    oss << "fps_120=" << ((cfg.fps_60 && cfg.fps_120) ? 1 : 0) << "\n";
    oss << "master_volume=" << std::clamp(cfg.master_volume, 0, 100) << "\n";
    oss << "audio_device=" << sanitize_single_line_device_name(cfg.audio_device, 120) << "\n";
    oss << "audio_lag_blocks=" << cfg.audio_lag_blocks << "\n";
    oss << "mute_unfocused=" << (cfg.mute_unfocused ? 1 : 0) << "\n";
    oss << "preferred_controller=" << sanitize_single_line_device_name(cfg.preferred_controller, 32) << "\n";
    oss << "rumble_enabled=" << (cfg.rumble_enabled ? 1 : 0) << "\n";
    oss << "stick_deadzone=" << std::clamp(cfg.stick_deadzone, 5, 40) << "\n";
    oss << "spurs_boost=" << cfg.spurs_boost << "\n";
    oss << "geometry_threads=" << cfg.geometry_threads << "\n";
    oss << "skip_menu_on_boot=" << (cfg.skip_menu_on_boot ? 1 : 0) << "\n";
    oss << "skip_boot_nags=" << (cfg.skip_boot_nags ? 1 : 0) << "\n";
    oss << "check_updates=" << (cfg.check_updates ? 1 : 0) << "\n";
    const char* st_str = cfg.scan_tint == 1 ? "subtle"
                       : cfg.scan_tint == 2 ? "clean"
                       : cfg.scan_tint == 3 ? "monochrome" : "vanilla";
    const char* sd_str = cfg.screen_distortion == 1 ? "reduced" : (cfg.screen_distortion == 2 ? "off" : "vanilla");
    const char* pm_str = cfg.performance_mode == 1 ? "balanced" : (cfg.performance_mode == 2 ? "max" : "off");
    const char* dl_str = cfg.detail_level == 1 ? "high" : (cfg.detail_level == 2 ? "max" : "vanilla");
    oss << "scan_tint=" << st_str << "\n";
    oss << "screen_distortion=" << sd_str << "\n";
    oss << "performance_mode=" << pm_str << "\n";
    oss << "detail_level=" << dl_str << "\n";
    oss << "discord_rpc=" << (cfg.discord_rpc ? 1 : 0) << "\n";
    oss << "share_map_region=" << (cfg.share_map_region ? 1 : 0) << "\n";
    oss << "vfs_mods_enabled=" << (cfg.vfs_mods_enabled ? 1 : 0) << "\n";
    const std::string mods_acv_csv = format_mod_pack_list_str(cfg.enabled_mods_acv);
    if (!mods_acv_csv.empty()) oss << "enabled_mods_acv=" << mods_acv_csv << "\n";
    const std::string mods_acvd_csv = format_mod_pack_list_str(cfg.enabled_mods_acvd);
    if (!mods_acvd_csv.empty()) oss << "enabled_mods_acvd=" << mods_acvd_csv << "\n";
    oss << "acv_voice_language=" << normalize_voice_language_code(cfg.acv_voice_language) << "\n";
    oss << "acv_text_language=" << normalize_text_language_code(cfg.acv_text_language) << "\n";
    if (!cfg.acv_secondary_disc_path.empty() && validate_secondary_disc_path_syntax(cfg.acv_secondary_disc_path)) {
        oss << "acv_secondary_disc_path=" << cfg.acv_secondary_disc_path << "\n";
    }
    oss << "acvd_voice_language=" << normalize_voice_language_code(cfg.acvd_voice_language) << "\n";
    oss << "acvd_text_language=" << normalize_text_language_code(cfg.acvd_text_language) << "\n";
    if (!cfg.acvd_secondary_disc_path.empty() && validate_secondary_disc_path_syntax(cfg.acvd_secondary_disc_path)) {
        oss << "acvd_secondary_disc_path=" << cfg.acvd_secondary_disc_path << "\n";
    }
    oss << "kbm_enabled=" << (cfg.kbm_enabled ? 1 : 0) << "\n";
    const bool has_schemes = !cfg.control_schemes.empty();
    const ControlScheme& active_sc = active_control_scheme_const(cfg);
    const bool use_legacy_fallback = !has_schemes ||
        (active_sc.builtin && (!cfg.pad_keys_custom.empty() ||
                               std::clamp(cfg.kbm_preset, 0, 2) != active_sc.base_preset));
    const int eff_preset = use_legacy_fallback
        ? std::clamp(cfg.kbm_preset, 0, 2)
        : std::clamp(active_sc.base_preset, 0, 2);
    const std::string eff_custom = use_legacy_fallback
        ? sanitize_pad_keys_custom(cfg.pad_keys_custom)
        : sanitize_pad_keys_custom(active_sc.pad_keys_overrides);
    oss << "kbm_preset=" << kbm_preset_ini_token(eff_preset) << "\n";
    if (!eff_custom.empty()) {
        oss << "pad_keys_custom=" << eff_custom << "\n";
    }
    if (has_schemes && !use_legacy_fallback) {
        oss << "active_control_scheme=" << active_sc.id << "\n";
    }
    oss << "mouse_look=" << (cfg.mouse_look ? 1 : 0) << "\n";
    oss << "mouse_aim_mode=" << (cfg.mouse_aim_mode == MouseAimMode::DirectStick ? "direct" : "chase") << "\n";
    const char* rstyle_str = "fcs_box";
    if (cfg.reticle_style == ReticleStyle::Crosshair) rstyle_str = "crosshair";
    else if (cfg.reticle_style == ReticleStyle::Off) rstyle_str = "off";
    oss << "reticle_style=" << rstyle_str << "\n";
    const char* rcol_str = "cyan";
    if (cfg.reticle_color == ReticleColor::Blue) rcol_str = "blue";
    else if (cfg.reticle_color == ReticleColor::Green) rcol_str = "green";
    else if (cfg.reticle_color == ReticleColor::Orange) rcol_str = "orange";
    else if (cfg.reticle_color == ReticleColor::White) rcol_str = "white";
    oss << "reticle_color=" << rcol_str << "\n";
    oss << "reticle_opacity=" << cfg.reticle_opacity << "\n";
    const char* pad_sc_str = "start_select_hold";
    if (cfg.overlay_pad_shortcut == OverlayPadShortcut::Off) pad_sc_str = "off";
    else if (cfg.overlay_pad_shortcut == OverlayPadShortcut::HoldL3R3) pad_sc_str = "l3_r3_hold";
    else if (cfg.overlay_pad_shortcut == OverlayPadShortcut::TapL3R3) pad_sc_str = "l3_r3_tap";
    oss << "overlay_pad_shortcut=" << pad_sc_str << "\n";
    oss << "chase_elasticity=" << cfg.chase_elasticity << "\n";
    oss << "mouse_deadzone=" << cfg.mouse_deadzone << "\n";
    oss << "mouse_gamma=" << cfg.mouse_gamma << "\n";
    const char* glyph_str = "auto";
    if (cfg.button_glyphs == ButtonGlyphMode::Kbm) glyph_str = "kbm";
    else if (cfg.button_glyphs == ButtonGlyphMode::PlayStation) glyph_str = "ps3";
    else if (cfg.button_glyphs == ButtonGlyphMode::Xbox360) glyph_str = "xbox360";
    else if (cfg.button_glyphs == ButtonGlyphMode::SteamDeck) glyph_str = "steamdeck";
    oss << "button_glyphs=" << glyph_str << "\n";
    const char* vkb_str = "auto";
    if (cfg.virtual_keyboard == VirtualKeyboardMode::AlwaysOn) vkb_str = "on";
    else if (cfg.virtual_keyboard == VirtualKeyboardMode::Off) vkb_str = "off";
    oss << "virtual_keyboard=" << vkb_str << "\n";
    oss << "mouse_menus=" << (cfg.mouse_menus ? 1 : 0) << "\n";
    oss << "mouse_sensitivity=" << cfg.mouse_sensitivity << "\n";
    oss << "zoom_sensitivity=" << std::clamp(cfg.zoom_sensitivity, 25, 200) << "\n";
    oss << "mouse_y_scale=" << cfg.mouse_y_scale << "\n";
    oss << "mouse_invert_y=" << (cfg.mouse_invert_y ? 1 : 0) << "\n";
    const char* gyro_str = "off";
    if (cfg.gyro_mode == 1) gyro_str = "aim";
    else if (cfg.gyro_mode == 2) gyro_str = "scan";
    else if (cfg.gyro_mode == 3) gyro_str = "always";
    oss << "gyro_mode=" << gyro_str << "\n";
    oss << "gyro_sensitivity=" << std::clamp(cfg.gyro_sensitivity, 25, 300) << "\n";
    oss << "gyro_invert_y=" << (cfg.gyro_invert_y ? 1 : 0) << "\n";
    for (const auto& sc : cfg.control_schemes) {
        if (sc.builtin || !is_valid_control_scheme_slug(sc.id)) continue;
        oss << "\n[scheme." << sc.id << "]\n";
        oss << "name=" << sc.name << "\n";
        oss << "base=" << kbm_preset_ini_token(std::clamp(sc.base_preset, 0, 2)) << "\n";
        const std::string pk_clean = sanitize_pad_keys_custom(sc.pad_keys_overrides);
        if (!pk_clean.empty()) oss << "pad_keys=" << pk_clean << "\n";
        const std::string pm_clean = sanitize_pad_map(sc.pad_map);
        if (!pm_clean.empty()) oss << "pad_map=" << pm_clean << "\n";
    }
    for (const auto& bm : cfg.custom_server_bookmarks) {
        if (!is_valid_server_bookmark_slug(bm.id) || !validate_server_host(bm.host) ||
            is_official_overed_host(bm.host)) {
            continue;
        }
        oss << "\n[server_bookmark." << bm.id << "]\n";
        oss << "name=" << (validate_server_bookmark_name(bm.name) ? bm.name : bm.id) << "\n";
        oss << "host=" << bm.host << "\n";
        oss << "port=" << ((bm.port >= 1 && bm.port <= 65535) ? bm.port : 36100) << "\n";
        oss << "proto=" << (bm.proto == ServerProtocol::Rpcn ? "rpcn" : "psnr") << "\n";
        oss << "insecure_tls=" << (bm.insecure_tls ? 1 : 0) << "\n";
        if (bm.status_port > 0 && bm.status_port <= 65535) {
            oss << "status_port=" << bm.status_port << "\n";
        }
        oss << "world_mode=" << (bm.world_mode ? 1 : 0) << "\n";
        if (validate_server_host(bm.world_host)) {
            oss << "world_host=" << bm.world_host << "\n";
        }
        oss << "world_port=" << ((bm.world_port >= 1 && bm.world_port <= 65535) ? bm.world_port : 50017) << "\n";
        if (!bm.world_pubkey_path.empty() && validate_world_pubkey_path(bm.world_pubkey_path)) {
            oss << "world_pubkey_path=" << bm.world_pubkey_path << "\n";
        }
    }
    if (!write_file_atomic(cfg.ini_path, oss.str(), err)) return false;
    return save_rpcn_account_file(cfg, err);
}

void config_apply_env(const LauncherConfig& cfg)
{
    const std::string& acv_root = !cfg.acv_default_savedata_dir.empty()
                                      ? cfg.acv_default_savedata_dir
                                      : cfg.default_savedata_dir;
    if (!acv_root.empty()) {
        ps3_setenv("ACV_DEFAULT_SAVEDATA_ROOT", acv_root.c_str());
    }
    int pidx = active_profile_index(cfg);
    if (pidx >= 0 && pidx < static_cast<int>(cfg.profiles.size())) {
        const auto& prof = cfg.profiles[static_cast<size_t>(pidx)];
        std::error_code ec;
        fs::create_directories(prof.path, ec);
        ps3_setenv("PS3_SAVEDATA_ROOT", prof.path.c_str());
        ps3_setenv("ACV_PROFILE", prof.id.c_str());
    }

    const ActiveServerEndpoint ep = active_server_endpoint(cfg);
    if (ep.mode == NetMode::Offline) {
        ps3_setenv("RPCN_SERVER", "");
        ps3_setenv("RPCN_USERNAME", "");
        ps3_setenv("RPCN_PASSWORD", "");
        ps3_setenv("RPCN_TOKEN", "");
        ps3_setenv("RPCN_INSECURE_TLS", "0");
        ps3_setenv("ACV_SERVER_PROTO", "offline");
        if (cfg.online_without_psnr) {
            ps3_setenv("ACV_NET_MODE", "online");
            ps3_setenv("ACV_SERVER_HOST", "");
            ps3_setenv("ACV_SERVER_PORT", "0");
            ps3_setenv("PS3_NET_ONLINE", "1");
        } else {
            ps3_setenv("ACV_NET_MODE", "offline");
            ps3_setenv("ACV_SERVER_HOST", "");
            ps3_setenv("ACV_SERVER_PORT", "0");
            ps3_setenv("PS3_NET_ONLINE", "0");
            ps3_setenv("PSNR_SERVER", "");
        }
    } else if (ep.protocol == ServerProtocol::Rpcn) {
        char pbuf[16];
        std::snprintf(pbuf, sizeof(pbuf), "%d", ep.port);
        std::string endpoint = ep.host + ":" + std::string(pbuf);
        ps3_setenv("ACV_NET_MODE", to_lower_ascii(ep.mode_tag).c_str());
        ps3_setenv("ACV_SERVER_PROTO", "rpcn");
        ps3_setenv("ACV_SERVER_HOST", ep.host.c_str());
        ps3_setenv("ACV_SERVER_PORT", pbuf);
        ps3_setenv("PSNR_SERVER", "");
        ps3_setenv("RPCN_SERVER", endpoint.c_str());
        ps3_setenv("RPCN_USERNAME", cfg.rpcn_username.c_str());
        /* Never export plaintext password/token into OS process environ (leaks to child processes).
         * Callers hand credentials in-memory via np_rpcn_set_credentials(). */
        ps3_setenv("RPCN_PASSWORD", "");
        ps3_setenv("RPCN_TOKEN", "");
        ps3_setenv("RPCN_INSECURE_TLS", ep.insecure_tls ? "1" : "0");
        ps3_setenv("PS3_NET_ONLINE", "1");
    } else {
        char pbuf[16];
        std::snprintf(pbuf, sizeof(pbuf), "%d", ep.port);
        std::string endpoint = ep.host + ":" + std::string(pbuf);
        ps3_setenv("ACV_NET_MODE", to_lower_ascii(ep.mode_tag).c_str());
        ps3_setenv("ACV_SERVER_PROTO", "psnr");
        ps3_setenv("ACV_SERVER_HOST", ep.host.c_str());
        ps3_setenv("ACV_SERVER_PORT", pbuf);
        ps3_setenv("RPCN_SERVER", "");
        ps3_setenv("RPCN_USERNAME", "");
        ps3_setenv("RPCN_PASSWORD", "");
        ps3_setenv("RPCN_TOKEN", "");
        ps3_setenv("RPCN_INSECURE_TLS", "0");
        ps3_setenv("PSNR_SERVER", endpoint.c_str());
        ps3_setenv("PS3_NET_ONLINE", "1");
    }
    if (ep.mode != NetMode::Offline || cfg.online_without_psnr) {
        int p2p = (cfg.p2p_port >= 1024 && cfg.p2p_port <= 65535) ? cfg.p2p_port : 3658;
        char p2p_buf[16];
        std::snprintf(p2p_buf, sizeof(p2p_buf), "%d", p2p);
        ps3_setenv("PS3_NET_P2P_PORT", p2p_buf);
    }
    const std::string effective_id =
        (ep.mode != NetMode::Offline && ep.protocol == ServerProtocol::Rpcn && validate_online_id(cfg.rpcn_username))
            ? cfg.rpcn_username
            : cfg.online_id;
    if (validate_online_id(effective_id)) {
        // Offline with default "PS3Player": keep PS3_NP_ONLINE_ID unset so open_psid stays fixed zero
        // (matching ps3recomp/docs/ONLINE.md while sceNp still reports "PS3Player").
        if (ep.mode != NetMode::Offline || cfg.online_without_psnr || effective_id != "PS3Player") {
            ps3_setenv("PS3_NP_ONLINE_ID", effective_id.c_str());
        } else {
            ps3_setenv("PS3_NP_ONLINE_ID", "");
        }
    }

    char num[16];
    std::snprintf(num, sizeof(num), "%d", cfg.rsx_scale);
    ps3_setenv("RSX_SCALE", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_aa);
    ps3_setenv("RSX_AA", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_outfilter);
    ps3_setenv("RSX_OUTFILTER", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_aniso);
    ps3_setenv("RSX_ANISO", num);

    std::snprintf(num, sizeof(num), "%d", valid_shadow_scale(cfg.shadow_scale) ? cfg.shadow_scale : 100);
    ps3_setenv("RSX_SHADOW_SCALE", num);

    std::snprintf(num, sizeof(num), "%d", valid_mip_bias(cfg.mip_bias) ? cfg.mip_bias : 0);
    ps3_setenv("RSX_MIP_BIAS", num);

    {
        // RSX_VSYNC=2..4 (hold n refreshes) is an env-only override of "On": keep it.
        const char* cur = std::getenv("RSX_VSYNC");
        const int cur_v = (cur && *cur) ? std::atoi(cur) : 1;
        if (!(cfg.vsync != 0 && cur_v >= 2 && cur_v <= 4)) {
            ps3_setenv("RSX_VSYNC", cfg.vsync ? "1" : "0");
        }
    }

    std::snprintf(num, sizeof(num), "%d", valid_display_index(cfg.display_index) ? cfg.display_index : -1);
    ps3_setenv("RSX_DISPLAY", num);

    std::snprintf(num, sizeof(num), "%d", runtime_window_mode(cfg));
    ps3_setenv("RSX_WINDOW_MODE", num);
    {
        int ww = 1280, wh = 720;
        window_res_dimensions(cfg.window_res, ww, wh);
        if (cfg.window_res > 0) {
            std::snprintf(num, sizeof(num), "%d", ww);
            ps3_setenv("RSX_WINDOW_W", num);
            std::snprintf(num, sizeof(num), "%d", wh);
            ps3_setenv("RSX_WINDOW_H", num);
        } else {
            ps3_setenv("RSX_WINDOW_W", "");
            ps3_setenv("RSX_WINDOW_H", "");
        }
    }
    ps3_setenv("RSX_GPU_ADAPTER", sanitize_single_line_device_name(cfg.gpu_adapter, 120).c_str());
    ps3_setenv("ACV_LAUNCHER_GFX", "1");

    if (!cfg.user_rsx_aspect_override) {
        // Auto exports no shape here, on Steam Deck too: the camera module owns RSX_ASPECT in
        // Auto and derives it from the real window size (camera_resolve_target_aspect), so the
        // presentation and the 3D projection can never disagree about 16:10.
        const char* rsx_ar = "";
        if (cfg.aspect_mode == 2) rsx_ar = "16:10";
        else if (cfg.aspect_mode == 3) rsx_ar = "21:9";
        else if (cfg.aspect_mode == 4) rsx_ar = "32:9";
        ps3_setenv("RSX_ASPECT", rsx_ar);
        ps3_setenv("ACV_LAUNCHER_ASPECT", "1");
    }

    const char* fps_val = effective_60fps(cfg) ? "1" : "0";
    ps3_setenv("ACV_60FPS", fps_val);
    ps3_setenv("ACV_SP_60FPS", fps_val);
    ps3_setenv("ACV_90FPS", effective_90fps(cfg) ? "1" : "0");
    ps3_setenv("ACV_120FPS", effective_120fps(cfg) ? "1" : "0");

    std::snprintf(num, sizeof(num), "%d", std::clamp(cfg.master_volume, 0, 100));
    ps3_setenv("AUDIO_MASTER_VOLUME", num);
    ps3_setenv("AUDIO_DEVICE", sanitize_single_line_device_name(cfg.audio_device, 120).c_str());

    std::snprintf(num, sizeof(num), "%d", cfg.audio_lag_blocks);
    ps3_setenv("AUDIO_LAG_BLOCKS", num);

    ps3_setenv("PAD_CONTROLLER", cfg.preferred_controller.empty() ? "auto" : cfg.preferred_controller.c_str());
    ps3_setenv("PAD_RUMBLE", cfg.rumble_enabled ? "1" : "0");
    {
        const int dz_pct = std::clamp(cfg.stick_deadzone, 5, 40);
        const int dz_xinput = (dz_pct * 32767 + 50) / 100;
        const int dz_hid = (dz_pct * 128 + 50) / 100;
        std::snprintf(num, sizeof(num), "%d", dz_xinput);
        ps3_setenv("PAD_STICK_DEADZONE", num);
        std::snprintf(num, sizeof(num), "%d", dz_hid);
        ps3_setenv("PAD_HID_DEADZONE", num);
    }

    std::snprintf(num, sizeof(num), "%d", cfg.spurs_boost);
    ps3_setenv("SPURS_BOOST_MULTI_SPUS", num);

    // Geometry jobs on host threads (acv_jq_native.c; Linux, Steam Deck, and Windows). An
    // external ACV_JQ_NATIVE in the environment wins; launcher-owned values update cleanly
    // when changed in Pre-Boot Settings -> System before launch.
    const char* cur_jq_env = std::getenv("ACV_JQ_NATIVE");
    const char* cur_jq_owned = std::getenv("ACV_LAUNCHER_JQ_NATIVE");
    const bool launcher_owned_jq = (cur_jq_owned && std::strcmp(cur_jq_owned, "1") == 0);
    if (!cfg.user_jq_native_override && (cur_jq_env == nullptr || launcher_owned_jq)) {
        const int g = (cfg.geometry_threads < 0)
            ? resolve_auto_geometry_threads()
            : std::clamp(cfg.geometry_threads, 0, 8);
        std::snprintf(num, sizeof(num), "%d", g);
        ps3_setenv("ACV_JQ_NATIVE", num);
        ps3_setenv("ACV_LAUNCHER_JQ_NATIVE", "1");
        std::fprintf(stderr, "[config] geometry job threads: %d%s\n", g, cfg.geometry_threads < 0 ? " (auto)" : "");
    }

    // Ensure SPU-owned completion flags are never synthetically poked by SPURS round-notify
    // even when OveredV is launched directly without run.sh (01D7AA00 is FMOD's SPU->PPU
    // MP3 stream-decode flag; synthetic round-notify at 187.5 Hz causes choppy ~3-4x BGM).
    // Only apply default when unset so an explicit SPURS_ROUND_NOTIFY_SKIP="" override is respected.
    if (std::getenv("SPURS_ROUND_NOTIFY_SKIP") == nullptr) {
        const bool is_acvd = (active_title_desc(cfg).id == overed::TitleId::Acvd);
        ps3_setenv("SPURS_ROUND_NOTIFY_SKIP",
                   is_acvd ? "48859180,01E28F80,01E29000,01E29080"
                           : "40459180,01D7A980,01D7AA00");
    }

    // Match retail PS3 / RPCS3 main_thread stack layout (0xD0001000..0xD0080FFF,
    // EBOOT PT_PROC_PARAM primary_stacksize = 0x80000) so ACV's raw stack-pointer
    // P2P FixedString packets (0x00F58880 / 0x00E4354C) never fault in crossplay.
    if (std::getenv("PS3_MAIN_STACK_LV2") == nullptr) {
        ps3_setenv("PS3_MAIN_STACK_LV2", "1");
    }
    if (std::getenv("PS3_MAIN_STACK_SIZE") == nullptr) {
        ps3_setenv("PS3_MAIN_STACK_SIZE", "0x80000");
    }

    const auto& tdesc = active_title_desc(cfg);
    const bool world_allowed = tdesc.world_enabled;
    const bool eff_world_mode = cfg.world_mode && world_allowed;
    const std::string world_account = eff_world_mode ? active_world_account(cfg) : "";
    ps3_setenv("ACV_WORLD_ACCOUNT", world_account.c_str());

    if (!world_allowed) {
        /* Title does not have World Mode enabled yet (e.g. ACVD pre-M4):
         * always clear all World env vars so ACV settings never bleed across titles. */
        ps3_setenv("ACV_WORLD_SERVER", "");
        ps3_setenv("ACV_WORLD_PUBKEY", "");
        ps3_setenv("ACV_LAUNCHER_WORLD", "");
    } else if (!cfg.user_world_override) {
        if (eff_world_mode && ep.mode == NetMode::Overed) {
            const std::string official_ep =
                std::string(tdesc.default_server_host) + ":" + std::to_string(tdesc.default_world_port);
            ps3_setenv("ACV_WORLD_SERVER", official_ep.c_str());
            ps3_setenv("ACV_WORLD_PUBKEY", "builtin:overed");
            ps3_setenv("ACV_LAUNCHER_WORLD", "1");
        } else if (eff_world_mode && ep.mode == NetMode::Custom) {
            const std::string whost = validate_server_host(cfg.world_server_host)
                                          ? cfg.world_server_host
                                          : ep.host;
            const int wport = (cfg.world_server_port >= 1 && cfg.world_server_port <= 65535)
                                  ? cfg.world_server_port
                                  : tdesc.default_world_port;
            if (validate_server_host(whost) && !cfg.world_pubkey_path.empty() &&
                validate_world_pubkey_path(cfg.world_pubkey_path)) {
                char wpbuf[16];
                std::snprintf(wpbuf, sizeof(wpbuf), "%d", wport);
                const std::string wend = whost + ":" + std::string(wpbuf);
                ps3_setenv("ACV_WORLD_SERVER", wend.c_str());
                ps3_setenv("ACV_WORLD_PUBKEY", cfg.world_pubkey_path.c_str());
                ps3_setenv("ACV_LAUNCHER_WORLD", "1");
            } else {
                ps3_setenv("ACV_WORLD_SERVER", "");
                ps3_setenv("ACV_WORLD_PUBKEY", "");
                ps3_setenv("ACV_LAUNCHER_WORLD", "");
            }
        } else {
            /* Never arm World Mode in Offline, Independent, or when opt-in is OFF. */
            ps3_setenv("ACV_WORLD_SERVER", "");
            ps3_setenv("ACV_WORLD_PUBKEY", "");
            ps3_setenv("ACV_LAUNCHER_WORLD", "");
        }
    }

    if (!cfg.user_pad_keys_override) {
        const std::string eff_keys = effective_pad_keys_for_config(cfg);
        ps3_setenv("PAD_KEYS", eff_keys.c_str());
        ps3_setenv("ACV_LAUNCHER_PAD_KEYS", "1");
    }
    if (!cfg.user_pad_map_override) {
        const std::string eff_map = effective_pad_map_for_config(cfg);
        ps3_setenv("PAD_MAP", eff_map.c_str());
        ps3_setenv("ACV_LAUNCHER_PAD_MAP", "1");
    }

    ps3_setenv("OVEREDV_UI_LANG", normalize_ui_language_code(cfg.ui_language).c_str());

    // Sandboxed Offline / Custom-LAN VFS Mod Loader & OVERED Lockout (#57):
    // Always enforce PS3_MOD_LOCKOUT=1 and empty PS3_MOD_OVERLAY_DIRS whenever
    // connected to OVERED, INDEPENDENT, or a competitive-locked session.
    {
        const bool mods_ok = are_vfs_mods_permitted(cfg);
        ps3_setenv("PS3_MOD_LOCKOUT", mods_ok ? "0" : "1");
        std::string joined_mods;
        if (mods_ok) {
            const auto dirs = resolve_active_mod_overlay_dirs(cfg);
            for (const auto& d : dirs) {
                if (!joined_mods.empty()) joined_mods.push_back('|');
                joined_mods += d;
            }
        }
        ps3_setenv("PS3_MOD_OVERLAY_DIRS", joined_mods.c_str());
    }

    // Independent Voice-Dub vs Text-Subtitle VFS Selector (#66):
    // Exports validated cross-SKU voice root and localized text/subtitle FMG router
    // env vars (falling back cleanly to native disc assets on any missing/mismatched path).
    if (!cfg.user_vfs_lang_override) {
        const DualAudioMountPlan dplan = resolve_dual_audio_mount_plan(cfg);
        ps3_setenv("PS3_SYSUTIL_LANG", dplan.effective_sysutil_lang.c_str());
        ps3_setenv("PS3_VFS_BASE_LANG", dplan.effective_vfs_base_lang.c_str());
        ps3_setenv("PS3_VFS_TEXT_LANG", dplan.effective_vfs_text_lang.c_str());
        ps3_setenv("PS3_VFS_TEXT_ROOT", dplan.effective_vfs_text_root.c_str());
        ps3_setenv("PS3_VFS_VOICE_ROOT", dplan.effective_vfs_voice_root.c_str());
        ps3_setenv("ACV_LAUNCHER_VFS_LANG", "1");
        if (!dplan.fallback_reason.empty()) {
            std::fprintf(stderr, "[config] dual-audio/text fallback: %s\n",
                         dplan.fallback_reason.c_str());
        }
    }

    // In Steam Deck Gaming Mode (Gamescope / SteamGamepadUI), Steam's Desktop Layout
    // lizard-mode (which double-fires gamepad buttons as Esc/LMB/RMB) is inactive, so
    // enable PAD_KEYBOARD_WITH_PAD=1 by default when KB+M is enabled unless overridden.
    if (cfg.kbm_enabled && std::getenv("PAD_KEYBOARD_WITH_PAD") == nullptr) {
        const char* gs = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
        const char* sgui = std::getenv("SteamGamepadUI");
        if ((gs && *gs) || (sgui && std::strcmp(sgui, "1") == 0)) {
            ps3_setenv("PAD_KEYBOARD_WITH_PAD", "1");
        }
    }
}

std::string build_bug_report_summary(const LauncherConfig& cfg,
                                     const char* version_str,
                                     const char* platform_override)
{
    auto sanitize_ascii = [](const char* s, const char* fallback) -> std::string {
        if (!s || !*s) return fallback;
        std::string out;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
            if (*p >= 0x20u && *p <= 0x7Eu) out.push_back(static_cast<char>(*p));
        }
        return out.empty() ? std::string(fallback) : out;
    };

    std::string plat;
    if (platform_override && *platform_override) {
        plat = sanitize_ascii(platform_override, "Unknown");
    } else {
#if defined(_WIN32)
        const char* os_name = "Windows";
#elif defined(__APPLE__)
        const char* os_name = "macOS";
#elif defined(__linux__)
        const char* os_name = "Linux";
#else
        const char* os_name = "Other";
#endif
#if defined(__x86_64__) || defined(_M_X64)
        const char* arch_name = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
        const char* arch_name = "arm64";
#else
        const char* arch_name = "unknown-arch";
#endif
        plat = std::string(os_name) + " " + arch_name +
               (is_steam_deck_env() ? " (Steam Deck / SteamOS)" : " (Desktop)");
    }

    const ActiveServerEndpoint ep = active_server_endpoint(cfg);
    const int eff_scan = effective_scan_tint(cfg);
    const char* scan_lbl = (eff_scan == 1) ? "Subtle"
                         : (eff_scan == 2) ? "Clean"
                         : (eff_scan == 3) ? "Monochrome" : "Vanilla";
    const char* dist_lbl = (cfg.screen_distortion == 1) ? "Reduced" : (cfg.screen_distortion == 2 ? "Off" : "Vanilla");
    const char* perf_lbl = (cfg.performance_mode == 1) ? "Balanced" : (cfg.performance_mode == 2 ? "Max" : "Off");
    (void)perf_lbl;
    const char* glyph_lbl = "Auto";
    if (cfg.button_glyphs == ButtonGlyphMode::Kbm) glyph_lbl = "KB+M";
    else if (cfg.button_glyphs == ButtonGlyphMode::PlayStation) glyph_lbl = "PlayStation";
    else if (cfg.button_glyphs == ButtonGlyphMode::Xbox360) glyph_lbl = "Xbox360";
    else if (cfg.button_glyphs == ButtonGlyphMode::SteamDeck) glyph_lbl = "SteamDeck";

    const char* save_tag = "EMPTY";
    const int pidx = active_profile_index(cfg);
    if (pidx >= 0 && pidx < static_cast<int>(cfg.profiles.size())) {
        const auto& prof = cfg.profiles[static_cast<size_t>(pidx)];
        if (prof.has_save) save_tag = prof.world_synced ? "WORLD" : "INDEP";
    }
    const bool world_armed = cfg.world_mode && (ep.mode == NetMode::Overed || ep.mode == NetMode::Custom);

    const char* ar_lbl = "Auto";
    if (cfg.aspect_mode == 1) ar_lbl = "16:9";
    else if (cfg.aspect_mode == 2) ar_lbl = "16:10";
    else if (cfg.aspect_mode == 3) ar_lbl = "21:9";
    else if (cfg.aspect_mode == 4) ar_lbl = "32:9";

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    const std::string clean_ver = sanitize_ascii(version_str, "unknown");
    const overed::TitleId active_tid =
        (cfg.save_title_is_acvd || overed::active_title_from_env() == overed::TitleId::Acvd)
            ? overed::TitleId::Acvd
            : overed::TitleId::Acv;
    oss << "OveredV: " << clean_ver << "\n";
    oss << "Title: " << overed::title_version_summary(active_tid, clean_ver.c_str())
        << " | Catalog: " << overed::title_version_summary(overed::TitleId::Acv, clean_ver.c_str())
        << " ; " << overed::title_version_summary(overed::TitleId::Acvd, clean_ver.c_str()) << "\n";
    oss << "Platform: " << plat << "\n";
    const int eff_fov = effective_fov_offset(cfg);
    oss << "Display: " << rsx_scale_label(cfg.rsx_scale)
        << " | Aspect=" << ar_lbl
        << " | FOV=" << (eff_fov >= 0 ? "+" : "") << eff_fov << "deg"
        << " | AA=" << rsx_aa_label(cfg.rsx_aa)
        << " | Filter=" << rsx_outfilter_label(cfg.rsx_outfilter)
        << " | AF=" << rsx_aniso_label(cfg.rsx_aniso)
        << " | FPS=" << effective_target_fps(cfg)
        << " | Window=" << window_mode_label(config_window_mode(cfg))
        << " | Monitor=" << display_index_label(cfg.display_index)
        << " | VSync=" << (cfg.vsync ? "ON" : "OFF")
        << " | Borderless=" << (config_window_mode(cfg) != 0 ? "ON" : "OFF") << "\n";
    oss << "Graphics: Preset=" << graphics_preset_label(cfg.graphics_preset)
        << " | Shadows=" << shadow_scale_label(cfg.shadow_scale)
        << " | TexLOD=" << mip_bias_label(cfg.mip_bias)
        << " | PerfOverlay=" << perf_overlay_label(cfg.perf_overlay) << "\n";
    oss << "Visuals: ScanTint=" << scan_lbl
        << " | Distortion=" << dist_lbl
        << " | AudioLag=" << cfg.audio_lag_blocks
        << " | MuteUnfocused=" << (cfg.mute_unfocused ? "ON" : "OFF")
        << " | SPURS=" << cfg.spurs_boost
        << " | GeomThreads=" << geometry_threads_label(cfg.geometry_threads) << "\n";
    const char* preset_lbl = (cfg.kbm_preset == 1) ? "AC6" : "Type-A";
    const char* gyro_lbl = gyro_aim_mode_label(static_cast<GyroAimMode>(std::clamp(cfg.gyro_mode, 0, 3)));
    oss << "Controls: KB+M=" << (cfg.user_pad_keys_override ? "ENV" : (cfg.kbm_enabled ? preset_lbl : "OFF"))
        << " | MouseLook=" << (cfg.mouse_look ? "ON" : "OFF")
        << " (" << (cfg.mouse_aim_mode == MouseAimMode::DirectStick ? "Direct" : "Chase")
        << ", Reticle=" << reticle_style_label(cfg.reticle_style)
        << ", Zoom=" << std::clamp(cfg.zoom_sensitivity, 25, 200) << "%)"
        << " | Gyro=" << gyro_lbl
        << " | Menus=" << (cfg.mouse_menus ? "ON" : "OFF")
        << " | OverlayPad=" << overlay_pad_shortcut_label(cfg.overlay_pad_shortcut)
        << " | Glyphs=" << glyph_lbl << "\n";
    const auto active_mods = resolve_active_mod_overlay_dirs(cfg);
    const char* mods_tag = !active_mods.empty() ? "ACTIVE"
                         : (cfg.vfs_mods_enabled && !are_vfs_mods_permitted(cfg)) ? "LOCKED_ONLINE"
                         : "OFF";
    oss << "Online: Mode=" << ep.mode_tag
        << " | WorldMode=" << (world_armed ? "ON" : "OFF")
        << " | SaveSlot=" << save_tag
        << " | Mods=" << mods_tag;
    if (!active_mods.empty()) oss << "(" << active_mods.size() << ")";
    oss << "\n";
    return oss.str();
}

bool should_skip_boot_menu(const LauncherConfig& cfg)
{
    if (const char* e = std::getenv("ACV_SKIP_MENU"); e && *e) {
        if (std::strcmp(e, "0") == 0) return false;
        return true;
    }
    if (const char* pad = std::getenv("PAD_FILE"); pad && *pad) {
        return true;
    }
    if (const char* ap = std::getenv("ACV_AUTOPAD"); ap && std::strcmp(ap, "1") == 0) {
        return true;
    }
    return cfg.skip_menu_on_boot;
}

} // namespace acv
