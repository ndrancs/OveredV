/*
 * Standalone unit tests for the SDL-free Setup Engine (port/acv_setup_engine.h, M2A).
 * Compiles with zero SDL2 dependency so both overedv-setup and acv_menu share it cleanly.
 */
#include "acv_setup_engine.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static void test_json_helpers()
{
    using namespace acv::setup;

    /* Escapes + UTF-16 surrogate pair (\uD83D\uDE80 = U+1F680) + BMP unicode */
    assert(json_unescape("a\\nb\\tc\\\"d\\\\e\\/f") == "a\nb\tc\"d\\e/f");
    assert(json_unescape("\\u0041\\u3042") == "A\xE3\x81\x82");
    assert(json_unescape("\\uD83D\\uDE80") == "\xF0\x9F\x9A\x80");

    /* Strict top-level key matching (nested keys with same name must not shadow) */
    const std::string doc =
        R"({"nested":{"name":"inner","ok":false},"name":"outer \"v1\"","ok":true,"frac":0.75,"neg":-1.5e2})";
    assert(json_get_string(doc, "name") == "outer \"v1\"");
    assert(json_get_bool(doc, "ok", false) == true);
    assert(std::fabs(json_get_number(doc, "frac", 0.0) - 0.75) < 1e-9);
    assert(std::fabs(json_get_number(doc, "neg", 0.0) - (-150.0)) < 1e-9);
    assert(json_get_string(json_get_object(doc, "nested"), "name") == "inner");
    assert(json_get_bool(json_get_object(doc, "nested"), "ok", true) == false);
    assert(json_get_string(doc, "missing", "fallback") == "fallback");

    std::printf("  [PASS] test_json_helpers\n");
}

