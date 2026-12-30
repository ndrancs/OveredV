#include "acv_save_pvp.h"
#include "acv_config.h"
#include "overed_title.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <utility>

#ifndef _WIN32
#  include <fcntl.h>
#  include <unistd.h>
#else
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace fs = std::filesystem;

namespace acv {

namespace {

constexpr size_t   kGprogSize          = 0x38510u; /* ACV BLUS30516 GPROG.DAT */
constexpr size_t   kAcvdGprogSize      = 0x16B38u; /* ACVD BLUS31194 GPROG.DAT (92984 bytes) */

/* ACVD BLUS31194 v01.02 GPROG.DAT offsets (verified from EBOOT.elf + live save). */
constexpr size_t   kAcvdTimestampOff     = 0x0000Cu;
constexpr size_t   kAcvdOnlineMoneyOff   = 0x00014u;
constexpr size_t   kAcvdOfflineMoneyOff  = 0x00018u;
constexpr size_t   kAcvdRankBonusPtsOff  = 0x004BCu;
constexpr uint32_t kAcvdRankBonusMax     = 9999999u; /* maxes Player Rank -> unlocks PartsShopLineup */
constexpr size_t   kAcvdMissionOff       = 0x004D0u;
constexpr size_t   kAcvdMissionStride    = 0x0Cu;
constexpr size_t   kAcvdMissionSlots     = 96u;
constexpr size_t   kAcvdGarageCountOff   = 0x00950u;
constexpr size_t   kAcvdGarageEntriesOff = 0x00958u;
constexpr uint32_t kAcvdGarageMaxArray   = 3000u;
constexpr size_t   kAcvdSecCountOff      = 0x0C4ECu;
constexpr size_t   kAcvdEmblemCountOff   = 0x122B0u;
constexpr size_t   kAcvdEmblemEntriesOff = 0x122B4u;
constexpr size_t   kAcvdWorkshopC1Off    = 0x142B4u;
constexpr size_t   kAcvdWorkshopC2Off    = 0x142B8u;
constexpr size_t   kAcvdWorkshopT1Off    = 0x142BCu;
constexpr size_t   kAcvdWorkshopT2Off    = 0x1433Cu;

constexpr size_t   kMissionOff         = 0x01710u;
constexpr size_t   kMissionStride      = 0x28u;
constexpr size_t   kMissionSlots       = 160u;
constexpr uint16_t kMissionEmptyId     = 0xFFFFu;
constexpr uint8_t  kMissionRankUnclear = 0xFFu;
constexpr uint8_t  kMissionRankCleared = 0x06u;

constexpr size_t   kEmblemCountOff     = 0x03410u;
constexpr size_t   kEmblemEntriesOff   = 0x03414u;
constexpr uint32_t kEmblemMaxEntries   = 2048u;

constexpr size_t   kWorkshopC1Off      = 0x05414u;
constexpr size_t   kWorkshopC2Off      = 0x05418u;
constexpr size_t   kWorkshopT1Off      = 0x0541Cu;
constexpr uint32_t kWorkshopT1Max      = 32u;
constexpr size_t   kWorkshopT2Off      = 0x0549Cu;
constexpr uint32_t kWorkshopT2Max      = 2048u;

constexpr size_t   kWorgOff            = 0x07500u;
constexpr uint32_t kWorgVersion        = 0x00009000u;
constexpr uint32_t kWorgMaxEntries     = 999u;

constexpr size_t   kGreetingOff        = 0x1D04Cu;
constexpr size_t   kGreetingBytes      = 64u;
constexpr size_t   kPilotNameOff       = 0x27728u;
constexpr size_t   kPilotNameBytes     = 64u;
constexpr size_t   kMoneyOff           = 0x27768u;
constexpr uint32_t kMoneyMax           = 999999999u;
constexpr uint32_t kPvpMoneyAu         = 99999999u;
constexpr size_t   kPlaytimeOff        = 0x27770u;

constexpr size_t   kGarageCountOff     = 0x27778u;
constexpr size_t   kGarageEntriesOff   = 0x27780u;
constexpr size_t   kGarageStride       = 0x10u;
constexpr uint32_t kGarageMaxArray     = 1500u;
constexpr size_t   kGarageCapOff       = 0x2D54Cu;
constexpr uint8_t  kGarageFlagSeen     = 0x80u;
constexpr uint8_t  kGarageFlagOwned    = 0x40u;
constexpr uint8_t  kGarageFlagOwnedSeen = kGarageFlagSeen | kGarageFlagOwned;

constexpr size_t   kTeamTotalExpOff    = 0x38398u;
constexpr size_t   kTeamCurExpOff      = 0x383A4u;
constexpr size_t   kTeamLevelOff       = 0x383ACu;
constexpr size_t   kTeamFloorExpOff    = 0x383B4u;
constexpr size_t   kTeamNextExpOff     = 0x383BCu;
constexpr uint32_t kTeamLevelMax       = 999u;
constexpr uint32_t kTeamLevelAllShop   = 50u;
constexpr size_t   kTimestampOff       = 0x38508u;

inline uint16_t rd_be16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t rd_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
            static_cast<uint32_t>(p[3]);
}

inline uint64_t rd_be64(const uint8_t* p)
{
    return (static_cast<uint64_t>(rd_be32(p)) << 32) | rd_be32(p + 4);
}

inline void wr_be16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

inline void wr_be32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void wr_be64(uint8_t* p, uint64_t v)
{
    wr_be32(p, static_cast<uint32_t>(v >> 32));
    wr_be32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

#ifdef _WIN32
std::wstring utf8_to_wide_pvp(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}
#endif

fs::path u8_path(const std::string& s)
{
#ifdef _WIN32
    return fs::path(utf8_to_wide_pvp(s));
#else
    return fs::path(s);
#endif
}

std::string path_u8(const fs::path& p)
{
#ifdef _WIN32
    const std::wstring& w = p.native();
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
#else
    return p.native();
#endif
}

bool read_regular_file_nosymlink(const fs::path& p, std::vector<uint8_t>& out, size_t max_bytes = 32u * 1024u * 1024u)
{
    out.clear();
    std::error_code ec;
    const auto st = fs::symlink_status(p, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return false;
    const auto sz = fs::file_size(p, ec);
    if (ec || sz == 0 || sz > max_bytes) return false;
    std::ifstream in(p, std::ios::in | std::ios::binary);
    if (!in.is_open()) return false;
    out.resize(static_cast<size_t>(sz));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
    return in.good() || static_cast<size_t>(in.gcount()) == static_cast<size_t>(sz);
}

bool write_bytes_atomic(const fs::path& target, const std::vector<uint8_t>& data, std::string* err)
{
    static std::atomic<uint64_t> s_seq{0};
    const std::string target_u8 = path_u8(target);
#ifndef _WIN32
    /* Anchor open/write/rename to a verified O_DIRECTORY|O_NOFOLLOW parent fd to prevent
     * directory-symlink TOCTOU races on the cloned profile directory. */
    const fs::path parent = target.parent_path();
    const std::string fname = path_u8(target.filename());
    if (parent.empty() || fname.empty() || fname == "." || fname == "..") {
        if (err) *err = "Invalid target save path";
        return false;
    }
    const int dir_fd = open(path_u8(parent).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dir_fd < 0) {
        if (err) *err = "Target save directory is missing or symlinked";
        return false;
    }
    const unsigned long pid = static_cast<unsigned long>(getpid());
    int fd = -1;
    std::string tmp_name;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint64_t seq = s_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_name = "." + fname + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        fd = openat(dir_fd, tmp_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) break;
    }
    if (fd < 0) {
        close(dir_fd);
        if (err) *err = "Cannot create temporary save file";
        return false;
    }
    size_t written = 0;
    while (written < data.size()) {
        const ssize_t n = write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlinkat(dir_fd, tmp_name.c_str(), 0);
            close(dir_fd);
            if (err) *err = "Failed writing save file";
            return false;
        }
        written += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        if (err) *err = "Failed syncing save file";
        return false;
    }
    if (renameat(dir_fd, tmp_name.c_str(), dir_fd, fname.c_str()) != 0) {
        unlinkat(dir_fd, tmp_name.c_str(), 0);
        close(dir_fd);
        if (err) *err = "Failed committing save file";
        return false;
    }
    fsync(dir_fd);
    close(dir_fd);
    return true;
#else
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    const std::wstring dst_w = target.native();
    std::wstring tmp_w;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const uint64_t seq = s_seq.fetch_add(1, std::memory_order_relaxed);
        const std::string tmp_u8 = target_u8 + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        tmp_w = utf8_to_wide_pvp(tmp_u8);
        h = CreateFileW(tmp_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot create temporary save file";
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, NULL) &&
                    written == static_cast<DWORD>(data.size()) && FlushFileBuffers(h);
    CloseHandle(h);
    BOOL moved = FALSE;
    if (ok) {
        for (int r = 0; r < 10; ++r) {
            if (MoveFileExW(tmp_w.c_str(), dst_w.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                moved = TRUE;
                break;
            }
            const DWORD le = GetLastError();
            if (le != ERROR_ACCESS_DENIED && le != ERROR_SHARING_VIOLATION) break;
            Sleep(30u * static_cast<DWORD>(r + 1));
        }
    }
    if (!ok || !moved) {
        DeleteFileW(tmp_w.c_str());
        if (err) *err = ok ? "Failed committing save file" : "Failed writing save file";
        return false;
    }
    return true;
#endif
}

/* Closed-form exact EXP floor for levels 0..121 (matches offlineexp2teamlv.bin). */
uint32_t exp_for_team_level_standalone(uint32_t level)
{
    uint32_t exp = 0;
    for (uint32_t k = 0; k < level; ++k) {
        if (k < 15u)      exp += 200u;
        else if (k < 30u) exp += 400u;
        else if (k < 39u) exp += 800u;
        else if (k < 45u) exp += 1500u;
        else if (k < 50u) exp += 2000u;
        else              exp += 3000u + (k - 50u) * 100u;
    }
    return exp;
}

struct ParamRow {
    uint32_t id = 0;
    uint32_t roff = 0;
};

bool parse_param_rows(const std::vector<uint8_t>& data, size_t min_row_size, std::vector<ParamRow>& out_rows)
{
    out_rows.clear();
    if (data.size() < 0x30u) return false;
    const uint16_t nrows = rd_be16(data.data() + 10);
    const size_t table_end = 0x30u + static_cast<size_t>(nrows) * 12u;
    if (table_end > data.size()) return false;
    out_rows.reserve(nrows);
    for (uint16_t i = 0; i < nrows; ++i) {
        const uint8_t* p = data.data() + 0x30u + static_cast<size_t>(i) * 12u;
        const uint32_t rid  = rd_be32(p);
        const uint32_t roff = rd_be32(p + 4);
        if (roff < table_end || static_cast<size_t>(roff) + min_row_size > data.size()) {
            return false;
        }
        out_rows.push_back(ParamRow{ rid, roff });
    }
    return true;
}

int shop_to_gprog_category(uint8_t shop_cat)
{
    switch (shop_cat) {
    case 0:  return 0;
    case 1:  return 1;
    case 2:  return 2;
    case 3:  return 3;
    case 4:  return 4;
    case 5:  return 5;
    case 6:  return 6;
    case 10: return 10;
    case 11: return 12;
    case 12: return 14;
    case 13: return 9;
    default: return -1;
    }
}

bool load_shop_lineup(const fs::path& param_dir, std::vector<std::pair<uint8_t, uint16_t>>& out,
                      bool prefer_acvd = false)
{
    std::vector<uint8_t> data;
    const fs::path primary = param_dir / (prefer_acvd ? "partsshoplineup.bin" : "offlineshoplineup.bin");
    const fs::path fallback = param_dir / (prefer_acvd ? "offlineshoplineup.bin" : "partsshoplineup.bin");
    if (!read_regular_file_nosymlink(primary, data) &&
        !read_regular_file_nosymlink(fallback, data)) {
        return false;
    }
    std::vector<ParamRow> rows;
    if (!parse_param_rows(data, 8u, rows)) return false;
    std::set<std::pair<uint8_t, uint16_t>> seen;
    for (const auto& r : rows) {
        const uint8_t* p = data.data() + r.roff;
        const uint8_t  shop_cat = p[2];
        uint16_t pid = rd_be16(p + 4);
        const int gcat = shop_to_gprog_category(shop_cat);
        if (gcat < 0 || pid == 0u) continue;
        /* Double-shoulder Arms use legacy xx5 IDs in offlineshoplineup.bin -> 5000 + (pid - 5). */
        if (shop_cat == 2u && (pid % 10u) == 5u && pid < 5000u) {
            pid = static_cast<uint16_t>(5000u + (pid - 5u));
        }
        seen.insert({ static_cast<uint8_t>(gcat), pid });
    }
    out.assign(seen.begin(), seen.end());
    return !out.empty();
}

void load_overed_weapons_optional(const fs::path& param_dir, std::vector<std::pair<uint8_t, uint16_t>>& out)
{
    std::vector<uint8_t> data;
    if (!read_regular_file_nosymlink(param_dir / "acvparts.bin", data)) return;
    constexpr size_t kHdrSize = 0x34u;
    if (data.size() < kHdrSize) return;
    static constexpr uint32_t kStrides[14] = {
        0x144u, 0x144u, 0x148u, 0x174u, 0x148u, 0x144u, 0x150u,
        0u, 0u, 0u, 0x1A0u, 0x1ACu, 0x1C4u, 0x134u
    };
    uint16_t counts[14]{};
    uint64_t expected = kHdrSize;
    for (int i = 0; i < 14; ++i) {
        counts[i] = rd_be16(data.data() + 4 + i * 2);
        expected += static_cast<uint64_t>(counts[i]) * kStrides[i];
    }
    if (expected != data.size()) return;
    size_t off = kHdrSize;
    for (int i = 0; i < 11; ++i) off += static_cast<size_t>(counts[i]) * kStrides[i];
    const size_t stride = kStrides[11];
    std::set<uint16_t> seen;
    for (uint16_t i = 0; i < counts[11]; ++i) {
        const uint16_t pid = rd_be16(data.data() + off + static_cast<size_t>(i) * stride);
        if (pid != 0u && pid < 9000u && (pid % 10u) == 0u && seen.insert(pid).second) {
            out.push_back({ 12u, pid });
        }
    }
}

bool load_playable_missions(const fs::path& param_dir, std::vector<uint16_t>& out)
{
    out.clear();
    std::vector<uint8_t> data;
    if (!read_regular_file_nosymlink(param_dir / "missionmenudataparam.bin", data)) return false;
    std::vector<ParamRow> rows;
    if (!parse_param_rows(data, 8u, rows)) return false;
    std::set<uint16_t> ids;
    for (const auto& r : rows) {
        const uint8_t* p = data.data() + r.roff;
        const uint8_t mtype = p[0];
        const uint8_t req   = p[3];
        const uint32_t u4   = rd_be32(p + 4);
        if (u4 == 0xFFFFFFFFu) continue;
        if (r.id >= kMissionEmptyId) continue;
        if (mtype == 0u && r.id < 11u && req != 255u) {
            ids.insert(static_cast<uint16_t>(r.id));
        } else if (r.id >= 2000u && r.id < 2800u && mtype == 2u && req != 255u) {
            ids.insert(static_cast<uint16_t>(r.id));
        } else if (r.id >= 4000u && r.id <= 4047u &&
                   r.id != 4006u && r.id != 4023u && r.id != 4048u) {
            if (r.id == 4000u || req != 255u) {
                ids.insert(static_cast<uint16_t>(r.id));
            }
        }
    }
    out.assign(ids.begin(), ids.end());
    return !out.empty();
}

void write_packed_now_timestamp(uint8_t* dst)
{
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
#ifdef _WIN32
    if (localtime_s(&tm_buf, &now) != 0) return;
#else
    if (!localtime_r(&now, &tm_buf)) return;
#endif
    const uint32_t year  = static_cast<uint32_t>(tm_buf.tm_year + 1900);
    const uint32_t month = static_cast<uint32_t>(tm_buf.tm_mon + 1);
    const uint32_t day   = static_cast<uint32_t>(tm_buf.tm_mday);
    const uint32_t hour  = static_cast<uint32_t>(tm_buf.tm_hour);
    const uint32_t min   = static_cast<uint32_t>(tm_buf.tm_min);
    const uint32_t sec   = static_cast<uint32_t>(std::min(tm_buf.tm_sec, 59));
    const uint32_t d0 = ((year & 0x3FFFu) << 18) | ((month & 0xFu) << 14) | ((day & 0x1Fu) << 9);
    const uint32_t d1 = ((hour & 0x1Fu) << 27) | ((min & 0x3Fu) << 21) | ((sec & 0x3Fu) << 15);
    wr_be32(dst, d0);
    wr_be32(dst + 4, d1);
}

fs::path find_gprog_in_profile(const fs::path& profile_dir)
{
    auto is_valid_file = [](const fs::path& d, const fs::path& f) -> bool {
        std::error_code ec;
        const auto dst = fs::symlink_status(d, ec);
        if (ec || !fs::exists(dst) || fs::is_symlink(dst) || !fs::is_directory(dst)) return false;
        const auto fst = fs::symlink_status(f, ec);
        return !ec && fs::exists(fst) && !fs::is_symlink(fst) && fs::is_regular_file(fst);
    };
    /* Check all registered ACVD and ACV SKU save_game_dir names in catalog order. */
    for (int pass = 0; pass < 2; ++pass) {
        const int want_tid = (pass == 0) ? OVERED_TITLE_ACVD : OVERED_TITLE_ACV;
        for (int i = 0; i < overed::kSkuCount; ++i) {
            const auto& sku = overed::sku_descriptor(static_cast<overed::SkuId>(i));
            if (sku.title_id != want_tid) continue;
            const fs::path sdir = profile_dir / sku.save_game_dir;
            const fs::path sfile = sdir / "GPROG.DAT";
            if (is_valid_file(sdir, sfile)) return sfile;
        }
    }

    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(profile_dir, ec)) {
        if (ec) break;
        std::error_code sec;
        const auto st = entry.symlink_status(sec);
        if (sec || fs::is_symlink(st) || !fs::is_directory(st)) continue;
        std::string fn = path_u8(entry.path().filename());
        for (char& c : fn) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (fn == "world_backups") continue;
        const fs::path cand = entry.path() / "GPROG.DAT";
        if (is_valid_file(entry.path(), cand)) return cand;
    }
    return {};
}

bool load_acvd_playable_missions(const fs::path& param_dir, std::vector<uint16_t>& out)
{
    out.clear();
    std::vector<uint8_t> data;
    if (!read_regular_file_nosymlink(param_dir / "missionmenudataparam.bin", data)) return false;
    std::vector<ParamRow> rows;
    if (!parse_param_rows(data, 12u, rows)) return false;
    std::set<uint16_t> ids;
    for (const auto& r : rows) {
        const uint8_t* p = data.data() + r.roff;
        if (r.id >= kMissionEmptyId || r.id == 90u) continue; /* skip prologue tutorial ch0090 */
        if (rd_be32(p + 8u) == 0xFFFFFFFFu) continue;
        ids.insert(static_cast<uint16_t>(r.id));
    }
    out.assign(ids.begin(), ids.end());
    return !out.empty();
}

std::string read_env_var_from_file(const fs::path& env_path, const char* key)
{
    std::error_code ec;
    const auto st = fs::symlink_status(env_path, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_regular_file(st)) return {};
    std::ifstream in(env_path);
    if (!in) return {};
    const std::string prefix_export = std::string("export ") + key + "=";
    const std::string prefix_plain  = std::string(key) + "=";
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t pos = 0;
        if (line.rfind(prefix_export, 0) == 0) pos = prefix_export.size();
        else if (line.rfind(prefix_plain, 0) == 0) pos = prefix_plain.size();
        else continue;
        std::string val = line.substr(pos);
        if (val.size() >= 2 &&
            ((val.front() == '\'' && val.back() == '\'') ||
             (val.front() == '"' && val.back() == '"'))) {
            val = val.substr(1, val.size() - 2);
        }
        if (!val.empty()) return val;
    }
    return {};
}

