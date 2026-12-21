#include "acv_launch_plan.h"

#include <cassert>
#include <cstdio>

extern "C" void ps3_setenv(const char*, const char*) {}

namespace {

acv::LauncherConfig make_base_cfg()
{
    acv::LauncherConfig cfg;
    cfg.active_profile = "default";
    cfg.servers = {
        { "Offline",     acv::NetMode::Offline,     "",              0,     "", true },
        { "Overed",      acv::NetMode::Overed,      "v.overed.link", 31313, "", true },
        { "Independent", acv::NetMode::Independent, "v.overed.link", 36100, "", true },
        { "Custom",      acv::NetMode::Custom,      "127.0.0.1",     36100, "", false },
    };
    cfg.active_server_idx = static_cast<int>(acv::NetMode::Overed);
    cfg.world_mode = true;
    cfg.rpcn_verified = true;
    cfg.rpcn_username = "Gilgamesh";
    cfg.rpcn_cred_host = "v.overed.link";
    cfg.world_server_host = "v.overed.link";

    acv::SaveProfileInfo p_def;
    p_def.id = "default";
    p_def.display_name = "Default";
    p_def.has_save = true;
    p_def.world_synced = false;

    acv::SaveProfileInfo p_world;
    p_world.id = "world_Gilgamesh";
    p_world.display_name = "Gilgamesh";
    p_world.online_pilot_name = "Enkidu";
    p_world.has_save = true;
    p_world.world_synced = true;
    p_world.world_account = "Gilgamesh";
    p_world.world_host = "v.overed.link";

    acv::SaveProfileInfo p_indep;
    p_indep.id = "pvp_alt";
    p_indep.display_name = "PvP Alt";
    p_indep.has_save = true;
    p_indep.world_synced = false;

    cfg.profiles = { p_def, p_world, p_indep };
    return cfg;
}

void test_filter_hides_world_profiles()
{
    const auto cfg = make_base_cfg();
    const auto idxs = acv::filter_independent_profile_indices(cfg);
    assert(idxs.size() == 2);
    assert(cfg.profiles[static_cast<size_t>(idxs[0])].id == "default");
    assert(cfg.profiles[static_cast<size_t>(idxs[1])].id == "pvp_alt");
    std::printf("  [PASS] test_filter_hides_world_profiles\n");
}

void test_world_mode_plan_resolution()
{
    auto cfg = make_base_cfg();
    const auto plan = acv::resolve_launch_plan(
        acv::LaunchIntent::WorldMode, cfg, 0, "pvp_alt", true, true, true);
    assert(plan.ready);
    assert(!plan.needs_auth);
    assert(plan.world_mode);
    assert(plan.net_mode == acv::NetMode::Overed);
    assert(plan.profile_id == "world_Gilgamesh");
    assert(plan.profile_label == "Enkidu");
    assert(plan.summary_pill.find("WORLD MODE") != std::string::npos);
    assert(plan.summary_pill.find("world_Gilgamesh") != std::string::npos);
    assert(plan.summary_pill.find("server record found") != std::string::npos);

    /* Unverified account blocks cleanly with needs_auth. */
    cfg.rpcn_verified = false;
    const auto unauth = acv::resolve_launch_plan(
        acv::LaunchIntent::WorldMode, cfg, 0, "", false, false, false);
    assert(!unauth.ready);
    assert(unauth.needs_auth);
    assert(!unauth.block_reason.empty());
    std::printf("  [PASS] test_world_mode_plan_resolution\n");
}

void test_free_battle_and_independent_never_pick_world_slot()
{
    auto cfg = make_base_cfg();
    cfg.active_profile = "world_Gilgamesh";

    /* Free Battle with Overed account falls back to non-world local slot instead of world_Gilgamesh. */
    const auto fb = acv::resolve_launch_plan(
        acv::LaunchIntent::FreeBattleOvered, cfg, 0, "world_Gilgamesh", true, true, true);
    assert(fb.ready);
    assert(!fb.world_mode);
    assert(fb.net_mode == acv::NetMode::Overed);
    assert(fb.profile_id == "default");
    assert(fb.summary_pill.find("FREE BATTLE") != std::string::npos);

    /* Independent mode rejects a world slot ID even if explicitly passed, falling back to non-world. */
    const auto indep = acv::resolve_launch_plan(
        acv::LaunchIntent::Independent, cfg, 1, "world_Gilgamesh", false, false, false);
    assert(indep.ready);
    assert(!indep.world_mode);
    assert(indep.net_mode == acv::NetMode::Offline);
    assert(indep.profile_id == "default");
    assert(indep.summary_pill.find("Offline Solo") != std::string::npos);

    /* Explicit Independent non-world slot is honored cleanly. */
    const auto indep2 = acv::resolve_launch_plan(
        acv::LaunchIntent::Independent, cfg, 0, "pvp_alt", false, false, false);
    assert(indep2.ready);
    assert(indep2.profile_id == "pvp_alt");
    assert(indep2.net_mode == acv::NetMode::Independent);
    assert(indep2.summary_pill.find("Official Relay") != std::string::npos);
    std::printf("  [PASS] test_free_battle_and_independent_never_pick_world_slot\n");
}

void test_all_world_synced_synthesizes_fresh_independent_slot()
{
    auto cfg = make_base_cfg();
    /* Mark every existing profile (including "default") as world_synced. */
    cfg.profiles.resize(2);
    cfg.profiles[0].world_synced = true;
    cfg.profiles[0].world_account = "Gilgamesh";
    cfg.profiles[1].world_synced = true;
    cfg.active_profile = "default";

    const auto fb = acv::resolve_launch_plan(
        acv::LaunchIntent::FreeBattleOvered, cfg, 0, "default", true, true, true);
    assert(fb.ready);
    assert(!fb.world_mode);
    assert(fb.profile_id == "independent");
    assert(fb.will_create_slot);

    const auto indep = acv::resolve_launch_plan(
        acv::LaunchIntent::Independent, cfg, 1, "default", false, false, false);
    assert(indep.ready);
    assert(!indep.world_mode);
    assert(indep.profile_id == "independent");
    assert(indep.will_create_slot);

    /* If "independent" is also taken by a world_synced slot, pick "independent_2". */
    acv::SaveProfileInfo p_ind_world;
    p_ind_world.id = "independent";
    p_ind_world.display_name = "Independent";
    p_ind_world.has_save = true;
    p_ind_world.world_synced = true;
    cfg.profiles.push_back(p_ind_world);

    const auto indep2 = acv::resolve_launch_plan(
        acv::LaunchIntent::Independent, cfg, 1, "", false, false, false);
    assert(indep2.ready);
    assert(indep2.profile_id == "independent_2");
    assert(indep2.will_create_slot);
    std::printf("  [PASS] test_all_world_synced_synthesizes_fresh_independent_slot\n");
}

void test_acvd_title_derived_defaults_and_world_gate()
{
    auto cfg = make_base_cfg();
    cfg.save_title_is_acvd = true;
    cfg.world_server_host.clear();
    cfg.rpcn_cred_host.clear();

    /* ACVD WorldMode is blocked pre-M4 and derives vd.overed.link */
    const auto wplan = acv::resolve_launch_plan(
        acv::LaunchIntent::WorldMode, cfg, 0, "", false, false, false);
    assert(!wplan.ready);
    assert(!wplan.world_mode);
    assert(wplan.host == "vd.overed.link");
    assert(wplan.block_reason.find("Phase M4") != std::string::npos);

    /* ACVD Independent official relay derives vd.overed.link */
    const auto iplan = acv::resolve_launch_plan(
        acv::LaunchIntent::Independent, cfg, 0, "default", false, false, false);
    assert(iplan.ready);
    assert(iplan.host == "vd.overed.link");
    std::printf("  [PASS] test_acvd_title_derived_defaults_and_world_gate\n");
}

} // namespace

int main()
{
    std::printf("Running ACV LaunchPlan unit tests...\n");
    test_filter_hides_world_profiles();
    test_world_mode_plan_resolution();
    test_free_battle_and_independent_never_pick_world_slot();
    test_all_world_synced_synthesizes_fresh_independent_slot();
    test_acvd_title_derived_defaults_and_world_gate();
    std::printf("ALL ACV LAUNCH PLAN TESTS PASSED!\n");
    return 0;
}
