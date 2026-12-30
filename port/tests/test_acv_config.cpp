/*
 * Standalone unit tests for port/acv_config.cpp (profiles, validation, INI round-trip,
 * and psnr/PS3_NET_ONLINE/PS3_NP_ONLINE_ID environment handling).
 */
#include "acv_config.h"
#include "acv_input.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#ifndef _WIN32
#  include <sys/stat.h>
#  include <unistd.h>
static inline int test_pid() { return static_cast<int>(getpid()); }
#else
#  include <process.h>
static inline int test_pid() { return _getpid(); }
static inline int setenv(const char* name, const char* value, int overwrite)
{
    if (!overwrite && std::getenv(name)) return 0;
    return _putenv_s(name, value ? value : "");
}
static inline int unsetenv(const char* name)
{
    return _putenv_s(name, "");
}
#endif

namespace fs = std::filesystem;

static std::map<std::string, std::string> g_set_env;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    g_set_env[name] = value ? value : "";
    if (value) setenv(name, value, 1);
}

static void clear_net_env()
{
    unsetenv("ACV_WORLD_ACCOUNT");
    unsetenv("PS3_NET_ONLINE");
    unsetenv("PSNR_SERVER");
    unsetenv("RPCN_SERVER");
    unsetenv("RPCN_USERNAME");
    unsetenv("RPCN_PASSWORD");
    unsetenv("RPCN_TOKEN");
    unsetenv("RPCN_INSECURE_TLS");
    unsetenv("PS3_NP_ONLINE_ID");
    unsetenv("PS3_NET_P2P_PORT");
    unsetenv("ACV_DEFAULT_SAVEDATA_ROOT");
    unsetenv("RSX_SCALE");
    unsetenv("RSX_AA");
    unsetenv("RSX_OUTFILTER");
    unsetenv("RSX_ANISO");
    unsetenv("RSX_ASPECT");
    unsetenv("ACV_LAUNCHER_ASPECT");
    unsetenv("RSX_VSYNC");
    unsetenv("RSX_DISPLAY");
    unsetenv("RSX_WINDOW_MODE");
    unsetenv("RSX_SHADOW_SCALE");
    unsetenv("RSX_MIP_BIAS");
    unsetenv("ACV_LAUNCHER_GFX");
    unsetenv("ACV_60FPS");
    unsetenv("ACV_SP_60FPS");
    unsetenv("AUDIO_LAG_BLOCKS");
    unsetenv("SPURS_BOOST_MULTI_SPUS");
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    unsetenv("ACV_WORLD_SERVER");
    unsetenv("ACV_WORLD_PUBKEY");
    unsetenv("ACV_LAUNCHER_WORLD");
    g_set_env.clear();
}

static void test_validators()
{
    std::string err;
    assert(acv::validate_profile_name("Raven_01", &err));
    assert(acv::validate_profile_name("A-Z-9", &err));
    assert(!acv::validate_profile_name("", &err));
    assert(!acv::validate_profile_name("default", &err));
    assert(!acv::validate_profile_name("Default", &err));
    assert(!acv::validate_profile_name("../evil", &err));
    assert(!acv::validate_profile_name("-bad", &err));
    assert(!acv::validate_profile_name("COM1", &err));

    assert(acv::validate_online_id("Raven01", &err));
    assert(!acv::validate_online_id("ab", &err));
    assert(!acv::validate_online_id("1BadStart", &err));
    assert(!acv::validate_online_id("Bad Space", &err));

    assert(acv::validate_rpcn_password("Pass!1234", &err));
    assert(acv::validate_rpcn_password("correct horse battery", &err));
    assert(!acv::validate_rpcn_password("abc", &err));
    assert(!acv::validate_rpcn_password("bad\nline", &err));

    assert(acv::validate_email_basic("pilot@overed.link", &err));
    assert(!acv::validate_email_basic("notanemail", &err));
    assert(!acv::validate_email_basic("bad @overed.link", &err));
    assert(!acv::validate_email_basic("pilot@nodot", &err));

    assert(acv::validate_server_host("127.0.0.1", &err));
    assert(acv::validate_server_host("psnr.example.org", &err));
    assert(!acv::validate_server_host("", &err));
    assert(!acv::validate_server_host("bad host", &err));
    assert(!acv::validate_server_host("bad/path", &err));

    int port = 0;
    assert(acv::parse_port_strict("1024", 1024, 65535, port) && port == 1024);
    assert(acv::parse_port_strict("65535", 1024, 65535, port) && port == 65535);
    assert(!acv::parse_port_strict("1023", 1024, 65535, port));
    assert(!acv::parse_port_strict("65536", 1024, 65535, port));
    assert(!acv::parse_port_strict("3658junk", 1024, 65535, port));
    assert(!acv::parse_port_strict("4294970954", 1024, 65535, port));
    assert(!acv::parse_port_strict("+3658", 1024, 65535, port));
    assert(!acv::parse_port_strict("-3658", 1024, 65535, port));
    assert(!acv::parse_port_strict(" 3658", 1024, 65535, port));
    assert(!acv::parse_port_strict("", 1024, 65535, port));
    std::printf("  [PASS] test_validators\n");
}

static void test_profiles_and_ini_roundtrip(const fs::path& tmp)
{
    clear_net_env();
    fs::path save_dir = tmp / "gamedata" / "savedata";
    fs::create_directories(save_dir / "BLUS30516GAMEDAT0C8");
    {
        std::ofstream f(save_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        f << "ACV_TEST_SAVE_BYTES";
    }

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    assert(cfg.custom_server_port == 36100);
    assert(cfg.active_profile == "default");
    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].has_save);

    std::string err;
    assert(acv::profile_create(cfg, "FreshRun", &err));
    assert(cfg.active_profile == "FreshRun");
    assert(acv::profile_clone(cfg, "default", "Backup01", &err));
    assert(cfg.active_profile == "Backup01");
    assert(fs::is_regular_file(tmp / "gamedata" / "profiles" / "Backup01" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));

    cfg.rsx_scale = 150;
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Custom);
    cfg.custom_server_host = "198.51.100.50";
    cfg.custom_server_port = 36100;
    cfg.custom_server_proto = acv::ServerProtocol::Psnr;
    cfg.p2p_port = 36581;
    cfg.online_id = "Nineball";
    cfg.kbm_enabled = true;
    cfg.mouse_look = false;
    cfg.mouse_sensitivity = 175;
    cfg.mouse_y_scale = 150;
    cfg.mouse_invert_y = true;
    cfg.mouse_aim_mode = acv::MouseAimMode::DirectStick;
    assert(cfg.skip_boot_nags == true);
    assert(cfg.check_updates == true);
    assert(cfg.scan_tint == 0);
    assert(cfg.screen_distortion == 0);
    assert(cfg.discord_rpc == true);
    assert(cfg.share_map_region == true);
    cfg.mouse_menus = false;
    cfg.skip_boot_nags = false;
    cfg.check_updates = false;
    cfg.scan_tint = 2;
    cfg.screen_distortion = 1;
    cfg.discord_rpc = false;
    cfg.share_map_region = false;
    cfg.button_glyphs = acv::ButtonGlyphMode::Xbox360;
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig cfg2;
    acv::config_init(cfg2, save_dir.string().c_str());
    assert(cfg2.active_profile == "Backup01");
    assert(cfg2.rsx_scale == 150);
    assert(cfg2.active_server_idx == static_cast<int>(acv::NetMode::Custom));
    assert(cfg2.custom_server_host == "198.51.100.50");
    assert(cfg2.custom_server_port == 36100);
    assert(cfg2.p2p_port == 36581);
    assert(cfg2.online_id == "Nineball");
    assert(cfg2.kbm_enabled == true);
    assert(cfg2.mouse_look == false);
    assert(cfg2.mouse_sensitivity == 175);
    assert(cfg2.mouse_y_scale == 150);
    assert(cfg2.mouse_invert_y == true);
    assert(cfg2.mouse_aim_mode == acv::MouseAimMode::DirectStick);
    assert(cfg2.mouse_menus == false);
    assert(cfg2.skip_boot_nags == false);
    assert(cfg2.check_updates == false);
    assert(cfg2.scan_tint == 2);
    assert(cfg2.screen_distortion == 1);
    assert(cfg2.discord_rpc == false);
    assert(cfg2.share_map_region == false);
    assert(cfg2.button_glyphs == acv::ButtonGlyphMode::Xbox360);

    /* Switch back to ChaseReticle + mouse_menus=true + SteamDeck + mouse_y_scale=75 and verify round-trip */
    cfg2.mouse_aim_mode = acv::MouseAimMode::ChaseReticle;
    cfg2.mouse_menus = true;
    cfg2.skip_boot_nags = true;
    cfg2.check_updates = true;
    cfg2.scan_tint = 1;
    cfg2.screen_distortion = 2;
    cfg2.discord_rpc = true;
    cfg2.share_map_region = true;
    cfg2.mouse_y_scale = 75;
    cfg2.button_glyphs = acv::ButtonGlyphMode::SteamDeck;
    assert(acv::config_save(cfg2, &err));
    acv::LauncherConfig cfg3;
    acv::config_init(cfg3, save_dir.string().c_str());
    assert(cfg3.mouse_aim_mode == acv::MouseAimMode::ChaseReticle);
    assert(cfg3.mouse_menus == true);
    assert(cfg3.skip_boot_nags == true);
    assert(cfg3.check_updates == true);
    assert(cfg3.scan_tint == 1);
    assert(cfg3.screen_distortion == 2);
    assert(cfg3.discord_rpc == true);
    assert(cfg3.share_map_region == true);
    assert(cfg3.mouse_y_scale == 75);
    assert(cfg3.button_glyphs == acv::ButtonGlyphMode::SteamDeck);

    assert(!acv::profile_delete(cfg2, "default", &err));
    assert(acv::profile_delete(cfg2, "Backup01", &err));
    assert(cfg2.active_profile == "default");
    std::printf("  [PASS] test_profiles_and_ini_roundtrip\n");
}

static void test_network_env_preservation(const fs::path& tmp)
{
    fs::path save_dir = tmp / "nettest" / "savedata";
    fs::create_directories(save_dir);

    /* Case 1: Offline default -> PS3_NET_ONLINE=0, PS3_NP_ONLINE_ID="" (keeps open_psid zero) */
    clear_net_env();
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
        assert(g_set_env["PSNR_SERVER"] == "");
        assert(g_set_env["PS3_NP_ONLINE_ID"] == "");
        assert(g_set_env["SPURS_ROUND_NOTIFY_SKIP"] == "40459180,01D7A980,01D7AA00");
        assert(g_set_env["PAD_KEYS"].find("l2=mouse1|2") != std::string::npos);
        assert(g_set_env["PAD_KEYS"].find("r2=mouse2|3") != std::string::npos);
    }

    /* Case 1b: Explicit user PAD_KEYS and SPURS_ROUND_NOTIFY_SKIP are preserved */
    clear_net_env();
    setenv("PAD_KEYS", "cross=z", 1);
    setenv("SPURS_ROUND_NOTIFY_SKIP", "40459180", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYS") == g_set_env.end());
        assert(g_set_env.find("SPURS_ROUND_NOTIFY_SKIP") == g_set_env.end());
    }

    /* Case 2: --psnr / PSNR_SERVER=203.0.113.5:36123 preserved over default Offline */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "1", 1);
    setenv("PSNR_SERVER", "203.0.113.5:36123", 1);
    setenv("PS3_NP_ONLINE_ID", "RavenTest", 1);
    setenv("PS3_NET_P2P_PORT", "36599", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Custom));
        assert(cfg.custom_server_host == "203.0.113.5");
        assert(cfg.custom_server_port == 36123);
        assert(cfg.custom_server_proto == acv::ServerProtocol::Psnr);
        assert(cfg.p2p_port == 36599);
        assert(cfg.online_id == "RavenTest");
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["PSNR_SERVER"] == "203.0.113.5:36123");
        assert(g_set_env["RPCN_SERVER"] == "");
        assert(g_set_env["PS3_NET_P2P_PORT"] == "36599");
        assert(g_set_env["PS3_NP_ONLINE_ID"] == "RavenTest");
    }

    /* Case 3: PSNR_SERVER without port defaults to 36100 */
    clear_net_env();
    setenv("PSNR_SERVER", "psnr.local", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Custom));
        assert(cfg.custom_server_host == "psnr.local");
        assert(cfg.custom_server_port == 36100);
        acv::config_apply_env(cfg);
        assert(g_set_env["PSNR_SERVER"] == "psnr.local:36100");
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
    }

    /* Case 4: PS3_NET_ONLINE=1 without PSNR_SERVER stays online without empty PSNR_SERVER,
     * and explicit selection of Unranked -> Offline clears online_without_psnr cleanly (P2 #2). */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "1", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.online_without_psnr);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env.find("PSNR_SERVER") == g_set_env.end());
        /* Simulate explicit menu switch INDEPENDENT -> Offline */
        cfg.active_server_idx = static_cast<int>(acv::NetMode::Independent);
        cfg.online_without_psnr = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["PSNR_SERVER"] == "v.overed.link:36100");
        assert(g_set_env["RPCN_SERVER"] == "");
        cfg.active_server_idx = 0;
        cfg.online_without_psnr = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
        assert(g_set_env["PSNR_SERVER"] == "");
    }

    /* Case 5: Explicit PS3_NET_ONLINE=0 overrides PSNR_SERVER */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "0", 1);
    setenv("PSNR_SERVER", "127.0.0.1:36100", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == 0);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
    }

    /* Case 6: Explicitly empty SPURS_ROUND_NOTIFY_SKIP="" and PAD_KEYS="" are preserved;
     * unset SPURS_ROUND_NOTIFY_SKIP gets the built-in default (incl. 01D7AA00). */
    clear_net_env();
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env["SPURS_ROUND_NOTIFY_SKIP"] == "40459180,01D7A980,01D7AA00");
        assert(g_set_env["PAD_KEYS"] == acv::kDefaultPadKeys);
        assert(g_set_env["ACV_LAUNCHER_PAD_KEYS"] == "1");
    }
#ifndef _WIN32
    /* On POSIX, setenv(k, "", 1) keeps k present with an empty value, which must still
     * suppress launcher defaults. (On Windows CRT, _putenv_s(k, "") removes k.) */
    setenv("SPURS_ROUND_NOTIFY_SKIP", "", 1);
    setenv("PAD_KEYS", "", 1);
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env.find("SPURS_ROUND_NOTIFY_SKIP") == g_set_env.end());
        assert(g_set_env.find("PAD_KEYS") == g_set_env.end());
    }
#endif

    /* Case 7: Launcher-owned PAD_KEYS inherited across re-exec restart is NOT misidentified
     * as a user override, so toggling kbm_enabled=false clears PAD_KEYS cleanly. */
    setenv("PAD_KEYS", acv::kDefaultPadKeys, 1);
    setenv("ACV_LAUNCHER_PAD_KEYS", "1", 1);
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.user_pad_keys_override);
        cfg.kbm_enabled = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PAD_KEYS"] == "");
    }
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");

    /* Case 8: Malformed/overflowing INI & env P2P ports are rejected; valid env overrides valid INI */
    clear_net_env();
    {
        fs::path bad_ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(bad_ini);
        f << "[launcher]\np2p_port=3658junk\ncustom_server_port=4294970954\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 3658);
        assert(cfg.custom_server_port == 36100);
    }
    {
        fs::path good_ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(good_ini);
        f << "[launcher]\np2p_port=40000\n";
    }
    setenv("PS3_NET_P2P_PORT", "4294970954", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 40000); /* invalid env ignored, valid INI kept */
    }
    setenv("PS3_NET_P2P_PORT", "41234", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 41234); /* valid env overrides valid INI */
    }
    clear_net_env();

    /* Case 9: CUSTOM / LAN preset defaults to 127.0.0.1 and preserves explicit self-host config. */
    {
        fs::path ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(ini);
        f << "[launcher]\nactive_server_idx=0\ncustom_server_host=127.0.0.1\ncustom_server_port=36100\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.custom_server_host == "127.0.0.1");
        assert(cfg.servers[3].host == "127.0.0.1");
    }
    {
        fs::path ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(ini);
        f << "[launcher]\nactive_server_idx=0\ncustom_server_host=my.lan.box\ncheck_updates=1\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.custom_server_host == "my.lan.box");
        assert(cfg.servers[3].host == "my.lan.box");
    }
    clear_net_env();

    std::printf("  [PASS] test_network_env_preservation\n");
}

