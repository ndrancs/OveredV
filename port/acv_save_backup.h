#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
namespace acv {
struct BackupOptions {
    std::string profile_name;
}; // Empty: source directory name.
struct BackupFile {
    std::string path;
    uint64_t size = 0;
    std::string sha256;
}; // savedata-relative
struct BackupManifest {
    uint32_t schema_version = 1;
    std::string profile_name;
    bool is_world = false;
    std::string world_account, world_host, world_title;
    std::vector<BackupFile> files;
};
struct BackupSummary {
    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    uint32_t excluded_count = 0;
};
// STORE-only ZIP; portable ASCII file names. Caller must stop game/save
// writers. Output objects are assigned only on success. No profile activation
// or network state changes.
bool export_save_profile_zip(const std::filesystem::path &profile_dir,
                             const std::filesystem::path &out_zip, const BackupOptions &opts = {},
                             BackupSummary *out_summary = nullptr, std::string *err = nullptr);
bool inspect_save_backup_zip(const std::filesystem::path &zip_path,
                             BackupManifest *out_manifest = nullptr, std::string *err = nullptr);
// Cooperative root lock serializes restores. Replacement retains a
// .bak.<timestamp> sibling.
bool import_save_backup_zip(const std::filesystem::path &zip_path,
                            const std::filesystem::path &profiles_root,
                            const std::string &target_profile_name, bool allow_replace,
                            std::filesystem::path *out_profile_dir = nullptr,
                            BackupManifest *out_manifest = nullptr, std::string *err = nullptr);
} // namespace acv
