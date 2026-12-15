#include "acv_tactical_map.h"
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <thread>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace acv;
namespace {
const std::string dot = R"({"region":"Japan","lat":36,"lon":138,"pilots":3,"open_rooms":1,"in_match":2})";
std::string document(const std::string& regions) {
    return R"({"updated_unix":1796460000,"total_pilots":7,"open_rooms":2,"in_match":4,"regions":[)" + regions + "]}";
}
std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    assert(at != std::string::npos);
    text.replace(at, from.size(), to);
    return text;
}
void reject(const std::string& input) {
    TacticalMapSnapshot out;
    out.valid = true; out.loading = true; out.total_pilots = 999;
    out.error = "stale"; out.server_name = "stale"; out.regions.push_back({});
    assert(!tactical_map_parse_json(input, out));
    assert(!out.valid && !out.loading && out.total_pilots == 0 && out.regions.empty());
    assert(out.error.empty() && out.server_name.empty() && out.relay_only);
}
void parser_tests() {
    TacticalMapSnapshot out;
    const auto second = R"({"in_match":2,"open_rooms":1,"pilots":4,"lon":-74.5,"lat":4.1e1,"region":"N\u006f rth \uD83C\uDF0D"})";
    assert(tactical_map_parse_json(" \r\n" + document(dot + "," + second) + "\t", out));
    assert(out.valid && !out.loading && out.error.empty() && out.relay_only && out.server_name.empty());
    assert(out.updated_unix == 1796460000 && out.total_pilots == 7 && out.open_rooms == 2 && out.in_match == 4);
    assert(out.regions.size() == 2 && out.regions[0].region == "Japan");
    assert(out.regions[0].lat == 36 && out.regions[0].lon == 138 && out.regions[0].pilots == 3);
    assert(out.regions[0].open_rooms == 1 && out.regions[0].in_match == 2);
    assert(out.regions[1].lat == 41 && out.regions[1].lon == -74.5f);
    assert(out.regions[1].region == "No rth \xF0\x9F\x8C\x8D");
    assert(tactical_map_parse_json(document(""), out) && out.regions.empty());
    assert(tactical_map_parse_json(replaced(document(dot), "Japan", "日本"), out));
    assert(tactical_map_parse_json(replaced(document(dot), "Japan", R"(\"\\\/\b\f\n\r\t)"), out));
    for (const auto& lat : {"-90", "90", "-0", "0.0", "9e1"})
        assert(tactical_map_parse_json(replaced(document(dot), "\"lat\":36", std::string("\"lat\":") + lat), out));
    for (const auto& lon : {"-180", "180", "1.8e2"})
        assert(tactical_map_parse_json(replaced(document(dot), "\"lon\":138", std::string("\"lon\":") + lon), out));
    std::string many;
    for (int i = 0; i < 128; ++i) { if (i) many += ','; many += dot; }
    assert(tactical_map_parse_json(document(many), out) && out.regions.size() == 128);
    reject(document(many + "," + dot));
    for (const std::string& input : std::vector<std::string>{"", "{}", "[]", "null", "{", document(dot) + "garbage",
             document(dot) + "{}", replaced(document(dot), "]}", ",]}"),
             replaced(document(dot), "\"lat\":36", "\"lat\":null"),
             replaced(document(dot), "\"pilots\":3", "\"pilots\":true"),
             replaced(document(dot), "\"regions\":[", "\"regions\":null,\"extra\":["),
             replaced(document(dot), "\"lat\":36", "\"lat\":36,\"lat\":0"),
             replaced(document(dot), "\"region\":", "\"secret\":"),
             replaced(document(dot), "\"in_match\":4,", ""),
             replaced(document(dot), "\"lon\":138,", ""),
             replaced(document(dot), "\"total_pilots\":7", "\"total_pilots\":7,\"total_pilots\":8"),
             replaced(document(dot), "\"regions\":", "\"nested\":{\"regions\":"),
             replaced(document(dot), "Japan", std::string(65, 'a')),
             replaced(document(dot), "Japan", std::string(1, '\x01')),
             replaced(document(dot), "Japan", std::string("\xc0\xaf")),
             replaced(document(dot), "Japan", std::string("\xed\xa0\x80")),
             replaced(document(dot), "Japan", std::string("\xf4\x90\x80\x80")),
             replaced(document(dot), "Japan", R"(\uD800)"),
             replaced(document(dot), "Japan", R"(\uDC00)"),
             replaced(document(dot), "Japan", R"(\uD800\u1234)"),
             replaced(document(dot), "Japan", R"(\uZZZZ)"),
             replaced(document(dot), "Japan", R"(\x00)"),
             replaced(document(dot), "Japan", R"(\u000)"),
             replaced(document(dot), "Japan", std::string("\xe2\x82"))}) reject(input);
    for (const auto& number : {"90.000001", "-90.000001", "NaN", "Infinity", "1e9999", "1e-9999", "01", "+1", ".1", "1.", "1e", "1e+", "--1", "-"})
        reject(replaced(document(dot), "\"lat\":36", std::string("\"lat\":") + number));
    for (const auto& number : {"180.000001", "-180.000001", "1e999"})
        reject(replaced(document(dot), "\"lon\":138", std::string("\"lon\":") + number));
    for (const auto& key : {"total_pilots", "open_rooms", "in_match", "updated_unix"}) {
        const auto original = std::string("\"") + key + "\":";
        const auto input = document(dot);
        const auto start = input.find(original) + original.size();
        const auto end = input.find(',', start);
        for (const auto& number : {"-1", "1.0", "1e2", "01", "9223372036854775808", "\"3\""}) {
            auto changed = input;
            changed.replace(start, end - start, number);
            reject(changed);
        }
    }
    reject(replaced(document(dot), "\"pilots\":3", "\"pilots\":2147483648"));
    reject(replaced(document(dot), "\"open_rooms\":1", "\"open_rooms\":-1"));
    assert(tactical_map_parse_json(replaced(document(""), "1796460000", "9223372036854775807"), out));
    assert(tactical_map_parse_json(replaced(document(""), "\"total_pilots\":7", "\"total_pilots\":2147483647"), out));
    // Extended v2/v3 unified OVERED + INDEPENDENT (legacy unranked_pilots & independent_pilots) accepted cleanly.
    const std::string v2_doc =
        R"({"updated_unix":1796460000,"total_pilots":5,"overed_pilots":3,"unranked_pilots":2,"open_rooms":1,"in_match":2,)"
        R"("regions":[{"region":"JP / Tokyo","lat":36,"lon":140,"pilots":5,"overed_pilots":3,"unranked_pilots":2,"open_rooms":1,"in_match":2}]})";
    assert(tactical_map_parse_json(v2_doc, out));
    assert(out.valid && out.total_pilots == 5 && out.overed_pilots == 3 && out.independent_pilots == 2);
    assert(out.regions.size() == 1 && out.regions[0].overed_pilots == 3 && out.regions[0].independent_pilots == 2);

    const std::string v3_doc =
        R"({"updated_unix":1796460000,"total_pilots":6,"overed_pilots":4,"unranked_pilots":2,"independent_pilots":2,"open_rooms":1,"in_match":0,)"
        R"("regions":[{"region":"US / West","lat":34,"lon":-118,"pilots":6,"overed_pilots":4,"unranked_pilots":2,"independent_pilots":2,"open_rooms":1,"in_match":0}]})";
    assert(tactical_map_parse_json(v3_doc, out));
    assert(out.valid && out.total_pilots == 6 && out.overed_pilots == 4 && out.independent_pilots == 2);
    assert(out.regions.size() == 1 && out.regions[0].overed_pilots == 4 && out.regions[0].independent_pilots == 2);
    reject(std::string(128 * 1024 + 1, ' '));
    const auto valid = document(dot);
    for (size_t n = 0; n < valid.size(); ++n) reject(valid.substr(0, n));
    // Exercise malformed byte values at every position, including delimiters.
    for (size_t n = 0; n < valid.size(); ++n) {
        auto changed = valid; changed[n] = '\0'; reject(changed);
    }
}
void url_tests() {
    std::string url;
    assert(tactical_map_build_url("relay.example", 36101, false, url) && url == "http://relay.example:36101/api/map");
    assert(tactical_map_build_url("relay.example", 0, true, url) && url == "https://relay.example/api/map");
    for (const auto& host : {"localhost", "127.0.0.1", "relay-2.example.", "[::1]", "[2001:db8::1]", "[::]", "[1:2:3:4:5:6:7:8]"})
        assert(tactical_map_build_url(host, 65535, false, url));
    for (const std::string& host : std::vector<std::string>{"", " ", "a b", "a\tb", "a\nb", "a\rb", "https://a", "a/b", "a\\b", "a:80", "a@b", "a?x", "a#x", "a%20b", "a;b", "a&b", "a|b", "a`id`", "a$(id)", "a'b", "a\"b", "a<b", "a>b", "a!b", "a*b", "a(b)", "a{b}", "-host", ".host", "host..x", "host-", "[]", "[1]", "[:::]", "[1:2:3:4:5:6:7:8::]", "[1::2::3]", "[::1%lo]", "[12345::]", "[::x]", "[1::2:]", "[:1::2]", "[1:2:3:4:5:6:7]", "日本", std::string(64, 'a'), std::string(254, 'x'), std::string("a\0b", 3), std::string("a\x7f")}) {
        url = "stale";
        assert(!tactical_map_build_url(host, 36101, false, url) && url.empty());
    }
    for (const int port : {-1, 0, 65536, std::numeric_limits<int>::max()})
        assert(!tactical_map_build_url("localhost", port, false, url) && url.empty());
    url = "localhost";
    assert(tactical_map_build_url(url, 1, false, url) && url == "http://localhost:1/api/map");
}
void geometry_tests() {
    float x = 0, y = 0;
    tactical_map_project(0, 0, 10, 20, 360, 180, x, y);
    assert(x == 190 && y == 110);
    tactical_map_project(-180, 90, 10, 20, 360, 180, x, y);
    assert(x == 10 && y == 20);
    tactical_map_project(180, -90, 10, 20, 360, 180, x, y);
    assert(x == 370 && y == 200);
    for (int lon = -1000; lon <= 1000; lon += 7) for (int lat = -500; lat <= 500; lat += 13) {
        tactical_map_project(static_cast<float>(lon), static_cast<float>(lat), -17, -31, 799, 351, x, y);
        assert(x >= -17 && x <= 782 && y >= -31 && y <= 320);
    }
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    tactical_map_project(nan, inf, 10, 20, 360, 180, x, y);
    assert(x == 190 && y == 110);
    tactical_map_project(0, 0, 10, 20, -10, 0, x, y);
    assert(x == 10 && y == 20);
    tactical_map_project(inf, nan, nan, inf, inf, nan, x, y);
    assert(x == 0 && y == 0);
    tactical_map_project(180, -90, 3e38f, 3e38f, 3e38f, 3e38f, x, y);
    assert(std::isfinite(x) && std::isfinite(y));
    size_t count = 0, vertices = 0;
    const auto* lines = tactical_map_world_outlines(count);
    size_t again = 0;
    assert(lines && count >= 50 && lines == tactical_map_world_outlines(again) && count == again);
    for (size_t i = 0; i < count; ++i) {
        const auto& line = lines[i];
        assert(line.pts && line.count >= 4);
        vertices += line.count;
        assert(line.pts[0].lon == line.pts[line.count - 1].lon && line.pts[0].lat == line.pts[line.count - 1].lat);
        for (size_t j = 0; j < line.count; ++j) {
            const auto p = line.pts[j];
            assert(std::isfinite(p.lon) && std::isfinite(p.lat) && std::abs(p.lon) <= 180 && std::abs(p.lat) <= 90);
            tactical_map_project(p.lon, p.lat, 0, 0, 360, 180, x, y);
            assert(x >= 0 && x <= 360 && y >= 0 && y <= 180);
            if (j) assert(std::abs(p.lon - line.pts[j-1].lon) < 180);
        }
    }
    assert(vertices >= 800 && vertices <= 2000);

    /* Aspect-preserving viewport projection (matches overed.link 860:360 ratio, zero squish). */
    float vx = 0, vy = 0, vw = 0, vh = 0;
    tactical_map_fit_viewport(10, 20, 444, 162, vx, vy, vw, vh);
    assert(vx >= 10.0f && vy >= 20.0f && vx + vw <= 454.01f && vy + vh <= 182.01f);
    assert(std::abs((vw / vh) - (860.0f / 360.0f)) < 0.01f);
    float px0 = 0, py0 = 0, px1 = 0, py1 = 0;
    tactical_map_project_viewport(-180, 84, 10, 20, 444, 162, px0, py0);
    tactical_map_project_viewport(180, -56, 10, 20, 444, 162, px1, py1);
    assert(std::abs(px0 - vx) < 0.01f && std::abs(py0 - vy) < 0.01f);
    assert(std::abs(px1 - (vx + vw)) < 0.01f && std::abs(py1 - (vy + vh)) < 0.01f);
}
#ifndef _WIN32
std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
struct Environment {
    std::string key, old;
    bool present;
    Environment(const char* name, const std::string& value) : key(name), present(std::getenv(name) != nullptr) {
        if (present) old = std::getenv(name);
        assert(setenv(key.c_str(), value.c_str(), 1) == 0);
    }
    ~Environment() {
        if (present) setenv(key.c_str(), old.c_str(), 1);
        else unsetenv(key.c_str());
    }
};
void runtime_tests() {
    char dir_template[] = "/tmp/acv-map-test-XXXXXX";
    const char* directory = mkdtemp(dir_template);
    assert(directory);
    const std::filesystem::path dir(directory);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{dir};
    const auto script = dir / "curl";
    {
        std::ofstream file(script);
        // This is a local fake executable, never a request to any external service.
        file << "#!/bin/sh\nprintf '%s\\n' \"$@\" >> \"$MAP_TEST_DIR/args\"\n"
                "printf '%s' \"${LD_LIBRARY_PATH-unset}\" > \"$MAP_TEST_DIR/ld\"\n"
                "case \"$*\" in *timeout.example*) exec /bin/sleep 10;; "
                "*large.example*) exec /usr/bin/head -c 140000 /dev/zero;; esac\n"
                "/bin/sleep 0.1\n"
                "case \"$*\" in *bad.example*) printf 'invalid';; *) printf '%s' '" << document(dot) << "';; esac\n";
    }
    assert(chmod(script.c_str(), 0700) == 0);
    Environment path("PATH", dir.string());
    Environment directory_env("MAP_TEST_DIR", dir.string());
    Environment marker("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH", "1");
    Environment original("OVEREDV_ORIG_LD_LIBRARY_PATH", "/tmp/acv-original-library-path");
    Environment library_path("LD_LIBRARY_PATH", "/tmp/acv-appimage-library-path");
    const auto wait_result = [] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(7);
        while (tactical_map_snapshot().loading && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        assert(!tactical_map_snapshot().loading);
    };
    tactical_map_clear();
    assert(!tactical_map_snapshot().valid);
    const auto begin = std::chrono::steady_clock::now();
    tactical_map_start_fetch("relay.example");
    for (int i = 0; i < 100; ++i) tactical_map_start_fetch("relay.example");
    assert(std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(200));
    assert(tactical_map_snapshot().loading);
    wait_result();
    assert(tactical_map_snapshot().valid && tactical_map_snapshot().regions.size() == 1);
    assert(read_file(dir / "ld") == "/tmp/acv-original-library-path");
    const auto args = read_file(dir / "args");
    assert(args.starts_with("-q\n-fsS\n") && args.find("--max-time\n5\n") != std::string::npos);
    assert(args.find("http://relay.example:36101/api/map\n") != std::string::npos);
    for (int i = 0; i < 100; ++i) tactical_map_start_fetch("relay.example");
    assert(read_file(dir / "args") == args);
    tactical_map_clear();
    tactical_map_start_fetch("relay.example");
    assert(!tactical_map_snapshot().valid && !tactical_map_snapshot().loading);
    tactical_map_start_fetch("bad.example");
    wait_result();
    assert(!tactical_map_snapshot().valid && tactical_map_snapshot().error == "Invalid map response");
    tactical_map_start_fetch("large.example");
    wait_result();
    assert(!tactical_map_snapshot().valid && tactical_map_snapshot().error == "Map request failed");
    const auto timeout_begin = std::chrono::steady_clock::now();
    tactical_map_start_fetch("timeout.example");
    wait_result();
    const auto elapsed = std::chrono::steady_clock::now() - timeout_begin;
    assert(elapsed >= std::chrono::milliseconds(4500) && elapsed < std::chrono::seconds(7));
    assert(!tactical_map_snapshot().valid && tactical_map_snapshot().error == "Map request failed");
    tactical_map_start_fetch("old.example");
    tactical_map_start_fetch("new.example");
    wait_result();
    assert(tactical_map_snapshot().valid);
    tactical_map_start_fetch("clear.example");
    tactical_map_clear();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(!tactical_map_snapshot().valid && !tactical_map_snapshot().loading && tactical_map_snapshot().error.empty());
    tactical_map_start_fetch("a;injection");
    assert(!tactical_map_snapshot().valid && tactical_map_snapshot().error == "Invalid map host or port");
    tactical_map_clear();

    // Runtime MOTD fetch test against /api/world/status
    {
        std::ofstream file(script);
        file << "#!/bin/sh\n"
                "case \"$*\" in */api/world/status*) "
                "printf '%s' '{\"enabled\":true,\"online_pilots\":5,\"announcement\":{\"id\":\"abc123\",\"level\":\"event\",\"title\":\"BOSS SURGE\",\"message\":\"All 6 World Bosses live!\",\"url\":\"https://overed.link/\",\"updated_unix\":1700000000,\"expires_unix\":0}}';; "
                "*) printf '%s' '" << document(dot) << "';; esac\n";
    }
    assert(chmod(script.c_str(), 0700) == 0);
    server_announcement_clear();
    assert(!server_announcement_snapshot().active);
    server_announcement_start_fetch("motd.example", 36101, false);
    const auto motd_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!server_announcement_snapshot().active && std::chrono::steady_clock::now() < motd_deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto motd = server_announcement_snapshot();
    assert(motd.active && motd.id == "abc123" && motd.level == "event" &&
           motd.title == "BOSS SURGE" && motd.message == "All 6 World Bosses live!" &&
           motd.url == "https://overed.link/");
    server_announcement_clear();
    assert(!server_announcement_snapshot().active);

    // Runtime test: world_reset_server_save passes password via stdin (--data-binary @-), NEVER in argv!
    {
        std::ofstream file(script);
        file << "#!/bin/sh\n"
                "printf '%s\\n' \"$@\" > \"$MAP_TEST_DIR/reset_args\"\n"
                "/bin/cat > \"$MAP_TEST_DIR/reset_body\"\n"
                "printf '%s\\n200' '{\"ok\":true,\"result\":{\"existed\":true,\"prev_money\":302904,\"prev_parts_count\":12,\"prev_grown_parts\":4,\"prev_team_name\":\"RAVEN\",\"team_dissolved\":true},\"message\":\"Server World record cleared.\"}'\n";
    }
    assert(chmod(script.c_str(), 0700) == 0);
    WorldResetSaveResult rres;
    assert(world_reset_server_save("v.overed.link", 443, true, "Gilgamesh", "SuperSecretPass!99", "Gilgamesh", rres));
    assert(rres.ok && rres.existed && rres.prev_money == 302904u && rres.prev_parts_count == 12 &&
           rres.prev_grown_parts == 4 && rres.prev_team_name == "RAVEN" && rres.team_dissolved);
    const auto rargs = read_file(dir / "reset_args");
    const auto rbody = read_file(dir / "reset_body");
    assert(rargs.find("SuperSecretPass!99") == std::string::npos);
    assert(rargs.find("--data-binary\n@-\n") != std::string::npos);
    assert(rargs.find("https://v.overed.link/api/rpcn/world/reset-save\n") != std::string::npos);
    assert(rbody.find("\"username\":\"Gilgamesh\"") != std::string::npos);
    assert(rbody.find("\"password\":\"SuperSecretPass!99\"") != std::string::npos);
    assert(rbody.find("\"confirm_username\":\"Gilgamesh\"") != std::string::npos);
}
#endif

