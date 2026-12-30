#pragma once
/*
 * OveredV — Unified Multi-Title Descriptor & Runtime Dispatch Interface (Phase M0).
 *
 * Keeps Armored Core V (BLUS30516 v01.03, BETA) and Armored Core: Verdict Day
 * (BLUS31194 v01.02, ALPHA) cleanly separated behind a single host binary and
 * single OveredV monorepo with zero breaking changes to ACV's existing paths.
 */

#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

#include "overedv_version.h"

namespace overed {

enum class TitleId : int {
    Acv  = 0, /* Armored Core V (BLUS30516 v01.03) — BETA */
    Acvd = 1, /* Armored Core: Verdict Day (BLUS31194 v01.02) — ALPHA */
};

inline constexpr int kTitleCount = 2;

struct TitleDescriptor {
    TitleId     id;
    const char* key;                 /* "acv" | "acvd" */
    const char* display_name;        /* "Armored Core V" | "Armored Core: Verdict Day" */
    const char* short_name;          /* "ACV" | "ACVD" */
    const char* maturity_badge;      /* "BETA" | "ALPHA" */
    const char* maturity_detail;     /* Short human-readable maturity summary */
    const char* title_id;            /* "BLUS30516" | "BLUS31194" */
    const char* update_version;      /* "01.03" | "01.02" */
    const char* np_comm_id;          /* "NPWR03050_00" | "NPWR04749_00" */
    const char* np_service_id;       /* "UP0700-BLUS30516_00" | "UP0700-BLUS31194_00" */
    const char* presence_title;      /* RPCN presence title string */
    const char* module_stem;         /* "overedv_game" | "overedvd_game" */
    const char* paths_env_name;      /* "acv_paths.env" | "acvd_paths.env" */
    const char* data_subdir;         /* "" (root <data_dir> for ACV) | "acvd" */
    const char* save_game_dir;       /* "BLUS30516GAMEDAT0C8" | "BLUS31194GAME20C8" */
    const char* save_dir_prefix;     /* "BLUS30516" | "BLUS31194" */
    const char* default_server_host; /* "v.overed.link" | "vd.overed.link" */
    int         default_world_port;  /* 50017 | 50011 */
    uint32_t    gprog_min_bytes;     /* 0x38510u | 0x16B38u */
    int         expected_abi;        /* 4 */
    int         expected_spu_schema; /* 6 */
    bool        online_enabled;      /* ACV: true | ACVD: true */
    bool        world_enabled;       /* ACV: true | ACVD: true (Verdict War) */
    bool        builder_ready;       /* ACV: true | ACVD: true */
    const char* port_version_override; /* Optional explicit per-title version; nullptr derives <stem>-<maturity> */
};

inline const TitleDescriptor& title_descriptor(TitleId id)
{
    static constexpr TitleDescriptor kAcv = {
        TitleId::Acv,
        "acv",
        "Armored Core V",
        "ACV",
        "BETA",
        "Playable Beta (Offline & Online)",
        "BLUS30516",
        "01.03",
        "NPWR03050_00",
        "UP0700-BLUS30516_00",
        "Armored Core V",
        "overedv_game",
        "acv_paths.env",
        "",
        "BLUS30516GAMEDAT0C8",
        "BLUS30516",
        "v.overed.link",
        50017,
        0x38510u,
        4,
        6,
        true,
        true,
        true,
        nullptr,
    };
    static constexpr TitleDescriptor kAcvd = {
        TitleId::Acvd,
        "acvd",
        "Armored Core: Verdict Day",
        "ACVD",
        "ALPHA",
        "Alpha (Verdict War, Free Battle & Singleplayer)",
        "BLUS31194",
        "01.02",
        "NPWR04749_00",
        "UP0700-BLUS31194_00",
        "Armored Core: Verdict Day",
        "overedvd_game",
        "acvd_paths.env",
        "acvd",
        "BLUS31194GAME20C8",
        "BLUS31194",
        "vd.overed.link",
        50011,
        0x16B38u,
        4,
        6,
        true,
        true,
        true,
        nullptr,
    };
    return (id == TitleId::Acvd) ? kAcvd : kAcv;
}

/* Extracts the leading "vX.Y.Z" (or "X.Y.Z") release stem before any "-beta"/"-alpha"/"+meta" suffix. */
inline std::string release_stem_from_host_version(const char* host_ver = OVEREDV_VERSION_STR)
{
    if (!host_ver || !host_ver[0]) return "v0.0.0";
    std::string hv;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(host_ver); *p; ++p) {
        if (*p == '-' || *p == '+' || *p <= 0x20u) break;
        if (*p <= 0x7Eu) hv.push_back(static_cast<char>(*p));
    }
    return hv.empty() ? std::string("v0.0.0") : hv;
}