void test_4k_filters_and_reticle_config(const fs::path& tmp)
{
    fs::path save_dir = tmp / "filtertest" / "savedata";
    fs::create_directories(save_dir);
    unsetenv("RSX_SCALE");
    unsetenv("RSX_AA");
    unsetenv("RSX_OUTFILTER");
    unsetenv("RSX_ANISO");
    unsetenv("RSX_ASPECT");
    unsetenv("ACV_LAUNCHER_ASPECT");
    unsetenv("ACV_60FPS");
    unsetenv("ACV_SP_60FPS");

    /* Labels */
    assert(std::string(acv::rsx_scale_label(100)) == "720p");
    assert(std::string(acv::rsx_scale_label(150)) == "1080p");
    assert(std::string(acv::rsx_scale_label(200)) == "1440p");
    assert(std::string(acv::rsx_scale_label(300)) == "4K");
    assert(std::string(acv::rsx_aa_label(0)) == "OFF");
    assert(std::string(acv::rsx_aa_label(1)) == "FXAA");
    assert(std::string(acv::rsx_aa_label(2)) == "SMAA");
    assert(std::string(acv::rsx_outfilter_label(2)) == "FSR 1.0");
    assert(std::string(acv::rsx_outfilter_label(3)) == "CAS Sharpen");
    assert(std::string(acv::rsx_aniso_label(16)) == "16x");
    assert(std::string(acv::reticle_color_label(acv::ReticleColor::Green)) == "Green");
    assert(std::string(acv::chase_elasticity_desc(50)) == "Tight");
    assert(std::string(acv::chase_elasticity_desc(100)) == "Balanced");
    assert(std::string(acv::chase_elasticity_desc(160)) == "Elastic");
    assert(std::string(acv::mouse_gamma_desc(48)) == "Snappy");
    assert(std::string(acv::mouse_gamma_desc(62)) == "Balanced");
    assert(std::string(acv::mouse_gamma_desc(90)) == "Linear");

    /* Codex Round 5 P2 regression: non-preset persisted INI values MUST step monotonically
     * strictly below/above current value instead of jumping backward via a fallback index. */
    {
        static constexpr int kEl[8] = { 25, 50, 75, 100, 125, 150, 175, 200 };
        assert(acv::step_preset_int(60, kEl, 8, -1) == 50);
        assert(acv::step_preset_int(60, kEl, 8, +1) == 75);
        assert(acv::step_preset_int(25, kEl, 8, -1) == 200);
        assert(acv::step_preset_int(200, kEl, 8, +1) == 25);
        static constexpr int kDz[9] = { 15, 20, 24, 27, 30, 33, 36, 40, 45 };
        assert(acv::step_preset_int(34, kDz, 9, +1) == 36);
        assert(acv::step_preset_int(34, kDz, 9, -1) == 33);
        static constexpr int kGm[6] = { 45, 52, 62, 72, 85, 100 };
        assert(acv::step_preset_int(50, kGm, 6, -1) == 45);
        assert(acv::step_preset_int(50, kGm, 6, +1) == 52);
    }

    /* Save 4K + SMAA + FSR 1.0 + 16x AF + Aim/Reticle knobs + 60 FPS -> reload + export env */
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.fps_60);
        assert(!acv::effective_60fps(cfg));
        cfg.rsx_scale        = 300;
        cfg.rsx_aa           = 2;
        cfg.rsx_outfilter    = 2;
        cfg.rsx_aniso        = 16;
        cfg.reticle_color    = acv::ReticleColor::Green;
        cfg.reticle_opacity  = 85;
        cfg.chase_elasticity = 60;
        cfg.mouse_deadzone   = 34;
        cfg.mouse_gamma      = 50;
        cfg.fps_60           = true;
        assert(acv::effective_60fps(cfg));
        assert(acv::config_save(cfg));
    }
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.rsx_scale == 300);
        assert(cfg.rsx_aa == 2);
        assert(cfg.rsx_outfilter == 2);
        assert(cfg.rsx_aniso == 16);
        assert(cfg.reticle_color == acv::ReticleColor::Green);
        assert(cfg.reticle_opacity == 85);
        assert(cfg.chase_elasticity == 60);
        assert(cfg.mouse_deadzone == 34);
        assert(cfg.mouse_gamma == 50);
        assert(cfg.fps_60);
        assert(acv::effective_60fps(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_SCALE"] == "300");
        assert(g_set_env["RSX_AA"] == "2");
        assert(g_set_env["RSX_OUTFILTER"] == "2");
        assert(g_set_env["RSX_ANISO"] == "16");
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* All gameplay options remain user-togglable in Online / Custom Server by default
         * until formal competitive rulesets arm competitive_rules_locked. */
        cfg.fov_offset = 15;
        cfg.scan_tint = 3; // Monochrome UAV
        cfg.reticle_style = acv::ReticleStyle::FcsBox;
        cfg.reticle_opacity = 85;
        assert(!acv::is_competitive_online(cfg));
        assert(!acv::is_online_session(cfg));
        assert(acv::effective_60fps(cfg));
        assert(acv::effective_fov_offset(cfg) == 15);
        assert(acv::effective_scan_tint(cfg) == 3);
        assert(acv::effective_reticle_opacity(cfg) == 85);

        cfg.active_server_idx = 1;
        assert(!acv::is_competitive_online(cfg));
        /* P0 anti-cheat guard: is_online_session() MUST be true in every online mode even when
         * optional competitive_rules_locked is false! */
        assert(acv::is_online_session(cfg));
        assert(acv::effective_60fps(cfg));
        assert(acv::effective_fov_offset(cfg) == 15);
        assert(acv::effective_scan_tint(cfg) == 3);
        assert(acv::effective_reticle_opacity(cfg) == 85);
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* Phase M4: ACVD active save title still exports ACV root to ACV_DEFAULT_SAVEDATA_ROOT
         * (preventing acvd/acvd nesting on restart) AND exports vd.overed.link:50011 when world_mode=true. */
        {
            acv::LauncherConfig vd_cfg = cfg;
            vd_cfg.acv_default_savedata_dir = "/tmp/test_root/gamedata/savedata";
            vd_cfg.default_savedata_dir = "/tmp/test_root/acvd/gamedata/savedata";
            vd_cfg.save_title_is_acvd = true;
            vd_cfg.world_mode = true;
            vd_cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
            acv::config_apply_env(vd_cfg);
            assert(g_set_env["ACV_DEFAULT_SAVEDATA_ROOT"] == "/tmp/test_root/gamedata/savedata");
            assert(g_set_env["ACV_WORLD_SERVER"] == "vd.overed.link:50011");
            assert(g_set_env["ACV_WORLD_PUBKEY"] == "builtin:overed");
            vd_cfg.world_mode = false;
            acv::config_apply_env(vd_cfg);
            assert(g_set_env["ACV_WORLD_SERVER"].empty());
            assert(g_set_env["ACV_WORLD_PUBKEY"].empty());
            assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
        }

        /* Future competitive ruleset gate enforces FOV/Scan/Reticle locks cleanly when armed,
         * while keeping 60 FPS (with dynamic-dt physics parity) unlocked online. */
        cfg.competitive_rules_locked = true;
        assert(acv::is_competitive_online(cfg));
        assert(acv::effective_60fps(cfg));
        assert(acv::effective_fov_offset(cfg) == 0);
        assert(acv::effective_scan_tint(cfg) == 0);
        assert(acv::effective_reticle_opacity(cfg) == 0);
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        cfg.active_server_idx = 0;
        cfg.online_without_psnr = true;
        assert(acv::is_competitive_online(cfg));
        assert(acv::effective_60fps(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* OVCP (0x4F56) / OVCA (0x4F57) v1 competitive wire codec & agreed FPS tier lock (#50). */
        {
            acv::CompetitiveRoomRuleset rs;
            rs.allowed_fps_tiers = acv::kCompetitiveFps30; // Strict 30 Hz tournament room
            rs.rule_flags = acv::kCompetitiveDefaultRules;
            for (int i = 0; i < 20; ++i) rs.regulation_sha1[i] = static_cast<uint8_t>(0xA0 + i);
            uint8_t rs_blob[acv::kCompetitiveWireBlobLen] = {};
            assert(acv::encode_competitive_ruleset(rs, rs_blob));
            assert(rs_blob[0] == 'O' && rs_blob[1] == 'V' && rs_blob[2] == 'C' && rs_blob[3] == 'P');
            acv::CompetitiveRoomRuleset rs_dec;
            assert(acv::decode_competitive_ruleset(rs_blob, sizeof(rs_blob), rs_dec));
            assert(rs_dec.allowed_fps_tiers == acv::kCompetitiveFps30);
            assert(rs_dec.rule_flags == acv::kCompetitiveDefaultRules);
            assert(std::memcmp(rs_dec.regulation_sha1, rs.regulation_sha1, 20) == 0);

            /* 120 FPS bit (0x08) must be rejected by OVCP v1 encoder & decoder. */
            acv::CompetitiveRoomRuleset bad_rs = rs;
            bad_rs.allowed_fps_tiers = 0x08;
            assert(!acv::encode_competitive_ruleset(bad_rs, rs_blob));
            rs_blob[5] = 0x08;
            assert(!acv::decode_competitive_ruleset(rs_blob, sizeof(rs_blob), rs_dec));

            /* Applying 30 Hz room ruleset steps a 90 FPS user down to 30 FPS and locks FOV/Scan/Reticle. */
            cfg.fps_60 = true;
            cfg.fps_90 = true;
            cfg.fov_offset = 20;
            cfg.scan_tint = 3;
            cfg.reticle_style = acv::ReticleStyle::Crosshair;
            cfg.reticle_opacity = 80;
            acv::apply_competitive_room_ruleset(cfg, &rs);
            assert(acv::effective_target_fps(cfg) == 30);
            assert(!acv::effective_60fps(cfg));
            assert(acv::effective_fov_offset(cfg) == 0);
            assert(acv::effective_scan_tint(cfg) == 0);
            assert(acv::effective_reticle_opacity(cfg) == 0);

            auto att = acv::build_competitive_attestation(cfg, rs.regulation_sha1, false);
            assert(att.active_fps == 30 && att.fov_offset == 0 && att.scan_tint == 0 && !att.reticle_visible);
            uint8_t att_blob[acv::kCompetitiveWireBlobLen] = {};
            acv::encode_competitive_attestation(att, att_blob);
            assert(att_blob[0] == 'O' && att_blob[1] == 'V' && att_blob[2] == 'C' && att_blob[3] == 'A');
            acv::CompetitiveMemberAttestation att_dec;
            assert(acv::decode_competitive_attestation(att_blob, sizeof(att_blob), att_dec));
            assert(att_dec.active_fps == 30 && att_dec.fov_offset == 0 && att_dec.scan_tint == 0 && !att_dec.reticle_visible);
            assert(std::memcmp(att_dec.regulation_sha1, rs.regulation_sha1, 20) == 0);

            /* Applying 60 Hz-only room ruleset steps a 90 FPS user down to 60 FPS and a 30 FPS user up to 60 FPS. */
            rs.allowed_fps_tiers = acv::kCompetitiveFps60;
            acv::apply_competitive_room_ruleset(cfg, &rs);
            assert(acv::effective_target_fps(cfg) == 60);
            cfg.fps_60 = false;
            cfg.fps_90 = false;
            assert(acv::effective_target_fps(cfg) == 60);
            assert(acv::effective_60fps(cfg));

            /* Clearing ruleset restores user settings. */
            cfg.fps_60 = true;
            cfg.fps_90 = false;
            acv::apply_competitive_room_ruleset(cfg, nullptr);
            assert(!cfg.competitive_rules_locked);
            assert(acv::effective_fov_offset(cfg) == 20);
        }

        /* ReticleStyle::Off forces opacity 0; new reticle_style & overlay_pad_shortcut round-trip cleanly. */
        cfg.competitive_rules_locked = false;
        cfg.online_without_psnr = false;
        cfg.reticle_style = acv::ReticleStyle::Off;
        assert(acv::effective_reticle_opacity(cfg) == 0);
        cfg.reticle_style = acv::ReticleStyle::Crosshair;
        cfg.reticle_opacity = 0;
        assert(acv::effective_reticle_opacity(cfg) == 0);
        cfg.overlay_pad_shortcut = acv::OverlayPadShortcut::Off;
        assert(acv::config_save(cfg));
        acv::LauncherConfig cfg_rt;
        acv::config_init(cfg_rt, cfg.default_savedata_dir.c_str());
        assert(cfg_rt.reticle_style == acv::ReticleStyle::Crosshair);
        assert(cfg_rt.reticle_opacity == 0);
        assert(cfg_rt.scan_tint == 3);
        assert(cfg_rt.overlay_pad_shortcut == acv::OverlayPadShortcut::Off);
        assert(std::string(acv::reticle_style_label(acv::ReticleStyle::FcsBox)) == "FCS Box");
        assert(std::string(acv::overlay_pad_shortcut_label(acv::OverlayPadShortcut::HoldStartSelect)) == "Hold Start+Select");
    }
    /* Legacy sp_60fps_test INI key and ACV_SP_60FPS env alias remain backward-compatible;
     * explicit ACV_60FPS takes precedence over legacy ACV_SP_60FPS. */
    clear_net_env();
    {
        fs::path leg_dir = tmp / "legacy_fps" / "savedata";
        fs::create_directories(leg_dir);
        std::ofstream f(tmp / "legacy_fps" / "acv_launcher.ini");
        f << "sp_60fps_test=1\n";
        f.close();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, leg_dir.string().c_str());
        assert(cfg.fps_60);
        assert(acv::effective_60fps(cfg));
    }
    clear_net_env();
    setenv("ACV_SP_60FPS", "1", 1);
    {
        fs::path env_dir = tmp / "legacy_fps_env" / "savedata";
        fs::create_directories(env_dir);
        acv::LauncherConfig cfg;
        acv::config_init(cfg, env_dir.string().c_str());
        assert(cfg.fps_60);
    }
    setenv("ACV_60FPS", "0", 1);
    {
        fs::path env_dir = tmp / "legacy_fps_env" / "savedata";
        acv::LauncherConfig cfg;
        acv::config_init(cfg, env_dir.string().c_str());
        assert(!cfg.fps_60);
    }
    clear_net_env();
    /* Explicit CLI env overrides win over saved INI */
    setenv("RSX_SCALE", "150", 1);
    setenv("RSX_AA", "1", 1);
    setenv("RSX_OUTFILTER", "3", 1);
    setenv("RSX_ANISO", "8", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.rsx_scale == 150);
        assert(cfg.rsx_aa == 1);
        assert(cfg.rsx_outfilter == 3);
        assert(cfg.rsx_aniso == 8);
    }
    unsetenv("RSX_SCALE");
    unsetenv("RSX_AA");
    unsetenv("RSX_OUTFILTER");
    unsetenv("RSX_ANISO");

    std::printf("  [PASS] test_4k_filters_and_reticle_config\n");
}

static void test_steam_deck_gaming_mode_env(const fs::path& base)
{
    fs::path save_dir = base / "deck_gaming";
    fs::create_directories(save_dir);
    unsetenv("PAD_KEYBOARD_WITH_PAD");
    unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
    unsetenv("SteamGamepadUI");

    /* Desktop / normal session: never forces PAD_KEYBOARD_WITH_PAD */
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYBOARD_WITH_PAD") == g_set_env.end());
    }

    /* Gaming Mode (Gamescope): enables PAD_KEYBOARD_WITH_PAD=1 when kbm_enabled=true */
    setenv("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0", 1);
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env["PAD_KEYBOARD_WITH_PAD"] == "1");
    }

    /* Explicit user override PAD_KEYBOARD_WITH_PAD=0 is respected even in Gaming Mode */
    setenv("PAD_KEYBOARD_WITH_PAD", "0", 1);
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYBOARD_WITH_PAD") == g_set_env.end());
    }

    unsetenv("PAD_KEYBOARD_WITH_PAD");
    unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
    unsetenv("SteamGamepadUI");
    std::printf("  [PASS] test_steam_deck_gaming_mode_env\n");
}

static void test_five_modes_and_rpcn_credentials(const fs::path& base)
{
    clear_net_env();
    fs::path save_dir = base / "rpcntest" / "savedata";
    fs::create_directories(save_dir);

    /* 1. Four built-in presets + OVERED strict TLS + private rpcn_account.ini separation */
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.servers.size() == 4);
        assert(cfg.servers[0].mode == acv::NetMode::Offline);
        assert(cfg.servers[1].mode == acv::NetMode::Overed);
        assert(cfg.servers[2].mode == acv::NetMode::Independent);
        assert(cfg.servers[3].mode == acv::NetMode::Custom);

        cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
        cfg.rpcn_username = "EnkiduV";
        cfg.rpcn_password = "My Secret Pass! 99";
        cfg.rpcn_email = "enkidu@example.com";
        cfg.rpcn_token = "tok_abc123";
        cfg.fps_60 = true;
        assert(acv::effective_60fps(cfg)); // user-togglable in Online/OVERED mode by default
        assert(!acv::effective_90fps(cfg));
        assert(!acv::effective_120fps(cfg));
        assert(acv::effective_target_fps(cfg) == 60);
        assert(acv::effective_vblank_mhz(cfg) == 0);
        cfg.fps_90 = true;
        assert(acv::effective_90fps(cfg));
        assert(!acv::effective_120fps(cfg));
        assert(acv::effective_target_fps(cfg) == 90);
        assert(acv::effective_vblank_mhz(cfg) == 90000);
        assert(acv::build_bug_report_summary(cfg, "0.9.5-test", "Linux x86_64").find("FPS=90") != std::string::npos);
        cfg.fps_90 = false;
        cfg.fps_120 = true;
        assert(!acv::effective_120fps(cfg)); // 120 FPS (Unstable) is restricted to Offline Singleplayer only
        assert(acv::effective_90fps(cfg));   // Online sessions automatically cap 120 -> 90 FPS (Online Max)
        assert(acv::effective_target_fps(cfg) == 90);
        assert(acv::effective_vblank_mhz(cfg) == 90000);
        assert(acv::build_bug_report_summary(cfg, "0.9.5-test", "Linux x86_64").find("FPS=90") != std::string::npos);
        cfg.active_server_idx = static_cast<int>(acv::NetMode::Offline);
        assert(acv::effective_120fps(cfg)); // unlocked in Offline Singleplayer
        assert(!acv::effective_90fps(cfg));
        assert(acv::effective_target_fps(cfg) == 120);
        assert(acv::effective_vblank_mhz(cfg) == 120000);
        assert(acv::build_bug_report_summary(cfg, "0.9.5-test", "Linux x86_64").find("FPS=120") != std::string::npos);
        cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
        cfg.fps_120 = false;
        cfg.fps_90 = true;
        assert(acv::config_save(cfg));

        /* CRITICAL PRIVACY CHECK: acv_launcher.ini MUST NEVER contain RPCN password, email, or token! */
        std::ifstream ini_f(base / "rpcntest" / "acv_launcher.ini");
        std::string ini_txt((std::istreambuf_iterator<char>(ini_f)), std::istreambuf_iterator<char>());
        assert(ini_txt.find("net_mode=overed") != std::string::npos);
        assert(ini_txt.find("My Secret Pass! 99") == std::string::npos);
        assert(ini_txt.find("enkidu@example.com") == std::string::npos);
        assert(ini_txt.find("tok_abc123") == std::string::npos);
        assert(ini_txt.find("rpcn_password") == std::string::npos);

        /* Private file exists (0600 on POSIX) and reloads credentials cleanly */
        fs::path rpcn_ini = base / "rpcntest" / "rpcn_account.ini";
        assert(fs::is_regular_file(rpcn_ini));
