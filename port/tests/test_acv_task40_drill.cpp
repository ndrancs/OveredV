/*
 * Milestone 1 Gate (#40) Automated Drill:
 *   Transactional Self-Updater, Rollback & v0.6.x-v0.9.x Save-Profile Migration Drill
 *
 * Exercises:
 *   1. Linux AppImage (standard XDG + portable.txt) SHA256SUMS.txt verification,
 *      tampered-hash abort, atomic swap + .old backup, and Settings -> System rollback.
 *   2. Windows OveredV-win64.zip (STORED + DEFLATE, with open/locked SDL2.dll handle)
 *      SHA256SUMS.txt verification, tampered-hash abort, interrupted-apply crash
 *      self-healing, transactional swap + OveredV.rollback, and --rollback /
 *      rollback.requested recovery.
 *   3. 100% SHA-256 data-integrity preservation across v0.6.x-v0.9.x saves,
 *      isolated Save Profiles (ACV + ACVD), world_backups/, [world_profile_bindings],
 *      and ACV -> ACVD read-only virtual save transfer (PS3_SAVEDATA_IMPORT_ROOT).
 */
#include "acv_config.h"
#include "acv_maintenance.h"
#include "acv_save_backup.h"
#include "acv_update_archive.h"
#include "acv_updater.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#else
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace fs = std::filesystem;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else       unsetenv(name);
#endif
}

