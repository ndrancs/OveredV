#include "acv_glyphs.h"
#include "acv_font.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#ifndef ACV_GLYPHS_UNIT_TEST
#  include "rsx_d3d12_backend.h"
#endif

namespace acv {

/* Exact 25-glyph s1_ps3.ccm UV cell layout in guest 256x128 coordinates (scaled 4x -> 1024x512). */
static constexpr GlyphCellRect kGlyphCells[25] = {
    /* Row 0 (y=0..24) */
    { 'a',   0,  0, 28, 24 }, /* D-Pad Up */
    { 'b',  29,  0, 28, 24 }, /* D-Pad Down */
    { 'c',  58,  0, 28, 24 }, /* D-Pad Left */
    { 'd',  87,  0, 28, 24 }, /* D-Pad Right */
    { 'e', 116,  0, 28, 24 }, /* Circle / B */
    { 'f', 145,  0, 28, 24 }, /* Cross / A */
    { 'g', 174,  0, 28, 24 }, /* Triangle / Y */
    { 'h', 203,  0, 28, 24 }, /* Square / X */
    /* Row 1 (y=25..49) */
    { 'i',   0, 25, 45, 24 }, /* R1 / RB */
    { 'j',  46, 25, 45, 24 }, /* R2 / RT */
    { 'k',  92, 25, 45, 24 }, /* L1 / LB */
    { 'l', 138, 25, 45, 24 }, /* L2 / LT */
    { 'm', 184, 25, 28, 24 }, /* R-Stick */
    { 'n', 213, 25, 28, 24 }, /* L-Stick */
    /* Row 2 (y=50..74) */
    { 'o',   0, 50, 45, 24 }, /* START */
    { 'p',  46, 50, 45, 24 }, /* SELECT */
    { 'q',  92, 50, 28, 24 }, /* R3 / RS */
    { 'r', 121, 50, 28, 24 }, /* L3 / LS */
    { 's', 150, 50, 64, 24 }, /* HOLD */
    { 't', 215, 50, 28, 24 }, /* Arrow Up */
    /* Row 3 (y=75..99) */
    { 'u',   0, 75, 28, 24 }, /* Arrow Down */
    { 'v',  29, 75, 28, 24 }, /* Arrow Left */
    { 'w',  58, 75, 28, 24 }, /* Arrow Right */
    { 'x',  87, 75, 28, 24 }, /* Minus */
    { 'y', 116, 75, 28, 24 }, /* Plus */
};

const GlyphCellRect* glyph_cell_table(size_t* out_count)
{
    if (out_count) *out_count = sizeof(kGlyphCells) / sizeof(kGlyphCells[0]);
    return kGlyphCells;
}

uint64_t glyph_fnv1a64(const uint8_t* data, size_t len)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < len; i++) {
        h ^= static_cast<uint64_t>(data[i]);
        h *= 0x100000001B3ull;
    }
    return h;
}

uint32_t glyph_fnv1a32_u32(uint32_t w)
{
    return (2166136261u ^ w) * 16777619u;
}

bool glyph_is_known_ps3_hash(uint64_t h64)
{
    /* Full 32,768-byte FNV-1a64 hashes of shipped s1_ps3*_0000 256x128 DXT5 sheets
     * (ACV en/intl, jp, fr, ge, it, sp + ACVD BLUS31194 font/s1_ps3). Zero copyrighted texture bytes stored. */
    switch (h64) {
    case 0xDAA7888F9DDDBA26ull: /* ACVD BLUS31194 font/s1_ps3 */
    case 0xDF5A28136934FF8Dull: /* font_international/s1_ps3 */
    case 0xF9102B2ED257D8EAull: /* font/s1_ps3 */
    case 0x1307A5EF765B876Bull: /* font_international/s1_ps3_fr */
    case 0x4D2603686F1EC3C0ull: /* font_international/s1_ps3_ge */
    case 0x59527377EEBAE77Dull: /* font_international/s1_ps3_it */
    case 0xE5F4C49E03F2CCDDull: /* font_international/s1_ps3_sp */
        return true;
    default:
        return false;
    }
}

const char* glyph_hold_label_for_hash(uint64_t ps3_hash64)
{
    switch (ps3_hash64) {
    case 0x1307A5EF765B876Bull: return "MAINT.";
    case 0x4D2603686F1EC3C0ull: return "HALTEN";
    case 0x59527377EEBAE77Dull: return "TIENI";
    case 0xE5F4C49E03F2CCDDull: return "MANT.";
    default:                    return "HOLD";
    }
}

GlyphScheme glyph_scheme_from_controller_name(const char* name)
{
    if (!name || !name[0]) return GlyphScheme::PlayStation;
    std::string lo;
    lo.reserve(64);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        lo.push_back(static_cast<char>(std::tolower(*p)));
    }
    if (lo.find("steam") != std::string::npos ||
        lo.find("valve") != std::string::npos ||
        lo.find("deck") != std::string::npos) {
        return GlyphScheme::SteamDeck;
    }
    if (lo.find("dualshock") != std::string::npos ||
        lo.find("dualsense") != std::string::npos ||
        lo.find("playstation") != std::string::npos ||
        lo.find("sony") != std::string::npos ||
        lo.find("ps3") != std::string::npos ||
        lo.find("ps4") != std::string::npos ||
        lo.find("ps5") != std::string::npos) {
        return GlyphScheme::PlayStation;
    }
    if (lo.find("xbox") != std::string::npos ||
        lo.find("x-box") != std::string::npos ||
        lo.find("xinput") != std::string::npos ||
        lo.find("microsoft") != std::string::npos ||
        lo.find("360") != std::string::npos ||
        lo.find("8bitdo") != std::string::npos) {
        return GlyphScheme::Xbox360;
    }
    return GlyphScheme::PlayStation;
}

void GlyphSchemeTracker::set_mode(GlyphMode mode)
{
    mode_ = mode;
}

void GlyphSchemeTracker::set_kbm_enabled(bool enabled)
{
    const bool was_enabled = kbm_enabled_;
    kbm_enabled_ = enabled;
    if (enabled && !was_enabled) {
        /* Explicit toggle ON in launcher/F1 switches back to KB+M immediately. */
        last_was_gamepad_ = false;
    }
}

void GlyphSchemeTracker::set_keys_out(bool keys_out)
{
    keys_out_ = keys_out;
}

void GlyphSchemeTracker::on_kbm_activity()
{
    if (kbm_enabled_ && !keys_out_) {
        last_was_gamepad_ = false;
    }
}

void GlyphSchemeTracker::on_gamepad_activity(GlyphScheme pad_scheme)
{
    if (pad_scheme != GlyphScheme::Kbm) {
        last_pad_scheme_ = pad_scheme;
    }
    last_was_gamepad_ = true;
}

GlyphScheme GlyphSchemeTracker::active_scheme() const
{
    if (mode_ == GlyphMode::Kbm) return GlyphScheme::Kbm;
    if (mode_ == GlyphMode::PlayStation) return GlyphScheme::PlayStation;
    if (mode_ == GlyphMode::Xbox360) return GlyphScheme::Xbox360;
    if (mode_ == GlyphMode::SteamDeck) return GlyphScheme::SteamDeck;
    if (!kbm_enabled_ || keys_out_) return last_pad_scheme_;
    return last_was_gamepad_ ? last_pad_scheme_ : GlyphScheme::Kbm;
}

/* ============================================================================
 * Clean-Room Procedural 1024x512 RGBA8 SDF Atlas Rasterizer
 * ============================================================================ */

namespace {

struct RGBA {
    float r, g, b, a;
};

struct RectI {
    int x0, y0, x1, y1; /* half-open safe drawing rect inside atlas */
    float cx() const { return 0.5f * static_cast<float>(x0 + x1); }
    float cy() const { return 0.5f * static_cast<float>(y0 + y1); }
    float w()  const { return static_cast<float>(x1 - x0); }
    float h()  const { return static_cast<float>(y1 - y0); }
};

inline RGBA rgba_u8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    return { r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f };
}

