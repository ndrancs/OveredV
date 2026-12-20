#include "acv_emblem_tex.h"
#include "acv_ac_loadout.h"
#include "acv_flver_loader.h"
#include "acv_save_pvp.h"
#include "overed_title.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

#ifndef ACV_EMBLEM_TEX_NO_STBI
extern "C" {
unsigned char* stbi_load_from_memory(const unsigned char* buffer, int len,
                                     int* x, int* y, int* channels_in_file, int desired_channels);
void stbi_image_free(void* retval_from_stbi_load);
}
#endif

namespace fs = std::filesystem;

namespace acv {
namespace {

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

inline uint16_t rd_le16(const uint8_t* p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

inline uint32_t rd_le32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void rgb565_to_rgb8(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b)
{
    const uint8_t r5 = static_cast<uint8_t>((c >> 11) & 0x1Fu);
    const uint8_t g6 = static_cast<uint8_t>((c >> 5) & 0x3Fu);
    const uint8_t b5 = static_cast<uint8_t>(c & 0x1Fu);
    r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
}

void decode_dxt1_block(const uint8_t* blk, uint8_t* dst, unsigned stride_bytes,
                       unsigned max_x, unsigned max_y)
{
    const uint16_t c0 = rd_le16(blk + 0);
    const uint16_t c1 = rd_le16(blk + 2);
    uint8_t rgb[4][4];
    rgb565_to_rgb8(c0, rgb[0][0], rgb[0][1], rgb[0][2]); rgb[0][3] = 255u;
    rgb565_to_rgb8(c1, rgb[1][0], rgb[1][1], rgb[1][2]); rgb[1][3] = 255u;
    if (c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            rgb[2][ch] = static_cast<uint8_t>((2 * rgb[0][ch] + rgb[1][ch] + 1) / 3);
            rgb[3][ch] = static_cast<uint8_t>((rgb[0][ch] + 2 * rgb[1][ch] + 1) / 3);
        }
        rgb[2][3] = 255u;
        rgb[3][3] = 255u;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            rgb[2][ch] = static_cast<uint8_t>((rgb[0][ch] + rgb[1][ch]) / 2);
            rgb[3][ch] = 0u;
        }
        rgb[2][3] = 255u;
        rgb[3][3] = 0u;
    }
    const uint32_t cbits = rd_le32(blk + 4);
    for (unsigned py = 0; py < 4u && py < max_y; ++py) {
        uint8_t* row = dst + static_cast<size_t>(py) * stride_bytes;
        for (unsigned px = 0; px < 4u && px < max_x; ++px) {
            const unsigned pi = py * 4u + px;
            const unsigned ci = (cbits >> (2u * pi)) & 3u;
            row[px * 4u + 0u] = rgb[ci][0];
            row[px * 4u + 1u] = rgb[ci][1];
            row[px * 4u + 2u] = rgb[ci][2];
            row[px * 4u + 3u] = rgb[ci][3];
        }
    }
}

void decode_dxt5_block(const uint8_t* blk, uint8_t* dst, unsigned stride_bytes,
                       unsigned max_x, unsigned max_y)
{
    /* 8-byte interpolated alpha block */
    uint8_t a[8];
    a[0] = blk[0];
    a[1] = blk[1];
    if (a[0] > a[1]) {
        for (int i = 0; i < 6; ++i) {
            a[2 + i] = static_cast<uint8_t>(((6 - i) * a[0] + (1 + i) * a[1] + 3) / 7);
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            a[2 + i] = static_cast<uint8_t>(((4 - i) * a[0] + (1 + i) * a[1] + 2) / 5);
        }
        a[6] = 0u;
        a[7] = 255u;
    }
    uint64_t abits = 0;
    for (int i = 0; i < 6; ++i) {
        abits |= (static_cast<uint64_t>(blk[2 + i]) << (8 * i));
    }

    /* 8-byte RGB565 color block */
    const uint16_t c0 = rd_le16(blk + 8);
    const uint16_t c1 = rd_le16(blk + 10);
    uint8_t rgb[4][3];
    rgb565_to_rgb8(c0, rgb[0][0], rgb[0][1], rgb[0][2]);
    rgb565_to_rgb8(c1, rgb[1][0], rgb[1][1], rgb[1][2]);
    /* BC3 (DXT5) color block ALWAYS uses 4-color interpolation regardless of c0 <= c1
     * (unlike BC1/DXT1, which reserves c0 <= c1 for 1-bit punch-through alpha). */
    for (int ch = 0; ch < 3; ++ch) {
        rgb[2][ch] = static_cast<uint8_t>((2 * rgb[0][ch] + rgb[1][ch] + 1) / 3);
        rgb[3][ch] = static_cast<uint8_t>((rgb[0][ch] + 2 * rgb[1][ch] + 1) / 3);
    }
    const uint32_t cbits = rd_le32(blk + 12);

    for (unsigned py = 0; py < 4u && py < max_y; ++py) {
        uint8_t* row = dst + static_cast<size_t>(py) * stride_bytes;
        for (unsigned px = 0; px < 4u && px < max_x; ++px) {
            const unsigned pi = py * 4u + px;
            const unsigned ci = (cbits >> (2u * pi)) & 3u;
            const unsigned ai = static_cast<unsigned>((abits >> (3u * pi)) & 7u);
            row[px * 4u + 0u] = rgb[ci][0];
            row[px * 4u + 1u] = rgb[ci][1];
            row[px * 4u + 2u] = rgb[ci][2];
            row[px * 4u + 3u] = a[ai];
        }
    }
}

struct CachedPiece {
    unsigned w = 0;
    unsigned h = 0;
    std::vector<uint8_t> rgba;
    bool loaded = false;
};

struct PieceCache {
    std::mutex mtx;
    std::unordered_map<uint32_t, CachedPiece> map;
};

PieceCache& piece_cache()
{
    static PieceCache c;
    return c;
}

std::vector<fs::path> discover_image_roots(const std::string& gamedata_root,
                                           const std::string& usrdir_override = {})
{
    std::vector<fs::path> roots;
    auto push_if_dir = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::is_directory(p, ec)) {
            for (const auto& ex : roots) {
                if (ex == p) return;
            }
            roots.push_back(p);
        }
    };

    /* 0. Explicit USRDIR override (from 3D AC scene loader / unit tests) */
    if (!usrdir_override.empty()) {
        fs::path u(reinterpret_cast<const char8_t*>(usrdir_override.c_str()));
        push_if_dir(u / "image");
        push_if_dir(u);
    }

    /* 1. Update USRDIR first (contains extra DLC/patch emblems) */
    if (const char* hdd0 = std::getenv("PS3_HDD0_ROOT"); hdd0 && hdd0[0]) {
        push_if_dir(fs::path(hdd0) / "game" / "BLUS30516" / "USRDIR" / "image");
    }
    if (!gamedata_root.empty()) {
        push_if_dir(fs::path(gamedata_root) / "dev_hdd0" / "game" / "BLUS30516" / "USRDIR" / "image");
    }
    push_if_dir(fs::path("gamedata") / "dev_hdd0" / "game" / "BLUS30516" / "USRDIR" / "image");

    /* 2. Disc USRDIR via PS3_VFS_ROOT (only when ACV active) or discover_acv_param_dir() */
    if (overed::active_title_from_env() == overed::TitleId::Acv) {
        if (const char* vfs = std::getenv("PS3_VFS_ROOT"); vfs && vfs[0]) {
            push_if_dir(fs::path(vfs) / "PS3_GAME" / "USRDIR" / "image");
        }
    }
    const std::string pdir = discover_acv_param_dir(gamedata_root.empty() ? std::string("gamedata") : gamedata_root);
    if (!pdir.empty()) {
        fs::path pp(pdir);
        push_if_dir(pp.parent_path() / "image");
        push_if_dir(pp / "image");
    }
    return roots;
}