bool valid_param_dir(const fs::path& p)
{
    std::error_code ec;
    const auto st = fs::symlink_status(p, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st) || !fs::is_directory(st)) return false;
    for (const char* name : { "partsshoplineup.bin", "offlineshoplineup.bin" }) {
        const auto f = p / name;
        const auto fst = fs::symlink_status(f, ec);
        if (!ec && fs::exists(fst) && !fs::is_symlink(fst) && fs::is_regular_file(fst)) return true;
    }
    return false;
}

} // namespace

std::string verify_gprog_bytes(const std::vector<uint8_t>& buf)
{
    if (buf.size() == kAcvdGprogSize) {
        bool any_nonzero = false;
        for (uint8_t c : buf) {
            if (c != 0u) { any_nonzero = true; break; }
        }
        if (!any_nonzero) return "Empty Verdict Day GPROG.DAT";
        if (buf[0x0003u] > 2u) return "Invalid Verdict Day save mode in GPROG.DAT";
        if (rd_be32(buf.data() + kAcvdOnlineMoneyOff) > kMoneyMax ||
            rd_be32(buf.data() + kAcvdOfflineMoneyOff) > kMoneyMax) {
            return "Verdict Day money out of range";
        }
        if (rd_be32(buf.data() + kAcvdGarageCountOff) > kAcvdGarageMaxArray ||
            rd_be32(buf.data() + kAcvdSecCountOff) > kAcvdGarageMaxArray) {
            return "Verdict Day garage count exceeds buffer";
        }
        if (rd_be32(buf.data() + kAcvdEmblemCountOff) > kEmblemMaxEntries) {
            return "Verdict Day emblem count out of range";
        }
        if (rd_be32(buf.data() + kAcvdWorkshopC1Off) > kWorkshopT1Max) {
            return "Verdict Day workshop theme count out of range";
        }
        if (rd_be32(buf.data() + kAcvdWorkshopC2Off) > kWorkshopT2Max) {
            return "Verdict Day workshop prop count out of range";
        }
        return {};
    }
    if (buf.size() != kGprogSize) {
        return "Invalid GPROG.DAT size (expected 92984 or 230672 bytes)";
    }
    if (std::memcmp(buf.data() + kWorgOff, "WORG", 4) != 0) {
        return "Invalid WORG header magic in GPROG.DAT";
    }
    const uint32_t worg_ver = rd_be32(buf.data() + kWorgOff + 4);
    const uint32_t worg_cnt = rd_be32(buf.data() + kWorgOff + 8);
    if (worg_ver != kWorgVersion) return "Unexpected WORG version in GPROG.DAT";
    if (worg_cnt > kWorgMaxEntries) return "WORG count out of range in GPROG.DAT";

    if (rd_be32(buf.data() + kEmblemCountOff) > kEmblemMaxEntries) return "Emblem count out of range";
    if (rd_be32(buf.data() + kWorkshopC1Off) > kWorkshopT1Max) return "Workshop theme count out of range";
    if (rd_be32(buf.data() + kWorkshopC2Off) > kWorkshopT2Max) return "Workshop prop count out of range";

    const uint32_t gcnt = rd_be32(buf.data() + kGarageCountOff);
    const uint32_t gcap = rd_be32(buf.data() + kGarageCapOff);
    if (gcnt > kGarageMaxArray) return "Garage count exceeds buffer";
    if (gcap > 0u && gcnt > gcap) return "Garage count exceeds capacity";

    auto check_utf16_nul = [&](size_t off, size_t len, const char* lbl) -> std::string {
        bool found_nul = false;
        for (size_t i = 0; i < len; i += 2u) {
            const uint16_t ch = rd_be16(buf.data() + off + i);
            if (ch == 0u) { found_nul = true; break; }
            if (ch >= 0xD800u && ch <= 0xDFFFu) return std::string(lbl) + " has invalid UTF-16 surrogate";
        }
        return found_nul ? std::string() : (std::string(lbl) + " missing UTF-16BE NUL terminator");
    };
    if (std::string e = check_utf16_nul(kPilotNameOff, kPilotNameBytes, "Pilot name"); !e.empty()) return e;
    if (std::string e = check_utf16_nul(kGreetingOff, kGreetingBytes, "Greeting"); !e.empty()) return e;

    if (rd_be32(buf.data() + kMoneyOff) > kMoneyMax) return "Money out of range";
    const uint32_t pt_bits = rd_be32(buf.data() + kPlaytimeOff);
    float pt = 0.0f;
    std::memcpy(&pt, &pt_bits, sizeof(pt));
    if (!std::isfinite(pt) || pt < 0.0f) return "Invalid playtime value";
    if (rd_be32(buf.data() + kTeamLevelOff) > kTeamLevelMax) return "Team level out of range";
    return {};
}