inline RGBA rgba_lerp(const RGBA& a, const RGBA& b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return {
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

inline float smoothstep(float e0, float e1, float x)
{
    if (e1 <= e0) return (x >= e1) ? 1.0f : 0.0f;
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* Analytical 2D signed distance functions (negative inside, positive outside). */
inline float sd_circle(float px, float py, float cx, float cy, float r)
{
    return std::hypot(px - cx, py - cy) - r;
}

inline float sd_round_box(float px, float py, float cx, float cy, float hx, float hy, float r)
{
    const float rr = std::min(r, std::min(hx, hy));
    const float qx = std::fabs(px - cx) - (hx - rr);
    const float qy = std::fabs(py - cy) - (hy - rr);
    const float out_len = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
    const float in_len  = std::min(std::max(qx, qy), 0.0f);
    return out_len + in_len - rr;
}

inline float sd_segment(float px, float py, float ax, float ay, float bx, float by)
{
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float d2 = bax * bax + bay * bay;
    const float h = (d2 > 1e-6f) ? std::clamp((pax * bax + pay * bay) / d2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(pax - bax * h, pay - bay * h);
}

inline float sd_triangle(float px, float py,
                         float x0, float y0, float x1, float y1, float x2, float y2)
{
    const float e0x = x1 - x0, e0y = y1 - y0;
    const float e1x = x2 - x1, e1y = y2 - y1;
    const float e2x = x0 - x2, e2y = y0 - y2;
    const float v0x = px - x0, v0y = py - y0;
    const float v1x = px - x1, v1y = py - y1;
    const float v2x = px - x2, v2y = py - y2;

    const float t0 = std::clamp((v0x * e0x + v0y * e0y) / std::max(1e-6f, e0x * e0x + e0y * e0y), 0.0f, 1.0f);
    const float t1 = std::clamp((v1x * e1x + v1y * e1y) / std::max(1e-6f, e1x * e1x + e1y * e1y), 0.0f, 1.0f);
    const float t2 = std::clamp((v2x * e2x + v2y * e2y) / std::max(1e-6f, e2x * e2x + e2y * e2y), 0.0f, 1.0f);

    const float pq0x = v0x - e0x * t0, pq0y = v0y - e0y * t0;
    const float pq1x = v1x - e1x * t1, pq1y = v1y - e1y * t1;
    const float pq2x = v2x - e2x * t2, pq2y = v2y - e2y * t2;

    const float s = (e0x * e2y - e0y * e2x >= 0.0f) ? 1.0f : -1.0f;
    const float d0 = pq0x * pq0x + pq0y * pq0y;
    const float d1 = pq1x * pq1x + pq1y * pq1y;
    const float d2 = pq2x * pq2x + pq2y * pq2y;
    const float s0 = s * (v0x * e0y - v0y * e0x);
    const float s1 = s * (v1x * e1y - v1y * e1x);
    const float s2 = s * (v2x * e2y - v2y * e2x);

    const float dmin = std::min(d0, std::min(d1, d2));
    const float smin = std::min(s0, std::min(s1, s2));
    return -std::sqrt(dmin) * ((smin >= 0.0f) ? 1.0f : -1.0f);
}

/* Smooth convex polygon / asymmetric pill helper for shoulder bumpers & triggers. */
inline float sd_shoulder_shape(float px, float py, float cx, float cy, float hx, float hy,
                               bool is_right, bool is_trigger)
{
    /* Slight ergonomic contour: outer corner has a wider radius on bumpers; triggers taper slightly. */
    float lx = (px - cx) * (is_right ? 1.0f : -1.0f);
    float ly = py - cy;
    if (is_trigger) {
        /* Wider rounded bottom / sculpted top lip like PS3/Xbox triggers. */
        const float taper = 1.0f + 0.07f * (ly / std::max(hy, 1.0f));
        lx /= taper;
        return sd_round_box(lx, ly, 0.0f, 0.0f, hx * 0.94f, hy, hy * 0.42f);
    }
    /* Bumper: arched outer top corner. */
    const float r = (lx > 0.0f && ly < 0.0f) ? (hy * 0.85f) : (hy * 0.36f);
    return sd_round_box(lx, ly, 0.0f, 0.0f, hx, hy * 0.86f, r);
}

struct AtlasCanvas {
    uint8_t* px = nullptr; /* width * height * 4 straight RGBA8 */
    int      width  = static_cast<int>(kGlyphAtlasW);
    int      height = static_cast<int>(kGlyphAtlasH);

    void blend_pixel(int x, int y, const RGBA& src, float cov = 1.0f)
    {
        if (x < 0 || y < 0 || x >= width || y >= height) return;
        const float sa = std::clamp(src.a * cov, 0.0f, 1.0f);
        if (sa <= 1e-4f) return;
        uint8_t* p = px + (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
        const float da = p[3] / 255.0f;
        const float out_a = sa + da * (1.0f - sa);
        if (out_a <= 1e-5f) {
            p[0] = p[1] = p[2] = p[3] = 0;
            return;
        }
        const float dr = p[0] / 255.0f;
        const float dg = p[1] / 255.0f;
        const float db = p[2] / 255.0f;
        const float or_ = (src.r * sa + dr * da * (1.0f - sa)) / out_a;
        const float og_ = (src.g * sa + dg * da * (1.0f - sa)) / out_a;
        const float ob_ = (src.b * sa + db * da * (1.0f - sa)) / out_a;
        p[0] = static_cast<uint8_t>(std::clamp(std::lround(or_ * 255.0f), 0l, 255l));
        p[1] = static_cast<uint8_t>(std::clamp(std::lround(og_ * 255.0f), 0l, 255l));
        p[2] = static_cast<uint8_t>(std::clamp(std::lround(ob_ * 255.0f), 0l, 255l));
        p[3] = static_cast<uint8_t>(std::clamp(std::lround(out_a * 255.0f), 0l, 255l));
    }

    template <typename Fn>
    void fill_sdf(const RectI& clip, Fn&& sdf_fn, const RGBA& top_col, const RGBA& bot_col,
                  float edge_aa = 1.15f)
    {
        const float inv_h = 1.0f / std::max(1.0f, clip.h());
        for (int y = clip.y0; y < clip.y1; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            const float t  = (py - static_cast<float>(clip.y0)) * inv_h;
            const RGBA col = rgba_lerp(top_col, bot_col, t);
            for (int x = clip.x0; x < clip.x1; ++x) {
                const float px_ = static_cast<float>(x) + 0.5f;
                const float d   = sdf_fn(px_, py);
                const float cov = 1.0f - smoothstep(-edge_aa * 0.5f, edge_aa * 0.5f, d);
                if (cov > 0.002f) blend_pixel(x, y, col, cov);
            }
        }
    }

    template <typename Fn>
    void stroke_sdf(const RectI& clip, Fn&& sdf_fn, float half_width, const RGBA& col,
                    float edge_aa = 1.15f)
    {
        for (int y = clip.y0; y < clip.y1; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = clip.x0; x < clip.x1; ++x) {
                const float px_ = static_cast<float>(x) + 0.5f;
                const float d   = std::fabs(sdf_fn(px_, py)) - half_width;
                const float cov = 1.0f - smoothstep(-edge_aa * 0.5f, edge_aa * 0.5f, d);
                if (cov > 0.002f) blend_pixel(x, y, col, cov);
            }
        }
    }

    /* Render a bevelled dark-slate tactical badge (outer shadow halo + body gradient + crisp rim). */
    template <typename Fn>
    void draw_badge(const RectI& clip, Fn&& sdf_fn,
                    const RGBA& body_top, const RGBA& body_bot,
                    const RGBA& rim_col, float rim_w = 2.6f,
                    float shadow_pad = 3.0f)
    {
        const float inv_h = 1.0f / std::max(1.0f, clip.h());
        const RGBA halo = rgba_u8(6, 8, 12, 232);
        const RGBA hi   = rgba_u8(255, 255, 255, 42);
        for (int y = clip.y0; y < clip.y1; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            const float t  = (py - static_cast<float>(clip.y0)) * inv_h;
            const RGBA body = rgba_lerp(body_top, body_bot, t);
            for (int x = clip.x0; x < clip.x1; ++x) {
                const float px_ = static_cast<float>(x) + 0.5f;
                const float d   = sdf_fn(px_, py);
                if (d > shadow_pad + 1.5f) continue;

                /* 1. Crisp outer dark halo for universal readability over bright HUDs. */
                const float halo_cov = 1.0f - smoothstep(shadow_pad - 1.5f, shadow_pad + 1.2f, d);
                if (halo_cov > 0.002f) blend_pixel(x, y, halo, halo_cov);

                /* 2. Body fill. */
                const float fill_cov = 1.0f - smoothstep(-0.6f, 0.6f, d);
                if (fill_cov > 0.002f) {
                    blend_pixel(x, y, body, fill_cov);
                    /* Subtle upper bevel gloss. */
                    if (t < 0.45f) {
                        const float gloss = (1.0f - t / 0.45f) * fill_cov * smoothstep(-6.0f, -1.5f, d);
                        if (gloss > 0.005f) blend_pixel(x, y, hi, gloss);
                    }
                }

                /* 3. Inner rim stroke. */
                const float rim_d = std::fabs(d + rim_w * 0.5f) - rim_w * 0.5f;
                const float rim_cov = 1.0f - smoothstep(-0.6f, 0.6f, rim_d);
                if (rim_cov > 0.002f) blend_pixel(x, y, rim_col, rim_cov);
            }
        }
    }
};

/* Sample Fira Sans Medium 32x32 SDF with bilinear interpolation (returns 0..1, 0.5 = edge). */
float sample_font_sdf(int glyph_idx, float u, float v)
{
    if (glyph_idx < 0 || glyph_idx >= ACV_FONT_GLYPH_COUNT) return 0.0f;
    const float fx = u * static_cast<float>(ACV_FONT_CELL_W) - 0.5f;
    const float fy = v * static_cast<float>(ACV_FONT_CELL_H) - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const uint8_t* g = g_acv_font_sdf[glyph_idx];
    auto at = [&](int x, int y) -> float {
        if (x < 0 || y < 0 || x >= ACV_FONT_CELL_W || y >= ACV_FONT_CELL_H) return 0.0f;
        return g[y * ACV_FONT_CELL_W + x] / 255.0f;
    };
    const float a = at(x0, y0) * (1.0f - tx) + at(x0 + 1, y0) * tx;
    const float b = at(x0, y0 + 1) * (1.0f - tx) + at(x0 + 1, y0 + 1) * tx;
    return a * (1.0f - ty) + b * ty;
}

float measure_sdf_text_w(const char* text, float scale, float tracking = 0.0f)
{
    if (!text || !text[0]) return 0.0f;
    float w = 0.0f;
    int count = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
        if (idx < 0 || idx >= ACV_FONT_GLYPH_COUNT) idx = 0;
        w += (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
        count++;
    }
    if (count > 1) w += tracking * static_cast<float>(count - 1);
    return w;
}

void draw_sdf_text(AtlasCanvas& cv, const RectI& clip, float cx, float cy,
                   const char* text, float max_w, float font_h_px,
                   const RGBA& col, float bold_bias = 0.035f, bool shadow = true)
{
    if (!text || !text[0]) return;
    float scale = font_h_px / static_cast<float>(ACV_FONT_H);
    const float tracking = 0.5f * scale;
    const float raw_w = measure_sdf_text_w(text, scale, tracking);
    if (raw_w > max_w && raw_w > 1e-3f) {
        scale *= (max_w / raw_w);
    }
    const float total_w = measure_sdf_text_w(text, scale, tracking);
    const float cell_px = (static_cast<float>(ACV_FONT_CELL_W) / static_cast<float>(ACV_FONT_INNER))
                        * static_cast<float>(ACV_FONT_H) * scale;
    const float pad_px  = (static_cast<float>(ACV_FONT_PAD) / static_cast<float>(ACV_FONT_INNER))
                        * static_cast<float>(ACV_FONT_H) * scale;
    /* Cap-height optical centering: nominal 16px box has cap center slightly below midpoint. */
    const float top_y   = cy - 0.5f * (static_cast<float>(ACV_FONT_H) * scale) - 0.06f * (static_cast<float>(ACV_FONT_H) * scale);

    /* Analytical anti-aliasing half-width in SDF 0..1 units (spread = +-6 texels at 32px cell). */
    const float texels_per_px = static_cast<float>(ACV_FONT_CELL_W) / std::max(1.0f, cell_px);
    const float aa = std::clamp(0.65f * texels_per_px / (2.0f * ACV_FONT_SDF_SPREAD), 0.012f, 0.14f);
    const float edge = 0.5f - bold_bias;
    const RGBA sh_col = rgba_u8(6, 8, 12, 225);

    auto draw_pass = [&](float ox, float oy, const RGBA& c, float extra_bias) {
        float pen_x = cx - 0.5f * total_w + ox;
        const float gy0 = top_y - pad_px + oy;
        const float gy1 = gy0 + cell_px;
        const int iy0 = std::max(clip.y0, static_cast<int>(std::floor(gy0)));
        const int iy1 = std::min(clip.y1, static_cast<int>(std::ceil(gy1)));
        const float e = edge - extra_bias;

        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
            int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_GLYPH_COUNT) idx = 0;
            const float adv = (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
            if (idx > 0) {
                const float xoff = (static_cast<float>(g_acv_font_xoff16[idx]) / 16.0f) * scale;
                const float gx0 = pen_x - xoff;
                const float gx1 = gx0 + cell_px;
                const int ix0 = std::max(clip.x0, static_cast<int>(std::floor(gx0)));
                const int ix1 = std::min(clip.x1, static_cast<int>(std::ceil(gx1)));
                for (int y = iy0; y < iy1; ++y) {
                    const float v = (static_cast<float>(y) + 0.5f - gy0) / cell_px;
                    for (int x = ix0; x < ix1; ++x) {
                        const float u = (static_cast<float>(x) + 0.5f - gx0) / cell_px;
                        const float sd = sample_font_sdf(idx, u, v);
                        const float cov = smoothstep(e - aa, e + aa, sd);
                        if (cov > 0.002f) cv.blend_pixel(x, y, c, cov);
                    }
                }
            }
            pen_x += adv + tracking;
        }
    };

    if (shadow) draw_pass(0.0f, 1.8f, sh_col, 0.045f);
    draw_pass(0.0f, 0.0f, col, 0.0f);
}

/* Crisp directional arrow icon (dir: 0=Up, 1=Down, 2=Left, 3=Right). */
void draw_vector_arrow(AtlasCanvas& cv, const RectI& clip, float cx, float cy,
                       float radius, int dir, const RGBA& col, bool with_halo)
{
    auto arrow_sdf = [&](float px, float py) -> float {
        const float lx = px - cx, ly = py - cy;
        float rx = 0.0f, ry = 0.0f;
        /* Inverse rotation maps point into canonical Up-pointing arrow space. */
        switch (dir) {
        case 0: rx =  lx; ry =  ly; break;
        case 1: rx = -lx; ry = -ly; break;
        case 2: rx = -ly; ry =  lx; break;
        default: rx =  ly; ry = -lx; break;
        }
        /* Arrowhead triangle (pointing -Y) + stem box. */
        const float head = sd_triangle(rx, ry,
                                       0.0f, -radius,
                                       -radius * 0.80f, -radius * 0.06f,
                                        radius * 0.80f, -radius * 0.06f);
        const float stem = sd_round_box(rx, ry, 0.0f, radius * 0.38f,
                                        radius * 0.28f, radius * 0.56f, 2.2f);
        return std::min(head, stem);
    };

    if (with_halo) {
        cv.fill_sdf(clip, [&](float x, float y) { return arrow_sdf(x, y) - 3.6f; },
                    rgba_u8(6, 8, 12, 238), rgba_u8(6, 8, 12, 238), 1.4f);
    }
    cv.fill_sdf(clip, arrow_sdf, col, rgba_lerp(col, rgba_u8(190, 200, 215), 0.18f), 1.1f);
}

/* Sculpted 4-way D-pad with one arm highlighted (dir: 0=Up, 1=Down, 2=Left, 3=Right). */
void draw_dpad_icon(AtlasCanvas& cv, const RectI& clip, int dir, GlyphScheme scheme)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float arm_len = std::min(clip.w(), clip.h()) * 0.43f;
    const float arm_w   = arm_len * 0.34f;
    const float r       = (scheme == GlyphScheme::Xbox360) ? 5.0f : 4.0f;

    auto cross_sdf = [&](float x, float y) -> float {
        const float hbar = sd_round_box(x, y, cx, cy, arm_len, arm_w, r);
        const float vbar = sd_round_box(x, y, cx, cy, arm_w, arm_len, r);
        return std::min(hbar, vbar);
    };

    const RGBA base_top = (scheme == GlyphScheme::SteamDeck) ? rgba_u8(52, 57, 66) : rgba_u8(54, 60, 72);
    const RGBA base_bot = rgba_u8(24, 28, 35);
    const RGBA rim_col  = rgba_u8(120, 130, 145, 220);
    cv.draw_badge(clip, cross_sdf, base_top, base_bot, rim_col, 2.4f, 3.2f);

    /* Subtle dark recessed pivot dimple in center. */
    cv.fill_sdf(clip, [&](float x, float y) { return sd_circle(x, y, cx, cy, arm_w * 0.45f); },
                rgba_u8(14, 17, 22, 200), rgba_u8(32, 37, 45, 200));

    /* Glowing highlighted directional arm. */
    const float ax = (dir == 2) ? (cx - arm_len * 0.56f) : (dir == 3) ? (cx + arm_len * 0.56f) : cx;
    const float ay = (dir == 0) ? (cy - arm_len * 0.56f) : (dir == 1) ? (cy + arm_len * 0.56f) : cy;
    const float hx = (dir == 2 || dir == 3) ? (arm_len * 0.41f) : (arm_w * 0.78f);
    const float hy = (dir == 0 || dir == 1) ? (arm_len * 0.41f) : (arm_w * 0.78f);
    const RGBA lit_top = (scheme == GlyphScheme::Xbox360) ? rgba_u8(130, 240, 145)
                       : (scheme == GlyphScheme::SteamDeck) ? rgba_u8(250, 252, 255)
                                                            : rgba_u8(255, 198, 92);
    const RGBA lit_bot = (scheme == GlyphScheme::Xbox360) ? rgba_u8(70, 200, 90)
                       : (scheme == GlyphScheme::SteamDeck) ? rgba_u8(200, 212, 228)
                                                            : rgba_u8(235, 136, 40);
    cv.fill_sdf(clip, [&](float x, float y) { return sd_round_box(x, y, ax, ay, hx, hy, 4.0f); },
                lit_top, lit_bot, 1.1f);
}

/* Face buttons: button_idx 0=Circle/B, 1=Cross/A, 2=Triangle/Y, 3=Square/X. */
void draw_face_button(AtlasCanvas& cv, const RectI& clip, int button_idx, GlyphScheme scheme)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float rad = std::min(clip.w(), clip.h()) * 0.43f;
    auto disc_sdf = [&](float x, float y) { return sd_circle(x, y, cx, cy, rad); };

    RGBA accent = rgba_u8(240, 244, 250);
    if (scheme == GlyphScheme::PlayStation) {
        static const RGBA kPs[4] = {
            rgba_u8(255,  94, 108), /* Circle: coral red */
            rgba_u8(110, 174, 255), /* Cross: electric blue */
            rgba_u8( 68, 224, 172), /* Triangle: mint green */
            rgba_u8(236, 126, 216), /* Square: rose magenta */
        };
        accent = kPs[button_idx & 3];
        const RGBA rim = rgba_lerp(rgba_u8(150, 160, 176), accent, 0.35f);
        cv.draw_badge(clip, disc_sdf, rgba_u8(46, 52, 64), rgba_u8(18, 22, 29), rim, 2.8f, 3.2f);

        const float sw = rad * 0.145f; /* crisp thick vector stroke */
        const RGBA sh  = rgba_u8(6, 8, 12, 210);
        if (button_idx == 0) { /* Circle */
            const float rr = rad * 0.54f;
            cv.stroke_sdf(clip, [&](float x, float y) { return sd_circle(x, y, cx, cy + 1.6f, rr); }, sw + 0.5f, sh);
            cv.stroke_sdf(clip, [&](float x, float y) { return sd_circle(x, y, cx, cy, rr); }, sw, accent);
        } else if (button_idx == 1) { /* Cross */
            const float d = rad * 0.48f;
            auto x_sdf = [&](float x, float y, float oy) {
                return std::min(sd_segment(x, y, cx - d, cy - d + oy, cx + d, cy + d + oy),
                                sd_segment(x, y, cx + d, cy - d + oy, cx - d, cy + d + oy));
            };
            cv.fill_sdf(clip, [&](float x, float y) { return x_sdf(x, y, 1.6f) - (sw + 0.5f); }, sh, sh);
            cv.fill_sdf(clip, [&](float x, float y) { return x_sdf(x, y, 0.0f) - sw; }, accent, accent);
        } else if (button_idx == 2) { /* Triangle */
            const float tr = rad * 0.58f;
            const float y_off = rad * 0.06f;
            const float ax = cx,                 ay = cy - tr + y_off;
            const float bx = cx - tr * 0.866025f, by = cy + tr * 0.50f + y_off;
            const float dx = cx + tr * 0.866025f, dy = cy + tr * 0.50f + y_off;
            auto tri_edge = [&](float x, float y, float oy) {
                return std::min(sd_segment(x, y, ax, ay + oy, bx, by + oy),
                       std::min(sd_segment(x, y, bx, by + oy, dx, dy + oy),
                                sd_segment(x, y, dx, dy + oy, ax, ay + oy)));
            };
            cv.fill_sdf(clip, [&](float x, float y) { return tri_edge(x, y, 1.6f) - (sw + 0.4f); }, sh, sh);
            cv.fill_sdf(clip, [&](float x, float y) { return tri_edge(x, y, 0.0f) - (sw * 0.92f); }, accent, accent);
        } else { /* Square */
            const float hs = rad * 0.46f;
            cv.stroke_sdf(clip, [&](float x, float y) { return sd_round_box(x, y, cx, cy + 1.6f, hs, hs, 2.2f); }, sw + 0.4f, sh);
            cv.stroke_sdf(clip, [&](float x, float y) { return sd_round_box(x, y, cx, cy, hs, hs, 2.2f); }, sw * 0.94f, accent);
        }
        return;
    }

    static const char* kXboxLetters[4] = { "B", "A", "Y", "X" };
    if (scheme == GlyphScheme::Xbox360) {
        static const RGBA kXb[4] = {
            rgba_u8(245,  76,  76), /* B: red */
            rgba_u8( 84, 224, 102), /* A: green */
            rgba_u8(250, 206,  54), /* Y: amber yellow */
            rgba_u8( 82, 174, 255), /* X: sky blue */
        };
        accent = kXb[button_idx & 3];
        const RGBA rim = rgba_lerp(accent, rgba_u8(255, 255, 255), 0.18f);
        const RGBA body_t = rgba_lerp(rgba_u8(46, 52, 62), accent, 0.18f);
        const RGBA body_b = rgba_lerp(rgba_u8(16, 20, 26), accent, 0.08f);
        cv.draw_badge(clip, disc_sdf, body_t, body_b, rim, 3.0f, 3.2f);
        draw_sdf_text(cv, clip, cx, cy, kXboxLetters[button_idx & 3], rad * 1.25f, rad * 1.28f, accent, 0.065f, true);
    } else {
        /* Steam Deck: sleek matte dark charcoal disc with crisp white hardware legends. */
        cv.draw_badge(clip, disc_sdf, rgba_u8(48, 53, 61), rgba_u8(20, 23, 28),
                      rgba_u8(178, 186, 198, 235), 2.8f, 3.2f);
        draw_sdf_text(cv, clip, cx, cy, kXboxLetters[button_idx & 3], rad * 1.25f, rad * 1.26f,
                      rgba_u8(248, 250, 255), 0.055f, true);
    }
}

void draw_shoulder_icon(AtlasCanvas& cv, const RectI& clip, const char* label,
                        bool is_right, bool is_trigger, GlyphScheme scheme)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float hx = clip.w() * 0.44f;
    const float hy = clip.h() * 0.40f;
    auto sdf = [&](float x, float y) {
        return sd_shoulder_shape(x, y, cx, cy, hx, hy, is_right, is_trigger);
    };
    const RGBA top_c = is_trigger ? rgba_u8(62, 68, 80) : rgba_u8(54, 60, 72);
    const RGBA bot_c = rgba_u8(22, 26, 33);
    const RGBA rim_c = (scheme == GlyphScheme::Xbox360 && is_trigger)
                     ? rgba_u8(196, 208, 224)
                     : rgba_u8(170, 180, 195);
    cv.draw_badge(clip, sdf, top_c, bot_c, rim_c, 2.8f, 3.2f);
    draw_sdf_text(cv, clip, cx, cy, label, hx * 1.55f, hy * 1.22f, rgba_u8(248, 250, 255), 0.055f, true);
}

