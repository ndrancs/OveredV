#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "overed_title.h"

namespace fs = std::filesystem;

static int g_mock_acvd_calls = 0;
static int mock_acvd_resolve(const void*, uint64_t count)
{
    g_mock_acvd_calls += static_cast<int>(count);
    return 0;
}

int main()
{
    std::printf("Running Overed multi-title descriptor & dispatch tests...\n");

    const auto& acv = overed::title_descriptor(overed::TitleId::Acv);
    assert(std::strcmp(acv.key, "acv") == 0);
    assert(std::strcmp(acv.maturity_badge, "BETA") == 0);
    assert(std::strcmp(acv.title_id, "BLUS30516") == 0);
    assert(std::strcmp(acv.update_version, "01.03") == 0);
    assert(std::strcmp(acv.np_comm_id, "NPWR03050_00") == 0);
    assert(std::strcmp(acv.np_service_id, "UP0700-BLUS30516_00") == 0);
    assert(std::strcmp(acv.default_server_host, "v.overed.link") == 0);
    assert(acv.default_world_port == 50017);
    assert(std::strcmp(acv.data_subdir, "") == 0);
    assert(acv.expected_abi == 4 && acv.expected_spu_schema == 6);
    assert(acv.online_enabled && acv.world_enabled && acv.builder_ready);

    const auto& acvd = overed::title_descriptor(overed::TitleId::Acvd);
    assert(std::strcmp(acvd.key, "acvd") == 0);
    assert(std::strcmp(acvd.maturity_badge, "ALPHA") == 0);
    assert(std::strcmp(acvd.title_id, "BLUS31194") == 0);
    assert(std::strcmp(acvd.update_version, "01.02") == 0);
    assert(std::strcmp(acvd.np_comm_id, "NPWR04749_00") == 0);
    assert(std::strcmp(acvd.np_service_id, "UP0700-BLUS31194_00") == 0);
    assert(std::strcmp(acvd.default_server_host, "vd.overed.link") == 0);
    assert(acvd.default_world_port == 50011);
    assert(std::strcmp(acvd.data_subdir, "acvd") == 0);
    assert(std::strcmp(acvd.save_game_dir, "BLUS31194GAME20C8") == 0);
    assert(acvd.gprog_min_bytes == 0x16B38u);
    assert(acvd.expected_abi == 4 && acvd.expected_spu_schema == 6);
    assert(acvd.online_enabled && acvd.world_enabled && acvd.builder_ready);

    /* Key parser */
    assert(overed::title_id_from_key(nullptr) == overed::TitleId::Acv);
    assert(overed::title_id_from_key("") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("acv") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("ACVD") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("vd") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("BLUS31194") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("NPWR04749_00") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("OveredV - Armored Core: Verdict Day") == overed::TitleId::Acvd);
    assert(overed::title_id_from_key("OveredV - Armored Core V") == overed::TitleId::Acv);
    assert(overed::title_id_from_key("unknown") == overed::TitleId::Acv);

    /* Data root isolation: ACV preserves base_data_dir unchanged; ACVD isolates under base_data_dir/acvd */
    const fs::path base = fs::path("overedv_data");
    assert(overed::title_root_dir(base, overed::TitleId::Acv) == base);
    assert(overed::title_root_dir(base, overed::TitleId::Acvd) == base / "acvd");

#ifdef _WIN32
    assert(overed::title_module_filename(overed::TitleId::Acv) == "overedv_game.dll");
    assert(overed::title_module_filename(overed::TitleId::Acvd) == "overedvd_game.dll");
#else
    assert(overed::title_module_filename(overed::TitleId::Acv) == "overedv_game.so");
    assert(overed::title_module_filename(overed::TitleId::Acvd) == "overedvd_game.so");
#endif

    /* Official OveredLink host allowlist */
    assert(overed::is_official_overed_host("v.overed.link"));
    assert(overed::is_official_overed_host("V.OVERED.LINK"));
    assert(overed::is_official_overed_host("vd.overed.link"));
    assert(!overed::is_official_overed_host("overed.link"));
    assert(!overed::is_official_overed_host("evil.overed.link"));

    /* TitleHooks dispatch registry */
    assert(overed::find_title_hooks(overed::TitleId::Acvd) == nullptr);
    overed::register_title_hooks({overed::TitleId::Acvd, mock_acvd_resolve, nullptr});
    const auto* h = overed::find_title_hooks(overed::TitleId::Acvd);
    assert(h != nullptr && h->resolve_lifted != nullptr);
    assert(h->resolve_lifted(nullptr, 42) == 0);
    assert(g_mock_acvd_calls == 42);

    std::printf("ALL OVERED TITLE TESTS PASSED!\n");
    return 0;
}
