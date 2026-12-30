#include "acv_visual_clarity.h"
#include "overed_sku.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef ACV_VISUAL_CLARITY_UNIT_TEST
#  include "ps3emu/ps3_knob.h"
#  include "rsx_d3d12_backend.h"
#endif

namespace acv {

namespace {

inline bool ieq(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

inline float lerp_neutral(float orig, float neutral, float strength)
{
    return neutral + strength * (orig - neutral);
}

inline float scan_tint_strength(ScanTintMode m)
{
    switch (m) {
        case ScanTintMode::Vanilla:    return 1.0f;
        case ScanTintMode::Subtle:     return 0.35f;
        case ScanTintMode::Clean:      return 0.0f;
        case ScanTintMode::Monochrome: return 1.0f;
    }
    return 1.0f;
}

inline float distortion_strength(ScreenDistortionMode m)
{
    switch (m) {
        case ScreenDistortionMode::Vanilla: return 1.0f;
        case ScreenDistortionMode::Reduced: return 0.35f;
        case ScreenDistortionMode::Off:     return 0.0f;
    }
    return 1.0f;
}

/* Packed atomic settings: low byte = ScanTintMode, next byte = ScreenDistortionMode. */
std::atomic<uint32_t> g_packed_modes{0u};
/* Competitive Online fair-play lock: forces ScanTintMode::Vanilla and blocks env/file overrides. */
std::atomic<bool>     g_online_locked{false};

#ifndef ACV_VISUAL_CLARITY_UNIT_TEST
/* Live Scan Mode frame tracker (updated on every RSX draw call, even in Vanilla mode). */
std::atomic<uint64_t> g_cur_rsx_frame{0u};
std::atomic<uint64_t> g_last_scan_frame{0u};
std::atomic<bool>     g_ever_saw_scan{false};
#endif

inline uint64_t fp_scan_grade_acv()
{
    return overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516).visual_clarity.fp_scan_grade;
}
inline uint64_t fp_scan_grade_acvd()
{
    return overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194).visual_clarity.fp_scan_grade;
}
inline uint64_t fp_line_noise()
{
    return overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516).visual_clarity.fp_line_noise;
}
inline uint64_t fp_make_line_noise_acv()
{
    return overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516).visual_clarity.fp_make_line_noise;
}
inline uint64_t fp_make_line_noise_acvd()
{
    return overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194).visual_clarity.fp_make_line_noise;
}
inline uint64_t fp_boost_distort()
{
    return overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516).visual_clarity.fp_boost_distort;
}

#ifndef ACV_VISUAL_CLARITY_UNIT_TEST
/* Most-recent cache of ACVD's normal combat color-grade pass so Clean/Subtle/Monochrome
 * lerps Scan Mode straight back to the current map's exact HDR grade even when Scan Mode
 * runs before (or instead of) the normal combat pass on a given RSX frame. */
bool  g_has_acvd_normal_grade = false;
float g_acvd_normal_grade_k[13 * 4] = {};
#endif

inline bool is_acvd_scan_grade_fpk(const float* fpk)
{
    /* ACVD BLUS31194 v01.02 Scan Mode pass (fp 0x0374C781, 1280x720, blend=0):
     * Bright maps (AC Test) use k[1].z ~ 0.30, k[10].rgb ~ [-0.410, -0.117, -0.076];
     * dark/overcast maps (e.g. Mission 06-6) raise exposure with k[1].z ~ 0.10 and
     * positive k[10].rgb ~ [+0.140, +0.433, +0.474]. In all lighting environments,
     * Scan Mode injects the same cyan/blue bias shift (B-R ~ +0.334, G-R ~ +0.293),
     * while normal Combat Mode stays near-neutral (B-R <= +0.11, G-R <= +0.08). */
    const float* k10 = &fpk[10 * 4];
    return (k10[2] > k10[0] + 0.15f) &&
           (k10[1] > k10[0] + 0.12f);
}

inline uint32_t pack_modes(ScanTintMode s, ScreenDistortionMode d)
{
    return (static_cast<uint32_t>(s) & 0xFFu) |
           ((static_cast<uint32_t>(d) & 0xFFu) << 8u);
}