void draw_stick_icon(AtlasCanvas& cv, const RectI& clip, const char* label, bool clicked, GlyphScheme scheme)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float rad = std::min(clip.w(), clip.h()) * 0.42f;
    const RGBA accent = clicked
                      ? ((scheme == GlyphScheme::SteamDeck) ? rgba_u8(120, 210, 255) : rgba_u8(255, 168, 66))
                      : rgba_u8(178, 188, 204);

    /* Outer rubber stick dome. */
    cv.draw_badge(clip, [&](float x, float y) { return sd_circle(x, y, cx, cy, rad); },
                  rgba_u8(52, 58, 68), rgba_u8(20, 24, 30), accent, clicked ? 3.2f : 2.6f, 3.0f);
    /* Recessed inner cap ring. */
    cv.stroke_sdf(clip, [&](float x, float y) { return sd_circle(x, y, cx, cy, rad * 0.72f); },
                  1.5f, rgba_u8(255, 255, 255, 48));

    if (clicked) {
        /* Crisp downward click chevron at bottom of rim. */
        const float ch_y = cy + rad * 0.76f;
        cv.fill_sdf(clip, [&](float x, float y) {
            return std::min(sd_segment(x, y, cx - 9.0f, ch_y - 5.0f, cx, ch_y + 2.0f),
                            sd_segment(x, y, cx + 9.0f, ch_y - 5.0f, cx, ch_y + 2.0f)) - 2.3f;
        }, accent, accent);
    }
    draw_sdf_text(cv, clip, cx, cy - (clicked ? 3.0f : 0.0f), label,
                  rad * 1.30f, rad * (std::strlen(label) > 1 ? 0.92f : 1.15f),
                  clicked ? accent : rgba_u8(248, 250, 255), 0.055f, true);
}

