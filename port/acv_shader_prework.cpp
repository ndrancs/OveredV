#include "acv_shader_prework.h"
#include "overed_title.h"

#include "acv_flver_loader.h"

#ifndef ACV_SHADER_PREWORK_UNIT_TEST
#include "rsx_shader_precompile.h"
#endif

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>

#ifndef ACV_SHADER_PREWORK_UNIT_TEST
extern "C" const char* rsx_d3d12_shader_cache_path(void);
extern "C" void        rsx_d3d12_pso_index_game(const char* game);
#endif

namespace acv {
namespace {

#ifndef ACV_SHADER_PREWORK_UNIT_TEST
#include "acv_pso_index_embedded.inc"
#endif

#ifndef ACV_SHADER_PREWORK_UNIT_TEST
/* Measured from recorded ACV (BLUS30516 v01.03) and ACVD (BLUS31194 v01.01) draw traffic:
 *  - ACV:  CSM shadow map on unit 7, env cubemap on unit 9, depth-as-color on postFX units 0..3,11,13
 *  - ACVD: env cubemap on unit 8 (and 0), shadow map on unit 12, depth-as-color on units 0..2,4,6 */
constexpr const char* kUnitsAcv  = "7=shadow,9=cube";
constexpr const char* kAltsAcv   = "0=d2c,1=d2c,2=d2c,3=d2c,11=d2c,13=d2c,7=cube,0=cube";
constexpr const char* kUnitsAcvd = "8=cube,12=shadow";
constexpr const char* kAltsAcvd  = "0=d2c,1=d2c,2=d2c,4=d2c,6=d2c,0=cube";

std::atomic<int>  s_state{0}; // 0=idle, 1=reading archives, 2=compiling shaders
std::atomic<bool> s_skip{false};
#endif

inline uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline uint32_t read_le32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0])         |
           (static_cast<uint32_t>(p[1]) << 8)  |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint8_t bitrev8(uint8_t x)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        if (x & (1u << i)) r |= static_cast<uint8_t>(1u << (7 - i));
    }
    return r;
}

