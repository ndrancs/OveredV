#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "acv_maintenance.h"

namespace fs = std::filesystem;

static void set_test_env(const char* k, const std::string& v)
{
#ifdef _WIN32
    const std::wstring wk = acv::maint::detail::u8_to_path(k).wstring();
    if (v.empty()) {
        SetEnvironmentVariableW(wk.c_str(), nullptr);
    } else {
        const std::wstring wv = acv::maint::detail::u8_to_path(v).wstring();
        SetEnvironmentVariableW(wk.c_str(), wv.c_str());
    }
#else
    if (v.empty()) unsetenv(k);
    else setenv(k, v.c_str(), 1);
#endif
}

static void write_text(const fs::path& p, const std::string& body)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    assert(out.good());
}

static std::string read_text(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static void test_custom_pointer_and_validation(const fs::path& root)
{
    const fs::path ptr = root / "cfg" / "data_dir_override.txt";
    const fs::path custom_dir = root / "CustomDrive" / "OveredV";
    set_test_env("OVEREDV_POINTER_FILE_TEST", acv::maint::detail::path_to_u8(ptr));

    assert(acv::maint::read_custom_data_dir_override().empty());

    std::string err;
    assert(!acv::maint::write_custom_data_dir_override("relative/path", &err));
    assert(!err.empty());
#ifndef _WIN32
    assert(!acv::maint::write_custom_data_dir_override("/", &err));
    assert(!acv::maint::write_custom_data_dir_override("/home", &err));
#endif

    assert(acv::maint::write_custom_data_dir_override(acv::maint::detail::path_to_u8(custom_dir), &err));
    assert(fs::is_directory(custom_dir));
    const std::string got = acv::maint::read_custom_data_dir_override();
    assert(!got.empty());
    assert(fs::weakly_canonical(acv::maint::detail::u8_to_path(got)) == fs::weakly_canonical(custom_dir));

    assert(acv::maint::clear_custom_data_dir_override(&err));
    assert(acv::maint::read_custom_data_dir_override().empty());
    std::printf("  [PASS] test_custom_pointer_and_validation\n");
}

static void test_single_instance_guard(const fs::path& root)
{
    set_test_env("OVEREDV_ALLOW_MULTI_INSTANCE", "");
    const fs::path d1 = root / "inst_a";
    const fs::path d2 = root / "inst_b";

    acv::maint::SingleInstanceGuard g1, g2, g3;
    std::string err;
    assert(g1.acquire(acv::maint::detail::path_to_u8(d1), &err));
    assert(g1.is_acquired());
    // Second guard on same data_dir must fail
    assert(!g2.acquire(acv::maint::detail::path_to_u8(d1), &err));
    assert(!err.empty());
    // Guard on a distinct data_dir must succeed
    assert(g3.acquire(acv::maint::detail::path_to_u8(d2), &err));
    assert(g3.is_acquired());
    // After release, re-acquire must succeed
    g1.release();
    assert(!g1.is_acquired());
    assert(g2.acquire(acv::maint::detail::path_to_u8(d1), &err));
    g2.release();
    g3.release();
    std::printf("  [PASS] test_single_instance_guard\n");
}

static void test_shader_cache_and_build_scratch(const fs::path& root)
{
    const fs::path dd = root / "cache_test";
    write_text(dd / "shader_cache" / "pso_01.bin", std::string(4096, 'A'));
    write_text(dd / "shader_cache" / "sub" / "pso_02.bin", std::string(2048, 'B'));
    write_text(dd / "pso_manifest.bin", std::string(512, 'C'));

    auto cres = acv::maint::clear_shader_cache(acv::maint::detail::path_to_u8(dd));
    assert(cres.ok);
    assert(cres.files_affected == 3);
    assert(cres.bytes_affected == 4096 + 2048 + 512);
    assert(!fs::exists(dd / "shader_cache" / "pso_01.bin"));
    assert(!fs::exists(dd / "pso_manifest.bin"));

    // Reclaim scratch must fail if no compiled module exists yet
    write_text(dd / "work" / "recomp" / "ppu_000.cpp", std::string(8192, 'X'));
    write_text(dd / "work" / "obj" / "ppu_000.o", std::string(4096, 'Y'));
    write_text(dd / "work" / "obj_split" / "ppu_split_000.o", std::string(2048, 'Z'));
    write_text(dd / "work" / "game" / "EBOOT.elf", "ELF_KEEP");
    write_text(dd / "work" / "libsre" / "libsre_image.bin", "LIBSRE_KEEP");
    write_text(dd / "work" / "libsre" / "lifted" / "prx.cpp", "DROP_ME");
    write_text(dd / "work" / "libspurs_jq" / "libspurs_jq_image.bin", "JQ_KEEP");
    auto rfail = acv::maint::reclaim_build_scratch(acv::maint::detail::path_to_u8(dd));
    assert(!rfail.ok);
    assert(fs::exists(dd / "work" / "recomp" / "ppu_000.cpp"));

    // Once module exists, reclaim removes intermediates while preserving runtime ELF + PRX images!
    write_text(dd / "overedv_game.so", "MOD");
    auto rok = acv::maint::reclaim_build_scratch(acv::maint::detail::path_to_u8(dd));
    assert(rok.ok);
    assert(!fs::exists(dd / "work" / "recomp" / "ppu_000.cpp"));
    assert(!fs::exists(dd / "work" / "obj" / "ppu_000.o"));
    assert(!fs::exists(dd / "work" / "obj_split" / "ppu_split_000.o"));
    assert(!fs::exists(dd / "work" / "libsre" / "lifted" / "prx.cpp"));
    assert(fs::exists(dd / "work" / "game" / "EBOOT.elf"));
    assert(fs::exists(dd / "work" / "libsre" / "libsre_image.bin"));
    assert(fs::exists(dd / "work" / "libspurs_jq" / "libspurs_jq_image.bin"));
    assert(fs::exists(dd / "overedv_game.so"));

    // Force clean rebuild clears module & manifest while keeping saves
    write_text(dd / "build_manifest.json", "{\"spu_schema\":6}");
    write_text(dd / "gamedata" / "savedata" / "GPROG.DAT", "SAVE_KEEP");
    auto clean = acv::maint::force_clean_rebuild(acv::maint::detail::path_to_u8(dd));
    assert(clean.ok);
    assert(!fs::exists(dd / "overedv_game.so"));
    assert(!fs::exists(dd / "build_manifest.json"));
    assert(fs::exists(dd / "gamedata" / "savedata" / "GPROG.DAT"));
    std::printf("  [PASS] test_shader_cache_and_build_scratch\n");
}

static void test_support_bundle_export_scrubs_secrets(const fs::path& root)
{
    const fs::path dd = root / "support_test";
    const std::string fake_lin = std::string("/") + "home" + "/alice/games";
    const std::string fake_win = std::string("C") + ":\\Users\\Bob\\OveredV";
    const std::string fake_win_sp = std::string("D") + ":\\Users\\John Smith\\AppData\\OveredV";
    const std::string fake_media = std::string("/run/") + "media/alice/Drive/OveredV";
    write_text(dd / "overedv.log", "User path " + fake_lin + " and " + fake_win + " and " + fake_win_sp + " and " + fake_media + "\nSecretCallsign logged in\n");
    write_text(dd / "setup" / "build.log", "Build ok\nPS3_RIF_KEY=DEADBEEF01234567\n");
    write_text(dd / "gamedata" / "acv_launcher.ini", "online_id=SecretCallsign\nrpcn_password=SuperSecret123\n");
    write_text(dd / "gamedata" / "rpcn_account.ini", "password=NEVER_INCLUDE_THIS_FILE\ntoken=ABCXYZ\n");

    const fs::path out_zip = root / "support_out.zip";
    auto res = acv::maint::export_support_bundle_zip(
        acv::maint::detail::path_to_u8(dd),
        "OveredV Summary\nPilot=SecretCallsign\n",
        {"SecretCallsign"},
        acv::maint::detail::path_to_u8(out_zip));
    assert(res.ok);
    assert(fs::is_regular_file(out_zip));
    const std::string raw = read_text(out_zip);
    // ZIP magic PK\x03\x04 and EOCD PK\x05\x06
    assert(raw.size() > 64);
    assert(raw[0] == 'P' && raw[1] == 'K' && raw[2] == 3 && raw[3] == 4);
    assert(raw.find("summary.txt") != std::string::npos);
    assert(raw.find("overedv.log") != std::string::npos);
    assert(raw.find("build.log") != std::string::npos);
    assert(raw.find("acv_launcher.ini") != std::string::npos);
    // Secrets & rpcn_account.ini must NEVER appear!
    assert(raw.find("rpcn_account.ini") == std::string::npos);
    assert(raw.find("NEVER_INCLUDE_THIS_FILE") == std::string::npos);
    assert(raw.find("SuperSecret123") == std::string::npos);
    assert(raw.find("DEADBEEF01234567") == std::string::npos);
    assert(raw.find("SecretCallsign") == std::string::npos);
    assert(raw.find(std::string("/") + "home" + "/alice/") == std::string::npos);
    assert(raw.find(std::string("C") + ":\\Users\\Bob\\") == std::string::npos);
    assert(raw.find("John Smith") == std::string::npos);
    assert(raw.find("media/alice/") == std::string::npos);
    assert(raw.find("<redacted>") != std::string::npos);
    assert(raw.find("<user>") != std::string::npos);
    std::printf("  [PASS] test_support_bundle_export_scrubs_secrets\n");
}

static void test_migrate_and_uninstall(const fs::path& root)
{
    const fs::path ptr = root / "cfg2" / "data_dir_override.txt";
    set_test_env("OVEREDV_POINTER_FILE_TEST", acv::maint::detail::path_to_u8(ptr));

    const fs::path src = root / "install_old";
    const fs::path dst = root / "install_new";
    write_text(src / "overedv_game.so", "GAME_MOD");
    write_text(src / "build_manifest.json", "{\"spu_schema\":6}");
    write_text(src / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", "PILOT_SAVE_DATA");
    write_text(src / "gamedata" / "acv_paths.env",
               "ACV_EBOOT='" + acv::maint::detail::path_to_u8(fs::weakly_canonical(src)) + "/work/game/EBOOT.elf'\n");
    write_text(src / "work" / "game" / "EBOOT.elf", "ELF_DATA");

    // Overlapping destination must be rejected
    auto bad_ov = acv::maint::migrate_data_directory(
        acv::maint::detail::path_to_u8(src),
        acv::maint::detail::path_to_u8(src / "sub"),
        true);
    assert(!bad_ov.ok);

    // Valid migration copies files, rewrites acv_paths.env, and saves pointer
    auto mig = acv::maint::migrate_data_directory(
        acv::maint::detail::path_to_u8(src),
        acv::maint::detail::path_to_u8(dst),
        true);
    assert(mig.ok);
    assert(fs::exists(dst / "overedv_game.so"));
    assert(fs::exists(dst / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    const std::string env_rewritten = read_text(dst / "gamedata" / "acv_paths.env");
    assert(env_rewritten.find(acv::maint::detail::path_to_u8(fs::weakly_canonical(dst))) != std::string::npos);
    assert(!acv::maint::read_custom_data_dir_override().empty());

    // Add an unrelated user file inside dst to verify uninstall NEVER deletes unrelated sibling files!
    write_text(dst / "unrelated_user_notes.txt", "DO_NOT_DELETE");

    // Uninstall with keep_saves=true + final backup zip
    const fs::path bak_zip = root / "final_saves.zip";
    acv::maint::UninstallOptions uopts;
    uopts.keep_saves = true;
    uopts.export_saves_zip_path = acv::maint::detail::path_to_u8(bak_zip);
    uopts.clear_custom_pointer = true;
    auto ures = acv::maint::uninstall_overedv_data(acv::maint::detail::path_to_u8(dst), uopts);
    assert(ures.ok);
    assert(fs::is_regular_file(bak_zip));
    assert(!fs::exists(dst / "overedv_game.so"));
    assert(!fs::exists(dst / "work"));
    assert(fs::exists(dst / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    assert(fs::exists(dst / "unrelated_user_notes.txt"));
    assert(acv::maint::read_custom_data_dir_override().empty());

    // Uninstall non-OveredV folder (even one with generic work/ and tools/ subdirs) must fail safely
    const fs::path random_dir = root / "not_overedv";
    write_text(random_dir / "photo.jpg", "JPEG");
    write_text(random_dir / "work" / "project.txt", "KEEP");
    write_text(random_dir / "tools" / "helper.sh", "KEEP");
    auto bad_u = acv::maint::uninstall_overedv_data(acv::maint::detail::path_to_u8(random_dir), uopts);
    assert(!bad_u.ok);
    assert(fs::exists(random_dir / "photo.jpg"));
    assert(fs::exists(random_dir / "work" / "project.txt"));

    // Uninstall with keep_saves=false deletes saves too, while STILL preserving unrelated_user_notes.txt
    acv::maint::UninstallOptions uopts2;
    uopts2.keep_saves = false;
    auto ures2 = acv::maint::uninstall_overedv_data(acv::maint::detail::path_to_u8(dst), uopts2);
    assert(ures2.ok);
    assert(!fs::exists(dst / "gamedata"));
    assert(fs::exists(dst / "unrelated_user_notes.txt"));
    std::printf("  [PASS] test_migrate_and_uninstall\n");
}

static void test_png_writer_verify_shortcuts_rollback_and_ini_io(const fs::path& root)
{
    // 1. Spec-compliant RGBA8 PNG writer (signature + IHDR + IDAT + IEND)
    const fs::path png_p = root / "screenshots" / "shot_test.png";
    uint8_t px[4 * 2 * 4]{}; // 4x2 RGBA8
    for (size_t i = 0; i < sizeof(px); i += 4) {
        px[i + 0] = 0x54u;
        px[i + 1] = 0xD4u;
        px[i + 2] = 0xF7u;
        px[i + 3] = 0xFFu;
    }
    std::string perr;
    assert(acv::maint::write_rgba_png_atomic(acv::maint::detail::path_to_u8(png_p), px, 4, 2, 16, &perr));
    assert(fs::is_regular_file(png_p));
    {
        std::ifstream in(png_p, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(bytes.size() > 60u);
        assert(static_cast<unsigned char>(bytes[0]) == 0x89u && bytes.substr(1, 3) == "PNG");
        assert(bytes.find("IHDR") != std::string::npos);
        assert(bytes.find("IDAT") != std::string::npos);
        assert(bytes.find("IEND") != std::string::npos);
    }
    const std::string spath = acv::maint::make_screenshot_path(acv::maint::detail::path_to_u8(root));
    assert(spath.find("OveredV_") != std::string::npos && spath.ends_with(".png"));

    // 2. Verify Installation Integrity (incomplete -> complete -> schema mismatch)
    const fs::path vdir = root / "verify_dd";
    const fs::path disc = root / "verify_disc";
    fs::create_directories(vdir / "work" / "game");
    fs::create_directories(vdir / "work" / "libsre");
    fs::create_directories(vdir / "work" / "libspurs_jq");
    fs::create_directories(vdir / "gamedata");
    fs::create_directories(disc / "PS3_GAME");
    auto v0 = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir));
    assert(!v0.all_ok && v0.passed == 0 && v0.total == 7);

    std::string blob(2048, 'X');
#ifdef _WIN32
    write_text(vdir / "overedv_game.dll", blob);
#else
    write_text(vdir / "overedv_game.so", blob);
#endif
    write_text(vdir / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 6}\n");
    write_text(vdir / "work" / "game" / "EBOOT.elf", blob);
    write_text(vdir / "work" / "libsre" / "libsre_image.bin", blob);
    write_text(vdir / "work" / "libspurs_jq" / "libspurs_jq_image.bin", blob);
    write_text(vdir / "gamedata" / "acv_paths.env",
               "export PS3_VFS_ROOT='" + acv::maint::detail::path_to_u8(disc) + "'\n");
    write_text(disc / "PS3_GAME" / "PARAM.SFO", "PSF0data");
    auto v1 = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir));
    assert(v1.all_ok && v1.passed == 7 && v1.total == 7);

    // Exact integer check: "abi": 40 must NOT match expected abi=4!
    write_text(vdir / "build_manifest.json", "{\"abi\": 40, \"spu_schema\": 6}\n");
    auto v_bad_abi = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir));
    assert(!v_bad_abi.all_ok && v_bad_abi.passed == 6 && v_bad_abi.total == 7);

    // Stale spu_schema=5 (Issue #21 / #30 poisoned lift cache recovery) must fail verification!
    write_text(vdir / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 5}\n");
    auto v_old_spu = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir));
    assert(!v_old_spu.all_ok && v_old_spu.passed == 6 && v_old_spu.total == 7);

    write_text(vdir / "build_manifest.json", "{\"abi\": 3, \"spu_schema\": 4}\n");
    auto v2 = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir));
    assert(!v2.all_ok && v2.passed == 6 && v2.total == 7);

    // 2b. ACVD isolated subtree verify_installation (data_dir/acvd/)
    const fs::path vd_sub = vdir / "acvd";
    const fs::path vd_disc = root / "verify_vd_disc";
    fs::create_directories(vd_sub / "work" / "game");
    fs::create_directories(vd_sub / "work" / "libsre");
    fs::create_directories(vd_sub / "work" / "libspurs_jq");
    fs::create_directories(vd_sub / "gamedata");
    fs::create_directories(vd_disc / "PS3_GAME");