const CachedPiece* load_emblem_asset_cached(bool is_preset, uint16_t piece_id,
                                            const std::string& gamedata_root,
                                            const std::string& usrdir_override = {})
{
    const uint32_t key = (is_preset ? 0x10000u : 0u) | static_cast<uint32_t>(piece_id);
    auto& pc = piece_cache();
    std::lock_guard<std::mutex> lk(pc.mtx);
    auto it = pc.map.find(key);
    if (it != pc.map.end()) {
        if (it->second.loaded || usrdir_override.empty()) {
            return it->second.loaded ? &it->second : nullptr;
        }
        /* Retry negative-cached entries when an explicit usrdir_override is supplied. */
    }
    if (pc.map.size() > 256u) {
        pc.map.clear();
    }
    CachedPiece entry;
    char rel[64];
    if (is_preset) {
        std::snprintf(rel, sizeof(rel), "emblem/im%04u.tpf", static_cast<unsigned>(piece_id));
    } else {
        std::snprintf(rel, sizeof(rel), "emblem_piece/piece_%03u.tpf", static_cast<unsigned>(piece_id));
    }
    const auto roots = discover_image_roots(gamedata_root, usrdir_override);
    for (const auto& root : roots) {
        const fs::path p = root / rel;
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        if (!f) continue;
        const std::streamoff sz = f.tellg();
        if (sz <= 0 || sz > 2 * 1024 * 1024) continue;
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) continue;
        if (decode_tpf_rgba8(buf.data(), buf.size(), entry.w, entry.h, entry.rgba)) {
            entry.loaded = true;
            break;
        }
    }
    if (it != pc.map.end()) {
        if (entry.loaded) {
            it->second = std::move(entry);
            return &it->second;
        }
        return nullptr;
    }
    auto [ins, _] = pc.map.emplace(key, std::move(entry));
    return ins->second.loaded ? &ins->second : nullptr;
}

void blend_pixel(uint8_t* dst, float sr, float sg, float sb, float sa)
{
    if (sa <= 0.001f) return;
    if (sa > 1.0f) sa = 1.0f;
    const float da = static_cast<float>(dst[3]) / 255.0f;
    const float out_a = sa + da * (1.0f - sa);
    if (out_a <= 1e-5f) return;
    const float dr = static_cast<float>(dst[0]) / 255.0f;
    const float dg = static_cast<float>(dst[1]) / 255.0f;
    const float db = static_cast<float>(dst[2]) / 255.0f;
    const float out_r = (sr * sa + dr * da * (1.0f - sa)) / out_a;
    const float out_g = (sg * sa + dg * da * (1.0f - sa)) / out_a;
    const float out_b = (sb * sa + db * da * (1.0f - sa)) / out_a;
    dst[0] = static_cast<uint8_t>(std::clamp(out_r * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[1] = static_cast<uint8_t>(std::clamp(out_g * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[2] = static_cast<uint8_t>(std::clamp(out_b * 255.0f + 0.5f, 0.0f, 255.0f));
    dst[3] = static_cast<uint8_t>(std::clamp(out_a * 255.0f + 0.5f, 0.0f, 255.0f));
}

void sample_rgba_bilinear(const CachedPiece& tex, float u, float v, float out[4])
{
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f || tex.w == 0 || tex.h == 0) {
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        return;
    }
    const float fx = u * static_cast<float>(tex.w - 1u);
    const float fy = v * static_cast<float>(tex.h - 1u);
    const unsigned x0 = static_cast<unsigned>(std::floor(fx));
    const unsigned y0 = static_cast<unsigned>(std::floor(fy));
    const unsigned x1 = std::min(x0 + 1u, tex.w - 1u);
    const unsigned y1 = std::min(y0 + 1u, tex.h - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const uint8_t* p00 = tex.rgba.data() + (static_cast<size_t>(y0) * tex.w + x0) * 4u;
    const uint8_t* p10 = tex.rgba.data() + (static_cast<size_t>(y0) * tex.w + x1) * 4u;
    const uint8_t* p01 = tex.rgba.data() + (static_cast<size_t>(y1) * tex.w + x0) * 4u;
    const uint8_t* p11 = tex.rgba.data() + (static_cast<size_t>(y1) * tex.w + x1) * 4u;
    for (int c = 0; c < 4; ++c) {
        const float top = static_cast<float>(p00[c]) * (1.0f - tx) + static_cast<float>(p10[c]) * tx;
        const float bot = static_cast<float>(p01[c]) * (1.0f - tx) + static_cast<float>(p11[c]) * tx;
        out[c] = (top * (1.0f - ty) + bot * ty) / 255.0f;
    }
}

void sample_rgba_area(const CachedPiece& tex, float u, float v, float du, float dv, float out[4])
{
    /* 3x3 stratified box filter over the destination pixel footprint eliminates
     * downscale aliasing / pixel shimmer when resampling 1920x1080 or 1024x1024 art. */
    float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    static constexpr float kOff[3] = { -0.3333f, 0.0f, 0.3333f };
    for (int sy = 0; sy < 3; ++sy) {
        for (int sx = 0; sx < 3; ++sx) {
            float s[4];
            sample_rgba_bilinear(tex,
                                 std::clamp(u + kOff[sx] * du, 0.0f, 1.0f),
                                 std::clamp(v + kOff[sy] * dv, 0.0f, 1.0f), s);
            acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3];
        }
    }
    out[0] = acc[0] * (1.0f / 9.0f);
    out[1] = acc[1] * (1.0f / 9.0f);
    out[2] = acc[2] * (1.0f / 9.0f);
    out[3] = acc[3] * (1.0f / 9.0f);
}

void render_fallback_monogram_crest(const std::string& pilot_name, int size_px,
                                    std::vector<uint8_t>& out_rgba)
{
    /* Deterministic industrial palette accent from pilot name */
    uint32_t h = 2166136261u;
    for (unsigned char c : pilot_name) {
        h ^= c;
        h *= 16777619u;
    }
    static constexpr float kAccents[6][3] = {
        { 0.92f, 0.44f, 0.14f }, /* ACV burnt amber */
        { 0.24f, 0.72f, 0.86f }, /* FCS tactical cyan */
        { 0.82f, 0.24f, 0.22f }, /* VD crimson */
        { 0.46f, 0.78f, 0.42f }, /* recon emerald */
        { 0.84f, 0.68f, 0.26f }, /* gold crest */
        { 0.66f, 0.72f, 0.80f }, /* steel silver */
    };
    const float* acc = kAccents[h % 6u];
    const float cx = (static_cast<float>(size_px) - 1.0f) * 0.5f;
    const float cy = cx;
    const float rad = static_cast<float>(size_px) * 0.44f;

    for (int y = 0; y < size_px; ++y) {
        for (int x = 0; x < size_px; ++x) {
            const float dx = (static_cast<float>(x) - cx) / rad;
            const float dy = (static_cast<float>(y) - cy) / rad;
            /* Octagonal industrial shield SDF */
            const float ax = std::fabs(dx);
            const float ay = std::fabs(dy);
            const float d_oct = std::max(std::max(ax, ay), (ax + ay) * 0.72f) - 0.96f;
            uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(size_px) + static_cast<size_t>(x)) * 4u;
            if (d_oct < 0.04f) {
                const float cov = std::clamp((0.04f - d_oct) / 0.08f, 0.0f, 1.0f);
                const bool border = (d_oct > -0.10f);
                const float bg = 0.08f + (1.0f - std::clamp(ay, 0.0f, 1.0f)) * 0.07f;
                float r = border ? acc[0] : bg;
                float g = border ? acc[1] : bg + 0.02f;
                float b = border ? acc[2] : bg + 0.04f;
                /* Iconic AC V-chevron emblem core */
                const float v_left  = std::fabs((dx + 0.05f) * 1.45f - (dy - 0.45f));
                const float v_right = std::fabs((-dx + 0.05f) * 1.45f - (dy - 0.45f));
                const bool in_v = (dy > -0.45f && dy < 0.52f && ax < 0.62f &&
                                   ((dx <= 0.0f && v_left < 0.16f) || (dx >= 0.0f && v_right < 0.16f)));
                if (in_v && !border) {
                    r = acc[0]; g = acc[1]; b = acc[2];
                }
                blend_pixel(dst, r, g, b, cov);
            }
        }
    }
}

/* Analytical 2D polygon / segment / ellipse helpers for crisp procedural AC art */
struct Pt2 { float x, y; };

float sd_segment(float px, float py, float ax, float ay, float bx, float by)
{
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float denom = bax * bax + bay * bay;
    const float h = denom > 1e-6f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    const float dx = pax - bax * h;
    const float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

float sd_polygon(float px, float py, const Pt2* pts, size_t n)
{
    float d2 = 1e9f;
    float s = 1.0f;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const float ex = pts[j].x - pts[i].x;
        const float ey = pts[j].y - pts[i].y;
        const float wx = px - pts[i].x;
        const float wy = py - pts[i].y;
        const float denom = ex * ex + ey * ey;
        const float t = denom > 1e-6f ? std::clamp((wx * ex + wy * ey) / denom, 0.0f, 1.0f) : 0.0f;
        const float bx = wx - ex * t;
        const float by = wy - ey * t;
        d2 = std::min(d2, bx * bx + by * by);
        const bool c1 = py >= pts[i].y;
        const bool c2 = py < pts[j].y;
        const bool c3 = ex * wy > ey * wx;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
    }
    return s * std::sqrt(d2);
}

void draw_poly_shaded(std::vector<uint8_t>& rgba, int w, int h,
                      const Pt2* pts, size_t n,
                      float r, float g, float b, float a,
                      float rim_r, float rim_g, float rim_b,
                      float edge_px = 1.5f)
{
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (size_t i = 0; i < n; ++i) {
        minx = std::min(minx, pts[i].x);
        miny = std::min(miny, pts[i].y);
        maxx = std::max(maxx, pts[i].x);
        maxy = std::max(maxy, pts[i].y);
    }
    const int x0 = std::clamp(static_cast<int>(std::floor(minx * w)) - 3, 0, w - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(miny * h)) - 3, 0, h - 1);
    const int x1 = std::clamp(static_cast<int>(std::ceil(maxx * w)) + 3, 0, w - 1);
    const int y1 = std::clamp(static_cast<int>(std::ceil(maxy * h)) + 3, 0, h - 1);
    const float scale = static_cast<float>(std::min(w, h));
    const float aa = 1.15f / scale;
    const float rim_w = edge_px / scale;

    for (int y = y0; y <= y1; ++y) {
        const float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        for (int x = x0; x <= x1; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float d = sd_polygon(px, py, pts, n);
            if (d > aa) continue;
            const float cov = std::clamp((aa - d) / (2.0f * aa), 0.0f, 1.0f);
            const float rim = std::clamp(1.0f - std::fabs(d + rim_w * 0.45f) / rim_w, 0.0f, 1.0f);
            const float grad = 0.82f + 0.28f * (1.0f - std::clamp((py - miny) / std::max(0.01f, maxy - miny), 0.0f, 1.0f));
            const float cr = std::clamp(r * grad * (1.0f - rim * 0.65f) + rim_r * rim * 0.65f, 0.0f, 1.0f);
            const float cg = std::clamp(g * grad * (1.0f - rim * 0.65f) + rim_g * rim * 0.65f, 0.0f, 1.0f);
            const float cb = std::clamp(b * grad * (1.0f - rim * 0.65f) + rim_b * rim * 0.65f, 0.0f, 1.0f);
            uint8_t* dst = rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            blend_pixel(dst, cr, cg, cb, a * cov);
        }
    }
}

void draw_glow_polyline(std::vector<uint8_t>& rgba, int w, int h,
                        const Pt2* pts, size_t n,
                        float core_w, float glow_w,
                        float r, float g, float b, float a)
{
    if (n < 2) return;
    const float scale = static_cast<float>(std::min(w, h));
    for (int y = 0; y < h; ++y) {
        const float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        for (int x = 0; x < w; ++x) {
            const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            float d = 1e9f;
            for (size_t i = 0; i + 1 < n; ++i) {
                d = std::min(d, sd_segment(px, py, pts[i].x, pts[i].y, pts[i + 1].x, pts[i + 1].y));
            }
            const float dpx = d * scale;
            if (dpx > glow_w) continue;
            const float core = std::clamp((core_w - dpx) / 1.5f, 0.0f, 1.0f);
            const float halo = std::pow(std::clamp(1.0f - dpx / glow_w, 0.0f, 1.0f), 2.2f) * 0.55f;
            const float alpha = std::clamp(core + halo, 0.0f, 1.0f) * a;
            const float cr = std::clamp(r + core * 0.25f, 0.0f, 1.0f);
            const float cg = std::clamp(g + core * 0.25f, 0.0f, 1.0f);
            const float cb = std::clamp(b + core * 0.20f, 0.0f, 1.0f);
            uint8_t* dst = rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            blend_pixel(dst, cr, cg, cb, alpha);
        }
    }
}

void draw_mirrored_poly(std::vector<uint8_t>& rgba, int w, int h,
                        const Pt2* pts, size_t n,
                        float r, float g, float b, float a,
                        float rim_r, float rim_g, float rim_b,
                        float edge_px = 1.5f)
{
    draw_poly_shaded(rgba, w, h, pts, n, r, g, b, a, rim_r, rim_g, rim_b, edge_px);
    std::vector<Pt2> mir(n);
    for (size_t i = 0; i < n; ++i) {
        mir[i] = { 1.0f - pts[i].x, pts[i].y };
    }
    draw_poly_shaded(rgba, w, h, mir.data(), n, r, g, b, a, rim_r, rim_g, rim_b, edge_px);
}

} // namespace

