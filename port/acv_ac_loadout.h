#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace acv {

/* 6-channel per-part paint palette from GPROG.DAT (+0xA0 + slot * 24):
 * [0] Main, [1] Sub, [2] Support, [3] Optional, [4] Joint, [5] Glow/Eye.
 * Packed as 0xRRGGBBAA. */
struct AcPartPaint {
    std::array<uint32_t, 6> rgba = {
        0x808080FFu, 0x808080FFu, 0xFFFFFFFFu,
        0x808080FFu, 0xFFFFFFFFu, 0xE67822FFu
    };
};

/* Equipped AC loadout extracted from GPROG.DAT (or default iconic ACV showcase). */
struct AcEquippedLoadout {
    std::string ac_name;
    bool        from_save   = false;
    uint16_t    head_id     = 0;
    uint16_t    core_id     = 0;
    uint16_t    arm_id      = 0;
    uint16_t    leg_id      = 0;
    uint16_t    booster_id  = 0;
    uint16_t    hand_r_id   = 0; /* GPROG slot 11 */
    uint16_t    hand_l_id   = 0; /* GPROG slot 10 */
    uint16_t    shoulder_id = 0; /* GPROG slot 14 */

    AcPartPaint head_paint;
    AcPartPaint core_paint;
    AcPartPaint arm_paint;
    AcPartPaint leg_paint;
    AcPartPaint booster_paint;
    AcPartPaint hand_r_paint;
    AcPartPaint hand_l_paint;
};

/* Parsed USRDIR/param/acvparts.bin lookup table: (category, part_id) -> model_id. */
struct AcPartsCatalog {
    static constexpr size_t kNumCategories = 14;
    std::array<std::unordered_map<uint16_t, uint16_t>, kNumCategories> part_to_model;
    bool loaded = false;

    bool parse_bytes(const uint8_t* data, size_t size, std::string* err = nullptr);
    bool load_from_usrdir(const std::filesystem::path& usrdir, std::string* err = nullptr);

    /* Returns model_id if found in acvparts.bin, otherwise falls back to part_id. */
    uint16_t lookup_model_id(size_t category, uint16_t part_id) const;
};

enum class AcPartSlot : int {
    Head    = 0,
    Core    = 1,
    Arm     = 2,
    Leg     = 3,
    Booster = 4,
    HandR   = 5,
    HandL   = 6,
};

struct AcPartAssetPaths {
    std::filesystem::path mesh_bnd_dcx;
    std::filesystem::path tex_tpf_dcx;
};

/* Return the default showcase ACV loadout (used when no save exists yet). */
AcEquippedLoadout default_showcase_ac_loadout();

/* Parse equipped AC parts & paint palette from raw GPROG.DAT bytes (0x38510 bytes).
 * Reads primary active AC @ 0x1D170, falling back to secondary @ 0x2D628 if primary
 * is blank. Returns false only if bytes are truncated or contain no valid core/head/leg. */
bool parse_gprog_ac_loadout(const uint8_t* data, size_t size, AcEquippedLoadout* out,
                            std::string* err = nullptr);

/* Load equipped AC loadout from a GPROG.DAT file on disk. */
bool load_gprog_ac_loadout_file(const std::filesystem::path& gprog_path,
                                AcEquippedLoadout* out, std::string* err = nullptr);

/* Find the local ACV disc USRDIR containing param/acvparts.bin and model/ac/parts/.
 * Checks PS3_VFS_ROOT, gamedata_root/acv_paths.env, gamedata_root/PS3_GAME/USRDIR,
 * app_dir/gamedata/..., and standard RPCS3 game locations. Returns empty path if none. */
std::filesystem::path discover_acv_usrdir(const std::string& gamedata_root,
                                          const std::string& app_dir);

/* Resolve the loose disc *_m.bnd.dcx and *.tpf.dcx paths for a given AC part slot.
 * Returns true if at least the mesh archive exists on disk. */
bool resolve_ac_part_assets(const std::filesystem::path& usrdir,
                            const AcPartsCatalog& catalog,
                            AcPartSlot slot, uint16_t part_id,
                            AcPartAssetPaths* out);

/* Fingerprint string uniquely identifying a loadout + paint combination for cache dedup. */
std::string ac_loadout_fingerprint(const AcEquippedLoadout& loadout);

} /* namespace acv */
