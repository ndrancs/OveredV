/*
 * OveredV Sandboxed Offline/LAN VFS Mod Loader & OVERED Competitive Lockout Tests (#57)
 *
 * Verifies:
 *   1. Layered `mods/<pack>/` loose, BND, and regulation resolution without
 *      mutating base PS3_GAME or 01.03/01.02 update files.
 *   2. Sandbox isolation: savedata (/dev_hdd0/home/...), syscache (/dev_hdd1/...),
 *      firmware (/dev_flash/...), executables (EBOOT.BIN, *.sprx, *.self), `..`
 *      traversal, and symlinked mod packs/files are strictly refused.
 *   3. Automatic OVERED & public INDEPENDENT lockout: switching to OVERED or
 *      INDEPENDENT unmounts all local mod packs, sets PS3_MOD_LOCKOUT=1, blocks
 *      shell-injected PS3_MOD_OVERLAY_DIRS against *.overed.link endpoints, and
 *      flags modded_or_devtools=true in OVCA competitive room attestations.
 */

#include "acv_config.h"
#include "ps3emu/vfs_mod_overlay.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::map<std::string, std::string> g_env_mirror;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    const char* v = value ? value : "";
    g_env_mirror[name] = v;
#ifdef _WIN32
    _putenv_s(name, v);
#else
    if (*v) setenv(name, v, 1);
    else unsetenv(name);
#endif
}

extern "C" int rsx_vkd3d_list_adapters(char (*names)[128], int max_names)
{
    (void)names;
    (void)max_names;
    return 0;
}

extern "C" int cellAudio_host_list_devices(char (*names)[128], int max_names)
{
    (void)names;
    (void)max_names;
    return 0;
}

static void write_bytes(const fs::path& p, const std::string& content)
{
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    assert(out.good());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    assert(out.good());
}

static std::string read_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main()
{
    std::printf("Running Sandboxed VFS Mod Loader & OVERED Lockout tests (#57)...\n");

    const fs::path tmp = fs::temp_directory_path() / "overedv_test_vfs_mods_57";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);

    // Clear ambient network env vars so tests run deterministically.
    for (const char* k : {"PS3_MOD_LOCKOUT", "PS3_MOD_OVERLAY_DIRS", "RPCN_HOST", "RPCN_SERVER",
                          "ACV_WORLD_SERVER", "PSNR_SERVER", "PS3_NET_ONLINE"}) {
        ps3_setenv(k, "");
    }

    // 1. Seed base PS3_GAME, 01.03 update, savedata, and two layered mod packs.
    const fs::path disc_usrdir   = tmp / "disc" / "PS3_GAME" / "USRDIR";
    const fs::path update_usrdir = tmp / "gamedata" / "dev_hdd0" / "game" / "BLUS30516" / "USRDIR";
    const fs::path savedata_dir  = tmp / "gamedata" / "savedata";
    const fs::path mods_root     = tmp / "mods";

    const fs::path base_parts = disc_usrdir / "param" / "acvparts.bin";
    const fs::path upd_patch  = update_usrdir / "bind" / "patch.bnd";
    const fs::path save_gprog = savedata_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";

    write_bytes(base_parts, "BASE_DISC_100_PARTS");
    write_bytes(upd_patch,  "OFFICIAL_0103_PATCH_BND");
    write_bytes(save_gprog, "PLAYER_SAVE_GPROG");

    // Pack A (higher priority): overrides bind/patch.bnd via USRDIR/ layout + mod.ini.
    const fs::path pack_a = mods_root / "rebalance_pack";
    write_bytes(pack_a / "mod.ini", "name=Offline Rebalance Pack\n");
    write_bytes(pack_a / "USRDIR" / "bind" / "patch.bnd", "MOD_PACK_A_PATCH_BND");

    // Pack B (lower priority): overrides bind/patch.bnd AND loose param/acvparts.bin + regulation.bnd.
    const fs::path pack_b = mods_root / "texture_and_reg";
    write_bytes(pack_b / "bind" / "patch.bnd", "MOD_PACK_B_PATCH_BND");
    write_bytes(pack_b / "USRDIR" / "param" / "acvparts.bin", "MOD_PACK_B_PARTS");
    write_bytes(pack_b / "PS3_GAME" / "USRDIR" / "regulation.bnd", "MOD_PACK_B_REGULATION");
    // Attempted forbidden executable & savedata files inside Pack B (must be ignored/refused!).
    write_bytes(pack_b / "USRDIR" / "EBOOT.BIN", "EVIL_EBOOT");
    write_bytes(pack_b / "USRDIR" / "cheat.sprx", "EVIL_SPRX");