bool decode_tpf_rgba8(const uint8_t* data, size_t size,
                      unsigned& out_w, unsigned& out_h,
                      std::vector<uint8_t>& out_rgba)
{
    if (!data || size < 0x30u) return false;
    if (data[0] != 'T' || data[1] != 'P' || data[2] != 'F' || data[3] != '\0') return false;
    /* PS3 big-endian TPF header (platform == 2) */
    const uint32_t tex_count = rd_be32(data + 8);
    if (tex_count == 0u || tex_count > 64u) return false;
    const uint8_t platform = data[12];
    if (platform != 2u) return false;

    /* First texture entry starts at offset 0x10 (PS3 TPF):
     *   +0x00 data_off (be32), +0x04 data_size (be32),
     *   +0x08 fmt (u8: 0=DXT1/BC1, 5=DXT5/BC3), +0x09 type, +0x0A mips, +0x0B flags,
     *   +0x0C width (be16), +0x0E height (be16) */
    const uint32_t data_off  = rd_be32(data + 0x10u);
    const uint32_t data_size = rd_be32(data + 0x14u);
    const uint8_t  fmt       = data[0x18u];
    const uint16_t w         = rd_be16(data + 0x1Cu);
    const uint16_t h         = rd_be16(data + 0x1Eu);
    if (w == 0u || h == 0u || w > 2048u || h > 2048u) return false;
    if (fmt != 0u && fmt != 5u) return false;
    const unsigned blk_bytes = (fmt == 0u) ? 8u : 16u;
    const unsigned bw = (w + 3u) / 4u;
    const unsigned bh = (h + 3u) / 4u;
    const size_t need = static_cast<size_t>(bw) * static_cast<size_t>(bh) * blk_bytes;
    if (data_off > size || need > size - data_off || (data_size > 0u && data_size < need)) {
        return false;
    }

    out_w = w;
    out_h = h;
    out_rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);
    const uint8_t* src = data + data_off;
    for (unsigned by = 0; by < bh; ++by) {
        for (unsigned bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * blk_bytes;
            uint8_t* dst = out_rgba.data() + (static_cast<size_t>(by * 4u) * w + bx * 4u) * 4u;
            if (fmt == 0u) {
                decode_dxt1_block(blk, dst, w * 4u, w - bx * 4u, h - by * 4u);
            } else {
                decode_dxt5_block(blk, dst, w * 4u, w - bx * 4u, h - by * 4u);
            }
        }
    }
    return true;
}

