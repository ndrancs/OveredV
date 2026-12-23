#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace acv {

struct LauncherConfig;

struct PvpUnlockSummary {
    int parts_added      = 0;
    int parts_total      = 0;
    int missions_cleared = 0;
    int emblems_unlocked = 0;
    int workshop_unlocked = 0;
    bool used_param_dir  = false;
};

/* Verify GPROG.DAT structural integrity (size 0x38510, WORG header, table bounds,
 * UTF-16BE pilot/greeting termination, money/playtime/team-level bounds).
 * Returns empty string on success, or an ASCII error description on failure. */
std::string verify_gprog_bytes(const std::vector<uint8_t>& buf);

/* Apply the PvP-Ready / --mp-ready preset in memory to a validated GPROG.DAT buffer:
 *  - 99,999,999 Au
 *  - Offline Team Level 50 (unlocks all 338 Shop parts in-game)
 *  - Unlocks all emblem pieces & workshop themes/props
 *  - When `param_dir` contains the player's mounted ACV param .bin files:
 *    pre-owns all 338 Shop parts + 5 playable Overed Weapons and marks all playable
 *    Story & Order missions cleared.
 * Input buffer is only modified on success; returns true on success. */
bool apply_pvp_ready_to_gprog(std::vector<uint8_t>& buf,
                              const std::string& param_dir,
                              PvpUnlockSummary* out_summary = nullptr,
                              std::string* err = nullptr);

/* Locate the player's mounted PS3_GAME/USRDIR/param (or update USRDIR/param) directory
 * from PS3_HDD0_ROOT / PS3_VFS_ROOT / gamedata_root. Returns empty string if not found. */
std::string discover_acv_param_dir(const std::string& gamedata_root,
                                   bool prefer_acvd = false);

/* Clone `src_profile_id` into a new isolated [INDEP] profile under gamedata/profiles/<dst_name>/,
 * apply the PvP-Ready preset to its GPROG.DAT atomically, and activate the new profile.
 * Never mutates the source profile or gamedata/savedata/. Rolls back cleanly on any failure. */
bool profile_create_pvp_ready(LauncherConfig& cfg,
                              const std::string& src_profile_id,
                              const std::string& dst_name,
                              const std::string& param_dir_override = {},
                              PvpUnlockSummary* out_summary = nullptr,
                              std::string* err = nullptr);

} // namespace acv