void announcement_tests() {
    std::string url;
    assert(server_announcement_build_url("overed.link", 443, true, url) &&
           url == "https://overed.link/api/world/status");
    assert(server_announcement_build_url("127.0.0.1", 36101, false, url) &&
           url == "http://127.0.0.1:36101/api/world/status");
    assert(!server_announcement_build_url("bad host", 36101, false, url));

    ServerAnnouncement a;
    // Full /api/world/status payload with nested objects/arrays + active event announcement
    const std::string rich =
        "{\"enabled\":true,\"online_pilots\":12,\"season\":{\"number\":2,\"name\":\"Season 2\"},"
        "\"active_bosses\":[{\"id\":1,\"name\":\"Exusia\"}],\"conquest\":null,"
        "\"announcement\":{\"id\":\"m42\",\"level\":\"event\",\"title\":\"ALL-BOSS SURGE\","
        "\"message\":\"All 6 World Bosses live this weekend!\",\"url\":\"https://overed.link/\","
        "\"updated_unix\":1797000000,\"expires_unix\":1797100000,\"future_field\":[1,true,null]}}";
    assert(server_announcement_parse_json(rich, a, 1797050000));
    assert(a.active && a.id == "m42" && a.level == "event" && a.title == "ALL-BOSS SURGE" &&
           a.message == "All 6 World Bosses live this weekend!" && a.url == "https://overed.link/");

    // Expired announcement is suppressed
    assert(server_announcement_parse_json(rich, a, 1797100000));
    assert(!a.active);

    // Absent or null announcement parses cleanly as inactive
    assert(server_announcement_parse_json("{\"enabled\":true,\"online_pilots\":0}", a, 100) && !a.active);
    assert(server_announcement_parse_json("{\"enabled\":false,\"announcement\":null}", a, 100) && !a.active);

    // Unsafe URLs are stripped; control chars invalidate announcement
    assert(server_announcement_parse_json(
        "{\"enabled\":false,\"announcement\":{\"level\":\"maint\",\"message\":\"Restarting at 04:00 UTC\",\"url\":\"javascript:alert(1)\"}}",
        a, 100));
    assert(a.active && a.level == "maint" && a.url.empty() && a.id == "Restarting at 04:00 UTC");
    assert(server_announcement_parse_json(
        "{\"enabled\":false,\"announcement\":{\"level\":\"warn\",\"message\":\"line1\\nline2\"}}",
        a, 100));
    assert(!a.active);

    // Malformed JSON fails closed
    assert(!server_announcement_parse_json("{bad json", a, 100) && !a.active);
}