inline ClaritySettings unpack_modes(uint32_t p)
{
    ClaritySettings c;
    const uint32_t s = p & 0xFFu;
    const uint32_t d = (p >> 8u) & 0xFFu;
    c.scan_tint  = (s <= 3u) ? static_cast<ScanTintMode>(s) : ScanTintMode::Vanilla;
    c.distortion = (d <= 2u) ? static_cast<ScreenDistortionMode>(d) : ScreenDistortionMode::Vanilla;
    return c;
}

} // namespace

const char* scan_tint_mode_to_ini(ScanTintMode m)
{
    switch (m) {
        case ScanTintMode::Vanilla:    return "vanilla";
        case ScanTintMode::Subtle:     return "subtle";
        case ScanTintMode::Clean:      return "clean";
        case ScanTintMode::Monochrome: return "monochrome";
    }
    return "vanilla";
}

ScanTintMode scan_tint_mode_from_ini(const char* s)
{
    if (ieq(s, "subtle")     || ieq(s, "1")) return ScanTintMode::Subtle;
    if (ieq(s, "clean")      || ieq(s, "2")) return ScanTintMode::Clean;
    if (ieq(s, "monochrome") || ieq(s, "mono") || ieq(s, "uav") || ieq(s, "3")) {
        return ScanTintMode::Monochrome;
    }
    return ScanTintMode::Vanilla;
}

const char* scan_tint_mode_label(ScanTintMode m)
{
    switch (m) {
        case ScanTintMode::Vanilla:    return "VANILLA";
        case ScanTintMode::Subtle:     return "SUBTLE (35%)";
        case ScanTintMode::Clean:      return "CLEAN (NEUTRAL)";
        case ScanTintMode::Monochrome: return "MONOCHROME (UAV)";
    }
    return "VANILLA";
}

const char* distortion_mode_to_ini(ScreenDistortionMode m)
{
    switch (m) {
        case ScreenDistortionMode::Vanilla: return "vanilla";
        case ScreenDistortionMode::Reduced: return "reduced";
        case ScreenDistortionMode::Off:     return "off";
    }
    return "vanilla";
}

ScreenDistortionMode distortion_mode_from_ini(const char* s)
{
    if (ieq(s, "reduced") || ieq(s, "1")) return ScreenDistortionMode::Reduced;
    if (ieq(s, "off")     || ieq(s, "2")) return ScreenDistortionMode::Off;
    return ScreenDistortionMode::Vanilla;
}

const char* distortion_mode_label(ScreenDistortionMode m)
{
    switch (m) {
        case ScreenDistortionMode::Vanilla: return "VANILLA";
        case ScreenDistortionMode::Reduced: return "REDUCED (35%)";
        case ScreenDistortionMode::Off:     return "OFF";
    }
    return "VANILLA";
}

bool visual_clarity_is_scan_mode_draw(const ClarityDrawContext& ctx,
                                      const float* fpk,
                                      int fpk_count)
{
    if (!fpk || fpk_count < 13) return false;
    if (ctx.blend != 0u ||
        ctx.rt_w < 1200u || ctx.rt_h < 680u) {
        return false;
    }
    if (ctx.fp_hash64 == fp_scan_grade_acvd()) {
        return is_acvd_scan_grade_fpk(fpk);
    }
    if (ctx.fp_hash64 != fp_scan_grade_acv()) {
        return false;
    }
    const float* k2  = &fpk[2 * 4];
    const float* k11 = &fpk[11 * 4];
    /* Match strictly the heavy blue-biased Scan Mode grading pass (never
     * touches the normal 1024x720 scene pass or the 1280x720 identity pass). */
    return (k2[3] > 0.35f) &&
           (k11[0] < -0.25f) &&
           (k11[2] > k11[0] + 0.15f);
}

