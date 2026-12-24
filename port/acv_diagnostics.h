#pragma once
#include <cstddef>
#include <string>
#include <vector>

namespace acv {
// Strict Steam Gaming Mode gate; launches the host keyboard without waiting for it.
bool open_steamos_virtual_keyboard();
enum class OpenFolderResult { Opened, CopiedForGameMode, InvalidPath, Failed };
OpenFolderResult open_folder_external(const std::string& dir_path, bool is_gamescope_or_steam_gamemode);
struct LastRunCrashInfo {
    bool crashed = false;
    std::string prev_version;
    std::string scrubbed_summary;
    std::string log_path;
};
LastRunCrashInfo diagnostics_begin_session(const std::string& data_dir, const std::string& current_version);
// Snapshot from the runtime-owned begin call, for the launcher/overlay crash banner.
LastRunCrashInfo diagnostics_last_run_crash_info();
void diagnostics_dismiss_crash();
void diagnostics_end_session_clean(const std::string& data_dir);
std::string scrub_diagnostic_text(const std::string& text,
    const std::vector<std::string>& redact = {}, std::size_t max_bytes = 1500);
std::string build_github_bug_report_url(const std::string& version, const std::string& os,
    const std::string& logs, const std::vector<std::string>& redact = {});

struct BugReportLogExport {
    std::string key_excerpt;    // scrubbed high-signal log lines ([cellAudio]/[D3D12]/errors/panics)
    std::string exported_path;  // full scrubbed overedv_bug_report.log path (empty on write failure)
    std::string exported_dir;   // parent folder of exported_path
};
BugReportLogExport diagnostics_export_bug_report_log(
    const std::string& log_path,
    const std::string& prev_log_path,
    const std::string& summary_header,
    const std::vector<std::string>& redact = {});
} // namespace acv