std::string discover_acv_param_dir(const std::string& gamedata_root, bool prefer_acvd)
{
    std::vector<fs::path> candidates;
    auto push_vfs = [&](const std::string& vfs_str) {
        if (vfs_str.empty()) return;
        const fs::path vp = u8_path(vfs_str);
        candidates.push_back(vp / "PS3_GAME" / "USRDIR" / "param");
        candidates.push_back(vp / "USRDIR" / "param");
        candidates.push_back(vp / "param");
    };
    const char* primary_env   = prefer_acvd ? "acvd_paths.env" : "acv_paths.env";
    const char* fallback_env  = prefer_acvd ? "acv_paths.env"  : "acvd_paths.env";
    const char* primary_tid   = overed::active_sku_for_title(
                                    prefer_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv).serial;
    const char* fallback_tid  = overed::active_sku_for_title(
                                    prefer_acvd ? overed::TitleId::Acv : overed::TitleId::Acvd).serial;
    if (!gamedata_root.empty()) {
        const fs::path gp = u8_path(gamedata_root);
        /* Title-scoped paths.env takes precedence over ambient process env so
         * cloning an ACV or ACVD save in the monorepo Hub picks the matching title's param/. */
        push_vfs(read_env_var_from_file(gp / primary_env,  "PS3_VFS_ROOT"));
        push_vfs(read_env_var_from_file(gp / fallback_env, "PS3_VFS_ROOT"));
        candidates.push_back(gp / "PS3_GAME" / "USRDIR" / "param");
        candidates.push_back(gp / "dev_hdd0" / "game" / primary_tid  / "USRDIR" / "param");
        candidates.push_back(gp / "hdd0"     / "game" / primary_tid  / "USRDIR" / "param");
        candidates.push_back(gp / "dev_hdd0" / "game" / fallback_tid / "USRDIR" / "param");
        candidates.push_back(gp / "hdd0"     / "game" / fallback_tid / "USRDIR" / "param");
        if (gp.has_parent_path()) {
            candidates.push_back(gp.parent_path() / "game" / "PS3_GAME" / "USRDIR" / "param");
        }
    }
    if (const char* hdd0 = std::getenv("PS3_HDD0_ROOT"); hdd0 && hdd0[0]) {
        const fs::path hp = u8_path(hdd0);
        candidates.push_back(hp / "game" / primary_tid  / "USRDIR" / "param");
        candidates.push_back(hp / "game" / fallback_tid / "USRDIR" / "param");
    }
    if (const char* vfs = std::getenv("PS3_VFS_ROOT"); vfs && vfs[0]) {
        push_vfs(vfs);
    }
    for (const auto& c : candidates) {
        if (valid_param_dir(c)) return path_u8(c);
    }
    return {};
}