#ifndef _WIN32
        struct stat st{};
        assert(stat(rpcn_ini.c_str(), &st) == 0);
        assert((st.st_mode & 0777) == 0600);
#endif
    }

    /* 2. Reload & verify OVERED env export (strict TLS, RPCN_* set, PSNR_SERVER cleared) */
    clear_net_env();
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Overed));
        assert(cfg.rpcn_username == "EnkiduV");
        assert(cfg.rpcn_password == "My Secret Pass! 99");
        assert(cfg.rpcn_email == "enkidu@example.com");
        assert(cfg.rpcn_token == "tok_abc123");
        const auto ep = acv::active_server_endpoint(cfg);
        assert(ep.mode == acv::NetMode::Overed);
        assert(ep.protocol == acv::ServerProtocol::Rpcn);
        assert(ep.host == "v.overed.link" && ep.port == 31313 && !ep.insecure_tls);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["RPCN_SERVER"] == "v.overed.link:31313");
        assert(g_set_env["RPCN_USERNAME"] == "EnkiduV");
        /* Secrets must NEVER be exported into OS process environ (in-memory C setter only). */
        assert(g_set_env["RPCN_PASSWORD"] == "");
        assert(g_set_env["RPCN_TOKEN"] == "");
        assert(g_set_env["RPCN_INSECURE_TLS"] == "0");
        assert(g_set_env["PSNR_SERVER"] == "");
        assert(g_set_env["PS3_NP_ONLINE_ID"] == "EnkiduV");
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* Switching to INDEPENDENT clears all RPCN_* secrets and sets PSNR_SERVER */
        cfg.active_server_idx = static_cast<int>(acv::NetMode::Independent);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["PSNR_SERVER"] == "v.overed.link:36100");
        assert(g_set_env["ACV_NET_MODE"] == "independent");
        assert(g_set_env["RPCN_SERVER"] == "");
        assert(g_set_env["RPCN_PASSWORD"] == "");
        assert(g_set_env["ACV_60FPS"] == "1");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* CUSTOM / LAN with RPCN auto-enables insecure_tls=1 for loopback/RFC1918 hosts */
        cfg.active_server_idx = static_cast<int>(acv::NetMode::Custom);
        cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
        cfg.custom_server_host = "127.0.0.1";
        cfg.custom_server_port = 31313;
        cfg.custom_insecure_tls = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["RPCN_SERVER"] == "127.0.0.1:31313");
        assert(g_set_env["RPCN_INSECURE_TLS"] == "1");

        /* Pointing CUSTOM / LAN at official v.overed.link must NEVER disable TLS verification */
        cfg.custom_server_host = "v.overed.link";
        cfg.custom_insecure_tls = true;
        assert(!acv::active_server_endpoint(cfg).insecure_tls);
        cfg.custom_insecure_tls = false;
        assert(!acv::validate_rpcn_token("bad\ntoken"));
        assert(acv::validate_rpcn_token("valid_tok-123"));
    }

    /* 3. Legacy v0.1 & v0.2 INI migration (unranked -> Independent, local -> Custom) */
    clear_net_env();
    {
        fs::path mig_dir = base / "mig_v01" / "savedata";
        fs::create_directories(mig_dir);
        fs::path ini = base / "mig_v01" / "acv_launcher.ini";

        /* v0.1.11 default v.overed.link:36100 -> INDEPENDENT (2) */
        { std::ofstream f(ini); f << "[launcher]\nactive_server_idx=1\ncustom_server_host=v.overed.link\ncustom_server_port=36100\ncheck_updates=1\n"; }
        {
            acv::LauncherConfig cfg;
            acv::config_init(cfg, mig_dir.string().c_str());
            assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Independent));
        }

        /* v0.2.1 net_mode=unranked -> INDEPENDENT (2) */
        { std::ofstream f(ini); f << "[launcher]\nnet_mode=unranked\nactive_server_idx=2\n"; }
        {
            acv::LauncherConfig cfg;
            acv::config_init(cfg, mig_dir.string().c_str());
            assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Independent));
        }

        /* v0.2.1 net_mode=local -> CUSTOM / LAN (3) preserving local_server_* fields */
        { std::ofstream f(ini); f << "[launcher]\nnet_mode=local\nactive_server_idx=3\nlocal_server_host=192.168.1.50\nlocal_server_port=31313\nlocal_server_proto=rpcn\n"; }
        {
            acv::LauncherConfig cfg;
            acv::config_init(cfg, mig_dir.string().c_str());
            assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Custom));
            assert(cfg.custom_server_host == "192.168.1.50");
            assert(cfg.custom_server_port == 31313);
            assert(cfg.custom_server_proto == acv::ServerProtocol::Rpcn);
            assert(acv::active_server_endpoint(cfg).insecure_tls);
        }

        /* v0.1.11 custom host -> CUSTOM (3) */
        { std::ofstream f(ini); f << "[launcher]\nactive_server_idx=1\ncustom_server_host=my.acv.example\ncustom_server_port=36199\ncheck_updates=1\n"; }
        {
            acv::LauncherConfig cfg;
            acv::config_init(cfg, mig_dir.string().c_str());
            assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Custom));
            assert(cfg.custom_server_host == "my.acv.example" && cfg.custom_server_port == 36199);
        }
    }

    /* 4. RPCN_SERVER env override picks OVERED when v.overed.link:31313, and custom-host
     * env credentials scope rpcn_cred_host in memory without persisting to rpcn_account.ini. */
    clear_net_env();
    setenv("RPCN_SERVER", "v.overed.link:31313", 1);
    setenv("RPCN_USERNAME", "EnvRaven", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Overed));
        assert(cfg.rpcn_username == "EnvRaven");
        assert(cfg.rpcn_env_creds);
    }
    clear_net_env();
    setenv("RPCN_SERVER", "127.0.0.1:31313", 1);
    setenv("RPCN_USERNAME", "LanRaven", 1);
    setenv("RPCN_PASSWORD", "TempPass123!", 1);
    {
        fs::path env_dir = save_dir.parent_path() / "env_cred_test" / "savedata";
        fs::create_directories(env_dir);
        acv::LauncherConfig cfg;
        acv::config_init(cfg, env_dir.string().c_str());
        assert(cfg.active_server_idx == static_cast<int>(acv::NetMode::Custom));
        assert(cfg.rpcn_cred_host == "127.0.0.1");
        assert(cfg.rpcn_env_creds);
        std::string serr;
        assert(acv::config_save(cfg, &serr));
        assert(!fs::exists(env_dir.parent_path() / "rpcn_account.ini"));
    }
    clear_net_env();
    std::printf("  [PASS] test_five_modes_and_rpcn_credentials\n");
}

static void test_virtual_keyboard_setting(const fs::path& tmp)
{
    fs::path gd = tmp / "vkb_gd";
    fs::path save_dir = gd / "savedata";
    fs::create_directories(save_dir);

    /* Default is Auto (Gamepad) */
    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    assert(cfg.virtual_keyboard == acv::VirtualKeyboardMode::Auto);
    assert(std::string(acv::virtual_keyboard_mode_label(acv::VirtualKeyboardMode::Auto)) == "Auto (Gamepad)");
    assert(std::string(acv::virtual_keyboard_mode_label(acv::VirtualKeyboardMode::AlwaysOn)) == "Always ON");
    assert(std::string(acv::virtual_keyboard_mode_label(acv::VirtualKeyboardMode::Off)) == "OFF");

    /* Round-trip AlwaysOn */
    cfg.virtual_keyboard = acv::VirtualKeyboardMode::AlwaysOn;
    std::string err;
    assert(acv::config_save(cfg, &err));
    {
        acv::LauncherConfig reloaded;
        acv::config_init(reloaded, save_dir.string().c_str());
        assert(reloaded.virtual_keyboard == acv::VirtualKeyboardMode::AlwaysOn);
    }

    /* Round-trip Off */
    cfg.virtual_keyboard = acv::VirtualKeyboardMode::Off;
    assert(acv::config_save(cfg, &err));
    {
        acv::LauncherConfig reloaded;
        acv::config_init(reloaded, save_dir.string().c_str());
        assert(reloaded.virtual_keyboard == acv::VirtualKeyboardMode::Off);
    }

    /* Round-trip Auto */
    cfg.virtual_keyboard = acv::VirtualKeyboardMode::Auto;
    assert(acv::config_save(cfg, &err));
    {
        acv::LauncherConfig reloaded;
        acv::config_init(reloaded, save_dir.string().c_str());
        assert(reloaded.virtual_keyboard == acv::VirtualKeyboardMode::Auto);
    }

    /* Invalid INI value falls back safely to Auto */
    {
        std::ofstream out(gd / "acv_launcher.ini");
        out << "virtual_keyboard=nonsense_value\n";
    }
    {
        acv::LauncherConfig reloaded;
        acv::config_init(reloaded, save_dir.string().c_str());
        assert(reloaded.virtual_keyboard == acv::VirtualKeyboardMode::Auto);
    }
    std::printf("  [PASS] test_virtual_keyboard_setting\n");
}

static void test_world_mode_config(const fs::path& tmp)
{
    clear_net_env();
    fs::path gd = tmp / "world_gd";
    fs::path save_dir = gd / "savedata";
    fs::create_directories(save_dir);

    /* Validator checks */
    std::string err;
    assert(acv::validate_world_pubkey_path("", &err));
    assert(acv::validate_world_pubkey_path("./world-keys/PublicKey.pem", &err));
    assert(acv::validate_world_pubkey_path("C:\\OveredV\\PublicKey.pem", &err));
    assert(!acv::validate_world_pubkey_path("bad\npath.pem", &err));
    assert(!acv::validate_world_pubkey_path(std::string(513, 'a'), &err));

    /* Defaults: World Mode OFF, 127.0.0.1:50017, empty pubkey */
    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    assert(!cfg.world_mode);
    assert(cfg.world_server_host == "127.0.0.1");
    assert(cfg.world_server_port == 50017);
    assert(cfg.world_pubkey_path.empty());
    assert(!cfg.user_world_override);

    /* INI round-trip */
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    cfg.world_mode = true;
    cfg.world_server_host = "world.lan";
    cfg.world_server_port = 50099;
    cfg.world_pubkey_path = "/tmp/world_public.pem";
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig cfg2;
    acv::config_init(cfg2, save_dir.string().c_str());
    assert(cfg2.world_mode);
    assert(cfg2.world_server_host == "world.lan");
    assert(cfg2.world_server_port == 50099);
    assert(cfg2.world_pubkey_path == "/tmp/world_public.pem");

    /* OVERED + world_mode=true -> official pinned builtin:overed */
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "v.overed.link:50017");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "builtin:overed");
    assert(g_set_env["ACV_LAUNCHER_WORLD"] == "1");

    /* OVERED + world_mode=false -> scrubbed */
    cfg2.world_mode = false;
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "");

    /* INDEPENDENT + world_mode=true -> ALWAYS scrubbed */
    cfg2.world_mode = true;
    cfg2.active_server_idx = static_cast<int>(acv::NetMode::Independent);
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "");

    /* OFFLINE + world_mode=true -> ALWAYS scrubbed */
    cfg2.active_server_idx = static_cast<int>(acv::NetMode::Offline);
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "");

    /* CUSTOM + world_mode=true + valid host/port/pubkey -> exported */
    cfg2.active_server_idx = static_cast<int>(acv::NetMode::Custom);
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "world.lan:50099");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "/tmp/world_public.pem");

    /* CUSTOM + world_mode=true + empty pubkey -> fail-closed scrubbed */
    cfg2.world_pubkey_path.clear();
    g_set_env.clear();
    acv::config_apply_env(cfg2);
    assert(g_set_env["ACV_WORLD_SERVER"] == "");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "");

    /* Explicit CLI ACV_WORLD_SERVER override (no ACV_LAUNCHER_WORLD) is preserved untouched */
    clear_net_env();
    setenv("ACV_WORLD_SERVER", "10.0.0.5:50017", 1);
    setenv("ACV_WORLD_PUBKEY", "/custom/cli.pem", 1);
    {
        acv::LauncherConfig cfg_cli;
        acv::config_init(cfg_cli, save_dir.string().c_str());
        assert(cfg_cli.user_world_override);
        g_set_env.clear();
        acv::config_apply_env(cfg_cli);
        assert(g_set_env.find("ACV_WORLD_SERVER") == g_set_env.end());
        assert(g_set_env.find("ACV_WORLD_PUBKEY") == g_set_env.end());
    }

    /* Launcher-owned ACV_WORLD_SERVER inherited across re-exec is NOT treated as user override */
    clear_net_env();
    setenv("ACV_WORLD_SERVER", "v.overed.link:50017", 1);
    setenv("ACV_WORLD_PUBKEY", "builtin:overed", 1);
    setenv("ACV_LAUNCHER_WORLD", "1", 1);
    {
        acv::LauncherConfig cfg_reexec;
        acv::config_init(cfg_reexec, save_dir.string().c_str());
        assert(!cfg_reexec.user_world_override);
        cfg_reexec.world_mode = false;
        g_set_env.clear();
        acv::config_apply_env(cfg_reexec);
        assert(g_set_env["ACV_WORLD_SERVER"] == "");
        assert(g_set_env["ACV_WORLD_PUBKEY"] == "");
    }
    clear_net_env();
    std::printf("  [PASS] test_world_mode_config\n");
}

static void write_synthetic_gprog(const fs::path& profile_dir, const std::string& pilot_ascii,
                                  uint32_t money_au, float playtime_sec)
{
    const fs::path sdir = profile_dir / "BLUS30516GAMEDAT0C8";
    fs::create_directories(sdir);
    std::vector<unsigned char> buf(0x38510u, 0u);
    for (size_t i = 0; i < pilot_ascii.size() && i < 31u; ++i) {
        buf[0x27728u + i * 2u]     = 0u;
        buf[0x27728u + i * 2u + 1] = static_cast<unsigned char>(pilot_ascii[i]);
    }
    buf[0x27768u] = static_cast<unsigned char>((money_au >> 24) & 0xFFu);
    buf[0x27769u] = static_cast<unsigned char>((money_au >> 16) & 0xFFu);
    buf[0x2776Au] = static_cast<unsigned char>((money_au >> 8)  & 0xFFu);
    buf[0x2776Bu] = static_cast<unsigned char>( money_au         & 0xFFu);
    uint32_t pt_bits = 0;
    std::memcpy(&pt_bits, &playtime_sec, sizeof(pt_bits));
    buf[0x27770u] = static_cast<unsigned char>((pt_bits >> 24) & 0xFFu);
    buf[0x27771u] = static_cast<unsigned char>((pt_bits >> 16) & 0xFFu);
    buf[0x27772u] = static_cast<unsigned char>((pt_bits >> 8)  & 0xFFu);
    buf[0x27773u] = static_cast<unsigned char>( pt_bits         & 0xFFu);
    std::ofstream out(sdir / "GPROG.DAT", std::ios::binary);
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

static void test_pilot_names_world_sync_and_ascii_ui(const fs::path& base)
{
    clear_net_env();
    fs::path gd = base / "pilot_ui_test";
    fs::path save_dir = gd / "savedata";
    fs::create_directories(save_dir);
    write_synthetic_gprog(save_dir, "Gilgamesh", 275890u, 2981.3f);

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());

    /* Every built-in server preset string MUST be pure printable ASCII (0x20..0x7E) so bitmap font never renders '??'. */
    for (const auto& srv : cfg.servers) {
        for (unsigned char c : srv.name) assert(c >= 0x20u && c <= 0x7Eu);
        for (unsigned char c : srv.note) assert(c >= 0x20u && c <= 0x7Eu);
    }

    /* Default profile is named by its in-game Pilot Name and initially NOT World-synced. */
    assert(!cfg.profiles.empty());
    assert(cfg.profiles[0].is_default);
    assert(cfg.profiles[0].has_save);
    assert(cfg.profiles[0].pilot_name == "Gilgamesh");
    assert(cfg.profiles[0].display_name == "Gilgamesh");
    assert(cfg.profiles[0].money_au == 275890u);
    assert(cfg.profiles[0].playtime_sec > 2980.0f && cfg.profiles[0].playtime_sec < 2982.0f);
    assert(!cfg.profiles[0].world_synced);

    /* Adding world_synced.marker marks the profile [WORLD]. */
    {
        std::ofstream mk(save_dir / "world_synced.marker");
        mk << "world_synced=1\n";
    }
    acv::profiles_refresh(cfg);
    assert(cfg.profiles[0].world_synced);

    /* Cloning a [WORLD] profile skips world_synced.marker & world_backups/ and creates a distinct pilot-named slot. */
    const std::string clone_id = acv::make_unique_profile_name(cfg, cfg.profiles[0].pilot_name, "_world");
    assert(clone_id == "Gilgamesh_world");
    std::string err;
    assert(acv::profile_clone(cfg, "default", clone_id, &err));
    assert(cfg.profiles.size() == 2);
    assert(cfg.profiles[1].id == "Gilgamesh_world");
    assert(cfg.profiles[1].pilot_name == "Gilgamesh");
    assert(cfg.profiles[1].display_name == "Gilgamesh (Gilgamesh_world)");
    assert(!cfg.profiles[1].world_synced);
    assert(acv::make_unique_profile_name(cfg, "Gilgamesh", "_world") == "Gilgamesh_world2");

    /* Explicit SteamDeck=1 defaults fresh config to gamepad + Steam Deck glyphs. */
    fs::path deck_save = base / "deck_explicit" / "savedata";
    fs::create_directories(deck_save);
    setenv("SteamDeck", "1", 1);
    assert(acv::is_steam_deck_env());
    {
        acv::LauncherConfig dcfg;
        acv::config_init(dcfg, deck_save.string().c_str());
        assert(!dcfg.kbm_enabled);
        assert(dcfg.button_glyphs == acv::ButtonGlyphMode::SteamDeck);
    }
    unsetenv("SteamDeck");

    std::printf("  [PASS] test_pilot_names_world_sync_and_ascii_ui\n");
}