void draw_start_select_icon(AtlasCanvas& cv, const RectI& clip, bool is_start, GlyphScheme scheme)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float hx = clip.w() * 0.44f;
    const float hy = clip.h() * 0.34f;
    const RGBA top_c = rgba_u8(54, 60, 72);
    const RGBA bot_c = rgba_u8(22, 26, 33);
    const RGBA rim_c = rgba_u8(178, 188, 202);
    auto pill = [&](float x, float y) { return sd_round_box(x, y, cx, cy, hx, hy, hy * 0.85f); };
    cv.draw_badge(clip, pill, top_c, bot_c, rim_c, 2.6f, 3.0f);

    if (scheme == GlyphScheme::SteamDeck) {
        const RGBA white = rgba_u8(248, 250, 255);
        if (is_start) {
            /* Valve Menu icon (three crisp horizontal bars). */
            for (int k = -1; k <= 1; ++k) {
                const float by = cy + static_cast<float>(k) * 11.5f;
                cv.fill_sdf(clip, [&](float x, float y) {
                    return sd_round_box(x, y, cx, by, 22.0f, 3.0f, 1.8f);
                }, white, white);
            }
        } else {
            /* Valve View icon (two crisp overlapping rounded windows). */
            cv.stroke_sdf(clip, [&](float x, float y) {
                return sd_round_box(x, y, cx - 7.0f, cy - 5.0f, 14.0f, 10.0f, 2.5f);
            }, 2.4f, rgba_u8(190, 202, 218));
            cv.fill_sdf(clip, [&](float x, float y) {
                return sd_round_box(x, y, cx + 6.0f, cy + 5.0f, 14.0f, 10.0f, 2.5f);
            }, rgba_u8(28, 33, 42), rgba_u8(20, 24, 30));
            cv.stroke_sdf(clip, [&](float x, float y) {
                return sd_round_box(x, y, cx + 6.0f, cy + 5.0f, 14.0f, 10.0f, 2.5f);
            }, 2.4f, white);
        }
        return;
    }

    const char* txt = is_start ? "START" : (scheme == GlyphScheme::Xbox360 ? "BACK" : "SELECT");
    draw_sdf_text(cv, clip, cx, cy, txt, hx * 1.66f, hy * 1.15f, rgba_u8(248, 250, 255), 0.045f, true);
}