bool apply_pvp_ready_to_gprog(std::vector<uint8_t>& buf,
                              const std::string& param_dir,
                              PvpUnlockSummary* out_summary,
                              std::string* err)
{
    if (std::string v = verify_gprog_bytes(buf); !v.empty()) {
        if (err) *err = v;
        return false;
    }

    std::vector<uint8_t> work = buf;
    PvpUnlockSummary sum{};

    if (work.size() == kAcvdGprogSize) {
        /* 1. Online & Offline Money -> 99,999,999 Au */
        wr_be32(work.data() + kAcvdOnlineMoneyOff, kPvpMoneyAu);
        wr_be32(work.data() + kAcvdOfflineMoneyOff, kPvpMoneyAu);

        /* 2. Player Rank bonus points -> maxes Shop Rank for PartsShopLineup.bin */
        wr_be32(work.data() + kAcvdRankBonusPtsOff, kAcvdRankBonusMax);

        /* 3. Unlock all emblem pieces */
        const uint32_t ecnt = std::min(rd_be32(work.data() + kAcvdEmblemCountOff), kEmblemMaxEntries);
        for (uint32_t i = 0; i < ecnt; ++i) {
            uint8_t& state = work[kAcvdEmblemEntriesOff + static_cast<size_t>(i) * 4u + 2u];
            if (state == 2u) {
                state = 1u;
                sum.emblems_unlocked++;
            }
        }

        /* 4. Unlock all workshop themes & props */
        const uint32_t c1 = std::min(rd_be32(work.data() + kAcvdWorkshopC1Off), kWorkshopT1Max);
        for (uint32_t i = 0; i < c1; ++i) {
            uint8_t& state = work[kAcvdWorkshopT1Off + static_cast<size_t>(i) * 4u + 2u];
            if (state == 2u) {
                state = 1u;
                sum.workshop_unlocked++;
            }
        }
        const uint32_t c2 = std::min(rd_be32(work.data() + kAcvdWorkshopC2Off), kWorkshopT2Max);
        for (uint32_t i = 0; i < c2; ++i) {
            uint8_t& state = work[kAcvdWorkshopT2Off + static_cast<size_t>(i) * 4u + 2u];
            if (state == 2u) {
                state = 1u;
                sum.workshop_unlocked++;
            }
        }

        /* 5. If mounted param/ directory is available, pre-own all PartsShopLineup parts
         * and mark all playable Story Missions cleared. */
        if (!param_dir.empty()) {
            const fs::path pdir = u8_path(param_dir);
            std::vector<std::pair<uint8_t, uint16_t>> want_parts;
            if (load_shop_lineup(pdir, want_parts, true)) {
                sum.used_param_dir = true;
                std::sort(want_parts.begin(), want_parts.end());
                want_parts.erase(std::unique(want_parts.begin(), want_parts.end()), want_parts.end());

                struct GarageEntry {
                    uint8_t  cat = 0;
                    uint8_t  flags = 0;
                    uint16_t pid = 0;
                    uint32_t u4 = 0;
                    uint64_t uid = 0;
                };
                const uint32_t gcnt = rd_be32(work.data() + kAcvdGarageCountOff);
                std::vector<GarageEntry> existing;
                existing.reserve(kAcvdGarageMaxArray);
                std::map<std::pair<uint8_t, uint16_t>, size_t> untuned;
                for (uint32_t i = 0; i < gcnt; ++i) {
                    const uint8_t* p = work.data() + kAcvdGarageEntriesOff + static_cast<size_t>(i) * kGarageStride;
                    GarageEntry ge{ p[0], p[1], rd_be16(p + 2), rd_be32(p + 4), rd_be64(p + 8) };
                    if (ge.uid == 0u && (ge.u4 >> 16) == 0u) untuned[{ ge.cat, ge.pid }] = existing.size();
                    existing.push_back(ge);
                }
                /* ACVD flags: 0x80=owned, 0x40=untuned -> 0xC0. */
                for (const auto& kv : want_parts) {
                    auto it = untuned.find(kv);
                    if (it != untuned.end()) {
                        if (!(existing[it->second].flags & 0x80u)) {
                            existing[it->second].flags |= 0xC0u;
                            sum.parts_added++;
                        }
                    } else if (existing.size() < kAcvdGarageMaxArray) {
                        untuned[kv] = existing.size();
                        existing.push_back(GarageEntry{ kv.first, 0xC0u, kv.second, 0u, 0u });
                        sum.parts_added++;
                    }
                }
                std::sort(existing.begin(), existing.end(), [](const GarageEntry& a, const GarageEntry& b) {
                    if (a.cat != b.cat) return a.cat < b.cat;
                    if (a.pid != b.pid) return a.pid < b.pid;
                    return a.uid < b.uid;
                });
                wr_be32(work.data() + kAcvdGarageCountOff, static_cast<uint32_t>(existing.size()));
                wr_be32(work.data() + kAcvdGarageCountOff + 4u, 0u);
                for (size_t i = 0; i < existing.size(); ++i) {
                    uint8_t* p = work.data() + kAcvdGarageEntriesOff + i * kGarageStride;
                    p[0] = existing[i].cat;
                    p[1] = existing[i].flags;
                    wr_be16(p + 2, existing[i].pid);
                    wr_be32(p + 4, existing[i].u4);
                    wr_be64(p + 8, existing[i].uid);
                }
                const size_t tail_off = kAcvdGarageEntriesOff + existing.size() * kGarageStride;
                const size_t tail_end = kAcvdGarageEntriesOff + static_cast<size_t>(kAcvdGarageMaxArray) * kGarageStride;
                if (tail_end > tail_off) std::memset(work.data() + tail_off, 0, tail_end - tail_off);
                sum.parts_total = static_cast<int>(existing.size());
            }

            std::vector<uint16_t> want_missions;
            if (load_acvd_playable_missions(pdir, want_missions)) {
                std::map<uint16_t, size_t> existing_m;
                std::vector<size_t> empty_slots;
                for (size_t i = 0; i < kAcvdMissionSlots; ++i) {
                    const uint16_t mid = rd_be16(work.data() + kAcvdMissionOff + i * kAcvdMissionStride);
                    if (mid == 0u || mid == kMissionEmptyId) empty_slots.push_back(i);
                    else existing_m[mid] = i;
                }
                size_t empty_cursor = 0;
                for (uint16_t mid : want_missions) {
                    auto it = existing_m.find(mid);
                    if (it != existing_m.end()) {
                        uint8_t* p = work.data() + kAcvdMissionOff + it->second * kAcvdMissionStride;
                        if (!(p[0x04] & 0x01u)) {
                            if (p[0x02] == kMissionRankUnclear) p[0x02] = kMissionRankCleared;
                            p[0x04] |= 0x05u;
                            if (rd_be32(p + 0x08) == 0u) wr_be32(p + 0x08, 100u);
                            sum.missions_cleared++;
                        }
                    } else if (empty_cursor < empty_slots.size()) {
                        const size_t slot = empty_slots[empty_cursor++];
                        uint8_t* p = work.data() + kAcvdMissionOff + slot * kAcvdMissionStride;
                        std::memset(p, 0, kAcvdMissionStride);
                        wr_be16(p, mid);
                        p[0x02] = kMissionRankCleared;
                        p[0x04] = 0x05u;
                        wr_be32(p + 0x08, 100u);
                        existing_m[mid] = slot;
                        sum.missions_cleared++;
                    }
                }
            }
        }

        work[0x0002u] = 1u;
        if (work[0x0003u] == 0u) work[0x0003u] = 1u;
        write_packed_now_timestamp(work.data() + kAcvdTimestampOff);

        if (std::string post_err = verify_gprog_bytes(work); !post_err.empty()) {
            if (err) *err = "Post-edit verification failed: " + post_err;
            return false;
        }
        buf = std::move(work);
        if (out_summary) *out_summary = sum;
        return true;
    }

    /* 1. Money -> 99,999,999 Au */
    wr_be32(work.data() + kMoneyOff, kPvpMoneyAu);

    /* 2. Offline Team Level -> 50 (unlocks all 338 Shop parts in-game) */
    const uint32_t floor_exp = exp_for_team_level_standalone(kTeamLevelAllShop);
    const uint32_t next_exp  = exp_for_team_level_standalone(kTeamLevelAllShop + 1u);
    wr_be32(work.data() + kTeamTotalExpOff, floor_exp);
    wr_be32(work.data() + kTeamCurExpOff, floor_exp);
    wr_be32(work.data() + kTeamLevelOff, kTeamLevelAllShop);
    wr_be32(work.data() + kTeamFloorExpOff, floor_exp);
    wr_be32(work.data() + kTeamNextExpOff, next_exp);

    /* 3. Unlock all emblem pieces */
    const uint32_t ecnt = std::min(rd_be32(work.data() + kEmblemCountOff), kEmblemMaxEntries);
    for (uint32_t i = 0; i < ecnt; ++i) {
        uint8_t& state = work[kEmblemEntriesOff + static_cast<size_t>(i) * 4u + 2u];
        if (state == 2u) {
            state = 1u;
            sum.emblems_unlocked++;
        }
    }

    /* 4. Unlock all workshop themes & props */
    const uint32_t c1 = std::min(rd_be32(work.data() + kWorkshopC1Off), kWorkshopT1Max);
    for (uint32_t i = 0; i < c1; ++i) {
        uint8_t& state = work[kWorkshopT1Off + static_cast<size_t>(i) * 4u + 2u];
        if (state == 2u) {
            state = 1u;
            sum.workshop_unlocked++;
        }
    }
    const uint32_t c2 = std::min(rd_be32(work.data() + kWorkshopC2Off), kWorkshopT2Max);
    for (uint32_t i = 0; i < c2; ++i) {
        uint8_t& state = work[kWorkshopT2Off + static_cast<size_t>(i) * 4u + 2u];
        if (state == 2u) {
            state = 1u;
            sum.workshop_unlocked++;
        }
    }

    /* 5. If player's mounted param/ directory is available, pre-own all 338 Shop parts +
     * 5 playable Overed Weapons and mark all playable Story & Order missions cleared. */
    if (!param_dir.empty()) {
        const fs::path pdir = u8_path(param_dir);
        std::vector<std::pair<uint8_t, uint16_t>> want_parts;
        if (load_shop_lineup(pdir, want_parts)) {
            sum.used_param_dir = true;
            load_overed_weapons_optional(pdir, want_parts);
            std::sort(want_parts.begin(), want_parts.end());
            want_parts.erase(std::unique(want_parts.begin(), want_parts.end()), want_parts.end());

            struct GarageEntry {
                uint8_t  cat = 0;
                uint8_t  flags = 0;
                uint16_t pid = 0;
                uint32_t u4 = 0;
                uint64_t uid = 0;
            };
            const uint32_t gcnt = rd_be32(work.data() + kGarageCountOff);
            const uint32_t gcap = rd_be32(work.data() + kGarageCapOff);
            const uint32_t limit = std::min(gcap > 0u ? gcap : kGarageMaxArray, kGarageMaxArray);

            std::vector<GarageEntry> existing;
            existing.reserve(limit);
            std::map<std::pair<uint8_t, uint16_t>, size_t> untuned;
            for (uint32_t i = 0; i < gcnt; ++i) {
                const uint8_t* p = work.data() + kGarageEntriesOff + static_cast<size_t>(i) * kGarageStride;
                GarageEntry ge{ p[0], p[1], rd_be16(p + 2), rd_be32(p + 4), rd_be64(p + 8) };
                if (ge.uid == 0u) untuned[{ ge.cat, ge.pid }] = existing.size();
                existing.push_back(ge);
            }
            for (const auto& kv : want_parts) {
                auto it = untuned.find(kv);
                if (it != untuned.end()) {
                    if (!(existing[it->second].flags & kGarageFlagOwned)) {
                        existing[it->second].flags |= kGarageFlagOwnedSeen;
                        sum.parts_added++;
                    }
                } else if (existing.size() < limit) {
                    untuned[kv] = existing.size();
                    existing.push_back(GarageEntry{ kv.first, kGarageFlagOwnedSeen, kv.second, 0u, 0u });
                    sum.parts_added++;
                }
            }
            std::sort(existing.begin(), existing.end(), [](const GarageEntry& a, const GarageEntry& b) {
                if (a.cat != b.cat) return a.cat < b.cat;
                if (a.pid != b.pid) return a.pid < b.pid;
                return a.uid < b.uid;
            });
            wr_be32(work.data() + kGarageCountOff, static_cast<uint32_t>(existing.size()));
            wr_be32(work.data() + kGarageCountOff + 4u, 0u);
            for (size_t i = 0; i < existing.size(); ++i) {
                uint8_t* p = work.data() + kGarageEntriesOff + i * kGarageStride;
                p[0] = existing[i].cat;
                p[1] = existing[i].flags;
                wr_be16(p + 2, existing[i].pid);
                wr_be32(p + 4, existing[i].u4);
                wr_be64(p + 8, existing[i].uid);
            }
            const size_t tail_off = kGarageEntriesOff + existing.size() * kGarageStride;
            const size_t tail_end = kGarageEntriesOff + static_cast<size_t>(kGarageMaxArray) * kGarageStride;
            if (tail_end > tail_off) std::memset(work.data() + tail_off, 0, tail_end - tail_off);
            sum.parts_total = static_cast<int>(existing.size());
        }

        std::vector<uint16_t> want_missions;
        if (load_playable_missions(pdir, want_missions)) {
            std::map<uint16_t, size_t> existing_m;
            std::vector<size_t> empty_slots;
            for (size_t i = 0; i < kMissionSlots; ++i) {
                const uint16_t mid = rd_be16(work.data() + kMissionOff + i * kMissionStride);
                if (mid == kMissionEmptyId) empty_slots.push_back(i);
                else existing_m[mid] = i;
            }
            size_t empty_cursor = 0;
            for (uint16_t mid : want_missions) {
                auto it = existing_m.find(mid);
                if (it != existing_m.end()) {
                    uint8_t* p = work.data() + kMissionOff + it->second * kMissionStride;
                    if (p[0x10] == 0u && p[0x0F] != 2u) {
                        if (p[0x02] == kMissionRankUnclear) p[0x02] = kMissionRankCleared;
                        p[0x0F] = 0x02u;
                        p[0x10] = 0x01u;
                        sum.missions_cleared++;
                    }
                } else if (empty_cursor < empty_slots.size()) {
                    const size_t slot = empty_slots[empty_cursor++];
                    uint8_t* p = work.data() + kMissionOff + slot * kMissionStride;
                    std::memset(p, 0, kMissionStride);
                    wr_be16(p, mid);
                    p[0x02] = kMissionRankCleared;
                    p[0x0F] = 0x02u;
                    p[0x10] = 0x01u;
                    existing_m[mid] = slot;
                    sum.missions_cleared++;
                }
            }
        }
    }

    write_packed_now_timestamp(work.data() + kTimestampOff);

    if (std::string post_err = verify_gprog_bytes(work); !post_err.empty()) {
        if (err) *err = "Post-edit verification failed: " + post_err;
        return false;
    }

    buf = std::move(work);
    if (out_summary) *out_summary = sum;
    return true;
}

