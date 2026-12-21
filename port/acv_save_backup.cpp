#include "acv_save_backup.h"
#include "acv_save_tools_internal.h"
#include <map>
#include <sstream>
namespace acv {
namespace {
using namespace save_detail;
constexpr uint64_t file_limit = 16ull * 1024 * 1024, total_limit = 512ull * 1024 * 1024;
struct Entry {
    std::string name;
    Bytes data;
    uint32_t local = 0;
};
struct Archive {
    BackupManifest manifest;
    std::vector<Entry> entries;
};
bool excluded(const std::string &path) {
    size_t off = 0;
    while (off < path.size()) {
        size_t end = path.find('/', off);
        if (end == std::string::npos)
            end = path.size();
        std::string p = lower(path.substr(off, end - off));
        if (p == "world_backups" || p.ends_with(".tmp") || p.find(".tmp.") != std::string::npos ||
            p.ends_with(".bak") || p.find(".bak.") != std::string::npos || p.ends_with(".ini") ||
            p == "credentials" || p == "credentials.json" || p == ".aws" || p == ".ssh" ||
            p == ".git" || p == ".codex" || p == ".agents")
            return true;
        off = end + 1;
    }
    return false;
}
struct PathNames {
    std::set<std::string> keys;
    std::map<std::string, std::string> spellings;
};
void add_name(PathNames &seen, const std::string &name) {
    auto &names = seen.keys;
    require(safe_path(name), "Unsafe archive path: " + name);
    std::string key = lower(name);
    for (size_t end = 0;;) {
        end = name.find('/', end);
        auto prefix = name.substr(0, end);
        auto [it, inserted] = seen.spellings.emplace(lower(prefix), prefix);
        require(inserted || it->second == prefix, "Case-colliding directory component");
        if (end == std::string::npos)
            break;
        ++end;
    }
    require(names.insert(key).second, "Duplicate or case-colliding archive path");
    size_t slash = 0;
    while ((slash = key.find('/', slash)) != std::string::npos) {
        require(!names.contains(key.substr(0, slash)), "File/directory collision");
        ++slash;
    }
    auto next = names.upper_bound(key);
    require(next == names.end() || !next->starts_with(key + "/"), "File/directory collision");
}
std::string quote(const std::string &s) {
    std::string r = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            r += '\\';
            r += char(c);
        } else if (c < 32 || c >= 127) {
            r += "\\u00";
            r += hex[c >> 4];
            r += hex[c & 15];
        } else
            r += char(c);
    }
    return r + '"';
}
std::string effective_world_title(const std::string &raw) {
    return lower(raw) == "acvd" ? std::string("acvd") : std::string("acv");
}
std::string manifest_json(const BackupManifest &m) {
    std::string s = "{\"schema_version\":1,\"profile_name\":" + quote(m.profile_name) +
                    ",\"is_world\":" + (m.is_world ? "true" : "false") +
                    ",\"world_account\":" + quote(m.world_account) +
                    ",\"world_host\":" + quote(m.world_host);
    if (!m.world_title.empty())
        s += ",\"world_title\":" + quote(m.world_title);
    s += ",\"files\":[";
    bool first = true;
    for (const auto &f : m.files) {
        if (!first)
            s += ',';
        first = false;
        s += "{\"path\":" + quote(f.path) + ",\"size\":" + std::to_string(f.size) +
             ",\"sha256\":" + quote(f.sha256) + "}";
    }
    return s + "]}";
}
// Deliberately narrow JSON schema; rejects duplicate/unknown fields and
// excessive nesting.
class Json {
    const std::string &s;
    size_t p = 0;