/* Sculpted mechanical keycap for Dynamic KB+M prompts. */
void draw_keycap(AtlasCanvas& cv, const RectI& clip, const char* label,
                 bool accent_orange = false, int arrow_dir = -1)
{
    const float cx = clip.cx(), cy = clip.cy();
    const bool wide_cell = clip.w() > clip.h() * 1.35f;
    const size_t len = (label && label[0]) ? std::strlen(label) : 1u;
    const float hx = wide_cell ? (len <= 2 ? 48.0f : 68.0f) : 42.0f;
    const float hy = 36.0f;
    const RGBA rim = accent_orange ? rgba_u8(255, 168, 72) : rgba_u8(186, 196, 212);
    const RGBA outer_top = rgba_u8(44, 50, 62);
    const RGBA outer_bot = rgba_u8(18, 21, 28);

    /* Outer keycap housing. */
    cv.draw_badge(clip, [&](float x, float y) {
        return sd_round_box(x, y, cx, cy, hx, hy, 11.0f);
    }, outer_top, outer_bot, rim, 2.6f, 3.2f);

    /* Raised inner sculpted top face (classic keycap dish). */
    const float ihx = std::max(4.0f, hx - 7.0f);
    const float ihy = std::max(4.0f, hy - 7.5f);
    cv.fill_sdf(clip, [&](float x, float y) {
        return sd_round_box(x, y, cx, cy - 2.0f, ihx, ihy, 7.0f);
    }, rgba_u8(60, 67, 80, 215), rgba_u8(34, 39, 48, 215), 1.2f);

    if (arrow_dir >= 0) {
        draw_vector_arrow(cv, clip, cx, cy - 2.0f, std::min(ihx, ihy) * 0.72f,
                          arrow_dir, rgba_u8(250, 252, 255), false);
    } else if (label && label[0]) {
        const size_t len = std::strlen(label);
        const float want_h = (len <= 1) ? (ihy * 1.48f)
                           : (len == 2) ? (ihy * 1.24f)
                           : (len == 3) ? (ihy * 1.06f)
                                        : (ihy * 0.90f);
        draw_sdf_text(cv, clip, cx, cy - 2.0f, label, ihx * 1.78f, want_h,
                      accent_orange ? rgba_u8(255, 224, 178) : rgba_u8(250, 252, 255),
                      0.048f, true);
    }
}

/* Ergonomic mouse silhouette (highlight: 0=move/look, 1=LMB, 2=RMB, 3=MMB, 4=M4, 5=M5). */
void draw_mouse_icon(AtlasCanvas& cv, const RectI& clip, int highlight)
{
    const float cx = clip.cx(), cy = clip.cy();
    const bool wide_cell = clip.w() > clip.h() * 1.35f;
    const float mx = wide_cell ? (cx - 42.0f) : cx;
    const float my = cy;
    const float mh = clip.h() * 0.42f;
    const float mw = mh * 0.70f;
    const float split_y = my - mh * 0.08f;

    auto body_sdf = [&](float x, float y) {
        return sd_round_box(x, y, mx, my, mw, mh, mw * 0.88f);
    };
    const RGBA orange_t = rgba_u8(255, 172, 74);
    const RGBA orange_b = rgba_u8(232, 114, 24);

    cv.draw_badge(clip, body_sdf, rgba_u8(54, 60, 72), rgba_u8(22, 26, 33),
                  rgba_u8(190, 200, 214), 2.6f, 3.2f);

    /* Highlighted button quadrant (LMB / RMB) clipped cleanly inside the mouse body. */
    if (highlight == 1 || highlight == 2) {
        const bool is_left = (highlight == 1);
        cv.fill_sdf(clip, [&](float x, float y) {
            const float bd = body_sdf(x, y) + 2.6f;
            const float side = is_left ? (x - (mx - 1.5f)) : ((mx + 1.5f) - x);
            const float top  = y - split_y;
            return std::max(bd, std::max(side, top));
        }, orange_t, orange_b, 1.1f);
    }

    /* Button seam lines (horizontal + top center split). */
    const RGBA seam = rgba_u8(14, 17, 22, 225);
    cv.fill_sdf(clip, [&](float x, float y) {
        const float bd = body_sdf(x, y) + 2.4f;
        const float hline = sd_segment(x, y, mx - mw, split_y, mx + mw, split_y) - 1.4f;
        const float vline = sd_segment(x, y, mx, my - mh, mx, split_y) - 1.4f;
        return std::max(bd, std::min(hline, vline));
    }, seam, seam);

    /* Scroll wheel pill. */
    const float wy = my - mh * 0.44f;
    cv.fill_sdf(clip, [&](float x, float y) {
        return sd_round_box(x, y, mx, wy, 4.2f, 9.0f, 3.8f);
    }, (highlight == 3) ? orange_t : rgba_u8(215, 224, 236),
       (highlight == 3) ? orange_b : rgba_u8(130, 140, 155));

    /* Side thumb buttons M4/M5 glowing on left flank. */
    if (highlight == 4 || highlight == 5) {
        const float sy = (highlight == 4) ? (my + 2.0f) : (my - 14.0f);
        cv.fill_sdf(clip, [&](float x, float y) {
            return sd_round_box(x, y, mx - mw - 1.5f, sy, 4.5f, 8.5f, 3.0f);
        }, orange_t, orange_b);
    }

    /* Mouse-look bidirectional movement arrows when highlight == 0. */
    if (highlight == 0) {
        const RGBA cyan = rgba_u8(120, 216, 255);
        const float ay = my + mh * 0.40f;
        draw_vector_arrow(cv, clip, mx - 11.0f, ay, 7.5f, 2, cyan, false);
        draw_vector_arrow(cv, clip, mx + 11.0f, ay, 7.5f, 3, cyan, false);
    }

    /* Wide cells (L1/R1/L2/R2) also show a razor-sharp dark-backed pill label beside the mouse icon! */
    if (wide_cell) {
        const char* tag = (highlight == 1) ? "LMB"
                        : (highlight == 2) ? "RMB"
                        : (highlight == 3) ? "MMB"
                        : (highlight == 4) ? "M4"
                        : (highlight == 5) ? "M5" : "MSE";
        const float tx = cx + 28.0f;
        cv.draw_badge(clip, [&](float x, float y) {
            return sd_round_box(x, y, tx, cy, 40.0f, 22.0f, 9.0f);
        }, rgba_u8(44, 34, 22), rgba_u8(18, 16, 20), rgba_u8(255, 166, 72, 235), 2.2f, 2.8f);
        draw_sdf_text(cv, clip, tx, cy, tag, 68.0f, 27.0f,
                      rgba_u8(255, 226, 174), 0.055f, true);
    }
}

/* Compact 2-row 4-key cluster (e.g. W over A S D, or I over J K L) for Left/Right Stick. */
void draw_stick_key_cluster(AtlasCanvas& cv, const RectI& clip,
                            const std::string& ku, const std::string& kl,
                            const std::string& kd, const std::string& kr)
{
    const float cx = clip.cx(), cy = clip.cy();
    const bool single_chars = (ku.size() == 1 && kl.size() == 1 && kd.size() == 1 && kr.size() == 1);
    if (!single_chars) {
        draw_keycap(cv, clip, "MOVE", false, -1);
        return;
    }
    const float kw = 28.0f, kh = 32.0f, gap = 4.0f;
    const float top_y = cy - kh * 0.5f - gap * 0.5f;
    const float bot_y = cy + kh * 0.5f + gap * 0.5f;

    auto draw_mini = [&](float x, float y, char ch) {
        const float hx = kw * 0.5f, hy = kh * 0.5f;
        cv.draw_badge(clip, [&](float px, float py) {
            return sd_round_box(px, py, x, y, hx, hy, 5.5f);
        }, rgba_u8(58, 65, 78), rgba_u8(24, 28, 36), rgba_u8(186, 196, 212), 2.0f, 2.2f);
        char s[2] = { static_cast<char>(std::toupper(static_cast<unsigned char>(ch))), '\0' };
        draw_sdf_text(cv, clip, x, y, s, kw * 0.78f, 22.0f, rgba_u8(250, 252, 255), 0.05f, true);
    };

    draw_mini(cx, top_y, ku[0]);
    draw_mini(cx - kw - gap, bot_y, kl[0]);
    draw_mini(cx, bot_y, kd[0]);
    draw_mini(cx + kw + gap, bot_y, kr[0]);
}

/* Parse primary token for target from a PAD_KEYS or PAD_MAP list.
 * Matches cellPad.c pad_next_pair delimiters (comma, semicolon, whitespace) and
 * strips optional leading "menu:" prefix from PAD_KEYS alternatives. */