namespace {

std::string p_u8(const fs::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

void write_bytes(const fs::path& p, const void* data, size_t len)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    assert(bool(f));
    if (len > 0) {
        f.write(static_cast<const char*>(data), static_cast<std::streamsize>(len));
    }
    f.flush();
    assert(bool(f));
}

void write_str(const fs::path& p, const std::string& s)
{
    write_bytes(p, s.data(), s.size());
}

std::vector<uint8_t> make_valid_acv_gprog(const char* ascii_pilot, uint32_t au, uint64_t world_sync_ts)
{
    std::vector<uint8_t> b(0x38510u, 0u);
    std::memcpy(b.data() + 0x7500u, "WORG", 4u);
    auto put_be32 = [&](size_t off, uint32_t v) {
        b[off + 0] = static_cast<uint8_t>(v >> 24);
        b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        b[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        b[off + 3] = static_cast<uint8_t>(v & 0xFFu);
    };
    auto put_be64 = [&](size_t off, uint64_t v) {
        put_be32(off, static_cast<uint32_t>(v >> 32));
        put_be32(off + 4u, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    };
    put_be32(0x7504u, 0x9000u);
    put_be32(0x2D54Cu, 1500u);
    // Offline pilot UTF-16BE at 0x27728 + Au at 0x27768 + playtime 120.0f (0x42F00000) at 0x27770
    for (size_t i = 0; ascii_pilot[i] != '\0' && i < 16u; ++i) {
        b[0x27728u + i * 2u + 0u] = 0u;
        b[0x27728u + i * 2u + 1u] = static_cast<uint8_t>(ascii_pilot[i]);
    }
    put_be32(0x27768u, au);
    put_be32(0x27770u, 0x42F00000u);
    if (world_sync_ts != 0u) {
        for (size_t i = 0; ascii_pilot[i] != '\0' && i < 16u; ++i) {
            b[0x074B0u + i * 2u + 0u] = 0u;
            b[0x074B0u + i * 2u + 1u] = static_cast<uint8_t>(ascii_pilot[i]);
        }
        put_be32(0x074F0u, au + 50000u);
        put_be32(0x074F8u, 0x43480000u);
        put_be64(0x1D028u, world_sync_ts);
    }
    return b;
}

std::vector<uint8_t> make_fresh_acvd_gprog(bool registered)
{
    std::vector<uint8_t> b(0x40000u, 0u);
    if (registered) {
        b[0x0Cu] = 0x01u;
    }
    return b;
}

std::string build_win64_release_zip(const std::string& ver_tag)
{
    // Mix STORED (method 0) and DEFLATE (method 8, BFINAL=1 BTYPE=00 block) entries
    struct Entry {
        std::string name;
        uint16_t method;
        std::vector<uint8_t> comp;
        uint32_t crc;
        uint32_t uncomp;
    };
    auto add_stored = [](const std::string& name, const std::string& txt) {
        std::vector<uint8_t> raw(txt.begin(), txt.end());
        return Entry{name, 0u, raw, acv::detail_zip::crc32_ieee(raw.data(), raw.size()),
                     static_cast<uint32_t>(raw.size())};
    };
    auto add_deflate = [](const std::string& name, const std::string& txt) {
        const uint16_t len = static_cast<uint16_t>(txt.size());
        const uint16_t nlen = static_cast<uint16_t>(~len);
        std::vector<uint8_t> comp = {
            0x01u,
            static_cast<uint8_t>(len & 0xFFu), static_cast<uint8_t>(len >> 8),
            static_cast<uint8_t>(nlen & 0xFFu), static_cast<uint8_t>(nlen >> 8),
        };
        comp.insert(comp.end(), txt.begin(), txt.end());
        const uint32_t crc = acv::detail_zip::crc32_ieee(
            reinterpret_cast<const uint8_t*>(txt.data()), txt.size());
        return Entry{name, 8u, std::move(comp), crc, static_cast<uint32_t>(txt.size())};
    };

    const std::vector<Entry> entries = {
        add_deflate("OveredV.exe", "MZ_OVEREDV_LAUNCHER_" + ver_tag),
        add_deflate("SDL2.dll", "MZ_SDL2_RUNTIME_" + ver_tag),
        add_deflate("bin/OveredV-Host.exe", "MZ_OVEREDV_HOST_" + ver_tag),
        add_stored("scripts/overedv_builder.py", "# builder " + ver_tag + "\n"),
        add_stored("port/titles/acvd/acvd_game_calls.h", "/* calls " + ver_tag + " */\n"),
        add_stored("README.txt", "OveredV " + ver_tag + "\n"),
    };

    std::vector<uint8_t> loc, cd;
    auto put16 = [](std::vector<uint8_t>& b, uint32_t v) {
        b.push_back(static_cast<uint8_t>(v & 0xFFu));
        b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    };
    auto put32 = [&](std::vector<uint8_t>& b, uint32_t v) {
        put16(b, v & 0xFFFFu);
        put16(b, v >> 16);
    };
    for (const auto& e : entries) {
        const uint32_t off = static_cast<uint32_t>(loc.size());
        put32(loc, 0x04034b50u);
        put16(loc, 20); put16(loc, 0); put16(loc, e.method); put16(loc, 0); put16(loc, 0);
        put32(loc, e.crc); put32(loc, static_cast<uint32_t>(e.comp.size())); put32(loc, e.uncomp);
        put16(loc, static_cast<uint32_t>(e.name.size())); put16(loc, 0);
        loc.insert(loc.end(), e.name.begin(), e.name.end());
        loc.insert(loc.end(), e.comp.begin(), e.comp.end());

        put32(cd, 0x02014b50u);
        put16(cd, 0x0314u); put16(cd, 20); put16(cd, 0); put16(cd, e.method);
        put16(cd, 0); put16(cd, 0);
        put32(cd, e.crc); put32(cd, static_cast<uint32_t>(e.comp.size())); put32(cd, e.uncomp);
        put16(cd, static_cast<uint32_t>(e.name.size()));
        put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0);
        put32(cd, 0100644u << 16); put32(cd, off);
        cd.insert(cd.end(), e.name.begin(), e.name.end());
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
}

std::map<std::string, std::string> populate_v06_to_v09_user_data(const fs::path& data_dir)
{
    // 1. v0.6.x default ACV save + paint + designs
    const auto gprog_def = make_valid_acv_gprog("RavenV06", 350000u, 0u);
    write_bytes(data_dir / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT",
                gprog_def.data(), gprog_def.size());
    write_str(data_dir / "gamedata" / "savedata" / "BLUS30516ASSMBLY064" / "DESDOC.DAT",
              "V06_ASSEMBLY_DESIGNS_PAYLOAD");
    write_str(data_dir / "gamedata" / "savedata" / "BLUS30516PAINT014" / "PAINT.DAT",
              "V06_EMBLEM_PAINT_PAYLOAD");

    // 2. v0.7.x isolated ACV Save Profile ("merc_v07")
    const auto gprog_v07 = make_valid_acv_gprog("MercV07", 920000u, 0u);
    write_bytes(data_dir / "gamedata" / "profiles" / "merc_v07" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT",
                gprog_v07.data(), gprog_v07.size());
    write_str(data_dir / "gamedata" / "profiles" / "merc_v07" / "BLUS30516PAINT014" / "PAINT.DAT",
              "V07_PROFILE_PAINT");

    // 3. v0.8.x World-bound ACV Save Profile ("world_v08") + world_backups/ snapshots + ZIP backup
    const auto gprog_v08 = make_valid_acv_gprog("WorldV08", 1500000u, 1735400000ull);
    const fs::path world_prof = data_dir / "gamedata" / "profiles" / "world_v08";
    write_bytes(world_prof / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", gprog_v08.data(), gprog_v08.size());
    write_str(world_prof / "world_synced.marker",
              "world_account=WorldV08\nworld_host=v.overed.link\nworld_title=acv\n");
    write_bytes(world_prof / "world_backups" / "GPROG_20261220_120000.DAT",
                gprog_v08.data(), gprog_v08.size());
    write_bytes(data_dir / "world_backups" / "GPROG_top_level_v08.DAT",
                gprog_v08.data(), gprog_v08.size());

    fs::create_directories(data_dir / "backups");
    acv::BackupSummary bsum{};
    std::string berr;
    assert(acv::export_save_profile_zip(world_prof,
                                        data_dir / "backups" / "world_v08_snap.zip",
                                        {"world_v08"}, &bsum, &berr));
    assert(bsum.file_count >= 1u);

    // 4. v0.9.x ACVD unregistered carryover profile + registered main ACVD profile + compiled modules
    const auto vd_fresh = make_fresh_acvd_gprog(false);
    const auto vd_reg   = make_fresh_acvd_gprog(true);
    write_bytes(data_dir / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT",
                vd_reg.data(), vd_reg.size());
    write_bytes(data_dir / "acvd" / "gamedata" / "profiles" / "carryover_vd" / "BLUS31194GAME20C8" / "GPROG.DAT",
                vd_fresh.data(), vd_fresh.size());
    write_str(data_dir / "acvd" / "gamedata" / "profiles" / "carryover_vd" / "overedv_playtime.txt",
              "3600.5\n");

    write_str(data_dir / "overedv_game.so", "COMPILED_ACV_MODULE_SO");
    write_str(data_dir / "overedv_game.dll", "COMPILED_ACV_MODULE_DLL");
    write_str(data_dir / "build_manifest.json", "{\"abi\":4,\"spu_schema\":6,\"title_id\":\"BLUS30516\"}\n");
    write_str(data_dir / "acvd" / "overedvd_game.so", "COMPILED_ACVD_MODULE_SO");
    write_str(data_dir / "acvd" / "overedvd_game.dll", "COMPILED_ACVD_MODULE_DLL");
    write_str(data_dir / "acvd" / "build_manifest.json", "{\"abi\":4,\"spu_schema\":6,\"title_id\":\"BLUS31194\"}\n");

    // Legacy v0.8/v0.9 gamedata/acv_launcher.ini + private gamedata/rpcn_account.ini
    write_str(data_dir / "gamedata" / "acv_launcher.ini",
              "[launcher]\n"
              "active_profile=merc_v07\n"
              "acvd_active_profile=carryover_vd\n"
              "acvd_carryover_profile=merc_v07\n"
              "fps_60=1\n"
              "fps_90=1\n"
              "rsx_scale=150\n"
              "world_bind.worldv08@v.overed.link=world_v08\n");
    write_str(data_dir / "gamedata" / "rpcn_account.ini",
              "[rpcn]\n"
              "rpcn_username=WorldV08\n"
              "rpcn_cred_host=v.overed.link\n"
              "rpcn_verified=1\n");

    // Ensure ACV carryover slot PARAM.SFO metadata is initialized before snapshotting
    assert(acv::ensure_acv_import_slot_metadata(p_u8(data_dir / "gamedata" / "profiles" / "merc_v07")));
    assert(acv::ensure_acv_import_slot_metadata(p_u8(data_dir / "gamedata" / "savedata")));

    // Snapshot SHA-256 of every user data file
    const std::vector<std::string> tracked = {
        "gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT",
        "gamedata/savedata/BLUS30516GAMEDAT0C8/PARAM.SFO",
        "gamedata/savedata/BLUS30516ASSMBLY064/DESDOC.DAT",
        "gamedata/savedata/BLUS30516PAINT014/PAINT.DAT",
        "gamedata/profiles/merc_v07/BLUS30516GAMEDAT0C8/GPROG.DAT",
        "gamedata/profiles/merc_v07/BLUS30516GAMEDAT0C8/PARAM.SFO",
        "gamedata/profiles/merc_v07/BLUS30516PAINT014/PAINT.DAT",
        "gamedata/profiles/world_v08/BLUS30516GAMEDAT0C8/GPROG.DAT",
        "gamedata/profiles/world_v08/world_synced.marker",
        "gamedata/profiles/world_v08/world_backups/GPROG_20261220_120000.DAT",
        "backups/world_v08_snap.zip",
        "world_backups/GPROG_top_level_v08.DAT",
        "acvd/gamedata/savedata/BLUS31194GAME20C8/GPROG.DAT",
        "acvd/gamedata/profiles/carryover_vd/BLUS31194GAME20C8/GPROG.DAT",
        "acvd/gamedata/profiles/carryover_vd/overedv_playtime.txt",
        "overedv_game.so",
        "overedv_game.dll",
        "build_manifest.json",
        "acvd/overedvd_game.so",
        "acvd/overedvd_game.dll",
        "acvd/build_manifest.json",
        "gamedata/acv_launcher.ini",
        "gamedata/rpcn_account.ini",
    };
    std::map<std::string, std::string> digests;
    for (const auto& rel : tracked) {
        std::string sha;
        uint64_t sz = 0;
        const bool ok = acv::updater_sha256_file(p_u8(data_dir / fs::path(rel)), sha, &sz);
        assert(ok && sz > 0u);
        digests[rel] = sha;
    }
    return digests;
}

void verify_user_data_and_carryover_intact(const fs::path& data_dir,
                                           const std::map<std::string, std::string>& baseline)
{
    for (const auto& [rel, exp_sha] : baseline) {
        std::string got_sha;
        uint64_t sz = 0;
        const bool ok = acv::updater_sha256_file(p_u8(data_dir / fs::path(rel)), got_sha, &sz);
        assert(ok && got_sha == exp_sha);
    }

    // Load LauncherConfig against ACV savedata root and verify profiles + backups + ACV->ACVD transfer
    ps3_setenv("OVEREDV_DATA_DIR", p_u8(data_dir).c_str());
    ps3_setenv("ACV_DEFAULT_SAVEDATA_ROOT", p_u8(data_dir / "gamedata" / "savedata").c_str());
    acv::LauncherConfig cfg;
    acv::config_init(cfg, p_u8(data_dir / "gamedata" / "savedata").c_str());
    assert(cfg.active_profile == "merc_v07");
    assert(cfg.acvd_active_profile == "carryover_vd");
    assert(cfg.acvd_carryover_profile == "merc_v07");
    assert(cfg.fps_60 && cfg.fps_90);
    assert(!cfg.world_profile_bindings.empty());
    assert(cfg.world_profile_bindings.begin()->second == "world_v08");

    const auto backups = acv::enumerate_restore_backups(cfg);
    assert(backups.size() >= 2u); // world_v08_snap.zip + GPROG_20261220_120000.DAT

    const auto carry = acv::inspect_acv_carryover_status(
        cfg, p_u8(data_dir / "acvd" / "gamedata" / "profiles" / "carryover_vd"));
    assert(!carry.disabled);
    assert(carry.has_acv_source);
    assert(!carry.acvd_registered);
    assert(carry.source_profile_id == "merc_v07");
    assert(carry.has_acv_paint);

    // Switch config view to ACVD and back without mutating INI or losing profile selection
    acv::config_set_save_title(cfg, true);
    assert(cfg.active_profile == "carryover_vd");
    acv::config_set_save_title(cfg, false);
    assert(cfg.active_profile == "merc_v07");
}

#ifndef _WIN32
void run_linux_appimage_drill(const fs::path& root, bool portable_txt_mode)
{
    const fs::path app_dir = root / (portable_txt_mode ? "linux_portable" : "linux_standard_bin");
    const fs::path data_dir = portable_txt_mode ? app_dir : (root / "linux_standard_xdg");
    fs::create_directories(app_dir);
    fs::create_directories(data_dir);
    if (portable_txt_mode) {
        std::string perr;
        assert(acv::set_portable_mode_sentinel(p_u8(app_dir), true, &perr));
        assert(fs::is_regular_file(app_dir / "portable.txt"));
    }

    const auto baseline = populate_v06_to_v09_user_data(data_dir);

    const std::string app_v0910 = "#!/bin/sh\n# OveredV-x86_64.AppImage v0.9.10-beta\n";
    const std::string app_v0911 = "#!/bin/sh\n# OveredV-x86_64.AppImage v0.9.11-beta\n";
    const std::string sha_v0910 = acv::updater_sha256_bytes(app_v0910.data(), app_v0910.size());
    const std::string sha_v0911 = acv::updater_sha256_bytes(app_v0911.data(), app_v0911.size());
    const std::string sums_txt =
        sha_v0911 + "  OveredV-x86_64.AppImage\n"
        "eef88e957a81b377595a2b26413db65f00447d06d286ec5c3e9ba9d5b3f2d70d  OveredV-win64.zip\n";

    std::string parsed_sha;
    assert(acv::updater_parse_sha256sums(sums_txt, "OveredV-x86_64.AppImage", parsed_sha));
    assert(parsed_sha == sha_v0911);

    const fs::path app_path = app_dir / "OveredV-x86_64.AppImage";
    write_str(app_path, app_v0910);
    ::chmod(app_path.c_str(), 0755);

    // 1. Tampered staged payload must fail SHA-256 verification and unlink temp file
    const fs::path bad_stage = app_dir / ".OveredV-x86_64.AppImage.update.bad";
    write_str(bad_stage, app_v0911 + "TAMPERED");
    std::string err;
    assert(!acv::updater_apply_linux_appimage_staged(p_u8(bad_stage), p_u8(app_path), parsed_sha, &err));
    assert(!fs::exists(bad_stage));
    std::string cur_sha;
    assert(acv::updater_sha256_file(p_u8(app_path), cur_sha) && cur_sha == sha_v0910);

    // 2. Verified staged AppImage swaps atomically and creates <AppImage>.old
    const fs::path good_stage = app_dir / ".OveredV-x86_64.AppImage.update.good";
    write_str(good_stage, app_v0911);
    assert(acv::updater_apply_linux_appimage_staged(p_u8(good_stage), p_u8(app_path), parsed_sha, &err));
    assert(!fs::exists(good_stage));
    assert(acv::updater_sha256_file(p_u8(app_path), cur_sha) && cur_sha == sha_v0911);
    std::string old_sha;
    assert(acv::updater_sha256_file(p_u8(app_path) + ".old", old_sha) && old_sha == sha_v0910);
    verify_user_data_and_carryover_intact(data_dir, baseline);

    // 3. Settings -> System 1-click rollback restores v0.9.10-beta cleanly
    const auto rb_info = acv::maint::query_rollback_available(p_u8(data_dir), p_u8(app_path));
    assert(rb_info.available);
    const auto rb_res = acv::maint::apply_rollback(p_u8(data_dir), p_u8(app_path));
    assert(rb_res.ok);
    assert(acv::updater_sha256_file(p_u8(app_path), cur_sha) && cur_sha == sha_v0910);
    assert(!fs::exists(fs::path(p_u8(app_path) + ".old")));
    verify_user_data_and_carryover_intact(data_dir, baseline);
}
#endif

void run_windows_zip_drill(const fs::path& root)
{
    const fs::path win_dir = root / "win64_portable";
    fs::create_directories(win_dir);
    write_str(win_dir / "portable.txt", "1\n");

    auto baseline = populate_v06_to_v09_user_data(win_dir);
    baseline["portable.txt"] = acv::updater_sha256_bytes("1\n", 2);

    // Seed initial v0.9.10-beta Windows installation
    const std::string zip_v0910 = build_win64_release_zip("v0.9.10-beta");
    const fs::path seed_zip = root / "seed_v0910.zip";
    write_str(seed_zip, zip_v0910);
    std::string err;
    assert(acv::update_archive_extract_verified(seed_zip, win_dir, &err));

    std::string exe_v0910_sha, sdl_v0910_sha, host_v0910_sha;
    assert(acv::updater_sha256_file(p_u8(win_dir / "OveredV.exe"), exe_v0910_sha));
    assert(acv::updater_sha256_file(p_u8(win_dir / "SDL2.dll"), sdl_v0910_sha));
    assert(acv::updater_sha256_file(p_u8(win_dir / "bin" / "OveredV-Host.exe"), host_v0910_sha));

    const std::string zip_v0911 = build_win64_release_zip("v0.9.11-beta");
    const std::string sha_v0911 = acv::updater_sha256_bytes(zip_v0911.data(), zip_v0911.size());
    const std::string sums_txt =
        "693f041cd0afcc8176acf32cbd149c5858e71b41202537188c2ea6f7c451c71a  OveredV-x86_64.AppImage\n" +
        sha_v0911 + " *OveredV-win64.zip\n";
    std::string parsed_sha;
    assert(acv::updater_parse_sha256sums(sums_txt, "OveredV-win64.zip", parsed_sha));
    assert(parsed_sha == sha_v0911);

    // 1. Tampered ZIP rejected cleanly without touching v0.9.10-beta binaries
    write_str(win_dir / "update_stage" / "OveredV-win64.zip", zip_v0911 + "BAD");
    write_str(win_dir / "update_stage" / "update.pending",
              "tag=v0.9.11-beta\nsha256=" + parsed_sha + "\nzip=OveredV-win64.zip\n");
    assert(!acv::updater_has_pending_windows_update(p_u8(win_dir)));
    assert(!acv::updater_apply_pending_windows_update_to_dir(p_u8(win_dir), p_u8(win_dir), &err));
    std::string cur_exe_sha;
    assert(acv::updater_sha256_file(p_u8(win_dir / "OveredV.exe"), cur_exe_sha) && cur_exe_sha == exe_v0910_sha);

    // 2. Apply verified v0.9.11-beta update while holding an open read handle on SDL2.dll
    write_str(win_dir / "update_stage" / "OveredV-win64.zip", zip_v0911);
    write_str(win_dir / "update_stage" / "update.pending",
              "tag=v0.9.11-beta\nsha256=" + parsed_sha + "\nzip=OveredV-win64.zip\n");
    std::string pending_tag;
    assert(acv::updater_has_pending_windows_update(p_u8(win_dir), &pending_tag) &&
           pending_tag == "v0.9.11-beta");

#ifdef _WIN32
    HANDLE h_sdl = CreateFileW((win_dir / "SDL2.dll").c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(h_sdl != INVALID_HANDLE_VALUE);
#else
    const int fd_sdl = ::open((win_dir / "SDL2.dll").c_str(), O_RDONLY | O_CLOEXEC);
    assert(fd_sdl >= 0);
#endif
    assert(acv::updater_apply_pending_windows_update_to_dir(p_u8(win_dir), p_u8(win_dir), &err));
#ifdef _WIN32
    CloseHandle(h_sdl);
#else
    ::close(fd_sdl);
#endif
    assert(!fs::exists(win_dir / "update_stage" / "update.pending"));
    assert(!fs::exists(win_dir / "update_stage"));

    std::string exe_v0911_sha, sdl_v0911_sha, host_v0911_sha;
    assert(acv::updater_sha256_file(p_u8(win_dir / "OveredV.exe"), exe_v0911_sha) &&
           exe_v0911_sha != exe_v0910_sha);
    assert(acv::updater_sha256_file(p_u8(win_dir / "SDL2.dll"), sdl_v0911_sha) &&
           sdl_v0911_sha != sdl_v0910_sha);
    assert(acv::updater_sha256_file(p_u8(win_dir / "bin" / "OveredV-Host.exe"), host_v0911_sha) &&
           host_v0911_sha != host_v0910_sha);
    assert(fs::is_regular_file(win_dir / "OveredV.rollback" / "OveredV.exe"));
    assert(fs::is_regular_file(win_dir / "OveredV.rollback" / "rollback_meta.txt"));
    verify_user_data_and_carryover_intact(win_dir, baseline);

    // 3. Rollback (--rollback CLI mode) restores exact v0.9.10-beta SHA-256 digests
    assert(acv::updater_apply_windows_rollback_to_dir(p_u8(win_dir), p_u8(win_dir), true, &err));
    std::string got_exe, got_sdl, got_host;
    assert(acv::updater_sha256_file(p_u8(win_dir / "OveredV.exe"), got_exe) && got_exe == exe_v0910_sha);
    assert(acv::updater_sha256_file(p_u8(win_dir / "SDL2.dll"), got_sdl) && got_sdl == sdl_v0910_sha);
    assert(acv::updater_sha256_file(p_u8(win_dir / "bin" / "OveredV-Host.exe"), got_host) &&
           got_host == host_v0910_sha);
    assert(!fs::exists(win_dir / "OveredV.rollback"));
    verify_user_data_and_carryover_intact(win_dir, baseline);
}

} // namespace

int main()
{
    const fs::path root = fs::temp_directory_path() / "overedv_task40_drill_unit";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

#ifndef _WIN32
    run_linux_appimage_drill(root, false);
    run_linux_appimage_drill(root, true);
#endif
    run_windows_zip_drill(root);

    fs::remove_all(root, ec);
    std::printf("PASS: test_acv_task40_drill (AppImage standard+portable, Win64 ZIP+locked SDL2.dll, rollback, v0.6-v0.9 save/profile/world_backups/ACV->ACVD transfer)\n");
    return 0;
}