  public:
    explicit Json(const std::string &v) : s(v) {}
    void ws() {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n'))
            ++p;
    }
    bool take(char c) {
        ws();
        if (p < s.size() && s[p] == c) {
            ++p;
            return true;
        }
        return false;
    }
    void need(char c) { require(take(c), "Malformed manifest JSON"); }
    std::string str() {
        need('"');
        std::string r;
        while (p < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[p++]);
            if (c == '"')
                return r;
            require(c >= 32 && c < 127, "Manifest must use escaped ASCII strings");
            if (c == '\\') {
                require(p < s.size(), "Truncated escape");
                c = static_cast<unsigned char>(s[p++]);
                if (c == 'u') {
                    require(s.size() - p >= 4 && s[p] == '0' && s[p + 1] == '0',
                            "Unsupported JSON escape");
                    p += 2;
                    unsigned v = 0;
                    for (int i = 0; i < 2; ++i) {
                        char h = s[p++];
                        unsigned n = (h >= '0' && h <= '9')   ? unsigned(h - '0')
                                     : (h >= 'a' && h <= 'f') ? unsigned(h - 'a' + 10)
                                     : (h >= 'A' && h <= 'F') ? unsigned(h - 'A' + 10)
                                                              : 16u;
                        require(n < 16, "Bad hex escape");
                        v = v * 16 + n;
                    }
                    c = uint8_t(v);
                } else if (c == 'n')
                    c = '\n';
                else if (c == 'r')
                    c = '\r';
                else if (c == 't')
                    c = '\t';
                else if (c == 'b')
                    c = '\b';
                else if (c == 'f')
                    c = '\f';
                else
                    require(c == '"' || c == '\\' || c == '/', "Bad JSON escape");
            }
            r += char(c);
            require(r.size() <= 4096, "Manifest string too long");
        }
        throw std::runtime_error("Unterminated JSON string");
    }
    uint64_t num() {
        ws();
        size_t start = p;
        uint64_t v = 0;
        while (p < s.size() && s[p] >= '0' && s[p] <= '9') {
            unsigned d = unsigned(s[p++] - '0');
            require(v <= (std::numeric_limits<uint64_t>::max() - d) / 10, "JSON number overflow");
            v = v * 10 + d;
        }
        require(p > start && (p - start == 1 || s[start] != '0'), "Invalid JSON number");
        return v;
    }
    bool boolean() {
        ws();
        if (s.compare(p, 4, "true") == 0) {
            p += 4;
            return true;
        }
        require(s.compare(p, 5, "false") == 0, "Bad JSON boolean");
        p += 5;
        return false;
    }
    BackupFile file() {
        BackupFile f;
        std::set<std::string> seen;
        need('{');
        do {
            auto key = str();
            require(seen.insert(key).second, "Duplicate manifest field");
            need(':');
            if (key == "path")
                f.path = str();
            else if (key == "size")
                f.size = num();
            else if (key == "sha256")
                f.sha256 = str();
            else
                require(false, "Unknown file field");
        } while (take(','));
        need('}');
        require(seen.size() == 3, "Missing file fields");
        return f;
    }
    BackupManifest parse() {
        BackupManifest m;
        std::set<std::string> seen;
        need('{');
        do {
            auto key = str();
            require(seen.insert(key).second, "Duplicate manifest field");
            need(':');
            if (key == "schema_version")
                require(num() == 1, "Unsupported manifest schema");
            else if (key == "profile_name")
                m.profile_name = str();
            else if (key == "is_world")
                m.is_world = boolean();
            else if (key == "world_account")
                m.world_account = str();
            else if (key == "world_host")
                m.world_host = str();
            else if (key == "world_title") {
                m.world_title = lower(str());
                require(m.world_title.empty() || m.world_title == "acv" || m.world_title == "acvd",
                        "Invalid world_title");
            } else if (key == "files") {
                need('[');
                if (!take(']')) {
                    do {
                        require(m.files.size() < 4096, "Too many files");
                        m.files.push_back(file());
                    } while (take(','));
                    need(']');
                }
            } else
                require(false, "Unknown manifest field");
        } while (take(','));
        need('}');
        ws();
        const size_t want_fields = seen.contains("world_title") ? 7u : 6u;
        require(p == s.size() && seen.size() == want_fields, "Incomplete manifest");
        require(safe_path(m.profile_name) && m.profile_name.find('/') == std::string::npos,
                "Invalid profile name");
        return m;
    }
};
struct MarkerFields {
    std::string account, host, title;
};
MarkerFields marker_fields(const Bytes &data) {
    require(data.size() <= 4096, "WORLD marker too large");
    std::string s(data.begin(), data.end()), account, host, title;
    require(s.find('\0') == std::string::npos, "Invalid WORLD marker");
    std::istringstream input(s);
    std::string line;
    std::set<std::string> seen;
    auto trim = [](std::string v) {
        size_t a = v.find_first_not_of(" \t\r"), b = v.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
    };
    while (std::getline(input, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        auto key = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (key != "world_account" && key != "world_host" && key != "world_title")
            continue;
        require(seen.insert(key).second, "Duplicate WORLD marker binding");
        require(v.size() <= 253, "WORLD binding too long");
        if (key == "world_title") {
            title = lower(v);
            require(title == "acv" || title == "acvd", "Invalid WORLD title");
            continue;
        }
        for (unsigned char c : v)
            require((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_' ||
                        (key == "world_host" && (c == '.' || c == ':' || c == '[' || c == ']')),
                    "Invalid WORLD binding");
        if (key == "world_account")
            account = v;
        else
            host = lower(v);
    }
    return {account, host, title};
}
void check_world(Archive &a) {
    const Entry *marker = nullptr;
    for (const auto &e : a.entries)
        if (lower(e.name) == "savedata/world_synced.marker") {
            require(e.name == "savedata/world_synced.marker", "Noncanonical WORLD marker name");
            marker = &e;
        }
    require(a.manifest.is_world == (marker != nullptr), "WORLD manifest/marker mismatch");
    if (marker) {
        auto mf = marker_fields(marker->data);
        require(mf.account == a.manifest.world_account && mf.host == a.manifest.world_host &&
                    effective_world_title(mf.title) == effective_world_title(a.manifest.world_title),
                "WORLD binding mismatch");
    } else
        require(a.manifest.world_account.empty() && a.manifest.world_host.empty() &&
                    a.manifest.world_title.empty(),
                "INDEP archive has WORLD binding");
}
Bytes make_zip(std::vector<Entry> &entries) {
    Bytes b;
    for (auto &e : entries) {
        e.local = static_cast<uint32_t>(b.size());
        append_le(b, 0x04034b50, 4);
        append_le(b, 20, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0x21, 2);
        append_le(b, crc32(e.data), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.name.size(), 2);
        append_le(b, 0, 2);
        b.insert(b.end(), e.name.begin(), e.name.end());
        b.insert(b.end(), e.data.begin(), e.data.end());
    }
    size_t cd = b.size();
    for (const auto &e : entries) {
        append_le(b, 0x02014b50, 4);
        append_le(b, 0x0314, 2);
        append_le(b, 20, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0x21, 2);
        append_le(b, crc32(e.data), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.data.size(), 4);
        append_le(b, e.name.size(), 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, 0, 2);
        append_le(b, uint32_t(0100600) << 16, 4);
        append_le(b, e.local, 4);
        b.insert(b.end(), e.name.begin(), e.name.end());
    }
    size_t cd_size = b.size() - cd;
    append_le(b, 0x06054b50, 4);
    append_le(b, 0, 2);
    append_le(b, 0, 2);
    append_le(b, entries.size(), 2);
    append_le(b, entries.size(), 2);
    append_le(b, cd_size, 4);
    append_le(b, cd, 4);
    append_le(b, 0, 2);
    return b;
}
Archive inspect(const fs::path &path) {
    Bytes b = read_file(path, total_limit + 4 * 1024 * 1024);
    require(b.size() >= 22, "Truncated ZIP");
    size_t end = b.size() - 22; // v1 deliberately rejects ZIP comments/extras/data descriptors.
    auto u16 = [&](size_t p) { return le16(b.data() + p); };
    auto u32 = [&](size_t p) { return le32(b.data() + p); };
    require(u32(end) == 0x06054b50 && u16(end + 4) == 0 && u16(end + 6) == 0 &&
                u16(end + 20) == 0 && u16(end + 8) == u16(end + 10),
            "Invalid ZIP end record");
    size_t count = u16(end + 10), cd = u32(end + 16), length = u32(end + 12);
    require(count >= 1 && count <= 4097 && cd <= end && length == end - cd,
            "Invalid central directory bounds");
    Archive a;
    PathNames names;
    std::vector<std::pair<size_t, size_t>> ranges;
    size_t p = cd;
    uint64_t total = 0;
    bool got_manifest = false;
    for (size_t i = 0; i < count; ++i) {
        require(p <= end && end - p >= 46 && u32(p) == 0x02014b50, "Truncated central header");
        size_t n = u16(p + 28);
        uint32_t attr = u32(p + 38), mode = attr >> 16;
        require(u16(p + 6) <= 20 && u16(p + 8) == 0 && u16(p + 10) == 0 && u16(p + 30) == 0 &&
                    u16(p + 32) == 0 && u16(p + 34) == 0,
                "Unsupported ZIP feature (STORE only)");
        require(!(attr & 0x410) && (!(mode & 0170000) || (mode & 0170000) == 0100000) &&
                    !(mode & 07000),
                "ZIP symlink or special mode");
        require(n && n <= 240 && n <= end - p - 46, "Invalid entry name length");
        std::string name(reinterpret_cast<const char *>(b.data() + p + 46), n);
        add_name(names, name);
        require(name == "manifest.json" ||
                    (name.starts_with("savedata/") && !excluded(name.substr(9))),
                "Unexpected or excluded archive entry");
        uint32_t size = u32(p + 24);
        size_t local = u32(p + 42);
        require(u32(p + 20) == size && size <= file_limit && size <= total_limit - total,
                "ZIP size limit");
        total += size;
        require(local <= cd && cd - local >= 30 && u32(local) == 0x04034b50,
                "Invalid local header range");
        require(u16(local + 4) == u16(p + 6) && u16(local + 6) == u16(p + 8) &&
                    u16(local + 8) == 0 && u16(local + 10) == u16(p + 12) &&
                    u16(local + 12) == u16(p + 14) && u32(local + 14) == u32(p + 16) &&
                    u32(local + 18) == size && u32(local + 22) == size && u16(local + 26) == n &&
                    u16(local + 28) == 0,
                "Local/central mismatch");
        require(n <= cd - local - 30, "Local name out of bounds");
        size_t data = local + 30 + n;
        require(size <= cd - data && std::memcmp(b.data() + local + 30, name.data(), n) == 0,
                "Local data/name mismatch");
        ranges.emplace_back(local, data + size);
        std::span<const uint8_t> contents(b.data() + data, size);
        require(crc32(contents) == u32(p + 16), "ZIP CRC32 mismatch");
        if (name == "manifest.json") {
            require(!got_manifest && size <= 2 * 1024 * 1024, "Invalid manifest size");
            got_manifest = true;
            std::string json(contents.begin(), contents.end());
            a.manifest = Json(json).parse();
        } else
            a.entries.push_back({name, Bytes(contents.begin(), contents.end()), 0});
        p += 46 + n;
    }
    require(p == end && got_manifest, "Invalid central directory or missing manifest");
    std::sort(ranges.begin(), ranges.end());
    size_t cursor = 0;
    for (auto [first, last] : ranges) {
        require(first == cursor, "Overlapping or unindexed ZIP data");
        cursor = last;
    }
    require(cursor == cd, "Unindexed ZIP data");
    require(a.entries.size() == a.manifest.files.size(), "Manifest file count mismatch");
    std::map<std::string, const Entry *> files;
    for (const auto &e : a.entries)
        files[e.name.substr(9)] = &e;
    PathNames manifest_names;
    for (const auto &f : a.manifest.files) {
        add_name(manifest_names, f.path);
        auto it = files.find(f.path);
        require(it != files.end() && f.size == it->second->data.size(),
                "Manifest path/size mismatch");
        require(f.sha256 == sha256(it->second->data), "Manifest SHA-256 mismatch");
    }
    check_world(a);
    return a;
}
struct RemoveDir {
    fs::path p;
    ~RemoveDir() {
        if (!p.empty()) {
            std::error_code ec;
            fs::remove_all(p, ec);
        }
    }
};
} // namespace
bool export_save_profile_zip(const fs::path &profile, const fs::path &zip,
                             const BackupOptions &opts, BackupSummary *summary, std::string *err) {
    return save_detail::attempt(err, [&] {
        check_ancestors(profile);
        Archive a;
        BackupSummary s;
        a.manifest.profile_name =
            opts.profile_name.empty() ? profile.filename().string() : opts.profile_name;
        require(safe_path(a.manifest.profile_name) &&
                    a.manifest.profile_name.find('/') == std::string::npos,
                "Invalid profile name");
        PathNames names;
        bool legacy_world = false;
        for (fs::recursive_directory_iterator it(profile), end; it != end; ++it) {
            std::string rel = it->path().lexically_relative(profile).generic_string();
            auto st = it->symlink_status();
            if (excluded(rel)) {
                if (lower(rel) == "world_backups")
                    legacy_world = true;
                if (fs::is_directory(st))
                    it.disable_recursion_pending();
                ++s.excluded_count;
                continue;
            }
            require(!fs::is_symlink(st), "Symlinks cannot be backed up");
            if (fs::is_directory(st)) {
                require(safe_path("savedata/" + rel), "Unsafe source directory");
                continue;
            }
            require(fs::is_regular_file(st), "Special file cannot be backed up");
            require(fs::absolute(it->path()).lexically_normal() !=
                        fs::absolute(zip).lexically_normal(),
                    "Output ZIP is inside source profile");
            add_name(names, "savedata/" + rel);
            require(a.entries.size() < 4096, "Too many save files");
            auto data = read_file(it->path(), file_limit);
            require(data.size() <= total_limit - s.total_bytes, "Save profile exceeds total limit");
            s.total_bytes += data.size();
            if (rel == "world_synced.marker") {
                a.manifest.is_world = true;
                auto fields = marker_fields(data);
                a.manifest.world_account = fields.account;
                a.manifest.world_host = fields.host;
                a.manifest.world_title = fields.title;
            }
            a.entries.push_back({"savedata/" + rel, std::move(data), 0});
        }
        if (legacy_world && !a.manifest.is_world) {
            require(a.entries.size() < 4096, "Too many files");
            a.manifest.is_world = true;
            std::string marker = "world_synced=1\n";
            require(marker.size() <= total_limit - s.total_bytes,
                    "Save profile exceeds total limit");
            a.entries.push_back(
                {"savedata/world_synced.marker", Bytes(marker.begin(), marker.end()), 0});
            s.total_bytes += marker.size();
        }
        std::sort(a.entries.begin(), a.entries.end(),
                  [](const Entry &x, const Entry &y) { return x.name < y.name; });
        for (const auto &e : a.entries)
            a.manifest.files.push_back({e.name.substr(9), e.data.size(), sha256(e.data)});
        check_world(a);
        s.file_count = static_cast<uint32_t>(a.entries.size());
        auto json = manifest_json(a.manifest);
        require(json.size() <= total_limit - s.total_bytes, "Archive total exceeds limit");
        a.entries.insert(a.entries.begin(),
                         Entry{"manifest.json", Bytes(json.begin(), json.end()), 0});
        auto bytes = make_zip(a.entries);
        atomic_write(zip, bytes);
        if (summary)
            *summary = s;
    });
}
bool inspect_save_backup_zip(const fs::path &path, BackupManifest *manifest, std::string *err) {
    return save_detail::attempt(err, [&] {
        auto a = inspect(path);
        if (manifest)
            *manifest = std::move(a.manifest);
    });
}
bool import_save_backup_zip(const fs::path &zip, const fs::path &root, const std::string &name,
                            bool replace, fs::path *out, BackupManifest *manifest,
                            std::string *err) {
    return save_detail::attempt(err, [&] {
        require(safe_path(name) && name.find('/') == std::string::npos &&
                    lower(name) != ".acv-profile-operation.lock",
                "Invalid target profile name");
        // Same complete validator as inspect_save_backup_zip, retaining that exact
        // snapshot.
        auto a = inspect(zip);
        for (const auto &e : a.entries)
            if (lower(fs::path(e.name).filename().string()) == "gprog.dat")
                require_valid_backup_gprog(e.data);
        check_ancestors(root);
        fs::path lock = root / ".acv-profile-operation.lock";
        require(fs::create_directory(lock), "Another profile operation is running");
        RemoveDir lock_guard{lock};
        fs::path target = root / name;
        auto st = fs::symlink_status(target);
        bool exists = fs::exists(st);
        require(!exists || (replace && fs::is_directory(st) && !fs::is_symlink(st)),
                "Target exists or is unsafe");
        if (exists) {
            check_ancestors(target);
            auto marker = target / "world_synced.marker";
            auto ms = fs::symlink_status(marker);
            bool old_world = fs::exists(ms) || fs::exists(target / "world_backups");
            require(!old_world || a.manifest.is_world, "Cannot replace WORLD with INDEP");
            if (fs::exists(ms)) {
                auto mf = marker_fields(read_file(marker, 4096));
                require(lower(mf.account) == lower(a.manifest.world_account) &&
                            lower(mf.host) == lower(a.manifest.world_host),
                        "Conflicting WORLD account/host");
                require(effective_world_title(mf.title) ==
                            effective_world_title(a.manifest.world_title),
                        "Conflicting WORLD title");
            } else if (old_world) {
                require(effective_world_title(a.manifest.world_title) == "acv",
                        "Conflicting WORLD title");
            }
        }
        fs::path stage = root / (name + ".tmp." + unique_suffix());
        require(fs::create_directory(stage), "Cannot exclusively create staging directory");
        RemoveDir stage_guard{stage};
        {
            std::error_code perm_ec;
            fs::permissions(stage, fs::perms::owner_all, fs::perm_options::replace, perm_ec);
        }
        for (const auto &e : a.entries) {
            fs::path file = stage / fs::path(e.name.substr(9));
            fs::create_directories(file.parent_path());
            check_ancestors(file.parent_path());
            write_exclusive(file, e.data);
        }
        fs::path bak;
        if (exists) {
            bak = root / (name + ".bak." + unique_suffix());
            require(!fs::exists(fs::symlink_status(bak)), "Backup name collision");
            fs::rename(target, bak);
        }
        try {
            require(!fs::exists(fs::symlink_status(target)), "Target appeared during import");
            fs::rename(stage, target);
            stage_guard.p.clear();
        } catch (...) {
            if (!bak.empty()) {
                std::error_code ec;
                fs::rename(bak, target, ec);
                if (ec)
                    throw std::runtime_error("Publish and rollback failed; original retained at " +
                                             bak.string());
            }
            throw;
        }
        if (out)
            *out = target;
        if (manifest)
            *manifest = std::move(a.manifest);
    });
}
} // namespace acv