std::string parse_csv_binding(const char* list, const char* target, bool strip_alts)
{
    if (!list || !list[0] || !target || !target[0]) return {};
    const std::string s(list);
    std::string want(target);
    for (char& c : want) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    auto is_delim = [](char c) {
        return c == ',' || c == ';' || std::isspace(static_cast<unsigned char>(c)) != 0;
    };

    size_t pos = 0;
    std::string found;
    while (pos < s.size()) {
        while (pos < s.size() && is_delim(s[pos])) ++pos;
        if (pos >= s.size()) break;
        size_t end = pos;
        while (end < s.size() && !is_delim(s[end])) ++end;
        const size_t eq = s.find('=', pos);
        if (eq != std::string::npos && eq < end && eq > pos && eq + 1 < end) {
            std::string k = s.substr(pos, eq - pos);
            std::string v = s.substr(eq + 1, end - (eq + 1));
            for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (k == want && !v.empty()) {
                if (strip_alts) {
                    /* Pick first non-menu alternative if present, else first alternative stripped of menu:. */
                    std::string first_any;
                    std::string first_non_menu;
                    size_t ap = 0;
                    while (ap <= v.size()) {
                        size_t bar = v.find('|', ap);
                        if (bar == std::string::npos) bar = v.size();
                        std::string alt = v.substr(ap, bar - ap);
                        bool is_menu = false;
                        if (alt.size() > 5u && alt.compare(0, 5, "menu:") == 0) {
                            is_menu = true;
                            alt.erase(0, 5);
                        }
                        if (!alt.empty()) {
                            if (first_any.empty()) first_any = alt;
                            if (!is_menu && first_non_menu.empty()) first_non_menu = alt;
                        }
                        if (bar >= v.size()) break;
                        ap = bar + 1;
                    }
                    found = !first_non_menu.empty() ? first_non_menu : first_any;
                } else {
                    found = v;
                }
            }
        }
        pos = end;
    }
    return found;
}

bool is_canonical_pad_button(const std::string& name)
{
    static const char* kBtns[16] = {
        "select", "l3", "r3", "start",
        "up", "right", "down", "left",
        "l2", "r2", "l1", "r1",
        "triangle", "circle", "cross", "square"
    };
    for (const char* b : kBtns) {
        if (name == b) return true;
    }
    return false;
}

int mouse_highlight_for_token(const std::string& tok)
{
    if (tok == "mouse1" || tok == "lmb") return 1;
    if (tok == "mouse2" || tok == "rmb") return 2;
    if (tok == "mouse3" || tok == "mmb") return 3;
    if (tok == "mouse4" || tok == "m4")  return 4;
    if (tok == "mouse5" || tok == "m5")  return 5;
    return 0;
}

int arrow_dir_for_token(const std::string& tok)
{
    if (tok == "up")    return 0;
    if (tok == "down")  return 1;
    if (tok == "left")  return 2;
    if (tok == "right") return 3;
    return -1;
}

std::string keycap_short_label(const std::string& tok, bool wide_cell)
{
    if (tok.empty()) return "?";
    /* Handle chord bindings (e.g. shift+mouse1 -> S+M1, lctrl+r -> C+R, alt+space -> A+SPC). */
    const size_t plus = tok.find('+');
    if (plus != std::string::npos && plus > 0 && plus + 1 < tok.size()) {
        const std::string mod = tok.substr(0, plus);
        const std::string key = tok.substr(plus + 1);
        std::string mshort;
        if (mod == "shift" || mod == "lshift" || mod == "rshift") mshort = "S";
        else if (mod == "ctrl" || mod == "lctrl" || mod == "rctrl") mshort = "C";
        else if (mod == "alt" || mod == "lalt" || mod == "ralt") mshort = "A";
        else mshort = keycap_short_label(mod, false).substr(0, 1);

        std::string kshort;
        if (key == "mouse1" || key == "lmb") kshort = "M1";
        else if (key == "mouse2" || key == "rmb") kshort = "M2";
        else if (key == "mouse3" || key == "mmb") kshort = "M3";
        else if (key == "mouse4" || key == "m4")  kshort = "M4";
        else if (key == "mouse5" || key == "m5")  kshort = "M5";
        else if (key == "wheelup")   kshort = "WU";
        else if (key == "wheeldown") kshort = "WD";
        else kshort = keycap_short_label(key, false);

        std::string out = mshort + "+" + kshort;
        const size_t max_len = wide_cell ? 6u : 5u;
        if (out.size() > max_len) out.resize(max_len);
        return out;
    }
    if (tok == "wheelup")   return wide_cell ? "WHL UP" : "WHLU";
    if (tok == "wheeldown") return wide_cell ? "WHL DN" : "WHLD";
    if (tok == "space")     return wide_cell ? "SPACE" : "SPC";
    if (tok == "enter" || tok == "return") return wide_cell ? "ENTER" : "ENT";
    if (tok == "backspace") return "BKSP";
    if (tok == "escape" || tok == "esc") return "ESC";
    if (tok == "tab")       return "TAB";
    if (tok == "lshift")    return wide_cell ? "LSHIFT" : "SHF";
    if (tok == "rshift")    return wide_cell ? "RSHIFT" : "RSHF";
    if (tok == "shift")     return wide_cell ? "SHIFT" : "SHF";
    if (tok == "lctrl")     return wide_cell ? "LCTRL" : "CTL";
    if (tok == "rctrl")     return wide_cell ? "RCTRL" : "RCTL";
    if (tok == "ctrl")      return wide_cell ? "CTRL" : "CTL";
    if (tok == "lalt")      return wide_cell ? "LALT" : "ALT";
    if (tok == "ralt")      return wide_cell ? "RALT" : "ALT";
    if (tok == "alt")       return "ALT";
    if (tok == "capslock")  return "CAPS";
    if (tok == "insert")    return "INS";
    if (tok == "delete")    return "DEL";
    if (tok == "home")      return "HOME";
    if (tok == "end")       return "END";
    if (tok == "pageup")    return "PGUP";
    if (tok == "pagedown")  return "PGDN";
    if (tok == "minus")     return "-";
    if (tok == "equals")    return "=";
    if (tok == "lbracket")  return "[";
    if (tok == "rbracket")  return "]";
    if (tok == "semicolon") return ";";
    if (tok == "apostrophe")return "'";
    if (tok == "comma")     return ",";
    if (tok == "period")    return ".";
    if (tok == "slash")     return "/";
    if (tok == "backslash") return "\\";
    if (tok == "grave")     return "`";

    std::string up = tok;
    for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (up.size() > (wide_cell ? 6u : 4u)) up.resize(wide_cell ? 6u : 4u);
    return up;
}

/* Draw a physical gamepad button by its canonical PS3 name (supports live PAD_MAP remapping!). */
void draw_gamepad_button_by_name(AtlasCanvas& cv, const RectI& clip,
                                 const std::string& host_btn, GlyphScheme scheme)
{
    if (host_btn == "up")       { draw_dpad_icon(cv, clip, 0, scheme); return; }
    if (host_btn == "down")     { draw_dpad_icon(cv, clip, 1, scheme); return; }
    if (host_btn == "left")     { draw_dpad_icon(cv, clip, 2, scheme); return; }
    if (host_btn == "right")    { draw_dpad_icon(cv, clip, 3, scheme); return; }
    if (host_btn == "circle")   { draw_face_button(cv, clip, 0, scheme); return; }
    if (host_btn == "cross")    { draw_face_button(cv, clip, 1, scheme); return; }
    if (host_btn == "triangle") { draw_face_button(cv, clip, 2, scheme); return; }
    if (host_btn == "square")   { draw_face_button(cv, clip, 3, scheme); return; }
    if (host_btn == "r1") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "RB" : "R1";
        draw_shoulder_icon(cv, clip, lbl, true, false, scheme);
        return;
    }
    if (host_btn == "r2") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "RT" : "R2";
        draw_shoulder_icon(cv, clip, lbl, true, true, scheme);
        return;
    }
    if (host_btn == "l1") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "LB" : "L1";
        draw_shoulder_icon(cv, clip, lbl, false, false, scheme);
        return;
    }
    if (host_btn == "l2") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "LT" : "L2";
        draw_shoulder_icon(cv, clip, lbl, false, true, scheme);
        return;
    }
    if (host_btn == "start")  { draw_start_select_icon(cv, clip, true, scheme); return; }
    if (host_btn == "select") { draw_start_select_icon(cv, clip, false, scheme); return; }
    if (host_btn == "r3") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "RS" : "R3";
        draw_stick_icon(cv, clip, lbl, true, scheme);
        return;
    }
    if (host_btn == "l3") {
        const char* lbl = (scheme == GlyphScheme::Xbox360) ? "LS" : "L3";
        draw_stick_icon(cv, clip, lbl, true, scheme);
        return;
    }
}

