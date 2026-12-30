/*
 * Milestone #4 Task #52 Verification Suite:
 *  - Named custom community server bookmarks (save, update, INI round-trip, 1-click switch, delete)
 *  - Strict endpoint, RPCN credential host, World save binding, and World RSA PublicKey.pem isolation
 *  - Rejection of reserved "builtin:*" key identifiers and official *.overed.link hosts in custom bookmarks
 *  - OveredLink /api/world/status JSON parser (online_pilots, enabled, announcement)
 *  - Live loopback server switch drill across two local TCP+HTTP OveredLink mock servers
 */
#include "acv_config.h"
#include "acv_updater.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <process.h>
#  ifdef _MSC_VER
#    pragma comment(lib, "ws2_32.lib")
#  endif
static inline int test_pid() { return _getpid(); }
static inline int setenv_wrap(const char* name, const char* value) { return _putenv_s(name, value ? value : ""); }
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <unistd.h>
static inline int test_pid() { return static_cast<int>(getpid()); }
static inline int setenv_wrap(const char* name, const char* value) { return setenv(name, value ? value : "", 1); }
#endif

namespace fs = std::filesystem;

static std::map<std::string, std::string> g_env_capture;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    g_env_capture[name] = value ? value : "";
    setenv_wrap(name, value ? value : "");
}

namespace {

#ifdef _WIN32
using sock_t = SOCKET;
constexpr sock_t kBadSock = INVALID_SOCKET;
void close_sock(sock_t s) { if (s != INVALID_SOCKET) closesocket(s); }
#else
using sock_t = int;
constexpr sock_t kBadSock = -1;
void close_sock(sock_t s) { if (s >= 0) close(s); }
#endif

struct LoopbackMockServer {
    sock_t game_listener = kBadSock;
    sock_t http_listener = kBadSock;
    int    game_port = 0;
    int    http_port = 0;
    std::string status_json;
    std::atomic<bool> stop{false};
    std::atomic<int>  game_accepts{0};
    std::atomic<int>  http_requests{0};
    std::thread worker;

    static sock_t bind_ephemeral(int& out_port) {
        sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kBadSock) return kBadSock;
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(s, 8) != 0) {
            close_sock(s);
            return kBadSock;
        }
#ifdef _WIN32
        int alen = sizeof(addr);
#else
        socklen_t alen = sizeof(addr);
#endif
        if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
            close_sock(s);
            return kBadSock;
        }
        out_port = static_cast<int>(ntohs(addr.sin_port));
        return s;
    }

    bool start(std::string json_payload) {
        status_json = std::move(json_payload);
        game_listener = bind_ephemeral(game_port);
        http_listener = bind_ephemeral(http_port);
        if (game_listener == kBadSock || http_listener == kBadSock) {
            shutdown();
            return false;
        }
        worker = std::thread([this]() {
            while (!stop.load()) {
#ifdef _WIN32
                fd_set rf;
                FD_ZERO(&rf);
                FD_SET(game_listener, &rf);
                FD_SET(http_listener, &rf);
                timeval tv{0, 25000};
                int r = select(0, &rf, nullptr, nullptr, &tv);
                if (r <= 0) continue;
                const bool game_rdy = FD_ISSET(game_listener, &rf) != 0;
                const bool http_rdy = FD_ISSET(http_listener, &rf) != 0;
#else
                pollfd pfds[2] = {
                    { game_listener, POLLIN, 0 },
                    { http_listener, POLLIN, 0 },
                };
                int r = poll(pfds, 2, 25);
                if (r <= 0) continue;
                const bool game_rdy = (pfds[0].revents & POLLIN) != 0;
                const bool http_rdy = (pfds[1].revents & POLLIN) != 0;
#endif
                if (game_rdy) {
                    sock_t c = accept(game_listener, nullptr, nullptr);
                    if (c != kBadSock) {
                        game_accepts.fetch_add(1);
                        close_sock(c);
                    }
                }
                if (http_rdy) {
                    sock_t c = accept(http_listener, nullptr, nullptr);
                    if (c != kBadSock) {
                        char req_buf[1024]{};
#ifdef _WIN32
                        DWORD rto = 500;
                        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rto), sizeof(rto));
                        (void)recv(c, req_buf, sizeof(req_buf) - 1, 0);
#else
                        pollfd cp{ c, POLLIN, 0 };
                        if (poll(&cp, 1, 500) > 0) {
                            (void)recv(c, req_buf, sizeof(req_buf) - 1, 0);
                        }
#endif
                        http_requests.fetch_add(1);
                        const std::string resp =
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json\r\n"
                            "Content-Length: " + std::to_string(status_json.size()) + "\r\n"
                            "Connection: close\r\n\r\n" + status_json;
                        (void)send(c, resp.data(), static_cast<int>(resp.size()), 0);
                        close_sock(c);
                    }
                }
            }
        });
        return true;
    }

    void shutdown() {
        stop.store(true);
        if (worker.joinable()) worker.join();
        close_sock(game_listener);
        close_sock(http_listener);
        game_listener = kBadSock;
        http_listener = kBadSock;
    }

    ~LoopbackMockServer() { shutdown(); }
};

