/*
 * overed_hub_manifest.h - Clean-room runtime title discovery & launch handoff
 *                         for the Overed multi-title Game Hub.
 *
 * Keeps public OveredV and private/sibling titles strictly decoupled: no
 * sibling title code, addresses, or assets are ever compiled into OveredV.
 * Sibling cards stay "Coming Soon" unless a valid local *.manifest.json +
 * executable is discovered on disk at runtime.
 */
#pragma once

#include <string>
#include <vector>

namespace acv {

struct OveredTitleManifest {
    std::string              id;              /* e.g. "acv", "acvd" (lowercase [a-z0-9_-]) */
    std::string              title_line1;     /* e.g. "ARMORED CORE" */
    std::string              title_line2;     /* e.g. "VERDICT DAY" */
    std::string              version;         /* e.g. "v0.1.0-alpha" */
    std::string              executable_path; /* resolved absolute path to regular file */
    std::string              working_dir;     /* optional working directory */
    std::vector<std::string> args;            /* optional argv arguments */
    std::string              manifest_path;   /* path of manifest JSON on disk */
    bool                     available = false;
};

/* Parse a single title manifest JSON string. Relative executable_path and
 * working_dir are resolved relative to manifest_dir. Validates ID, UTF-8/ASCII
 * control-char hygiene, rejects symlinks, and checks that executable_path
 * points to an existing regular file (unless verify_exists is false). */
bool parse_overed_title_manifest(const std::string& json_text,
                                 const std::string& manifest_dir,
                                 OveredTitleManifest& out,
                                 bool verify_exists = true);

/* Discover installed sibling title manifests for target_id (e.g. "acvd" from
 * OveredV, or "acv" from OveredVD). Searches:
 *   1. $OVERED_HUB_TITLES_DIR/<target_id>.manifest.json (and overed<target_id>.manifest.json)
 *   2. <exe_dir>/titles/ & <exe_dir>/
 *   3. <data_dir>/titles/ & <data_dir>/
 *   4. Sibling folder next to repo/install root (e.g. ../OveredVD/overedvd.manifest.json)
 * Returns true and populates out only when a valid manifest with an existing
 * executable is found. */
bool discover_sibling_title_manifest(const std::string& target_id,
                                     const std::string& exe_dir,
                                     const std::string& data_dir,
                                     OveredTitleManifest& out);

/* Spawn the discovered sibling title process cleanly without invoking a shell
 * (CreateProcessW on Windows; fork+execv on POSIX). Returns true on launch. */
bool launch_sibling_title_manifest(const OveredTitleManifest& manifest,
                                   std::string* err = nullptr);

} // namespace acv