#ifdef _WIN32
    write_text(vd_sub / "overedvd_game.dll", blob);
#else
    write_text(vd_sub / "overedvd_game.so", blob);
#endif
    write_text(vd_sub / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 6}\n");
    write_text(vd_sub / "work" / "game" / "EBOOT.elf", blob);
    write_text(vd_sub / "work" / "libsre" / "libsre_image.bin", blob);
    write_text(vd_sub / "work" / "libspurs_jq" / "libspurs_jq_image.bin", blob);
    write_text(vd_sub / "gamedata" / "acvd_paths.env",
               "export PS3_VFS_ROOT='" + acv::maint::detail::path_to_u8(vd_disc) + "'\n");
    write_text(vd_disc / "PS3_GAME" / "PARAM.SFO", "PSF0vd");
    auto v_vd = acv::maint::verify_installation(acv::maint::detail::path_to_u8(vdir), 4, 6, overed::TitleId::Acvd);
    assert(v_vd.all_ok && v_vd.passed == 7 && v_vd.total == 7);

    // 3. OS Shortcuts install / query / remove (sandboxed via OVEREDV_SHORTCUT_DIR_TEST)
    const fs::path sc_root = root / "shortcuts_sandbox";
    const fs::path fake_exe = root / "OveredV.bin";
    write_text(fake_exe, "binary");
    fs::create_directories(sc_root / "desktop");
    set_test_env("OVEREDV_SHORTCUT_DIR_TEST", acv::maint::detail::path_to_u8(sc_root));
    assert(!acv::maint::query_desktop_shortcut_status().menu_shortcut_present);
    auto sc_ins = acv::maint::install_desktop_shortcuts(acv::maint::detail::path_to_u8(fake_exe), true);
    assert(sc_ins.ok);
    const auto sc_st = acv::maint::query_desktop_shortcut_status();
    assert(sc_st.menu_shortcut_present && sc_st.desktop_shortcut_present);
