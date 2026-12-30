#include "acv_diagnostics.h"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
static unsigned long pid() { return GetCurrentProcessId(); }
static unsigned long parent_pid() {
    const DWORD self = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    unsigned long ppid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == self) { ppid = pe.th32ParentProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return ppid;
}
static void env(const char* k, const char* v) { _putenv_s(k, v); }
#else
#include <sys/file.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <chrono>
#include <thread>
#include <unistd.h>
static unsigned long pid() { return static_cast<unsigned long>(getpid()); }
static void env(const char* k, const char* v) { if (*v) setenv(k, v, 1); else unsetenv(k); }
#endif
namespace fs = std::filesystem;
static void write(const fs::path& p, const std::string& s) { std::ofstream f(p); f << s; assert(f.good()); }
int main() {
    const fs::path root = fs::temp_directory_path() / ("acv_diagnostics_" + std::to_string(pid()));
    fs::remove_all(root); fs::create_directories(root);
    using R = acv::OpenFolderResult;
    for (const auto& s : {std::string(), std::string("https://example.com"), std::string("file:///tmp"),
                         std::string("http://example.com"), std::string("bad\npath"), std::string("bad\rpath"),
                         std::string("a\0b", 3), std::string(4097, 'a'), (root / "missing").string()})
        assert(acv::open_folder_external(s, true) == R::InvalidPath);
    write(root / "file", "x");
    assert(acv::open_folder_external((root / "file").string(), true) == R::InvalidPath);
    assert(acv::open_folder_external(root.string(), true) == R::CopiedForGameMode);
    env("SteamGamepadUI", "1");
    assert(acv::open_folder_external(root.string(), false) == R::CopiedForGameMode);
    env("SteamGamepadUI", ""); env("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0");
    assert(acv::open_folder_external(root.string(), false) == R::CopiedForGameMode);
    env("GAMESCOPE_WAYLAND_DISPLAY", "");

#ifndef _WIN32
    // A fake opener verifies host-library restoration, descriptor isolation and detachment.
    const fs::path tools = root / "tools";
    fs::create_directories(tools);
    const fs::path result_file = root / "opener-result";
    const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "";
    const char* old_ld = std::getenv("LD_LIBRARY_PATH");
    const std::string old_ld_copy = old_ld ? old_ld : "";
    const bool had_ld = old_ld != nullptr;
    write(tools / "xdg-open", "#!/bin/sh\nprintf '%s\\n' \"${LD_LIBRARY_PATH-unset}\" \"$1\" > \"$ACV_TEST_OPENER_RESULT\"\n"
        "if [ -e \"/proc/self/fd/$ACV_TEST_INHERITED_FD\" ]; then echo leaked >> \"$ACV_TEST_OPENER_RESULT\"; fi\n"
        "echo done >> \"$ACV_TEST_OPENER_RESULT\"\nsleep 3\n");
    fs::permissions(tools / "xdg-open", fs::perms::owner_all);
    int inherited = open((root / "file").c_str(), O_RDONLY);
    assert(inherited >= 0);
    env("ACV_TEST_INHERITED_FD", std::to_string(inherited).c_str());
    env("ACV_TEST_OPENER_RESULT", result_file.c_str());
    env("PATH", (tools.string() + ":" + old_path).c_str());
    env("LD_LIBRARY_PATH", "/bundled/appimage/usr/lib");
    env("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1");
    env("OVEREDV_ORIG_LD_LIBRARY_PATH", "/host/lib");
    // The host keyboard is strictly gated, detached, and gets exactly one URI.
    for (const char *gate : {"", "0", "true", "01"})
    {
        env("SteamGamepadUI", gate);
        assert(!acv::open_steamos_virtual_keyboard());
        assert(!fs::exists(result_file));
    }
    env("SteamGamepadUI", "1");
    auto keyboard_start = std::chrono::steady_clock::now();
    assert(acv::open_steamos_virtual_keyboard());
    assert(std::chrono::steady_clock::now() - keyboard_start < std::chrono::seconds(2));
    bool keyboard_completed = false;
    for (int attempt = 0; attempt < 200; ++attempt)
    {
        std::ifstream r(result_file);
        std::string value((std::istreambuf_iterator<char>(r)), {});
        if (value.ends_with("done\n"))
        {
            assert(value == "/host/lib\nsteam://open/keyboard\ndone\n");
            keyboard_completed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(keyboard_completed);
    fs::remove(result_file);
    env("SteamGamepadUI", "");
    auto start = std::chrono::steady_clock::now();
    assert(acv::open_folder_external(root.string(), false) == R::Opened);
    assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    for (int attempt = 0; attempt < 200; ++attempt) {
        std::ifstream completed(result_file);
        std::string contents((std::istreambuf_iterator<char>(completed)), {});
        if (contents.ends_with("done\n")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::ifstream result_stream(result_file);
    std::string observed((std::istreambuf_iterator<char>(result_stream)), {});
    assert(observed.find("/host/lib\n") == 0 && observed.find(root.string()) != std::string::npos);
    assert(observed.find("leaked") == std::string::npos && observed.ends_with("done\n"));
    result_stream.close(); fs::remove(result_file);
    env("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", ""); // Empty marker denotes originally unset.
    setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "", 1);
    assert(acv::open_folder_external(root.string(), false) == R::Opened);
    for (int attempt = 0; attempt < 200; ++attempt) {
        std::ifstream completed(result_file);
        std::string contents((std::istreambuf_iterator<char>(completed)), {});
        if (contents.ends_with("done\n")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    result_stream.open(result_file);
    std::getline(result_stream, observed);
    assert(observed == "unset");
    env("PATH", tools.string().c_str());
    fs::remove(tools / "xdg-open");
    assert(acv::open_folder_external(root.string(), false) == R::Failed);
    close(inherited);
    env("PATH", old_path.c_str());
    if (had_ld) setenv("LD_LIBRARY_PATH", old_ld_copy.c_str(), 1); else unsetenv("LD_LIBRARY_PATH");
    env("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", ""); env("OVEREDV_ORIG_LD_LIBRARY_PATH", "");
    env("ACV_TEST_OPENER_RESULT", ""); env("ACV_TEST_INHERITED_FD", "");
#endif

    const std::string p_home  = std::string("/") + "home" + "/alice/game";
    const std::string p_users = std::string("/") + "Users" + "/bob/game";
    const std::string p_media = std::string("/") + "run" + "/media/eve/KORE/game";
    const std::string p_bare  = std::string("HOME=/") + "home" + "/frank";
    const std::string p_win1  = std::string("C") + ":\\Users\\carol\\game";
    const std::string p_win2  = std::string("C:/") + "Users/dave/game";
    const std::string fixture = p_home + " " + p_users + " " + p_media + " " + p_bare + " " + p_win1 + " " + p_win2 + "\n"
        "2026-12-08T09:35:04Z 18:35:04 std::runtime_error acv::crash [D3D12] [DEAD] [beef]\n"
        "alice@example.org 192.168.3.8 127.0.0.1 0.0.0.0 [2001:db8::1] ::1 fe80::42%eth0\n"
        "RPCN_PASSWORD=secret-value\nAuthorization: Bearer abc123\ntoken=tok\ncookie=session\nCookie: sid=xyz\npassword: pw2\n\"password\":\"pw3\"\nPS3_RIF_KEY: key123\n"
        "https://example.org/path?secret=foo&other=bar\nPilotSecret";
    auto scrubbed = acv::scrub_diagnostic_text(fixture, {"PilotSecret"}, 3600);
    for (auto private_value : {"alice", "bob", "carol", "dave", "eve", "frank", "192.168.3.8", "2001:db8", "fe80", "::1", "secret-value", "abc123", "session", "sid=xyz", "pw2", "pw3", "key123", "secret=foo", "PilotSecret"})
        assert(scrubbed.find(private_value) == std::string::npos);
    for (auto preserved : {"2026-12-08T09:35:04Z", "18:35:04", "std::runtime_error", "acv::crash", "[D3D12]", "[DEAD]", "[beef]"})
        assert(scrubbed.find(preserved) != std::string::npos);
    for (auto replacement : {"<HOME>/", "<EMAIL>", "<IP>", "<REDACTED>", "127.0.0.1", "0.0.0.0", "?<REDACTED>"})
        assert(scrubbed.find(replacement) != std::string::npos);
    assert(acv::scrub_diagnostic_text(std::string(5000, 'a')).size() <= 1500);
    assert(acv::scrub_diagnostic_text(std::string(5000, 'a'), {}, 3600).size() <= 3600);
    const auto url = acv::build_github_bug_report_url("v1 & beta", "Linux / Deck", fixture + std::string(8000, '&'), {"PilotSecret"});
    assert(url.starts_with("https://github.com/shameless-vibecoder/OveredV/issues/new?template=bug_report.yml&version=v1%20%26%20beta&os=Linux%20%2F%20Deck&logs="));
    assert(acv::build_github_bug_report_url("v1", "Linux", std::string(2000, '&')).size() >= 1948);
    assert(url.size() <= 1950 && url.find("PilotSecret") == std::string::npos);
    for (unsigned char c : url) assert(c > 32 && c < 127);
    auto hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); };
    for (std::size_t i = 0; i < url.size(); ++i) if (url[i] == '%') { assert(i + 2 < url.size() && hex(url[i+1]) && hex(url[i+2])); i += 2; }
    assert(acv::build_github_bug_report_url(std::string(8000, '%'), std::string(8000, '%'), std::string(8000, '%')).size() <= 1950);

    auto begin = [&] { return acv::diagnostics_begin_session(root.string(), "test-version"); };
    auto end = [&] { acv::diagnostics_end_session_clean(root.string()); };
    assert(!begin().crashed); assert(fs::exists(root / "session_active.marker"));
    end(); end(); assert(!fs::exists(root / "session_active.marker")); assert(!begin().crashed); end();
    write(root / "session_active.marker", "pid=2147483647\r\nversion=old-version\r\nstart=1\r\n");
    write(root / "overedv.prev.log", "FATAL previous crash " + p_home + " alice@example.org\n");
    write(root / "overedv.log", "current log only\n");
    auto crash = begin();
    assert(crash.crashed && crash.prev_version == "old-version");
    assert(crash.log_path == (root / "overedv.prev.log").string());
    assert(crash.scrubbed_summary.find("FATAL previous crash") != std::string::npos);
    assert(crash.scrubbed_summary.find("alice") == std::string::npos); end();
    write(root / "session_active.marker", "corrupt\n");
    fs::remove(root / "overedv.prev.log");
    assert(begin().scrubbed_summary.find("current log only") != std::string::npos); end();
    write(root / "session_active.marker", "pid=2147483647\nversion=old\n");
    env("ACV_INTERNAL_REEXEC", "1"); assert(!begin().crashed);
    assert(!std::getenv("ACV_INTERNAL_REEXEC") || std::string(std::getenv("ACV_INTERNAL_REEXEC")) != "1"); end();
#ifdef _WIN32
    // Parent shell process runs under the same user token and is queryable as live.
    unsigned long other = parent_pid();
    assert(other != 0 && other != pid());
#else
    unsigned long other = static_cast<unsigned long>(getppid());
#endif
    const std::string live_marker = "pid=" + std::to_string(other) + "\nversion=live\n";
    write(root / "session_active.marker", live_marker);
    assert(!begin().crashed); end(); assert(fs::exists(root / "session_active.marker"));
    // Active lock file must suppress false crash detection even with a dead/unlisted PID.
    write(root / "session_active.marker", "pid=2147483647\nversion=locked\n");
#ifdef _WIN32
    {
        HANDLE lh = CreateFileW((root / "session_active.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(lh != INVALID_HANDLE_VALUE);
        OVERLAPPED ov{};
        assert(LockFileEx(lh, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov));
        assert(!begin().crashed);
        CloseHandle(lh);
    }
#else
    {
        int lfd = open((root / "session_active.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        assert(lfd >= 0 && flock(lfd, LOCK_EX | LOCK_NB) == 0);
        assert(!begin().crashed);
        close(lfd);
    }
#endif
    assert(fs::exists(root / "session_active.marker"));
#ifndef _WIN32
    fs::remove(root / "session_active.marker");
    write(root / "untouched", "private");
    fs::create_symlink(root / "untouched", root / "session_active.marker");
    assert(begin().crashed); end();
    std::ifstream untouched(root / "untouched"); std::string contents; untouched >> contents; assert(contents == "private");
#endif
    {
        const std::string prev_home = std::getenv("HOME") ? std::getenv("HOME") : "";
        const std::string prev_up   = std::getenv("USERPROFILE") ? std::getenv("USERPROFILE") : "";
        env("HOME", root.string().c_str());
        env("USERPROFILE", root.string().c_str());
        const fs::path exp_log = root / "overedv.log";
        write(exp_log,
              "[OveredV] Host v0.9.13-beta | Active: ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02] | "
              "Titles: ACV v0.9.13-beta [BETA, BLUS30516 01.03] ; ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]\n"
              "unrelated line\n");
        const auto exp = acv::diagnostics_export_bug_report_log(exp_log.string(), "", "OveredV: v0.9.13-beta", {});
        env("HOME", prev_home.c_str());
        env("USERPROFILE", prev_up.c_str());
        assert(exp.key_excerpt.find("[OveredV] Host v0.9.13-beta") != std::string::npos);
        assert(exp.key_excerpt.find("ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);
        if (!exp.exported_path.empty()) {
            std::error_code rm_ec;
            fs::remove(exp.exported_path, rm_ec);
        }
    }
    fs::remove_all(root);
    std::cout << "ALL DIAGNOSTICS TESTS PASSED\n";
}