static void test_mute_unfocused_and_bug_report_summary(const fs::path& base)
{
    clear_net_env();
    fs::path gd = base / "m3_test";
    fs::path save_dir = gd / "savedata";
    fs::create_directories(save_dir);
    write_synthetic_gprog(save_dir, "SecretPilotName", 123456u, 500.0f);

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    assert(!cfg.mute_unfocused);

    cfg.mute_unfocused = true;
    cfg.aspect_mode = 3; // 21:9
    cfg.fov_offset = 15;
    cfg.kbm_preset = 1; // AC6 Modern
    cfg.pad_keys_custom = "l1=f,r1=mouse5";
    cfg.zoom_sensitivity = 60;
    cfg.gyro_mode = 1; // Aim (Hold L2)
    cfg.gyro_sensitivity = 150;
    cfg.gyro_invert_y = true;
    cfg.rsx_scale = 200;
    cfg.rsx_aa = 2;
    cfg.rsx_outfilter = 2;
    cfg.rsx_aniso = 16;
    cfg.fps_60 = true;
    cfg.borderless = true;
    cfg.scan_tint = 1;
    cfg.screen_distortion = 2;
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Custom);
    cfg.custom_server_host = "secret-lan.home.internal";
    cfg.custom_server_port = 31313;
    cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
    cfg.world_mode = true;
    cfg.world_server_host = "10.20.30.40";
    cfg.world_pubkey_path = "/var/tmp/privateuser/keys/publickey.pem";
    cfg.online_id = "PrivateOnlineID";
    cfg.rpcn_username = "PrivateRpcnUser";
    cfg.rpcn_password = "SuperSecretPassword!";
    cfg.rpcn_email = "private@example.org";
    cfg.rpcn_token = "tok_secret_999";

    std::string err;
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig reloaded;
    acv::config_init(reloaded, save_dir.string().c_str());
    assert(reloaded.mute_unfocused);
    assert(reloaded.aspect_mode == 3);
    assert(reloaded.fov_offset == 15);
    assert(reloaded.kbm_preset == 1);
    assert(reloaded.pad_keys_custom == "l1=f,r1=mouse5");
    assert(reloaded.zoom_sensitivity == 60);
    assert(reloaded.gyro_mode == 1);
    assert(reloaded.gyro_sensitivity == 150);
    assert(reloaded.gyro_invert_y);
    g_set_env.clear();
    acv::config_apply_env(reloaded);
    assert(g_set_env["RSX_ASPECT"] == "21:9");
    assert(g_set_env["ACV_LAUNCHER_ASPECT"] == "1");
    assert(g_set_env["PAD_KEYS"].find("circle=v|backspace") != std::string::npos);
    assert(g_set_env["PAD_KEYS"].find(",l1=f,r1=mouse5") != std::string::npos);

    const std::string summary = acv::build_bug_report_summary(
        reloaded, "v0.2.6-beta", "Linux x86_64 (Desktop)");
    assert(!summary.empty());
    /* Must be pure printable ASCII + newlines */
    for (unsigned char c : summary) {
        assert(c == '\n' || (c >= 0x20u && c <= 0x7Eu));
    }
    /* Must include non-PII diagnostic fields (including distinct per-title version & maturity strings) */
    assert(summary.find("OveredV: v0.2.6-beta") != std::string::npos);
    assert(summary.find("Title: ACV v0.2.6-beta [BETA, BLUS30516 01.03]") != std::string::npos);
    assert(summary.find("ACVD v0.2.6-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);
    assert(summary.find("Platform: Linux x86_64 (Desktop)") != std::string::npos);
    {
        acv::LauncherConfig vd_cfg = reloaded;
        vd_cfg.save_title_is_acvd = true;
        const std::string vd_sum = acv::build_bug_report_summary(
            vd_cfg, "v0.9.13-beta", "Windows x86_64 (Desktop)");
        assert(vd_sum.find("OveredV: v0.9.13-beta") != std::string::npos);
        assert(vd_sum.find("Title: ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);
        assert(vd_sum.find("Catalog: ACV v0.9.13-beta [BETA, BLUS30516 01.03] ; ACVD v0.9.13-alpha [ALPHA, BLUS31194 01.02]") != std::string::npos);
    }
    assert(summary.find("1440p") != std::string::npos);
    assert(summary.find("Aspect=21:9") != std::string::npos);
    assert(summary.find("FOV=+15deg") != std::string::npos); // Togglable online by default
    assert(summary.find("AA=SMAA") != std::string::npos);
    assert(summary.find("Filter=FSR 1.0") != std::string::npos);
    assert(summary.find("AF=16x") != std::string::npos);
    assert(summary.find("FPS=60") != std::string::npos);     // Togglable online by default
    assert(summary.find("ScanTint=Subtle") != std::string::npos);
    assert(summary.find("MuteUnfocused=ON") != std::string::npos);
    assert(summary.find("Mode=CUSTOM") != std::string::npos);
    assert(summary.find("WorldMode=ON") != std::string::npos);
    assert(summary.find("SaveSlot=INDEP") != std::string::npos);

    /* Arming competitive_rules_locked enforces vanilla FOV and ScanTint in summary,
     * while keeping 60 FPS (with dynamic-dt physics parity) unlocked online. */
    {
        acv::LauncherConfig comp_cfg = reloaded;
        comp_cfg.competitive_rules_locked = true;
        const std::string comp_sum = acv::build_bug_report_summary(
            comp_cfg, "v0.2.6-beta", "Linux x86_64 (Desktop)");
        assert(comp_sum.find("FOV=+0deg") != std::string::npos);
        assert(comp_sum.find("FPS=60") != std::string::npos);
        assert(comp_sum.find("ScanTint=Vanilla") != std::string::npos);
    }

    /* PRIVACY INVARIANT: must NEVER leak hostnames, IPs, credentials, Online IDs, pilot names, or paths */
    assert(summary.find("secret-lan") == std::string::npos);
    assert(summary.find("10.20.30.40") == std::string::npos);
    assert(summary.find("privateuser") == std::string::npos);
    assert(summary.find("publickey.pem") == std::string::npos);
    assert(summary.find("PrivateOnlineID") == std::string::npos);
    assert(summary.find("PrivateRpcnUser") == std::string::npos);
    assert(summary.find("SuperSecretPassword") == std::string::npos);
    assert(summary.find("private@example.org") == std::string::npos);
    assert(summary.find("tok_secret_999") == std::string::npos);
    assert(summary.find("SecretPilotName") == std::string::npos);
    assert(summary.find(save_dir.string()) == std::string::npos);

    std::printf("  [PASS] test_mute_unfocused_and_bug_report_summary\n");
}

static void test_world_account_saves(const fs::path& base)
{
    clear_net_env();
    const fs::path root = base / "account_saves" / "savedata";
    fs::create_directories(root);
    acv::LauncherConfig cfg;
    acv::config_init(cfg, root.string().c_str());
    auto scan = [&]() { acv::profiles_refresh(cfg); return cfg.profiles[0]; };
    auto marker = root / "world_synced.marker";
    { std::ofstream f(marker); }
    assert(scan().world_synced && scan().world_account.empty());
    { std::ofstream f(marker); f << "world_synced=1\n world_account = Raven \r\nworld_host= V.OVERED.LINK \r\n"; }
    auto p = scan();
    assert(p.world_account == "Raven" && p.world_host == "v.overed.link");
    assert(acv::format_profile_save_badge(p) == "WORLD: Raven");
    assert(acv::write_profile_world_marker(root.string(), "", ""));
    assert(scan().world_account == "Raven" && scan().world_host == "v.overed.link");
    assert(!acv::write_profile_world_marker(root.string(), "bad\nname", ""));
    assert(!acv::write_profile_world_marker(root.string(), "", "bad/host"));
    { std::ofstream f(marker); f << "world_account=bad/name\nworld_host=bad/host\n"; }
    assert(scan().world_account.empty() && scan().world_host.empty());
    { std::ofstream f(marker); f << std::string(4096, 'x') << "\nworld_account=Hidden\n"; }
    assert(scan().world_account.empty());
#ifndef _WIN32
    fs::remove(marker);
    fs::create_symlink(root / "absent", marker);
    assert(!acv::write_profile_world_marker(root.string(), "Raven", "v.overed.link"));
    assert(!scan().world_synced);
    fs::remove(marker);
    const auto link = root.parent_path() / "link";
    fs::create_directory_symlink(root, link);
    assert(!acv::write_profile_world_marker(link.string(), "Raven", ""));
#endif
    fs::remove(marker);
    fs::create_directories(root / "world_backups");
    { std::ofstream f(root / "world_backups" / "old.dat"); f << "backup"; }
    assert(scan().world_synced && scan().world_account.empty());
    assert(acv::write_profile_world_marker(root.string(), "Raven", "V.OVERED.LINK"));
    write_synthetic_gprog(root, "Pilot", 1, 1.0f);
    acv::profiles_refresh(cfg);
    assert(acv::profile_clone(cfg, "default", "Clean"));
    const auto& clone = cfg.profiles[1];
    assert(clone.has_save && !clone.world_synced && clone.world_account.empty() && clone.world_host.empty());
    assert(!fs::exists(fs::path(clone.path) / "world_backups"));
    assert(!fs::exists(fs::path(clone.path) / "world_synced.marker"));
    assert(acv::format_profile_save_badge(clone) == "INDEP");
    acv::SaveProfileInfo empty;
    assert(acv::format_profile_save_badge(empty).empty());
    empty.world_synced = true;
    assert(acv::format_profile_save_badge(empty) == "WORLD");

    using K = acv::WorldSaveGuardKind;
    cfg.active_server_idx = 1;
    cfg.world_mode = true;
    cfg.rpcn_username = "rAvEn";
    cfg.active_profile = "Clean";
    auto guard = [&]() { return acv::evaluate_world_save_launch_guard(cfg); };
    assert(guard().kind == K::SwitchToExistingWorldSave);
    assert(guard().existing_world_profile_id == "default");
    assert(!guard().existing_world_profile_name.empty());
    cfg.profiles[1].world_synced = true; // Legacy cannot bypass duplicate enforcement.
    assert(guard().kind == K::SwitchToExistingWorldSave);
    cfg.profiles[1].world_account = "OtherPilot";
    assert(guard().kind == K::ForeignWorldSave);
    assert(guard().existing_world_profile_id == "default");
    {
        std::string saved_user = cfg.rpcn_username;
        cfg.rpcn_username.clear();
        assert(guard().kind == K::ForeignWorldSave);
        cfg.rpcn_username = saved_user;
    }
    assert(acv::auto_select_world_profile_for_account(cfg));
    assert(!acv::auto_select_world_profile_for_account(cfg));
    assert(guard().kind == K::Allow);
    assert(guard().active_account == "rAvEn" && guard().save_bound_account == "Raven");
    assert(guard().active_world_host == "v.overed.link" && guard().active_profile_has_save);
    const auto summary = acv::build_bug_report_summary(cfg, "test");
    assert(summary.find("SaveSlot=WORLD") != std::string::npos);
    assert(summary.find("Raven") == std::string::npos && summary.find("rAvEn") == std::string::npos);
    cfg.rpcn_username = "NewPilot";
    cfg.rpcn_verified = true;
    cfg.active_profile = "Clean";
    cfg.profiles[1].world_synced = false;
    cfg.profiles[1].world_account.clear();
    // Existing [INDEP] save must trigger FirstBindFromIndep so isolated World slot modal is offered.
    assert(guard().kind == K::FirstBindFromIndep && guard().active_profile_has_save);
    // Empty profile needs no scary overwrite modal — allows auto-isolating into a clean World slot.
    cfg.profiles[1].has_save = false;
    assert(guard().kind == K::Allow && !guard().active_profile_has_save);
    cfg.rpcn_verified = false;
    assert(guard().kind == K::Allow);
    cfg.profiles[1].has_save = true;
    assert(guard().kind == K::FirstBindFromIndep);
    cfg.profiles[1].world_synced = true;
    assert(guard().kind == K::Allow);
    cfg.active_profile = "default";
    cfg.world_mode = false;
    assert(guard().kind == K::Allow && !acv::auto_select_world_profile_for_account(cfg));
    acv::config_apply_env(cfg);
    assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
    cfg.world_mode = true;
    for (int mode : {0, 2}) {
        cfg.active_server_idx = mode;
        assert(guard().kind == K::Allow && !acv::auto_select_world_profile_for_account(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
    }
    cfg.active_server_idx = 3;
    cfg.world_server_host = "CUSTOM.EXAMPLE";
    cfg.custom_server_proto = acv::ServerProtocol::Psnr;
    cfg.online_id = "PsnPilot";
    assert(acv::active_world_account(cfg) == "PsnPilot");
    assert(acv::active_world_host(cfg) == "custom.example");
    acv::config_apply_env(cfg);
    assert(g_set_env["ACV_WORLD_ACCOUNT"] == "PsnPilot");
    cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
    acv::config_apply_env(cfg);
    assert(g_set_env["ACV_WORLD_ACCOUNT"] == "NewPilot");
    cfg.rpcn_username = "invalid/name";
    acv::config_apply_env(cfg);
    assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
    assert(acv::find_world_profile_for_account(cfg, "RAVEN", "other.host") == -1);
    assert(acv::find_world_profile_for_account(cfg, "RAVEN", "V.OVERED.LINK") == 0);
    // Same account on a different World host must trigger ForeignWorldSave (never silent Allow).
    cfg.active_server_idx = 3;
    cfg.custom_server_proto = acv::ServerProtocol::Rpcn;
    cfg.world_mode = true;
    cfg.rpcn_username = "Raven";
    cfg.world_server_host = "other.host";
    cfg.active_profile = "default";
    assert(guard().kind == K::ForeignWorldSave);
    cfg.profiles[0].world_host.clear();
    assert(acv::find_world_profile_for_account(cfg, "RAVEN", "other.host") == 0);

    // Verify isolated World slot creation never touches default + default reset backs up before clearing.
    {
        cfg.active_server_idx = 1;
        cfg.world_mode = true;
        cfg.rpcn_username = "IsoPilot";
        cfg.rpcn_verified = true;
        cfg.active_profile = "default";
        std::string iso_id, iso_err;
        assert(acv::ensure_isolated_world_profile(cfg, "", &iso_id, &iso_err));
        assert(iso_id == "world_IsoPilot");
        assert(cfg.active_profile == iso_id);
        assert(acv::find_world_profile_for_account(cfg, "IsoPilot", "v.overed.link") >= 0);
        // Second call reuses the exact same isolated slot.
        std::string iso_id2;
        assert(acv::ensure_isolated_world_profile(cfg, "", &iso_id2, &iso_err));
        assert(iso_id2 == iso_id);

        // Resetting default creates a safety backup and clears save & World binding cleanly.
        std::string bkp_path, rst_err;
        assert(acv::profile_reset_default(cfg, true, &bkp_path, &rst_err));
        assert(!bkp_path.empty() && fs::is_directory(bkp_path));
        assert(!cfg.profiles[0].has_save && !cfg.profiles[0].world_synced);
    }
    std::printf("  [PASS] test_world_account_saves\n");
}

static void test_portable_paths(const fs::path& base)
{
    acv::DataDirInputs in;
    in.app_dir = "/app"; in.standard_dir = "/standard"; in.appimage_home_dir = "/app.home/OveredV";
    in.portable_cli = in.portable_txt = in.legacy_sibling = true;
    // Every portable tier must fall back immediately, never try a lower portable tier.
    in.portable_target_writable = false;
    for (int tier = 0; tier < 4; ++tier) {
        auto ro = in;
        ro.portable_cli = tier == 0;
        ro.portable_txt = tier <= 1;
        if (tier == 3) ro.appimage_home_dir.clear();
        const auto result = acv::resolve_data_dir_precedence(ro);
        assert(result.portable_fallback && result.data_dir == "/standard");
    }
    in.portable_target_writable = true;
    in.env_override = "/override";
    assert(acv::resolve_data_dir_precedence(in).data_dir == "/override");
    in.env_override.clear();
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "cli");
    in.portable_cli = false;
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "portable_txt");
    in.portable_txt = false;
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "appimage_home");
    in.appimage_home_dir.clear();
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "legacy_sibling");
    in.portable_target_writable = false;
    auto fallback = acv::resolve_data_dir_precedence(in);
    assert(fallback.portable_fallback && !fallback.is_portable && fallback.data_dir == "/standard");
    in.legacy_sibling = false;
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "standard");
    in.custom_override_dir = "/custom/overedv";
    in.custom_target_writable = true;
    auto custom_ok = acv::resolve_data_dir_precedence(in);
    assert(custom_ok.portable_mode == "custom" && custom_ok.is_custom_data_dir && custom_ok.data_dir == "/custom/overedv");
    in.custom_target_writable = false;
    auto custom_ro = acv::resolve_data_dir_precedence(in);
    assert(custom_ro.portable_mode == "standard" && custom_ro.custom_dir_fallback && custom_ro.data_dir == "/standard");
    // Portable mode must still beat custom_override_dir
    in.custom_target_writable = true;
    in.portable_txt = true;
    in.portable_target_writable = true;
    assert(acv::resolve_data_dir_precedence(in).portable_mode == "portable_txt");
    in.portable_txt = false;
    in.custom_override_dir.clear();
    in.env_override = "/explicit";
    assert(acv::resolve_data_dir_precedence(in).data_dir == "/explicit");
    const fs::path app = base / "portable";
    fs::create_directories(app / "gamedata/savedata");
    { std::ofstream save(app / "gamedata/savedata/save"); save << "keep"; }
    std::string err;
    assert(!acv::set_portable_mode_sentinel("", true, &err));
    assert(!acv::is_directory_writable_probe((app / "missing").string()));
    assert(acv::set_portable_mode_sentinel(app.string(), true, &err));
    assert(fs::is_regular_file(app / "portable.txt"));
    setenv("OVEREDV_APP_DIR", app.string().c_str(), 1);
    setenv("OVEREDV_DATA_DIR", app.string().c_str(), 1);
    setenv("OVEREDV_PORTABLE_MODE", "portable_txt", 1);
    acv::LauncherConfig cfg;
    acv::config_init(cfg, nullptr);
    auto paths = acv::resolve_active_paths(cfg);
    assert(paths.data_dir == app.string() && paths.is_portable && paths.portable_txt_present && paths.portable_dir_writable);
    assert(fs::path(paths.savedata_dir) == app / "gamedata/savedata");
    assert(fs::path(paths.profiles_dir) == app / "gamedata/profiles");
    assert(fs::path(paths.config_dir) == app / "gamedata");
    assert(fs::path(paths.log_path) == app / "overedv.log");
    assert(fs::path(paths.prev_log_path) == app / "overedv.prev.log");
    assert(acv::set_portable_mode_sentinel(app.string(), false, &err));
    assert(acv::set_portable_mode_sentinel(app.string(), false, &err));
    assert(!fs::exists(app / "portable.txt") && fs::exists(app / "gamedata/savedata/save"));
#ifndef _WIN32
    fs::create_directory_symlink(app, base / "portable-link");
    assert(!acv::is_directory_writable_probe((base / "portable-link").string()));
    fs::create_symlink(app / "gamedata/savedata/save", app / "portable.txt");
    assert(acv::set_portable_mode_sentinel(app.string(), true, &err));
    assert(!fs::is_symlink(app / "portable.txt"));
    assert(acv::set_portable_mode_sentinel(app.string(), false, &err));
#endif
    unsetenv("OVEREDV_APP_DIR"); unsetenv("OVEREDV_DATA_DIR"); unsetenv("OVEREDV_PORTABLE_MODE");
    std::printf("  [PASS] test_portable_paths\n");
}