int composite_emblem_layers(const uint8_t* emblem_blob,
                            size_t emblem_bytes,
                            int size_px,
                            std::vector<uint8_t>& out_rgba,
                            const std::string& gamedata_root,
                            const std::string& usrdir_override)
{
    int drawn_layers = 0;
    if (!emblem_blob || emblem_bytes < 0x70Cu) return 0;

    /* 12-byte header + 128 layers * 14 bytes (forward 0..127 painter's order per ACV func_01083298:
     * layer 0 is background, layer 127 is foreground). */
    for (int i = 0; i < 128; ++i) {
        const uint8_t* L = emblem_blob + 0x0Cu + static_cast<size_t>(i) * 14u;
        const uint16_t raw_id = rd_be16(L + 6u);
        const uint16_t piece_id = static_cast<uint16_t>(raw_id & 0x0FFFu);
        if (piece_id == 0u) continue;

        const uint16_t flags_t = rd_be16(L + 4u);
        const bool is_preset = (flags_t & 0x0100u) != 0u;
        const unsigned transp = static_cast<unsigned>(flags_t >> 9) & 0x7Fu;
        const float layer_alpha = std::clamp((100.0f - static_cast<float>(transp)) / 100.0f, 0.0f, 1.0f);
        if (layer_alpha <= 0.005f) continue;

        const CachedPiece* tex = load_emblem_asset_cached(is_preset, piece_id, gamedata_root, usrdir_override);
        if (!tex) continue;

        const float tr = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[1])) / 255.0f;
        const float tg = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[2])) / 255.0f;
        const float tb = is_preset ? 1.0f : static_cast<float>(static_cast<uint8_t>(~L[3])) / 255.0f;

        const int8_t sx_raw = static_cast<int8_t>(L[8]);
        const int8_t sy_raw = static_cast<int8_t>(L[9]);
        const uint16_t trans_rot = rd_be16(L + 12u);

        /* Verified against BLUS30516 func_01083298 (r30=0x01BF9508):
         *   L[0x8], L[0x9] = signed i8 scale (0 -> 32.0f; negative flips axis)
         *   L[0xA], L[0xB] = u8 pos magnitude / 256.0f (0x0200 negates X, 0x0100 negates Y)
         *   rot_deg = (L[0] + (L[0xC] >> 12) * 0.0625f) * (0x0800 ? -1 : +1) */
        const float sx_val = (sx_raw == 0) ? 32.0f : static_cast<float>(sx_raw);
        const float sy_val = (sy_raw == 0) ? 32.0f : static_cast<float>(sy_raw);
        const float sx = is_preset ? 1.0f : (sx_val / 32.0f);
        const float sy = is_preset ? 1.0f : (sy_val / 32.0f);
        const float ox = is_preset ? 0.0f : (static_cast<float>(L[10]) / 256.0f) * ((trans_rot & 0x0200u) ? -1.0f : 1.0f);
        const float oy = is_preset ? 0.0f : (static_cast<float>(L[11]) / 256.0f) * ((trans_rot & 0x0100u) ? -1.0f : 1.0f);

        const unsigned rot_frac = (trans_rot >> 12) & 0x0Fu;
        const float rot_deg = is_preset ? 0.0f :
            (static_cast<float>(L[0]) + static_cast<float>(rot_frac) * 0.0625f) *
            ((trans_rot & 0x0800u) ? -1.0f : 1.0f);
        const float rad = rot_deg * (3.14159265f / 180.0f);
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);

        const float inv_sz = 1.0f / static_cast<float>(size_px);
        for (int y = 0; y < size_px; ++y) {
            const float dy = ((static_cast<float>(y) + 0.5f) * inv_sz - 0.5f) - oy;
            for (int x = 0; x < size_px; ++x) {
                const float dx = ((static_cast<float>(x) + 0.5f) * inv_sz - 0.5f) - ox;
                const float rx = (dx * cs + dy * sn) / sx + 0.5f;
                const float ry = (-dx * sn + dy * cs) / sy + 0.5f;
                if (rx < 0.0f || rx > 1.0f || ry < 0.0f || ry > 1.0f) continue;
                float smp[4];
                sample_rgba_bilinear(*tex, rx, ry, smp);
                const float sa = smp[3] * layer_alpha;
                if (sa <= 0.005f) continue;
                uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(size_px) + static_cast<size_t>(x)) * 4u;
                blend_pixel(dst, smp[0] * tr, smp[1] * tg, smp[2] * tb, sa);
            }
        }
        ++drawn_layers;
    }
    return drawn_layers;
}

void render_emblem_rgba8(const uint8_t* emblem_blob_or_null,
                         size_t emblem_bytes,
                         const std::string& pilot_name,
                         int size_px,
                         std::vector<uint8_t>& out_rgba,
                         const std::string& gamedata_root)
{
    size_px = std::clamp(size_px, 24, 256);
    out_rgba.assign(static_cast<size_t>(size_px) * static_cast<size_t>(size_px) * 4u, 0u);

    /* Subtle dark backing card so emblems read cleanly over dark UI slots */
    for (size_t i = 0; i < static_cast<size_t>(size_px) * static_cast<size_t>(size_px); ++i) {
        out_rgba[i * 4u + 0u] = 14u;
        out_rgba[i * 4u + 1u] = 18u;
        out_rgba[i * 4u + 2u] = 24u;
        out_rgba[i * 4u + 3u] = 235u;
    }

    const int drawn_layers = composite_emblem_layers(
        emblem_blob_or_null, emblem_bytes, size_px, out_rgba, gamedata_root, {});
    if (drawn_layers == 0) {
        render_fallback_monogram_crest(pilot_name, size_px, out_rgba);
    }
}

void render_hero_ac_card_art(HeroAcArtKind kind, int w, int h, std::vector<uint8_t>& out_rgba,
                             const std::string& gamedata_root)
{
    w = std::clamp(w, 64, 1600);
    h = std::clamp(h, 64, 1600);
    out_rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

    /* Try loading real generic AC artwork from the player's own mounted game disc
     * (PS3_GAME/PIC1.PNG for tall full-body card; USRDIR/image/install/00.tpf for
     * close-up AC head card — clean-room runtime read, never bundled). */
#ifndef ACV_EMBLEM_TEX_NO_STBI
    if (kind == HeroAcArtKind::AcvFullBody) {
        std::vector<fs::path> pic_cands;
        if (const char* vfs = std::getenv("PS3_VFS_ROOT"); vfs && vfs[0]) {
            pic_cands.push_back(fs::path(vfs) / "PS3_GAME" / "PIC1.PNG");
        }
        const std::string pdir = discover_acv_param_dir(gamedata_root.empty() ? std::string("gamedata") : gamedata_root);
        if (!pdir.empty()) {
            fs::path cur(pdir);
            for (int depth = 0; depth < 4 && !cur.empty(); ++depth) {
                pic_cands.push_back(cur / "PIC1.PNG");
                cur = cur.parent_path();
            }
        }
        for (const auto& pp : pic_cands) {
            std::ifstream f(pp, std::ios::binary | std::ios::ate);
            if (!f) continue;
            const std::streamoff sz = f.tellg();
            if (sz <= 0 || sz > 12 * 1024 * 1024) continue;
            f.seekg(0, std::ios::beg);
            std::vector<uint8_t> buf(static_cast<size_t>(sz));
            if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) continue;
            int pw = 0, ph = 0, ch = 0;
            unsigned char* px = stbi_load_from_memory(buf.data(), static_cast<int>(buf.size()), &pw, &ph, &ch, 4);
            if (px && pw > 64 && ph > 64) {
                CachedPiece pic;
                pic.w = static_cast<unsigned>(pw);
                pic.h = static_cast<unsigned>(ph);
                pic.rgba.assign(px, px + static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4u);
                stbi_image_free(px);
                /* Aspect-matched hero framing of PIC1.PNG (bipedal AC + heavy tank AC + railway cannon) */
                const float crop_u0 = 0.02f;
                const float crop_u1 = 0.98f;
                const float crop_v0 = 0.04f;
                const float crop_v1 = 0.98f;
                const float du = (crop_u1 - crop_u0) / static_cast<float>(w);
                const float dv = (crop_v1 - crop_v0) / static_cast<float>(h);
                for (int y = 0; y < h; ++y) {
                    const float ty = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
                    const float v = crop_v0 + ty * (crop_v1 - crop_v0);
                    const float bot_fade = (ty > 0.64f) ? std::clamp(1.0f - (ty - 0.64f) / 0.36f * 0.78f, 0.22f, 1.0f) : 1.0f;
                    const float top_fade = (ty < 0.14f) ? std::clamp(0.55f + (ty / 0.14f) * 0.45f, 0.55f, 1.0f) : 1.0f;
                    for (int x = 0; x < w; ++x) {
                        const float tx = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                        const float u = crop_u0 + tx * (crop_u1 - crop_u0);
                        float smp[4];
                        sample_rgba_area(pic, u, v, du, dv, smp);
                        const float gain = 1.28f * bot_fade * top_fade;
                        uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
                        dst[0] = static_cast<uint8_t>(std::clamp(smp[0] * gain * 255.0f, 0.0f, 255.0f));
                        dst[1] = static_cast<uint8_t>(std::clamp(smp[1] * gain * 255.0f, 0.0f, 255.0f));
                        dst[2] = static_cast<uint8_t>(std::clamp(smp[2] * gain * 255.0f, 0.0f, 255.0f));
                        dst[3] = 255u;
                    }
                }
                return;
            }
            if (px) stbi_image_free(px);
        }
    }