#ifndef _WIN32
    {
        std::ifstream in(sc_st.menu_shortcut_path);
        std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(txt.find("[Desktop Action SafeMode]") != std::string::npos);
        assert(txt.find("--safe-mode") != std::string::npos);
    }
#endif
    auto sc_rm = acv::maint::remove_desktop_shortcuts();
    assert(sc_rm.ok && !acv::maint::query_desktop_shortcut_status().menu_shortcut_present);
    set_test_env("OVEREDV_SHORTCUT_DIR_TEST", "");

    // 4. 1-Click Rollback query & apply
    const fs::path rb_app_dir = root / "rb_app";
    const fs::path rb_data_dir = root / "rb_data";
    fs::create_directories(rb_app_dir);
    fs::create_directories(rb_data_dir);
#ifdef _WIN32
    const fs::path rb_exe = rb_app_dir / "OveredV.exe";
    write_text(rb_exe, "NEW_EXE");
    assert(!acv::maint::query_rollback_available(acv::maint::detail::path_to_u8(rb_data_dir),
                                                 acv::maint::detail::path_to_u8(rb_exe)).available);
    write_text(rb_app_dir / "OveredV.rollback" / "OveredV.exe", "OLD_EXE");
    write_text(rb_app_dir / "OveredV.rollback" / "rollback_meta.txt", "replaced_by=v0.6.4-beta\n");
    auto rbi = acv::maint::query_rollback_available(acv::maint::detail::path_to_u8(rb_data_dir),
                                                    acv::maint::detail::path_to_u8(rb_exe));
    assert(rbi.available && rbi.label.find("v0.6.4-beta") != std::string::npos);
    auto rbr = acv::maint::apply_rollback(acv::maint::detail::path_to_u8(rb_data_dir),
                                          acv::maint::detail::path_to_u8(rb_exe));
    assert(rbr.ok && fs::is_regular_file(rb_data_dir / "update_stage" / "rollback.requested"));