/* Returns the per-title port version string (e.g. "v0.9.13-beta" for ACV, "v0.9.13-alpha" for ACVD,
 * or "v1.0.0" once a title's maturity_badge graduates out of ALPHA/BETA/RC). */
inline std::string title_port_version(TitleId id, const char* host_ver = OVEREDV_VERSION_STR)
{
    const auto& desc = title_descriptor(id);
    if (desc.port_version_override && desc.port_version_override[0]) {
        return std::string(desc.port_version_override);
    }
    const std::string stem = release_stem_from_host_version(host_ver);
    std::string badge_lo;
    if (desc.maturity_badge) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(desc.maturity_badge); *p; ++p) {
            badge_lo.push_back(static_cast<char>(std::tolower(*p)));
        }
    }
    if (badge_lo == "alpha" || badge_lo == "beta" || badge_lo == "rc") {
        return stem + "-" + badge_lo;
    }
    return stem;
}

/* Compact pure-ASCII SKU + Sony patch tag for Hub cards and logs (e.g. "BLUS30516 01.03"). */
inline std::string title_sku_patch_label(TitleId id)
{
    const auto& desc = title_descriptor(id);
    return std::string(desc.title_id) + " " + desc.update_version;
}

/* Single-title diagnostic summary (e.g. "ACV v0.9.13-beta [BETA, BLUS30516 01.03]"). */
inline std::string title_version_summary(TitleId id, const char* host_ver = OVEREDV_VERSION_STR)
{
    const auto& desc = title_descriptor(id);
    return std::string(desc.short_name) + " " + title_port_version(id, host_ver) +
           " [" + desc.maturity_badge + ", " + title_sku_patch_label(id) + "]";
}

/* Structured startup diagnostic line written at the top of overedv.log. */
inline std::string format_overed_log_version_header(TitleId active_id, const char* host_ver = OVEREDV_VERSION_STR)
{
    const char* hv = (host_ver && host_ver[0]) ? host_ver : "unknown";
    return std::string("[OveredV] Host ") + hv +
           " | Active: " + title_version_summary(active_id, hv) +
           " | Titles: " + title_version_summary(TitleId::Acv, hv) +
           " ; " + title_version_summary(TitleId::Acvd, hv);
}

inline TitleId title_id_from_key(const char* raw)
{
    if (!raw || !raw[0]) return TitleId::Acv;
    std::string s;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
        s.push_back(static_cast<char>(std::tolower(*p)));
    }
    if (s == "acvd" || s == "vd" || s == "overedvd" || s == "blus31194" || s == "npwr04749_00" ||
        s.find("verdict day") != std::string::npos || s.find("blus31194") != std::string::npos) {
        return TitleId::Acvd;
    }
    return TitleId::Acv;
}

inline TitleId active_title_from_env()
{
    if (const char* ot = std::getenv("OVERED_TITLE"); ot && ot[0]) {
        return title_id_from_key(ot);
    }
    return title_id_from_key(std::getenv("PS3_TITLE"));
}

inline std::filesystem::path title_root_dir(const std::filesystem::path& base_data_dir, TitleId id)
{
    const auto& desc = title_descriptor(id);
    if (!desc.data_subdir || !desc.data_subdir[0]) return base_data_dir;
    return base_data_dir / desc.data_subdir;
}

inline std::string title_module_filename(TitleId id)
{
    const auto& desc = title_descriptor(id);
#ifdef _WIN32
    return std::string(desc.module_stem) + ".dll";
#else
    return std::string(desc.module_stem) + ".so";
#endif
}

inline bool is_official_overed_host(const std::string& host)
{
    std::string lo;
    lo.reserve(host.size());
    for (unsigned char c : host) lo.push_back(static_cast<char>(std::tolower(c)));
    return lo == "v.overed.link" || lo == "vd.overed.link";
}

/* Host-side title dispatch table for split-module function resolution and hook install.
 * Each compiled title adapter registers its hooks once; acv_game_host dispatches by PS3_TITLE. */
struct TitleHooks {
    TitleId id = TitleId::Acv;
    int  (*resolve_lifted)(const void* func_table, uint64_t count) = nullptr;
    void (*install_hooks)() = nullptr;
};

inline TitleHooks* title_hooks_registry()
{
    static TitleHooks s_hooks[kTitleCount] = {};
    return s_hooks;
}

inline void register_title_hooks(const TitleHooks& hooks)
{
    const int idx = static_cast<int>(hooks.id);
    if (idx < 0 || idx >= kTitleCount) return;
    title_hooks_registry()[idx] = hooks;
}

inline const TitleHooks* find_title_hooks(TitleId id)
{
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kTitleCount) return nullptr;
    const TitleHooks& h = title_hooks_registry()[idx];
    return (h.resolve_lifted != nullptr) ? &h : nullptr;
}

} // namespace overed
