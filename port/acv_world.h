#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace acv {

struct WorldModeConfig {
    bool        enabled   = false;
    bool        trace     = false;
    std::string gate_host;
    uint16_t    gate_port = 0;
    std::string pubkey_pem;
    std::string regulation_url; /* Optional ACVD Regulation CDN manifest override (<= 71 chars) */
};

/* Parse a strict "host:port" Gate Server endpoint (IPv4 or DNS hostname,
 * port 1..65535). Rejects empty hosts, whitespace/control chars, IPv6 brackets,
 * leading zeros/signs, or out-of-range ports. */
bool parse_world_server_endpoint(const char* raw,
                                 std::string& host_out,
                                 uint16_t& port_out);

/* Validate an RSA SubjectPublicKeyInfo / PKCS#1 PEM public key payload
 * loaded for ACVSV Gate handshake overrides. */
bool validate_world_pubkey_pem(const std::string& pem);

/* Load World Mode configuration from environment variables:
 *   ACV_WORLD_SERVER  = host:port  (required to enable)
 *   ACV_WORLD_PUBKEY  = /path/to/PublicKey.pem OR "builtin:overed" (only valid for v.overed.link / overed.link)
 *   ACV_WORLD_TRACE   = 1 (optional verbose login state / config trace)
 * Returns a disabled config (default OFF) unless both ACV_WORLD_SERVER and
 * ACV_WORLD_PUBKEY are set and valid. */
WorldModeConfig load_world_config_from_env();

/* Pinned PKCS#1 RSA-2048 public key for the official v.overed.link:50017 World Gate. */
const char* official_overed_world_pubkey_pem();

/* Pinned PKCS#1 RSA-2048 public key for the official vd.overed.link:50011 ACVD World Gate
 * & Regulation CDN (isolated keypair; never shared with ACV). */
const char* official_overed_acvd_world_pubkey_pem();

bool world_is_enabled();
const WorldModeConfig& world_config();

enum class WorldBackupStatus : int {
    NoSave   = 0, // No GPROG.DAT exists yet in savedata_root (fresh/empty profile)
    BackedUp = 1, // Existing GPROG.DAT verified or atomically backed up
    Error    = 2, // GPROG.DAT exists (or path invalid/symlinked) and backup failed
};

/* Automatically create an atomic rolling pre-session backup of GPROG.DAT under
 * <savedata_root>/world_backups/GPROG_<YYYYMMDD_HHMMSS>_<seq>.DAT before World Mode
 * connects. Distinguishes fresh empty profiles (NoSave) from genuine backup errors (Error)
 * so world_install_hooks() fails closed instead of clobbering an unbacked-up save. */
WorldBackupStatus backup_world_savedata_ex(const std::string& savedata_root,
                                           std::string* backup_path_out = nullptr,
                                           size_t max_keep = 10);

/* Compatibility wrapper: returns true iff backup_world_savedata_ex() == BackedUp. */
bool backup_world_savedata(const std::string& savedata_root,
                           std::string* backup_path_out = nullptr,
                           size_t max_keep = 10);

/* Pure helper for the func_001C75E0 DLC-voice validation guard:
 * When ACV resets an unowned DLC CPU voice, its shallow stack copy causes
 * func_001B2388 to clobber live controls (0x44B), options (0x0CB), and extra
 * options (0x0CB). If any byte other than opt[6] (cpu_voice) changed, restore
 * all saved bytes while keeping the newly validated safe opt[6]. */
bool restore_clobbered_settings_preserve_voice(
    const uint8_t saved_ctrl[0x44],
    const uint8_t saved_opt[0x0C],
    const uint8_t saved_ext[0x0C],
    uint8_t cur_ctrl[0x44],
    uint8_t cur_opt[0x0C],
    uint8_t cur_ext[0x0C]);

/* Pure helpers for server-item BulletParam (0x9C) / ExplodeParam (0x24) fallback
 * and poisoned-save healing when a World server omits ACVItemData.F6 / F7. */
bool     is_all_zero_bytes(const uint8_t* buf, size_t len);
uint32_t weapon_param_offset_for_category(uint8_t category);
bool     backfill_missing_weapon_params(uint8_t* dst_bp,
                                        uint8_t* dst_exp,
                                        const uint8_t* src_bp,
                                        const uint8_t* src_exp);
bool     heal_poisoned_blade_bullet_param(uint8_t bp[0x9C],
                                          const uint8_t base_bp[0x9C]);
bool     heal_poisoned_explode_param(uint8_t exp[0x24],
                                     const uint8_t base_exp[0x24]);

#ifndef ACV_WORLD_UNIT_TEST
bool world_guard_and_backup_savedata(WorldModeConfig& cfg, bool active_acvd);
void world_install_hooks();
#endif

} // namespace acv