void draw_kbm_target(AtlasCanvas& cv, const RectI& clip, const char* pad_keys,
                     const char* target, const char* fallback_tok, bool accent = false)
{
    std::string tok = parse_csv_binding(pad_keys, target, true);
    if (tok.empty() && fallback_tok) tok = fallback_tok;
    const int mh = mouse_highlight_for_token(tok);
    if (mh > 0) {
        draw_mouse_icon(cv, clip, mh);
        return;
    }
    const int adir = arrow_dir_for_token(tok);
    if (adir >= 0) {
        draw_keycap(cv, clip, nullptr, accent, adir);
        return;
    }
    const bool wide = clip.w() > clip.h() * 1.35f;
    const std::string lbl = keycap_short_label(tok, wide);
    draw_keycap(cv, clip, lbl.c_str(), accent, -1);
}

void draw_hold_pill(AtlasCanvas& cv, const RectI& clip, uint64_t ps3_region_hash)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float hx = clip.w() * 0.45f;
    const float hy = clip.h() * 0.37f;
    cv.draw_badge(clip, [&](float x, float y) {
        return sd_round_box(x, y, cx, cy, hx, hy, hy * 0.85f);
    }, rgba_u8(66, 42, 16), rgba_u8(30, 18, 8), rgba_u8(248, 164, 62), 3.0f, 3.2f);
    const char* lbl = glyph_hold_label_for_hash(ps3_region_hash);
    draw_sdf_text(cv, clip, cx, cy, lbl, hx * 1.66f, hy * 1.24f, rgba_u8(255, 224, 158), 0.055f, true);
}

void draw_minus_plus(AtlasCanvas& cv, const RectI& clip, bool is_plus)
{
    const float cx = clip.cx(), cy = clip.cy();
    const float r = std::min(clip.w(), clip.h()) * 0.35f;
    const float bar_h = r * 0.28f;
    auto sdf = [&](float x, float y) {
        const float h = sd_round_box(x, y, cx, cy, r, bar_h, 3.0f);
        if (!is_plus) return h;
        const float v = sd_round_box(x, y, cx, cy, bar_h, r, 3.0f);
        return std::min(h, v);
    };
    cv.fill_sdf(clip, [&](float x, float y) { return sdf(x, y) - 3.6f; },
                rgba_u8(6, 8, 12, 238), rgba_u8(6, 8, 12, 238), 1.4f);
    cv.fill_sdf(clip, sdf, rgba_u8(250, 252, 255), rgba_u8(205, 215, 228), 1.1f);
}

const char* default_pad_keys_fallback()
{
    return "ls_up=w,ls_down=s,ls_left=a,ls_right=d,"
           "rs_up=i,rs_down=k,rs_left=j,rs_right=l,"
           "up=up,down=down,left=left,right=right,"
           "cross=space,circle=c,square=lshift,triangle=r,"
           "l1=q,r1=e,l2=mouse1,r2=mouse2,"
           "l3=lctrl,r3=v,start=p,select=tab";
}

} // namespace

void glyph_rasterize_atlas_rgba8(
    GlyphScheme scheme,
    const char* pad_keys,
    const char* pad_map,
    bool mouse_look,
    uint64_t ps3_region_hash,
    uint8_t* out_rgba8)
{
    if (!out_rgba8) return;
    std::memset(out_rgba8, 0, static_cast<size_t>(kGlyphAtlasW) * kGlyphAtlasH * 4u);

    AtlasCanvas cv{ out_rgba8, static_cast<int>(kGlyphAtlasW), static_cast<int>(kGlyphAtlasH) };
    const char* eff_keys = (pad_keys && pad_keys[0]) ? pad_keys : default_pad_keys_fallback();
    const char* eff_map  = (pad_map  && pad_map[0])  ? pad_map  : "";

    auto resolved_gp_btn = [&](const char* game_btn) -> std::string {
        std::string mapped = parse_csv_binding(eff_map, game_btn, false);
        return is_canonical_pad_button(mapped) ? mapped : std::string(game_btn);
    };

    for (const GlyphCellRect& cell : kGlyphCells) {
        const int x0 = static_cast<int>(cell.gx) * 4 + static_cast<int>(kGlyphSafePadPx);
        const int y0 = static_cast<int>(cell.gy) * 4 + static_cast<int>(kGlyphSafePadPx);
        const int x1 = static_cast<int>(cell.gx + cell.gw) * 4 - static_cast<int>(kGlyphSafePadPx);
        const int y1 = static_cast<int>(cell.gy + cell.gh) * 4 - static_cast<int>(kGlyphSafePadPx);
        const RectI clip{ x0, y0, x1, y1 };

        /* Shared utility glyphs 's'..'y'. */
        if (cell.ch == 's') { draw_hold_pill(cv, clip, ps3_region_hash); continue; }
        if (cell.ch == 't') { draw_vector_arrow(cv, clip, clip.cx(), clip.cy(), 30.0f, 0, rgba_u8(250, 252, 255), true); continue; }
        if (cell.ch == 'u') { draw_vector_arrow(cv, clip, clip.cx(), clip.cy(), 30.0f, 1, rgba_u8(250, 252, 255), true); continue; }
        if (cell.ch == 'v') { draw_vector_arrow(cv, clip, clip.cx(), clip.cy(), 30.0f, 2, rgba_u8(250, 252, 255), true); continue; }
        if (cell.ch == 'w') { draw_vector_arrow(cv, clip, clip.cx(), clip.cy(), 30.0f, 3, rgba_u8(250, 252, 255), true); continue; }
        if (cell.ch == 'x') { draw_minus_plus(cv, clip, false); continue; }
        if (cell.ch == 'y') { draw_minus_plus(cv, clip, true); continue; }

        if (scheme == GlyphScheme::Kbm) {
            switch (cell.ch) {
            case 'a': draw_kbm_target(cv, clip, eff_keys, "up",       "up");     break;
            case 'b': draw_kbm_target(cv, clip, eff_keys, "down",     "down");   break;
            case 'c': draw_kbm_target(cv, clip, eff_keys, "left",     "left");   break;
            case 'd': draw_kbm_target(cv, clip, eff_keys, "right",    "right");  break;
            case 'e': draw_kbm_target(cv, clip, eff_keys, "circle",   "c");      break;
            case 'f': draw_kbm_target(cv, clip, eff_keys, "cross",    "space", true); break;
            case 'g': draw_kbm_target(cv, clip, eff_keys, "triangle", "r");      break;
            case 'h': draw_kbm_target(cv, clip, eff_keys, "square",   "lshift"); break;
            case 'i': draw_kbm_target(cv, clip, eff_keys, "r1",       "e");      break;
            case 'j': draw_kbm_target(cv, clip, eff_keys, "r2",       "mouse2"); break;
            case 'k': draw_kbm_target(cv, clip, eff_keys, "l1",       "q");      break;
            case 'l': draw_kbm_target(cv, clip, eff_keys, "l2",       "mouse1"); break;
            case 'm':
                if (mouse_look) {
                    draw_mouse_icon(cv, clip, 0);
                } else {
                    draw_stick_key_cluster(
                        cv, clip,
                        parse_csv_binding(eff_keys, "rs_up", true),
                        parse_csv_binding(eff_keys, "rs_left", true),
                        parse_csv_binding(eff_keys, "rs_down", true),
                        parse_csv_binding(eff_keys, "rs_right", true));
                }
                break;
            case 'n':
                draw_stick_key_cluster(
                    cv, clip,
                    parse_csv_binding(eff_keys, "ls_up", true),
                    parse_csv_binding(eff_keys, "ls_left", true),
                    parse_csv_binding(eff_keys, "ls_down", true),
                    parse_csv_binding(eff_keys, "ls_right", true));
                break;
            case 'o': draw_kbm_target(cv, clip, eff_keys, "start",  "p");     break;
            case 'p': draw_kbm_target(cv, clip, eff_keys, "select", "tab");   break;
            case 'q': draw_kbm_target(cv, clip, eff_keys, "r3",     "v");     break;
            case 'r': draw_kbm_target(cv, clip, eff_keys, "l3",     "lctrl"); break;
            default: break;
            }
            continue;
        }

        /* Gamepad families (PlayStation / Xbox / Steam Deck), dynamically respecting PAD_MAP! */
        switch (cell.ch) {
        case 'a': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("up"),       scheme); break;
        case 'b': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("down"),     scheme); break;
        case 'c': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("left"),     scheme); break;
        case 'd': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("right"),    scheme); break;
        case 'e': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("circle"),   scheme); break;
        case 'f': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("cross"),    scheme); break;
        case 'g': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("triangle"), scheme); break;
        case 'h': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("square"),   scheme); break;
        case 'i': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("r1"),       scheme); break;
        case 'j': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("r2"),       scheme); break;
        case 'k': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("l1"),       scheme); break;
        case 'l': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("l2"),       scheme); break;
        case 'm': draw_stick_icon(cv, clip, "R", false, scheme); break;
        case 'n': draw_stick_icon(cv, clip, "L", false, scheme); break;
        case 'o': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("start"),  scheme); break;
        case 'p': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("select"), scheme); break;
        case 'q': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("r3"),     scheme); break;
        case 'r': draw_gamepad_button_by_name(cv, clip, resolved_gp_btn("l3"),     scheme); break;
        default: break;
        }
    }
}

