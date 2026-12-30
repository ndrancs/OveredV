#pragma once
/*
 * OveredV — SDL-free Setup & Recompiler Engine (M2A).
 *
 * Shared by the standalone overedv-setup wizard (port/overedv_setup_gui.cpp)
 * and the inline Overed Game Hub setup view (port/acv_menu.cpp).
 *
 * Contains:
 *   - Minimal locale-independent JSON-lines parser for scripts/overedv_builder.py --json
 *   - Cross-platform UTF-8 path / env / writable-probe / BootstrapLock helpers
 *   - Native OS file/folder picker (no shell interpolation, zero SDL dependency)
 *   - ScanState, ViewMode, and SetupApp state machine + subprocess/job manager
 */

#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "overed_title.h"

namespace acv::setup {

inline void append_utf8_cp(std::string& out, uint32_t cp)
{
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

inline bool parse_hex4(const char* s, uint32_t& out)
{
    uint32_t v = 0;
    for (int k = 0; k < 4; ++k) {
        char c = s[k];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
        else return false;
    }
    out = v;
    return true;
}

/* Minimal strict JSON value extractor for our own overedv_builder.py --json lines */
inline std::string json_unescape(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            char n = raw[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else if (n == 't') out.push_back('\t');
            else if (n == 'b') out.push_back('\b');
            else if (n == 'f') out.push_back('\f');
            else if (n == '"' || n == '\\' || n == '/') out.push_back(n);
            else if (n == 'u' && i + 4 < raw.size()) {
                uint32_t code = 0;
                if (parse_hex4(raw.c_str() + i + 1, code)) {
                    i += 4;
                    /* Combine UTF-16 surrogate pair (\uD800..\uDBFF + \uDC00..\uDFFF) */
                    if (code >= 0xD800u && code <= 0xDBFFu &&
                        i + 6 < raw.size() && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
                        uint32_t lo = 0;
                        if (parse_hex4(raw.c_str() + i + 3, lo) && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            code = 0x10000u + (((code - 0xD800u) << 10) | (lo - 0xDC00u));
                            i += 6;
                        }
                    }
                    append_utf8_cp(out, code);
                } else {
                    i += 4;
                }
            } else {
                out.push_back(n);
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

inline bool json_find_key_value_span(const std::string& obj, const std::string& key, size_t& val_pos)
{
    const std::string needle = "\"" + key + "\"";
    int depth = 0;
    bool in_str = false;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            if (depth == 1 && obj.compare(i, needle.size(), needle) == 0) {
                size_t p = i + needle.size();
                while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                if (p < obj.size() && obj[p] == ':') {
                    ++p;
                    while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                    val_pos = p;
                    return true;
                }
            }
            in_str = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return false;
}

inline std::string json_get_object(const std::string& obj, const std::string& key)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '{') return "";
    int depth = 0;
    bool in_str = false;
    for (size_t i = p; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '{') ++depth;
        else if (c == '}') {
            if (--depth == 0) return obj.substr(p, i - p + 1);
        }
    }
    return "";
}

inline std::string json_get_string(const std::string& obj, const std::string& key, const std::string& def = "")
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '"') return def;
    size_t i = p + 1;
    for (; i < obj.size(); ++i) {
        if (obj[i] == '\\') { ++i; continue; }
        if (obj[i] == '"') return json_unescape(obj.substr(p + 1, i - (p + 1)));
    }
    return def;
}

inline bool json_get_bool(const std::string& obj, const std::string& key, bool def = false)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "true") == 0) return true;
    if (obj.compare(p, 5, "false") == 0) return false;
    return def;
}

inline double json_get_number(const std::string& obj, const std::string& key, double def = 0.0)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "null") == 0) return def;
    /* Locale-independent ASCII JSON number parser (immune to comma-decimal LC_NUMERIC). */
    const char* s = obj.c_str() + p;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') { ++s; }
    double val = 0.0;
    bool have_digits = false;
    while (*s >= '0' && *s <= '9') {
        val = val * 10.0 + static_cast<double>(*s - '0');
        have_digits = true;
        ++s;
    }
    if (*s == '.') {
        ++s;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            val += static_cast<double>(*s - '0') * frac;
            frac *= 0.1;
            have_digits = true;
            ++s;
        }
    }
    if (!have_digits) return def;
    if (*s == 'e' || *s == 'E') {
        ++s;
        bool eneg = false;
        if (*s == '-') { eneg = true; ++s; }
        else if (*s == '+') { ++s; }
        int exp_v = 0;
        while (*s >= '0' && *s <= '9') {
            exp_v = std::min(308, exp_v * 10 + (*s - '0'));
            ++s;
        }
        val *= std::pow(10.0, eneg ? -exp_v : exp_v);
    }
    return neg ? -val : val;
}

#ifdef _WIN32
inline std::wstring utf8_to_wide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline std::string wide_to_utf8(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

/* Exact Windows CommandLineToArgvW quoting (handles spaces, quotes, and trailing backslashes) */
inline std::wstring quote_win_arg_w(const std::wstring& a)
{
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            bs++;
        } else if (c == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            if (bs) { out.append(bs, L'\\'); bs = 0; }
            out.push_back(c);
        }
    }
    if (bs) out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

/* Always keep UI/CLI strings UTF-8 and convert via wide paths on Windows so non-ASCII
 * user folders (e.g. Japanese usernames / portable directories) never corrupt under ACP. */
inline std::filesystem::path u8_path(const std::string& s)
{
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wide(s));
#else
    return std::filesystem::path(s);
#endif
}