#endif
    if (kind == HeroAcArtKind::AcvHeadBust || kind == HeroAcArtKind::AcvFullBody) {
        const auto roots = discover_image_roots(gamedata_root);
        for (const auto& root : roots) {
            const fs::path p = root / "install" / "00.tpf";
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) continue;
            const std::streamoff sz = f.tellg();
            if (sz <= 0 || sz > 4 * 1024 * 1024) continue;
            f.seekg(0, std::ios::beg);
            std::vector<uint8_t> buf(static_cast<size_t>(sz));
            if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) continue;
            CachedPiece tex;
            if (decode_tpf_rgba8(buf.data(), buf.size(), tex.w, tex.h, tex.rgba)) {
                /* Crop the top 1024x640 hero AC head/torso region cleanly (aspect-matched). */
                const float crop_u0 = (kind == HeroAcArtKind::AcvFullBody) ? 0.16f : 0.14f;
                const float crop_u1 = (kind == HeroAcArtKind::AcvFullBody) ? 0.96f : 0.96f;
                const float crop_v0 = 0.05f;
                const float crop_v1 = 0.65f;
                const float du = (crop_u1 - crop_u0) / static_cast<float>(w);
                const float dv = (crop_v1 - crop_v0) / static_cast<float>(h);
                for (int y = 0; y < h; ++y) {
                    const float ty = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
                    const float v = crop_v0 + ty * (crop_v1 - crop_v0);
                    /* Subtle bottom fade so card title/login bar reads crisply over the art */
                    const float bot_fade = (ty > 0.72f) ? std::clamp(1.0f - (ty - 0.72f) / 0.28f * 0.72f, 0.28f, 1.0f) : 1.0f;
                    const float top_fade = (ty < 0.18f) ? std::clamp(0.45f + (ty / 0.18f) * 0.55f, 0.45f, 1.0f) : 1.0f;
                    for (int x = 0; x < w; ++x) {
                        const float tx = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                        const float u = crop_u0 + tx * (crop_u1 - crop_u0);
                        float smp[4];
                        sample_rgba_area(tex, u, v, du, dv, smp);
                        const float luma_boost = 1.18f * bot_fade * top_fade;
                        uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
                        dst[0] = static_cast<uint8_t>(std::clamp(smp[0] * luma_boost * 255.0f, 0.0f, 255.0f));
                        dst[1] = static_cast<uint8_t>(std::clamp(smp[1] * luma_boost * 255.0f, 0.0f, 255.0f));
                        dst[2] = static_cast<uint8_t>(std::clamp(smp[2] * luma_boost * 255.0f, 0.0f, 255.0f));
                        dst[3] = 255u;
                    }
                }
                return;
            }
        }
    }

    /* Subtle dark industrial hangar gradient + scanline backdrop */
    for (int y = 0; y < h; ++y) {
        const float ty = static_cast<float>(y) / static_cast<float>(h);
        const float scan = ((y % 4) == 0) ? 0.92f : 1.0f;
        for (int x = 0; x < w; ++x) {
            const float tx = static_cast<float>(x) / static_cast<float>(w) - 0.5f;
            const float glow = std::exp(-(tx * tx * 5.0f + (ty - 0.55f) * (ty - 0.55f) * 3.8f));
            float r = (14.0f + glow * 24.0f) * scan;
            float g = (17.0f + glow * 20.0f) * scan;
            float b = (22.0f + glow * 22.0f) * scan;
            uint8_t* p = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            p[0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 255.0f));
            p[1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 255.0f));
            p[2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f));
            p[3] = 255u;
        }
    }

    if (kind == HeroAcArtKind::AcvHeadBust) {
        /* 5th-gen Armored Core V industrial head & broad squared shoulder pylons */
        static const Pt2 shoulder_outer[] = {
            {0.02f, 0.62f}, {0.22f, 0.54f}, {0.30f, 0.66f}, {0.25f, 0.96f}, {0.02f, 0.96f}
        };
        static const Pt2 shoulder_pylon[] = {
            {0.12f, 0.48f}, {0.26f, 0.44f}, {0.33f, 0.60f}, {0.22f, 0.65f}
        };
        static const Pt2 collar[] = {
            {0.26f, 0.62f}, {0.42f, 0.57f}, {0.58f, 0.57f}, {0.74f, 0.62f},
            {0.82f, 0.96f}, {0.18f, 0.96f}
        };
        static const Pt2 chest_plate[] = {
            {0.31f, 0.72f}, {0.50f, 0.67f}, {0.69f, 0.72f}, {0.63f, 0.96f}, {0.37f, 0.96f}
        };
        static const Pt2 head_base[] = {
            {0.36f, 0.34f}, {0.43f, 0.23f}, {0.57f, 0.23f}, {0.64f, 0.34f},
            {0.66f, 0.52f}, {0.56f, 0.64f}, {0.44f, 0.64f}, {0.34f, 0.52f}
        };
        static const Pt2 head_crown[] = {
            {0.42f, 0.21f}, {0.58f, 0.21f}, {0.60f, 0.35f}, {0.50f, 0.41f}, {0.40f, 0.35f}
        };
        static const Pt2 head_ear[] = {
            {0.31f, 0.36f}, {0.36f, 0.32f}, {0.36f, 0.53f}, {0.30f, 0.49f}
        };
        static const Pt2 visor[] = {
            {0.36f, 0.43f}, {0.46f, 0.51f}, {0.54f, 0.51f}, {0.64f, 0.43f}
        };

        draw_mirrored_poly(out_rgba, w, h, shoulder_outer, 5, 0.14f, 0.17f, 0.20f, 1.0f, 0.48f, 0.55f, 0.62f, 1.8f);
        draw_mirrored_poly(out_rgba, w, h, shoulder_pylon, 4, 0.18f, 0.21f, 0.25f, 1.0f, 0.62f, 0.68f, 0.75f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, collar, 6, 0.13f, 0.15f, 0.18f, 1.0f, 0.44f, 0.50f, 0.58f, 1.8f);
        draw_poly_shaded(out_rgba, w, h, chest_plate, 5, 0.19f, 0.22f, 0.26f, 1.0f, 0.72f, 0.52f, 0.34f, 1.8f);
        draw_mirrored_poly(out_rgba, w, h, head_ear, 4, 0.16f, 0.19f, 0.23f, 1.0f, 0.55f, 0.62f, 0.70f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, head_base, 8, 0.21f, 0.24f, 0.28f, 1.0f, 0.78f, 0.82f, 0.88f, 2.0f);
        draw_poly_shaded(out_rgba, w, h, head_crown, 5, 0.27f, 0.30f, 0.35f, 1.0f, 0.88f, 0.90f, 0.94f, 1.8f);
        draw_glow_polyline(out_rgba, w, h, visor, 4, 2.6f, 12.0f, 0.98f, 0.32f, 0.12f, 0.98f);
    } else {
        /* Full-body 5th-gen Armored Core hangar silhouette (tall left hero card) */
        /* Subtle hangar floor reflection grid at bottom */
        static const Pt2 floor_poly[] = {
            {0.06f, 0.86f}, {0.94f, 0.86f}, {0.98f, 0.96f}, {0.02f, 0.96f}
        };
        draw_poly_shaded(out_rgba, w, h, floor_poly, 4, 0.10f, 0.13f, 0.17f, 0.85f, 0.36f, 0.44f, 0.52f, 1.2f);

        /* Right & Left legs (grounded heavy-biped 5th-gen silhouette) */
        static const Pt2 leg_thigh_l[] = {
            {0.34f, 0.50f}, {0.47f, 0.50f}, {0.43f, 0.68f}, {0.28f, 0.66f}
        };
        static const Pt2 leg_shin_l[] = {
            {0.27f, 0.65f}, {0.42f, 0.67f}, {0.38f, 0.86f}, {0.22f, 0.86f}
        };
        static const Pt2 foot_l[] = {
            {0.18f, 0.85f}, {0.41f, 0.85f}, {0.43f, 0.91f}, {0.15f, 0.91f}
        };
        static const Pt2 leg_thigh_r[] = {
            {0.53f, 0.50f}, {0.68f, 0.50f}, {0.74f, 0.66f}, {0.58f, 0.68f}
        };
        static const Pt2 leg_shin_r[] = {
            {0.59f, 0.67f}, {0.75f, 0.65f}, {0.80f, 0.86f}, {0.64f, 0.86f}
        };
        static const Pt2 foot_r[] = {
            {0.61f, 0.85f}, {0.85f, 0.85f}, {0.88f, 0.91f}, {0.59f, 0.91f}
        };
        /* Pelvis & Core */
        static const Pt2 waist[] = {
            {0.37f, 0.44f}, {0.63f, 0.44f}, {0.65f, 0.53f}, {0.50f, 0.56f}, {0.35f, 0.53f}
        };
        static const Pt2 core[] = {
            {0.31f, 0.21f}, {0.69f, 0.21f}, {0.66f, 0.45f}, {0.34f, 0.45f}
        };
        static const Pt2 core_breast[] = {
            {0.38f, 0.25f}, {0.62f, 0.25f}, {0.58f, 0.40f}, {0.42f, 0.40f}
        };
        /* Broad shoulders + back hanger weapons */
        static const Pt2 back_rack_l[] = {
            {0.18f, 0.08f}, {0.30f, 0.08f}, {0.34f, 0.22f}, {0.20f, 0.22f}
        };
        static const Pt2 back_rack_r[] = {
            {0.70f, 0.09f}, {0.83f, 0.11f}, {0.80f, 0.23f}, {0.66f, 0.22f}
        };
        static const Pt2 sh_l[] = {
            {0.11f, 0.19f}, {0.32f, 0.16f}, {0.33f, 0.34f}, {0.14f, 0.35f}
        };
        static const Pt2 arm_l[] = {
            {0.13f, 0.34f}, {0.28f, 0.34f}, {0.24f, 0.54f}, {0.10f, 0.50f}
        };
        static const Pt2 rifle_l[] = {
            {0.05f, 0.45f}, {0.26f, 0.46f}, {0.25f, 0.53f}, {0.04f, 0.51f}
        };
        static const Pt2 sh_r[] = {
            {0.68f, 0.16f}, {0.89f, 0.19f}, {0.86f, 0.35f}, {0.67f, 0.34f}
        };
        static const Pt2 arm_r[] = {
            {0.72f, 0.34f}, {0.87f, 0.34f}, {0.91f, 0.52f}, {0.76f, 0.53f}
        };
        static const Pt2 rifle_r[] = {
            {0.74f, 0.44f}, {0.96f, 0.42f}, {0.97f, 0.49f}, {0.75f, 0.51f}
        };
        /* Head */
        static const Pt2 head[] = {
            {0.42f, 0.12f}, {0.58f, 0.12f}, {0.60f, 0.21f}, {0.50f, 0.23f}, {0.40f, 0.21f}
        };
        static const Pt2 head_visor[] = {
            {0.42f, 0.17f}, {0.50f, 0.19f}, {0.58f, 0.17f}
        };
        static const Pt2 core_eye[] = {
            {0.46f, 0.32f}, {0.54f, 0.32f}
        };

        draw_poly_shaded(out_rgba, w, h, back_rack_l, 4, 0.14f, 0.17f, 0.21f, 1.0f, 0.50f, 0.56f, 0.64f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, back_rack_r, 4, 0.14f, 0.17f, 0.21f, 1.0f, 0.50f, 0.56f, 0.64f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, leg_shin_l, 4, 0.16f, 0.19f, 0.23f, 1.0f, 0.54f, 0.60f, 0.68f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, leg_shin_r, 4, 0.16f, 0.19f, 0.23f, 1.0f, 0.54f, 0.60f, 0.68f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, foot_l, 4, 0.13f, 0.16f, 0.20f, 1.0f, 0.52f, 0.58f, 0.66f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, foot_r, 4, 0.13f, 0.16f, 0.20f, 1.0f, 0.52f, 0.58f, 0.66f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, leg_thigh_l, 4, 0.20f, 0.23f, 0.27f, 1.0f, 0.64f, 0.70f, 0.78f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, leg_thigh_r, 4, 0.20f, 0.23f, 0.27f, 1.0f, 0.64f, 0.70f, 0.78f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, waist, 5, 0.17f, 0.20f, 0.24f, 1.0f, 0.58f, 0.64f, 0.72f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, arm_l, 4, 0.17f, 0.20f, 0.24f, 1.0f, 0.56f, 0.62f, 0.70f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, arm_r, 4, 0.17f, 0.20f, 0.24f, 1.0f, 0.56f, 0.62f, 0.70f, 1.5f);
        draw_poly_shaded(out_rgba, w, h, rifle_l, 4, 0.12f, 0.14f, 0.18f, 1.0f, 0.68f, 0.50f, 0.32f, 1.4f);
        draw_poly_shaded(out_rgba, w, h, rifle_r, 4, 0.12f, 0.14f, 0.18f, 1.0f, 0.68f, 0.50f, 0.32f, 1.4f);
        draw_poly_shaded(out_rgba, w, h, sh_l, 4, 0.22f, 0.25f, 0.30f, 1.0f, 0.76f, 0.80f, 0.86f, 1.8f);
        draw_poly_shaded(out_rgba, w, h, sh_r, 4, 0.22f, 0.25f, 0.30f, 1.0f, 0.76f, 0.80f, 0.86f, 1.8f);
        draw_poly_shaded(out_rgba, w, h, core, 4, 0.21f, 0.24f, 0.29f, 1.0f, 0.74f, 0.78f, 0.84f, 1.8f);
        draw_poly_shaded(out_rgba, w, h, core_breast, 4, 0.26f, 0.29f, 0.34f, 1.0f, 0.86f, 0.64f, 0.38f, 1.6f);
        draw_poly_shaded(out_rgba, w, h, head, 5, 0.28f, 0.31f, 0.36f, 1.0f, 0.90f, 0.92f, 0.96f, 1.8f);
        draw_glow_polyline(out_rgba, w, h, head_visor, 3, 2.2f, 9.0f, 0.98f, 0.34f, 0.14f, 0.98f);
        draw_glow_polyline(out_rgba, w, h, core_eye, 2, 2.0f, 10.0f, 0.24f, 0.78f, 0.94f, 0.90f);
    }
}