void world_probe_and_reset_tests() {
    std::string url;
    assert(world_pilot_probe_build_url("v.overed.link", 443, true, "Gilgamesh", url) &&
           url == "https://v.overed.link/api/pilot?name=Gilgamesh");
    assert(world_pilot_probe_build_url("127.0.0.1", 36101, false, "Ace_01", url) &&
           url == "http://127.0.0.1:36101/api/pilot?name=Ace_01");
    assert(!world_pilot_probe_build_url("bad host", 443, true, "Gilgamesh", url));
    assert(!world_pilot_probe_build_url("v.overed.link", 443, true, "", url));

    WorldPilotProbe p;
    assert(world_pilot_probe_parse_json(
        R"({"found":true,"pilot":"Gilgamesh","team_name":"URUK","rank":5,"parts_count":42,"grown_parts":9,"last_seen_unix":1797300000})",
        p));
    assert(p.ok && p.found && p.name == "Gilgamesh" && p.team_name == "URUK" &&
           p.rank == 5 && p.parts_count == 42 && p.grown_parts == 9 && p.last_seen_unix == 1797300000);

    WorldPilotProbe p2;
    assert(world_pilot_probe_parse_json(R"({"found":false,"pilot":"Ghost"})", p2));
    assert(p2.ok && !p2.found && p2.name == "Ghost");
    assert(!world_pilot_probe_parse_json("{broken", p2));

    WorldResetSaveResult r;
    assert(world_reset_save_parse_json(
        R"({"ok":true,"result":{"existed":true,"prev_money":50000,"prev_parts_count":8,"prev_grown_parts":2,"prev_team_name":"SOLO","team_dissolved":true},"message":"Reset complete"})",
        r));
    assert(r.ok && r.existed && r.prev_money == 50000u && r.prev_parts_count == 8 &&
           r.prev_grown_parts == 2 && r.prev_team_name == "SOLO" && r.team_dissolved &&
           r.message == "Reset complete");

    WorldResetSaveResult r_err;
    assert(world_reset_save_parse_json(R"({"ok":false,"error":"invalid credentials"})", r_err));
    assert(!r_err.ok && r_err.error == "invalid credentials");
}
} // namespace
int main() {
    parser_tests(); url_tests(); geometry_tests(); announcement_tests(); world_probe_and_reset_tests();
#ifndef _WIN32
    runtime_tests();
#endif
    std::cout << "tactical map tests passed\n";
}
