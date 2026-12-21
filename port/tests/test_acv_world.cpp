#include "acv_world.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#  include <process.h>
static void set_env_var(const char* k, const char* v)
{
    _putenv_s(k, v ? v : "");
}
static int current_pid() { return _getpid(); }
#else
#  include <unistd.h>
static void set_env_var(const char* k, const char* v)
{
    if (v) setenv(k, v, 1);
    else unsetenv(k);
}
static int current_pid() { return static_cast<int>(getpid()); }
#endif

static void test_parse_endpoint()
{
    std::string host;
    uint16_t port = 0;

    assert(acv::parse_world_server_endpoint("127.0.0.1:50017", host, port));
    assert(host == "127.0.0.1" && port == 50017);

    assert(acv::parse_world_server_endpoint("world.overed.link:50017", host, port));
    assert(host == "world.overed.link" && port == 50017);

    assert(acv::parse_world_server_endpoint("a:1", host, port));
    assert(host == "a" && port == 1);

    assert(acv::parse_world_server_endpoint("example.com:65535", host, port));
    assert(host == "example.com" && port == 65535);

    /* Reject malformed endpoints */
    assert(!acv::parse_world_server_endpoint(nullptr, host, port));
    assert(!acv::parse_world_server_endpoint("", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1", host, port));
    assert(!acv::parse_world_server_endpoint(":50017", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:0", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:65536", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:05001", host, port));
    assert(!acv::parse_world_server_endpoint("127.0.0.1:50017abc", host, port));
    assert(!acv::parse_world_server_endpoint("[::1]:50017", host, port));
    assert(!acv::parse_world_server_endpoint("bad host:50017", host, port));
    assert(!acv::parse_world_server_endpoint("-bad:50017", host, port));
    assert(!acv::parse_world_server_endpoint(".bad:50017", host, port));
    assert(!acv::parse_world_server_endpoint("bad-:50017", host, port));
    assert(!acv::parse_world_server_endpoint("host:50017\n", host, port));
}

static void test_validate_pem()
{
    const std::string good_spki =
        "-----BEGIN PUBLIC KEY-----\n"
        "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
        "-----END PUBLIC KEY-----\n";
    assert(acv::validate_world_pubkey_pem(good_spki));

    const std::string good_rsa =
        "-----BEGIN RSA PUBLIC KEY-----\n"
        "MIIBCgKCAQEAtesttesttesttesttesttesttesttesttesttesttesttesttest\n"
        "-----END RSA PUBLIC KEY-----\n";
    assert(acv::validate_world_pubkey_pem(good_rsa));

    assert(!acv::validate_world_pubkey_pem(""));
    assert(!acv::validate_world_pubkey_pem("not a key"));
    assert(!acv::validate_world_pubkey_pem(
        "-----BEGIN PRIVATE KEY-----\n"
        "MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQtesttesttest\n"
        "-----END PRIVATE KEY-----\n"));

    std::string with_nul = good_spki;
    with_nul.push_back('\0');
    assert(!acv::validate_world_pubkey_pem(with_nul));

    std::string too_big = "-----BEGIN PUBLIC KEY-----\n" +
                          std::string(5000, 'A') +
                          "\n-----END PUBLIC KEY-----\n";
    assert(!acv::validate_world_pubkey_pem(too_big));

    /* Reversed markers or trailing private-key block must be rejected */
    assert(!acv::validate_world_pubkey_pem(
        "-----END PUBLIC KEY-----\n"
        "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
        "-----BEGIN PUBLIC KEY-----\n"));
    assert(!acv::validate_world_pubkey_pem(
        good_rsa +
        "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n"));
}

static void test_env_loading()
{
    set_env_var("ACV_WORLD_SERVER", nullptr);
    set_env_var("ACV_WORLD_PUBKEY", nullptr);
    set_env_var("ACV_WORLD_TRACE", nullptr);

    /* Default OFF */
    auto cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);
    assert(!cfg.trace);

    /* Missing pubkey -> stays OFF */
    set_env_var("ACV_WORLD_SERVER", "127.0.0.1:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

    /* Valid server + valid PEM file -> ON */
    const std::string pem_path =
        std::string("test_acv_world_pub_") + std::to_string(current_pid()) + ".pem";
    {
        std::ofstream f(pem_path, std::ios::binary);
        f << "-----BEGIN PUBLIC KEY-----\n"
             "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtesttesttesttesttest\n"
             "-----END PUBLIC KEY-----\n";
    }
    set_env_var("ACV_WORLD_PUBKEY", pem_path.c_str());
    set_env_var("ACV_WORLD_TRACE", "1");
    cfg = acv::load_world_config_from_env();
    assert(cfg.enabled);
    assert(cfg.trace);
    assert(cfg.gate_host == "127.0.0.1");
    assert(cfg.gate_port == 50017);
    assert(!cfg.pubkey_pem.empty());

    std::remove(pem_path.c_str());

    /* Missing file -> OFF */
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

    /* Pinned official OVERED key */
    assert(acv::validate_world_pubkey_pem(acv::official_overed_world_pubkey_pem()));

    set_env_var("ACV_WORLD_SERVER", "v.overed.link:50017");
    set_env_var("ACV_WORLD_PUBKEY", "builtin:overed");
    set_env_var("ACV_WORLD_TRACE", nullptr);
    cfg = acv::load_world_config_from_env();
    assert(cfg.enabled);
    assert(cfg.gate_host == "v.overed.link");
    assert(cfg.gate_port == 50017);
    assert(cfg.pubkey_pem == acv::official_overed_world_pubkey_pem());

    /* Case-insensitive host normalization; trailing dots & empty labels rejected */
    set_env_var("ACV_WORLD_SERVER", "V.OVERED.LINK:50017");
    cfg = acv::load_world_config_from_env();
    assert(cfg.enabled);
    set_env_var("ACV_WORLD_SERVER", "V.OVERED.LINK.:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);
    set_env_var("ACV_WORLD_SERVER", "v..overed.link:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

    /* builtin:overed MUST be rejected for non-official hosts */
    set_env_var("ACV_WORLD_SERVER", "evil.example:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);
    set_env_var("ACV_WORLD_SERVER", "127.0.0.1:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);
    set_env_var("ACV_WORLD_SERVER", "v.overed.link.evil.com:50017");
    cfg = acv::load_world_config_from_env();
    assert(!cfg.enabled);

#ifndef _WIN32
    /* Symlinked PEM file MUST be rejected (O_NOFOLLOW) */
    {
        namespace fs = std::filesystem;
        const fs::path sym_dir = fs::temp_directory_path() /
                                 ("test_acv_world_sym_" + std::to_string(current_pid()));
        std::error_code ec;
        fs::remove_all(sym_dir, ec);
        fs::create_directories(sym_dir, ec);
        const fs::path real_pem = sym_dir / "real.pem";
        const fs::path link_pem = sym_dir / "link.pem";
        {
            std::ofstream f(real_pem, std::ios::binary);
            f << acv::official_overed_world_pubkey_pem();
        }
        fs::create_symlink(real_pem, link_pem, ec);
        if (!ec) {
            set_env_var("ACV_WORLD_SERVER", "127.0.0.1:50017");
            set_env_var("ACV_WORLD_PUBKEY", link_pem.c_str());
            cfg = acv::load_world_config_from_env();
            assert(!cfg.enabled);
        }
        fs::remove_all(sym_dir, ec);
    }
#endif

    set_env_var("ACV_WORLD_SERVER", nullptr);
    set_env_var("ACV_WORLD_PUBKEY", nullptr);
    set_env_var("ACV_WORLD_TRACE", nullptr);
}

static void test_save_backup()
{
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() /
                          ("test_acv_world_bak_" + std::to_string(current_pid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path save_dir = base / "BLUS30516GAMEDAT0C8";
    fs::create_directories(save_dir);

    /* Missing GPROG.DAT returns NoSave (not Error!) cleanly */
    std::string out_path;
    assert(acv::backup_world_savedata_ex(base.string(), &out_path) == acv::WorldBackupStatus::NoSave);
    assert(!acv::backup_world_savedata(base.string(), &out_path));
    assert(out_path.empty());

    /* Invalid / symlinked backup_dir returns Error (never NoSave!) */
    {
        const fs::path bad_gprog = save_dir / "GPROG.DAT";
        { std::ofstream f(bad_gprog, std::ios::binary); f << "TINY_SAVE"; }
        const fs::path bad_bdir = base / "world_backups";
        { std::ofstream f(bad_bdir, std::ios::binary); f << "not a dir"; }
        assert(acv::backup_world_savedata_ex(base.string(), &out_path) == acv::WorldBackupStatus::Error);
        fs::remove(bad_bdir, ec);
        fs::remove(bad_gprog, ec);
    }

    set_env_var("ACV_WORLD_ACCOUNT", "Raven");
    set_env_var("ACV_WORLD_SERVER", "V.OVERED.LINK:50017");

    /* Create GPROG.DAT -> first backup succeeds */
    const fs::path gprog = save_dir / "GPROG.DAT";
    { std::ofstream f(gprog, std::ios::binary); f << "SAVE_VERSION_1"; }
    std::string bak1;
    assert(acv::backup_world_savedata(base.string(), &bak1, 3));
    assert(!bak1.empty() && fs::is_regular_file(bak1));
    assert(fs::is_regular_file(base / "world_synced.marker"));

    auto read_marker = [&]() {
        std::ifstream f(base / "world_synced.marker");
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    const std::string expected = "world_synced=1\nworld_account=Raven\nworld_host=v.overed.link\n";
    assert(read_marker() == expected);
    set_env_var("ACV_WORLD_ACCOUNT", nullptr);
    set_env_var("ACV_WORLD_SERVER", nullptr);

    /* Identical save -> deduplicates (returns same backup path without creating a second file) */
    std::string bak_dup;
    assert(acv::backup_world_savedata(base.string(), &bak_dup, 3));
    assert(bak_dup == bak1);
    assert(read_marker() == expected);
    set_env_var("ACV_WORLD_ACCOUNT", "bad/name");
    set_env_var("ACV_WORLD_SERVER", "bad/host:50017");
    assert(acv::backup_world_savedata(base.string(), nullptr, 3));
    assert(read_marker() == expected);
    set_env_var("ACV_WORLD_ACCOUNT", nullptr);
    set_env_var("ACV_WORLD_SERVER", nullptr);
#ifndef _WIN32
    fs::remove(base / "world_synced.marker");
    const auto victim = base / "victim";
    { std::ofstream f(victim); f << "untouched"; }
    fs::create_symlink(victim, base / "world_synced.marker");
    assert(acv::backup_world_savedata(base.string(), nullptr, 3));
    assert(fs::is_symlink(base / "world_synced.marker"));
    assert(read_marker() == "untouched");
    fs::remove(base / "world_synced.marker");
#endif

    /* Changing GPROG.DAT 4 times with max_keep=3 rolls oldest backups out and keeps newest content */
    std::string last_bak;
    for (int i = 2; i <= 5; ++i) {
        std::ofstream f(gprog, std::ios::binary | std::ios::trunc);
        f << "SAVE_VERSION_" << i;
        f.close();
        std::string bpath;
        assert(acv::backup_world_savedata(base.string(), &bpath, 3));
        assert(!bpath.empty() && fs::is_regular_file(bpath));
        last_bak = bpath;
    }

    size_t count = 0;
    for (const auto& entry : fs::directory_iterator(base / "world_backups")) {
        if (entry.is_regular_file()) count++;
    }
    assert(count == 3);
    {
        std::ifstream latest_f(last_bak, std::ios::binary);
        std::string latest_txt((std::istreambuf_iterator<char>(latest_f)), std::istreambuf_iterator<char>());
        assert(latest_txt == "SAVE_VERSION_5");
    }

    fs::remove_all(base, ec);
}

static void test_save_backup_companions_and_dedup()
{
    namespace fs = std::filesystem;
    const auto base = fs::temp_directory_path() / "acv_world_backup_comp_test";
    std::error_code ec;
    fs::remove_all(base, ec);
    const auto gdir = base / "BLUS30516GAMEDAT0C8";
    const auto pdir = base / "BLUS30516PAINT014";
    const auto ddir = base / "BLUS30516DESDOC";
    fs::create_directories(gdir, ec);
    fs::create_directories(pdir, ec);
    fs::create_directories(ddir, ec);

    auto write_bin = [](const fs::path& p, const std::string& s) {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f << s;
    };
    auto read_bin = [](const fs::path& p) -> std::string {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    };
    auto companion_for = [](const std::string& gprog_bak, const char* prefix) -> fs::path {
        fs::path p(gprog_bak);
        const std::string fn = p.filename().string();
        assert(fn.size() == 30u && fn.rfind("GPROG_", 0) == 0);
        return p.parent_path() / (std::string(prefix) + fn.substr(6));
    };

    write_bin(gdir / "GPROG.DAT", "GPROG_V1");
    write_bin(pdir / "PAINT.DAT", "EMBLEM_V1");
    write_bin(ddir / "DESDOC.DAT", "SCHEMATIC_V1");

    std::string bak1;
    assert(acv::backup_world_savedata(base.string(), &bak1, 5));
    assert(!bak1.empty() && fs::is_regular_file(bak1));
    assert(read_bin(companion_for(bak1, "PAINT_")) == "EMBLEM_V1");
    assert(read_bin(companion_for(bak1, "DESDOC_")) == "SCHEMATIC_V1");

    /* Nothing changed -> deduplicates to bak1 */
    std::string bak_dup;
    assert(acv::backup_world_savedata(base.string(), &bak_dup, 5));
    assert(bak_dup == bak1);

    /* Emblem-only edit (GPROG.DAT identical!) -> MUST create new paired backup */
    write_bin(pdir / "PAINT.DAT", "EMBLEM_V2");
    std::string bak2;
    assert(acv::backup_world_savedata(base.string(), &bak2, 5));
    assert(!bak2.empty() && bak2 != bak1);
    assert(read_bin(bak2) == "GPROG_V1");
    assert(read_bin(companion_for(bak2, "PAINT_")) == "EMBLEM_V2");
    assert(read_bin(companion_for(bak2, "DESDOC_")) == "SCHEMATIC_V1");

    /* Schematic-only edit (GPROG.DAT & PAINT.DAT identical!) -> MUST create new paired backup */
    write_bin(ddir / "DESDOC.DAT", "SCHEMATIC_V2");
    std::string bak3;
    assert(acv::backup_world_savedata(base.string(), &bak3, 5));
    assert(!bak3.empty() && bak3 != bak2);
    assert(read_bin(companion_for(bak3, "PAINT_")) == "EMBLEM_V2");
    assert(read_bin(companion_for(bak3, "DESDOC_")) == "SCHEMATIC_V2");

    fs::remove_all(base, ec);
}

static void test_restore_clobbered_settings_preserve_voice()
{
    uint8_t saved_ctrl[0x44], cur_ctrl[0x44];
    uint8_t saved_opt[0x0C],  cur_opt[0x0C];
    uint8_t saved_ext[0x0C],  cur_ext[0x0C];
    for (size_t i = 0; i < sizeof(saved_ctrl); ++i) {
        saved_ctrl[i] = static_cast<uint8_t>(0x10u + i);
        cur_ctrl[i]   = saved_ctrl[i];
    }
    for (size_t i = 0; i < sizeof(saved_opt); ++i) {
        saved_opt[i] = static_cast<uint8_t>(0xA0u + i);
        cur_opt[i]   = saved_opt[i];
    }
    for (size_t i = 0; i < sizeof(saved_ext); ++i) {
        saved_ext[i] = static_cast<uint8_t>(0xC0u + i);
        cur_ext[i]   = saved_ext[i];
    }
    saved_opt[6] = 9u; /* DLC voice ID */
    cur_opt[6]   = 9u;

    /* No clobber -> no-op */
    assert(!acv::restore_clobbered_settings_preserve_voice(
        saved_ctrl, saved_opt, saved_ext, cur_ctrl, cur_opt, cur_ext));

    /* Only cpu_voice (opt[6]) changed -> still no clobber, keep safe voice */
    cur_opt[6] = 0u;
    assert(!acv::restore_clobbered_settings_preserve_voice(
        saved_ctrl, saved_opt, saved_ext, cur_ctrl, cur_opt, cur_ext));
    assert(cur_opt[6] == 0u);

    /* Simulate func_001B2388 wiping live ctrl/opt/ext and setting default voice=0 */
    std::memset(cur_ctrl, 0x18, sizeof(cur_ctrl));
    std::memset(cur_opt,  0x50, sizeof(cur_opt));
    cur_opt[6] = 0u;
    std::memset(cur_ext,  0x00, sizeof(cur_ext));
    assert(acv::restore_clobbered_settings_preserve_voice(
        saved_ctrl, saved_opt, saved_ext, cur_ctrl, cur_opt, cur_ext));
    assert(std::memcmp(cur_ctrl, saved_ctrl, sizeof(saved_ctrl)) == 0);
    assert(std::memcmp(cur_ext,  saved_ext,  sizeof(saved_ext)) == 0);
    assert(cur_opt[6] == 0u); /* validated safe voice preserved! */
    for (size_t i = 0; i < sizeof(saved_opt); ++i) {
        if (i == 6u) continue;
        assert(cur_opt[i] == saved_opt[i]);
    }

    /* Clobbering only one byte in ext or non-voice opt is also caught */
    cur_ext[3] ^= 0xFFu;
    cur_opt[6] = 2u;
    assert(acv::restore_clobbered_settings_preserve_voice(
        saved_ctrl, saved_opt, saved_ext, cur_ctrl, cur_opt, cur_ext));
    assert(cur_ext[3] == saved_ext[3]);
    assert(cur_opt[6] == 2u);
}

static void put_be32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

static void put_be_f32(uint8_t* p, float f)
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &f, sizeof(bits));
    put_be32(p, bits);
}

static void test_weapon_param_fallback_and_heal()
{
    /* is_all_zero_bytes */
    uint8_t zbuf[0x9C]{};
    assert(acv::is_all_zero_bytes(nullptr, 0));
    assert(acv::is_all_zero_bytes(zbuf, 0));
    assert(acv::is_all_zero_bytes(zbuf, sizeof(zbuf)));
    zbuf[0] = 1u;
    assert(!acv::is_all_zero_bytes(zbuf, sizeof(zbuf)));
    zbuf[0] = 0u;
    zbuf[sizeof(zbuf) - 1u] = 0x80u;
    assert(!acv::is_all_zero_bytes(zbuf, sizeof(zbuf)));

    /* weapon_param_offset_for_category */
    for (uint8_t c = 0; c <= 9u; ++c) {
        assert(acv::weapon_param_offset_for_category(c) == 0u);
    }
    assert(acv::weapon_param_offset_for_category(10u) == 0x134u);
    assert(acv::weapon_param_offset_for_category(11u) == 0x134u);
    assert(acv::weapon_param_offset_for_category(12u) == 0x15Cu);
    assert(acv::weapon_param_offset_for_category(13u) == 0u);
    assert(acv::weapon_param_offset_for_category(255u) == 0u);

    /* backfill_missing_weapon_params: all-zero dst gets populated from regulation src */
    uint8_t src_bp[0x9C]{}, dst_bp[0x9C]{};
    uint8_t src_exp[0x24]{}, dst_exp[0x24]{};
    put_be32(src_bp + 0x00u, 5u);       /* BulletBlade */
    put_be_f32(src_bp + 0x08u, 12.0f);  /* length */
    put_be_f32(src_bp + 0x24u, 2.0f);   /* width */
    put_be32(src_exp + 0x00u, 0x1234u);
    put_be_f32(src_exp + 0x14u, 15.0f);
    put_be_f32(src_exp + 0x18u, 30.0f);

    assert(acv::backfill_missing_weapon_params(dst_bp, dst_exp, src_bp, src_exp));
    assert(std::memcmp(dst_bp, src_bp, sizeof(src_bp)) == 0);
    assert(std::memcmp(dst_exp, src_exp, sizeof(src_exp)) == 0);

    /* Non-zero server-provided F6/F7 (including type==0 BulletRigid) MUST stay untouched */
    uint8_t srv_bp[0x9C]{}, srv_exp[0x24]{};
    put_be32(srv_bp + 0x00u, 0u);       /* type 0 = BulletRigid */
    put_be_f32(srv_bp + 0x08u, 450.0f); /* muzzle speed */
    put_be_f32(srv_exp + 0x14u, 8.0f);
    uint8_t srv_bp_orig[0x9C], srv_exp_orig[0x24];
    std::memcpy(srv_bp_orig, srv_bp, sizeof(srv_bp));
    std::memcpy(srv_exp_orig, srv_exp, sizeof(srv_exp));
    assert(!acv::backfill_missing_weapon_params(srv_bp, srv_exp, src_bp, src_exp));
    assert(std::memcmp(srv_bp, srv_bp_orig, sizeof(srv_bp)) == 0);
    assert(std::memcmp(srv_exp, srv_exp_orig, sizeof(srv_exp)) == 0);

    /* heal_poisoned_blade_bullet_param: heals poisoned 0.0f length & width */
    uint8_t blade_bp[0x9C];
    std::memcpy(blade_bp, src_bp, sizeof(src_bp));
    blade_bp[0x10u] = 0x5Au; /* distinct byte preserved */
    put_be_f32(blade_bp + 0x08u, 0.0f);
    put_be_f32(blade_bp + 0x24u, 0.0f);
    assert(acv::heal_poisoned_blade_bullet_param(blade_bp, src_bp));
    assert(std::memcmp(blade_bp + 0x08u, src_bp + 0x08u, 4u) == 0);
    assert(std::memcmp(blade_bp + 0x24u, src_bp + 0x24u, 4u) == 0);
    assert(blade_bp[0x10u] == 0x5Au);

    /* Valid tuned blade stays untouched */
    put_be_f32(blade_bp + 0x08u, 13.5f);
    put_be_f32(blade_bp + 0x24u, 2.25f);
    assert(!acv::heal_poisoned_blade_bullet_param(blade_bp, src_bp));

    /* Partial heal (only length poisoned to -0.0f/NaN) preserves tuned width */
    put_be32(blade_bp + 0x08u, 0x80000000u); /* -0.0f */
    assert(acv::heal_poisoned_blade_bullet_param(blade_bp, src_bp));
    assert(std::memcmp(blade_bp + 0x08u, src_bp + 0x08u, 4u) == 0);
    uint8_t expected_wid[4];
    put_be_f32(expected_wid, 2.25f);
    assert(std::memcmp(blade_bp + 0x24u, expected_wid, 4u) == 0);

    /* Non-blade projectile types 1..11 (e.g. type=3 BulletMissile) heal poisoned 0.0f at +0x08
     * when regulation base has positive +0x08, while leaving +0x24 untouched. */
    uint8_t mis_bp[0x9C]{}, mis_base[0x9C]{};
    put_be32(mis_bp + 0x00u, 3u);
    put_be32(mis_base + 0x00u, 3u);
    put_be_f32(mis_base + 0x08u, 5.0f);
    put_be_f32(mis_base + 0x24u, 9.0f);
    assert(acv::heal_poisoned_blade_bullet_param(mis_bp, mis_base));
    assert(std::memcmp(mis_bp + 0x08u, mis_base + 0x08u, 4u) == 0);
    assert(acv::is_all_zero_bytes(mis_bp + 0x24u, 4u));

    /* BulletRigid (type=0) or bullets whose regulation base +0x08 is 0.0f MUST stay untouched */
    uint8_t rig_bp[0x9C]{}, rig_base[0x9C]{};
    put_be32(rig_bp + 0x00u, 0u);
    put_be32(rig_base + 0x00u, 0u);
    put_be_f32(rig_base + 0x08u, 5.0f);
    assert(!acv::heal_poisoned_blade_bullet_param(rig_bp, rig_base));
    assert(acv::is_all_zero_bytes(rig_bp + 0x08u, 4u));

    uint8_t zero_base_bp[0x9C]{}, zero_base[0x9C]{};
    put_be32(zero_base_bp + 0x00u, 3u);
    put_be32(zero_base + 0x00u, 3u);
    assert(!acv::heal_poisoned_blade_bullet_param(zero_base_bp, zero_base));
    assert(acv::is_all_zero_bytes(zero_base_bp + 0x08u, 4u));

    /* heal_poisoned_explode_param: heals poisoned 0.0f/0.0f radii */
    uint8_t exp_p[0x24];
    std::memcpy(exp_p, src_exp, sizeof(src_exp));
    put_be_f32(exp_p + 0x14u, 0.0f);
    put_be_f32(exp_p + 0x18u, 0.0f);
    assert(acv::heal_poisoned_explode_param(exp_p, src_exp));
    assert(std::memcmp(exp_p + 0x14u, src_exp + 0x14u, 4u) == 0);
    assert(std::memcmp(exp_p + 0x18u, src_exp + 0x18u, 4u) == 0);

    /* Already positive or single-radius ExplodeParam stays untouched */
    assert(!acv::heal_poisoned_explode_param(exp_p, src_exp));
    put_be_f32(exp_p + 0x18u, 0.0f);
    assert(!acv::heal_poisoned_explode_param(exp_p, src_exp));

    /* All-zero ExplodeParam is handled by backfill, not partial heal */
    uint8_t exp_zero[0x24]{};
    assert(!acv::heal_poisoned_explode_param(exp_zero, src_exp));
}

static void test_wave3_acvd_world_host_and_backup()
{
    /* vd.overed.link:50011 + builtin:overed selects the distinct ACVD pinned key (NOT ACV's key) */
    set_env_var("ACV_WORLD_SERVER", "vd.overed.link:50011");
    set_env_var("ACV_WORLD_PUBKEY", "builtin:overed");
    set_env_var("ACV_WORLD_REGULATION_URL", "http://127.0.0.1:36101/regulation/contents_101.bin");
    auto cfg = acv::load_world_config_from_env();
    assert(cfg.enabled);
    assert(cfg.gate_host == "vd.overed.link");
    assert(cfg.gate_port == 50011);
    assert(cfg.pubkey_pem == acv::official_overed_acvd_world_pubkey_pem());
    assert(cfg.pubkey_pem != acv::official_overed_world_pubkey_pem());
    assert(cfg.pubkey_pem.size() <= 430u);
    assert(cfg.regulation_url == "http://127.0.0.1:36101/regulation/contents_101.bin");
    set_env_var("ACV_WORLD_REGULATION_URL", "ftp://bad.example/reg.bin");
    auto cfg_bad_reg = acv::load_world_config_from_env();
    assert(cfg_bad_reg.enabled && cfg_bad_reg.regulation_url.empty());
    set_env_var("ACV_WORLD_REGULATION_URL", nullptr);

    /* ACVD multi-folder World auto-backup (BLUS31194GAME20C8 + PAINT2014 + DESIGN2064 + UNAC064) */
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() /
                          ("test_acvd_world_bak_" + std::to_string(current_pid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "BLUS31194GAME20C8");
    fs::create_directories(base / "BLUS31194PAINT2014");
    fs::create_directories(base / "BLUS31194DESIGN2064");
    fs::create_directories(base / "BLUS31194UNAC064");
    { std::ofstream f(base / "BLUS31194GAME20C8/GPROG.DAT", std::ios::binary); f << "ACVD_GPROG_V1"; }
    { std::ofstream f(base / "BLUS31194PAINT2014/PAINT.DAT", std::ios::binary); f << "ACVD_PAINT_V1"; }
    { std::ofstream f(base / "BLUS31194DESIGN2064/DESDOC.DAT", std::ios::binary); f << "ACVD_DESIGN_V1"; }
    { std::ofstream f(base / "BLUS31194UNAC064/UNAC.DAT", std::ios::binary); f << "ACVD_UNAC_V1"; }

    set_env_var("ACV_WORLD_ACCOUNT", "VerdictPilot");
    set_env_var("ACV_WORLD_SERVER", "vd.overed.link:50011");
    std::string bak1;
    assert(acv::backup_world_savedata_ex(base.string(), &bak1, 2) == acv::WorldBackupStatus::BackedUp);
    assert(!bak1.empty() && fs::is_regular_file(bak1));
    const std::string stem1 = fs::path(bak1).filename().string();
    assert(stem1.rfind("GPROG_", 0) == 0);
    const std::string sfx1 = stem1.substr(6);
    assert(fs::is_regular_file(base / "world_backups" / ("PAINT_" + sfx1)));
    assert(fs::is_regular_file(base / "world_backups" / ("DESDOC_" + sfx1)));
    assert(fs::is_regular_file(base / "world_backups" / ("UNAC_" + sfx1)));

    std::ifstream mf(base / "world_synced.marker");
    const std::string marker((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    assert(marker.find("world_account=VerdictPilot\n") != std::string::npos);
    assert(marker.find("world_host=vd.overed.link\n") != std::string::npos);
    assert(marker.find("world_title=acvd\n") != std::string::npos);

    /* Changing ONLY UNAC.DAT triggers a fresh paired backup */
    { std::ofstream f(base / "BLUS31194UNAC064/UNAC.DAT", std::ios::binary); f << "ACVD_UNAC_V2"; }
    std::string bak2;
    assert(acv::backup_world_savedata_ex(base.string(), &bak2, 2) == acv::WorldBackupStatus::BackedUp);
    assert(bak2 != bak1);

    set_env_var("ACV_WORLD_ACCOUNT", nullptr);
    set_env_var("ACV_WORLD_SERVER", nullptr);
    set_env_var("ACV_WORLD_PUBKEY", nullptr);
    fs::remove_all(base, ec);
}

int main()
{
    test_parse_endpoint();
    test_validate_pem();
    test_env_loading();
    test_save_backup();
    test_save_backup_companions_and_dedup();
    test_restore_clobbered_settings_preserve_voice();
    test_weapon_param_fallback_and_heal();
    test_wave3_acvd_world_host_and_backup();
    std::printf("[test_acv_world] all tests passed\n");
    return 0;
}