bool visual_clarity_should_clip_damage_line(const ClaritySettings& cfg,
                                            const ClarityDrawContext& ctx)
{
    if (cfg.distortion == ScreenDistortionMode::Vanilla) return false;
    if ((ctx.fp_hash64 != fp_make_line_noise_acv() && ctx.fp_hash64 != fp_make_line_noise_acvd()) || ctx.blend != 0u) return false;
    if (ctx.rt_w != 64u || ctx.rt_h != 72u) return false;
    if (cfg.distortion == ScreenDistortionMode::Off) return true;
    /* Reduced (~35%): keep 1 of every 3 horizontal tear segments deterministically. */
    return (ctx.draw_slot % 3u) != 0u;
}

bool visual_clarity_apply_draw(const ClaritySettings& cfg,
                               const ClarityDrawContext& ctx,
                               float* fpk,
                               int fpk_count)
{
    if (!fpk || fpk_count <= 0) return false;
    if (cfg.scan_tint == ScanTintMode::Vanilla &&
        cfg.distortion == ScreenDistortionMode::Vanilla) {
        return false;
    }

    /* Verified BLUS30516 (ACV 1.03) post-process fragment shader fingerprints
     * captured live in AC Test Arena (combat_idle vs Scan Mode vs Hi-Boost):
     *
     * 1. Scan Mode full-screen blue color-grading pass:
     *    fp64 = 0x732df126817cf0f3 (fp 0x033CFB01), 1280x720, blend=0, fpk_count >= 13.
     *    Normal 1024x720 scene grading uses the same FP with small bias (~ -0.07)
     *    and blend weight ~0.235. Scan Mode injects an extra 1280x720 pass with:
     *      k[2,4,5,6,7,12] = [1, 0, 0.4, 0.70588]  (identity pass: [1, 0, 1, 0])
     *      k[8..10]        = luma+I matrix rows    (identity pass: [0, 0, 0, 0])
     *      k[11]           = [-0.78, -0.41, -0.24, 1] (identity: [0, 0, 0, 1])
     *    Lerping toward the shader's exact observed identity pass reduces or
     *    neutralizes the heavy blue wash while keeping Scan outlines, Recon
     *    wave rings (0xaa2d7ea5a02e45a1), HUD, and Combat grading untouched. */
    /* 2. Boost / velocity radial screen distortion pass:
     *    fp64 = 0x4c83462429063a85 (fp 0x033D0281), 640x360, blend=1, fpk_count >= 6.
     *    Combat idle neutral: k[0].w = k[4].w = k[5].w = 0, k[2].xy = (0, 0).
     *    Boost active: k[0,4,5].w > 0, k[2].xy != (0, 0).
     *    NOTE: Do NOT touch fp64 = 0xb4a532c9274041f4 (fp 0x01AFD301) — that is
     *    FromSoft's AlphaAnimSprite HUD gauge shader (Gauge_AP / Gauge_EN /
     *    Gauge_LWeapon / Gauge_RWeapon / Gauge_SWeapon) whose k[0] = 1.0 - ratio
     *    is the alpha-discard threshold! Zeroing or scaling k[0] freezes all 4
     *    circular FCS reticle quadrant meters at 100% full. */
    const uint64_t kFpBoostDistort = fp_boost_distort();

    if (cfg.scan_tint != ScanTintMode::Vanilla &&
        visual_clarity_is_scan_mode_draw(ctx, fpk, fpk_count)) {
        if (ctx.fp_hash64 == fp_scan_grade_acvd()) {
            /* ACVD BLUS31194 v01.02 Scan Mode pass (fp64=0xc939086d8cffb56e):
             * Lerp toward this frame's normal combat HDR grade pass (or captured baseline
             * neutral combat grade when invoked standalone) so Clean removes the heavy
             * teal-cyan wash while preserving ACVD's exact tone-mapping & exposure. */
            static constexpr float kFallbackNormal[13 * 4] = {
                2.0f, 0.0f, 0.0f, 0.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                -0.5f, 0.0f, 0.0f, 0.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                0.11727f, 0.42322f, 0.087594f, 0.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                0.35980f, 0.062748f, 0.044686f, 0.0f,
                0.022931f, 0.014150f, 0.36710f, 0.0f,
                -0.15608f, -0.081760f, -0.046840f, 1.0f,
                1.9f, 0.5f, 0.12f, 1.0f,
                1.0f, 0.0f, 0.0f, 0.0f,
            };
            const float* target = kFallbackNormal;
#ifndef ACV_VISUAL_CLARITY_UNIT_TEST
            if (g_has_acvd_normal_grade) {
                target = g_acvd_normal_grade_k;
            }
#endif
            static constexpr int kAcvdSlots[] = { 1, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
            if (cfg.scan_tint == ScanTintMode::Monochrome) {
                for (int idx : kAcvdSlots) {
                    float* kv = &fpk[idx * 4];
                    const float* nv = &target[idx * 4];
                    kv[0] = nv[0];
                    kv[1] = nv[1];
                    kv[2] = nv[2];
                }
                const float g_row_sum = target[5 * 4 + 0] + target[5 * 4 + 1] + target[5 * 4 + 2];
                const float r_row_sum = target[8 * 4 + 0] + target[8 * 4 + 1] + target[8 * 4 + 2];
                const float b_row_sum = target[9 * 4 + 0] + target[9 * 4 + 1] + target[9 * 4 + 2];
                const float gain = std::max(0.25f, (r_row_sum + g_row_sum + b_row_sum) / 3.0f) * 1.15f;
                const float luma_r = 0.299f * gain;
                const float luma_g = 0.587f * gain;
                const float luma_b = 0.114f * gain;
                for (int c = 0; c < 3; ++c) {
                    fpk[5 * 4 + c] = luma_g;
                    fpk[8 * 4 + c] = luma_r;
                    fpk[9 * 4 + c] = luma_b;
                }
                const float bias_luma = (target[10 * 4 + 0] + target[10 * 4 + 1] + target[10 * 4 + 2]) / 3.0f;
                fpk[10 * 4 + 0] = bias_luma;
                fpk[10 * 4 + 1] = bias_luma;
                fpk[10 * 4 + 2] = bias_luma;
                return true;
            }
            const float s = scan_tint_strength(cfg.scan_tint);
            for (int idx : kAcvdSlots) {
                float* kv = &fpk[idx * 4];
                const float* nv = &target[idx * 4];
                kv[0] = lerp_neutral(kv[0], nv[0], s);
                kv[1] = lerp_neutral(kv[1], nv[1], s);
                kv[2] = lerp_neutral(kv[2], nv[2], s);
            }
            return true;
        }
        static constexpr int kBlendSlots[] = { 2, 4, 5, 6, 7, 12 };
        if (cfg.scan_tint == ScanTintMode::Monochrome) {
            /* ACV Beta UAV monochrome feed: drop source chroma weight to 0 and apply a pure
             * BT.601 grayscale matrix across all 3 RGB channels with crisp neutral contrast
             * (zero blue bias), preserving Scan Mode outlines, Recon waves, and HUD overlays. */
            for (int idx : kBlendSlots) {
                float* kv = &fpk[idx * 4];
                kv[2] = 0.0f;
                kv[3] = 1.0f;
            }
            constexpr float kMonoGain = 1.15f;
            constexpr float kLumaG    = 0.587f * kMonoGain;
            constexpr float kLumaR    = 0.299f * kMonoGain;
            constexpr float kLumaB    = 0.114f * kMonoGain;
            for (int c = 0; c < 3; ++c) {
                fpk[8 * 4 + c]  = kLumaG;
                fpk[9 * 4 + c]  = kLumaR;
                fpk[10 * 4 + c] = kLumaB;
            }
            float* bias = &fpk[11 * 4];
            bias[0] = -0.06f;
            bias[1] = -0.06f;
            bias[2] = -0.06f;
            return true;
        }
        {
            const float s = scan_tint_strength(cfg.scan_tint);
            for (int idx : kBlendSlots) {
                float* kv = &fpk[idx * 4];
                kv[2] = lerp_neutral(kv[2], 1.0f, s);
                kv[3] = lerp_neutral(kv[3], 0.0f, s);
            }
            for (int idx = 8; idx <= 10; ++idx) {
                float* kv = &fpk[idx * 4];
                kv[0] = lerp_neutral(kv[0], 0.0f, s);
                kv[1] = lerp_neutral(kv[1], 0.0f, s);
                kv[2] = lerp_neutral(kv[2], 0.0f, s);
            }
            float* bias = &fpk[11 * 4];
            bias[0] = lerp_neutral(bias[0], 0.0f, s);
            bias[1] = lerp_neutral(bias[1], 0.0f, s);
            bias[2] = lerp_neutral(bias[2], 0.0f, s);
            return true;
        }
    }

    if (cfg.distortion != ScreenDistortionMode::Vanilla) {
        const float s = distortion_strength(cfg.distortion);
        if (ctx.fp_hash64 == kFpBoostDistort &&
            ctx.blend != 0u &&
            fpk_count >= 6) {
            const bool active = (std::fabs(fpk[0 * 4 + 3]) > 1e-6f) ||
                                (std::fabs(fpk[2 * 4 + 0]) > 1e-6f) ||
                                (std::fabs(fpk[2 * 4 + 1]) > 1e-6f);
            if (active) {
                fpk[0 * 4 + 3] = lerp_neutral(fpk[0 * 4 + 3], 0.0f, s);
                fpk[4 * 4 + 3] = lerp_neutral(fpk[4 * 4 + 3], 0.0f, s);
                fpk[5 * 4 + 3] = lerp_neutral(fpk[5 * 4 + 3], 0.0f, s);
                fpk[2 * 4 + 0] = lerp_neutral(fpk[2 * 4 + 0], 0.0f, s);
                fpk[2 * 4 + 1] = lerp_neutral(fpk[2 * 4 + 1], 0.0f, s);
                return true;
            }
        }
        /* 3. Getting-hit LineNoise damage distortion pass:
         *    fp64 = 0x05006a89be8e200f (fp 0x033D0801), 1280x720, blend=0, fpk_count >= 8.
         *    k[0..2, 4] = [R_shift, G_shift, B_shift, static_weight], k[5]=[1,0,0,0],
         *    k[6]=[-0.5,0,0,0], k[7]=[contrast,0,0,0]. Preserve literals k[5]/k[6]. */
        if (ctx.fp_hash64 == fp_line_noise() &&
            ctx.blend == 0u &&
            ctx.rt_w >= 1200u && ctx.rt_h >= 680u &&
            fpk_count >= 8) {
            static constexpr int kShiftSlots[] = { 0, 1, 2, 4 };
            for (int idx : kShiftSlots) {
                float* kv = &fpk[idx * 4];
                for (int c = 0; c < 4; ++c) {
                    kv[c] = lerp_neutral(kv[c], 0.0f, s);
                }
            }
            fpk[7 * 4 + 0] = lerp_neutral(fpk[7 * 4 + 0], 0.0f, s);
            return true;
        }
    }

    return false;
}

#ifndef ACV_VISUAL_CLARITY_UNIT_TEST

namespace {

struct CaptureState {
    bool        enabled      = false;
    std::FILE*  fp           = nullptr;
    std::string tag_file;
    std::string live_file;
    std::string last_live;
    std::string last_tag     = "init";
    uint64_t    last_frame   = ~uint64_t(0);
    int         frames_left  = 0;
};

CaptureState g_cap;

void refresh_capture_tag(uint64_t frame)
{
    if (!g_cap.enabled || frame == g_cap.last_frame) return;
    g_cap.last_frame = frame;
    if (!g_cap.tag_file.empty()) {
        std::FILE* tf = std::fopen(g_cap.tag_file.c_str(), "rb");
        if (tf) {
            char buf[96] = {};
            const size_t nr = std::fread(buf, 1, sizeof(buf) - 1, tf);
            std::fclose(tf);
            while (nr > 0 && (buf[nr - 1] == '\n' || buf[nr - 1] == '\r' || buf[nr - 1] == ' ')) {
                buf[nr - 1] = '\0';
                break;
            }
            std::string t(buf);
            while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) {
                t.pop_back();
            }
            if (!t.empty() && t != g_cap.last_tag) {
                g_cap.last_tag = t;
                g_cap.frames_left = 3; /* log 3 consecutive frames per tag transition */
            }
        }
    } else if ((frame % 60u) == 0u) {
        g_cap.frames_left = 1;
    }
}

void log_post_draw(const rsx_d3d12_draw_info* info)
{
    if (!g_cap.fp || g_cap.frames_left <= 0 || !info) return;
    /* Capture fullscreen / post-process / quad candidate draws (few verts, or
     * non-depth-tested fullscreen passes). Avoid spamming thousands of 3D mesh draws. */
    const uint32_t prim_verts = info->index_count ? info->index_count : info->vertex_count;
    const bool is_quad_like = (prim_verts >= 3u && prim_verts <= 12u);
    if (!is_quad_like) return;
    if (info->rt_w < 160u || info->rt_h < 90u) return;

    std::fprintf(g_cap.fp,
                 "{\"tag\":\"%s\",\"f\":%llu,\"slot\":%u,\"fp\":\"0x%08X\","
                 "\"fp64\":\"%016llx\",\"vp64\":\"%016llx\","
                 "\"rt\":\"0x%08X\",\"rw\":%u,\"rh\":%u,\"vw\":%u,\"vh\":%u,"
                 "\"v\":%u,\"b\":%u,\"d\":\"0x%X\",\"t0\":\"0x%08X\",\"t0w\":%u,\"t0h\":%u,\"k\":[",
                 g_cap.last_tag.c_str(),
                 static_cast<unsigned long long>(info->frame),
                 info->draw_slot,
                 info->fp_addr,
                 static_cast<unsigned long long>(info->fp_hash64),
                 static_cast<unsigned long long>(info->vp_hash64),
                 info->rt_off,
                 info->rt_w, info->rt_h, info->vp_w, info->vp_h,
                 prim_verts, info->blend, info->depth,
                 info->tex0_off, info->tex0_w, info->tex0_h);
    const int nk = std::min(info->fpk_count, 32);
    for (int i = 0; i < nk; ++i) {
        const float* v = &info->fpk[i * 4];
        std::fprintf(g_cap.fp, "%s[%.5g,%.5g,%.5g,%.5g]",
                     i ? "," : "", v[0], v[1], v[2], v[3]);
    }
    std::fprintf(g_cap.fp, "]}\n");
}

void poll_live_file(uint64_t frame)
{
    static uint64_t s_live_frame = ~uint64_t(0);
    if (g_cap.live_file.empty() || frame == s_live_frame) return;
    s_live_frame = frame;
    std::FILE* lf = std::fopen(g_cap.live_file.c_str(), "rb");
    if (!lf) return;
    char buf[64] = {};
    const size_t nr = std::fread(buf, 1, sizeof(buf) - 1, lf);
    std::fclose(lf);
    if (nr == 0) return;
    std::string cur(buf, nr);
    if (cur == g_cap.last_live) return;
    g_cap.last_live = cur;
    int s = 0, d = 0, dump = 0;
    if (std::sscanf(cur.c_str(), "%d %d %d", &s, &d, &dump) >= 2) {
        const ScanTintMode st = g_online_locked.load(std::memory_order_acquire)
            ? ScanTintMode::Vanilla
            : static_cast<ScanTintMode>(std::clamp(s, 0, 3));
        g_packed_modes.store(
            pack_modes(st,
                       static_cast<ScreenDistortionMode>(std::clamp(d, 0, 2))),
            std::memory_order_relaxed);
        if (dump > 0) {
            char nbuf[16];
            std::snprintf(nbuf, sizeof(nbuf), "%d", dump);
            ps3_setenv("CELLMARK_DUMP_NOW", nbuf);
        } else {
            ps3_setenv("CELLMARK_DUMP_NOW", "0");
        }
    }
}

void rsx_draw_hook(void* /*user*/, rsx_d3d12_draw_info* info)
{
    if (!info) return;
    /* Track Scan Mode frame-accurately across all draws, even when scan_tint == Vanilla. */
    g_cur_rsx_frame.store(info->frame, std::memory_order_relaxed);
    if (info->blend == 0u &&
        info->rt_w >= 1200u && info->rt_h >= 680u &&
        info->fpk && info->fpk_count >= 13) {
        if (info->fp_hash64 == fp_scan_grade_acvd()) {
            if (is_acvd_scan_grade_fpk(info->fpk)) {
                g_last_scan_frame.store(info->frame, std::memory_order_relaxed);
                g_ever_saw_scan.store(true, std::memory_order_release);
            } else {
                std::memcpy(g_acvd_normal_grade_k, info->fpk, sizeof(g_acvd_normal_grade_k));
                g_has_acvd_normal_grade = true;
            }
        } else if (info->fp_hash64 == fp_scan_grade_acv()) {
            const float* k2  = &info->fpk[2 * 4];
            const float* k11 = &info->fpk[11 * 4];
            if ((k2[3] > 0.35f) && (k11[0] < -0.25f) && (k11[2] > k11[0] + 0.15f)) {
                g_last_scan_frame.store(info->frame, std::memory_order_relaxed);
                g_ever_saw_scan.store(true, std::memory_order_release);
            }
        }
    }
    if (!g_cap.live_file.empty()) {
        poll_live_file(info->frame);
    }
    if (g_cap.enabled) {
        const uint64_t prev_f = g_cap.last_frame;
        refresh_capture_tag(info->frame);
        if (prev_f != info->frame && prev_f != ~uint64_t(0) && g_cap.frames_left > 0) {
            if (g_cap.fp) std::fflush(g_cap.fp);
            --g_cap.frames_left;
        }
        log_post_draw(info);
    }
    ClaritySettings cfg = unpack_modes(g_packed_modes.load(std::memory_order_relaxed));
    /* Live PS3_DEBUG / env overrides (ACV_SCAN_TINT=0..3, ACV_SCREEN_DISTORTION=0..2). */
    static int s_env_scan = -1, s_env_dist = -1;
    PS3_KNOB(s_env_scan, ps3_env_int("ACV_SCAN_TINT", -1));
    PS3_KNOB(s_env_dist, ps3_env_int("ACV_SCREEN_DISTORTION", -1));
    if (s_env_scan >= 0 && s_env_scan <= 3) cfg.scan_tint = static_cast<ScanTintMode>(s_env_scan);
    if (s_env_dist >= 0 && s_env_dist <= 2) cfg.distortion = static_cast<ScreenDistortionMode>(s_env_dist);
    /* Competitive online lock: force vanilla Scan Mode visibility (prevents env/file bypasses). */
    if (g_online_locked.load(std::memory_order_acquire)) {
        cfg.scan_tint = ScanTintMode::Vanilla;
    }
    if (cfg.scan_tint == ScanTintMode::Vanilla &&
        cfg.distortion == ScreenDistortionMode::Vanilla) {
        return;
    }
    ClarityDrawContext ctx;
    ctx.fp_hash64    = info->fp_hash64;
    ctx.vp_hash64    = info->vp_hash64;
    ctx.fp_addr      = info->fp_addr;
    ctx.draw_slot    = info->draw_slot;
    ctx.rt_w         = info->rt_w;
    ctx.rt_h         = info->rt_h;
    ctx.vertex_count = info->vertex_count;
    ctx.index_count  = info->index_count;
    ctx.blend        = info->blend;
    ctx.depth        = info->depth;
    if (visual_clarity_should_clip_damage_line(cfg, ctx)) {
        /* LineNoise_ScreenSpaceLineShaderVS sets o[0].zw = vp_c[467].xx; zeroing
         * vp_c[467] clips this segment cleanly (w=0) without touching guest RAM. */
        if (info->vp_ov_count < RSX_D3D12_MAX_VP_OVERRIDES) {
            const int ov = info->vp_ov_count++;
            info->vp_ov_reg[ov]    = 467u;
            info->vp_ov_val[ov][0] = 0.0f;
            info->vp_ov_val[ov][1] = 0.0f;
            info->vp_ov_val[ov][2] = 0.0f;
            info->vp_ov_val[ov][3] = 0.0f;
        }
        return;
    }
    visual_clarity_apply_draw(cfg, ctx, info->fpk, info->fpk_count);
}

void sync_rsx_callback()
{
    /* Always keep the lightweight draw hook registered so Scan Mode detection stays
     * active even when scan_tint == Vanilla and distortion == Vanilla. */
    rsx_d3d12_set_draw_cb(rsx_draw_hook, nullptr);
}

} // namespace