void glyph_rasterize_mouse_icon_rgba8(
    int highlight,
    uint32_t w,
    uint32_t h,
    uint8_t* out_rgba8)
{
    if (!out_rgba8 || w < 16u || h < 16u) return;
    std::memset(out_rgba8, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    AtlasCanvas cv{ out_rgba8, static_cast<int>(w), static_cast<int>(h) };
    const RectI clip{ 2, 2, static_cast<int>(w) - 2, static_cast<int>(h) - 2 };
    draw_mouse_icon(cv, clip, highlight);
}

#ifndef ACV_GLYPHS_UNIT_TEST

namespace {

constexpr uint32_t kGlyphGuestW     = 256u;
constexpr uint32_t kGlyphGuestH     = 128u;
constexpr uint32_t kGlyphGuestFmt   = 0x88u; /* DXT5 */
constexpr uint32_t kGlyphTexBytes   = 32768u;
constexpr uint32_t kPreFilterH40    = 0xF9C6824Eu; /* glyph_fnv1a32_u32(u32_le @ +0x40) */
constexpr uint32_t kPreFilterH44    = 0xD0974933u; /* glyph_fnv1a32_u32(u32_le @ +0x44) */

struct GlyphRuntimeState {
    std::mutex         mtx;
    GlyphSchemeTracker tracker;
    std::string        pad_keys;
    std::string        pad_map;
    bool               mouse_look = true;
};

GlyphRuntimeState g_glyphs;

/* Render-thread-only cache (zero cross-thread locking on hot pixel buffers). */
struct RenderGlyphCache {
    uint64_t             built_gen = 0;
    uint32_t             last_logged_ea = 0;
    uint64_t             last_logged_hash = 0;
    std::vector<uint8_t> rgba_buf;
};

RenderGlyphCache g_render_glyph_cache;

bool glyph_hd_enabled()
{
    static int s_hd = -1;
    if (s_hd < 0) {
        const char* e = std::getenv("ACV_GLYPH_HD");
        s_hd = (e && e[0] == '0' && e[1] == '\0') ? 0 : 1;
    }
    return s_hd != 0;
}

bool glyph_trace_enabled()
{
    static int s_tr = -1;
    if (s_tr < 0) {
        const char* e = std::getenv("ACV_GLYPH_TRACE");
        const char* u = std::getenv("ACV_UI_MOUSE_TRACE");
        s_tr = ((e && e[0] && e[0] != '0') || (u && u[0] && u[0] != '0')) ? 1 : 0;
    }
    return s_tr != 0;
}

inline uint32_t read_le32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

const char* scheme_name(GlyphScheme s)
{
    switch (s) {
    case GlyphScheme::Kbm:         return "KB+M";
    case GlyphScheme::Xbox360:     return "Xbox 360";
    case GlyphScheme::SteamDeck:   return "Steam Deck";
    case GlyphScheme::PlayStation:
    default:                       return "PlayStation";
    }
}

uint64_t compute_content_generation(GlyphScheme scheme, uint64_t region_hash,
                                    bool mouse_look, const std::string& pad_keys,
                                    const std::string& pad_map)
{
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix_u64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 0x100000001B3ull;
        }
    };
    auto mix_str = [&](const std::string& s) {
        for (unsigned char c : s) {
            h ^= c;
            h *= 0x100000001B3ull;
        }
        h ^= 0xFFu;
        h *= 0x100000001B3ull;
    };
    mix_u64(static_cast<uint64_t>(scheme));
    mix_u64(region_hash);
    mix_u64(mouse_look ? 1ull : 0ull);
    if (scheme == GlyphScheme::Kbm) {
        mix_str(pad_keys);
    } else {
        mix_str(pad_map);
    }
    return (h != 0ull) ? h : 1ull;
}

int rsx_glyph_tex_override_cb(
    void* /*user*/,
    u32 guest_ea, u32 guest_w, u32 guest_h, u32 guest_fmt,
    const u8* guest_bytes, u32 guest_byte_count,
    int want_pixels,
    rsx_d3d12_tex_override* out)
{
    if (!out || !guest_bytes) return 0;
    /* Ultra-fast rejection for every non-glyph texture (< 2 ns). */
    if (guest_w != kGlyphGuestW || guest_h != kGlyphGuestH ||
        (guest_fmt & 0x9Fu) != kGlyphGuestFmt || guest_byte_count != kGlyphTexBytes) {
        return 0;
    }
    if (!glyph_hd_enabled()) return 0;

    /* 2-word FNV-1a32 pre-filter shared by all 6 regional s1_ps3 sheets, followed by exact
     * full 32,768-byte FNV-1a64 validation so any modified guest texture reverts cleanly. */
    if (glyph_fnv1a32_u32(read_le32(guest_bytes + 0x40u)) != kPreFilterH40) return 0;
    if (glyph_fnv1a32_u32(read_le32(guest_bytes + 0x44u)) != kPreFilterH44) return 0;

    const uint64_t region_hash = glyph_fnv1a64(guest_bytes, kGlyphTexBytes);
    if (!glyph_is_known_ps3_hash(region_hash)) return 0;
    if (glyph_trace_enabled() &&
        (g_render_glyph_cache.last_logged_ea != guest_ea ||
         g_render_glyph_cache.last_logged_hash != region_hash)) {
        g_render_glyph_cache.last_logged_ea   = guest_ea;
        g_render_glyph_cache.last_logged_hash = region_hash;
        std::printf("[ACV-Glyphs] GPU override matched s1_ps3 at guest EA 0x%08X (hash=0x%016llX, hold='%s')\n",
                    guest_ea, static_cast<unsigned long long>(region_hash),
                    glyph_hold_label_for_hash(region_hash));
        std::fflush(stdout);
    }

    GlyphScheme desired = GlyphScheme::Kbm;
    bool mouse_look = true;
    std::string pad_keys;
    std::string pad_map;
    uint64_t gen = 1ull;
    {
        std::lock_guard<std::mutex> lk(g_glyphs.mtx);
        desired    = g_glyphs.tracker.active_scheme();
        mouse_look = g_glyphs.mouse_look;
        gen = compute_content_generation(desired, region_hash, mouse_look,
                                         g_glyphs.pad_keys, g_glyphs.pad_map);
        if (want_pixels && g_render_glyph_cache.built_gen != gen) {
            pad_keys = g_glyphs.pad_keys;
            pad_map  = g_glyphs.pad_map;
        }
    }

    out->width       = kGlyphAtlasW;
    out->height      = kGlyphAtlasH;
    out->mip_levels  = kGlyphAtlasMips;
    out->trilinear   = 1u;
    out->generation  = gen;
    out->rgba8       = nullptr;
    out->release     = nullptr;
    out->release_ctx = nullptr;

    if (!want_pixels) return 1;

    const size_t need_bytes = static_cast<size_t>(kGlyphAtlasW) * kGlyphAtlasH * 4u;
    if (g_render_glyph_cache.built_gen != gen || g_render_glyph_cache.rgba_buf.size() != need_bytes) {
        g_render_glyph_cache.rgba_buf.resize(need_bytes);
        glyph_rasterize_atlas_rgba8(
            desired, pad_keys.c_str(), pad_map.c_str(), mouse_look,
            region_hash, g_render_glyph_cache.rgba_buf.data());
        g_render_glyph_cache.built_gen = gen;
        if (glyph_trace_enabled()) {
            std::printf("[ACV-Glyphs] uploaded %ux%u RGBA8 (%u mips, trilinear) -> %s (gen=0x%016llX)\n",
                        kGlyphAtlasW, kGlyphAtlasH, kGlyphAtlasMips,
                        scheme_name(desired), static_cast<unsigned long long>(gen));
            std::fflush(stdout);
        }
    }
    out->rgba8 = g_render_glyph_cache.rgba_buf.data();
    return 1;
}

} // namespace

void glyphs_install_hooks()
{
    rsx_d3d12_set_tex_override_cb(rsx_glyph_tex_override_cb, nullptr);
}

void glyphs_set_mode(GlyphMode mode)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_mode(mode);
}

void glyphs_set_kbm_enabled(bool enabled)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_kbm_enabled(enabled);
}

void glyphs_set_bindings(const char* pad_keys, const char* pad_map, bool mouse_look)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.pad_keys   = pad_keys ? pad_keys : "";
    g_glyphs.pad_map    = pad_map  ? pad_map  : "";
    g_glyphs.mouse_look = mouse_look;
}

void glyphs_notify_kbm_activity()
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.on_kbm_activity();
}

void glyphs_notify_gamepad_activity(GlyphScheme pad_scheme)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.on_gamepad_activity(pad_scheme);
}

void glyphs_tick(bool keys_out)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_keys_out(keys_out);
}

GlyphScheme glyphs_active_scheme()
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    return g_glyphs.tracker.active_scheme();
}

#else /* ACV_GLYPHS_UNIT_TEST */

void glyphs_install_hooks() {}
void glyphs_set_mode(GlyphMode) {}
void glyphs_set_kbm_enabled(bool) {}
void glyphs_set_bindings(const char*, const char*, bool) {}
void glyphs_notify_kbm_activity() {}
void glyphs_notify_gamepad_activity(GlyphScheme) {}
void glyphs_tick(bool) {}
GlyphScheme glyphs_active_scheme() { return GlyphScheme::Kbm; }

#endif /* ACV_GLYPHS_UNIT_TEST */

} // namespace acv