void test_custom_control_schemes_and_pad_map(const fs::path& tmp)
{
    const fs::path sd = tmp / "schemes_sd";
    fs::create_directories(sd);
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    unsetenv("PAD_MAP");
    unsetenv("ACV_LAUNCHER_PAD_MAP");

    acv::LauncherConfig cfg;
    acv::config_init(cfg, sd.string().c_str());
    assert(cfg.control_schemes.size() == 3);
    assert(cfg.control_schemes[0].id == "builtin:classic" && cfg.control_schemes[0].builtin);
    assert(cfg.control_schemes[1].id == "builtin:ac6" && cfg.control_schemes[1].builtin);
    assert(cfg.control_schemes[2].id == "builtin:ijkl" && cfg.control_schemes[2].builtin);

    /* Built-in presets reject rename/delete */
    std::string err;
    assert(!acv::control_scheme_rename(cfg, "builtin:classic", "Hacked", &err));
    assert(!acv::control_scheme_delete(cfg, "builtin:classic", &err));

    /* Auto-clone on edit protects built-in presets */
    assert(acv::control_scheme_select(cfg, "builtin:ijkl"));
    const int editable = acv::control_scheme_ensure_editable(cfg, &err);
    assert(editable == 3 && !cfg.control_schemes[3].builtin);
    assert(cfg.control_schemes[3].base_preset == 2);
    cfg.control_schemes[3].pad_keys_overrides = acv::set_custom_pad_key("", "r2", "mouse4");
    cfg.control_schemes[3].pad_map = acv::set_pad_map_binding("", "l2", "l1");
    acv::control_scheme_sync_legacy_fields(cfg);

    /* Create + clone + rename + save + reload round-trip */
    assert(acv::control_scheme_clone(cfg, cfg.active_control_scheme, "Sniper Left", &err));
    assert(acv::control_scheme_rename(cfg, cfg.active_control_scheme, "Sniper Pro", &err));
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig reloaded;
    acv::config_init(reloaded, sd.string().c_str());
    assert(reloaded.control_schemes.size() == 5);
    const auto& act = acv::active_control_scheme_const(reloaded);
    assert(!act.builtin && act.name == "Sniper Pro" && act.base_preset == 2);
    assert(act.pad_keys_overrides == "r2=mouse4");
    assert(act.pad_map == "l2=l1");
    assert(acv::effective_pad_map_for_config(reloaded) == "l2=l1");
    assert(acv::effective_pad_keys_for_config(reloaded).find("ls_up=i") != std::string::npos);
    assert(acv::effective_pad_keys_for_config(reloaded).find("r2=mouse4") != std::string::npos);

    /* config_apply_env exports PAD_MAP + sentinel unless explicit user PAD_MAP override is set */
    acv::config_apply_env(reloaded);
    assert(std::getenv("PAD_MAP") && std::string(std::getenv("PAD_MAP")) == "l2=l1");
    assert(std::getenv("ACV_LAUNCHER_PAD_MAP") && std::string(std::getenv("ACV_LAUNCHER_PAD_MAP")) == "1");

    /* Delete active custom scheme falls back cleanly to builtin:classic */
    assert(acv::control_scheme_delete(reloaded, act.id, &err));
    assert(reloaded.active_control_scheme == "builtin:classic");

    /* Explicit CLI PAD_MAP override is preserved across config_init + config_apply_env */
    unsetenv("ACV_LAUNCHER_PAD_MAP");
    setenv("PAD_MAP", "cross=circle,circle=cross", 1);
    acv::LauncherConfig cli_cfg;
    acv::config_init(cli_cfg, sd.string().c_str());
    assert(cli_cfg.user_pad_map_override);
    acv::config_apply_env(cli_cfg);
    assert(std::string(std::getenv("PAD_MAP")) == "cross=circle,circle=cross");

    /* Legacy v0.2.x INI without active_control_scheme migrates pad_keys_custom cleanly */
    unsetenv("PAD_MAP");
    unsetenv("ACV_LAUNCHER_PAD_MAP");
    const fs::path leg_sd = tmp / "legacy_schemes_sd";
    fs::create_directories(leg_sd);
    acv::LauncherConfig leg;
    acv::config_init(leg, leg_sd.string().c_str());
    {
        std::ofstream f(leg.ini_path);
        f << "[launcher]\nkbm_enabled=1\nkbm_preset=ac6\npad_keys_custom=l1=f,r1=mouse5\n";
    }
    acv::LauncherConfig leg2;
    acv::config_init(leg2, leg_sd.string().c_str());
    assert(leg2.active_control_scheme == "custom");
    assert(acv::active_control_scheme_const(leg2).base_preset == 1);
    assert(acv::active_control_scheme_const(leg2).pad_keys_overrides == "l1=f,r1=mouse5");

    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    unsetenv("PAD_MAP");
    unsetenv("ACV_LAUNCHER_PAD_MAP");
    std::printf("  [PASS] test_custom_control_schemes_and_pad_map\n");
}

static std::string read_text_file(const std::string& path)
{
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void test_display_and_graphics_settings(const fs::path& tmp)
{
    clear_net_env();
    unsetenv("SteamDeck");
    unsetenv("STEAM_DECK");
    unsetenv("SteamGamepadUI");
    unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
    const bool host_is_deck = acv::is_steam_deck_env(); /* real Deck hardware running the tests */

    /* Validators and labels */
    assert(acv::valid_window_mode(0) && acv::valid_window_mode(2));
    assert(!acv::valid_window_mode(-1) && !acv::valid_window_mode(3));
    assert(acv::valid_display_index(-1) && acv::valid_display_index(0) && acv::valid_display_index(15));
    assert(!acv::valid_display_index(-2) && !acv::valid_display_index(16));
    assert(acv::valid_shadow_scale(50) && acv::valid_shadow_scale(100) && acv::valid_shadow_scale(200));
    assert(!acv::valid_shadow_scale(0) && !acv::valid_shadow_scale(150) && !acv::valid_shadow_scale(400));
    assert(acv::valid_mip_bias(-100) && acv::valid_mip_bias(-25) && acv::valid_mip_bias(0) &&
           acv::valid_mip_bias(50) && acv::valid_mip_bias(100));
    assert(!acv::valid_mip_bias(-125) && !acv::valid_mip_bias(10) && !acv::valid_mip_bias(101));
    assert(acv::valid_graphics_preset(0) && acv::valid_graphics_preset(3) && !acv::valid_graphics_preset(4));
    assert(std::string(acv::window_mode_label(0)) == "Windowed");
    assert(std::string(acv::window_mode_label(1)) == "Borderless");
    assert(std::string(acv::window_mode_label(2)) == "Fullscreen");
    assert(std::string(acv::graphics_preset_label(0)) == "Steam Deck");
    assert(std::string(acv::graphics_preset_label(1)) == "Balanced");
    assert(std::string(acv::graphics_preset_label(2)) == "High");
    assert(std::string(acv::graphics_preset_label(3)) == "Custom");
    assert(std::string(acv::shadow_scale_label(50)) == "50%");
    assert(std::string(acv::shadow_scale_label(200)) == "200%");
    assert(acv::mip_bias_label(0) == "0.00");
    assert(acv::mip_bias_label(50) == "+0.50");
    assert(acv::mip_bias_label(-25) == "-0.25");
    assert(acv::mip_bias_label(-100) == "-1.00");
    assert(acv::display_index_label(-1) == "Auto");
    assert(acv::display_index_label(1) == "2");

    /* Presets: apply + detect */
    {
        acv::LauncherConfig c;
        assert(c.window_mode == 0 && c.display_index == -1 && c.vsync == 1);
        assert(c.shadow_scale == 100 && c.mip_bias == 0);
        acv::apply_graphics_preset(c, acv::kGraphicsPresetSteamDeck);
        assert(c.graphics_preset == 0 && c.rsx_aniso == 4 && c.shadow_scale == 100 && c.mip_bias == 50);
        assert(acv::detect_graphics_preset(c) == 0);
        acv::apply_graphics_preset(c, acv::kGraphicsPresetBalanced);
        assert(c.graphics_preset == 1 && c.rsx_aniso == 8 && c.shadow_scale == 100 && c.mip_bias == 0);
        assert(acv::detect_graphics_preset(c) == 1);
        acv::apply_graphics_preset(c, acv::kGraphicsPresetHigh);
        assert(c.graphics_preset == 2 && c.rsx_aniso == 16 && c.shadow_scale == 200 && c.mip_bias == -50);
        assert(acv::detect_graphics_preset(c) == 2);
        /* Custom keeps the individual values */
        acv::apply_graphics_preset(c, acv::kGraphicsPresetCustom);
        assert(c.graphics_preset == 3 && c.rsx_aniso == 16 && c.shadow_scale == 200 && c.mip_bias == -50);
        c.mip_bias = 25;
        assert(acv::detect_graphics_preset(c) == acv::kGraphicsPresetCustom);
        acv::apply_graphics_preset(c, 99);
        assert(c.graphics_preset == 3 && c.mip_bias == 25);
    }

    /* Window mode <-> legacy borderless mirror */
    {
        acv::LauncherConfig c;
        acv::config_set_window_mode(c, 2);
        assert(c.window_mode == 2 && c.borderless && acv::config_window_mode(c) == 2);
        acv::config_set_window_mode(c, 7);
        assert(c.window_mode == 2);
        c.borderless = false; /* legacy code toggled the bool only */
        assert(acv::config_window_mode(c) == 0);
        acv::config_set_window_mode(c, 0);
        c.borderless = true;
        assert(acv::config_window_mode(c) == 1);
    }

    /* Fresh config: Balanced preset on desktop (Steam Deck preset on Deck hardware) */
    fs::path save_dir = tmp / "gfxtest" / "savedata";
    fs::create_directories(save_dir);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        const int want = host_is_deck && cfg.graphics_preset == 0 ? 0 : 1;
        assert(cfg.graphics_preset == want);
        assert(acv::detect_graphics_preset(cfg) == want);
        assert(cfg.window_mode == 0 && !cfg.borderless);
        assert(cfg.display_index == -1 && cfg.vsync == 1);

        /* Round trip of every new key */
        acv::config_set_window_mode(cfg, 2);
        cfg.display_index = 1;
        cfg.vsync = 0;
        acv::apply_graphics_preset(cfg, acv::kGraphicsPresetHigh);
        assert(acv::config_save(cfg));
        const std::string ini = read_text_file(cfg.ini_path);
        assert(ini.find("window_mode=fullscreen\n") != std::string::npos);
        assert(ini.find("borderless=1\n") != std::string::npos); /* backward compat */
        assert(ini.find("display_index=1\n") != std::string::npos);
        assert(ini.find("vsync=0\n") != std::string::npos);
        assert(ini.find("graphics_preset=high\n") != std::string::npos);
        assert(ini.find("shadow_scale=200\n") != std::string::npos);
        assert(ini.find("mip_bias=-50\n") != std::string::npos);
    }
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.window_mode == 2 && cfg.borderless);
        assert(cfg.display_index == 1);
        assert(cfg.vsync == 0);
        assert(cfg.graphics_preset == acv::kGraphicsPresetHigh);
        assert(cfg.rsx_aniso == 16 && cfg.shadow_scale == 200 && cfg.mip_bias == -50);
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_VSYNC"] == "0");
        assert(g_set_env["RSX_DISPLAY"] == "1");
        assert(g_set_env["RSX_WINDOW_MODE"] == (host_is_deck ? "1" : "2"));
        assert(g_set_env["RSX_SHADOW_SCALE"] == "200");
        assert(g_set_env["RSX_MIP_BIAS"] == "-50");
        assert(g_set_env["RSX_ANISO"] == "16");
        assert(g_set_env["ACV_LAUNCHER_GFX"] == "1");

        /* Launcher-owned exports are not read back as CLI overrides: the INI stays authoritative. */
        cfg.vsync = 1;
        cfg.display_index = -1;
        acv::config_set_window_mode(cfg, 1);
        cfg.mip_bias = 75; /* hand-tuned: preset becomes Custom on save */
        assert(acv::config_save(cfg));
        assert(read_text_file(cfg.ini_path).find("graphics_preset=custom\n") != std::string::npos);
        acv::LauncherConfig re;
        acv::config_init(re, save_dir.string().c_str());
        assert(re.vsync == 1 && re.display_index == -1 && re.window_mode == 1 && re.borderless);
        assert(re.graphics_preset == acv::kGraphicsPresetCustom);
        assert(re.rsx_aniso == 16 && re.shadow_scale == 200 && re.mip_bias == 75);
    }
    clear_net_env();

    /* Explicit CLI env overrides (no launcher sentinel) win over the INI; preset -> Custom */
    setenv("RSX_SHADOW_SCALE", "50", 1);
    setenv("RSX_MIP_BIAS", "-25", 1);
    setenv("RSX_VSYNC", "0", 1);
    setenv("RSX_DISPLAY", "3", 1);
    setenv("RSX_WINDOW_MODE", "0", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.shadow_scale == 50 && cfg.mip_bias == -25);
        assert(cfg.vsync == 0 && cfg.display_index == 3);
        assert(cfg.window_mode == 0 && !cfg.borderless);
        assert(cfg.graphics_preset == acv::kGraphicsPresetCustom);
    }
    /* Invalid env values are ignored */
    setenv("RSX_SHADOW_SCALE", "75", 1);
    setenv("RSX_MIP_BIAS", "30", 1);
    setenv("RSX_DISPLAY", "99", 1);
    setenv("RSX_WINDOW_MODE", "5", 1);
    unsetenv("RSX_VSYNC");
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.shadow_scale == 200 && cfg.mip_bias == 75);
        assert(cfg.display_index == -1 && cfg.window_mode == 1);
    }
    clear_net_env();

    /* RSX_VSYNC=2..4 (hold n refreshes) survives while VSync is On, and Off still wins */
    setenv("RSX_VSYNC", "3", 1);
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.vsync == 1);
        acv::config_apply_env(cfg);
        assert(g_set_env.find("RSX_VSYNC") == g_set_env.end());
        assert(std::string(getenv("RSX_VSYNC")) == "3");
        cfg.vsync = 0;
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_VSYNC"] == "0");
    }
    clear_net_env();

    /* Legacy INI: only `borderless`, no window_mode / preset keys */
    auto write_ini = [&](const fs::path& dir, const char* body) {
        fs::create_directories(dir);
        acv::LauncherConfig probe;
        acv::config_init(probe, dir.string().c_str());
        std::ofstream f(probe.ini_path);
        f << body;
    };
    {
        fs::path d = tmp / "gfx_legacy1" / "savedata";
        write_ini(d, "[launcher]\nborderless=1\nrsx_aniso=16\n");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.borderless && cfg.window_mode == 1);
        /* Pre-preset INI keeps its own values: neutral shadow / LOD, labelled Custom */
        assert(cfg.rsx_aniso == 16 && cfg.shadow_scale == 100 && cfg.mip_bias == 0);
        assert(cfg.graphics_preset == acv::kGraphicsPresetCustom);
        /* Saving migrates: both keys written */
        assert(acv::config_save(cfg));
        const std::string ini = read_text_file(cfg.ini_path);
        assert(ini.find("window_mode=borderless\n") != std::string::npos);
        assert(ini.find("borderless=1\n") != std::string::npos);
    }
    {
        fs::path d = tmp / "gfx_legacy0" / "savedata";
        write_ini(d, "[launcher]\nborderless=0\nrsx_aniso=8\n");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(!cfg.borderless && cfg.window_mode == 0);
        assert(cfg.graphics_preset == acv::kGraphicsPresetBalanced); /* aniso 8 + neutral == Balanced */
    }
    /* window_mode wins over a contradicting borderless key, in either order; numeric form accepted */
    {
        fs::path d = tmp / "gfx_both" / "savedata";
        write_ini(d, "[launcher]\nwindow_mode=2\nborderless=0\n");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.window_mode == 2 && cfg.borderless);
        write_ini(d, "[launcher]\nborderless=1\nwindow_mode=windowed\n");
        acv::LauncherConfig cfg2;
        acv::config_init(cfg2, d.string().c_str());
        assert(cfg2.window_mode == 0 && !cfg2.borderless);
    }
    /* Invalid INI values fall back to defaults; a named preset overrides stale values */
    {
        fs::path d = tmp / "gfx_bad" / "savedata";
        write_ini(d, "[launcher]\nwindow_mode=sideways\ndisplay_index=42\nvsync=maybe\n"
                     "shadow_scale=300\nmip_bias=33\ngraphics_preset=ultra\n");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.window_mode == 0 && !cfg.borderless);
        assert(cfg.display_index == -1 && cfg.vsync == 1);
        assert(cfg.shadow_scale == 100 && cfg.mip_bias == 0);
        write_ini(d, "[launcher]\ngraphics_preset=high\nrsx_aniso=4\nshadow_scale=50\ndisplay_index=auto\nvsync=off\n");
        acv::LauncherConfig cfg2;
        acv::config_init(cfg2, d.string().c_str());
        assert(cfg2.graphics_preset == acv::kGraphicsPresetHigh);
        assert(cfg2.rsx_aniso == 16 && cfg2.shadow_scale == 200 && cfg2.mip_bias == -50);
        assert(cfg2.display_index == -1 && cfg2.vsync == 0);
    }
    /* Legacy code path: only cfg.borderless toggled before a save */
    {
        fs::path d = tmp / "gfx_toggle" / "savedata";
        fs::create_directories(d);
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        cfg.borderless = true;
        assert(acv::config_save(cfg));
        acv::LauncherConfig re;
        acv::config_init(re, d.string().c_str());
        assert(re.window_mode == 1 && re.borderless);
    }

    /* Explicit Steam Deck: Deck preset by default, exclusive fullscreen maps to borderless, and
     * Auto aspect no longer forces RSX_ASPECT=16:10 (the camera derives it from the window). */
    setenv("SteamDeck", "1", 1);
    {
        fs::path d = tmp / "gfx_deck" / "savedata";
        fs::create_directories(d);
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.graphics_preset == acv::kGraphicsPresetSteamDeck);
        assert(cfg.rsx_aniso == 4 && cfg.shadow_scale == 100 && cfg.mip_bias == 50);
        acv::config_set_window_mode(cfg, 2);
        assert(acv::config_window_mode(cfg) == 2);
        assert(acv::runtime_window_mode(cfg) == 1);
        assert(cfg.aspect_mode == 0);
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_WINDOW_MODE"] == "1");
        assert(g_set_env["RSX_MIP_BIAS"] == "50");
        assert(g_set_env["RSX_ASPECT"] == "");
        cfg.aspect_mode = 2;
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_ASPECT"] == "16:10");
    }
    unsetenv("SteamDeck");
    clear_net_env();

    /* Performance monitor overlay levels: labels, INI round-trip, env override, bug report. */
    {
        assert(acv::valid_perf_overlay(0) && acv::valid_perf_overlay(3));
        assert(!acv::valid_perf_overlay(-1) && !acv::valid_perf_overlay(4));
        assert(std::string(acv::perf_overlay_label(0)) == "Off");
        assert(std::string(acv::perf_overlay_label(1)) == "FPS");
        assert(std::string(acv::perf_overlay_label(2)) == "Compact");
        assert(std::string(acv::perf_overlay_label(3)) == "Detailed");
        for (int lvl = 0; lvl <= 3; ++lvl) {
            assert(acv::perf_overlay_from_ini(acv::perf_overlay_to_ini(lvl)) == lvl);
        }
        assert(acv::perf_overlay_from_ini("bogus") == 0);

        fs::path d = tmp / "perf_mon" / "savedata";
        fs::create_directories(d);
        unsetenv("ACV_PERF_OVERLAY");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.perf_overlay == acv::kPerfOverlayOff);
        cfg.perf_overlay = acv::kPerfOverlayDetailed;
        assert(acv::config_save(cfg));
        const std::string rep = acv::build_bug_report_summary(cfg, "0.2.7");
        assert(rep.find("PerfOverlay=Detailed") != std::string::npos);

        acv::LauncherConfig reloaded;
        acv::config_init(reloaded, d.string().c_str());
        assert(reloaded.perf_overlay == acv::kPerfOverlayDetailed);

        setenv("ACV_PERF_OVERLAY", "compact", 1);
        acv::LauncherConfig env_cfg;
        acv::config_init(env_cfg, d.string().c_str());
        assert(env_cfg.perf_overlay == acv::kPerfOverlayCompact);
        unsetenv("ACV_PERF_OVERLAY");
    }

    /* Native geometry job threads: auto, explicit, off, labels, and ACV_JQ_NATIVE env precedence */
    {
        assert(acv::valid_geometry_threads(-1) && acv::valid_geometry_threads(0) && acv::valid_geometry_threads(8));
        assert(!acv::valid_geometry_threads(-2) && !acv::valid_geometry_threads(9));
        assert(acv::resolve_auto_geometry_threads(16) == 6);
        assert(acv::resolve_auto_geometry_threads(12) == 5);
        assert(acv::resolve_auto_geometry_threads(8) == 3);
        assert(acv::resolve_auto_geometry_threads(6) == 2);
        assert(acv::resolve_auto_geometry_threads(4) == 0);
        assert(acv::geometry_threads_label(-1, 16) == "Auto (6)");
        assert(acv::geometry_threads_label(-1, 4) == "Auto (Off)");
        assert(acv::geometry_threads_label(0, 16) == "Off");
        assert(acv::geometry_threads_label(4, 16) == "4");

        fs::path d = tmp / "geom_threads" / "savedata";
        fs::create_directories(d);
        unsetenv("ACV_JQ_NATIVE");
        unsetenv("ACV_LAUNCHER_JQ_NATIVE");
        acv::LauncherConfig cfg;
        acv::config_init(cfg, d.string().c_str());
        assert(cfg.geometry_threads == -1);
        assert(!cfg.user_jq_native_override);

        g_set_env.clear();
        acv::config_apply_env(cfg);
        assert(g_set_env.find("ACV_JQ_NATIVE") != g_set_env.end());
        assert(g_set_env["ACV_LAUNCHER_JQ_NATIVE"] == "1");
        const int auto_g = std::atoi(g_set_env["ACV_JQ_NATIVE"].c_str());
        assert(auto_g >= 0 && auto_g <= 6);

        /* Launcher-owned env updates cleanly when user changes geometry_threads before launch */
        cfg.geometry_threads = 4;
        assert(acv::config_save(cfg));
        g_set_env.clear();
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_JQ_NATIVE"] == "4");

        acv::LauncherConfig reloaded;
        unsetenv("ACV_JQ_NATIVE");
        unsetenv("ACV_LAUNCHER_JQ_NATIVE");
        acv::config_init(reloaded, d.string().c_str());
        assert(reloaded.geometry_threads == 4);
        g_set_env.clear();
        acv::config_apply_env(reloaded);
        assert(g_set_env["ACV_JQ_NATIVE"] == "4");

        cfg.geometry_threads = 0;
        g_set_env.clear();
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_JQ_NATIVE"] == "0");

        /* Explicit external ACV_JQ_NATIVE in process env must win over INI/auto */
        unsetenv("ACV_LAUNCHER_JQ_NATIVE");
        setenv("ACV_JQ_NATIVE", "2", 1);
        acv::LauncherConfig ext_cfg;
        acv::config_init(ext_cfg, d.string().c_str());
        assert(ext_cfg.user_jq_native_override);
        g_set_env.clear();
        acv::config_apply_env(ext_cfg);
        assert(g_set_env.find("ACV_JQ_NATIVE") == g_set_env.end());
        unsetenv("ACV_JQ_NATIVE");
        unsetenv("ACV_LAUNCHER_JQ_NATIVE");
    }

    std::printf("  [PASS] test_display_and_graphics_settings\n");
}