std::string to_lower_str(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

#ifndef ACV_SHADER_PREWORK_UNIT_TEST
bool ends_with_ci(const std::string& s, const char* suffix)
{
    const size_t sl = std::strlen(suffix);
    if (s.size() < sl) return false;
    for (size_t i = 0; i < sl; ++i) {
        const unsigned char a = static_cast<unsigned char>(s[s.size() - sl + i]);
        const unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}
#endif

bool is_flat_2d_archive_name(const std::string& name)
{
    const std::string low = to_lower_str(name);
    return low.find("boot_shader") != std::string::npos ||
           low.find("debug_shader") != std::string::npos ||
           low.find("filter_shader") != std::string::npos ||
           low.find("font.") != std::string::npos;
}

bool valid_cg_binary_program(const uint8_t* p, size_t avail, size_t* out_total)
{
    if (!p || avail < 32) return false;
    const uint32_t profile = read_be32(p);
    const uint32_t rev     = read_be32(p + 4);
    if ((profile != 0x1B5Bu && profile != 0x1B5Cu) || rev != 6u) return false;
    const uint32_t total  = read_be32(p + 8);
    const uint32_t params = read_be32(p + 16);
    const uint32_t prog   = read_be32(p + 20);
    const uint32_t usz    = read_be32(p + 24);
    const uint32_t uoff   = read_be32(p + 28);
    if (total < 32u || total > avail || params > total ||
        static_cast<uint64_t>(prog) + 24ull > total ||
        uoff > total || usz == 0u || usz > total - uoff || (usz % 16u) != 0u) {
        return false;
    }
    if (out_total) *out_total = total;
    return true;
}

#ifndef ACV_SHADER_PREWORK_UNIT_TEST

std::filesystem::path u8_to_path(const std::string& s)
{
    if (s.empty()) return {};
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::filesystem::path(s);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return std::filesystem::path(w);
#else
    return std::filesystem::path(s);
#endif
}

std::string filename_u8(const std::filesystem::path& p)
{
#ifdef _WIN32
    const std::wstring w = p.filename().native();
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
#else
    return p.filename().string();
#endif
}

std::string normalize_lf_bytes(const std::vector<uint8_t>& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (uint8_t b : raw) {
        if (b != '\r') out.push_back(static_cast<char>(b));
    }
    return out;
}

bool read_binary_file(const std::filesystem::path& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0 || sz > static_cast<std::streamoff>(128ll * 1024ll * 1024ll)) return false;
    out.resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

std::filesystem::path exe_dir()
{
#ifdef _WIN32
    wchar_t buf[4096];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return (n && n < std::size(buf)) ? std::filesystem::path(buf).parent_path() : std::filesystem::path();
#else
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : p.parent_path();
#endif
}

template <size_t N>
std::string join_chunks(const char* const (&chunks)[N])
{
    size_t total = 0;
    for (size_t i = 0; i < N; ++i) total += std::strlen(chunks[i]);
    std::string out;
    out.reserve(total);
    for (size_t i = 0; i < N; ++i) out.append(chunks[i]);
    return out;
}

std::string load_pipeline_index(bool is_acvd, std::string* out_source_name)
{
    const char* tag = shader_prework_game_tag(is_acvd);
    if (out_source_name) *out_source_name = std::string(tag) + ".tsv";

    const char* env_idx = std::getenv("OVEREDV_PSO_INDEX");
    if (env_idx && std::strcmp(env_idx, "0") == 0) return {};
    if (env_idx && *env_idx) {
        if (out_source_name) *out_source_name = env_idx;
        std::vector<uint8_t> raw;
        if (read_binary_file(u8_to_path(env_idx), raw)) {
            return normalize_lf_bytes(raw);
        }
        return {};
    }

    const std::string fname = std::string(tag) + ".tsv";
    std::error_code ec;
    std::filesystem::path dir = exe_dir();
    if (!dir.empty()) {
        const std::filesystem::path rel_setup = dir / "setup" / "port" / "data" / "pso_index" / fname;
        std::vector<uint8_t> raw;
        if (std::filesystem::is_regular_file(rel_setup, ec) && read_binary_file(rel_setup, raw)) {
            return normalize_lf_bytes(raw);
        }
        std::filesystem::path walk = dir;
        for (int up = 0; up <= 3 && !walk.empty(); ++up) {
            const std::filesystem::path cand = walk / "port" / "data" / "pso_index" / fname;
            if (std::filesystem::is_regular_file(cand, ec) && read_binary_file(cand, raw)) {
                return normalize_lf_bytes(raw);
            }
            if (walk == walk.parent_path()) break;
            walk = walk.parent_path();
        }
    }

    if (out_source_name) *out_source_name = std::string(tag) + ".tsv (embedded)";
    return is_acvd ? join_chunks(kEmbeddedPsoIndexAcvd_chunks)
                   : join_chunks(kEmbeddedPsoIndexAcv_chunks);
}

void append_file_stamp(std::string& stamp, const char* label, const std::filesystem::path& p)
{
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) {
        stamp += std::string(label) + " none\n";
        return;
    }
    const auto wt = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
    char line[512];
    std::snprintf(line, sizeof(line), "%s %llu %lld\n",
                  label, static_cast<unsigned long long>(sz), static_cast<long long>(wt));
    stamp += line;
}

struct ArchiveInput {
    std::string           label;
    std::filesystem::path path;
    bool                  raw_cg_file = false;
    bool                  is_2d       = false;
};

std::vector<ArchiveInput> collect_shader_inputs(const ShaderPreworkParams& params, std::string& out_stamp)
{
    std::vector<ArchiveInput> list;
    std::error_code ec;
    const std::filesystem::path usrdir = u8_to_path(params.vfs_root) / "PS3_GAME" / "USRDIR";

    auto add_dir_bnds = [&](const std::filesystem::path& d, const char* prefix) {
        if (!std::filesystem::is_directory(d, ec)) return;
        std::vector<std::filesystem::path> files;
        for (const auto& e : std::filesystem::directory_iterator(d, ec)) {
            if (!e.is_regular_file(ec)) continue;
            const std::string fn = filename_u8(e.path());
            if (ends_with_ci(fn, ".bnd") || ends_with_ci(fn, ".dcx") ||
                ends_with_ci(fn, ".vpo") || ends_with_ci(fn, ".fpo")) {
                files.push_back(e.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& p : files) {
            const std::string fn = filename_u8(p);
            ArchiveInput in;
            in.label       = std::string(prefix) + fn;
            in.path        = p;
            in.raw_cg_file = ends_with_ci(fn, ".vpo") || ends_with_ci(fn, ".fpo");
            in.is_2d       = is_flat_2d_archive_name(fn);
            list.push_back(std::move(in));
        }
    };

    add_dir_bnds(usrdir / "shader", "shader/");
    add_dir_bnds(usrdir / "shader" / "font", "shader/font/");
    add_dir_bnds(usrdir / "sfx" / "shader", "sfx/shader/");

    if (!params.hdd0_root.empty()) {
        const auto& sku = overed::active_sku_for_title(
            params.is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
        const char* tid = sku.serial;
        const std::filesystem::path patch_bnd =
            u8_to_path(params.hdd0_root) / "game" / tid / "USRDIR" / "bind" / "patch.bnd";
        if (std::filesystem::is_regular_file(patch_bnd, ec)) {
            ArchiveInput in;
            in.label       = std::string(tid) + "/patch.bnd";
            in.path        = patch_bnd;
            in.raw_cg_file = false;
            in.is_2d       = false;
            list.push_back(std::move(in));
        }
    }

    out_stamp = std::string("overedv_prework 1 ") + shader_prework_game_tag(params.is_acvd) + "\n";
#ifdef _WIN32
    if (const auto* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr))) {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        char line[96];
        std::snprintf(line, sizeof(line), "exe %08lX %08lX\n",
                      static_cast<unsigned long>(nt->FileHeader.TimeDateStamp),
                      static_cast<unsigned long>(nt->OptionalHeader.SizeOfImage));
        out_stamp += line;
    }
#else
    append_file_stamp(out_stamp, "exe", "/proc/self/exe");
#endif
    out_stamp += std::string("kinds ") + (params.is_acvd ? kUnitsAcvd : kUnitsAcv) + " " +
                 (params.is_acvd ? kAltsAcvd : kAltsAcv) + "\n";
    for (const auto& in : list) {
        append_file_stamp(out_stamp, in.label.c_str(), in.path);
    }
    if (params.eboot_path.empty()) out_stamp += "eboot none\n";
    else append_file_stamp(out_stamp, "eboot", u8_to_path(params.eboot_path));
    return list;
}

#endif // !ACV_SHADER_PREWORK_UNIT_TEST

} // namespace

const char* shader_prework_game_tag(bool is_acvd)
{
    const auto& sku = overed::sku_descriptor(
        is_acvd ? overed::SkuId::AcvdUs_BLUS31194 : overed::SkuId::AcvUs_BLUS30516);
    return sku.pso_game_tag;
}

bool unwrap_fromsoft_cg_shader(const uint8_t* data, size_t len,
                               const uint8_t** out_cg, size_t* out_len)
{
    if (out_cg)  *out_cg  = nullptr;
    if (out_len) *out_len = 0;
    if (!data || len < 32) return false;

    size_t total = 0;
    if (valid_cg_binary_program(data, len, &total)) {
        if (out_cg)  *out_cg  = data;
        if (out_len) *out_len = len;
        return true;
    }
    /* FromSoftware Dantelion2 .vpo (0xFF0F0011) / .fpo (0xFF0F0F11) header:
     * word 1 (big-endian) holds the wrapper header byte length preceding CgBinaryProgram. */
    const uint32_t magic = read_be32(data);
    if (magic == 0xFF0F0011u || magic == 0xFF0F0F11u) {
        const uint32_t hdr = read_be32(data + 4);
        if (hdr >= 8u && hdr < len && valid_cg_binary_program(data + hdr, len - hdr, &total)) {
            if (out_cg)  *out_cg  = data + hdr;
            if (out_len) *out_len = len - hdr;
            return true;
        }
    }
    return false;
}

int extract_shaders_from_bnd3(const uint8_t* data, size_t len,
                              const std::string& archive_label, bool default_2d,
                              std::vector<ExtractedCgShader>* out, int depth)
{
    if (!data || len < 0x20 || !out || depth > 3) return 0;

    std::vector<uint8_t> dcx_buf;
    if (len >= 4 && std::memcmp(data, "DCX\0", 4) == 0) {
        if (!decompress_dcx(data, len, &dcx_buf) || dcx_buf.size() < 0x20) return 0;
        data = dcx_buf.data();
        len  = dcx_buf.size();
    }
    if (std::memcmp(data, "BND3", 4) != 0) return 0;

    const bool raw_be = data[0x0D] != 0;
    const bool bit_be = data[0x0E] != 0;
    const uint8_t fmt = bit_be ? data[0x0C] : bitrev8(data[0x0C]);
    const bool be     = raw_be || ((fmt & 0x01u) != 0u);
    auto u32 = [&](size_t off) -> uint32_t {
        return be ? read_be32(data + off) : read_le32(data + off);
    };

    const uint32_t count = u32(0x10);
    if (count > 32768u) return 0;

    size_t pos = 0x20;
    int added = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (pos + 12u > len) break;
        const uint8_t ef_raw = data[pos];
        const uint8_t ef     = bit_be ? ef_raw : bitrev8(ef_raw);
        const uint32_t csz   = u32(pos + 4u);
        const uint32_t doff  = u32(pos + 8u);
        pos += 12u;
        if (fmt & 0x02u) {
            if (pos + 4u > len) break;
            pos += 4u;
        }
        uint32_t noff = 0;
        if (fmt & 0x0Cu) {
            if (pos + 4u > len) break;
            noff = u32(pos);
            pos += 4u;
        }
        if (fmt & 0x20u) {
            if (pos + 4u > len) break;
            pos += 4u;
        }
        if (doff > len || csz == 0u || csz > len - doff) continue;

        std::string ename;
        if (noff > 0u && noff < len) {
            const size_t max_n = std::min<size_t>(len - noff, 512u);
            const void* nul = std::memchr(data + noff, 0, max_n);
            const size_t nlen = nul ? static_cast<size_t>(static_cast<const uint8_t*>(nul) - (data + noff)) : max_n;
            ename.assign(reinterpret_cast<const char*>(data + noff), nlen);
        }

        const uint8_t* payload = data + doff;
        size_t payload_len = csz;
        std::vector<uint8_t> inflated;
        const bool looks_zlib = payload_len >= 2u && payload[0] == 0x78u &&
                                (payload[1] == 0x01u || payload[1] == 0x5Eu ||
                                 payload[1] == 0x9Cu || payload[1] == 0xDAu);
        if (((ef & 0x01u) != 0u || looks_zlib) && inflate_zlib(payload, payload_len, &inflated, 32u * 1024u * 1024u)) {
            payload     = inflated.data();
            payload_len = inflated.size();
        } else if (payload_len >= 4u && std::memcmp(payload, "DCX\0", 4) == 0 &&
                   decompress_dcx(payload, payload_len, &inflated)) {
            payload     = inflated.data();
            payload_len = inflated.size();
        }

        if (payload_len >= 0x20u && std::memcmp(payload, "BND3", 4) == 0) {
            const bool sub_2d = default_2d || is_flat_2d_archive_name(ename);
            const std::string sub_lbl = ename.empty() ? (archive_label + "#" + std::to_string(i))
                                                      : (archive_label + ":" + ename);
            added += extract_shaders_from_bnd3(payload, payload_len, sub_lbl, sub_2d, out, depth + 1);
            continue;
        }

        const uint8_t* cg_ptr = nullptr;
        size_t cg_len = 0;
        if (unwrap_fromsoft_cg_shader(payload, payload_len, &cg_ptr, &cg_len)) {
            ExtractedCgShader item;
            item.label = archive_label + "#" + std::to_string(i);
            if (!ename.empty()) item.label += "(" + ename + ")";
            item.cg_bytes.assign(cg_ptr, cg_ptr + cg_len);
            item.is_2d = default_2d || is_flat_2d_archive_name(ename);
            out->push_back(std::move(item));
            ++added;
        }
    }
    return added;
}

