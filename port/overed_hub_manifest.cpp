/*
 * overed_hub_manifest.cpp - Clean-room runtime title discovery & launch handoff.
 */
#include "overed_hub_manifest.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <cerrno>
#  include <cstring>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace acv {
namespace {

namespace fs = std::filesystem;

bool has_ctrl_char(const std::string& s)
{
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

bool valid_title_id(const std::string& id)
{
    if (id.empty() || id.size() > 24) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string to_lower_ascii(std::string s)
{
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

/* Minimal strict JSON parser for flat Overed title manifest objects. */
class ManifestJson {
    std::string_view t_;
    size_t           p_ = 0;

    void ws()
    {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\r' || t_[p_] == '\n')) ++p_;
    }
    bool take(char c)
    {
        ws();
        if (p_ < t_.size() && t_[p_] == c) {
            ++p_;
            return true;
        }
        return false;
    }
    bool str(std::string& out)
    {
        out.clear();
        ws();
        if (p_ >= t_.size() || t_[p_] != '"') return false;
        ++p_;
        while (p_ < t_.size()) {
            const char ch = t_[p_++];
            if (ch == '"') return true;
            if (static_cast<unsigned char>(ch) < 0x20u) return false;
            if (ch == '\\') {
                if (p_ >= t_.size()) return false;
                const char e = t_[p_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: return false;
                }
            } else {
                out.push_back(ch);
            }
            if (out.size() > 4096) return false;
        }
        return false;
    }
    bool skip_val(int depth)
    {
        if (depth > 8) return false;
        ws();
        if (p_ >= t_.size()) return false;
        const char c = t_[p_];
        if (c == '"') {
            std::string dummy;
            return str(dummy);
        }
        if (c == '{') {
            ++p_;
            if (take('}')) return true;
            do {
                std::string k;
                if (!str(k) || !take(':') || !skip_val(depth + 1)) return false;
                if (take('}')) return true;
            } while (take(','));
            return false;
        }
        if (c == '[') {
            ++p_;
            if (take(']')) return true;
            do {
                if (!skip_val(depth + 1)) return false;
                if (take(']')) return true;
            } while (take(','));
            return false;
        }
        if (t_.substr(p_, 4) == "true")  { p_ += 4; return true; }
        if (t_.substr(p_, 5) == "false") { p_ += 5; return true; }
        if (t_.substr(p_, 4) == "null")  { p_ += 4; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            if (t_[p_] == '-') ++p_;
            if (p_ >= t_.size() || !std::isdigit(static_cast<unsigned char>(t_[p_]))) return false;
            while (p_ < t_.size() && std::isdigit(static_cast<unsigned char>(t_[p_]))) ++p_;
            if (p_ < t_.size() && t_[p_] == '.') {
                ++p_;
                if (p_ >= t_.size() || !std::isdigit(static_cast<unsigned char>(t_[p_]))) return false;
                while (p_ < t_.size() && std::isdigit(static_cast<unsigned char>(t_[p_]))) ++p_;
            }
            return true;
        }
        return false;
    }
    bool str_array(std::vector<std::string>& out)
    {
        out.clear();
        if (!take('[')) return false;
        if (take(']')) return true;
        do {
            std::string item;
            if (!str(item) || has_ctrl_char(item)) return false;
            if (out.size() >= 32) return false;
            out.push_back(std::move(item));
            if (take(']')) return true;
        } while (take(','));
        return false;
    }

public:
    explicit ManifestJson(std::string_view t) : t_(t) {}

    bool parse(OveredTitleManifest& m)
    {
        if (!take('{')) return false;
        if (take('}')) return false;
        do {
            std::string key;
            if (!str(key) || !take(':')) return false;
            if (key == "id") {
                if (!str(m.id)) return false;
            } else if (key == "title_line1") {
                if (!str(m.title_line1)) return false;
            } else if (key == "title_line2") {
                if (!str(m.title_line2)) return false;
            } else if (key == "version") {
                if (!str(m.version)) return false;
            } else if (key == "executable") {
                if (!str(m.executable_path)) return false;
            } else if (key == "working_dir") {
                if (!str(m.working_dir)) return false;
            } else if (key == "args") {
                if (!str_array(m.args)) return false;
            } else {
                if (!skip_val(1)) return false;
            }
            if (take('}')) {
                ws();
                return p_ == t_.size();
            }
        } while (take(','));
        return false;
    }
};

bool is_safe_executable_file(const fs::path& p)
{
    std::error_code ec;
    const auto st = fs::symlink_status(p, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) {
        return false;
    }
#ifndef _WIN32
    struct stat sb{};
    if (stat(p.c_str(), &sb) != 0) return false;
    if ((sb.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) == 0) return false;
#endif
    return true;
}

bool try_load_manifest_file(const fs::path& file_path, const std::string& want_id,
                            OveredTitleManifest& out)
{
    std::error_code ec;
    const auto st = fs::symlink_status(file_path, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const auto fsz = fs::file_size(file_path, ec);
    if (ec || fsz == 0 || fsz > 65536u) return false;

    std::ifstream in(file_path, std::ios::binary);
    if (!in.is_open()) return false;
    std::ostringstream ss;
    ss << in.rdbuf();

    OveredTitleManifest cand;
    if (!parse_overed_title_manifest(ss.str(), file_path.parent_path().string(), cand, true)) {
        return false;
    }
    if (!want_id.empty() && cand.id != want_id) return false;
    cand.manifest_path = file_path.string();
    out = std::move(cand);
    return true;
}

#ifdef _WIN32
std::wstring utf8_to_wide_local(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quote_win32_arg(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++bs;
        } else if (ch == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            if (bs > 0) {
                out.append(bs, L'\\');
                bs = 0;
            }
            out.push_back(ch);
        }
    }
    if (bs > 0) out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

} // namespace

bool parse_overed_title_manifest(const std::string& json_text,
                                 const std::string& manifest_dir,
                                 OveredTitleManifest& out,
                                 bool verify_exists)
{
    out = {};
    if (json_text.empty() || json_text.size() > 65536u) return false;
    OveredTitleManifest m;
    if (!ManifestJson(json_text).parse(m)) return false;

    m.id = to_lower_ascii(m.id);
    if (!valid_title_id(m.id)) return false;
    if (m.executable_path.empty() || has_ctrl_char(m.executable_path) ||
        has_ctrl_char(m.title_line1) || has_ctrl_char(m.title_line2) ||
        has_ctrl_char(m.version) || has_ctrl_char(m.working_dir)) {
        return false;
    }
    if (m.title_line1.size() > 48 || m.title_line2.size() > 48 || m.version.size() > 32) {
        return false;
    }

    const fs::path base = manifest_dir.empty() ? fs::current_path() : fs::path(manifest_dir);
    fs::path exe_p(m.executable_path);
    if (exe_p.is_relative()) exe_p = (base / exe_p).lexically_normal();
    m.executable_path = exe_p.string();

    if (!m.working_dir.empty()) {
        fs::path wd_p(m.working_dir);
        if (wd_p.is_relative()) wd_p = (base / wd_p).lexically_normal();
        m.working_dir = wd_p.string();
    } else {
        m.working_dir = exe_p.parent_path().string();
    }

    if (verify_exists) {
        if (!is_safe_executable_file(exe_p)) return false;
        std::error_code ec;
        if (!m.working_dir.empty() && !fs::is_directory(fs::path(m.working_dir), ec)) return false;
    }
    m.available = true;
    out = std::move(m);
    return true;
}

bool discover_sibling_title_manifest(const std::string& target_id,
                                     const std::string& exe_dir,
                                     const std::string& data_dir,
                                     OveredTitleManifest& out)
{
    out = {};
    const std::string tid = to_lower_ascii(target_id);
    if (!valid_title_id(tid)) return false;

    const std::string f1 = tid + ".manifest.json";
    const std::string f2 = "overed" + (tid.rfind("ac", 0) == 0 ? tid.substr(2) : tid) + ".manifest.json";

    std::vector<fs::path> candidates;
    if (const char* env_file = std::getenv("OVERED_SIBLING_MANIFEST"); env_file && env_file[0]) {
        candidates.emplace_back(env_file);
    }
    if (const char* env_dir = std::getenv("OVERED_HUB_TITLES_DIR"); env_dir && env_dir[0]) {
        const fs::path ed(env_dir);
        candidates.push_back(ed / f1);
        candidates.push_back(ed / f2);
    }
    auto add_root = [&](const std::string& dir) {
        if (dir.empty()) return;
        const fs::path r(dir);
        candidates.push_back(r / "titles" / f1);
        candidates.push_back(r / "titles" / f2);
        candidates.push_back(r / f1);
        candidates.push_back(r / f2);
        /* Also check sibling installation directories (e.g. ../OveredVD or ../../OveredVD from work/build_host) */
        const std::string sib_name = (tid == "acvd") ? "OveredVD" : (tid == "acv" ? "OveredV" : "");
        if (!sib_name.empty()) {
            fs::path cur = r;
            for (int up = 0; up < 3; ++up) {
                const fs::path parent = cur.parent_path();
                if (parent.empty() || parent == cur) break;
                candidates.push_back(parent / sib_name / f1);
                candidates.push_back(parent / sib_name / f2);
                cur = parent;
            }
        }
    };
    add_root(exe_dir);
    add_root(data_dir);

    for (const auto& c : candidates) {
        if (try_load_manifest_file(c, tid, out)) return true;
    }
    return false;
}

bool launch_sibling_title_manifest(const OveredTitleManifest& manifest, std::string* err)
{
    if (!manifest.available || manifest.executable_path.empty()) {
        if (err) *err = "Sibling title manifest is not available";
        return false;
    }
    const fs::path exe_p(manifest.executable_path);
    if (!is_safe_executable_file(exe_p)) {
        if (err) *err = "Sibling executable missing or not executable: " + manifest.executable_path;
        return false;
    }

#ifdef _WIN32
    const std::wstring wexe = utf8_to_wide_local(manifest.executable_path);
    std::wstring cmd = quote_win32_arg(wexe);
    for (const auto& a : manifest.args) {
        cmd += L" ";
        cmd += quote_win32_arg(utf8_to_wide_local(a));
    }
    const std::wstring wdir = manifest.working_dir.empty() ? std::wstring() : utf8_to_wide_local(manifest.working_dir);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');
    if (!CreateProcessW(wexe.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE,
                        CREATE_NEW_PROCESS_GROUP, nullptr,
                        wdir.empty() ? nullptr : wdir.c_str(), &si, &pi)) {
        if (err) *err = "CreateProcessW failed launching " + manifest.executable_path;
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    const pid_t pid = fork();
    if (pid < 0) {
        if (err) *err = std::string("fork() failed: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        setsid();
        if (!manifest.working_dir.empty()) {
            (void)chdir(manifest.working_dir.c_str());
        }
        /* Clear ACV-specific runtime overrides before spawning sibling title */
        unsetenv("ACV_SKIP_MENU");
        unsetenv("ACV_INTERNAL_REEXEC");
        unsetenv("PS3_SAVEDATA_ROOT");
        unsetenv("PS3_VFS_ROOT");
        unsetenv("PS3_HDD0_GAME");
        unsetenv("PS3_HDD1_ROOT");
        unsetenv("PS3_GAMEDATA_ROOT");
        std::vector<std::string> argv_store;
        argv_store.push_back(manifest.executable_path);
        for (const auto& a : manifest.args) argv_store.push_back(a);
        std::vector<char*> argv_ptrs;
        argv_ptrs.reserve(argv_store.size() + 1);
        for (auto& s : argv_store) argv_ptrs.push_back(s.data());
        argv_ptrs.push_back(nullptr);
        execv(manifest.executable_path.c_str(), argv_ptrs.data());
        _exit(127);
    }
    return true;
#endif
}

} // namespace acv