void test_json_parser_and_validation()
{
    std::string err;
    assert(acv::validate_server_bookmark_name("Tokyo LAN Dojo", &err));
    assert(!acv::validate_server_bookmark_name("", &err));
    assert(!acv::validate_server_bookmark_name("Bad[Section]", &err));
    assert(!acv::validate_server_bookmark_name("Bad=Key", &err));
    assert(!acv::validate_world_pubkey_path("builtin:overed", &err));
    assert(!acv::validate_world_pubkey_path("BUILTIN:OVERED", &err));

    /* Full OveredLink WorldStatus payload with nested announcement must parse top-level fields accurately. */
    const std::string json_world_on =
        R"({"enabled":true,"world_epoch":"2026-S4","online_pilots":14,"registered_pilots":312,)"
        R"("teams":28,"active_sessions":9,"announcement":{"id":"m1","title":"Weekend All-Boss Sortie","enabled":false}})";
    acv::ServerLiveStatus st1;
    assert(acv::parse_overedlink_world_status_json(json_world_on, st1));
    assert(st1.api_ok);
    assert(st1.world_known && st1.world_available);
    assert(st1.pilot_count_known && st1.online_pilots == 14);
    assert(st1.announcement_title == "Weekend All-Boss Sortie");

    /* World Mode disabled server (e.g. Free Battle-only self-hosted node) */
    const std::string json_world_off = R"({"enabled":false,"online_pilots":3})";
    acv::ServerLiveStatus st2;
    assert(acv::parse_overedlink_world_status_json(json_world_off, st2));
    assert(st2.world_known && !st2.world_available);
    assert(st2.pilot_count_known && st2.online_pilots == 3);

    /* Malformed JSON rejected cleanly */
    acv::ServerLiveStatus bad;
    assert(!acv::parse_overedlink_world_status_json("{broken", bad));
    assert(!bad.api_ok);
    std::printf("  [PASS] test_json_parser_and_validation\n");
}