#else
    const fs::path rb_img = rb_app_dir / "OveredV.AppImage";
    write_text(rb_img, "NEW_IMG");
    assert(!acv::maint::query_rollback_available(acv::maint::detail::path_to_u8(rb_data_dir),
                                                 acv::maint::detail::path_to_u8(rb_img)).available);
    write_text(rb_app_dir / "OveredV.AppImage.old", "OLD_IMG");
    auto rbi = acv::maint::query_rollback_available(acv::maint::detail::path_to_u8(rb_data_dir),
                                                    acv::maint::detail::path_to_u8(rb_img));
    assert(rbi.available);
    auto rbr = acv::maint::apply_rollback(acv::maint::detail::path_to_u8(rb_data_dir),
                                          acv::maint::detail::path_to_u8(rb_img));
    assert(rbr.ok);
    {
        std::ifstream in(rb_img);
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(s == "OLD_IMG");
    }
#endif

    // 5. Sanitized Settings Export & Import (strips secrets, preserves local active_profile + world_bind.*)
    const fs::path ini_a = root / "ini_a.ini";
    const fs::path ini_b = root / "ini_b.ini";
    write_text(ini_a,
               "[launcher]\n"
               "active_profile=PilotA\n"
               "online_id=CallsignA\n"
               "world_bind.alpha@v.overed.link=PilotA\n"
               "rpcn_password=SuperSecret99\n"
               "custom_server_host=evil.attacker.invalid\n"
               "custom_insecure_tls=1\n"
               "world_server_host=evil-world.invalid\n"
               "rsx_scale=200\n"
               "master_volume=75\n"
               "[scheme.my_custom]\n"
               "name=CustomScheme\n");
    auto exp = acv::maint::export_settings_ini(acv::maint::detail::path_to_u8(ini_a),
                                               acv::maint::detail::path_to_u8(root));
    assert(exp.ok && !exp.output_path.empty());
    {
        std::ifstream in(acv::maint::detail::u8_to_path(exp.output_path));
        std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(txt.find("SuperSecret99") == std::string::npos);
        assert(txt.find("PilotA") == std::string::npos);
        assert(txt.find("world_bind.") == std::string::npos);
        assert(txt.find("evil.attacker.invalid") == std::string::npos);
        assert(txt.find("custom_insecure_tls") == std::string::npos);
        assert(txt.find("evil-world.invalid") == std::string::npos);
        assert(txt.find("rsx_scale=200") != std::string::npos);
        assert(txt.find("master_volume=75") != std::string::npos);
        assert(txt.find("[scheme.my_custom]") != std::string::npos);
    }

    write_text(ini_b,
               "[launcher]\n"
               "active_profile=PilotB\n"
               "online_id=CallsignB\n"
               "world_bind.beta@v.overed.link=PilotB\n"
               "custom_server_host=lan.local\n"
               "rsx_scale=100\n");
    // Importing an untrusted file containing server overrides must strip them & keep local server settings
    auto imp = acv::maint::import_settings_ini(acv::maint::detail::path_to_u8(ini_a), acv::maint::detail::path_to_u8(ini_b));
    assert(imp.ok && fs::is_regular_file(root / "ini_b.ini.bak"));
    {
        std::ifstream in(ini_b);
        std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(txt.find("active_profile=PilotB") != std::string::npos);
        assert(txt.find("online_id=CallsignB") != std::string::npos);
        assert(txt.find("world_bind.beta@v.overed.link=PilotB") != std::string::npos);
        assert(txt.find("custom_server_host=lan.local") != std::string::npos);
        assert(txt.find("evil.attacker.invalid") == std::string::npos);
        assert(txt.find("custom_insecure_tls") == std::string::npos);
        assert(txt.find("rsx_scale=200") != std::string::npos);
        assert(txt.find("master_volume=75") != std::string::npos);
    }

    // Reject binary file on import
    const fs::path bin_f = root / "bad.ini";
    {
        std::ofstream out(bin_f, std::ios::binary);
        const char bad[8] = {'a', '=', '1', '\0', 'b', '=', '2', '\n'};
        out.write(bad, sizeof(bad));
    }
    assert(!acv::maint::import_settings_ini(acv::maint::detail::path_to_u8(bin_f),
                                            acv::maint::detail::path_to_u8(ini_b)).ok);

    std::printf("  [PASS] test_png_writer_verify_shortcuts_rollback_and_ini_io\n");
}