static void test_setup_app_json_state_machine()
{
    using namespace acv::setup;

    SetupApp app;
    app.data_dir = "/tmp/dummy_data";
    app.override_disc = "/tmp/disc";
    app.override_fw = "/tmp/dev_flash";
    app.import_save = true;

    const auto argv = app.base_builder_argv("--build");
    bool saw_build = false, saw_vfs = false, saw_fw = false, saw_import = false, saw_title_acv = false;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (argv[i] == "--build") saw_build = true;
        if (argv[i] == "--title" && i + 1 < argv.size() && argv[i + 1] == "acv") saw_title_acv = true;
        if (argv[i] == "--vfs-root" && i + 1 < argv.size() && argv[i + 1] == "/tmp/disc") saw_vfs = true;
        if (argv[i] == "--firmware" && i + 1 < argv.size() && argv[i + 1] == "/tmp/dev_flash") saw_fw = true;
        if (argv[i] == "--import-save") saw_import = true;
    }
    assert(saw_build && saw_title_acv && saw_vfs && saw_fw && saw_import);

    /* Switching title to ACVD resets title-specific overrides & passes --title acvd */
    app.set_title(overed::TitleId::Acvd);
    assert(app.override_disc.empty() && app.override_eboot.empty());
    assert(app.override_fw == "/tmp/dev_flash"); /* shared PS3 firmware preserved */
    const auto argv_vd = app.base_builder_argv("--scan");
    bool saw_title_acvd = false;
    for (size_t i = 0; i + 1 < argv_vd.size(); ++i) {
        if (argv_vd[i] == "--title" && argv_vd[i + 1] == "acvd") saw_title_acvd = true;
    }
    assert(saw_title_acvd);
    app.set_title(overed::TitleId::Acv);

    /* 1. Scan event populates ScanState cleanly (including optional per-SKU serial/region/version) */
    app.handle_json_line(
        R"({"type":"scan","disc":{"ok":true,"kind":"folder","path":"D:/ACV","sku_serial":"BLUS30516","region":"US","app_ver":"01.00","message":"BLUS30516 ready"},)"
        R"("eboot":{"ok":true,"status":"decrypted","elf_path":"EBOOT.elf","detected_sku":"BLUS30516","detected_version":"01.03","message":"Ready"},)"
        R"("firmware":{"ok":true,"status":"ready","dev_flash":"fw","message":"28 SPRX"},)"
        R"("rpcs3":{"needed":false,"ok":true,"binary":"","message":"Not needed"},)"
        R"("compiler":{"ok":true,"message":"clang++ 20"},)"
        R"("extras":{"rpcs3_save":"save0","dlc_rap":"dlc.rap"},)"
        R"("already_built":false,"can_build":true})");
    assert(app.scan.loaded);
    assert(app.scan.disc_ok && app.scan.disc_kind == "folder" && app.scan.disc_path == "D:/ACV");
    assert(app.scan.disc_sku_serial == "BLUS30516" && app.scan.disc_region == "US" && app.scan.disc_app_ver == "01.00");
    assert(app.scan.eboot_ok && app.scan.eboot_path == "EBOOT.elf");
    assert(app.scan.eboot_detected_sku == "BLUS30516" && app.scan.eboot_detected_ver == "01.03");
    assert(app.scan.fw_ok && app.scan.fw_path == "fw");
    assert(!app.scan.rpcs3_needed && app.scan.rpcs3_ok);
    assert(app.scan.compiler_ok && app.scan.can_build && !app.scan.already_built);
    assert(app.scan.rpcs3_save == "save0" && app.scan.dlc_rap == "dlc.rap");

    /* 2. Step, progress (clamped), and log events */
    app.handle_json_line(R"({"type":"step","index":3,"total":7,"name":"Lifting PPU","detail":"BLUS30516"})");
    assert(app.step_index == 3 && app.step_total == 7 && app.step_name == "Lifting PPU");
    app.handle_json_line(R"({"type":"progress","fraction":1.42,"eta_s":12.5,"label":"50/50"})");
    assert(app.progress_frac == 1.0 && std::fabs(app.eta_s - 12.5) < 1e-6 && app.progress_label == "50/50");
    app.handle_json_line(R"({"type":"log","line":"compiled unit 1"})");
    app.handle_json_line("plain stdout line");
    assert(app.logs.size() >= 3);

    /* 3. Done event transitions to ViewMode::Done */
    app.handle_json_line(R"({"type":"done","game_module":"overedv_game.so"})");
    assert(app.mode == ViewMode::Done && app.done_module == "overedv_game.so");

    /* 4. Error event transitions to ViewMode::Error (unless cancel_requested) & formats clipboard text */
    app.cancel_requested.store(true);
    app.handle_json_line(R"({"type":"error","message":"cancelled","detail":"ignored"})");
    assert(app.mode == ViewMode::Done);

    app.cancel_requested.store(false);
    app.handle_json_line(
        R"({"type":"error","message":"Missing EBOOT","detail":"Line 1\nLine 2","log_path":"/tmp/b.log"})");
    assert(app.mode == ViewMode::Error);
    assert(app.error_msg == "Missing EBOOT");
    assert(app.error_log_path == "/tmp/b.log");
    const std::string clip = app.build_clipboard_error_text();
    assert(clip.find("OveredV Setup Error") != std::string::npos);
    assert(clip.find("Missing EBOOT") != std::string::npos);
    assert(clip.find("/tmp/b.log") != std::string::npos);

    std::printf("  [PASS] test_setup_app_json_state_machine\n");
}

static void test_writable_probe_and_bootstrap_lock()
{
    using namespace acv::setup;

    const fs::path tmp = fs::temp_directory_path() / "acv_setup_engine_test";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    assert(setup_writable_probe(path_u8(tmp)));
    assert(!setup_writable_probe(path_u8(tmp / "nonexistent_dir")));

    std::atomic<bool> cancel{false};
    {
        BootstrapLock lock;
        assert(lock.acquire(tmp / "bootstrap.lock", cancel));
    }

    fs::remove_all(tmp, ec);
    std::printf("  [PASS] test_writable_probe_and_bootstrap_lock\n");
}

int main()
{
    std::printf("Running ACV SDL-free setup engine unit tests...\n");
    test_json_helpers();
    test_setup_app_json_state_machine();
    test_writable_probe_and_bootstrap_lock();
    std::printf("ALL ACV SETUP ENGINE TESTS PASSED!\n");
    return 0;
}