int extract_shaders_from_elf(const uint8_t* data, size_t len,
                             std::vector<ExtractedCgShader>* out)
{
    if (!data || len < 32 || !out) return 0;
    int added = 0;
    for (size_t o = 0; o + 32u <= len; o += 4u) {
        size_t total = 0;
        if (!valid_cg_binary_program(data + o, len - o, &total)) continue;
        char lbl[64];
        std::snprintf(lbl, sizeof(lbl), "EBOOT@%08zx", o);
        ExtractedCgShader item;
        item.label = lbl;
        item.cg_bytes.assign(data + o, data + o + total);
        item.is_2d = true;
        out->push_back(std::move(item));
        ++added;
        o += (total - 4u) & ~size_t(3u);
    }
    return added;
}

#ifndef ACV_SHADER_PREWORK_UNIT_TEST

bool shader_prework_needed(const ShaderPreworkParams& params)
{
    if (const char* env_off = std::getenv("OVEREDV_PRECOMPILE")) {
        if (std::strcmp(env_off, "0") == 0) return false;
        if (std::strcmp(env_off, "force") == 0) return true;
    }
    if (params.force) return true;
    const char* cache = rsx_d3d12_shader_cache_path();
    if (!cache || !cache[0] || params.vfs_root.empty()) return false;

    std::string stamp;
    const auto inputs = collect_shader_inputs(params, stamp);
    if (inputs.empty()) return false;
    const std::filesystem::path cache_dir = u8_to_path(cache);
    append_file_stamp(stamp, "fp_variants", cache_dir / "fp_variants.txt");

    const std::filesystem::path stamp_path = cache_dir / "precompile.stamp";
    std::vector<uint8_t> old_stamp;
    const bool stamp_ok = read_binary_file(stamp_path, old_stamp) &&
                          old_stamp.size() == stamp.size() &&
                          std::memcmp(old_stamp.data(), stamp.data(), stamp.size()) == 0;
    if (!stamp_ok) return true;

    std::string idx_name;
    const std::string index = load_pipeline_index(params.is_acvd, &idx_name);
    if (!index.empty() && !rsx_shader_precompile_index_built(index.data(), index.size())) {
        return true;
    }
    return false;
}

