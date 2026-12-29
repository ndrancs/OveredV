#include "acv_updater.h"
#include "acv_update_archive.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}
constexpr const char* release_url =
    "https://github.com/shameless-vibecoder/OveredV/releases/tag/v0.1.10-alpha";
std::string release_json(std::string_view tag = "v0.1.10-alpha") {
    return "{\"tag_name\":\"" + std::string(tag) + "\",\"html_url\":\"" + release_url + "\"}";
}
void version_tests() {
    const std::vector<std::string> ordered = {
        "v0.1.8-alpha", "v0.1.9-alpha", "v0.1.10-alpha", "v0.2.0", "v1.0.0"};
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        for (std::size_t j = 0; j < ordered.size(); ++j) {
            require(acv::updater_compare_versions(ordered[i], ordered[j]) ==
                        (i < j ? -1 : (i > j ? 1 : 0)), "numeric release ordering");
        }
    }
    const std::vector<std::string> semver = {
        "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
        "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0"};
    for (std::size_t i = 1; i < semver.size(); ++i) {
        require(acv::updater_compare_versions(semver[i - 1], semver[i]) == -1,
                "SemVer prerelease precedence");
        require(acv::updater_compare_versions(semver[i], semver[i - 1]) == 1,
                "SemVer reverse precedence");
    }
    const std::array<std::array<const char*, 2>, 6> equivalents{{
        {{"v1.0.0", "1.0.0"}}, {{"1.0.0+build.1", "1.0.0+build.2"}},
        {{"1.0.0-alpha+foo", "v1.0.0-alpha+bar"}}, {{"0.0.0", "v0.0.0"}},
        {{"1.0.0+001", "1.0.0"}}, {{"", ""}}
    }};
    for (const auto& pair : equivalents)
        require(acv::updater_compare_versions(pair[0], pair[1]) == 0, "equivalent versions");
    require(acv::updater_compare_versions("1.0.0-9", "1.0.0-a") == -1,
            "numeric identifier before alphabetic");
    require(acv::updater_compare_versions("1.0.0-A", "1.0.0-a") == -1,
            "case sensitive prerelease");
    require(acv::updater_compare_versions("999999999999999999999999.0.0", "2.0.0") == 1,
            "unbounded core numbers");
    require(acv::updater_compare_versions("1.0.0-99999999999999999999", "1.0.0-100000000000000000000") == -1,
            "unbounded prerelease numbers");
    const std::vector<std::string> invalid = {
        "", "v", "1", "1.0", "1.0.0.0", "V1.0.0", "01.0.0", "1.00.0", "1.0.01",
        "1.0.-1", "1.0.0-", "1.0.0+", "1.0.0-alpha..1", "1.0.0-01", "1.0.0+foo..bar",
        " 1.0.0", "1.0.0\n", "1.0.0-alpha_beta", "1.0.0+foo+bar",
        std::string("1.0.0\0evil", 10)};
    for (const auto& value : invalid) {
        require(acv::updater_compare_versions(value, "0.0.0") == -1, "invalid below valid");
        require(acv::updater_compare_versions("0.0.0", value) == 1, "valid above invalid");
        require(acv::updater_compare_versions(value, value) == 0, "invalid reflexivity");
    }
    require(acv::updater_compare_versions("garbage-a", "garbage-b") == -1,
            "deterministic invalid ordering");
}
void json_tests() {
    std::string tag, url;
    require(acv::updater_parse_github_release_json(release_json(), tag, url), "basic JSON");
    require(tag == "v0.1.10-alpha" && url == release_url, "extracted fields");
    const std::string escaped = R"({"tag_name":"v0.1.10-\"\\\/\b\f\n\r\t\u0041\u00e9\uD83D\uDE00","html_url":"https:\/\/github.com\/shameless-vibecoder\/OveredV\/releases\/tag\/v0.1.10\u002dalpha","other":[null,true,false,-1.25e+2,{"a":0}]})";
    require(acv::updater_parse_github_release_json(escaped, tag, url), "JSON escapes and nested values");
    require(tag == "v0.1.10-\"\\/\b\f\n\r\tA\xc3\xa9\xf0\x9f\x98\x80", "all escapes decoded");
    require(url == release_url, "escaped allowlisted URL");
    require(acv::updater_parse_github_release_json(
        " \r\n{\"html_url\":\"" + std::string(release_url) +
        "\",\"tag_name\":\"v1.0.0-\xc3\xa9\"}\t", tag, url), "UTF-8 and whitespace");
    const std::vector<std::string> bad_urls = {
        "https://example.com/", "http://github.com/shameless-vibecoder/OveredV/",
        "https://github.com.evil/shameless-vibecoder/OveredV/",
        "https://github.com@evil/shameless-vibecoder/OveredV/",
        "https://github.com/shameless-vibecoder/OveredV-evil/",
        "https://github.com/shameless-vibecoder/overedv/",
        "https://github.com/shameless-vibecoder/OveredV",
        "https://github.com/shameless-vibecoder/OveredV/;evil",
        "https://github.com/shameless-vibecoder/OveredV/\\u0000evil",
        "https://github.com/shameless-vibecoder/OveredV/\\n",
        "file:///tmp/evil"};
    std::vector<std::string> invalid = {
        "", "null", "[]", "{}", R"({"tag_name":"v1.0.0"})",
        "{\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":null,\"html_url\":\"" + std::string(release_url) + "\"}",
        release_json() + "garbage", release_json() + "{}", release_json().substr(0, 20),
        R"({"tag_name":"\x41"})", R"({"tag_name":"\uD800"})",
        R"({"tag_name":"\uDC00"})", R"({"tag_name":"\uD800\u0041"})",
        R"({"tag_name":"\u12"})", R"({"tag_name":"\uZZZZ"})",
        "{\"tag_name\":\"line\nbreak\"}",
        "{\"tag_name\":\"" + std::string("\xc0\xaf", 2) + "\"}",
        "{\"tag_name\":\"" + std::string("\xed\xa0\x80", 3) + "\"}",
        "{\"tag_name\":\"" + std::string("\xf4\x90\x80\x80", 4) + "\"}",
        "{\"tag_name\":\"" + std::string("\xe2", 1) + "\"}",
        "{\"tag_name\":\"\",\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":\"v1\",\"tag_name\":\"v2\",\"html_url\":\"" + std::string(release_url) + "\"}",
        "{\"tag_name\":\"v1\",\"html_url\":\"" + std::string(release_url) + "\",\"html_url\":\"evil\"}",
        "{\"nested\":" + release_json() + "}",
        "{\"tag_name\":\"v1\",\"html_url\":false}",
        "{\"tag_name\":\"v1\",\"html_url\":\"" + std::string(release_url) + "\",}",
        std::string(128U * 1024U + 1U, ' ')
    };
    for (const auto& bad : bad_urls)
        invalid.push_back("{\"tag_name\":\"v1.0.0\",\"html_url\":\"" + bad + "\"}");
    for (const char* bad_value : {"01", "-", "1.", "1e", "1e+", "tru", "[1,]", "{\"x\":1,}"}) {
        std::string document = release_json();
        document.pop_back();
        invalid.push_back(document + ",\"unknown\":" + bad_value + "}");
    }
    std::string deep = release_json();
    deep.pop_back();
    invalid.push_back(deep + ",\"deep\":" + std::string(70, '[') + "0" + std::string(70, ']') + "}");
    const auto good = release_json();
    for (std::size_t i = 0; i < good.size(); ++i) invalid.push_back(good.substr(0, i));
    for (const auto& document : invalid) {
        tag = "stale"; url = "stale";
        require(!acv::updater_parse_github_release_json(document, tag, url), "reject invalid JSON or URL");
        require(tag.empty() && url.empty(), "clear outputs on failure");
    }
    require(!acv::updater_parse_github_release_json(good, tag, tag), "reject aliased outputs");
    // Input may alias an output: parsing must finish before clearing outputs.
    tag = good;
    require(acv::updater_parse_github_release_json(tag, tag, url), "input/output aliasing");
}
void phase2_tests() {
    using namespace acv;
    auto release = [](const std::string& tag, bool pre = false, bool draft = false) {
        std::string prefix = "https://github.com/shameless-vibecoder/OveredV/";
        std::string json = "{\"tag_name\":\"" + tag + "\",\"html_url\":\"" + prefix +
                           "releases/tag/" + tag + "\",\"prerelease\":" + (pre ? "true" : "false") +
                           ",\"draft\":" + (draft ? "true" : "false") + ",\"assets\":[";
        bool comma = false;
        for (auto name : {"OveredV-x86_64.AppImage", "OveredV-win64.zip", "SHA256SUMS.txt"}) {
            if (comma)
                json += ",";
            comma = true;
            json += "{\"name\":\"" + std::string(name) + "\",\"browser_download_url\":\"" + prefix +
                    "releases/download/" + tag + "/" + name + "\"}";
        }
        return json + "]}";
    };
    ReleaseAssetInfo out;
    const auto list = "[" + release("v0.2.7-beta", true) + "," + release("v0.2.6") + "," +
                      release("v9.0.0", false, true) + "]";
    require(updater_select_best_release_json(list, "v0.2.6-beta", out) && out.tag == "v0.2.7-beta",
            "beta sees newest beta");
    require(out.linux_appimage_url.ends_with("/v0.2.7-beta/OveredV-x86_64.AppImage") &&
                out.win64_zip_url.ends_with("/OveredV-win64.zip") &&
                out.sha256sums_url.ends_with("/SHA256SUMS.txt"),
            "exact asset extraction");
    require(updater_select_best_release_json(list, "v0.2.5", out) && out.tag == "v0.2.6",
            "stable ignores beta and draft");
    require(!updater_select_best_release_json(list, "v1.0.0", out) && out.tag.empty(),
            "no downgrade");
    require(!updater_select_best_release_json(release("v0.2.6"), "v0.2.6", out),
            "no equal release");
    require(updater_select_best_release_json(release("v0.2.6"), "v0.2.5", out),
            "single release supported");
    require(updater_select_best_release_json("[" + release("v0.2.6") + "," +
                                                 release("v0.2.7-beta", true) + "]",
                                             "v0.2.5-beta", out) &&
                out.tag == "v0.2.7-beta",
            "unordered release list");
    auto malicious = release("v0.2.7");
    auto at = malicious.find("releases/download/");
    malicious.replace(at, 18, "releases/download/evil/");
    require(!updater_select_best_release_json(malicious, "v0.2.6", out), "asset URL mismatch");
    require(!updater_select_best_release_json("[] trailing", "v0.2.6", out),
            "list rejects trailing JSON");
    require(!updater_select_best_release_json(list, "invalid", out), "invalid current refused");
    require(!updater_select_best_release_json(
                "[{\"tag_name\":\"v2.0.0\",\"html_url\":\"https://evil.com/\"}]", "v1.0.0", out),
            "release host check");
    const std::string empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const std::string abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    require(updater_sha256_bytes(nullptr, 0) == empty, "SHA256 empty");
    require(updater_sha256_bytes("abc", 3) == abc, "SHA256 abc");
    std::string multi = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    require(updater_sha256_bytes(multi.data(), multi.size()) ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
            "SHA256 multiblock");
    std::string million(1000000, 'a');
    require(updater_sha256_bytes(million.data(), million.size()) ==
                "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            "SHA256 million a");
    std::string hex;
    require(updater_parse_sha256sums(abc + "  OveredV-win64.zip\n", "OveredV-win64.zip", hex) &&
                hex == abc,
            "checksum text mode");
    std::string upper = abc;
    for (char& c : upper)
        if (c >= 'a' && c <= 'f')
            c = static_cast<char>(c - 'a' + 'A');
    require(updater_parse_sha256sums(upper + " *OveredV-win64.zip\r\n", "OveredV-win64.zip", hex) &&
                hex == abc,
            "binary CRLF uppercase checksum");
    for (auto name : {"../OveredV-win64.zip", "dir/OveredV-win64.zip", "OveredV-win64.zip.exe"})
        require(!updater_parse_sha256sums(abc + "  " + name + "\n", "OveredV-win64.zip", hex) &&
                    hex.empty(),
                "checksum exact filename");
    require(!updater_parse_sha256sums(abc + "  ../evil\n", "../evil", hex),
            "checksum traversal filename");
    require(!updater_parse_sha256sums(abc.substr(1) + "  OveredV-win64.zip\n", "OveredV-win64.zip",
                                      hex),
            "truncated checksum");
    require(
        !updater_parse_sha256sums(abc + "  OveredV-win64.zip\n" + empty + "  OveredV-win64.zip\n",
                                  "OveredV-win64.zip", hex),
        "conflicting checksum");
    require(!updater_parse_sha256sums("", "OveredV-win64.zip", hex), "missing checksum");
    for (auto host :
         {"github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com",
          "github-releases.githubusercontent.com"})
        require(updater_is_allowed_download_url("https://" + std::string(host) +
                                                "/x?sp=r&sig=abcdef%2F123"),
                "download host allowed");
    for (auto url : {"http://github.com/x", "https://evil.com/x", "https://github.com@evil.com/x",
                     "https://objects.githubusercontent.com.evil.com/x", "https://github.com:443/x",
                     "https://github.com/\\x"})
        require(!updater_is_allowed_download_url(url), "unsafe download URL rejected");
    for (auto path : {"OveredV.exe", "bin/OveredV-Host.exe", "scripts/overedv_builder.py",
                      "SDL2.dll", "port/a.cpp", "licenses/MIT"})
        require(updater_validate_zip_entry_path(path), "zip allowlist");
    for (auto path : {"../evil",
                      "C:\\evil",
                      "overedv_game.dll",
                      "overedv_game.so",
                      "gamedata/savedata/GPROG.DAT",
                      "portable.txt",
                      "rpcn_account.ini",
                      "acv_launcher.ini",
                      "shader_cache/x",
                      "bin/../evil",
                      "/OveredV.exe",
                      "bin//x",
                      "tools/x",
                      "work/x",
                      "bin/./x",
                      "bin/evil\\x",
                      "bin/NUL.txt",
                      "bin/.. /x",
                      "bin/portable.txt",
                      "bin/rpcn_account.ini",
                      "bin/x:stream"})
        require(!updater_validate_zip_entry_path(path), "zip unsafe entry rejected");
    require(!updater_validate_zip_entry_path(std::string("bin/a\0b", 7)), "zip NUL rejected");
#ifndef _WIN32
    namespace fs = std::filesystem;
    std::string pattern = (fs::temp_directory_path() / "acv-apply-XXXXXX").string();
    require(mkdtemp(pattern.data()) != nullptr, "create apply fixture");
    fs::path root(pattern), target = root / "OveredV.AppImage", stage = root / "stage.tmp";
    auto write = [](const fs::path& path, const std::string& data) {
        std::ofstream f(path, std::ios::binary);
        f << data;
        require(f.good(), "write fixture");
    };
    auto read = [](const fs::path& path) {
        std::ifstream f(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), {});
    };
    write(target, "old");
    write(stage, "abc");
    write(root / "overedv_game.so", "game");
    fs::create_directory(root / "gamedata");
    write(root / "gamedata/save", "save");
    uint64_t size = 999;
    require(updater_sha256_file(stage.string(), hex, &size) && hex == abc && size == 3,
            "SHA256 file");
    std::string error;
    require(updater_apply_linux_appimage_staged(stage.string(), target.string(), abc, &error),
            "atomic AppImage swap");
    require(read(target) == "abc" && !fs::exists(stage), "swapped contents");
    require(fs::exists(root / "OveredV.AppImage.old") && read(root / "OveredV.AppImage.old") == "old",
            "preserved .old rollback backup");
    {
        auto bad_net = net_self_test_overedlink("bad host;rm -rf /");
        require(!bad_net.ok && !bad_net.summary.empty(), "net self-test rejects invalid host");
        auto bad_colon = net_self_test_overedlink("v.overed.link:443");
        require(!bad_colon.ok && !bad_colon.summary.empty(), "net self-test rejects colon in host");
    }
    require((fs::status(target).permissions() & fs::perms::mask) == fs::perms(0755),
            "AppImage executable mode");
    require(read(root / "overedv_game.so") == "game" && read(root / "gamedata/save") == "save",
            "user data untouched");
    write(stage, "bad");
    require(!updater_apply_linux_appimage_staged(stage.string(), target.string(), abc, &error) &&
                !fs::exists(stage) && read(target) == "abc",
            "bad hash cleanup preserves target");
    fs::create_symlink(target, root / "link");
    write(stage, "new");
    auto newhash = updater_sha256_bytes("new", 3);
    require(updater_apply_linux_appimage_staged(stage.string(), (root / "link").string(), newhash,
                                                &error) &&
                fs::is_symlink(root / "link") && read(target) == "new",
            "resolve AppImage symlink");
    fs::permissions(target, fs::perms(0555));
    write(stage, "abc");
    require(!updater_apply_linux_appimage_staged(stage.string(), target.string(), abc, &error) &&
                read(target) == "new" && !fs::exists(stage),
            "read-only AppImage refused");
    fs::permissions(target, fs::perms(0755));
    write(stage, "abc");
    fs::permissions(root, fs::perms(0555));
    require(!updater_apply_linux_appimage_staged(stage.string(), target.string(), abc, &error) &&
                read(target) == "new",
            "readonly parent refused");
    fs::permissions(root, fs::perms(0755));
    fs::remove(stage);
    fs::create_symlink(root / "overedv_game.so", stage);
    require(!updater_apply_linux_appimage_staged(stage.string(), target.string(), abc, &error) &&
                read(root / "overedv_game.so") == "game",
            "symlink stage refused without touching referent");
    require(
        !updater_apply_linux_appimage_staged(target.string(), target.string(), newhash, &error) &&
            read(target) == "new",
        "target alias never deleted");
    for (const auto& vector : std::vector<std::pair<std::string, std::string>>{
             {"", empty},
             {"abc", abc},
             {multi, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"}}) {
        write(stage, vector.first);
        require(updater_sha256_file(stage.string(), hex, &size) && hex == vector.second &&
                    size == vector.first.size(),
                "file NIST golden vector");
    }
    fs::create_directory(root / "update_stage");
    auto zip = root / "update_stage/OveredV-win64.zip";
    auto pending = root / "update_stage/update.pending";
    write(zip, "abc");
    write(pending, "tag=v2.0.0-beta\nsha256=" + abc + "\nzip=OveredV-win64.zip\n");
    std::string pending_tag;
    require(updater_has_pending_windows_update(root.string(), &pending_tag) &&
                pending_tag == "v2.0.0-beta",
            "validated pending update");
    require(!updater_apply_pending_windows_update(root.string(), &error) && !error.empty(),
            "extractor hook fails closed");
    write(zip, "corrupt");
    require(!updater_has_pending_windows_update(root.string(), &pending_tag) && pending_tag.empty(),
            "pending ZIP rehashed");
    write(zip, "abc");
    write(pending, "tag=v2.0.0-beta\nsha256=" + abc + "\nzip=../evil\n");
    require(!updater_has_pending_windows_update(root.string()),
            "pending filename traversal refused");
    write(stage, million);
    require(updater_sha256_file(stage.string(), hex, &size) && size == million.size() &&
                hex == updater_sha256_bytes(million.data(), million.size()),
            "streaming file hash");
    require(!updater_sha256_file((root / "missing").string(), hex, &size) && hex.empty() &&
                size == 0,
            "missing hash file clears output");

    // Transactional Windows ZIP apply, interrupted-apply self-heal, rollback, and
    // v0.6..v0.9 dual-title save/profile/world_backups preservation drill (Task #40).
    {
        auto build_store_zip = [](const std::vector<std::pair<std::string, std::string>>& entries) {
            std::vector<uint8_t> loc, cd;
            auto put16 = [](std::vector<uint8_t>& b, uint32_t v) {
                b.push_back(static_cast<uint8_t>(v & 0xFFu));
                b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
            };
            auto put32 = [&](std::vector<uint8_t>& b, uint32_t v) {
                put16(b, v & 0xFFFFu);
                put16(b, v >> 16);
            };
            for (const auto& [name, body] : entries) {
                const uint32_t off = static_cast<uint32_t>(loc.size());
                const uint32_t crc = acv::detail_zip::crc32_ieee(
                    reinterpret_cast<const uint8_t*>(body.data()), body.size());
                const uint32_t len = static_cast<uint32_t>(body.size());
                put32(loc, 0x04034b50u);
                put16(loc, 20); put16(loc, 0); put16(loc, 0); put16(loc, 0); put16(loc, 0);
                put32(loc, crc); put32(loc, len); put32(loc, len);
                put16(loc, static_cast<uint32_t>(name.size())); put16(loc, 0);
                loc.insert(loc.end(), name.begin(), name.end());
                loc.insert(loc.end(), body.begin(), body.end());

                put32(cd, 0x02014b50u);
                put16(cd, 0x0314u); put16(cd, 20); put16(cd, 0); put16(cd, 0);
                put16(cd, 0); put16(cd, 0);
                put32(cd, crc); put32(cd, len); put32(cd, len);
                put16(cd, static_cast<uint32_t>(name.size()));
                put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0);
                put32(cd, 0100644u << 16); put32(cd, off);
                cd.insert(cd.end(), name.begin(), name.end());
            }
            const uint32_t cd_off = static_cast<uint32_t>(loc.size());
            loc.insert(loc.end(), cd.begin(), cd.end());
            put32(loc, 0x06054b50u);
            put16(loc, 0); put16(loc, 0);
            put16(loc, static_cast<uint32_t>(entries.size()));
            put16(loc, static_cast<uint32_t>(entries.size()));
            put32(loc, static_cast<uint32_t>(cd.size()));
            put32(loc, cd_off);
            put16(loc, 0);
            return std::string(reinterpret_cast<const char*>(loc.data()), loc.size());
        };

        const fs::path win_dir = root / "win_portable";
        fs::create_directories(win_dir / "bin");
        fs::create_directories(win_dir / "port" / "titles" / "acvd");
        fs::create_directories(win_dir / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8");
        fs::create_directories(win_dir / "gamedata" / "profiles" / "v06_legacy" / "BLUS30516GAMEDAT0C8");
        fs::create_directories(win_dir / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8");
        fs::create_directories(win_dir / "world_backups" / "20261229");
        fs::create_directories(win_dir / "update_stage");

        write(win_dir / "OveredV.exe", "EXE_V0910");
        write(win_dir / "SDL2.dll", "SDL2_V0910");
        write(win_dir / "bin" / "OveredV-Host.exe", "HOST_V0910");
        write(win_dir / "port" / "titles" / "acvd" / "acvd_game_calls.h", "CALLS_V0910");
        write(win_dir / "overedv_game.dll", "USER_ACV_GAME_DLL");
        write(win_dir / "acvd" / "overedvd_game.dll", "USER_ACVD_GAME_DLL");
        write(win_dir / "acv_launcher.ini", "fps_cap=90\nacv_import_profile=v06_legacy\n");
        write(win_dir / "rpcn_account.ini", "online_id=RavenOne\n");
        write(win_dir / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", "ACV_DEFAULT_SAVE");
        write(win_dir / "gamedata" / "profiles" / "v06_legacy" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", "ACV_V06_PROFILE_SAVE");
        write(win_dir / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT", "ACVD_DEFAULT_SAVE");
        write(win_dir / "world_backups" / "20261229" / "world_state.bin", "WORLD_BACKUP_V09");

        const std::string zip_bytes = build_store_zip({
            {"OveredV.exe", "EXE_V0911"},
            {"SDL2.dll", "SDL2_V0911"},
            {"bin/OveredV-Host.exe", "HOST_V0911"},
            {"port/titles/acvd/acvd_game_calls.h", "CALLS_V0911"},
            {"README.txt", "README_V0911"},
        });
        const std::string zip_sha = updater_sha256_bytes(zip_bytes.data(), zip_bytes.size());
        write(win_dir / "update_stage" / "OveredV-win64.zip", zip_bytes);
        write(win_dir / "update_stage" / "update.pending",
              "tag=v0.9.11-beta\nsha256=" + zip_sha + "\nzip=OveredV-win64.zip\n");

        // Hold an open descriptor on SDL2.dll during apply (simulating mapped DLL).
        const int locked_fd = open((win_dir / "SDL2.dll").c_str(), O_RDONLY | O_CLOEXEC);
        require(locked_fd >= 0, "open simulated mapped SDL2.dll");
        require(updater_apply_pending_windows_update(win_dir.string(), &error),
                "transactional Windows ZIP update applied");
        close(locked_fd);

        require(read(win_dir / "OveredV.exe") == "EXE_V0911" &&
                    read(win_dir / "SDL2.dll") == "SDL2_V0911" &&
                    read(win_dir / "bin" / "OveredV-Host.exe") == "HOST_V0911" &&
                    read(win_dir / "port" / "titles" / "acvd" / "acvd_game_calls.h") == "CALLS_V0911" &&
                    read(win_dir / "README.txt") == "README_V0911",
                "updated Windows binaries installed");
        require(read(win_dir / "OveredV.rollback" / "OveredV.exe") == "EXE_V0910" &&
                    read(win_dir / "OveredV.rollback" / "SDL2.dll") == "SDL2_V0910" &&
                    read(win_dir / "OveredV.rollback" / "rollback_meta.txt") == "replaced_by=v0.9.11-beta\n" &&
                    !fs::exists(win_dir / "update_stage"),
                "OveredV.rollback populated and update_stage cleaned");

        // Verify 100% user-data & dual-title module preservation.
        require(read(win_dir / "overedv_game.dll") == "USER_ACV_GAME_DLL" &&
                    read(win_dir / "acvd" / "overedvd_game.dll") == "USER_ACVD_GAME_DLL" &&
                    read(win_dir / "acv_launcher.ini") == "fps_cap=90\nacv_import_profile=v06_legacy\n" &&
                    read(win_dir / "rpcn_account.ini") == "online_id=RavenOne\n" &&
                    read(win_dir / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT") == "ACV_DEFAULT_SAVE" &&
                    read(win_dir / "gamedata" / "profiles" / "v06_legacy" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT") == "ACV_V06_PROFILE_SAVE" &&
                    read(win_dir / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT") == "ACVD_DEFAULT_SAVE" &&
                    read(win_dir / "world_backups" / "20261229" / "world_state.bin") == "WORLD_BACKUP_V09",
                "all user saves, profiles, world_backups, INIs, and game modules preserved");

        // Rollback via rollback.requested restores v0.9.10 binaries cleanly.
        fs::create_directories(win_dir / "update_stage");
        write(win_dir / "update_stage" / "rollback.requested", "rollback=1\n");
        require(updater_apply_windows_rollback_to_dir(win_dir.string(), win_dir.string(), false, &error) &&
                    read(win_dir / "OveredV.exe") == "EXE_V0910" &&
                    read(win_dir / "SDL2.dll") == "SDL2_V0910" &&
                    read(win_dir / "bin" / "OveredV-Host.exe") == "HOST_V0910" &&
                    !fs::exists(win_dir / "OveredV.rollback") &&
                    !fs::exists(win_dir / "update_stage" / "rollback.requested"),
                "Windows transactional rollback restored v0.9.10 binaries");

        // Simulate interrupted prior apply (OveredV.update.rollback without update.applied)
        // and verify self-healing restores consistent pre-crash binaries.
        fs::create_directories(win_dir / "OveredV.update.rollback" / "bin");
        fs::rename(win_dir / "OveredV.exe", win_dir / "OveredV.exe.old");
        write(win_dir / "bin" / "OveredV-Host.exe", "PARTIAL_CRASHED_HOST");
        write(win_dir / "OveredV.update.rollback" / "bin" / "OveredV-Host.exe", "HOST_V0910");
        require(!updater_apply_pending_windows_update_to_dir(win_dir.string(), win_dir.string(), &error) &&
                    read(win_dir / "OveredV.exe") == "EXE_V0910" &&
                    read(win_dir / "bin" / "OveredV-Host.exe") == "HOST_V0910" &&
                    !fs::exists(win_dir / "OveredV.update.rollback") &&
                    !fs::exists(win_dir / "OveredV.exe.old"),
                "interrupted Windows apply self-healed cleanly");
    }

    fs::remove_all(root);
#endif
    require(!updater_start_install("/tmp"), "idle install refused");
}
void rejection_tests() {
    require(!acv::open_url_external(nullptr), "reject null URL");
    const std::vector<std::string> unsafe = {
        "", "file:///tmp/test", "javascript:alert(1)", "ftp://example.com", "//example.com",
        "https://", "http://", "https:///path", "https://?query", "https://:80/",
        " https://example.com", "https://example.com/a b", "https://example.com/\n",
        "https://example.com/\r", "https://example.com/\t", "https://example.com/\x7f",
        "https://example.com/;touch", "https://example.com/$(id)", "https://example.com/`id`",
        "https://example.com/a&b", "https://example.com/a|b", "https://example.com/'",
        "https://example.com/\"", "https://example.com/\\evil", "https://example.com/<x>",
        "https://example.com/(x)", "https://example.com/{x}", "https://user@evil/",
        "https://example.com/\xc3\xa9", std::string("https://example.com/") + std::string(8192, 'a')};
    for (const auto& url : unsafe) require(!acv::open_url_external(url.c_str()), "unsafe URL rejected");
}
void disabled_tests() {
    require(!acv::updater_cancel_install(), "idle cancellation is a no-op");
    acv::updater_start_check("v0.1.9-alpha", false);
    acv::updater_start_check(nullptr, false);
    const auto status = acv::updater_get_status();
    require(status.state == acv::UpdateStatus::Idle, "disabled updater remains idle");
    require(status.current_version.empty() && status.latest_version.empty() && status.release_url.empty(),
            "disabled updater has no side effects");
}

#ifndef _WIN32
const char* env(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}
int fake_tool(int argc, char** argv, bool curl) {
    // A host tool must never see the AppImage library path.
    const std::string mode = env("ACV_UPDATER_TEST_MODE");
    const char* ld = std::getenv("LD_LIBRARY_PATH");
    if (mode == "original") {
        if (!ld || std::strcmp(ld, "/original/host/libs") != 0)
            return 90;
    } else if (mode == "untouched") {
        if (!ld || std::strcmp(ld, "/unchanged/host/libs") != 0)
            return 91;
    } else if (ld)
        return 92;
    if (!curl) {
        if (argc != 2 || std::string_view(argv[1]) != release_url)
            return 93;
        const int fd = open(env("ACV_UPDATER_TEST_MARKER"), O_WRONLY | O_CREAT, 0600);
        if (fd < 0)
            return 94;
        close(fd);
        return 0;
    }
    if (mode.starts_with("install-") && argc > 1 &&
        std::string_view(argv[argc - 1]).find("api.github.com") == std::string_view::npos) {
        std::string header;
        bool quiet_rc = (argc > 1 && std::string_view(argv[1]) == "-q");
        bool proto = false, tls = false, redirects = false, cap = false;
        for (int i = 1; i < argc - 1; ++i) {
            if (std::string_view(argv[i]) == "-D")
                header = argv[i + 1];
            if (std::string_view(argv[i]) == "--proto" && std::string_view(argv[i + 1]) == "=https")
                proto = true;
            if (std::string_view(argv[i]) == "--tlsv1.2")
                tls = true;
            if (std::string_view(argv[i]) == "--max-redirs" && std::string_view(argv[i + 1]) == "0")
                redirects = true;
            if (std::string_view(argv[i]) == "--max-filesize")
                cap = true;
        }
        if (header.empty() || !quiet_rc || !proto || !tls || !redirects || !cap)
            return 97;
        std::string url = argv[argc - 1];
        std::ofstream headers(header);
        if (mode == "install-evil" || mode == "install-hop-limit" ||
            (mode == "install-redirect" && url.starts_with("https://github.com/"))) {
            std::string host =
                mode == "install-evil" ? "evil.com" : "objects.githubusercontent.com";
            headers << "HTTP/1.1 302 Found\r\nLocation: https://" << host << "/"
                    << (url.ends_with("SHA256SUMS.txt") ? "SHA256SUMS.txt"
                                                        : "OveredV-x86_64.AppImage")
                    << "\r\nContent-Length: 0\r\n\r\n";
            return 0;
        }
        std::string payload = "new AppImage payload";
        bool sums = url.ends_with("SHA256SUMS.txt");
        std::string body = sums ? acv::updater_sha256_bytes(payload.data(), payload.size()) +
                                      "  OveredV-x86_64.AppImage\n"
                                : payload;
        if (mode == "install-bad-hash" && !sums)
            body = "corrupt";
        if (mode == "install-bad-sums" && sums)
            body = "bad checksum file";
        if (mode == "install-sums-cap" && sums)
            body = std::string(65537, 'x');
        headers << "HTTP/1.1 200 OK\r\nContent-Length: "
                << ((mode == "install-asset-cap" && !sums) ? 268435457ULL : body.size())
                << "\r\n\r\n";
        headers.close();
        if (mode == "install-cancel" && !sums)
            for (;;)
                pause();
        if (mode == "install-truncated" && !sums)
            body.pop_back();
        std::cout << body;
        return 0;
    }
    const std::array<std::string_view, 15> args = {
        "curl",
        "-q",
        "-fsS",
        "--proto",
        "=https",
        "--tlsv1.2",
        "--connect-timeout",
        "3",
        "--max-time",
        "4",
        "-A",
        "OveredV-Updater",
        "-H",
        "Accept: application/vnd.github+json",
        "https://api.github.com/repos/shameless-vibecoder/OveredV/"
        "releases?per_page=5"};
    if (argc != 15)
        return 95;
    for (int i = 0; i < argc; ++i)
        if (std::string_view(argv[i]) != args[static_cast<std::size_t>(i)])
            return 96;
    if (mode == "slow" || mode == "timeout" || mode == "exit") {
        for (;;)
            pause();
    }
    if (mode == "failure")
        return 22;
    if (mode == "oversize")
        std::cout << std::string(128U * 1024U + 1U, ' ');
    else if (mode == "malformed")
        std::cout << "{bad}";
    else if (mode == "invalid-tag")
        std::cout << release_json("not-a-version");
    else if (mode == "exact-limit") {
        const auto document = release_json();
        std::cout << document << std::string(128U * 1024U - document.size(), ' ');
    } else if (mode.starts_with("install-")) {
        std::string json = release_json();
        json.pop_back();
        json += ",\"assets\":[";
        bool comma = false;
        for (auto name : {"OveredV-x86_64.AppImage", "SHA256SUMS.txt"}) {
            if (comma)
                json += ",";
            comma = true;
            json += "{\"name\":\"" + std::string(name) +
                    "\",\"browser_download_url\":\"https://github.com/"
                    "shameless-vibecoder/OveredV/releases/download/v0.1.10-alpha/" +
                    name + "\"}";
        }
        std::cout << json + "]}";
    } else
        std::cout << release_json();
    return 0;
}
int scenario(const std::string& mode, const char* directory) {
    require(setenv("PATH", directory, 1) == 0, "set fake tool path");
    require(setenv("ACV_UPDATER_TEST_MODE", mode.c_str(), 1) == 0, "set mode");
    require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "0", 1) == 0, "set AppImage marker");
    require(setenv("LD_LIBRARY_PATH", "/appimage/bundled/libs", 1) == 0, "set bundled path");
    if (mode == "original") {
        require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1", 1) == 0, "original marker");
        require(setenv("OVEREDV_ORIG_LD_LIBRARY_PATH", "/original/host/libs", 1) == 0,
                "original path");
    } else if (mode == "empty-original") {
        require(setenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1", 1) == 0, "empty marker");
        require(setenv("OVEREDV_ORIG_LD_LIBRARY_PATH", "", 1) == 0, "empty original");
    } else if (mode == "untouched") {
        unsetenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
        require(setenv("LD_LIBRARY_PATH", "/unchanged/host/libs", 1) == 0, "untouched path");
    }
    const std::string marker = std::string(directory) + "/opened-" + mode;
    require(setenv("ACV_UPDATER_TEST_MARKER", marker.c_str(), 1) == 0, "marker path");
    if (mode == "open" || mode == "original" || mode == "untouched") {
        require(acv::open_url_external(release_url), "exec xdg-open");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(std::filesystem::exists(marker), "xdg-open received URL and restored environment");
        std::filesystem::remove(marker);
    }
    if (mode == "missing-tools") {
        const std::string absent = std::string(directory) + "/absent";
        require(setenv("PATH", absent.c_str(), 1) == 0, "missing tool path");
        require(!acv::open_url_external(release_url), "report xdg-open exec failure");
    }
    std::filesystem::path app = std::filesystem::path(directory) / (mode + ".AppImage");
    if (mode.starts_with("install-")) {
        std::ofstream f(app);
        f << "old AppImage";
        f.close();
        require(setenv("APPIMAGE", app.c_str(), 1) == 0, "install AppImage path");
        if (mode == "install-readonly")
            std::filesystem::permissions(app, std::filesystem::perms(0555));
    }
    disabled_tests();
    const auto started = std::chrono::steady_clock::now();
    const bool up_to_date = mode == "current" || mode == "ahead";
    const char* current =
        mode == "current" ? "v0.1.10-alpha" : (mode == "ahead" ? "v1.0.0" : "v0.1.9-alpha");
    acv::updater_start_check(mode == "null-current" ? nullptr : current, true);
    acv::updater_start_check("v99.0.0", true);
    if (mode == "exit") {
        // Returning from main exercises the singleton's automatic shutdown.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return 0;
    }
    if (mode == "slow") {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        acv::updater_shutdown();
        require(std::chrono::steady_clock::now() - started < std::chrono::seconds(2),
                "shutdown cancels subprocess promptly");
    } else {
        const auto deadline = started + std::chrono::seconds(6);
        while (acv::updater_get_status().state == acv::UpdateStatus::Checking &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (mode.starts_with("install-")) {
            auto checked = acv::updater_get_status();
            require(checked.state == acv::UpdateStatus::UpdateAvailable,
                    "install release available");
            if (mode == "install-readonly") {
                require(!checked.can_self_update && !acv::updater_start_install(directory),
                        "readonly install disabled");
            } else {
                require(checked.can_self_update, "self update capability");
                auto stage = app.string() + "." + std::to_string(getpid()) + ".update.tmp";
                if (mode == "install-collision") {
                    std::ofstream f(stage);
                    f << "existing file";
                }
                if(mode=="install-missing-curl") {
                    const std::string missing=std::string(directory)+"/absent";
                    require(setenv("PATH",missing.c_str(),1)==0,"hide curl after release check");
                }
                require(acv::updater_start_install(directory), "install started");
                require(!acv::updater_start_install(directory), "concurrent install refused");
                if (mode == "install-cancel") {
                    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (acv::updater_get_status().status_detail !=
                               "Downloading OveredV-x86_64.AppImage" &&
                           std::chrono::steady_clock::now() < until)
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    auto cancel = std::chrono::steady_clock::now();
                    require(acv::updater_cancel_install(), "download cancellation accepted");
                    while (acv::updater_get_status().state != acv::UpdateStatus::Failed &&
                           std::chrono::steady_clock::now() - cancel < std::chrono::seconds(2))
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    require(acv::updater_get_status().state == acv::UpdateStatus::Failed,
                            "cancel worker completes promptly");
                    require(!acv::updater_cancel_install(), "completed cancellation is a no-op");
                    require(setenv("ACV_UPDATER_TEST_MODE", "install-good", 1) == 0, "select retry fixture");
                    const auto retry_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                    bool retry_started=false;
                    do {
                        retry_started=acv::updater_start_install(directory);
                        if(!retry_started) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    } while(!retry_started && std::chrono::steady_clock::now()<retry_deadline);
                    require(retry_started,"cancelled download can retry without restarting checker");
                    const auto retried = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (acv::updater_get_status().state != acv::UpdateStatus::ReadyToRestart &&
                           std::chrono::steady_clock::now() < retried)
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    require(acv::updater_get_status().state == acv::UpdateStatus::ReadyToRestart,
                            "retry succeeds");
                } else {
                    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    for (;;) {
                        auto st = acv::updater_get_status();
                        if (st.state == acv::UpdateStatus::ReadyToRestart ||
                            st.state == acv::UpdateStatus::Failed ||
                            std::chrono::steady_clock::now() >= until)
                            break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                }
                acv::updater_shutdown();
                auto installed = acv::updater_get_status();
                bool good = mode == "install-good" || mode == "install-redirect" || mode == "install-cancel";
                if (installed.state !=
                    (good ? acv::UpdateStatus::ReadyToRestart : acv::UpdateStatus::Failed))
                    std::cerr << mode << ": " << installed.status_detail << '\n';
                require(installed.state ==
                            (good ? acv::UpdateStatus::ReadyToRestart : acv::UpdateStatus::Failed),
                        "install result");
                std::ifstream f(app);
                std::string contents((std::istreambuf_iterator<char>(f)), {});
                require(contents == (good ? "new AppImage payload" : "old AppImage"),
                        "install preserves original on failure");
                require(installed.release_url == release_url, "install browser fallback retained");
                if(mode=="install-missing-curl") require(installed.status_detail.find("install curl")!=std::string::npos,"missing curl actionable message");
                if (good)
                    require(installed.downloaded_bytes == 20 && installed.total_bytes == 20,
                            "live progress counters");
                if (mode == "install-collision") {
                    std::ifstream existing(stage);
                    std::string value((std::istreambuf_iterator<char>(existing)), {});
                    require(value == "existing file", "existing staging file preserved");
                    std::filesystem::remove(stage);
                } else
                    require(!std::filesystem::exists(stage), "staging cleaned");
                require(!std::filesystem::exists(stage + ".sums"), "checksum staging cleaned");
            }
            acv::updater_shutdown();
            std::filesystem::remove(app);
            int status = 0;
            errno = 0;
            require(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD,
                    "install children reaped");
            return 0;
        }
        acv::updater_shutdown();
    }
    const auto result = acv::updater_get_status();
    const bool failure = mode == "failure" || mode == "oversize" || mode == "malformed" ||
                         mode == "invalid-tag" || mode == "slow" || mode == "timeout" ||
                         mode == "null-current" || mode == "missing-tools";
    require(result.state == (failure ? acv::UpdateStatus::Failed
                                     : (up_to_date ? acv::UpdateStatus::UpToDate
                                                   : acv::UpdateStatus::UpdateAvailable)),
            "runtime result state");
    require(result.current_version == (mode == "null-current" ? "" : current), "one-shot check");
    if (!failure)
        require(result.latest_version == "v0.1.10-alpha" && result.release_url == release_url,
                "runtime result fields");
    else
        require(result.latest_version.empty() && result.release_url.empty(),
                "failure clears fields");
    acv::updater_shutdown();
    acv::updater_start_check("v99.0.0", true);
    require(acv::updater_get_status().state == result.state, "shutdown is terminal");
    int status = 0;
    errno = 0;
    require(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "no unreaped children");
    return 0;
}
void runtime_tests(const char* executable) {
    const auto absolute = std::filesystem::absolute(executable).string();
    std::string pattern = (std::filesystem::temp_directory_path() / "acv-updater-XXXXXX").string();
    char* temporary = mkdtemp(pattern.data());
    require(temporary != nullptr, "temporary tool directory");
    const std::filesystem::path directory(temporary);
    std::filesystem::create_symlink(absolute, directory / "curl");
    std::filesystem::create_symlink(absolute, directory / "xdg-open");
    for (const char* mode : {"available",
                             "current",
                             "ahead",
                             "original",
                             "empty-original",
                             "untouched",
                             "failure",
                             "oversize",
                             "exact-limit",
                             "malformed",
                             "invalid-tag",
                             "null-current",
                             "slow",
                             "timeout",
                             "open",
                             "missing-tools",
                             "exit",
                             "install-good",
                             "install-bad-hash",
                             "install-bad-sums",
                             "install-sums-cap",
                             "install-asset-cap",
                             "install-truncated",
                             "install-evil",
                             "install-hop-limit",
                             "install-redirect",
                             "install-cancel",
                             "install-collision",
                             "install-missing-curl",
                             "install-readonly"}) {
        const pid_t pid = fork();
        require(pid >= 0, "fork isolated runtime test");
        if (pid == 0) {
            execl(absolute.c_str(), absolute.c_str(), "--scenario", mode, directory.c_str(),
                  static_cast<char*>(nullptr));
            _exit(127);
        }
        int status = 0;
        pid_t result = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while ((result = waitpid(pid, &status, WNOHANG)) == 0 &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (result == 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
        }
        if (result != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::cerr << "Runtime scenario failed: " << mode << '\n';
            std::filesystem::remove_all(directory);
            require(false, "runtime scenario");
        }
    }
    std::filesystem::remove_all(directory);
}
#endif
} // namespace

int main(int argc, char** argv) {
    for (const char *path : {"OveredV.exe", "SDL2.dll", "README.txt", "LICENSE", "THIRD_PARTY_NOTICES.md",
                             "bin/", "bin/OveredV-Host.exe", "scripts/setup.py", "port/a.cpp",
                             "ps3recomp/include/a.h", "ps3recomp/tools/ppu_lifter.py",
                             "licenses/SDL2/LICENSE.txt"})
        require(acv::update_archive_path_allowed(path), "setup archive path allowed");
    require(acv::updater_validate_zip_entry_path("ps3recomp/tools/ppu_lifter.py"),
            "updater zip allowlist permits ps3recomp/tools");
    for (const char *path : {"../OveredV.exe",
                             "/OveredV.exe",
                             "bin/../work/a",
                             "bin/con.txt",
                             "bin/COM1",
                             "bin/a:stream",
                             "bin/a.",
                             "bin/a ",
                             "bin//a",
                             "bin/overedv_game.dll",
                             "bin/overedvd_game.dll",
                             "acvd/overedvd_game.dll",
                             "world_backups/a",
                             "bin/gamedata/a",
                             "portable.txt",
                             "acv_launcher.ini",
                             "rpcn_account.ini",
                             "overedv.log",
                             "tools/a",
                             "shader_cache/a",
                             "work/a",
                             "bin\\a",
                             "bin/"
                             "\x01"})
        require(!acv::update_archive_path_allowed(path), "setup archive path rejected");

#ifndef _WIN32
    const std::string name = std::filesystem::path(argv[0]).filename().string();
    if (name == "curl" || name == "xdg-open")
        return fake_tool(argc, argv, name == "curl");
    if (argc == 4 && std::string_view(argv[1]) == "--scenario")
        return scenario(argv[2], argv[3]);
#else
    (void)argc;
    (void)argv;
#endif
    version_tests();
    json_tests();
    phase2_tests();
    rejection_tests();
    disabled_tests();
#ifndef _WIN32
    runtime_tests(argv[0]);
#endif
    acv::updater_shutdown();
    acv::updater_shutdown();
    acv::updater_start_check("v1.0.0", true);
    require(acv::updater_get_status().state == acv::UpdateStatus::Idle, "no starts after shutdown");
    std::cout << "All updater tests passed\n";
}
