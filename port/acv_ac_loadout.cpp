#include "acv_ac_loadout.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace fs = std::filesystem;

namespace acv {
namespace {

constexpr size_t kGprogMinSize          = 0x38510u;
constexpr size_t kAcvdDesignMinSize     = 0xA698u;
constexpr size_t kAcvdDesignNamesOff    = 0x0008u;
constexpr size_t kAcvdDesignBlockOff    = 0x00E0u;
constexpr size_t kPrimaryNamesOff       = 0x1D098u;
constexpr size_t kPrimaryDesignOff      = 0x1D170u;
constexpr size_t kSecondaryNamesOff     = 0x2D550u;
constexpr size_t kSecondaryDesignOff    = 0x2D628u;
constexpr size_t kPaintBlockRelOff      = 0xA0u;
constexpr size_t kPaintBlockStride      = 24u;
constexpr size_t kHeadExtraColorRelOff  = 0x3F4u;
constexpr size_t kDecalEmblemsRelOff    = 0x3F8u;
constexpr size_t kDecalEmblemStride     = 0x710u;
constexpr size_t kPlacedDecalsRelOff    = 0x4A98u;
constexpr size_t kPlacedDecalPartStride = 0x400u; /* 32 slots * 32B */
constexpr size_t kPlacedDecalSlots      = 32u;
constexpr size_t kPlacedDecalRecBytes   = 32u;
constexpr size_t kPilotEmblemRelOff     = 0x5E98u;
constexpr size_t kDesignBlockMinSpan    = kPilotEmblemRelOff + AcEquippedLoadout::kDecalEmblemBytes;

/* Exact record strides in USRDIR/param/acvparts.bin (categories 0..13). */
constexpr std::array<uint32_t, AcPartsCatalog::kNumCategories> kAcvPartsStrides = {
    324u, /* 0: Head */
    324u, /* 1: Core */
    328u, /* 2: Arm */
    372u, /* 3: Leg */
    328u, /* 4: FCS */
    324u, /* 5: Generator */
    336u, /* 6: Booster */
    0u,   /* 7: unused */
    0u,   /* 8: unused */
    0u,   /* 9: unused */
    416u, /* 10: Arm Unit (Hand R / Hand L / Bay) */
    428u, /* 11: Overed Weapon */
    452u, /* 12: Shoulder Unit */
    308u  /* 13: Recon Unit */
};

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                                 static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

float read_bef32(const uint8_t* p) {
    const uint32_t u = read_be32(p);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

bool emblem_blob_has_layers(const uint8_t* blob, size_t len) {
    if (!blob || len < AcEquippedLoadout::kDecalEmblemBytes) return false;
    for (size_t i = 0; i < 128u; ++i) {
        const uint16_t piece_id = static_cast<uint16_t>(read_be16(blob + 0x0Cu + i * 14u + 6u) & 0x0FFFu);
        if (piece_id != 0u) return true;
    }
    return false;
}

void fnv1a_feed(uint64_t& h, const void* ptr, size_t len) {
    const auto* b = static_cast<const uint8_t*>(ptr);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(b[i]);
        h *= 1099511628211ull;
    }
}

std::string decode_utf16be_ascii(const uint8_t* p, size_t max_chars) {
    std::string out;
    out.reserve(max_chars);
    for (size_t i = 0; i < max_chars; ++i) {
        const uint16_t ch = read_be16(p + i * 2u);
        if (ch == 0u) break;
        if (ch >= 0x20u && ch <= 0x7Eu) {
            out.push_back(static_cast<char>(ch));
        } else if (ch >= 0xFF01u && ch <= 0xFF5Eu) {
            /* Fullwidth ASCII forms common in FromSoft save names. */
            out.push_back(static_cast<char>(ch - 0xFF01u + 0x21u));
        } else if (ch == 0x3000u) {
            out.push_back(' ');
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

AcPartPaint read_paint_slot(const uint8_t* design_base, size_t paint_slot) {
    AcPartPaint out;
    const uint8_t* p = design_base + kPaintBlockRelOff + paint_slot * kPaintBlockStride;
    for (size_t i = 0; i < 6; ++i) {
        uint32_t c = read_be32(p + i * 4u);
        /* Ensure opaque alpha when paint entry is populated; fallback on zeroed slots. */
        if (c == 0u) {
            c = (i == 5u) ? 0xE67822FFu : 0x808080FFu;
        } else {
            c = (c & 0xFFFFFF00u) | 0xFFu;
        }
        out.rgba[i] = c;
    }
    return out;
}

bool extract_design_block(const uint8_t* data, size_t size, size_t names_off, size_t design_off,
                          AcEquippedLoadout* out) {
    if (design_off + kDesignBlockMinSpan > size) return false;
    const uint8_t* d = data + design_off;
    const uint16_t head = read_be16(d + 0u * 2u);
    const uint16_t core = read_be16(d + 1u * 2u);
    const uint16_t arm  = read_be16(d + 2u * 2u);
    const uint16_t leg  = read_be16(d + 3u * 2u);
    if (head == 0u && core == 0u && arm == 0u && leg == 0u) {
        return false;
    }

    out->from_save   = true;
    out->ac_name     = decode_utf16be_ascii(data + names_off, 48u);
    out->head_id     = head;
    out->core_id     = core;
    out->arm_id      = arm;
    out->leg_id      = leg;
    out->booster_id  = read_be16(d + 6u * 2u);
    out->hand_r_id   = read_be16(d + 10u * 2u);
    out->hand_l_id   = read_be16(d + 11u * 2u);
    out->shoulder_id = read_be16(d + 14u * 2u);

    out->head_paint    = read_paint_slot(d, 0u);
    out->core_paint    = read_paint_slot(d, 1u);
    out->arm_paint     = read_paint_slot(d, 2u);
    out->leg_paint     = read_paint_slot(d, 3u);
    out->booster_paint = read_paint_slot(d, 6u);
    out->hand_r_paint  = read_paint_slot(d, 10u);
    out->hand_l_paint  = read_paint_slot(d, 11u);

    const uint32_t extra = read_be32(d + kHeadExtraColorRelOff);
    out->head_extra_rgba = (extra == 0u) ? 0x808080FFu : ((extra & 0xFFFFFF00u) | 0xFFu);

    /* Extract active placed decal records (5 parts x 32 slots) and track which emblem blobs are used. */
    std::array<bool, AcEquippedLoadout::kNumDecalEmblems> used_emblem{};
    bool used_pilot = false;
    for (size_t part = 0; part < AcEquippedLoadout::kNumDecalParts; ++part) {
        out->part_decals[part].clear();
        const uint8_t* pbase = d + kPlacedDecalsRelOff + part * kPlacedDecalPartStride;
        for (size_t slot = 0; slot < kPlacedDecalSlots; ++slot) {
            const uint8_t* rec = pbase + slot * kPlacedDecalRecBytes;
            const uint8_t tex_id = rec[0];
            if (tex_id == 0u || tex_id > 11u) continue;
            AcPlacedDecal pd;
            pd.tex_id    = tex_id;
            pd.flags     = rec[1];
            pd.size_x_u8 = rec[2];
            pd.size_y_u8 = rec[3];
            bool finite_ok = true;
            for (int k = 0; k < 7; ++k) {
                pd.f[k] = read_bef32(rec + 4u + static_cast<size_t>(k) * 4u);
                if (!std::isfinite(pd.f[k])) finite_ok = false;
            }
            /* Skip non-finite or degenerate zero-scale decal projections. */
            if (!finite_ok || !(pd.f[6] > 1e-4f) || pd.f[6] > 1000.0f) continue;
            out->part_decals[part].push_back(pd);
            if (tex_id >= 1u && tex_id <= AcEquippedLoadout::kNumDecalEmblems) {
                used_emblem[static_cast<size_t>(tex_id - 1u)] = true;
            } else if (tex_id == 11u) {
                used_pilot = true;
            }
        }
    }

    for (size_t i = 0; i < AcEquippedLoadout::kNumDecalEmblems; ++i) {
        out->decal_emblems[i].clear();
        if (!used_emblem[i]) continue;
        const uint8_t* eb = d + kDecalEmblemsRelOff + i * kDecalEmblemStride;
        if (emblem_blob_has_layers(eb, AcEquippedLoadout::kDecalEmblemBytes)) {
            out->decal_emblems[i].assign(eb, eb + AcEquippedLoadout::kDecalEmblemBytes);
        }
    }
    out->pilot_emblem.clear();
    if (used_pilot) {
        const uint8_t* pb = d + kPilotEmblemRelOff;
        if (emblem_blob_has_layers(pb, AcEquippedLoadout::kDecalEmblemBytes)) {
            out->pilot_emblem.assign(pb, pb + AcEquippedLoadout::kDecalEmblemBytes);
        }
    }
    return true;
}

fs::path u8_path(const std::string& s) {
    return fs::path(reinterpret_cast<const char8_t*>(s.c_str()));
}

bool is_acvd_disc_sfo(const fs::path& usrdir) {
    std::error_code ec;
    const fs::path sfo = usrdir.parent_path() / "PARAM.SFO";
    if (!fs::is_regular_file(sfo, ec)) return false;
    std::ifstream f(sfo, std::ios::binary);
    if (!f) return false;
    std::string buf(4096, '\0');
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<size_t>(std::max<std::streamsize>(0, f.gcount())));
    return buf.find("BLUS31194") != std::string::npos ||
           buf.find("BLES01898") != std::string::npos ||
           buf.find("BLJM61014") != std::string::npos ||
           buf.find("NPUB31245") != std::string::npos;
}

bool is_valid_acv_usrdir(const fs::path& p) {
    std::error_code ec;
    return !p.empty() &&
           fs::is_regular_file(p / "param" / "acvparts.bin", ec) &&
           fs::is_directory(p / "model" / "ac" / "parts", ec) &&
           !is_acvd_disc_sfo(p);
}

bool is_valid_acvd_usrdir(const fs::path& p) {
    std::error_code ec;
    return !p.empty() &&
           fs::is_regular_file(p / "param" / "acvparts.bin", ec) &&
           fs::is_directory(p / "model" / "ac" / "parts", ec) &&
           is_acvd_disc_sfo(p);
}

fs::path probe_root_for_usrdir(const fs::path& root, bool want_acvd = false) {
    if (root.empty()) return {};
    auto ok = [&](const fs::path& c) {
        return want_acvd ? is_valid_acvd_usrdir(c) : is_valid_acv_usrdir(c);
    };
    if (ok(root)) return root;
    if (ok(root / "USRDIR")) return root / "USRDIR";
    if (ok(root / "PS3_GAME" / "USRDIR")) return root / "PS3_GAME" / "USRDIR";
    if (ok(root / "gamedata" / "PS3_GAME" / "USRDIR")) {
        return root / "gamedata" / "PS3_GAME" / "USRDIR";
    }
    return {};
}

std::string trim_env_value(std::string val) {
    while (!val.empty() && (val.back() == '\r' || val.back() == '\n' ||
                            val.back() == ' '  || val.back() == '\t')) {
        val.pop_back();
    }
    size_t lead = 0;
    while (lead < val.size() && (val[lead] == ' ' || val[lead] == '\t')) ++lead;
    if (lead > 0) val.erase(0, lead);
    if (val.size() >= 2 &&
        ((val.front() == '"' && val.back() == '"') ||
         (val.front() == '\'' && val.back() == '\''))) {
        val = val.substr(1, val.size() - 2);
    }
    return val;
}

fs::path probe_rpcs3_games(const fs::path& rpcs3_dir, bool want_acvd = false) {
    std::error_code ec;
    const fs::path games_dir = rpcs3_dir / "games";
    if (fs::is_directory(games_dir, ec)) {
        for (fs::directory_iterator it(games_dir, ec);
             !ec && it != fs::directory_iterator(); it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            if (fs::path hit = probe_root_for_usrdir(it->path(), want_acvd); !hit.empty()) {
                return hit;
            }
        }
    }
    if (want_acvd) {
        for (const char* tid : {"BLUS31194", "BLES01898", "BLJM61014", "NPUB31245"}) {
            if (fs::path hit = probe_root_for_usrdir(rpcs3_dir / "dev_hdd0" / "game" / tid, true); !hit.empty()) {
                return hit;
            }
        }
    } else {
        /* Also check dev_hdd0/game/BLUS30516 (patch/install data). */
        for (const char* tid : {"BLUS30516", "BLES01440", "BLJM60378"}) {
            if (fs::path hit = probe_root_for_usrdir(rpcs3_dir / "dev_hdd0" / "game" / tid, false); !hit.empty()) {
                return hit;
            }
        }
    }
    return {};
}

bool try_part_dir(const fs::path& parts_root, const char* subdir, const char* prefix,
                  uint16_t model_id, AcPartAssetPaths* out) {
    char folder[32];
    std::snprintf(folder, sizeof(folder), "%s%04u", prefix, static_cast<unsigned>(model_id));
    const fs::path dir = parts_root / subdir / folder;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return false;

    const fs::path mesh = dir / (std::string(folder) + "_m.bnd.dcx");
    if (!fs::is_regular_file(mesh, ec)) return false;

    out->mesh_bnd_dcx = mesh;
    /* Prefer ACV's high-resolution Garage texture bundle (*_gt.tpf.dcx, 1024-2048px)
     * before falling back to the standard in-mission bundle (*.tpf.dcx). */
    const fs::path gt_tpf = dir / (std::string(folder) + "_gt.tpf.dcx");
    const fs::path tpf    = dir / (std::string(folder) + ".tpf.dcx");
    if (fs::is_regular_file(gt_tpf, ec)) {
        out->tex_tpf_dcx = gt_tpf;
    } else if (fs::is_regular_file(tpf, ec)) {
        out->tex_tpf_dcx = tpf;
    } else {
        out->tex_tpf_dcx.clear();
    }
    return true;
}

} /* namespace */

bool AcPartsCatalog::parse_bytes(const uint8_t* data, size_t size, std::string* err) {
    loaded = false;
    for (auto& m : part_to_model) m.clear();

    if (!data || size < 0x34u) {
        if (err) *err = "acvparts.bin truncated header";
        return false;
    }

    std::array<uint16_t, kNumCategories> counts{};
    for (size_t c = 0; c < kNumCategories; ++c) {
        counts[c] = read_be16(data + 0x04u + c * 2u);
    }

    size_t off = 0x34u;
    for (size_t c = 0; c < kNumCategories; ++c) {
        const uint32_t stride = kAcvPartsStrides[c];
        const size_t cnt = counts[c];
        if (cnt == 0u) continue;
        if (stride < 4u) {
            if (err) *err = "acvparts.bin non-zero count for unsupported category";
            return false;
        }
        const size_t block_bytes = cnt * static_cast<size_t>(stride);
        if (block_bytes / stride != cnt || off + block_bytes > size) {
            if (err) *err = "acvparts.bin truncated category table";
            return false;
        }
        auto& table = part_to_model[c];
        table.reserve(cnt);
        for (size_t i = 0; i < cnt; ++i) {
            const uint8_t* rec = data + off + i * static_cast<size_t>(stride);
            const uint16_t part_id  = read_be16(rec + 0u);
            const uint16_t model_id = read_be16(rec + 2u);
            table[part_id] = model_id;
        }
        off += block_bytes;
    }

    loaded = true;
    return true;
}

bool AcPartsCatalog::load_from_usrdir(const fs::path& usrdir, std::string* err) {
    const fs::path path = usrdir / "param" / "acvparts.bin";
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (err) *err = "Unable to open param/acvparts.bin";
        return false;
    }
    const auto sz = f.tellg();
    if (sz <= 0 || sz > 16 * 1024 * 1024) {
        if (err) *err = "Invalid acvparts.bin size";
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) {
        if (err) *err = "Failed reading acvparts.bin";
        return false;
    }
    return parse_bytes(buf.data(), buf.size(), err);
}

uint16_t AcPartsCatalog::lookup_model_id(size_t category, uint16_t part_id) const {
    if (loaded && category < kNumCategories) {
        const auto it = part_to_model[category].find(part_id);
        if (it != part_to_model[category].end() && it->second != 0u) {
            return it->second;
        }
    }
    return part_id;
}

AcEquippedLoadout default_showcase_ac_loadout() {
    AcEquippedLoadout lo;
    lo.ac_name    = "OVERED-V";
    lo.from_save  = false;
    lo.head_id    = 111u;
    lo.core_id    = 211u;
    lo.arm_id     = 311u;
    lo.leg_id     = 111u;
    lo.booster_id = 111u;
    lo.hand_r_id  = 1611u;
    lo.hand_l_id  = 1811u;

    /* Iconic weathered gunmetal + ACV amber-orange optical sensors.
     * Exact ACV GPROG order: [0]=Main, [1]=Sub, [2]=Support, [3]=Joint/Frame, [4]=Optional, [5]=Glow. */
    AcPartPaint p;
    p.rgba = {
        0x5C6268FFu, /* [0] Main: tactical gunmetal */
        0xC8CDD2FFu, /* [1] Sub: light weathered steel */
        0xC86B24FFu, /* [2] Support: ACV warm amber accent */
        0x484C52FFu, /* [3] Joint/Frame: dark chassis */
        0x8A929AFFu, /* [4] Optional: mid steel */
        0xFF8C2AFFu  /* [5] Glow: glowing orange visor */
    };
    lo.head_paint    = p;
    lo.core_paint    = p;
    lo.arm_paint     = p;
    lo.leg_paint     = p;
    lo.booster_paint = p;
    lo.hand_r_paint  = p;
    lo.hand_l_paint  = p;
    return lo;
}

AcEquippedLoadout default_showcase_acvd_loadout() {
    AcEquippedLoadout lo;
    lo.ac_name    = "VERDICT DAY";
    lo.from_save  = false;
    lo.head_id    = 6050u;
    lo.core_id    = 6010u;
    lo.arm_id     = 7110u;
    lo.leg_id     = 6110u;
    lo.booster_id = 120u;
    lo.hand_r_id  = 6710u;
    lo.hand_l_id  = 7820u;

    /* Verdict Day cool slate + tactical ice-cyan optical sensors. */
    AcPartPaint p;
    p.rgba = {
        0x4A5862FFu, /* [0] Main: dark slate steel */
        0xB8C6D0FFu, /* [1] Sub: light cool armor */
        0x3AAAD8FFu, /* [2] Support: VD ice-cyan trim */
        0x363E46FFu, /* [3] Joint/Frame: dark chassis */
        0x7C8C98FFu, /* [4] Optional: mid steel */
        0x4CE2FFFFu  /* [5] Glow: bright ice-cyan visor */
    };
    lo.head_paint    = p;
    lo.core_paint    = p;
    lo.arm_paint     = p;
    lo.leg_paint     = p;
    lo.booster_paint = p;
    lo.hand_r_paint  = p;
    lo.hand_l_paint  = p;
    return lo;
}

bool parse_acvd_design_ac_loadout(const uint8_t* data, size_t size, AcEquippedLoadout* out,
                                  std::string* err) {
    if (!data || !out || size < kAcvdDesignMinSize) {
        if (err) *err = "ACVD DESIGN.DAT too small or null";
        return false;
    }
    AcEquippedLoadout parsed;
    if (extract_design_block(data, size, kAcvdDesignNamesOff, kAcvdDesignBlockOff, &parsed)) {
        *out = std::move(parsed);
        return true;
    }
    if (err) *err = "ACVD DESIGN.DAT contains no equipped AC design";
    return false;
}

bool load_acvd_design_ac_loadout_file(const fs::path& design_path, AcEquippedLoadout* out,
                                      std::string* err) {
    std::ifstream f(design_path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (err) *err = "Unable to open ACVD DESIGN.DAT";
        return false;
    }
    const auto sz = f.tellg();
    if (sz < static_cast<std::streamoff>(kAcvdDesignMinSize) || sz > 1024 * 1024) {
        if (err) *err = "Unexpected ACVD DESIGN.DAT file size";
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) {
        if (err) *err = "Failed reading ACVD DESIGN.DAT";
        return false;
    }
    return parse_acvd_design_ac_loadout(buf.data(), buf.size(), out, err);
}

bool parse_gprog_ac_loadout(const uint8_t* data, size_t size, AcEquippedLoadout* out,
                            std::string* err) {
    if (!data || !out || size < kGprogMinSize) {
        if (err) *err = "GPROG.DAT too small or null";
        return false;
    }

    AcEquippedLoadout parsed;
    if (extract_design_block(data, size, kPrimaryNamesOff, kPrimaryDesignOff, &parsed)) {
        *out = std::move(parsed);
        return true;
    }
    if (extract_design_block(data, size, kSecondaryNamesOff, kSecondaryDesignOff, &parsed)) {
        *out = std::move(parsed);
        return true;
    }
    if (err) *err = "GPROG.DAT contains no equipped AC design";
    return false;
}

bool load_gprog_ac_loadout_file(const fs::path& gprog_path, AcEquippedLoadout* out,
                                std::string* err) {
    std::ifstream f(gprog_path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (err) *err = "Unable to open GPROG.DAT";
        return false;
    }
    const auto sz = f.tellg();
    if (sz < static_cast<std::streamoff>(kGprogMinSize) || sz > 1024 * 1024) {
        if (err) *err = "Unexpected GPROG.DAT file size";
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) {
        if (err) *err = "Failed reading GPROG.DAT";
        return false;
    }
    return parse_gprog_ac_loadout(buf.data(), buf.size(), out, err);
}

fs::path discover_acv_usrdir(const std::string& gamedata_root, const std::string& app_dir) {
    /* 1. Direct runtime environment variables. */
    for (const char* env_name : {"PS3_VFS_ROOT", "ACV_GAME_DIR", "GAME_DIR"}) {
        if (const char* v = std::getenv(env_name); v && v[0]) {
            if (fs::path hit = probe_root_for_usrdir(u8_path(v)); !hit.empty()) return hit;
        }
    }

    /* 2. gamedata_root/acv_paths.env (written by OveredV Setup). */
    std::vector<fs::path> env_files;
    if (!gamedata_root.empty()) env_files.push_back(u8_path(gamedata_root) / "acv_paths.env");
    if (!app_dir.empty()) {
        env_files.push_back(u8_path(app_dir) / "gamedata" / "acv_paths.env");
        env_files.push_back(u8_path(app_dir) / "acv_paths.env");
    }
    std::vector<fs::path> rpcs3_hints;
    for (const auto& ef_path : env_files) {
        std::ifstream ef(ef_path);
        if (!ef) continue;
        std::string line;
        while (std::getline(ef, line)) {
            if (line.rfind("export ", 0) == 0) line.erase(0, 7);
            if (line.rfind("PS3_VFS_ROOT=", 0) == 0 ||
                line.rfind("GAME_DIR=", 0) == 0 ||
                line.rfind("ACV_GAME_DIR=", 0) == 0) {
                const size_t eq = line.find('=');
                const std::string val = trim_env_value(line.substr(eq + 1));
                if (!val.empty()) {
                    if (fs::path hit = probe_root_for_usrdir(u8_path(val)); !hit.empty()) {
                        return hit;
                    }
                }
            } else if (line.rfind("RPCS3_DIR=", 0) == 0) {
                const std::string val = trim_env_value(line.substr(10));
                if (!val.empty()) rpcs3_hints.push_back(u8_path(val));
            }
        }
    }

    /* 3. Direct gamedata_root and app_dir subtrees. */
    if (!gamedata_root.empty()) {
        if (fs::path hit = probe_root_for_usrdir(u8_path(gamedata_root)); !hit.empty()) return hit;
        if (fs::path hit = probe_root_for_usrdir(u8_path(gamedata_root).parent_path()); !hit.empty()) {
            return hit;
        }
    }
    if (!app_dir.empty()) {
        if (fs::path hit = probe_root_for_usrdir(u8_path(app_dir)); !hit.empty()) return hit;
    }

    /* 4. RPCS3_DIR env / acv_paths.env hint / OS standard RPCS3 locations. */
    if (const char* env_r = std::getenv("RPCS3_DIR"); env_r && env_r[0]) {
        rpcs3_hints.push_back(u8_path(env_r));
    }
#ifdef _WIN32
    if (const char* app = std::getenv("APPDATA"); app && app[0]) {
        rpcs3_hints.push_back(u8_path(app) / "rpcs3");
    }
    if (const char* up = std::getenv("USERPROFILE"); up && up[0]) {
        rpcs3_hints.push_back(u8_path(up) / "Documents" / "rpcs3");
    }
#else
    if (const char* home = std::getenv("HOME"); home && home[0]) {
        const fs::path h = u8_path(home);
        rpcs3_hints.push_back(h / ".config" / "rpcs3");
        rpcs3_hints.push_back(h / ".var" / "app" / "net.rpcs3.RPCS3" / "config" / "rpcs3");
    }
#endif
    for (const auto& r : rpcs3_hints) {
        if (fs::path hit = probe_rpcs3_games(r, false); !hit.empty()) return hit;
    }

    return {};
}

fs::path discover_acvd_usrdir(const std::string& acvd_gamedata_root, const std::string& app_dir) {
    /* 1. acvd_gamedata_root/acvd_paths.env (written by OveredV Setup) takes top priority so
     * an ambient ACV PS3_VFS_ROOT never shadows the Verdict Day disc path. */
    std::vector<fs::path> env_files;
    if (!acvd_gamedata_root.empty()) {
        env_files.push_back(u8_path(acvd_gamedata_root) / "acvd_paths.env");
    }
    if (!app_dir.empty()) {
        env_files.push_back(u8_path(app_dir) / "acvd" / "gamedata" / "acvd_paths.env");
        env_files.push_back(u8_path(app_dir) / "gamedata" / "acvd_paths.env");
        env_files.push_back(u8_path(app_dir) / "acvd_paths.env");
    }
    std::vector<fs::path> rpcs3_hints;
    for (const auto& ef_path : env_files) {
        std::ifstream ef(ef_path);
        if (!ef) continue;
        std::string line;
        while (std::getline(ef, line)) {
            if (line.rfind("export ", 0) == 0) line.erase(0, 7);
            if (line.rfind("PS3_VFS_ROOT=", 0) == 0 ||
                line.rfind("GAME_DIR=", 0) == 0 ||
                line.rfind("ACVD_GAME_DIR=", 0) == 0) {
                const size_t eq = line.find('=');
                const std::string val = trim_env_value(line.substr(eq + 1));
                if (!val.empty()) {
                    if (fs::path hit = probe_root_for_usrdir(u8_path(val), true); !hit.empty()) {
                        return hit;
                    }
                }
            } else if (line.rfind("RPCS3_DIR=", 0) == 0) {
                const std::string val = trim_env_value(line.substr(10));
                if (!val.empty()) rpcs3_hints.push_back(u8_path(val));
            }
        }
    }

    /* 2. Direct runtime environment variables (if already pointing at an ACVD disc). */
    for (const char* env_name : {"ACVD_GAME_DIR", "PS3_VFS_ROOT", "GAME_DIR"}) {
        if (const char* v = std::getenv(env_name); v && v[0]) {
            if (fs::path hit = probe_root_for_usrdir(u8_path(v), true); !hit.empty()) return hit;
        }
    }

    /* 3. Direct acvd_gamedata_root and app_dir subtrees. */
    if (!acvd_gamedata_root.empty()) {
        if (fs::path hit = probe_root_for_usrdir(u8_path(acvd_gamedata_root), true); !hit.empty()) return hit;
        if (fs::path hit = probe_root_for_usrdir(u8_path(acvd_gamedata_root).parent_path(), true); !hit.empty()) {
            return hit;
        }
    }
    if (!app_dir.empty()) {
        if (fs::path hit = probe_root_for_usrdir(u8_path(app_dir) / "acvd", true); !hit.empty()) return hit;
    }

    /* 4. RPCS3_DIR env / acvd_paths.env hint / OS standard RPCS3 locations. */
    if (const char* env_r = std::getenv("RPCS3_DIR"); env_r && env_r[0]) {
        rpcs3_hints.push_back(u8_path(env_r));
    }
#ifdef _WIN32
    if (const char* app = std::getenv("APPDATA"); app && app[0]) {
        rpcs3_hints.push_back(u8_path(app) / "rpcs3");
    }
    if (const char* up = std::getenv("USERPROFILE"); up && up[0]) {
        rpcs3_hints.push_back(u8_path(up) / "Documents" / "rpcs3");
    }
#else
    if (const char* home = std::getenv("HOME"); home && home[0]) {
        const fs::path h = u8_path(home);
        rpcs3_hints.push_back(h / ".config" / "rpcs3");
        rpcs3_hints.push_back(h / ".var" / "app" / "net.rpcs3.RPCS3" / "config" / "rpcs3");
    }
#endif
    for (const auto& r : rpcs3_hints) {
        if (fs::path hit = probe_rpcs3_games(r, true); !hit.empty()) return hit;
    }
    return {};
}

bool resolve_ac_part_assets(const fs::path& usrdir, const AcPartsCatalog& catalog,
                            AcPartSlot slot, uint16_t part_id, AcPartAssetPaths* out) {
    if (!out || usrdir.empty() || part_id == 0u) return false;
    const fs::path parts_root = usrdir / "model" / "ac" / "parts";

    size_t cat = 0;
    const char* subdir = nullptr;
    const char* prefix = nullptr;
    const char* alt_prefix = nullptr;
    switch (slot) {
        case AcPartSlot::Head:    cat = 0;  subdir = "head";  prefix = "hd"; break;
        case AcPartSlot::Core:    cat = 1;  subdir = "core";  prefix = "cr"; break;
        case AcPartSlot::Arm:     cat = 2;  subdir = "arm";   prefix = "am"; break;
        case AcPartSlot::Leg:     cat = 3;  subdir = "leg";   prefix = "lg"; break;
        case AcPartSlot::Booster: cat = 6;  subdir = "boost"; prefix = "bs"; break;
        case AcPartSlot::HandR:   cat = 10; subdir = "hand";  prefix = "hr"; alt_prefix = "hl"; break;
        case AcPartSlot::HandL:   cat = 10; subdir = "hand";  prefix = "hl"; alt_prefix = "hr"; break;
        default: return false;
    }

    const uint16_t model_id = catalog.lookup_model_id(cat, part_id);
    if (try_part_dir(parts_root, subdir, prefix, model_id, out)) return true;
    if (alt_prefix && try_part_dir(parts_root, subdir, alt_prefix, model_id, out)) return true;
    if (model_id != part_id) {
        if (try_part_dir(parts_root, subdir, prefix, part_id, out)) return true;
        if (alt_prefix && try_part_dir(parts_root, subdir, alt_prefix, part_id, out)) return true;
    }
    return false;
}

std::string ac_loadout_fingerprint(const AcEquippedLoadout& lo) {
    /* 64-bit FNV-1a over placed decals + referenced emblem payloads + extra head paint. */
    uint64_t dh = 14695981039346656037ull;
    fnv1a_feed(dh, &lo.head_extra_rgba, sizeof(lo.head_extra_rgba));
    for (size_t part = 0; part < AcEquippedLoadout::kNumDecalParts; ++part) {
        const uint32_t cnt = static_cast<uint32_t>(lo.part_decals[part].size());
        fnv1a_feed(dh, &cnt, sizeof(cnt));
        for (const auto& pd : lo.part_decals[part]) {
            fnv1a_feed(dh, &pd.tex_id, 1u);
            fnv1a_feed(dh, &pd.flags, 1u);
            fnv1a_feed(dh, &pd.size_x_u8, 1u);
            fnv1a_feed(dh, &pd.size_y_u8, 1u);
            fnv1a_feed(dh, pd.f, sizeof(pd.f));
        }
    }
    for (size_t i = 0; i < AcEquippedLoadout::kNumDecalEmblems; ++i) {
        const uint32_t sz = static_cast<uint32_t>(lo.decal_emblems[i].size());
        fnv1a_feed(dh, &sz, sizeof(sz));
        if (sz > 0u) fnv1a_feed(dh, lo.decal_emblems[i].data(), sz);
    }
    {
        const uint32_t psz = static_cast<uint32_t>(lo.pilot_emblem.size());
        fnv1a_feed(dh, &psz, sizeof(psz));
        if (psz > 0u) fnv1a_feed(dh, lo.pilot_emblem.data(), psz);
    }

    char buf[640];
    std::snprintf(
        buf, sizeof(buf),
        "p:%u,%u,%u,%u,%u,%u,%u|h:%08x,%08x,%08x,%08x,%08x,%08x|"
        "c:%08x,%08x,%08x,%08x,%08x,%08x|a:%08x,%08x,%08x,%08x,%08x,%08x|"
        "l:%08x,%08x,%08x,%08x,%08x,%08x|r:%08x,%08x|L:%08x,%08x|d:%016llx",
        lo.head_id, lo.core_id, lo.arm_id, lo.leg_id, lo.booster_id, lo.hand_r_id, lo.hand_l_id,
        lo.head_paint.rgba[0], lo.head_paint.rgba[1], lo.head_paint.rgba[2],
        lo.head_paint.rgba[3], lo.head_paint.rgba[4], lo.head_paint.rgba[5],
        lo.core_paint.rgba[0], lo.core_paint.rgba[1], lo.core_paint.rgba[2],
        lo.core_paint.rgba[3], lo.core_paint.rgba[4], lo.core_paint.rgba[5],
        lo.arm_paint.rgba[0], lo.arm_paint.rgba[1], lo.arm_paint.rgba[2],
        lo.arm_paint.rgba[3], lo.arm_paint.rgba[4], lo.arm_paint.rgba[5],
        lo.leg_paint.rgba[0], lo.leg_paint.rgba[1], lo.leg_paint.rgba[2],
        lo.leg_paint.rgba[3], lo.leg_paint.rgba[4], lo.leg_paint.rgba[5],
        lo.hand_r_paint.rgba[0], lo.hand_r_paint.rgba[5],
        lo.hand_l_paint.rgba[0], lo.hand_l_paint.rgba[5],
        static_cast<unsigned long long>(dh));
    return std::string(buf);
}

} /* namespace acv */