#ifndef _WIN32
    // Attempted symlink escape pack & symlinked file inside Pack A (must be refused on POSIX!).
    const fs::path secret_file = tmp / "outside_secret.txt";
    write_bytes(secret_file, "TOP_SECRET");
    fs::create_symlink(secret_file, pack_a / "USRDIR" / "leaked.bin", ec);
    const fs::path real_outside_dir = tmp / "outside_pack";
    write_bytes(real_outside_dir / "USRDIR" / "regulation.bnd", "SYMLINK_DIR_REG");
    fs::create_directory_symlink(real_outside_dir, mods_root / "symlink_pack", ec);
#endif

    // 2. Initialize LauncherConfig in Offline mode and verify scan_mod_packs + INI round-trip.
    acv::LauncherConfig cfg;
    acv::config_init(cfg, savedata_dir.string().c_str());
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Offline);
    cfg.vfs_mods_enabled = true;
    cfg.enabled_mods_acv = {"rebalance_pack", "texture_and_reg", "symlink_pack", "../escape"};

    const auto scanned = acv::scan_mod_packs(cfg);
    assert(scanned.size() == 2);
    assert(scanned[0].id == "rebalance_pack" && scanned[0].display_name == "Offline Rebalance Pack");
    assert(scanned[0].has_regulation && scanned[0].enabled);
    assert(scanned[1].id == "texture_and_reg" && scanned[1].has_regulation && scanned[1].enabled);

    assert(acv::config_save(cfg));
    acv::LauncherConfig cfg_reloaded;
    acv::config_init(cfg_reloaded, savedata_dir.string().c_str());
    assert(cfg_reloaded.vfs_mods_enabled);
    assert(cfg_reloaded.enabled_mods_acv.size() == 3); // "../escape" dropped on sanitize

    // 3. Apply Offline config and verify layered VFS resolution (Pack A > Pack B > base).
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Offline);
    acv::config_apply_env(cfg);
    assert(g_env_mirror["PS3_MOD_LOCKOUT"] == "0");
    assert(!g_env_mirror["PS3_MOD_OVERLAY_DIRS"].empty());

    char resolved[1024] = {};
    // Update 01.03 /dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd -> Pack A wins over Pack B!
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "MOD_PACK_A_PATCH_BND");

    // Verify priority reordering flips resolution cleanly to Pack B, then back to Pack A.
    assert(acv::move_mod_pack_priority(cfg, "texture_and_reg", -1));
    assert(acv::list_ordered_mod_packs(cfg)[0].id == "texture_and_reg");
    acv::config_apply_env(cfg);
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "MOD_PACK_B_PATCH_BND");
    assert(acv::set_mod_pack_enabled(cfg, "texture_and_reg", false));
    assert(acv::set_mod_pack_enabled(cfg, "texture_and_reg", true));
    assert(acv::list_ordered_mod_packs(cfg)[0].id == "rebalance_pack");
    acv::config_apply_env(cfg);
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "MOD_PACK_A_PATCH_BND");

    // Disc /dev_bdvd/PS3_GAME/USRDIR/param/acvparts.bin -> falls through Pack A to Pack B!
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/param/acvparts.bin", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "MOD_PACK_B_PARTS");

    // /app_home/regulation.bnd -> resolves Pack B PS3_GAME/USRDIR/regulation.bnd!
    assert(ps3_vfs_resolve_mod_overlay("/app_home/regulation.bnd", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "MOD_PACK_B_REGULATION");

    // Unmodded asset misses cleanly (returns 0 so VFS uses unmodified update/disc file).
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/sound/main.fev", resolved, sizeof(resolved)) == 0);

    // Verify base PS3_GAME, 01.03 update, and savedata files remain 100% untouched on disk!
    assert(read_bytes(base_parts) == "BASE_DISC_100_PARTS");
    assert(read_bytes(upd_patch)  == "OFFICIAL_0103_PATCH_BND");
    assert(read_bytes(save_gprog) == "PLAYER_SAVE_GPROG");

    // 4. Sandbox isolation checks: savedata, syscache, firmware, executables, traversal, symlinks.
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/home/00000001/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT", resolved, sizeof(resolved)) == 0);
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd1/cache/data.bin", resolved, sizeof(resolved)) == 0);
    assert(ps3_vfs_resolve_mod_overlay("/dev_flash/sys/external/libsre.sprx", resolved, sizeof(resolved)) == 0);
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN", resolved, sizeof(resolved)) == 0);
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/cheat.sprx", resolved, sizeof(resolved)) == 0);
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/../../outside_secret.txt", resolved, sizeof(resolved)) == 0);
#ifndef _WIN32
    assert(ps3_vfs_resolve_mod_overlay("/dev_bdvd/PS3_GAME/USRDIR/leaked.bin", resolved, sizeof(resolved)) == 0);
#endif

    // 5. Custom / LAN mode permits mods for casual play, BUT flags modded_or_devtools=true in OVCA competitive attestation!
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Custom);
    cfg.custom_server_host = "192.168.1.50";
    cfg.custom_server_port = 36100;
    acv::config_apply_env(cfg);
    assert(acv::are_vfs_mods_permitted(cfg));
    assert(acv::are_vfs_mods_active(cfg));
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 1);
    const auto custom_att = acv::build_competitive_attestation(cfg);
    assert(custom_att.modded_or_devtools);

    // Arming competitive_rules_locked on a Custom server automatically disables local mod mounts too!
    acv::CompetitiveRoomRuleset comp_rs;
    acv::apply_competitive_room_ruleset(cfg, &comp_rs);
    acv::config_apply_env(cfg);
    assert(!acv::are_vfs_mods_permitted(cfg));
    assert(!acv::are_vfs_mods_active(cfg));
    assert(g_env_mirror["PS3_MOD_LOCKOUT"] == "1");
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 0);
    acv::apply_competitive_room_ruleset(cfg, nullptr);

    // 6. OVERED & public INDEPENDENT hard lockout + shell-env injection defense!
    for (acv::NetMode pub_mode : {acv::NetMode::Overed, acv::NetMode::Independent}) {
        cfg.active_server_idx = static_cast<int>(pub_mode);
        acv::config_apply_env(cfg);
        assert(!acv::are_vfs_mods_permitted(cfg));
        assert(!acv::are_vfs_mods_active(cfg));
        assert(g_env_mirror["PS3_MOD_LOCKOUT"] == "1");
        assert(g_env_mirror["PS3_MOD_OVERLAY_DIRS"].empty());
        assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 0);
    }

    // Even if an external script forces PS3_MOD_LOCKOUT=0 and injects PS3_MOD_OVERLAY_DIRS,
    // connecting to v.overed.link or vd.overed.link triggers the C VFS lockout automatically!
    ps3_setenv("PS3_MOD_LOCKOUT", "0");
    ps3_setenv("PS3_MOD_OVERLAY_DIRS", pack_a.string().c_str());
    ps3_setenv("RPCN_HOST", "v.overed.link");
    assert(ps3_vfs_mod_lockout_active() == 1);
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS30516/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 0);

    ps3_setenv("RPCN_HOST", "");
    ps3_setenv("ACV_WORLD_SERVER", "vd.overed.link:50011");
    assert(ps3_vfs_mod_lockout_active() == 1);
    assert(ps3_vfs_resolve_mod_overlay("/app_home/regulation.bnd", resolved, sizeof(resolved)) == 0);

    // 7. ACVD per-title mod root isolation (<data_dir>/acvd/mods vs <data_dir>/mods).
    ps3_setenv("ACV_WORLD_SERVER", "");
    const fs::path acvd_mods = tmp / "acvd" / "mods" / "vd_unac_pack";
    write_bytes(acvd_mods / "USRDIR" / "regulation.bnd", "VD_OFFLINE_MOD_REG");
    fs::create_directories(tmp / "acvd" / "gamedata" / "savedata");
    acv::config_set_save_title(cfg, true);
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Offline);
    cfg.enabled_mods_acvd = {"vd_unac_pack"};
    acv::config_apply_env(cfg);
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS31194/USRDIR/regulation.bnd", resolved, sizeof(resolved)) == 1);
    assert(read_bytes(resolved) == "VD_OFFLINE_MOD_REG");
    // ACV-only mod pack is NOT mounted while ACVD is active!
    assert(ps3_vfs_resolve_mod_overlay("/dev_hdd0/game/BLUS31194/USRDIR/bind/patch.bnd", resolved, sizeof(resolved)) == 0);

    fs::remove_all(tmp, ec);
    std::printf("ALL VFS MOD LOADER & OVERED LOCKOUT TESTS PASSED!\n");
    return 0;
}