void test_bookmark_isolation_and_live_loopback_switch(const fs::path& tmp)
{
    const fs::path save_dir = tmp / "gamedata" / "savedata";
    fs::create_directories(save_dir);
    const fs::path key_a = tmp / "PublicKey_ServerA.pem";
    const fs::path key_b = tmp / "PublicKey_ServerB.pem";
    {
        std::ofstream fa(key_a, std::ios::binary);
        fa << "-----BEGIN RSA PUBLIC KEY-----\nSERVER_A_TEST_KEY\n-----END RSA PUBLIC KEY-----\n";
        std::ofstream fb(key_b, std::ios::binary);
        fb << "-----BEGIN RSA PUBLIC KEY-----\nSERVER_B_TEST_KEY\n-----END RSA PUBLIC KEY-----\n";
    }

#ifdef _WIN32
    WSADATA wsa{};
    const bool wsa_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    assert(wsa_ok);
#endif

    LoopbackMockServer srv_a, srv_b;
    assert(srv_a.start(R"({"enabled":true,"online_pilots":9,"announcement":{"title":"Server A Conquest Live"}})"));
    assert(srv_b.start(R"({"enabled":false,"online_pilots":2})"));

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());

    /* Official *.overed.link hosts cannot be saved as custom bookmarks. */
    std::string id_bad, err;
    cfg.custom_server_host = "v.overed.link";
    assert(!acv::server_bookmark_save_current(cfg, "Spoof Official", &id_bad, &err));

    /* Save Server A (RPCN + World Mode ON + pinned PublicKey_ServerA.pem) */
    std::string id_a, id_b, id_c;
    cfg.active_server_idx   = static_cast<int>(acv::NetMode::Custom);
    cfg.custom_server_host  = "127.0.0.1";
    cfg.custom_server_port  = srv_a.game_port;
    cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
    cfg.custom_insecure_tls = true;
    cfg.custom_status_port  = srv_a.http_port;
    cfg.world_mode          = true;
    cfg.world_server_host   = "127.0.0.1";
    cfg.world_server_port   = 50017;
    cfg.world_pubkey_path   = key_a.string();
    assert(acv::server_bookmark_save_current(cfg, "Alpha Conquest Node", &id_a, &err));
    assert(!id_a.empty());

    /* Save Server B (PSNR Free Battle Relay + World Mode OFF + NO pinned pubkey) */
    cfg.custom_server_host  = "127.0.0.1";
    cfg.custom_server_port  = srv_b.game_port;
    cfg.custom_server_proto = acv::ServerProtocol::Psnr;
    cfg.custom_insecure_tls = false;
    cfg.custom_status_port  = srv_b.http_port;
    cfg.world_mode          = false;
    cfg.world_server_host   = "127.0.0.1";
    cfg.world_server_port   = 50018;
    cfg.world_pubkey_path.clear();
    assert(acv::server_bookmark_save_current(cfg, "Bravo FreeBattle Relay", &id_b, &err));
    assert(!id_b.empty() && id_b != id_a);

    /* Save Server C on a distinct LAN hostname with its own pinned PublicKey_ServerB.pem */
    cfg.custom_server_host  = "192.168.50.10";
    cfg.custom_server_port  = 31313;
    cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
    cfg.custom_insecure_tls = true;
    cfg.custom_status_port  = 8080;
    cfg.world_mode          = true;
    cfg.world_server_host   = "192.168.50.10";
    cfg.world_server_port   = 50019;
    cfg.world_pubkey_path   = key_b.string();
    assert(acv::server_bookmark_save_current(cfg, "Charlie LAN World", &id_c, &err));
    assert(acv::config_save(cfg, &err));

    /* Reload from INI and verify full persistence of all 3 bookmarks */
    acv::LauncherConfig loaded;
    acv::config_init(loaded, save_dir.string().c_str());
    assert(loaded.custom_server_bookmarks.size() == 3u);
    assert(acv::find_server_bookmark_index(loaded, id_a) == 0);
    assert(acv::find_server_bookmark_index(loaded, id_b) == 1);
    assert(acv::find_server_bookmark_index(loaded, id_c) == 2);

    /* Live probe Server A & Server B before launching */
    const auto live_a = acv::probe_custom_server_status(
        "127.0.0.1", srv_a.game_port, "127.0.0.1", 50017, srv_a.http_port, true, "acv");
    const auto live_b = acv::probe_custom_server_status(
        "127.0.0.1", srv_b.game_port, "127.0.0.1", 50018, srv_b.http_port, false, "acv");
    assert(live_a.reachable && live_a.tcp_ok && live_a.api_ok);
    assert(live_a.ping_ms >= 0 && live_a.ping_ms < 1000);
    assert(live_a.pilot_count_known && live_a.online_pilots == 9);
    assert(live_a.world_known && live_a.world_available);
    assert(live_b.reachable && live_b.tcp_ok && live_b.api_ok);
    assert(live_b.ping_ms >= 0 && live_b.ping_ms < 1000);
    assert(live_b.pilot_count_known && live_b.online_pilots == 2);
    assert(live_b.world_known && !live_b.world_available);
    assert(srv_a.game_accepts.load() >= 1 && srv_a.http_requests.load() >= 1);
    assert(srv_b.game_accepts.load() >= 1 && srv_b.http_requests.load() >= 1);

    /* Seed verified official v.overed.link session, then 1-click switch to Server A ->
     * must clear rpcn_verified (distinct host!) and export Server A's isolated RSA key. */
    loaded.rpcn_username  = "RavenAlpha";
    loaded.rpcn_cred_host = "v.overed.link";
    loaded.rpcn_verified  = true;

    g_env_capture.clear();
    assert(acv::server_bookmark_select(loaded, id_a, &err));
    assert(!loaded.rpcn_verified); /* Official v.overed.link auth NEVER leaks to 127.0.0.1! */
    assert(acv::active_server_bookmark_index(loaded) == 0);
    acv::config_apply_env(loaded);
    assert(g_env_capture["RPCN_SERVER"] == ("127.0.0.1:" + std::to_string(srv_a.game_port)));
    assert(g_env_capture["PSNR_SERVER"].empty());
    assert(g_env_capture["ACV_WORLD_SERVER"] == "127.0.0.1:50017");
    assert(g_env_capture["ACV_WORLD_PUBKEY"] == key_a.string());

    /* 1-click switch from Server A (World ON + Key A) -> Server B (PSNR + No Key):
     * MUST completely clear world_pubkey_path, ACV_WORLD_SERVER, ACV_WORLD_PUBKEY, and RPCN_SERVER! */
    g_env_capture.clear();
    assert(acv::server_bookmark_select(loaded, id_b, &err));
    assert(acv::active_server_bookmark_index(loaded) == 1);
    assert(loaded.world_pubkey_path.empty());
    assert(!loaded.world_mode);
    acv::config_apply_env(loaded);
    assert(g_env_capture["PSNR_SERVER"] == ("127.0.0.1:" + std::to_string(srv_b.game_port)));
    assert(g_env_capture["RPCN_SERVER"].empty());
    assert(g_env_capture["ACV_WORLD_SERVER"].empty());
    assert(g_env_capture["ACV_WORLD_PUBKEY"].empty());

    /* 1-click switch to Server C -> exports Key B (never Key A or builtin:overed!) */
    g_env_capture.clear();
    assert(acv::server_bookmark_select(loaded, id_c, &err));
    assert(acv::active_server_bookmark_index(loaded) == 2);
    assert(loaded.world_pubkey_path == key_b.string());
    acv::config_apply_env(loaded);
    assert(g_env_capture["RPCN_SERVER"] == "192.168.50.10:31313");
    assert(g_env_capture["ACV_WORLD_SERVER"] == "192.168.50.10:50019");
    assert(g_env_capture["ACV_WORLD_PUBKEY"] == key_b.string());

    /* Delete active bookmark C -> active_custom_bookmark clears cleanly */
    assert(acv::server_bookmark_delete(loaded, id_c, &err));
    assert(loaded.custom_server_bookmarks.size() == 2u);
    assert(loaded.active_custom_bookmark.empty());

    std::printf("  [PASS] test_bookmark_isolation_and_live_loopback_switch "
                "(Server A: %s | Server B: %s)\n",
                live_a.summary.c_str(), live_b.summary.c_str());

    srv_a.shutdown();
    srv_b.shutdown();
#ifdef _WIN32
    if (wsa_ok) WSACleanup();
#endif
}

} // namespace

int main()
{
    const fs::path tmp = fs::temp_directory_path() /
                         ("overedv_test_bookmarks_" + std::to_string(test_pid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    test_json_parser_and_validation();
    test_bookmark_isolation_and_live_loopback_switch(tmp);

    fs::remove_all(tmp, ec);
    std::printf("ALL COMMUNITY SERVER BOOKMARK & LIVE LOOPBACK (#52) TESTS PASSED\n");
    return 0;
}