void visual_clarity_install_hooks()
{
    const char* live_path = std::getenv("ACV_CLARITY_LIVE_FILE");
    if (live_path && live_path[0] != '\0') {
        g_cap.live_file = live_path;
    }
    const char* cap_path = std::getenv("ACV_CLARITY_CAPTURE");
    if (cap_path && cap_path[0] != '\0') {
        g_cap.fp = std::fopen(cap_path, "wb");
        if (g_cap.fp) {
            g_cap.enabled = true;
            const char* tag_path = std::getenv("ACV_CLARITY_TAG_FILE");
            if (tag_path && tag_path[0] != '\0') g_cap.tag_file = tag_path;
            std::fprintf(stderr, "[acv-clarity] post-process capture active -> %s\n", cap_path);
        }
    }
    sync_rsx_callback();
}

void visual_clarity_set_modes(ScanTintMode scan_tint, ScreenDistortionMode distortion)
{
    if (g_online_locked.load(std::memory_order_acquire)) {
        scan_tint = ScanTintMode::Vanilla;
    }
    g_packed_modes.store(pack_modes(scan_tint, distortion), std::memory_order_relaxed);
}

void visual_clarity_set_online_locked(bool locked)
{
    g_online_locked.store(locked, std::memory_order_release);
    if (locked) {
        const ClaritySettings cur = unpack_modes(g_packed_modes.load(std::memory_order_relaxed));
        g_packed_modes.store(pack_modes(ScanTintMode::Vanilla, cur.distortion),
                             std::memory_order_relaxed);
    }
}