static void test_rpcs3_save_import(const fs::path& tmp)
{
    fs::path gd = tmp / "rpcs3_imp_gd";
    fs::path save_dir = gd / "savedata";
    fs::path src_rpcs3 = tmp / "fake_rpcs3" / "dev_hdd0" / "home" / "00000001" / "savedata";
    fs::create_directories(save_dir);
    fs::create_directories(src_rpcs3 / "BLUS30516GAMEDAT0C8");
    fs::create_directories(src_rpcs3 / "BLUS30516PAINT014");

    /* Write synthetic GPROG.DAT (0x38510 bytes) + PAINT.DAT (128 bytes) */
    {
        std::vector<uint8_t> gprog(0x38510u, 0u);
        const char* name = "RavenV";
        for (size_t i = 0; name[i]; ++i) {
            gprog[0x27728u + i * 2u] = 0u;
            gprog[0x27728u + i * 2u + 1u] = static_cast<uint8_t>(name[i]);
        }
        gprog[0x27768u + 3u] = 0x7Bu; /* 123 Au */
        std::ofstream f(src_rpcs3 / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        f.write(reinterpret_cast<const char*>(gprog.data()), static_cast<std::streamsize>(gprog.size()));
    }
    {
        std::ofstream f(src_rpcs3 / "BLUS30516PAINT014" / "PAINT.DAT", std::ios::binary);
        const char payload[16] = "EMBLEM_TEST_OK!";
        f.write(payload, sizeof(payload));
    }

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());

    setenv("RPCS3_DIR", (tmp / "fake_rpcs3").string().c_str(), 1);
    const auto cands = acv::discover_rpcs3_saves(cfg);
    unsetenv("RPCS3_DIR");
    assert(!cands.empty());
    bool found_fake = false;
    const fs::path want_rpcs3 = fs::weakly_canonical(src_rpcs3);
    for (const auto& c : cands) {
        std::error_code ec;
        const fs::path got_rpcs3 = fs::weakly_canonical(fs::path(c.savedata_root), ec);
        if ((!ec && got_rpcs3 == want_rpcs3) || c.savedata_root == src_rpcs3.string()) {
            assert(c.pilot_name == "RavenV");
            assert(c.money_au == 123u);
            assert(c.has_paint);
            found_fake = true;
        }
    }
    assert(found_fake);

    std::string created_id, err;
    assert(acv::import_rpcs3_save_profile(cfg, src_rpcs3.string(), "RavenV_rpcs3", &created_id, &err));
    assert(created_id == "RavenV_rpcs3");
    assert(cfg.active_profile == "RavenV_rpcs3");

    const fs::path dst_prof = fs::path(cfg.profiles_root) / "RavenV_rpcs3";
    assert(fs::is_regular_file(dst_prof / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    assert(fs::is_regular_file(dst_prof / "BLUS30516PAINT014" / "PAINT.DAT"));

    /* Refuses to overwrite existing profile */
    assert(!acv::import_rpcs3_save_profile(cfg, src_rpcs3.string(), "RavenV_rpcs3", &created_id, &err));
    std::printf("  [PASS] test_rpcs3_save_import\n");
}

static void test_world_force_upload_and_gprog_online_summary(const fs::path& tmp)
{
    clear_net_env();
    fs::path gd = tmp / "force_upload_gd";
    fs::path save_dir = gd / "savedata";
    fs::create_directories(save_dir);

    /* Create local default save with BOTH offline & online blocks and a non-zero sync_ts @ 0x1D028 */
    const fs::path def_gprog = save_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
    fs::create_directories(def_gprog.parent_path());
    std::vector<uint8_t> buf(0x38510u, 0u);
    const std::string off_name = "Gilgamesh";
    for (size_t i = 0; i < off_name.size(); ++i) buf[0x27728u + i * 2u + 1u] = static_cast<uint8_t>(off_name[i]);
    const uint32_t off_au = 302904u;
    buf[0x27768u] = static_cast<uint8_t>((off_au >> 24) & 0xFFu);
    buf[0x27769u] = static_cast<uint8_t>((off_au >> 16) & 0xFFu);
    buf[0x2776Au] = static_cast<uint8_t>((off_au >> 8) & 0xFFu);
    buf[0x2776Bu] = static_cast<uint8_t>(off_au & 0xFFu);
    const float off_pt = 3120.0f;
    uint32_t pt_bits = 0;
    std::memcpy(&pt_bits, &off_pt, 4);
    buf[0x27770u] = static_cast<uint8_t>((pt_bits >> 24) & 0xFFu);
    buf[0x27771u] = static_cast<uint8_t>((pt_bits >> 16) & 0xFFu);
    buf[0x27772u] = static_cast<uint8_t>((pt_bits >> 8) & 0xFFu);
    buf[0x27773u] = static_cast<uint8_t>(pt_bits & 0xFFu);
    const std::string on_name = "GilgOnline";
    for (size_t i = 0; i < on_name.size(); ++i) buf[0x074B0u + i * 2u + 1u] = static_cast<uint8_t>(on_name[i]);
    const uint32_t on_au = 777000u;
    buf[0x074F0u] = static_cast<uint8_t>((on_au >> 24) & 0xFFu);
    buf[0x074F1u] = static_cast<uint8_t>((on_au >> 16) & 0xFFu);
    buf[0x074F2u] = static_cast<uint8_t>((on_au >> 8) & 0xFFu);
    buf[0x074F3u] = static_cast<uint8_t>(on_au & 0xFFu);
    /* Non-zero sync_ts at 0x1D028..0x1D02F */
    buf[0x1D028u] = 0x12u;
    buf[0x1D02Fu] = 0x99u;
    {
        std::ofstream out(def_gprog, std::ios::binary);
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    }

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    cfg.world_mode = true;
    cfg.rpcn_username = "Gilgamesh";
    cfg.rpcn_verified = true;

    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].has_save);
    assert(cfg.profiles[0].pilot_name == "Gilgamesh");
    assert(cfg.profiles[0].money_au == 302904u);
    assert(cfg.profiles[0].online_pilot_name == "GilgOnline");
    assert(cfg.profiles[0].online_money_au == 777000u);
    assert(cfg.profiles[0].gprog_world_bound);

    /* Create an EMPTY World slot for Gilgamesh (reproducing the accidental Start Fresh scenario) */
    std::string iso_id, err;
    assert(acv::ensure_isolated_world_profile(cfg, "", &iso_id, &err));
    assert(iso_id == "world_Gilgamesh");
    assert(cfg.active_profile == "world_Gilgamesh");
    const int widx = acv::active_profile_index(cfg);
    assert(widx >= 0 && !cfg.profiles[static_cast<size_t>(widx)].has_save);

    /* Empty World slot + existing local save MUST trigger NewMachineServerOverwrite (NOT Allow!) */
    const auto g1 = acv::evaluate_world_save_launch_guard(cfg, /*server_record_known_found=*/true);
    assert(g1.kind == acv::WorldSaveGuardKind::NewMachineServerOverwrite);

    /* Stray junk file in empty World slot must NOT trick has_save into true */
    {
        std::ofstream junk(fs::path(cfg.profiles_root) / iso_id / "stray_note.txt");
        junk << "not a save";
    }
    acv::profiles_refresh(cfg);
    assert(!cfg.profiles[static_cast<size_t>(acv::active_profile_index(cfg))].has_save);

    /* Force upload copies default -> world_Gilgamesh, clears sync_ts ONLY on copy, leaves default byte-identical */
    std::string out_id;
    /* Pre-flight Force Upload validation rejects corrupted/missing WORG header BEFORE server wipe,
     * and accepts valid GPROG.DAT (write WORG magic at 0x7500). */
    std::string val_err;
    assert(!acv::validate_profile_gprog_for_force_upload(cfg, "default", &val_err));
    assert(!val_err.empty());
    std::memcpy(buf.data() + 0x7500u, "WORG", 4u);
    {
        std::ofstream f(def_gprog, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    }
    val_err.clear();
    assert(acv::validate_profile_gprog_for_force_upload(cfg, "default", &val_err));

    /* Verify nested world_backups/pre_force_upload_.../BLUS30516GAMEDAT0C8/GPROG.DAT does NOT
     * cause an empty profile to falsely report has_save == true. */
    {
        const fs::path ghost_dir = fs::path(cfg.profiles_root) / "EmptyWithBackup";
        const fs::path nested_bak = ghost_dir / "world_backups" / "pre_force_upload_123" / "BLUS30516GAMEDAT0C8";
        fs::create_directories(nested_bak);
        {
            std::ofstream f(nested_bak / "GPROG.DAT", std::ios::binary);
            f.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        }
        acv::profiles_refresh(cfg);
        bool found_ghost = false;
        for (const auto& p : cfg.profiles) {
            if (p.id == "EmptyWithBackup") {
                found_ghost = true;
                assert(!p.has_save);
            }
        }
        assert(found_ghost);
    }

    assert(acv::prepare_world_slot_for_force_upload(cfg, "default", &out_id, &err));
    assert(out_id == "world_Gilgamesh");
    assert(cfg.active_profile == "world_Gilgamesh");
    const fs::path w_gprog = fs::path(cfg.profiles_root) / "world_Gilgamesh" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
    assert(fs::is_regular_file(w_gprog));

    /* Verify world copy has sync_ts cleared to 0, while default source still has original bytes untouched */
    std::vector<uint8_t> w_bytes(0x38510u, 0u), d_bytes(0x38510u, 0u);
    {
        std::ifstream wi(w_gprog, std::ios::binary);
        wi.read(reinterpret_cast<char*>(w_bytes.data()), static_cast<std::streamsize>(w_bytes.size()));
        std::ifstream di(def_gprog, std::ios::binary);
        di.read(reinterpret_cast<char*>(d_bytes.data()), static_cast<std::streamsize>(d_bytes.size()));
    }
    for (size_t k = 0; k < 8u; ++k) assert(w_bytes[0x1D028u + k] == 0u);
    assert(d_bytes[0x1D028u] == 0x12u && d_bytes[0x1D02Fu] == 0x99u);
    assert(d_bytes == buf);

    /* Populated World slot now allows clean launch */
    const auto g2 = acv::evaluate_world_save_launch_guard(cfg, /*server_record_known_found=*/false);
    assert(g2.kind == acv::WorldSaveGuardKind::Allow);

    /* OH-09: If the existing World slot is missing GPROG.DAT (damaged) but still holds
     * companion PAINT.DAT emblems, force upload MUST still back up PAINT.DAT before wiping. */
    {
        const fs::path world_dir = fs::path(cfg.profiles_root) / "world_Gilgamesh";
        fs::remove(w_gprog);
        fs::create_directories(world_dir / "BLUS30516PAINT014");
        {
            std::ofstream pf(world_dir / "BLUS30516PAINT014" / "PAINT.DAT", std::ios::binary | std::ios::trunc);
            pf << "PRECIOUS_EMBLEM_DATA";
        }
        assert(acv::prepare_world_slot_for_force_upload(cfg, "default", &out_id, &err));
        bool found_backed_up_paint = false;
        const fs::path bdir = world_dir / "world_backups";
        if (fs::is_directory(bdir)) {
            for (const auto& ent : fs::recursive_directory_iterator(bdir)) {
                if (ent.is_regular_file() && ent.path().filename() == "PAINT.DAT") {
                    std::ifstream pf(ent.path(), std::ios::binary);
                    std::string got((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
                    if (got == "PRECIOUS_EMBLEM_DATA") found_backed_up_paint = true;
                }
            }
        }
        assert(found_backed_up_paint);
    }
    std::printf("  [PASS] test_world_force_upload_and_gprog_online_summary\n");
}

static void test_s4_world_binding_and_s5_recoverable_trash(const fs::path& tmp)
{
    const fs::path root = tmp / "s4_s5";
    fs::remove_all(root);
    fs::create_directories(root / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8");
    fs::create_directories(root / "gamedata" / "profiles");

    acv::LauncherConfig cfg;
    acv::config_init(cfg, (root / "gamedata" / "savedata").string().c_str());
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    cfg.world_mode = true;
    cfg.rpcn_username = "Gilgamesh";

    /* Put a World-synced save in "default" (index 0) AND a restored World backup in "world_restored". */
    std::vector<uint8_t> gprog(0x38510u, 0);
    gprog[0x7500u] = 'W'; gprog[0x7501u] = 'O'; gprog[0x7502u] = 'R'; gprog[0x7503u] = 'G';
    {
        std::ofstream f(root / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        f.write(reinterpret_cast<const char*>(gprog.data()), static_cast<std::streamsize>(gprog.size()));
    }
    assert(acv::write_profile_world_marker((root / "gamedata" / "savedata").string(), "Gilgamesh", "v.overed.link"));

    std::string err;
    assert(acv::profile_create(cfg, "world_restored", &err));
    const fs::path restored_dir = root / "gamedata" / "profiles" / "world_restored";
    fs::create_directories(restored_dir / "BLUS30516GAMEDAT0C8");
    {
        std::ofstream f(restored_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        f.write(reinterpret_cast<const char*>(gprog.data()), static_cast<std::streamsize>(gprog.size()));
    }
    assert(acv::write_profile_world_marker(restored_dir.string(), "Gilgamesh", "v.overed.link"));
    acv::profiles_refresh(cfg);

    /* Explicit S4 binding must override "default" shadowing AND persist across config_save/load. */
    acv::bind_world_profile_for_account(cfg, "Gilgamesh", "v.overed.link", "world_restored");
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig loaded;
    acv::config_init(loaded, (root / "gamedata" / "savedata").string().c_str());
    assert(acv::config_load(loaded));
    acv::profiles_refresh(loaded);
    const int idx = acv::find_world_profile_for_account(loaded, "Gilgamesh", "v.overed.link");
    assert(idx >= 0 && loaded.profiles[static_cast<size_t>(idx)].id == "world_restored");

    /* S5: Deleting "world_restored" MUST move it to profiles/.trash/ (recoverable!),
     * remove it from cfg.profiles and world_profile_bindings, and keep GPROG.DAT intact in .trash/. */
    std::string trash_path;
    assert(acv::profile_delete(loaded, "world_restored", &err, &trash_path));
    assert(!trash_path.empty());
    assert(fs::exists(fs::path(trash_path) / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    assert(!fs::exists(restored_dir));
    for (const auto& p : loaded.profiles) {
        assert(p.id != "world_restored");
        assert(p.id != ".trash");
    }
    assert(loaded.world_profile_bindings.find("gilgamesh@v.overed.link") == loaded.world_profile_bindings.end());
    /* Fallback now resolves back to "default". */
    const int idx2 = acv::find_world_profile_for_account(loaded, "Gilgamesh", "v.overed.link");
    assert(idx2 == 0 && loaded.profiles[0].id == "default");
    std::printf("  [PASS] test_s4_world_binding_and_s5_recoverable_trash\n");
}

static void test_hw_audio_pad_reset_and_safe_mode(const fs::path& tmp)
{
    const fs::path root = tmp / "hw_audio_pad_safe";
    const fs::path sd = root / "savedata";
    fs::create_directories(sd);

    acv::LauncherConfig cfg;
    acv::config_init(cfg, sd.string().c_str());
    cfg.window_res = 2; // 1920x1080
    cfg.gpu_adapter = "Radeon RX 7900";
    cfg.ui_scale = 115;
    cfg.master_volume = 65;
    cfg.audio_device = "Headphones USB";
    cfg.preferred_controller = "controller2";
    cfg.rumble_enabled = false;
    cfg.stick_deadzone = 25;
    cfg.online_id = "RavenPilot";
    cfg.rpcn_username = "RavenAcct";
    cfg.world_profile_bindings["ravenacct@v.overed.link"] = "default";
    assert(acv::config_save(cfg));

    acv::LauncherConfig loaded;
    acv::config_init(loaded, sd.string().c_str());
    assert(loaded.window_res == 2);
    assert(loaded.gpu_adapter == "Radeon RX 7900");
    assert(loaded.ui_scale == 115);
    assert(loaded.master_volume == 65);
    assert(loaded.audio_device == "Headphones USB");
    assert(loaded.preferred_controller == "controller2");
    assert(!loaded.rumble_enabled);
    assert(loaded.stick_deadzone == 25);

    acv::config_apply_env(loaded);
    assert(std::string(std::getenv("RSX_WINDOW_W")) == "1920");
    assert(std::string(std::getenv("RSX_WINDOW_H")) == "1080");
    assert(std::string(std::getenv("RSX_GPU_ADAPTER")) == "Radeon RX 7900");
    assert(std::string(std::getenv("AUDIO_MASTER_VOLUME")) == "65");
    assert(std::string(std::getenv("AUDIO_DEVICE")) == "Headphones USB");
    assert(std::string(std::getenv("PAD_CONTROLLER")) == "controller2");
    assert(std::string(std::getenv("PAD_RUMBLE")) == "0");
    assert(std::atoi(std::getenv("PAD_STICK_DEADZONE")) == (25 * 32767 + 50) / 100);
    assert(std::atoi(std::getenv("PAD_HID_DEADZONE")) == (25 * 128 + 50) / 100);

    // Safe Mode overrides session display/audio/GPU cleanly without wiping INI
    acv::apply_safe_mode_overrides(loaded);
    assert(loaded.safe_mode_active);
    assert(acv::config_window_mode(loaded) == 0);
    assert(loaded.window_res == 0);
    assert(loaded.display_index == -1);
    assert(loaded.gpu_adapter.empty());
    assert(loaded.audio_device.empty());
    assert(loaded.ui_scale == 100);
    assert(!loaded.fps_60);
    // Saving while Safe Mode is active MUST NOT overwrite the persisted INI on disk!
    {
        std::string serr;
        assert(acv::config_save(loaded, &serr));
        acv::LauncherConfig check_disk;
        acv::config_init(check_disk, sd.string().c_str());
        assert(check_disk.window_res == 2);
        assert(check_disk.ui_scale == 115);
        assert(check_disk.gpu_adapter == "Radeon RX 7900");
    }

    // Reset All Settings restores defaults, exits Safe Mode, and preserves online_id, RPCN creds & World bindings
    loaded.rsx_scale = 300;
    loaded.master_volume = 20;
    loaded.rumble_enabled = false;
    loaded.online_id = "RavenPilot";
    loaded.rpcn_username = "RavenAcct";
    loaded.world_profile_bindings["ravenacct@v.overed.link"] = "default";
    acv::config_reset_all_settings(loaded);
    assert(!loaded.safe_mode_active);
    assert(loaded.rsx_scale == 100);
    assert(loaded.master_volume == 100);
    assert(loaded.rumble_enabled);
    assert(loaded.stick_deadzone == 15);
    assert(loaded.online_id == "RavenPilot");
    assert(loaded.rpcn_username == "RavenAcct");
    assert(loaded.world_profile_bindings["ravenacct@v.overed.link"] == "default");

    std::printf("  [PASS] test_hw_audio_pad_reset_and_safe_mode\n");
}

static void test_acvd_title_save_scope_and_carryover(const fs::path& tmp)
{
    const fs::path root = tmp / "acvd_scope";
    const fs::path acv_gd = root / "gamedata";
    const fs::path acvd_gd = root / "acvd" / "gamedata";
    fs::create_directories(acv_gd / "savedata" / "BLUS30516GAMEDAT0C8");
    fs::create_directories(acv_gd / "savedata" / "BLUS30516PAINT014");
    fs::create_directories(acv_gd / "savedata" / "BLUS30516ASSMBLY064");
    fs::create_directories(acvd_gd / "savedata" / "BLUS31194GAME20C8");
    fs::create_directories(acvd_gd / "savedata" / "BLUS31194UNAC064");

    /* Write synthetic ACV GPROG.DAT (0x38510) + PAINT + ASSMBLY064/DESDOC */
    {
        std::vector<uint8_t> gp(0x38510u, 0u);
        const char* nm = "Vespucci";
        for (size_t i = 0; nm[i]; ++i) gp[0x27728u + i * 2u + 1u] = static_cast<uint8_t>(nm[i]);
        gp[0x27768u + 3u] = 0x50u; /* 80 Au */
        std::ofstream out(acv_gd / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        out.write(reinterpret_cast<const char*>(gp.data()), static_cast<std::streamsize>(gp.size()));
    }
    {
        std::ofstream out(acv_gd / "savedata" / "BLUS30516PAINT014" / "PAINT.DAT", std::ios::binary);
        out << "acv_paint";
    }
    {
        std::ofstream out(acv_gd / "savedata" / "BLUS30516ASSMBLY064" / "DESDOC.DAT", std::ios::binary);
        out << "acv_desdoc";
    }

    /* Write synthetic ACVD GPROG.DAT (0x16B38) + SETTING.DAT (pilot name) + UNAC */
    std::vector<uint8_t> vd_gp(0x16B38u, 0u);
    vd_gp[0x0Cu + 3u] = 0x01u; /* offline registered timestamp != 0 */
    vd_gp[0x14u + 3u] = 100u;  /* online Au */
    vd_gp[0x18u + 2u] = 0x10u; /* offline Au = 4096 */
    {
        std::ofstream out(acvd_gd / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT", std::ios::binary);
        out.write(reinterpret_cast<const char*>(vd_gp.data()), static_cast<std::streamsize>(vd_gp.size()));
    }
    {
        std::vector<uint8_t> st(0x2110u, 0u);
        const char* nm = "Reaper";
        for (size_t i = 0; nm[i]; ++i) st[i * 2u + 1u] = static_cast<uint8_t>(nm[i]);
        std::ofstream out(acvd_gd / "savedata" / "BLUS31194GAME20C8" / "SETTING.DAT", std::ios::binary);
        out.write(reinterpret_cast<const char*>(st.data()), static_cast<std::streamsize>(st.size()));
    }
    {
        std::ofstream out(acvd_gd / "savedata" / "BLUS31194UNAC064" / "UNAC.DAT", std::ios::binary);
        out << "vd_unac_sentinel";
    }

    acv::LauncherConfig cfg{};
    cfg.ini_path = (acv_gd / "acv_launcher.ini").string();
    cfg.gamedata_root = acv_gd.string();
    cfg.default_savedata_dir = (acv_gd / "savedata").string();
    cfg.profiles_root = (acv_gd / "profiles").string();
    acv::profiles_refresh(cfg);
    assert(!cfg.save_title_is_acvd);
    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].pilot_name == "Vespucci");

    /* Switch to ACVD save scope -> reads ACVD GPROG + SETTING.DAT pilot name */
    acv::config_set_save_title(cfg, true);
    assert(cfg.save_title_is_acvd);
    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].has_save);
    assert(cfg.profiles[0].pilot_name == "Reaper");
    assert(cfg.profiles[0].money_au == 4096u);

    /* Create an ACVD profile and verify acvd_active_profile persists without clobbering ACV active_profile */
    std::string err;
    assert(acv::profile_create(cfg, "vd_alt", &err));
    cfg.acvd_active_profile = cfg.active_profile;
    assert(cfg.active_profile == "vd_alt");
    assert(acv::config_save(cfg));

    acv::LauncherConfig reloaded{};
    reloaded.ini_path = cfg.ini_path;
    reloaded.gamedata_root = acv_gd.string();
    reloaded.default_savedata_dir = (acv_gd / "savedata").string();
    reloaded.profiles_root = (acv_gd / "profiles").string();
    assert(acv::config_load(reloaded));
    assert(reloaded.active_profile == "default");      /* ACV active_profile preserved! */
    assert(reloaded.acvd_active_profile == "vd_alt");  /* ACVD active profile persisted! */

    /* Legacy copy helper copies canonical BLUS30516ASSMBLY064 + GAMEDAT + PAINT without touching BLUS31194* */
    const auto acv_list = acv::list_acv_carryover_profiles(cfg);
    assert(acv_list.size() == 1);
    assert(acv_list[0].pilot_name == "Vespucci");

    /* Registration & read-only virtual carryover inspection */
    bool has_gp = false;
    assert(acv::is_acvd_profile_registered((acvd_gd / "savedata").string(), &has_gp));
    assert(has_gp);
    has_gp = true;
    assert(!acv::is_acvd_profile_registered((acvd_gd / "profiles" / "vd_alt").string(), &has_gp));
    assert(!has_gp);

    const auto st_reg = acv::inspect_acv_carryover_status(cfg, (acvd_gd / "savedata").string());
    assert(st_reg.acvd_has_gprog && st_reg.acvd_registered);
    assert(!st_reg.disabled && st_reg.has_acv_source);
    assert(st_reg.has_acv_designs && st_reg.has_acv_paint);
    assert(st_reg.source_profile_id == "default");

    const auto st_fresh = acv::inspect_acv_carryover_status(cfg, (acvd_gd / "profiles" / "vd_alt").string());
    assert(!st_fresh.acvd_has_gprog && !st_fresh.acvd_registered);
    assert(st_fresh.has_acv_source && st_fresh.has_acv_designs && st_fresh.has_acv_paint);

    /* Ensure PARAM.SFO metadata creation is non-destructive */
    assert(acv::ensure_acv_import_slot_metadata((acv_gd / "savedata").string()));
    assert(fs::is_regular_file(acv_gd / "savedata" / "BLUS30516GAMEDAT0C8" / "PARAM.SFO"));
    assert(fs::is_regular_file(acv_gd / "savedata" / "BLUS30516ASSMBLY064" / "PARAM.SFO"));
    assert(fs::is_regular_file(acv_gd / "savedata" / "BLUS30516PAINT014" / "PARAM.SFO"));

    /* 1-click fresh VD profile creation for read-only ACV carryover copies ZERO BLUS30516* files */
    std::string co_id;
    assert(acv::create_acvd_profile_for_carryover(cfg, "default", &co_id, &err));
    assert(!co_id.empty());
    assert(cfg.acvd_active_profile == co_id);
    assert(cfg.acvd_carryover_profile == "default");
    assert(!fs::exists(acvd_gd / "profiles" / co_id / "BLUS30516GAMEDAT0C8"));
    assert(!acv::is_acvd_profile_registered((acvd_gd / "profiles" / co_id).string()));

    /* Disabled ("none") and INI round-trip of acvd_carryover_profile */
    cfg.acvd_carryover_profile = "none";
    const auto st_off = acv::inspect_acv_carryover_status(cfg, (acvd_gd / "profiles" / co_id).string());
    assert(st_off.disabled && !st_off.has_acv_source);
    assert(acv::config_save(cfg));
    acv::LauncherConfig reloaded2{};
    reloaded2.ini_path = cfg.ini_path;
    reloaded2.gamedata_root = acv_gd.string();
    reloaded2.default_savedata_dir = (acv_gd / "savedata").string();
    reloaded2.profiles_root = (acv_gd / "profiles").string();
    assert(acv::config_load(reloaded2));
    assert(reloaded2.acvd_carryover_profile == "none");
    cfg.acvd_carryover_profile = "default";

    acv::AcvToAcvdImportSummary sum{};
    assert(acv::import_acv_save_into_acvd_profile(acv_list[0].path, (acvd_gd / "savedata").string(), &sum, &err));
    assert(sum.folders_copied == 3);
    assert(sum.files_copied >= 3);
    assert(fs::is_regular_file(acvd_gd / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    assert(fs::is_regular_file(acvd_gd / "savedata" / "BLUS30516PAINT014" / "PAINT.DAT"));
    assert(fs::is_regular_file(acvd_gd / "savedata" / "BLUS30516ASSMBLY064" / "DESDOC.DAT"));
    /* Verify ACVD GPROG.DAT & UNAC.DAT untouched */
    {
        std::ifstream in(acvd_gd / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT", std::ios::binary);
        std::vector<uint8_t> after((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(after == vd_gp);
    }
    assert(fs::is_regular_file(acvd_gd / "savedata" / "BLUS31194UNAC064" / "UNAC.DAT"));

    /* RPCS3 7-folder ACVD import */
    const fs::path rpcs3_sd = root / "rpcs3_sd";
    fs::create_directories(rpcs3_sd / "BLUS31194GAME20C8");
    fs::create_directories(rpcs3_sd / "BLUS31194UNAC064");
    fs::create_directories(rpcs3_sd / "BLUS31194PAINT2014");
    {
        std::ofstream out(rpcs3_sd / "BLUS31194GAME20C8" / "GPROG.DAT", std::ios::binary);
        out.write(reinterpret_cast<const char*>(vd_gp.data()), static_cast<std::streamsize>(vd_gp.size()));
    }
    {
        std::ofstream out(rpcs3_sd / "BLUS31194UNAC064" / "UNAC.DAT", std::ios::binary);
        out << "rpcs3_unac";
    }
    {
        std::ofstream out(rpcs3_sd / "BLUS31194PAINT2014" / "PAINT.DAT", std::ios::binary);
        out << "rpcs3_paint";
    }
    std::string created_id;
    assert(acv::import_rpcs3_save_profile(cfg, rpcs3_sd.string(), "vd_from_rpcs3", &created_id, &err));
    assert(created_id == "vd_from_rpcs3");
    assert(fs::is_regular_file(acvd_gd / "profiles" / "vd_from_rpcs3" / "BLUS31194GAME20C8" / "GPROG.DAT"));
    assert(fs::is_regular_file(acvd_gd / "profiles" / "vd_from_rpcs3" / "BLUS31194UNAC064" / "UNAC.DAT"));
    assert(fs::is_regular_file(acvd_gd / "profiles" / "vd_from_rpcs3" / "BLUS31194PAINT2014" / "PAINT.DAT"));

    /* Switch back to ACV save scope cleanly */
    acv::config_set_save_title(cfg, false);
    assert(!cfg.save_title_is_acvd);
    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].pilot_name == "Vespucci");

    std::printf("  [PASS] test_acvd_title_save_scope_and_carryover\n");
}

static void test_wave3_multi_title_world_seams(const fs::path& tmp)
{
    clear_net_env();
    const fs::path root = tmp / "wave3_root";
    const fs::path gd = root / "gamedata";
    const fs::path vd_gd = root / "acvd" / "gamedata";
    fs::create_directories(gd / "savedata");
    fs::create_directories(gd / "profiles" / "world_Raven");
    fs::create_directories(vd_gd / "savedata");
    fs::create_directories(vd_gd / "profiles" / "world_Raven_vd");

    /* Seed ACV & ACVD world profiles with title-isolated markers */
    assert(acv::write_profile_world_marker((gd / "profiles" / "world_Raven").string(),
                                           "Raven", "v.overed.link", "acv"));
    assert(acv::write_profile_world_marker((vd_gd / "profiles" / "world_Raven_vd").string(),
                                           "Raven", "vd.overed.link", "acvd"));

    acv::LauncherConfig cfg;
    acv::config_init(cfg, (gd / "savedata").string().c_str());
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    cfg.rpcn_username = "Raven";
    cfg.rpcn_verified = true;
    cfg.world_mode = true;

    /* ACV active_world_host -> v.overed.link, binding stored without acvd: prefix */
    assert(acv::active_world_host(cfg) == "v.overed.link");
    acv::bind_world_profile_for_account(cfg, "Raven", "v.overed.link", "world_Raven");
    assert(cfg.world_profile_bindings.count("raven@v.overed.link") == 1);

    /* Switch to ACVD: active_world_host -> vd.overed.link, binding stored with acvd: prefix */
    acv::config_set_save_title(cfg, true);
    assert(acv::active_world_host(cfg) == "vd.overed.link");
    acv::bind_world_profile_for_account(cfg, "Raven", "vd.overed.link", "world_Raven_vd");
    assert(cfg.world_profile_bindings.count("acvd:raven@vd.overed.link") == 1);
    assert(acv::config_save(cfg));

    /* Reload from INI and verify both ACV and ACVD bindings survive independently */
    acv::LauncherConfig reloaded;
    acv::config_init(reloaded, (gd / "savedata").string().c_str());
    assert(reloaded.world_profile_bindings["raven@v.overed.link"] == "world_Raven");
    assert(reloaded.world_profile_bindings["acvd:raven@vd.overed.link"] == "world_Raven_vd");
    assert(acv::find_world_profile_for_account(reloaded, "Raven", "v.overed.link") >= 0);

    acv::config_set_save_title(reloaded, true);
    const int vd_idx = acv::find_world_profile_for_account(reloaded, "Raven", "vd.overed.link");
    assert(vd_idx >= 0 && reloaded.profiles[static_cast<size_t>(vd_idx)].id == "world_Raven_vd");
    assert(reloaded.profiles[static_cast<size_t>(vd_idx)].world_title == "acvd");

    /* Deleting an ACVD profile must NOT erase ACV's world_profile_bindings */
    assert(acv::profile_delete(reloaded, "world_Raven_vd"));
    assert(reloaded.world_profile_bindings.count("acvd:raven@vd.overed.link") == 0);
    assert(reloaded.world_profile_bindings["raven@v.overed.link"] == "world_Raven");

    /* Phase M4: config_apply_env clears ALL 4 ACV_WORLD_* vars when world_mode=false for ACVD & ACV,
     * and exports vd.overed.link:50011 + builtin:overed when ACVD world_mode=true (without override). */
    g_set_env.clear();
    reloaded.world_mode = false;
    reloaded.user_world_override = false;
    acv::config_apply_env(reloaded);
    assert(g_set_env["ACV_WORLD_SERVER"].empty());
    assert(g_set_env["ACV_WORLD_PUBKEY"].empty());
    assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
    assert(g_set_env["ACV_LAUNCHER_WORLD"].empty());

    g_set_env.clear();
    reloaded.world_mode = true;
    reloaded.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    acv::config_apply_env(reloaded);
    assert(g_set_env["ACV_WORLD_SERVER"] == "vd.overed.link:50011");
    assert(g_set_env["ACV_WORLD_PUBKEY"] == "builtin:overed");
    assert(g_set_env["ACV_LAUNCHER_WORLD"] == "1");

    acv::config_set_save_title(reloaded, false);
    reloaded.world_mode = false;
    reloaded.user_world_override = false;
    g_set_env.clear();
    acv::config_apply_env(reloaded);
    assert(g_set_env["ACV_WORLD_SERVER"].empty());
    assert(g_set_env["ACV_WORLD_PUBKEY"].empty());
    assert(g_set_env["ACV_WORLD_ACCOUNT"].empty());
    assert(g_set_env["ACV_LAUNCHER_WORLD"].empty());

    /* restore_backup_as_new_profile restores ACVD World auto-backup into BLUS31194* folders */
    acv::config_set_save_title(reloaded, true);
    const fs::path wb = vd_gd / "savedata" / "world_backups";
    fs::create_directories(wb);
    { std::ofstream f(wb / "GPROG_20261221_120000_0001.DAT", std::ios::binary); f << std::string(0x16B38u, 'G'); }
    { std::ofstream f(wb / "PAINT_20261221_120000_0001.DAT", std::ios::binary); f << "VD_PAINT"; }
    { std::ofstream f(wb / "DESDOC_20261221_120000_0001.DAT", std::ios::binary); f << "VD_DESIGN"; }
    { std::ofstream f(wb / "UNAC_20261221_120000_0001.DAT", std::ios::binary); f << "VD_UNAC"; }
    acv::RestoreBackupEntry be;
    be.kind = acv::RestoreBackupKind::WorldAutoBackup;
    be.path = (wb / "GPROG_20261221_120000_0001.DAT").string();
    be.source_slot = "default";
    std::string restored_id, err;
    assert(acv::restore_backup_as_new_profile(reloaded, be, &restored_id, &err));
    const fs::path rdir = vd_gd / "profiles" / restored_id;
    assert(fs::is_regular_file(rdir / "BLUS31194GAME20C8" / "GPROG.DAT"));
    assert(fs::is_regular_file(rdir / "BLUS31194PAINT2014" / "PAINT.DAT"));
    assert(fs::is_regular_file(rdir / "BLUS31194DESIGN2064" / "DESDOC.DAT"));
    assert(fs::is_regular_file(rdir / "BLUS31194UNAC064" / "UNAC.DAT"));

    /* Issue #17: ACVD playtime sidecar tracking (<profile_dir>/overedv_playtime.txt) */
    {
        acv::GprogSaveSummary gs0;
        assert(acv::read_gprog_save_summary(rdir.string(), gs0));
        assert(gs0.valid);
        assert(gs0.offline_playtime == 0.0f);
        assert(acv::add_acvd_playtime_sidecar(rdir.string(), 90.0));
        assert(acv::add_acvd_playtime_sidecar(rdir.string(), 45.5));
        assert(!acv::add_acvd_playtime_sidecar(rdir.string(), 0.0));
        assert(!acv::add_acvd_playtime_sidecar(rdir.string(), -10.0));
        acv::GprogSaveSummary gs1;
        assert(acv::read_gprog_save_summary(rdir.string(), gs1));
        assert(gs1.valid);
        assert(gs1.offline_playtime > 135.0f && gs1.offline_playtime < 136.0f);
        assert(gs1.online_playtime == gs1.offline_playtime);
        std::string p_name;
        uint32_t p_au = 0;
        float p_pt = 0.0f;
        assert(acv::read_gprog_pilot_info(rdir.string(), p_name, p_au, p_pt));
        assert(p_pt > 135.0f && p_pt < 136.0f);
    }
    clear_net_env();

    std::printf("  [PASS] test_wave3_multi_title_world_seams\n");
}

static void test_fps_90_120_and_perf_mode_labels(const fs::path& tmp)
{
    assert(std::string(acv::performance_mode_label(0, false)) == "Full (Shadows + VFX)");
    assert(std::string(acv::performance_mode_label(1, false)) == "Fast (No Cast Shadows)");
    assert(std::string(acv::performance_mode_label(1, true))  == "Fast (No Velocity)");
    assert(std::string(acv::performance_mode_label(2, false)) == "Max FPS (Minimal VFX)");
    assert(std::string(acv::performance_mode_label(2, true))  == "Max FPS (Minimal VFX)");

    const fs::path dir = tmp / "fps90_perf_ini";
    fs::create_directories(dir / "savedata");
    const fs::path ini = dir / "acv_launcher.ini";
    {
        std::ofstream out(ini);
        out << "[launcher]\n"
            << "fps_90=1\n"
            << "fps_120=1\n"
            << "performance_mode=fast\n";
    }
    acv::LauncherConfig cfg{};
    cfg.ini_path = ini.string();
    cfg.gamedata_root = dir.string();
    cfg.default_savedata_dir = (dir / "savedata").string();
    cfg.profiles_root = (dir / "profiles").string();
    assert(acv::config_load(cfg));
    assert(cfg.fps_60 && cfg.fps_120 && !cfg.fps_90);
    assert(cfg.performance_mode == 1);

    {
        std::ofstream out(ini);
        out << "[launcher]\n"
            << "fps_120=1\n"
            << "fps_90=1\n"
            << "performance_mode=full\n";
    }
    assert(acv::config_load(cfg));
    assert(cfg.fps_60 && cfg.fps_90 && !cfg.fps_120);
    assert(cfg.performance_mode == 0);

    std::printf("  [PASS] test_fps_90_120_and_perf_mode_labels\n");
}

static void test_acvd_savedata_root_no_double_nesting(const fs::path& tmp)
{
    clear_net_env();
    unsetenv("OVERED_TITLE");
    unsetenv("OVEREDV_DATA_DIR");

    /* Case 1: CLI / run.sh launch where PS3_SAVEDATA_ROOT points directly to
     * <hub_root>/acvd/gamedata/savedata and ACV_DEFAULT_SAVEDATA_ROOT is unset.
     * config_init() followed by config_set_save_title(cfg, true) MUST anchor to
     * <hub_root>/acvd/gamedata/savedata (and <hub_root>/gamedata/acv_launcher.ini),
     * NEVER <hub_root>/acvd/acvd/gamedata! */
    const fs::path hub = tmp / "hub_no_double_nest";
    const fs::path acv_gd = hub / "gamedata";
    const fs::path acvd_gd = hub / "acvd" / "gamedata";
    fs::create_directories(acv_gd / "savedata");
    fs::create_directories(acvd_gd / "savedata" / "BLUS31194GAME20C8");
    {
        std::ofstream f(acvd_gd / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT", std::ios::binary);
        f << "ACVD_CANONICAL_SAVE";
    }

    setenv("OVERED_TITLE", "acvd", 1);
    setenv("OVEREDV_DATA_DIR", hub.string().c_str(), 1);
    acv::LauncherConfig cfg{};
    acv::config_init(cfg, (acvd_gd / "savedata").string().c_str());
    acv::config_set_save_title(cfg, true);

    assert(fs::path(cfg.gamedata_root).lexically_normal() == acvd_gd.lexically_normal());
    assert(fs::path(cfg.default_savedata_dir).lexically_normal() == (acvd_gd / "savedata").lexically_normal());
    assert(fs::path(cfg.acv_gamedata_root).lexically_normal() == acv_gd.lexically_normal());
    assert(fs::path(cfg.ini_path).lexically_normal() == (acv_gd / "acv_launcher.ini").lexically_normal());
    assert(!fs::exists(hub / "acvd" / "acvd"));

    /* Switching back to ACV inside the Hub resolves cleanly to <hub_root>/gamedata */
    acv::config_set_save_title(cfg, false);
    assert(fs::path(cfg.gamedata_root).lexically_normal() == acv_gd.lexically_normal());
    assert(fs::path(cfg.default_savedata_dir).lexically_normal() == (acv_gd / "savedata").lexically_normal());

    /* Case 2: User's top-level Hub root itself happens to be named ".../acvd"
     * (OVEREDV_DATA_DIR == <parent>/acvd). Must NOT strip the Hub root! */
    const fs::path hub_named_acvd = tmp / "user_parent" / "acvd";
    fs::create_directories(hub_named_acvd / "gamedata" / "savedata");
    setenv("OVERED_TITLE", "acv", 1);
    setenv("OVEREDV_DATA_DIR", hub_named_acvd.string().c_str(), 1);
    acv::LauncherConfig cfg2{};
    acv::config_init(cfg2, (hub_named_acvd / "gamedata" / "savedata").string().c_str());
    assert(fs::path(cfg2.acv_gamedata_root).lexically_normal() == (hub_named_acvd / "gamedata").lexically_normal());
    acv::config_set_save_title(cfg2, true);
    assert(fs::path(cfg2.gamedata_root).lexically_normal() == (hub_named_acvd / "acvd" / "gamedata").lexically_normal());

    unsetenv("OVERED_TITLE");
    unsetenv("OVEREDV_DATA_DIR");
    std::printf("  [PASS] test_acvd_savedata_root_no_double_nesting\n");
}

int main()
{
    fs::path tmp = fs::temp_directory_path() / ("acv_cfg_test_" + std::to_string(test_pid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    std::printf("Running ACV launcher config unit tests...\n");
    test_portable_paths(tmp);
    test_custom_control_schemes_and_pad_map(tmp);
    test_world_account_saves(tmp);
    test_validators();
    test_profiles_and_ini_roundtrip(tmp);
    test_steam_deck_gaming_mode_env(tmp);
    test_network_env_preservation(tmp);
    test_five_modes_and_rpcn_credentials(tmp);
    test_4k_filters_and_reticle_config(tmp);
    test_virtual_keyboard_setting(tmp);
    test_world_mode_config(tmp);
    test_pilot_names_world_sync_and_ascii_ui(tmp);
    test_mute_unfocused_and_bug_report_summary(tmp);
    test_display_and_graphics_settings(tmp);
    test_rpcs3_save_import(tmp);
    test_world_force_upload_and_gprog_online_summary(tmp);
    test_s4_world_binding_and_s5_recoverable_trash(tmp);
    test_hw_audio_pad_reset_and_safe_mode(tmp);
    test_acvd_title_save_scope_and_carryover(tmp);
    test_wave3_multi_title_world_seams(tmp);
    test_fps_90_120_and_perf_mode_labels(tmp);
    test_acvd_savedata_root_no_double_nesting(tmp);
    fs::remove_all(tmp);
    std::printf("ALL ACV CONFIG TESTS PASSED!\n");
    return 0;
}