void render_v_chevron_rgba8(int w, int h, std::vector<uint8_t>& out_rgba)
{
    w = std::clamp(w, 32, 512);
    h = std::clamp(h, 32, 512);
    out_rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

    /* Exact Armored Core V chevron geometry in normalized [0..1] space,
     * 4x4 supersampled with soft radial ambient halo for silky anti-aliased edges. */
    static const Pt2 left_arm[] = {
        {0.08f, 0.06f}, {0.22f, 0.06f}, {0.50f, 0.68f}, {0.50f, 0.94f}
    };
    static const Pt2 right_arm[] = {
        {0.92f, 0.06f}, {0.78f, 0.06f}, {0.50f, 0.68f}, {0.50f, 0.94f}
    };
    const float fw = static_cast<float>(w);
    const float fh = static_cast<float>(h);
    auto inside_arm = [](const Pt2* poly, int n, float px, float py) -> bool {
        bool in = false;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            const float xi = poly[i].x, yi = poly[i].y;
            const float xj = poly[j].x, yj = poly[j].y;
            if (((yi > py) != (yj > py)) &&
                (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12f) + xi)) {
                in = !in;
            }
        }
        return in;
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int hits = 0;
            for (int sy = 0; sy < 4; ++sy) {
                const float py = (static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) * 0.25f) / fh;
                for (int sx = 0; sx < 4; ++sx) {
                    const float px = (static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) * 0.25f) / fw;
                    if (inside_arm(left_arm, 4, px, py) || inside_arm(right_arm, 4, px, py)) {
                        ++hits;
                    }
                }
            }
            const float a = static_cast<float>(hits) * (1.0f / 16.0f);
            if (a > 0.0f) {
                /* Subtle vertical metallic gradient from crisp white top to slightly richer apex */
                const float ty = static_cast<float>(y) / fh;
                const uint8_t v = static_cast<uint8_t>(std::clamp((1.0f - ty * 0.14f) * 255.0f, 0.0f, 255.0f));
                uint8_t* dst = out_rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
                dst[0] = v;
                dst[1] = v;
                dst[2] = v;
                dst[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + 0.5f, 0.0f, 255.0f));
            }
        }
    }
}