bool profile_create_pvp_ready(LauncherConfig& cfg,
                              const std::string& src_profile_id,
                              const std::string& dst_name,
                              const std::string& param_dir_override,
                              PvpUnlockSummary* out_summary,
                              std::string* err)
{
    const std::string prev_active = cfg.active_profile;
    std::string clone_err;
    if (!profile_clone(cfg, src_profile_id, dst_name, &clone_err)) {
        if (err) *err = clone_err.empty() ? "Failed to clone source profile" : clone_err;
        return false;
    }

    auto rollback = [&](const std::string& msg) -> bool {
        std::string del_err;
        profile_delete(cfg, dst_name, &del_err);
        cfg.active_profile = prev_active;
        profiles_refresh(cfg);
        if (err) *err = msg;
        return false;
    };

    const fs::path dst_dir = u8_path(cfg.profiles_root) / u8_path(dst_name);
    const fs::path gprog = find_gprog_in_profile(dst_dir);
    if (gprog.empty()) {
        return rollback("Source profile has no GPROG.DAT yet (boot the game once first to create a save)");
    }

    std::vector<uint8_t> raw;
    if (!read_regular_file_nosymlink(gprog, raw)) {
        return rollback("Could not read cloned GPROG.DAT");
    }

    const std::string slot_folder = gprog.parent_path().filename().string();
    const overed::SkuDescriptor* slot_sku = overed::find_sku_by_serial(slot_folder.c_str());
    const bool is_acvd_save =
        (slot_sku && slot_sku->title_id == OVERED_TITLE_ACVD) ||
        (raw.size() == kAcvdGprogSize);
    const std::string pdir = !param_dir_override.empty()
                                 ? param_dir_override
                                 : discover_acv_param_dir(cfg.gamedata_root, is_acvd_save);
    std::string edit_err;
    if (!apply_pvp_ready_to_gprog(raw, pdir, out_summary, &edit_err)) {
        return rollback(edit_err.empty() ? "Failed applying PvP-Ready unlocks" : edit_err);
    }

    std::string wr_err;
    if (!write_bytes_atomic(gprog, raw, &wr_err)) {
        return rollback(wr_err.empty() ? "Failed saving updated GPROG.DAT" : wr_err);
    }

    /* Strip any inherited World Mode binding so a PvP-unlocked clone is strictly Independent. */
    {
        std::error_code rm_ec;
        fs::remove(dst_dir / "world_synced.marker", rm_ec);
    }

    cfg.active_profile = dst_name;
    profiles_refresh(cfg);
    return true;
}

} // namespace acv