inline std::string path_u8(const std::filesystem::path& p)
{
#ifdef _WIN32
    return wide_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

inline std::string env_u8(const char* name)
{
#ifdef _WIN32
    std::wstring wn = utf8_to_wide(name);
    DWORD n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (n == 0) return "";
    std::wstring buf(n, L'\0');
    DWORD got = GetEnvironmentVariableW(wn.c_str(), buf.data(), n);
    if (got == 0) return "";
    buf.resize(got);
    return wide_to_utf8(buf);
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

// Keep the setup executable independently linkable (no emulator/config runtime).
inline bool setup_writable_probe(const std::string& dir)
{
    static std::atomic<unsigned long> seq{0};
    const auto root = u8_path(dir);
#ifdef _WIN32
    DWORD attr = GetFileAttributesW(root.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    auto probe = root / (".overedv-probe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(seq++));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_FLAG_DELETE_ON_CLOSE | FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    bool ok = WriteFile(h, "1", 1, &count, nullptr) && count == 1;
    CloseHandle(h);
    return ok;
#else
    int d = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (d < 0) return false;
    auto name = ".overedv-probe-" + std::to_string(getpid()) + "-" + std::to_string(seq++);
    int fd = openat(d, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    bool ok = fd >= 0;
    if (ok) {
        ok = write(fd, "1", 1) == 1;
        if (close(fd)) ok = false;
        if (unlinkat(d, name.c_str(), 0)) ok = false;
    }
    close(d);
    return ok;
#endif
}
inline void setup_export(const char* key, const std::string& value)
{
#ifdef _WIN32
    SetEnvironmentVariableW(utf8_to_wide(key).c_str(), utf8_to_wide(value).c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

/* Cross-platform interprocess lock for portable Python bootstrap */
struct BootstrapLock {
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    bool acquire(const std::filesystem::path& lock_path, const std::atomic<bool>& cancel)
    {
        for (int attempt = 0; attempt < 600 && !cancel.load(); ++attempt) {
            h = CreateFileW(lock_path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE,
                            0 /* exclusive */, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) return true;
            const DWORD err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) {
                return false; /* Permanent error (e.g. read-only Program Files); do not stall 60s. */
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }
    ~BootstrapLock()
    {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
#else
    int fd = -1;
    bool acquire(const std::filesystem::path& lock_path, const std::atomic<bool>& cancel)
    {
        fd = open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
        if (fd < 0) return false;
        for (int attempt = 0; attempt < 600 && !cancel.load(); ++attempt) {
            if (flock(fd, LOCK_EX | LOCK_NB) == 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        close(fd);
        fd = -1;
        return false;
    }
    ~BootstrapLock()
    {
        if (fd >= 0) {
            flock(fd, LOCK_UN);
            close(fd);
        }
    }
#endif
};

#ifndef _WIN32
/* Restore host LD_LIBRARY_PATH before execing external host tools (kdialog, zenity, curl, tar, python3)
 * so AppImage-bundled libraries in $APPDIR/usr/lib never break host binaries on SteamOS/Arch/Fedora. */
inline void restore_host_ld_library_path()
{
    const char* has_orig = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
    if (!has_orig) return;
    const char* orig = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
    if (std::strcmp(has_orig, "1") == 0 && orig && *orig) {
        setenv("LD_LIBRARY_PATH", orig, 1);
    } else {
        unsetenv("LD_LIBRARY_PATH");
    }
}
#endif

/* Native OS folder/file dialog (no shell interpolation!) */
struct OsPickResult {
    bool        backend_available = true;
    std::string path;
};

inline OsPickResult pick_os_path_native(void* native_hwnd, bool pick_file, const std::string& title,
                                        const std::string& filter_kdialog = "",
                                        const std::string& filter_zenity = "",
                                        const wchar_t* filter_win = nullptr)
{
#ifdef _WIN32
    (void)filter_kdialog;
    (void)filter_zenity;
    HWND hwnd_owner = static_cast<HWND>(native_hwnd);
    std::wstring wtitle = utf8_to_wide(title);
    if (pick_file) {
        std::vector<wchar_t> buf(32768, L'\0');
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_owner;
        ofn.lpstrFile = buf.data();
        ofn.nMaxFile = static_cast<DWORD>(buf.size());
        ofn.lpstrTitle = wtitle.c_str();
        if (filter_win && *filter_win) {
            ofn.lpstrFilter = filter_win;
            ofn.nFilterIndex = 1;
        }
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) return {true, wide_to_utf8(buf.data())};
        return {true, ""};
    } else {
        HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::string out;
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dlg))) && dlg) {
            DWORD opts = 0;
            if (SUCCEEDED(dlg->GetOptions(&opts))) {
                dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            }
            dlg->SetTitle(wtitle.c_str());
            if (SUCCEEDED(dlg->Show(hwnd_owner))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                    PWSTR wpath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        out = wide_to_utf8(wpath);
                        CoTaskMemFree(wpath);
                    }
                    item->Release();
                }
            }
            dlg->Release();
        } else {
            BROWSEINFOW bi{};
            bi.hwndOwner = hwnd_owner;
            bi.lpszTitle = wtitle.c_str();
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t buf[32768] = {};
                if (SHGetPathFromIDListW(pidl, buf) != FALSE) out = wide_to_utf8(buf);
                CoTaskMemFree(pidl);
            }
        }
        if (SUCCEEDED(hr_co)) CoUninitialize();
        return {true, out};
    }
#else
    (void)native_hwnd;
    (void)filter_win;
    struct DialogResult {
        bool launched = false;
        std::string path;
    };
    auto run_dialog = [](const std::vector<std::string>& argv) -> DialogResult {
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);

        int pipefd[2];
        if (pipe(pipefd) != 0) return {false, ""};
        pid_t pid = fork();
        if (pid == 0) {
            restore_host_ld_library_path();
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            close(pipefd[1]);
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return {false, ""};
        }
        std::string out;
        char buf[512];
        ssize_t n;
        while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
            out.append(buf, static_cast<size_t>(n));
        }
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        /* Signal crash (e.g. kdialog missing Qt plugin on GNOME) or 126/127 -> allow fallback. */
        if (WIFSIGNALED(st)) return {false, ""};
        const int code = WIFEXITED(st) ? WEXITSTATUS(st) : 127;
        if (code == 126 || code == 127) return {false, ""};
        if (code != 0) return {true, ""};
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return {true, out};
    };

    const char* home_env = std::getenv("HOME");
    const std::string start_dir = (home_env && *home_env) ? std::string(home_env) : ".";
    const char* de_env = std::getenv("XDG_CURRENT_DESKTOP");
    std::string de = de_env ? std::string(de_env) : "";
    for (char& ch : de) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    const bool prefer_kde = (de.find("kde") != std::string::npos || de.find("plasma") != std::string::npos);

    auto try_kdialog = [&]() -> DialogResult {
        if (pick_file) {
            std::vector<std::string> kd = {"kdialog", "--title", title, "--getopenfilename", start_dir};
            if (!filter_kdialog.empty()) kd.push_back(filter_kdialog);
            return run_dialog(kd);
        }
        return run_dialog({"kdialog", "--title", title, "--getexistingdirectory", start_dir});
    };
    auto try_zenity_like = [&](const char* bin) -> DialogResult {
        if (pick_file) {
            std::vector<std::string> zn = {bin, "--file-selection", "--title=" + title,
                                           "--filename=" + start_dir + "/"};
            if (!filter_zenity.empty()) {
                zn.push_back("--file-filter=" + filter_zenity);
                zn.push_back("--file-filter=All files | *");
            }
            return run_dialog(zn);
        }
        return run_dialog({bin, "--file-selection", "--directory", "--title=" + title,
                           "--filename=" + start_dir + "/"});
    };

    DialogResult r{};
    if (prefer_kde) {
        r = try_kdialog();
        if (!r.launched) r = try_zenity_like("zenity");
    } else {
        r = try_zenity_like("zenity");
        if (!r.launched) r = try_kdialog();
    }
    if (!r.launched) r = try_zenity_like("yad");
    if (!r.launched) r = try_zenity_like("qarma");
    return {r.launched, r.path};
#endif
}

/* Open a file in the host desktop viewer without inheriting AppImage LD_LIBRARY_PATH
 * or leaving unreaped zombie child processes on Linux. */
inline void open_file_in_os(const std::string& path)
{
    if (path.empty()) return;
#ifdef _WIN32
    std::wstring wp = utf8_to_wide(path);
    ShellExecuteW(nullptr, L"open", wp.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grand = fork();
        if (grand == 0) {
            restore_host_ld_library_path();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            const char* argv[] = {"xdg-open", path.c_str(), nullptr};
            execvp("xdg-open", const_cast<char* const*>(argv));
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) {
        int st = 0;
        waitpid(pid, &st, 0);
    }
#endif
}

inline void cleanup_aborted_iso_extracts(const std::string& data_dir)
{
    if (data_dir.empty()) return;
    std::error_code ec;
    const auto gd = u8_path(data_dir) / "gamedata";
    if (!std::filesystem::is_directory(gd, ec)) return;
    for (std::filesystem::directory_iterator it(gd, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        const std::string nm = path_u8(it->path().filename());
        if (nm.rfind(".PS3_GAME.extract.", 0) == 0) {
            std::error_code rec;
            std::filesystem::remove_all(it->path(), rec);
        }
    }
}

struct Rpcs3SaveEntry {
    std::string user_id;
    std::string path;
};

struct ScanState {
    bool loaded = false;
    bool disc_ok = false;
    std::string disc_kind;
    std::string disc_path;
    std::string disc_sku_serial;
    std::string disc_region;
    std::string disc_app_ver;
    std::string disc_msg = "Scanning...";

    bool eboot_ok = false;
    std::string eboot_status;
    std::string eboot_path;
    std::string eboot_detected_sku;
    std::string eboot_detected_ver;
    std::string eboot_msg = "Scanning...";

    bool fw_ok = false;
    std::string fw_status;
    std::string fw_path;
    std::string fw_msg = "Scanning...";

    bool rpcs3_needed = false;
    bool rpcs3_ok = true;
    std::string rpcs3_bin;
    std::string rpcs3_msg = "Scanning...";

    bool compiler_ok = false;
    std::string compiler_msg = "Scanning...";

    std::string rpcs3_save;
    std::vector<Rpcs3SaveEntry> rpcs3_saves;
    std::string dlc_rap;
    bool already_built = false;
    bool can_build = false;
};

enum class ViewMode { Configure, Building, Done, Error };

struct SetupApp {
    /* CLI options */
    std::string python_bin =
#ifdef _WIN32
        "python";
#else
        "python3";
#endif
    std::string builder_script;
    std::string src_root;
    std::string ps3recomp_dir;
    std::string data_dir;
    overed::TitleId title_id = overed::TitleId::Acv;

    /* User overrides */
    std::string override_disc;
    std::string override_eboot;
    std::string override_fw;
    std::string override_rpcs3;
    std::string override_rpcs3_save;
    int selected_rpcs3_save_idx = 0;
    bool import_save = true;

    /* Live shared state */
    std::mutex mtx;
    ViewMode mode = ViewMode::Configure;
    ScanState scan;
    int step_index = 0;
    int step_total = 7;
    std::string step_name = "Preparing Game Files";
    std::string step_detail;
    double progress_frac = 0.0;
    double eta_s = -1.0;
    std::string progress_label;
    std::deque<std::string> logs;
    std::string bootstrap_status;
    std::string error_msg;
    std::string error_detail;
    std::string error_log_path;
    int error_scroll = 0;
    int error_max_scroll = 0;
    std::chrono::steady_clock::time_point copied_until{};
    std::string done_module;
    std::atomic<bool> worker_running{false};
    std::atomic<bool> cancel_requested{false};
    bool python_explicit = false;
    bool python_ready = false;
    std::thread worker_thread;
    std::mutex proc_mtx;
#ifndef _WIN32
    pid_t child_pgid = 0;
#else
    HANDLE child_job = nullptr;
    HANDLE child_proc = nullptr;
#endif

    void join_worker()
    {
        if (worker_thread.joinable()) {
            worker_thread.join();
        }
    }

    void shutdown()
    {
        kill_child();
        join_worker();
    }

    ~SetupApp()
    {
        shutdown();
    }

    void push_log_locked(const std::string& line)
    {
        if (line.empty()) return;
        logs.push_back(line);
        while (logs.size() > 200) logs.pop_front();
    }

    void kill_child()
    {
        std::lock_guard<std::mutex> plk(proc_mtx);
        cancel_requested.store(true);
#ifndef _WIN32
        if (child_pgid > 0) {
            kill(-child_pgid, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            kill(-child_pgid, SIGKILL);
        }
#else
        if (child_job) {
            TerminateJobObject(child_job, 1);
        } else if (child_proc) {
            TerminateProcess(child_proc, 1);
        }
#endif
    }

    void set_title(overed::TitleId tid)
    {
        std::lock_guard<std::mutex> lk(mtx);
        if (title_id == tid) return;
        title_id = tid;
        override_disc.clear();
        override_eboot.clear();
        override_rpcs3_save.clear();
        selected_rpcs3_save_idx = 0;
        scan = ScanState{};
        mode = ViewMode::Configure;
        error_msg.clear();
        error_detail.clear();
        error_log_path.clear();
        bootstrap_status.clear();
    }

    std::vector<std::string> base_builder_argv(const char* mode_flag)
    {
        overed::TitleId tid = overed::TitleId::Acv;
        std::string ov_disc, ov_eboot, ov_fw, ov_rpcs3, ov_rpcs3_save;
        bool want_import_save = false;
        {
            std::lock_guard<std::mutex> lk(mtx);
            tid = title_id;
            ov_disc = override_disc;
            ov_eboot = override_eboot;
            ov_fw = override_fw;
            ov_rpcs3 = override_rpcs3;
            ov_rpcs3_save = override_rpcs3_save;
            if (ov_rpcs3_save.empty() && !scan.rpcs3_saves.empty()) {
                const int idx = std::clamp(selected_rpcs3_save_idx, 0, static_cast<int>(scan.rpcs3_saves.size()) - 1);
                ov_rpcs3_save = scan.rpcs3_saves[static_cast<size_t>(idx)].path;
            }
            want_import_save = import_save;
        }
        std::vector<std::string> argv = {
            python_bin, "-E", "-B", "-X", "utf8", builder_script, mode_flag, "--json",
            "--title", overed::title_descriptor(tid).key,
            "--data-dir", data_dir,
            "--src-root", src_root,
        };
        if (!ps3recomp_dir.empty()) {
            argv.push_back("--ps3recomp");
            argv.push_back(ps3recomp_dir);
        }
        if (!ov_disc.empty()) {
            argv.push_back("--vfs-root");
            argv.push_back(ov_disc);
        }
        if (!ov_eboot.empty()) {
            argv.push_back("--eboot");
            argv.push_back(ov_eboot);
        }
        if (!ov_fw.empty()) {
            argv.push_back("--firmware");
            argv.push_back(ov_fw);
        }
        if (!ov_rpcs3.empty()) {
            argv.push_back("--rpcs3");
            argv.push_back(ov_rpcs3);
        }
        if (std::strcmp(mode_flag, "--build") == 0 && want_import_save) {
            argv.push_back("--import-save");
            if (!ov_rpcs3_save.empty()) {
                argv.push_back("--rpcs3-save-path");
                argv.push_back(ov_rpcs3_save);
            }
        }
        return argv;
    }

    void handle_json_line(const std::string& line)
    {
        if (line.empty() || line[0] != '{') {
            std::lock_guard<std::mutex> lk(mtx);
            push_log_locked(line);
            return;
        }
        const std::string kind = json_get_string(line, "type");
        std::lock_guard<std::mutex> lk(mtx);
        if (kind == "scan") {
            ScanState s;
            s.loaded = true;
            const std::string d = json_get_object(line, "disc");
            s.disc_ok = json_get_bool(d, "ok");
            s.disc_kind = json_get_string(d, "kind");
            s.disc_path = json_get_string(d, "path");
            s.disc_sku_serial = json_get_string(d, "sku_serial");
            s.disc_region = json_get_string(d, "region");
            s.disc_app_ver = json_get_string(d, "app_ver");
            s.disc_msg = json_get_string(d, "message");

            const std::string eb = json_get_object(line, "eboot");
            s.eboot_ok = json_get_bool(eb, "ok");
            s.eboot_status = json_get_string(eb, "status");
            s.eboot_path = json_get_string(eb, "elf_path");
            if (s.eboot_path.empty()) s.eboot_path = json_get_string(eb, "bin_path");
            if (s.eboot_path.empty()) s.eboot_path = json_get_string(eb, "pkg_path");
            s.eboot_detected_sku = json_get_string(eb, "detected_sku");
            s.eboot_detected_ver = json_get_string(eb, "detected_version");
            s.eboot_msg = json_get_string(eb, "message");

            const std::string fw = json_get_object(line, "firmware");
            s.fw_ok = json_get_bool(fw, "ok");
            s.fw_status = json_get_string(fw, "status");
            s.fw_path = json_get_string(fw, "dev_flash");
            s.fw_msg = json_get_string(fw, "message");

            const std::string rp = json_get_object(line, "rpcs3");
            s.rpcs3_needed = json_get_bool(rp, "needed");
            s.rpcs3_ok = json_get_bool(rp, "ok");
            s.rpcs3_bin = json_get_string(rp, "binary");
            s.rpcs3_msg = json_get_string(rp, "message");

            const std::string cp = json_get_object(line, "compiler");
            s.compiler_ok = json_get_bool(cp, "ok");
            s.compiler_msg = json_get_string(cp, "message");

            const std::string ex = json_get_object(line, "extras");
            s.rpcs3_save = json_get_string(ex, "rpcs3_save");
            s.dlc_rap = json_get_string(ex, "dlc_rap");
            size_t arr_pos = 0;
            if (json_find_key_value_span(ex, "rpcs3_saves", arr_pos) && arr_pos < ex.size() && ex[arr_pos] == '[') {
                size_t p = arr_pos + 1;
                while (p < ex.size() && ex[p] != ']') {
                    while (p < ex.size() && (ex[p] == ' ' || ex[p] == ',' || ex[p] == '\t' || ex[p] == '\n' || ex[p] == '\r')) ++p;
                    if (p >= ex.size() || ex[p] != '{') break;
                    int depth = 0;
                    bool in_s = false;
                    size_t start = p;
                    for (; p < ex.size(); ++p) {
                        char c = ex[p];
                        if (in_s) {
                            if (c == '\\') { ++p; continue; }
                            if (c == '"') in_s = false;
                            continue;
                        }
                        if (c == '"') in_s = true;
                        else if (c == '{') ++depth;
                        else if (c == '}') {
                            if (--depth == 0) {
                                const std::string item = ex.substr(start, p - start + 1);
                                Rpcs3SaveEntry ent;
                                ent.user_id = json_get_string(item, "user_id");
                                ent.path = json_get_string(item, "path");
                                if (!ent.path.empty()) s.rpcs3_saves.push_back(std::move(ent));
                                ++p;
                                break;
                            }
                        }
                    }
                }
            }
            if (s.rpcs3_saves.empty() && !s.rpcs3_save.empty()) {
                s.rpcs3_saves.push_back({"00000001", s.rpcs3_save});
            }
            if (selected_rpcs3_save_idx >= static_cast<int>(s.rpcs3_saves.size())) {
                selected_rpcs3_save_idx = 0;
            }

            s.already_built = json_get_bool(line, "already_built");
            s.can_build = json_get_bool(line, "can_build");
            scan = std::move(s);
        } else if (kind == "step") {
            step_index = static_cast<int>(json_get_number(line, "index", 0));
            step_total = std::max(1, static_cast<int>(json_get_number(line, "total", 7)));
            step_name = json_get_string(line, "name");
            step_detail = json_get_string(line, "detail");
            progress_frac = 0.0;
            eta_s = -1.0;
            progress_label.clear();
            push_log_locked("==> " + step_name + ": " + step_detail);
        } else if (kind == "progress") {
            progress_frac = std::clamp(json_get_number(line, "fraction", 0.0), 0.0, 1.0);
            eta_s = json_get_number(line, "eta_s", -1.0);
            progress_label = json_get_string(line, "label");
        } else if (kind == "log") {
            push_log_locked(json_get_string(line, "line"));
        } else if (kind == "done") {
            done_module = json_get_string(line, "game_module");
            progress_frac = 1.0;
            mode = ViewMode::Done;
        } else if (kind == "error") {
            error_msg = json_get_string(line, "message", "Setup failed");
            error_detail = json_get_string(line, "detail");
            std::string lp = json_get_string(line, "log_path");
            if (!lp.empty()) error_log_path = lp;
            if (!error_msg.empty()) push_log_locked("ERROR: " + error_msg);
            if (!error_detail.empty()) {
                size_t p = 0;
                while (p < error_detail.size()) {
                    size_t nl = error_detail.find('\n', p);
                    std::string seg = (nl == std::string::npos) ? error_detail.substr(p) : error_detail.substr(p, nl - p);
                    if (!seg.empty()) push_log_locked("  " + seg);
                    if (nl == std::string::npos) break;
                    p = nl + 1;
                }
            }
            error_scroll = 1000000; /* auto-scroll to latest error lines */
            if (!cancel_requested.load()) {
                mode = ViewMode::Error;
            }
        }
    }

    int run_builder_sync(const std::vector<std::string>& argv)
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return 1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

        std::wstring cmdline;
        for (size_t i = 0; i < argv.size(); ++i) {
            if (i) cmdline.push_back(L' ');
            cmdline += quote_win_arg_w(utf8_to_wide(argv[i]));
        }
        HANDLE h_nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = (h_nul != INVALID_HANDLE_VALUE) ? h_nul : nullptr;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
        mutable_cmd.push_back(L'\0');

        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }

        BOOL ok = FALSE;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                if (h_nul != INVALID_HANDLE_VALUE) CloseHandle(h_nul);
                CloseHandle(wr);
                CloseHandle(rd);
                if (job) CloseHandle(job);
                return 1;
            }
            ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
            if (ok) {
                if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
                    CloseHandle(job);
                    job = nullptr;
                }
                child_job = job;
                child_proc = pi.hProcess;
                ResumeThread(pi.hThread);
            }
        }
        if (h_nul != INVALID_HANDLE_VALUE) CloseHandle(h_nul);
        CloseHandle(wr);
        if (!ok) {
            CloseHandle(rd);
            if (job) CloseHandle(job);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        DWORD nread = 0;
        while (ReadFile(rd, tmp, sizeof(tmp), &nread, nullptr) && nread > 0) {
            for (DWORD i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        CloseHandle(rd);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_proc = nullptr;
            child_job = nullptr;
        }
        if (job) CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(ec);
#else
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);

        int pipefd[2];
        if (pipe(pipefd) != 0) return 1;
        pid_t pid = -1;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                close(pipefd[0]);
                close(pipefd[1]);
                return 1;
            }
            pid = fork();
            if (pid == 0) {
                setpgid(0, 0);
                restore_host_ld_library_path();
                close(pipefd[0]);
                dup2(pipefd[1], STDOUT_FILENO);
                dup2(pipefd[1], STDERR_FILENO);
                close(pipefd[1]);
                execvp(cargv[0], cargv.data());
                _exit(127);
            }
            if (pid > 0) {
                setpgid(pid, pid);
                child_pgid = pid;
            }
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        ssize_t nread = 0;
        while ((nread = read(pipefd[0], tmp, sizeof(tmp))) > 0) {
            for (ssize_t i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_pgid = 0;
        }
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
    }

    /* Clean-room FIPS 180-4 SHA-256 for verifying portable Python downloads natively */
    static bool sha256_file_info(const std::filesystem::path& p, uint64_t& out_size, std::string& out_hex)
    {
        static const uint32_t K[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
        };
        auto rotr = [](uint32_t x, uint32_t n) -> uint32_t { return (x >> n) | (x << (32u - n)); };
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        uint32_t st[8] = {
            0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
            0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
        };
        uint8_t blk[64];
        size_t blen = 0;
        uint64_t total = 0;
        auto process = [&](const uint8_t* b) {
            uint32_t w[64];
            for (int i = 0; i < 16; ++i) {
                w[i] = (static_cast<uint32_t>(b[i * 4]) << 24) |
                       (static_cast<uint32_t>(b[i * 4 + 1]) << 16) |
                       (static_cast<uint32_t>(b[i * 4 + 2]) << 8) |
                        static_cast<uint32_t>(b[i * 4 + 3]);
            }
            for (int i = 16; i < 64; ++i) {
                uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint32_t a = st[0], b0 = st[1], c = st[2], d = st[3], e = st[4], f0 = st[5], g = st[6], h = st[7];
            for (int i = 0; i < 64; ++i) {
                uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                uint32_t ch = (e & f0) ^ ((~e) & g);
                uint32_t t1 = h + S1 + ch + K[i] + w[i];
                uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
                uint32_t t2 = S0 + maj;
                h = g; g = f0; f0 = e; e = d + t1; d = c; c = b0; b0 = a; a = t1 + t2;
            }
            st[0] += a; st[1] += b0; st[2] += c; st[3] += d;
            st[4] += e; st[5] += f0; st[6] += g; st[7] += h;
        };
        std::vector<uint8_t> buf(65536);
        while (f) {
            f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            size_t n = static_cast<size_t>(f.gcount());
            total += n;
            size_t off = 0;
            while (off < n) {
                size_t take = std::min(64 - blen, n - off);
                std::memcpy(blk + blen, buf.data() + off, take);
                blen += take;
                off += take;
                if (blen == 64) { process(blk); blen = 0; }
            }
        }
        uint64_t bits = total * 8ull;
        blk[blen++] = 0x80u;
        if (blen > 56) {
            std::memset(blk + blen, 0, 64 - blen);
            process(blk);
            blen = 0;
        }
        std::memset(blk + blen, 0, 56 - blen);
        for (int i = 0; i < 8; ++i) blk[56 + i] = static_cast<uint8_t>((bits >> (56 - i * 8)) & 0xFFu);
        process(blk);
        char hex[65];
        for (int i = 0; i < 8; ++i) std::snprintf(hex + i * 8, 9, "%08x", st[i]);
        hex[64] = '\0';
        out_size = total;
        out_hex = hex;
        return true;
    }

    int run_tool_quiet(const std::vector<std::string>& argv, int timeout_ms = 60000,
                       const std::filesystem::path* work_dir = nullptr)
    {
        if (cancel_requested.load()) return 130;
#ifdef _WIN32
        std::wstring cmdline;
        for (size_t i = 0; i < argv.size(); ++i) {
            if (i) cmdline.push_back(L' ');
            cmdline += quote_win_arg_w(utf8_to_wide(argv[i]));
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mcmd(cmdline.begin(), cmdline.end());
        mcmd.push_back(L'\0');
        std::wstring wcwd = work_dir ? work_dir->wstring() : L"";
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }
        BOOL ok = CreateProcessW(nullptr, mcmd.data(), nullptr, nullptr, FALSE,
                                 CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                 wcwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
        if (!ok) {
            if (job) CloseHandle(job);
            return 127;
        }
        if (job) AssignProcessToJobObject(job, pi.hProcess);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                if (job) CloseHandle(job);
                return 130;
            }
            child_proc = pi.hProcess;
            child_job = job;
        }
        ResumeThread(pi.hThread);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool timed_out = false;
        while (WaitForSingleObject(pi.hProcess, 50) == WAIT_TIMEOUT) {
            if (cancel_requested.load() || std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                if (job) TerminateJobObject(job, 1);
                else TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1000);
                break;
            }
        }
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_proc = nullptr;
            child_job = nullptr;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (job) CloseHandle(job);
        return timed_out ? 124 : static_cast<int>(ec);
#else
        std::vector<char*> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
        cargv.push_back(nullptr);
        std::string cwd_s = work_dir ? work_dir->string() : "";

        pid_t pid = fork();
        if (pid == 0) {
            setpgid(0, 0);
            restore_host_ld_library_path();
            if (!cwd_s.empty()) {
                if (chdir(cwd_s.c_str()) != 0) _exit(126);
            }
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        if (pid < 0) return 127;
        setpgid(pid, pid);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                kill(-pid, SIGKILL);
                waitpid(pid, nullptr, 0);
                return 130;
            }
            child_pgid = pid;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        int st = 0;
        bool timed_out = false;
        while (true) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid) break;
            if (r < 0) { st = 1; break; }
            if (cancel_requested.load() || std::chrono::steady_clock::now() >= deadline) {
                timed_out = true;
                kill(-pid, SIGTERM);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                kill(-pid, SIGKILL);
                waitpid(pid, &st, 0);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_pgid = -1;
        }
        if (timed_out) return 124;
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
    }

    bool probe_python(const std::string& bin)
    {
        if (cancel_requested.load()) return false;
        return run_tool_quiet(
            {bin, "-E", "-c", "import sys; raise SystemExit(0 if sys.version_info >= (3, 10) else 1)"},
            15000) == 0;
    }

    /* Ensures a working Python >= 3.10 is available: checks portable cache, system PATH,
     * and if neither exists automatically downloads the pinned official portable Python
     * under an interprocess lock inside a private unique temp directory. */
    bool ensure_python()
    {
        if (cancel_requested.load()) return false;
        if (python_ready && probe_python(python_bin)) return true;

        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path tools_dir = u8_path(data_dir) / "tools";
        const fs::path py_dir = tools_dir / "python";
#ifdef _WIN32
        const fs::path cached_py = py_dir / "python.exe";
        const char* tool_key = "python-win64";
        const char* def_url  = "https://www.python.org/ftp/python/3.13.9/python-3.13.9-embed-amd64.zip";
        const uint64_t def_sz = 10926675ull;
        const char* def_sha  = "91d828c2da3a029b41699e918674a0cb379c02cf20dab9c501306885f837402a";
#else
        const fs::path cached_py = py_dir / "bin" / "python3";
        const char* tool_key = "python-linux-x64";
        const char* def_url  = "https://github.com/astral-sh/python-build-standalone/releases/download/20261021/cpython-3.13.17%2B20261021-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz";
        const uint64_t def_sz = 35356674ull;
        const char* def_sha  = "f829adc9d888e76c8801b4799ed444188d35239fcae3a9808a99ec5cb0d8d92c";
#endif

        if (python_explicit && probe_python(python_bin)) {
            python_ready = true;
            return true;
        }
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            return true;
        }
        if (!python_explicit && probe_python(python_bin)) {
            python_ready = true;
            return true;
        }
        if (cancel_requested.load()) return false;

        fs::create_directories(tools_dir, ec);
        BootstrapLock lock;
        if (!lock.acquire(tools_dir / ".python_bootstrap.lock", cancel_requested)) {
            return false;
        }
        /* Re-check after acquiring lock in case a sibling instance just finished installing */
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            return true;
        }
        if (cancel_requested.load()) return false;

        /* Read pinned Python URL/size/SHA-256 from scripts/toolchain.json if present */
        std::string url = def_url;
        uint64_t exp_sz = def_sz;
        std::string exp_sha = def_sha;
        {
            std::ifstream tf(u8_path(src_root) / "scripts" / "toolchain.json");
            if (tf) {
                std::string text((std::istreambuf_iterator<char>(tf)), std::istreambuf_iterator<char>());
                std::string tools_obj = json_get_object(text, "tools");
                std::string entry = json_get_object(tools_obj, tool_key);
                std::string u = json_get_string(entry, "url");
                std::string sh = json_get_string(entry, "sha256");
                double sz = json_get_number(entry, "size", 0.0);
                if (!u.empty() && !sh.empty() && sz > 0.0) {
                    url = u;
                    exp_sha = sh;
                    exp_sz = static_cast<uint64_t>(sz);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status = "Downloading portable Python (one-time)...";
        }
        /* Private unique staging directory inside tools/ (prevents races and TOCTOU) */
        const uint64_t nonce = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
        const uint64_t my_pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
        const uint64_t my_pid = static_cast<uint64_t>(getpid());
#endif
        const fs::path stage_dir = tools_dir / (".py_stage_" + std::to_string(my_pid) + "_" + std::to_string(nonce));
        fs::create_directories(stage_dir, ec);
        if (ec) return false;
#ifndef _WIN32
        chmod(stage_dir.c_str(), 0700);
#endif
        auto cleanup_stage = [&]() {
            std::error_code cec;
            fs::remove_all(stage_dir, cec);
        };

#ifdef _WIN32
        auto win_sys32_tool = [&](const char* exe_name) -> std::string {
            std::string sr = env_u8("SystemRoot");
            if (sr.empty()) sr = "C:\\Windows";
            fs::path p = fs::path(utf8_to_wide(sr)) / "System32" / exe_name;
            std::error_code tec;
            if (fs::is_regular_file(p, tec)) return path_u8(p);
            return exe_name;
        };
        const std::string sys_curl = win_sys32_tool("curl.exe");
        const std::string sys_tar  = win_sys32_tool("tar.exe");
        const fs::path dl_path = stage_dir / "python.zip";
        int rc = run_tool_quiet(
            {sys_curl, "-fSL", "--retry", "3", "--connect-timeout", "30", "--max-time", "240",
             "-o", "python.zip", url},
            260000, &stage_dir);
#else
        const fs::path dl_path = stage_dir / "python.tar.gz";
        int rc = run_tool_quiet(
            {"curl", "-fSL", "--retry", "3", "--connect-timeout", "30", "--max-time", "240",
             "-o", "python.tar.gz", url},
            260000, &stage_dir);
        if (rc == 127 && !cancel_requested.load()) {
            rc = run_tool_quiet(
                {"wget", "-q", "--timeout=30", "--tries=3", "-O", "python.tar.gz", url},
                260000, &stage_dir);
        }
#endif
        if (rc != 0 || cancel_requested.load()) {
            cleanup_stage();
            return false;
        }

        {
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status = "Verifying & unpacking portable Python...";
        }
        uint64_t got_sz = 0;
        std::string got_sha;
        if (!sha256_file_info(dl_path, got_sz, got_sha) || got_sz != exp_sz || got_sha != exp_sha) {
            cleanup_stage();
            return false;
        }
        if (cancel_requested.load()) {
            cleanup_stage();
            return false;
        }

        const fs::path unpack_tmp = stage_dir / "unpacked";
        fs::create_directories(unpack_tmp, ec);
#ifdef _WIN32
        rc = run_tool_quiet({sys_tar, "-xf", "python.zip", "-C", "unpacked"}, 120000, &stage_dir);
        /* Remove embeddable ._pth so standard sys.path works for script subdirectories */
        if (rc == 0) {
            for (const auto& ent : fs::directory_iterator(unpack_tmp, ec)) {
                if (ent.path().extension() == L"._pth") fs::remove(ent.path(), ec);
            }
        }
        const fs::path staged_py = unpack_tmp / "python.exe";
#else
        rc = run_tool_quiet(
            {"tar", "-xzf", "python.tar.gz", "-C", "unpacked", "--strip-components=1"},
            120000, &stage_dir);
        const fs::path staged_py = unpack_tmp / "bin" / "python3";
#endif
        fs::remove(dl_path, ec);
        if (rc != 0 || cancel_requested.load() || !fs::is_regular_file(staged_py, ec) ||
            !probe_python(path_u8(staged_py))) {
            cleanup_stage();
            return false;
        }

        /* Protected swap with rollback and Windows Defender retry backoff */
        auto retry_rename = [](const fs::path& a, const fs::path& b, std::error_code& out_ec) {
            out_ec.clear();
            for (int r = 0; r < 12; ++r) {
                fs::rename(a, b, out_ec);
                if (!out_ec) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(50 * (r + 1)));
            }
        };
        const fs::path backup_dir = stage_dir / "prev_python";
        bool moved_old = false;
        if (fs::exists(py_dir, ec)) {
            retry_rename(py_dir, backup_dir, ec);
            if (ec) {
                cleanup_stage();
                return false;
            }
            moved_old = true;
        }
        retry_rename(unpack_tmp, py_dir, ec);
        if (ec) {
            if (moved_old) {
                std::error_code rbec;
                retry_rename(backup_dir, py_dir, rbec);
            }
            cleanup_stage();
            return false;
        }
        cleanup_stage();
        if (fs::is_regular_file(cached_py, ec) && probe_python(path_u8(cached_py))) {
            python_bin = path_u8(cached_py);
            python_ready = true;
            std::lock_guard<std::mutex> lk(mtx);
            bootstrap_status.clear();
            return true;
        }
        return false;
    }

    void start_scan()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> lk(mtx);
            scan.loaded = false;
        }
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        worker_thread = std::thread([this]() {
            if (!ensure_python()) {
                if (!cancel_requested.load()) {
                    std::lock_guard<std::mutex> lk(mtx);
                    bootstrap_status = "Portable Python download failed - check internet connection or install Python 3, then click Re-Scan.";
                    scan.loaded = true;
                    scan.disc_ok = false;
                    scan.eboot_ok = false;
                    scan.fw_ok = false;
                    scan.rpcs3_ok = false;
                    scan.rpcs3_needed = false;
                    scan.compiler_ok = false;
                    scan.can_build = false;
                    scan.disc_msg = "Scan unavailable until Python 3 is ready.";
                    scan.eboot_msg = "Scan unavailable until Python 3 is ready.";
                    scan.fw_msg = "Scan unavailable until Python 3 is ready.";
                    scan.rpcs3_msg = "Scan unavailable until Python 3 is ready.";
                    scan.compiler_msg = "Python 3 unavailable - install Python 3 or check internet connection.";
                }
                worker_running.store(false);
                return;
            }
            if (cancel_requested.load()) {
                worker_running.store(false);
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                bootstrap_status.clear();
            }
            auto argv = base_builder_argv("--scan");
            int rc = run_builder_sync(argv);
            if (rc != 0) {
                std::lock_guard<std::mutex> lk(mtx);
                if (!scan.loaded) {
                    bootstrap_status = "Auto-scan failed (builder exit " + std::to_string(rc) + ") - verify Python / permissions and click Re-Scan.";
                    scan.loaded = true;
                    scan.disc_ok = false;
                    scan.eboot_ok = false;
                    scan.fw_ok = false;
                    scan.rpcs3_ok = false;
                    scan.rpcs3_needed = false;
                    scan.compiler_ok = false;
                    scan.can_build = false;
                    scan.disc_msg = "Auto-scan did not complete - browse manually or click Re-Scan.";
                    scan.eboot_msg = "Auto-scan did not complete - click Re-Scan to retry.";
                    scan.fw_msg = "Auto-scan did not complete - browse dev_flash/ or click Re-Scan.";
                    scan.rpcs3_msg = "Auto-scan did not complete.";
                    scan.compiler_msg = "Build-tool check failed - click Re-Scan to retry.";
                }
            }
            worker_running.store(false);
        });
    }

    void start_build()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            mode = ViewMode::Building;
            step_index = 0;
            step_total = 7;
            step_name = "Preparing Game Files";
            step_detail = "Starting automated OveredV build...";
            progress_frac = 0.0;
            eta_s = -1.0;
            progress_label.clear();
            logs.clear();
            error_msg.clear();
            error_detail.clear();
            error_log_path = path_u8(u8_path(data_dir) / "setup" / "build.log");
            error_scroll = 0;
            error_max_scroll = 0;
        }
        auto argv = base_builder_argv("--build");
        worker_thread = std::thread([this, argv]() {
            int rc = run_builder_sync(argv);
            if (cancel_requested.load()) {
                cleanup_aborted_iso_extracts(data_dir);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (cancel_requested.load()) {
                    mode = ViewMode::Configure;
                } else if (rc != 0 && mode != ViewMode::Error) {
                    mode = ViewMode::Error;
                    error_scroll = 1000000;
                    if (error_msg.empty()) error_msg = "Build stopped with exit code " + std::to_string(rc);
                }
            }
            worker_running.store(false);
        });
    }

    std::string build_clipboard_error_text()
    {
        std::lock_guard<std::mutex> lk(mtx);
        std::string out = "OveredV Setup Error\n";
        out += "Step: " + step_name + "\n";
        if (!error_msg.empty()) out += "Error: " + error_msg + "\n";
        if (!error_detail.empty()) out += error_detail + "\n";
        if (!error_log_path.empty()) out += "Log file: " + error_log_path + "\n";
        out += "\n--- Recent Build Log ---\n";
        int start = std::max(0, static_cast<int>(logs.size()) - 40);
        for (int i = start; i < static_cast<int>(logs.size()); ++i) {
            out += logs[static_cast<size_t>(i)] + "\n";
        }
        return out;
    }
};

} // namespace acv::setup