namespace {

bool key_white_logo_crop(const uint8_t* src_rgba, unsigned src_w, unsigned src_h,
                         unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                         float min_floor,
                         int& out_w, int& out_h, std::vector<uint8_t>& out_rgba)
{
    if (!src_rgba || x1 <= x0 || y1 <= y0 || x1 > src_w || y1 > src_h) return false;
    const unsigned cw = x1 - x0;
    const unsigned ch = y1 - y0;
    out_rgba.assign(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4u, 0u);
    size_t lit_px = 0;
    for (unsigned y = 0; y < ch; ++y) {
        const unsigned sy = y0 + y;
        /* Sample outer 4px margins on both sides of this scanline to subtract smooth bg gradient. */
        float bg_l = 0.0f, bg_r = 0.0f;
        const unsigned edge_n = std::min(4u, cw);
        for (unsigned k = 0; k < edge_n; ++k) {
            const uint8_t* pl = src_rgba + (static_cast<size_t>(sy) * src_w + (x0 + k)) * 4u;
            const uint8_t* pr = src_rgba + (static_cast<size_t>(sy) * src_w + (x1 - 1u - k)) * 4u;
            bg_l += (static_cast<float>(pl[0]) + pl[1] + pl[2]) * (1.0f / 3.0f);
            bg_r += (static_cast<float>(pr[0]) + pr[1] + pr[2]) * (1.0f / 3.0f);
        }
        const float bg = std::min(bg_l, bg_r) / static_cast<float>(edge_n);
        const float floor_v = std::max(bg + 12.0f, min_floor);
        const float inv_span = 1.0f / std::max(1.0f, 232.0f - floor_v);
        for (unsigned x = 0; x < cw; ++x) {
            const uint8_t* sp = src_rgba + (static_cast<size_t>(sy) * src_w + (x0 + x)) * 4u;
            const float lum = (static_cast<float>(sp[0]) + sp[1] + sp[2]) * (1.0f / 3.0f);
            float a = std::clamp((lum - floor_v) * inv_span, 0.0f, 1.0f);
            if (a < 0.02f) a = 0.0f;
            uint8_t* dp = out_rgba.data() + (static_cast<size_t>(y) * cw + x) * 4u;
            dp[0] = 255u;
            dp[1] = 255u;
            dp[2] = 255u;
            dp[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + 0.5f, 0.0f, 255.0f));
            if (dp[3] > 200u) ++lit_px;
        }
    }
    if (lit_px < 100u) {
        out_rgba.clear();
        return false;
    }
    out_w = static_cast<int>(cw);
    out_h = static_cast<int>(ch);
    return true;
}

bool key_color_logo_crop(const uint8_t* src_rgba, unsigned src_w, unsigned src_h,
                         unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                         float min_floor,
                         int& out_w, int& out_h, std::vector<uint8_t>& out_rgba)
{
    if (!src_rgba || x1 <= x0 || y1 <= y0 || x1 > src_w || y1 > src_h) return false;
    const unsigned cw = x1 - x0;
    const unsigned ch = y1 - y0;
    out_rgba.assign(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4u, 0u);
    const float opaque_at = std::max(min_floor + 40.0f, 118.0f);
    const float inv_span  = 1.0f / (opaque_at - min_floor);
    size_t lit_px = 0;
    for (unsigned y = 0; y < ch; ++y) {
        const unsigned sy = y0 + y;
        for (unsigned x = 0; x < cw; ++x) {
            const uint8_t* sp = src_rgba + (static_cast<size_t>(sy) * src_w + (x0 + x)) * 4u;
            const float peak = static_cast<float>(std::max({sp[0], sp[1], sp[2]}));
            float a = std::clamp((peak - min_floor) * inv_span, 0.0f, 1.0f);
            if (a < 0.02f) a = 0.0f;
            uint8_t* dp = out_rgba.data() + (static_cast<size_t>(y) * cw + x) * 4u;
            if (a > 0.0f) {
                const float inv_a = 1.0f / a;
                dp[0] = static_cast<uint8_t>(std::clamp(static_cast<float>(sp[0]) * inv_a + 0.5f, 0.0f, 255.0f));
                dp[1] = static_cast<uint8_t>(std::clamp(static_cast<float>(sp[1]) * inv_a + 0.5f, 0.0f, 255.0f));
                dp[2] = static_cast<uint8_t>(std::clamp(static_cast<float>(sp[2]) * inv_a + 0.5f, 0.0f, 255.0f));
                dp[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + 0.5f, 0.0f, 255.0f));
                if (dp[3] > 200u) ++lit_px;
            }
        }
    }
    if (lit_px < 100u) {
        out_rgba.clear();
        return false;
    }
    out_w = static_cast<int>(cw);
    out_h = static_cast<int>(ch);
    return true;
}