ShaderPreworkSummary shader_prework_run(const ShaderPreworkParams& params,
                                        void (*poll_cb)(void))
{
    ShaderPreworkSummary sum{};
    const char* tag = shader_prework_game_tag(params.is_acvd);
    rsx_d3d12_pso_index_game(tag);

    bool force = params.force;
    if (const char* env_pc = std::getenv("OVEREDV_PRECOMPILE")) {
        if (std::strcmp(env_pc, "0") == 0) {
            sum.result = ShaderPreworkResult::Off;
            return sum;
        }
        if (std::strcmp(env_pc, "force") == 0) force = true;
    }

    const char* cache = rsx_d3d12_shader_cache_path();
    if (!cache || !cache[0] || params.vfs_root.empty()) {
        sum.result = ShaderPreworkResult::Off;
        return sum;
    }

    s_skip.store(false, std::memory_order_release);
    s_state.store(1, std::memory_order_release);
    rsx_shader_precompile_reset();
    struct ResetGuard {
        ~ResetGuard() {
            rsx_shader_precompile_reset();
            s_state.store(0, std::memory_order_release);
        }
    } guard;

    std::string stamp;
    const auto inputs = collect_shader_inputs(params, stamp);
    if (inputs.empty()) {
        sum.result = ShaderPreworkResult::NoArchives;
        return sum;
    }
    const std::filesystem::path cache_dir = u8_to_path(cache);
    append_file_stamp(stamp, "fp_variants", cache_dir / "fp_variants.txt");
    const std::filesystem::path stamp_path = cache_dir / "precompile.stamp";

    std::string idx_name;
    std::string index = load_pipeline_index(params.is_acvd, &idx_name);
    if (!force && !index.empty() && rsx_shader_precompile_index_built(index.data(), index.size())) {
        index.clear();
    }

    std::vector<uint8_t> old_stamp;
    const bool up_to_date = !force && read_binary_file(stamp_path, old_stamp) &&
                            old_stamp.size() == stamp.size() &&
                            std::memcmp(old_stamp.data(), stamp.data(), stamp.size()) == 0;
    const int rows = index.empty() ? 0 : rsx_shader_precompile_index(index.data(), index.size(), up_to_date ? 1 : 0);
    if (up_to_date && rows <= 0) {
        sum.result = ShaderPreworkResult::UpToDate;
        return sum;
    }

    if (!rsx_shader_precompile_kinds(params.is_acvd ? kUnitsAcvd : kUnitsAcv,
                                     params.is_acvd ? kAltsAcvd  : kAltsAcv)) {
        sum.result = ShaderPreworkResult::Failed;
        return sum;
    }

    if (poll_cb) poll_cb();

    std::vector<ExtractedCgShader> extracted;
    extracted.reserve(1600);
    for (const auto& in : inputs) {
        if (s_skip.load(std::memory_order_acquire)) break;
        std::vector<uint8_t> raw;
        if (!read_binary_file(in.path, raw)) continue;
        if (in.raw_cg_file) {
            const uint8_t* cg = nullptr;
            size_t cg_len = 0;
            if (unwrap_fromsoft_cg_shader(raw.data(), raw.size(), &cg, &cg_len)) {
                ExtractedCgShader item;
                item.label = in.label;
                item.cg_bytes.assign(cg, cg + cg_len);
                item.is_2d = in.is_2d;
                extracted.push_back(std::move(item));
            }
        } else {
            extract_shaders_from_bnd3(raw.data(), raw.size(), in.label, in.is_2d, &extracted);
        }
    }
    if (!s_skip.load(std::memory_order_acquire) && !params.eboot_path.empty()) {
        std::vector<uint8_t> elf_raw;
        if (read_binary_file(u8_to_path(params.eboot_path), elf_raw)) {
            extract_shaders_from_elf(elf_raw.data(), elf_raw.size(), &extracted);
        }
    }

    for (const auto& item : extracted) {
        rsx_shader_precompile_add_flags(item.label.c_str(),
                                        item.cg_bytes.data(),
                                        item.cg_bytes.size(),
                                        item.is_2d ? RSX_PRECOMPILE_2D : 0u);
    }
    sum.programs = static_cast<unsigned>(extracted.size());
    extracted.clear();
    extracted.shrink_to_fit();

    const unsigned hw = std::thread::hardware_concurrency();
    const int threads = (hw > 2u) ? static_cast<int>(hw - 1u) : 1;
    if (s_skip.load(std::memory_order_acquire) || rsx_shader_precompile_start(threads) != 0) {
        sum.result = s_skip.load(std::memory_order_acquire)
                         ? ShaderPreworkResult::Skipped
                         : ShaderPreworkResult::Failed;
        return sum;
    }

    s_state.store(2, std::memory_order_release);
    rsx_shader_precompile_stats st{};
    for (rsx_shader_precompile_get(&st); st.running; rsx_shader_precompile_get(&st)) {
        if (poll_cb) poll_cb();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    rsx_shader_precompile_wait();
    rsx_shader_precompile_get(&st);

    sum.shaders     = st.shaders;
    sum.built       = st.built;
    sum.cached      = st.cached;
    sum.failed      = st.failed;
    sum.index_rows  = st.index_rows;
    sum.index_found = st.index_found;
    sum.threads     = st.threads;
    sum.seconds     = st.seconds;

    std::printf("[OveredV-Shaders] %s: %u programs, %u HLSL variants -> %u compiled, %u cached, %u failed "
                "(index %u/%u matched) in %.2f s on %d threads%s\n",
                tag, sum.programs, sum.shaders, sum.built, sum.cached, sum.failed,
                sum.index_found, sum.index_rows, sum.seconds, sum.threads,
                st.cancelled ? " [skipped early]" : "");
    std::fflush(stdout);

    if (!up_to_date && !st.cancelled && st.failed == 0u) {
        std::ofstream f(stamp_path, std::ios::binary | std::ios::trunc);
        if (f) {
            f.write(stamp.data(), static_cast<std::streamsize>(stamp.size()));
        }
    }

    sum.result = st.cancelled ? ShaderPreworkResult::Skipped
               : (st.failed   ? ShaderPreworkResult::Failed
               : (up_to_date  ? ShaderPreworkResult::UpToDate
                              : ShaderPreworkResult::Done));
    return sum;
}

bool shader_prework_status(float* out_fraction, char* out_text, int text_cap,
                           unsigned* out_done, unsigned* out_total)
{
    const int st_code = s_state.load(std::memory_order_acquire);
    if (st_code != 1 && st_code != 2) return false;
    if (st_code == 1) {
        if (out_fraction) *out_fraction = 0.02f;
        if (out_done)     *out_done     = 0u;
        if (out_total)    *out_total    = 0u;
        if (out_text && text_cap > 0) {
            std::snprintf(out_text, static_cast<size_t>(text_cap),
                          "Scanning shader archives...");
        }
        return true;
    }
    rsx_shader_precompile_stats s{};
    rsx_shader_precompile_get(&s);
    const float frac = std::clamp(rsx_shader_precompile_fraction(), 0.0f, 1.0f);
    if (out_fraction) *out_fraction = frac;
    if (out_done)     *out_done     = s.shaders_done;
    if (out_total)    *out_total    = s.shaders;
    if (out_text && text_cap > 0) {
        if (s.programs_done < s.programs) {
            std::snprintf(out_text, static_cast<size_t>(text_cap),
                          "Decompiling shaders (%u / %u programs)  |  %u compiled",
                          s.programs_done, s.programs, s.built);
        } else {
            std::snprintf(out_text, static_cast<size_t>(text_cap),
                          "Compiling shaders: %u / %u  (%u new, %u cached, %d threads)",
                          s.shaders_done, s.shaders, s.built, s.cached, s.threads);
        }
    }
    return true;
}

void shader_prework_skip()
{
    s_skip.store(true, std::memory_order_release);
    rsx_shader_precompile_cancel();
}

#else // ACV_SHADER_PREWORK_UNIT_TEST

bool shader_prework_needed(const ShaderPreworkParams&) { return false; }
ShaderPreworkSummary shader_prework_run(const ShaderPreworkParams&, void (*)(void)) { return {}; }
bool shader_prework_status(float*, char*, int, unsigned*, unsigned*) { return false; }
void shader_prework_skip() {}

#endif // ACV_SHADER_PREWORK_UNIT_TEST

} // namespace acv
