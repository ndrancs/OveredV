#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace acv {

struct UpdateStatus {
    enum State {
        Idle,
        Checking,
        UpToDate,
        UpdateAvailable,
        Downloading,
        Verifying,
        Applying,
        ReadyToRestart,
        Failed
    } state = Idle;
    std::string current_version;
    std::string latest_version;
    std::string release_url;
    bool can_self_update = false;
    uint64_t downloaded_bytes = 0;
    uint64_t total_bytes = 0;
    std::string status_detail, relaunch_path;
    std::string asset_url, sha256sums_url, asset_name;
};

struct ReleaseAssetInfo {
    std::string tag, html_url;
    bool prerelease = false, draft = false;
    std::string linux_appimage_url, win64_zip_url, sha256sums_url;
};
bool updater_select_best_release_json(const std::string& json, const std::string& current_version,
                                      ReleaseAssetInfo& out);
bool updater_parse_sha256sums(const std::string&, const std::string&, std::string&);
std::string updater_sha256_bytes(const void* data, size_t len);
bool updater_sha256_file(const std::string&, std::string&, uint64_t* out_size = nullptr);
bool updater_is_allowed_download_url(const std::string&);
bool updater_validate_zip_entry_path(const std::string&);
bool updater_apply_linux_appimage_staged(const std::string& staged_tmp,
                                         const std::string& target_appimage,
                                         const std::string& expected_sha256,
                                         std::string* err = nullptr);
bool updater_start_install(const std::string& data_dir);
// Cancels only an active download; the release checker remains usable for retry.
bool updater_cancel_install();
bool updater_has_pending_windows_update(const std::string& data_dir,
                                        std::string* out_tag = nullptr);
// Transactional Windows ZIP update & rollback appliers (preflight + allowlist +
// CRC-32 verified extraction + atomic OveredV.rollback backup + interrupted-apply
// self-healing; preserves all user saves, profiles, world_backups, and game modules).
bool updater_apply_pending_windows_update_to_dir(const std::string& data_dir,
                                                 const std::string& install_dir,
                                                 std::string* err = nullptr);
bool updater_apply_windows_rollback_to_dir(const std::string& data_dir,
                                           const std::string& install_dir,
                                           bool cli_requested,
                                           std::string* err = nullptr);
bool updater_apply_pending_windows_update(const std::string& data_dir, std::string* err = nullptr);

// SemVer 2.0 ordering, accepting an optional lowercase 'v'. Build metadata is
// ignored. Invalid versions sort below valid versions, then lexicographically.
// Numeric components have no integer-size limit. Returns exactly -1, 0 or 1.
int updater_compare_versions(const std::string& a, const std::string& b);

// Requires a complete JSON object with unique, nonempty top-level string fields
// tag_name/html_url. Outputs are cleared on failure (and must be distinct).
// The release URL must belong to
// https://github.com/shameless-vibecoder/OveredV/.
bool updater_parse_github_release_json(const std::string& json, std::string& out_tag,
                                       std::string& out_html_url);

// Starts at most once. Disabled calls have no effect. Shutdown is terminal,
// cancels outstanding work, and joins the worker; also performed at normal
// exit.
void updater_start_check(const char* current_version, bool enabled);
UpdateStatus updater_get_status();
void updater_shutdown();

// Accepts only safe, ASCII http(s) URLs. No shell is involved. On POSIX success
// means xdg-open was executed, not that the desktop finished opening the URL.
bool open_url_external(const char* url);

// Built-in OveredLink / custom server connectivity self-test:
//   1. HTTPS GET https://<host>/api/world/status (TLS + API latency)
//   2. Non-blocking TCP connect to <host>:<rpcn_port> (default 31313)
//   3. DNS + UDP route probe to <host>:<udp_port> (default 36100)
struct NetSelfTestResult {
    bool ok = false;
    bool https_ok = false;
    bool rpcn_tcp_ok = false;
    bool udp_ok = false;
    int  https_ms = -1;
    int  rpcn_tcp_ms = -1;
    std::string https_detail;
    std::string rpcn_detail;
    std::string udp_detail;
    std::string summary;
};
NetSelfTestResult net_self_test_overedlink(const std::string& host,
                                           int rpcn_port = 31313,
                                           int udp_port = 36100);

// Pre-launch Live Status Browser probe for self-hosted community servers (Task #52):
//   - Measures live TCP ping to host:game_port (falling back to status/world port for UDP-only PSNR)
//   - Queries OveredLink /api/world/status(?title=acv|acvd) for online pilot count & World Mode availability
struct ServerLiveStatus {
    bool        checked = false;
    bool        reachable = false;
    bool        tcp_ok = false;
    bool        api_ok = false;
    int         ping_ms = -1;
    bool        pilot_count_known = false;
    int         online_pilots = 0;
    bool        world_known = false;
    bool        world_available = false;
    std::string announcement_title;
    std::string summary;
};

bool parse_overedlink_world_status_json(const std::string& json, ServerLiveStatus& io_status);

ServerLiveStatus probe_custom_server_status(const std::string& host,
                                            int game_port,
                                            const std::string& world_host = "",
                                            int world_port = 0,
                                            int status_port = 0,
                                            bool allow_insecure_or_http = false,
                                            const char* title_slug = "acv");

} // namespace acv
