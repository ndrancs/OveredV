#pragma once
/*
 * OveredV — Unified Save & Launch State Machine (Milestone 2C).
 *
 * Pure, deterministic resolver replacing ad-hoc reads of the 4 persisted flags
 * (net_mode, world_mode, active_profile, rpcn_username). Used by Play buttons,
 * Start-to-launch, Skip-Launcher, and the pre-launch summary pill.
 */

#include "acv_config.h"
#include "overed_title.h"

#include <algorithm>
#include <string>
#include <vector>

namespace acv {

enum class LaunchIntent : uint8_t {
    WorldMode        = 0, /* Overed account -> World Mode (Conquest, Teams, Bosses; 1 synced slot) */
    FreeBattleOvered = 1, /* Overed account -> Free Battle / Crossplay (World Mode OFF)            */
    Independent      = 2, /* No login -> Independent local save (Official Relay / Offline / Custom) */
};

struct LaunchPlan {
    LaunchIntent intent            = LaunchIntent::Independent;
    NetMode      net_mode          = NetMode::Independent;
    bool         world_mode        = false;
    bool         ready             = false;
    bool         needs_auth        = false;
    bool         needs_world_guard = false;
    bool         will_create_slot  = false;
    std::string  account;
    std::string  host;
    std::string  profile_id;
    std::string  profile_label;
    std::string  summary_pill;
    std::string  block_reason;
    WorldSaveGuardResult world_guard;
};

/* Return indices into cfg.profiles for non-World (Independent) saves only. */
inline std::vector<int> filter_independent_profile_indices(const LauncherConfig& cfg)
{
    std::vector<int> out;
    out.reserve(cfg.profiles.size());
    for (int i = 0; i < static_cast<int>(cfg.profiles.size()); ++i) {
        if (!cfg.profiles[static_cast<size_t>(i)].world_synced) {
            out.push_back(i);
        }
    }
    return out;
}

inline const SaveProfileInfo* find_profile_by_id(const LauncherConfig& cfg, const std::string& id)
{
    for (const auto& p : cfg.profiles) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

inline std::string pick_fresh_independent_slot_id(const LauncherConfig& cfg)
{
    const SaveProfileInfo* def = find_profile_by_id(cfg, "default");
    if (!def || !def->world_synced) return "default";
    if (!find_profile_by_id(cfg, "independent")) return "independent";
    for (int n = 2; n < 1000; ++n) {
        std::string cand = "independent_" + std::to_string(n);
        if (!find_profile_by_id(cfg, cand)) return cand;
    }
    return "independent_new";
}

/* Single authoritative launch resolver across PlaySelect, Start, and Skip-Boot. */
inline LaunchPlan resolve_launch_plan(LaunchIntent intent,
                                      const LauncherConfig& cfg,
                                      int indep_net_choice,
                                      const std::string& indep_profile_id,
                                      bool probe_checked,
                                      bool probe_ok,
                                      bool probe_found)
{
    LaunchPlan plan;
    plan.intent = intent;

    const auto& tdesc = overed::title_descriptor(
        cfg.save_title_is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
    const std::string default_host = tdesc.default_server_host;

    if (intent == LaunchIntent::WorldMode || intent == LaunchIntent::FreeBattleOvered) {
        plan.net_mode = NetMode::Overed;
        plan.world_mode = (intent == LaunchIntent::WorldMode);
        plan.account = !active_world_account(cfg).empty() ? active_world_account(cfg) : cfg.rpcn_username;
        plan.host = !active_world_host(cfg).empty()
            ? active_world_host(cfg)
            : (!cfg.rpcn_cred_host.empty() ? cfg.rpcn_cred_host : default_host);

        if (intent == LaunchIntent::WorldMode && !tdesc.world_enabled) {
            plan.ready = false;
            plan.world_mode = false;
            plan.block_reason = std::string(tdesc.short_name) + " World Mode is not enabled yet (Phase M4)";
            plan.summary_pill = std::string(tdesc.short_name) + " WORLD MODE  -  Coming in Phase M4";
            return plan;
        }

        if (!cfg.rpcn_verified || plan.account.empty()) {
            plan.ready = false;
            plan.needs_auth = true;
            plan.block_reason = "Sign in with your Overed account first";
            plan.summary_pill = (intent == LaunchIntent::WorldMode)
                ? "WORLD MODE  -  Sign in with your Overed account"
                : "FREE BATTLE  -  Sign in with your Overed account";
            return plan;
        }

        if (intent == LaunchIntent::WorldMode) {
            const int widx = find_world_profile_for_account(cfg, plan.account, plan.host);
            LauncherConfig eval_cfg = cfg;
            if (eval_cfg.servers.empty()) {
                eval_cfg.servers = {
                    { "Offline",     NetMode::Offline,     "",           0,     "", true },
                    { "Overed",      NetMode::Overed,      default_host, 31313, "", true },
                    { "Independent", NetMode::Independent, default_host, 36100, "", true },
                    { "Custom",      NetMode::Custom,      cfg.custom_server_host, cfg.custom_server_port, "", false },
                };
            }
            eval_cfg.active_server_idx = static_cast<int>(NetMode::Overed);
            eval_cfg.world_mode = true;
            if (widx >= 0 && widx < static_cast<int>(cfg.profiles.size())) {
                const auto& wp = cfg.profiles[static_cast<size_t>(widx)];
                eval_cfg.active_profile = wp.id;
                plan.profile_id = wp.id;
                plan.profile_label = !wp.online_pilot_name.empty() ? wp.online_pilot_name : wp.display_name;
            } else {
                plan.profile_id = world_profile_id_for(plan.account, plan.host);
                plan.profile_label = plan.account;
                plan.will_create_slot = true;
            }
            const bool server_found = (probe_checked && probe_ok && probe_found);
            plan.world_guard = evaluate_world_save_launch_guard(eval_cfg, server_found);
            plan.needs_world_guard = (plan.world_guard.kind != WorldSaveGuardKind::Allow);
            plan.ready = true;

            std::string srv_tag;
            if (probe_checked && probe_ok) {
                srv_tag = probe_found ? "server record found" : "new server pilot";
            } else {
                srv_tag = "checking server";
            }
            plan.summary_pill = "WORLD MODE  -  " + plan.account + "  -  slot " + plan.profile_id + "  -  " + srv_tag;
            return plan;
        }

        /* FreeBattleOvered: Overed account connected for Friends/RPCS3 crossplay, World Mode OFF. */
        const auto indep_idxs = filter_independent_profile_indices(cfg);
        const SaveProfileInfo* chosen = find_profile_by_id(cfg, indep_profile_id);
        if (!chosen || chosen->world_synced) {
            chosen = find_profile_by_id(cfg, cfg.active_profile);
        }
        if (!chosen || chosen->world_synced) {
            if (!indep_idxs.empty()) {
                chosen = &cfg.profiles[static_cast<size_t>(indep_idxs.front())];
            } else {
                chosen = nullptr;
            }
        }
        if (chosen && !chosen->world_synced) {
            plan.profile_id = chosen->id;
            plan.profile_label = chosen->display_name;
        } else {
            plan.profile_id = pick_fresh_independent_slot_id(cfg);
            plan.profile_label = plan.profile_id;
            plan.will_create_slot = true;
        }
        plan.ready = true;
        plan.summary_pill = "FREE BATTLE  -  " + plan.account + "  -  slot " + plan.profile_id + "  -  Overed Crossplay";
        return plan;
    }

    /* Independent mode: zero login, never selects a [WORLD] profile. */
    plan.world_mode = false;
    plan.net_mode = (indep_net_choice == 1) ? NetMode::Offline
                  : (indep_net_choice == 2) ? NetMode::Custom
                                            : NetMode::Independent;
    plan.host = (indep_net_choice == 1) ? "offline"
              : (indep_net_choice == 2) ? (!cfg.custom_server_host.empty() ? cfg.custom_server_host : "custom")
                                        : default_host;

    const auto indep_idxs = filter_independent_profile_indices(cfg);
    const SaveProfileInfo* chosen = find_profile_by_id(cfg, indep_profile_id);
    if (!chosen || chosen->world_synced) {
        chosen = find_profile_by_id(cfg, cfg.active_profile);
    }
    if (!chosen || chosen->world_synced) {
        if (!indep_idxs.empty()) {
            chosen = &cfg.profiles[static_cast<size_t>(indep_idxs.front())];
        } else {
            chosen = nullptr;
        }
    }
    if (chosen && !chosen->world_synced) {
        plan.profile_id = chosen->id;
        plan.profile_label = chosen->display_name;
    } else {
        plan.profile_id = pick_fresh_independent_slot_id(cfg);
        plan.profile_label = plan.profile_id;
        plan.will_create_slot = true;
    }
    plan.ready = true;

    const char* net_tag = (indep_net_choice == 1) ? "Offline Solo"
                        : (indep_net_choice == 2) ? "Custom / LAN"
                                                  : "Official Relay (no login)";
    plan.summary_pill = "INDEPENDENT  -  slot " + plan.profile_label + "  -  " + net_tag;
    return plan;
}

} // namespace acv