bool try_extract_nowload_04_logo(const fs::path& bnd_path, bool v_only,
                                 int& out_w, int& out_h, std::vector<uint8_t>& out_rgba)
{
    std::ifstream f(bnd_path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamoff sz = f.tellg();
    if (sz < 64 || sz > 4 * 1024 * 1024) return false;
    f.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) return false;

    /* BND3 container (big-endian PS3 flags=0x26): 1 zlib-compressed TPF payload at entry 0. */
    if (std::memcmp(buf.data(), "BND3", 4) != 0) return false;
    const uint32_t cnt = rd_be32(buf.data() + 16);
    if (cnt < 1u || cnt > 64u || buf.size() < 52u) return false;
    const uint32_t esz  = rd_be32(buf.data() + 36);
    const uint32_t eoff = rd_be32(buf.data() + 40);
    if (esz == 0u || static_cast<size_t>(eoff) + esz > buf.size()) return false;

    std::vector<uint8_t> tpf_bytes;
    const uint8_t* payload = buf.data() + eoff;
    size_t payload_sz = esz;
    if (esz >= 4u && std::memcmp(payload, "TPF\0", 4) != 0) {
        if (!inflate_zlib(payload, esz, &tpf_bytes, 4u * 1024u * 1024u)) return false;
        payload = tpf_bytes.data();
        payload_sz = tpf_bytes.size();
    }
    unsigned tw = 0, th = 0;
    std::vector<uint8_t> raw_rgba;
    if (!decode_tpf_rgba8(payload, payload_sz, tw, th, raw_rgba)) return false;
    if (tw != 1024u || th != 1024u) return false;

    /* High-res official ARMORED CORE V logo in nowload/tex/04_t.bnd (centered on V apex x=640):
     *   Full V + ARMORED CORE lockup: x=[414, 866) (452px), y=[152, 566) (414px)
     *   Standalone V emblem:          x=[456, 824) (368px), y=[152, 512) (360px) */
    if (v_only) {
        return key_white_logo_crop(raw_rgba.data(), tw, th, 456u, 152u, 824u, 512u, 28.0f, out_w, out_h, out_rgba);
    }
    return key_white_logo_crop(raw_rgba.data(), tw, th, 414u, 152u, 866u, 566u, 28.0f, out_w, out_h, out_rgba);
}

} // namespace

bool load_official_acv_logo_rgba8(bool v_only,
                                  int& out_w, int& out_h,
                                  std::vector<uint8_t>& out_rgba,
                                  const std::string& gamedata_root,
                                  const std::string& app_dir)
{
    out_w = 0;
    out_h = 0;
    out_rgba.clear();

    /* 1. Highest quality: official 452x414 logo inside USRDIR/lang/<lang>/nowload/tex/04_t.bnd */
    std::vector<fs::path> usrdirs;
    auto push_usr = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::is_directory(p, ec)) {
            for (const auto& ex : usrdirs) {
                if (ex == p) return;
            }
            usrdirs.push_back(p);
        }
    };
    const fs::path disc_usr = discover_acv_usrdir(gamedata_root, app_dir);
    if (!disc_usr.empty()) push_usr(disc_usr);
    for (const auto& img_root : discover_image_roots(gamedata_root)) {
        push_usr(img_root.parent_path());
    }

    static const char* const kLangs[] = { "en", "jp", "fr", "ge", "it", "sp", "kr", "cn" };
    for (const auto& udir : usrdirs) {
        for (const char* lang : kLangs) {
            const fs::path bnd = udir / "lang" / lang / "nowload" / "tex" / "04_t.bnd";
            std::error_code ec;
            if (fs::is_regular_file(bnd, ec) &&
                try_extract_nowload_04_logo(bnd, v_only, out_w, out_h, out_rgba)) {
                return true;
            }
        }
    }

    /* 2. Fallback: official 320x176 white-on-black ACV logo in PS3_GAME/ICON0.PNG or update ICON0.PNG */
#ifndef ACV_EMBLEM_TEX_NO_STBI
    std::vector<fs::path> icon_cands;
    auto push_icon = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::is_regular_file(p, ec)) {
            for (const auto& ex : icon_cands) {
                if (ex == p) return;
            }
            icon_cands.push_back(p);
        }
    };
    for (const auto& udir : usrdirs) {
        push_icon(udir.parent_path() / "ICON0.PNG");
        push_icon(udir / "saveicon" / "icon_gameprogress.png");
    }
    if (!gamedata_root.empty()) {
        const fs::path gd(reinterpret_cast<const char8_t*>(gamedata_root.c_str()));
        push_icon(gd / "dev_hdd0" / "game" / "BLUS30516" / "ICON0.PNG");
    }
    push_icon(fs::path("gamedata") / "dev_hdd0" / "game" / "BLUS30516" / "ICON0.PNG");

    for (const auto& ic : icon_cands) {
        std::ifstream f(ic, std::ios::binary | std::ios::ate);
        if (!f) continue;
        const std::streamoff sz = f.tellg();
        if (sz < 256 || sz > 2 * 1024 * 1024) continue;
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) continue;
        int iw = 0, ih = 0, ic_ch = 0;
        unsigned char* pix = stbi_load_from_memory(buf.data(), static_cast<int>(buf.size()), &iw, &ih, &ic_ch, 4);
        if (!pix) continue;
        bool ok = false;
        if (iw == 320 && ih == 176) {
            /* Strip the 1px outer grey border of PS3 ICON0.PNG */
            const unsigned x0 = v_only ? 84u : 64u;
            const unsigned x1 = v_only ? 236u : 256u;
            const unsigned y0 = 5u;
            const unsigned y1 = v_only ? 148u : 171u;
            ok = key_white_logo_crop(pix, static_cast<unsigned>(iw), static_cast<unsigned>(ih),
                                     x0, y0, x1, y1, 20.0f, out_w, out_h, out_rgba);
        }
        stbi_image_free(pix);
        if (ok) return true;
    }
#endif
    return false;
}

bool load_official_acvd_logo_rgba8(int& out_w, int& out_h,
                                   std::vector<uint8_t>& out_rgba,
                                   const std::string& acvd_gamedata_root,
                                   const std::string& app_dir)
{
    out_w = 0;
    out_h = 0;
    out_rgba.clear();

#ifndef ACV_EMBLEM_TEX_NO_STBI
    std::vector<fs::path> icon_cands;
    auto push_icon = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::is_regular_file(p, ec)) {
            for (const auto& ex : icon_cands) {
                if (ex == p) return;
            }
            icon_cands.push_back(p);
        }
    };

    const fs::path vd_usr = discover_acvd_usrdir(acvd_gamedata_root, app_dir);
    if (!vd_usr.empty()) {
        push_icon(vd_usr.parent_path() / "ICON0.PNG");
        push_icon(vd_usr / "saveicon" / "icon_gameprogress.png");
    }
    if (!acvd_gamedata_root.empty()) {
        const fs::path gd(reinterpret_cast<const char8_t*>(acvd_gamedata_root.c_str()));
        push_icon(gd / "dev_hdd0" / "game" / "BLUS31194" / "ICON0.PNG");
        push_icon(gd / "PS3_GAME" / "ICON0.PNG");
    }
    if (const char* env_dd = std::getenv("OVEREDV_DATA_DIR"); env_dd && env_dd[0]) {
        const fs::path dd(reinterpret_cast<const char8_t*>(env_dd));
        push_icon(dd / "acvd" / "gamedata" / "dev_hdd0" / "game" / "BLUS31194" / "ICON0.PNG");
        push_icon(dd / "acvd" / "gamedata" / "PS3_GAME" / "ICON0.PNG");
    }
    push_icon(fs::path("acvd") / "gamedata" / "dev_hdd0" / "game" / "BLUS31194" / "ICON0.PNG");
    push_icon(fs::path("acvd") / "gamedata" / "PS3_GAME" / "ICON0.PNG");

    for (const auto& ic : icon_cands) {
        std::ifstream f(ic, std::ios::binary | std::ios::ate);
        if (!f) continue;
        const std::streamoff sz = f.tellg();
        if (sz < 256 || sz > 2 * 1024 * 1024) continue;
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        if (!f.read(reinterpret_cast<char*>(buf.data()), sz)) continue;
        int iw = 0, ih = 0, ic_ch = 0;
        unsigned char* pix = stbi_load_from_memory(buf.data(), static_cast<int>(buf.size()), &iw, &ih, &ic_ch, 4);
        if (!pix) continue;
        bool ok = false;
        if (iw == 320 && ih == 176) {
            /* Strip the 1px outer grey border of PS3 BLUS31194 ICON0.PNG while preserving
             * the crimson V + white ARMORED CORE VERDICT DAY colors over transparency. */
            ok = key_color_logo_crop(pix, static_cast<unsigned>(iw), static_cast<unsigned>(ih),
                                     4u, 4u, 316u, 172u, 10.0f, out_w, out_h, out_rgba);
        }
        stbi_image_free(pix);
        if (ok) return true;
    }
#else
    (void)acvd_gamedata_root;
    (void)app_dir;
#endif
    return false;
}

} // namespace acv
