#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
namespace acv {
inline constexpr size_t kShareEmblemBytes = 0x70c;
inline constexpr size_t kShareDesignBytes = 0x65a8;
inline constexpr size_t kShareWorgBytes = 0x58; // Hex stride, 88 decimal bytes.
inline constexpr size_t kShareUnacBytes = 0xD338; // ACVD BLUS31194 AI000..AI008.DAT (54,072 bytes).
inline constexpr size_t kShareUnacChipsOffset = 0xA6E0; // Start of AI Behavior Chip & Operation Tree in AI00x.DAT.
inline constexpr size_t kShareUnacChipsBytes = 0x2C58; // Standalone UNAC AI Behavior Chip block (11,352 bytes).
using ShareEmblem = std::array<uint8_t, kShareEmblemBytes>;
using ShareUnac   = std::vector<uint8_t>;
using ShareUnacChips = std::vector<uint8_t>;
// WORG records start with an inventory header: category +0, part +2, UID +8.
struct BuildTuningRecord {
    uint8_t uid_position = 0;
    std::array<uint8_t, kShareWorgBytes> bytes{};
};
struct AcBuild {
    std::array<uint8_t, 192> names{}; // Two independent 96-byte UTF-16BE fields.
    std::array<uint8_t, kShareDesignBytes> design{};
    std::vector<BuildTuningRecord> tuning;
};
bool encode_emblem_share_code(const ShareEmblem &, std::string *out_code,
                              std::string *err = nullptr);
bool decode_emblem_share_code(const std::string &, ShareEmblem *out_emblem,
                              std::string *err = nullptr);
bool encode_ac_build_share_code(const AcBuild &, std::string *out_code, std::string *err = nullptr);
bool decode_ac_build_share_code(const std::string &, AcBuild *out_build,
                                std::string *err = nullptr);
bool encode_acvd_build_share_code(const AcBuild &, std::string *out_code,
                                  std::string *err = nullptr);
bool decode_acvd_build_share_code(const std::string &, AcBuild *out_build,
                                  std::string *err = nullptr);
bool encode_unac_share_code(const ShareUnac &, std::string *out_code, std::string *err = nullptr);
bool decode_unac_share_code(const std::string &, ShareUnac *out_unac, std::string *err = nullptr);
bool encode_unac_chips_share_code(const ShareUnacChips &, std::string *out_code,
                                  std::string *err = nullptr);
bool decode_unac_chips_share_code(const std::string &, ShareUnacChips *out_chips,
                                  std::string *err = nullptr);
bool extract_unac_chips(const ShareUnac &unac, ShareUnacChips *out_chips,
                        std::string *err = nullptr);
bool apply_unac_chips(ShareUnac &unac, const ShareUnacChips &chips, std::string *err = nullptr);
bool extract_unac_ac_build(const ShareUnac &unac, AcBuild *out_build, std::string *err = nullptr);
bool apply_unac_ac_build(ShareUnac &unac, const AcBuild &build, std::string *err = nullptr);
// Buffers are modified only on success. Donor emblem identifiers are replaced
// with a deterministic local content ID (or cleared when empty) in both directions.
bool read_paint_emblem(const std::vector<uint8_t> &, int slot, ShareEmblem *,
                       std::string *err = nullptr);
bool write_paint_emblem(std::vector<uint8_t> &, int slot, const ShareEmblem &,
                        std::string *err = nullptr);
bool read_equipped_emblem(const std::vector<uint8_t> &, ShareEmblem *, std::string *err = nullptr);
bool write_equipped_emblem(std::vector<uint8_t> &, const ShareEmblem &, std::string *err = nullptr);
bool export_ac_build(const std::vector<uint8_t> &gprog, std::string *out_code,
                     std::string *err = nullptr);
bool import_ac_build(std::vector<uint8_t> &gprog, const std::string &code,
                     std::string *err = nullptr);
// Path adapters take profile directories; the GPROG adapter requires one
// unambiguous GPROG.DAT. Writes keep a .bak and publish via exclusive .tmp +
// atomic rename. Stop game/save writers first.
bool export_ac_build(const std::filesystem::path &profile_dir, std::string *out_code,
                     std::string *err = nullptr);
bool import_ac_build(const std::filesystem::path &profile_dir, const std::string &code,
                     std::string *err = nullptr);
bool export_paint_emblem(const std::filesystem::path &paint_dat, int slot, std::string *out_code,
                         std::string *err = nullptr);
bool import_paint_emblem(const std::filesystem::path &paint_dat, int slot, const std::string &code,
                         std::string *err = nullptr);
bool export_equipped_emblem(const std::filesystem::path &profile_dir, std::string *out_code,
                            std::string *err = nullptr);
bool import_equipped_emblem(const std::filesystem::path &profile_dir, const std::string &code,
                            std::string *err = nullptr);
bool export_unac_slot(const std::filesystem::path &profile_dir, int slot, std::string *out_code,
                      std::string *err = nullptr);
bool import_unac_slot(const std::filesystem::path &profile_dir, int slot, const std::string &code,
                      std::string *err = nullptr);
bool export_unac_chips_slot(const std::filesystem::path &profile_dir, int slot,
                            std::string *out_code, std::string *err = nullptr);
bool import_unac_chips_slot(const std::filesystem::path &profile_dir, int slot,
                            const std::string &code, std::string *err = nullptr);
bool import_unac_ac_build_slot(const std::filesystem::path &profile_dir, int slot,
                               const std::string &code, std::string *err = nullptr);
// Error: empty list / -1 with *err set; a valid full library returns -1 with an
// empty error.
std::vector<int> list_paint_emblem_slots(const std::filesystem::path &paint_dat,
                                         std::string *err = nullptr);
int find_first_empty_emblem_slot(const std::filesystem::path &paint_dat,
                                 std::string *err = nullptr);
} // namespace acv