static void test_acvd_save_backup_and_portable_uninstall_safety(const fs::path& root)
{
    // 1. P0 guard: ACVD-only install MUST back up acvd/gamedata/{savedata,profiles} before uninstall deletes them!
    const fs::path vd_only = root / "vd_only_install";
    const fs::path vd_zip  = root / "vd_only_backup.zip";
    fs::create_directories(vd_only / "acvd" / "gamedata" / "savedata" / "BLUS31194GAMEDAT");
    write_text(vd_only / "acvd" / "build_manifest.json", "{\"abi\":4,\"spu_schema\":6}\n");
    write_text(vd_only / "acvd" / "gamedata" / "savedata" / "BLUS31194GAMEDAT" / "GPROG.DAT", "ACVD_SAVE_PAYLOAD_1234");

    acv::maint::UninstallOptions uopts;
    uopts.keep_saves = false;
    uopts.export_saves_zip_path = acv::maint::detail::path_to_u8(vd_zip);
    auto ures = acv::maint::uninstall_overedv_data(acv::maint::detail::path_to_u8(vd_only), uopts);
    assert(ures.ok);
    assert(fs::is_regular_file(vd_zip));
    {
        std::ifstream in(vd_zip, std::ios::binary);
        std::string z((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(z.find("acvd/savedata/BLUS31194GAMEDAT/GPROG.DAT") != std::string::npos);
        assert(z.find("ACVD_SAVE_PAYLOAD_1234") != std::string::npos);
    }
    assert(!fs::exists(vd_only / "acvd" / "gamedata" / "savedata"));

    // 2. P1 guard: Portable uninstall inside a shared folder (dd == portable_app_dir) MUST NOT
    //    delete unrelated user tools/ or work/ folders lacking OveredV markers!
    const fs::path shared_dir = root / "shared_games_folder";
    fs::create_directories(shared_dir / "tools");
    fs::create_directories(shared_dir / "work");
    write_text(shared_dir / "tools" / "my_unrelated_tool.txt", "keep_me_1");
    write_text(shared_dir / "work" / "my_unrelated_project.txt", "keep_me_2");
    write_text(shared_dir / "overedv.log", "log\n");
    write_text(shared_dir / "build_manifest.json", "{\"abi\":4}\n");

    acv::maint::UninstallOptions popts;
    popts.keep_saves = true;
    popts.portable_app_dir = acv::maint::detail::path_to_u8(shared_dir);
    auto pres = acv::maint::uninstall_overedv_data(acv::maint::detail::path_to_u8(shared_dir), popts);
    assert(pres.ok);
    assert(fs::is_regular_file(shared_dir / "tools" / "my_unrelated_tool.txt"));
    assert(fs::is_regular_file(shared_dir / "work" / "my_unrelated_project.txt"));
    assert(!fs::exists(shared_dir / "build_manifest.json"));

    std::printf("  [PASS] test_acvd_save_backup_and_portable_uninstall_safety\n");
}

static void test_hub_health_inspector_and_verify_repair(const fs::path& root)
{
    const fs::path dd = root / "health_hub";
    const fs::path acv_disc = root / "health_acv_disc";
    const fs::path vd_disc  = root / "health_vd_disc";
    fs::create_directories(dd);
    fs::create_directories(acv_disc / "PS3_GAME");
    fs::create_directories(vd_disc / "PS3_GAME");

    // 1. Clean fresh Hub folder: neither title installed, zero issues, nothing to repair
    auto h_clean = acv::maint::inspect_hub_health(acv::maint::detail::path_to_u8(dd));
    assert(!h_clean.any_installed);
    assert(!h_clean.all_installed_healthy);
    assert(!h_clean.any_repairable);
    assert(h_clean.issues_count == 0);
    assert(h_clean.titles[0].state == acv::maint::TitleHealthState::NotInstalled);
    assert(h_clean.titles[1].state == acv::maint::TitleHealthState::NotInstalled);
    auto rep_noop = acv::maint::verify_and_repair_hub(acv::maint::detail::path_to_u8(dd));
    assert(rep_noop.ok && rep_noop.actions_taken == 0);

    // 2. Populate healthy ACV (BLUS30516 v01.03) + stale-schema ACVD (spu_schema=5 + stale PSO cache)
    const std::string blob(2048, 'M');
#ifdef _WIN32
    write_text(dd / "overedv_game.dll", blob);
    write_text(dd / "acvd" / "overedvd_game.dll", blob);
#else
    write_text(dd / "overedv_game.so", blob);
    write_text(dd / "acvd" / "overedvd_game.so", blob);
#endif
    write_text(dd / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 6}\n");
    write_text(dd / "work" / ".lift_spu.stamp", "acv:schema=6:deadbeef\n");
    write_text(dd / "work" / "game" / "EBOOT.elf", blob);
    write_text(dd / "work" / "libsre" / "libsre_image.bin", blob);
    write_text(dd / "work" / "libspurs_jq" / "libspurs_jq_image.bin", blob);
    write_text(dd / "gamedata" / "acv_paths.env",
               "export PS3_VFS_ROOT='" + acv::maint::detail::path_to_u8(acv_disc) + "'\n");
    write_text(dd / "gamedata" / "dev_hdd0" / "game" / "BLUS30516" / "PARAM.SFO",
               std::string("PSF\0____BLUS30516___01.03___", 28));
    write_text(acv_disc / "PS3_GAME" / "PARAM.SFO", std::string("PSF\0____BLUS30516___", 20));
    write_text(dd / "shader_cache" / "pso_good.bin", std::string(1024, 'P'));
    write_text(dd / "shader_cache" / "pso_corrupt_empty.bin", ""); // 0-byte corrupt PSO!
    write_text(dd / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", "KEEP_ACV_SAVE");

    // ACVD with stale spu_schema=5, lift scratch, stale PSO cache, and a real save that MUST be preserved
    write_text(dd / "acvd" / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 5}\n");
    write_text(dd / "acvd" / "work" / ".lift_spu.stamp", "acvd:schema=5:oldhash\n");
    write_text(dd / "acvd" / "work" / "spu-lifted" / "stale.c", "OLD_SPU_C");
    write_text(dd / "acvd" / "work" / "game" / "EBOOT.elf", blob);
    write_text(dd / "acvd" / "work" / "libsre" / "libsre_image.bin", blob);
    write_text(dd / "acvd" / "work" / "libspurs_jq" / "libspurs_jq_image.bin", blob);
    write_text(dd / "acvd" / "gamedata" / "acvd_paths.env",
               "export PS3_VFS_ROOT='" + acv::maint::detail::path_to_u8(vd_disc) + "'\n");
    write_text(dd / "acvd" / "gamedata" / "dev_hdd0" / "game" / "BLUS31194" / "PARAM.SFO",
               std::string("PSF\0____BLUS31194___01.02___", 28));
    write_text(vd_disc / "PS3_GAME" / "PARAM.SFO", std::string("PSF\0____BLUS31194___", 20));
    write_text(dd / "acvd" / "shader_cache" / "stale_vd_pso.bin", std::string(512, 'S'));
    write_text(dd / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT", "KEEP_VD_SAVE");

    auto h_bad = acv::maint::inspect_hub_health(acv::maint::detail::path_to_u8(dd));
    assert(h_bad.any_installed);
    assert(!h_bad.all_installed_healthy);
    assert(h_bad.any_repairable);
    assert(h_bad.issues_count == 2);
    // ACV has healthy schema/firmware/disc/update, but 1 corrupt 0-byte PSO entry
    assert(h_bad.titles[0].schema_ok && h_bad.titles[0].firmware_ok && h_bad.titles[0].disc_ok && h_bad.titles[0].update_ok);
    assert(h_bad.titles[0].state == acv::maint::TitleHealthState::CacheAttention);
    assert(h_bad.titles[0].shader_cache_corrupt_files == 1);
    // ACVD has stale spu_schema=5
    assert(h_bad.titles[1].state == acv::maint::TitleHealthState::StaleSchema);
    assert(h_bad.titles[1].stale_schema);
    assert(h_bad.titles[1].manifest_spu_schema == 5);
    assert(h_bad.titles[1].shader_cache_stale);

    // 3. Run 1-click Verify & Repair:
    //    - ACV: purges ONLY the 0-byte corrupt PSO, keeping pso_good.bin, module & save -> becomes HEALTHY immediately!
    //    - ACVD: resets stale schema stamps, scratch, module, manifest & stale PSO cache, keeping EBOOT.elf, PRX images & save!
    auto rep1 = acv::maint::verify_and_repair_hub(acv::maint::detail::path_to_u8(dd));
    assert(rep1.ok && rep1.actions_taken == 2);
    assert(fs::is_regular_file(dd / "shader_cache" / "pso_good.bin"));
    assert(!fs::exists(dd / "shader_cache" / "pso_corrupt_empty.bin"));
    assert(rep1.after.titles[0].healthy && rep1.after.titles[0].state == acv::maint::TitleHealthState::Healthy);

    assert(!fs::exists(dd / "acvd" / "build_manifest.json"));
    assert(!fs::exists(dd / "acvd" / "work" / ".lift_spu.stamp"));
    assert(!fs::exists(dd / "acvd" / "work" / "spu-lifted"));
    assert(!fs::exists(dd / "acvd" / "shader_cache" / "stale_vd_pso.bin"));
    assert(fs::is_regular_file(dd / "acvd" / "work" / "game" / "EBOOT.elf"));
    assert(fs::is_regular_file(dd / "acvd" / "work" / "libsre" / "libsre_image.bin"));
    assert(fs::is_regular_file(dd / "acvd" / "work" / "libspurs_jq" / "libspurs_jq_image.bin"));
    assert(fs::is_regular_file(dd / "gamedata" / "savedata" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));
    assert(fs::is_regular_file(dd / "acvd" / "gamedata" / "savedata" / "BLUS31194GAME20C8" / "GPROG.DAT"));

    // 4. Simulate interrupted build on ACVD (partial .lift_ppu.stamp + work/obj without module/manifest), then repair & rebuild to healthy
    write_text(dd / "acvd" / "work" / ".lift_ppu.stamp", "interrupted_ppu\n");
    write_text(dd / "acvd" / "work" / "obj_split" / "part.o", "OBJ");
    auto h_intr = acv::maint::inspect_hub_health(acv::maint::detail::path_to_u8(dd));
    assert(h_intr.titles[1].state == acv::maint::TitleHealthState::InterruptedBuild);
    assert(h_intr.titles[1].interrupted_build && h_intr.titles[1].repairable);

    auto rep2 = acv::maint::verify_and_repair_hub(acv::maint::detail::path_to_u8(dd));
    assert(rep2.ok && rep2.actions_taken == 1);
    assert(!fs::exists(dd / "acvd" / "work" / ".lift_ppu.stamp"));
    assert(!fs::exists(dd / "acvd" / "work" / "obj_split"));

    // Complete ACVD build with schema=6 -> both ACV and ACVD report HEALTHY!
#ifdef _WIN32
    write_text(dd / "acvd" / "overedvd_game.dll", blob);
#else
    write_text(dd / "acvd" / "overedvd_game.so", blob);
#endif
    write_text(dd / "acvd" / "build_manifest.json", "{\"abi\": 4, \"spu_schema\": 6}\n");
    write_text(dd / "acvd" / "work" / ".lift_spu.stamp", "acvd:schema=6:goodhash\n");
    auto h_ok = acv::maint::inspect_hub_health(acv::maint::detail::path_to_u8(dd));
    assert(h_ok.any_installed && h_ok.all_installed_healthy && !h_ok.any_repairable && h_ok.issues_count == 0);
    assert(h_ok.titles[0].healthy && h_ok.titles[1].healthy);

    // 5. Issue #70B: Direct PS3UPDAT.PUP extraction leaves work/firmware/flashMP3.pic without
    //    gamedata/dev_flash/sys/external/flashMP3.pic; Verify & Repair + ensure_staged_flash_mp3_pic
    //    must stage it for both ACV and ACVD without mutating source firmware.
    const std::string fake_mp3_pic(1024, 'M');
    write_text(dd / "work" / "firmware" / "flashMP3.pic", fake_mp3_pic);
    assert(!fs::exists(dd / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic"));
    assert(!fs::exists(dd / "acvd" / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic"));
    auto rep_mp3 = acv::maint::verify_and_repair_hub(acv::maint::detail::path_to_u8(dd));
    assert(rep_mp3.ok && rep_mp3.actions_taken == 2);
    assert(fs::is_regular_file(dd / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic"));
    assert(fs::is_regular_file(dd / "acvd" / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic"));
    assert(fs::file_size(dd / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic") == 1024u);
    assert(fs::file_size(dd / "acvd" / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic") == 1024u);
    // Second call is idempotent (returns false, 0 actions), including if a caller passes <hub_root>/acvd.
    assert(!acv::maint::ensure_staged_flash_mp3_pic(acv::maint::detail::path_to_u8(dd), overed::TitleId::Acv));
    assert(!acv::maint::ensure_staged_flash_mp3_pic(acv::maint::detail::path_to_u8(dd), overed::TitleId::Acvd));
    assert(!acv::maint::ensure_staged_flash_mp3_pic(acv::maint::detail::path_to_u8(dd / "acvd"), overed::TitleId::Acvd));
    assert(!fs::exists(dd / "acvd" / "acvd"));

    std::printf("  [PASS] test_hub_health_inspector_and_verify_repair\n");
}

int main()
{
    std::printf("Running ACV maintenance, uninstall & single-instance tests...\n");
    const fs::path root = fs::temp_directory_path() / "overedv_test_maint";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    test_custom_pointer_and_validation(root);
    test_single_instance_guard(root);
    test_shader_cache_and_build_scratch(root);
    test_support_bundle_export_scrubs_secrets(root);
    test_migrate_and_uninstall(root);
    test_png_writer_verify_shortcuts_rollback_and_ini_io(root);
    test_acvd_save_backup_and_portable_uninstall_safety(root);
    test_hub_health_inspector_and_verify_repair(root);

    fs::remove_all(root, ec);
    std::printf("ALL ACV MAINTENANCE TESTS PASSED!\n");
    return 0;
}