bool visual_clarity_is_online_locked()
{
    return g_online_locked.load(std::memory_order_acquire);
}

ClaritySettings visual_clarity_get_modes()
{
    return unpack_modes(g_packed_modes.load(std::memory_order_relaxed));
}

bool visual_clarity_is_scan_mode_active()
{
    if (!g_ever_saw_scan.load(std::memory_order_acquire)) return false;
    const uint64_t cur  = g_cur_rsx_frame.load(std::memory_order_relaxed);
    const uint64_t last = g_last_scan_frame.load(std::memory_order_relaxed);
    /* 1-frame hysteresis prevents mid-frame flicker before the Scan Mode post-process
     * pass executes on the new RSX frame. */
    return (cur >= last) && ((cur - last) <= 1ull);
}

#else

void visual_clarity_install_hooks() {}
void visual_clarity_set_modes(ScanTintMode scan_tint, ScreenDistortionMode distortion)
{
    if (g_online_locked.load(std::memory_order_acquire)) {
        scan_tint = ScanTintMode::Vanilla;
    }
    g_packed_modes.store(pack_modes(scan_tint, distortion), std::memory_order_relaxed);
}
void visual_clarity_set_online_locked(bool locked)
{
    g_online_locked.store(locked, std::memory_order_release);
    if (locked) {
        const ClaritySettings cur = unpack_modes(g_packed_modes.load(std::memory_order_relaxed));
        g_packed_modes.store(pack_modes(ScanTintMode::Vanilla, cur.distortion),
                             std::memory_order_relaxed);
    }
}
bool visual_clarity_is_online_locked()
{
    return g_online_locked.load(std::memory_order_acquire);
}
ClaritySettings visual_clarity_get_modes()
{
    return unpack_modes(g_packed_modes.load(std::memory_order_relaxed));
}
bool visual_clarity_is_scan_mode_active() { return false; }

#endif

} // namespace acv
