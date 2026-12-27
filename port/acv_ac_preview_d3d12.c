#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
/*
 * Native D3D12 offscreen 3D Armored Core preview renderer for the OveredV
 * Game Hub (close-up head bust) and Play Select (full-body hangar) cards.
 * Uses the existing rsx_d3d12_device()/queue() with its own command list,
 * fence, depth/color render targets, and shaders. Zero ps3recomp/ edits.
 */
#include "acv_ac_preview_d3d12.h"

extern void rsx_d3d12_queue_lock(void);
extern void rsx_d3d12_queue_unlock(void);

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <d3d12.h>
#  include <d3dcompiler.h>
#elif defined(PS3RECOMP_RSX_D3D12_VKD3D)
#  include "rsx_vkd3d_host.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) || defined(PS3RECOMP_RSX_D3D12_VKD3D)

#define ACV_PREV_MAX_BUFFERS 4
#define ACV_PREV_MAX_MATS    64
#define ACV_PREV_MAX_TEX     128
#define ACV_PREV_SRVS_PER_MAT 5u
#define ACV_PREV_CB_STRIDE   256u
/* 1.5x supersampled offscreen render targets (sampled via 4-tap SSAA in AcvUiDraw). */
#define ACV_PREV_HEAD_W      1320u
#define ACV_PREV_HEAD_H      1008u
#define ACV_PREV_FULL_W      1356u
#define ACV_PREV_FULL_H      828u

typedef struct {
    float m[16]; /* row-major 4x4 */
} Mat4;

typedef struct {
    float mvp[16];
    float model[16];
    float cam_pos[4];      /* xyz = camera world pos, w = view_mode (0=bust, 1=full) */
    float paint_main[4];
    float paint_sub[4];
    float paint_sup[4];
    float paint_opt[4];
    float paint_joint[4];
    float paint_glow[4];
    float flags[4];        /* x = is_emissive, y = floor_y, z = time_sec, w = has_normal */
} AcvAcDrawCB;

_Static_assert(sizeof(AcvAcDrawCB) <= ACV_PREV_CB_STRIDE, "AcvAcDrawCB must fit in 256B CB stride");

typedef struct {
    float params[4];       /* x = view_mode (0=bust, 1=full), y = time_sec, z = aspect, w = 0 */
    float accent[4];       /* xyz = AC visor glow tint, w = 1 */
} AcvAcBgCB;

typedef struct {
    uint32_t vertex_offset;
    uint32_t vertex_count;
    uint32_t index_offset;
    uint32_t index_count;
    uint32_t material_index;
} GpuSubmesh;

typedef struct {
    float paint[6][4];
    float extra[4];
    int   is_emissive;
    int   has_normal;
} GpuMaterial;

struct AcvAcPreviewD3D12 {
    ID3D12Device*              dev;
    ID3D12CommandQueue*        queue;
    unsigned                   buf_count;

    ID3D12RootSignature*       rs_bg;
    ID3D12PipelineState*       pso_bg;
    ID3D12RootSignature*       rs_ac;
    ID3D12PipelineState*       pso_ac;

    ID3D12DescriptorHeap*      rtv_heap;
    UINT                       rtv_inc;
    ID3D12DescriptorHeap*      dsv_heap;
    UINT                       dsv_inc;
    ID3D12DescriptorHeap*      srv_heap; /* 5 SRVs per material * ACV_PREV_MAX_MATS */
    UINT                       srv_inc;

    ID3D12Resource*            rtt_head;
    ID3D12Resource*            dsv_head;
    ID3D12Resource*            rtt_full;
    ID3D12Resource*            dsv_full;

    /* 1x1 fallback textures (diffuse, paint mask Main, flat normal, neutral spec, empty decal). */
    ID3D12Resource*            fb_tex[5];
    ID3D12Resource*            fb_up[5];
    int                        fb_uploaded;

    ID3D12CommandAllocator*    alloc[ACV_PREV_MAX_BUFFERS];
    ID3D12GraphicsCommandList* cl;
    ID3D12Fence*               fence;
    HANDLE                     fence_ev;
    uint64_t                   fence_seq;
    uint64_t                   slot_fence[ACV_PREV_MAX_BUFFERS];
    int                        gpu_lost;

    /* Persistent mapped CB upload ring (per frame slot: 2 views * ACV_PREV_MAX_MATS). */
    ID3D12Resource*            cb_buf;
    uint8_t*                   cb_mapped;

    /* Currently uploaded AC scene resources. */
    int                        has_scene;
    ID3D12Resource*            vb;
    ID3D12Resource*            ib;
    uint32_t                   vb_bytes;
    uint32_t                   ib_bytes;
    ID3D12Resource*            scene_tex[ACV_PREV_MAX_TEX];
    uint32_t                   scene_tex_count;
    GpuSubmesh*                submeshes;
    uint32_t                   submesh_count;
    GpuMaterial                materials[ACV_PREV_MAX_MATS];
    uint32_t                   material_count;
    float                      full_bb_min[3];
    float                      full_bb_max[3];
    float                      bust_bb_min[3];
    float                      bust_bb_max[3];
    float                      head_center[3];
    float                      head_radius;
    float                      head_yaw;
    float                      glow_accent[3];
};

/* ---- Hangar Backdrop Fullscreen Pass ---- */
static const char s_bg_vs[] =
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VSOut main(uint vid : SV_VertexID) {\n"
    "    VSOut o;\n"
    "    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);\n"
    "    o.pos = float4(p, 0.9999, 1.0);\n"
    "    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);\n"
    "    return o;\n"
    "}\n";

static const char s_bg_ps[] =
    "cbuffer BgCB : register(b0) { float4 params; float4 accent; };\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float2 uv = i.uv;\n"
    "    float is_full = params.x;\n"
    "    float3 top_c = lerp(float3(0.034, 0.030, 0.026), float3(0.040, 0.035, 0.029), is_full);\n"
    "    float3 bot_c = lerp(float3(0.058, 0.048, 0.038), float3(0.068, 0.054, 0.040), is_full);\n"
    "    float3 col = lerp(top_c, bot_c, pow(saturate(uv.y), 1.40));\n"
    "    /* Warm overhead hangar bay beam from upper-right */\n"
    "    float beam_x = (uv.x - (0.62 - uv.y * 0.22)) * 2.3;\n"
    "    float beam = exp(-beam_x * beam_x * 2.8) * smoothstep(1.05, 0.05, uv.y);\n"
    "    col += float3(0.155, 0.120, 0.082) * beam * (is_full > 0.5 ? 0.95 : 1.05);\n"
    "    /* Subtle warm sunlit hangar haze behind AC */\n"
    "    float2 rim_l = (uv - float2(0.38, is_full > 0.5 ? 0.42 : 0.48)) * float2(1.10, 1.30);\n"
    "    col += float3(0.095, 0.074, 0.052) * exp(-dot(rim_l, rim_l) * 3.8);\n"
    "    /* Warm industrial hangar ember glow from lower-right bay */\n"
    "    float2 rim_r = uv - float2(0.82, 0.90);\n"
    "    col += (accent.rgb * 0.40 + float3(0.45, 0.22, 0.07)) * 0.12 * exp(-dot(rim_r, rim_r) * 4.2);\n"
    "    /* Hangar deck + warm floor reflection in full-body view */\n"
    "    if (is_full > 0.5) {\n"
    "        float fy = smoothstep(0.66, 0.92, uv.y);\n"
    "        float cx = abs(uv.x - 0.50);\n"
    "        float ring = exp(-pow((uv.y - 0.84) * 10.0, 2.0)) * exp(-cx * cx * 8.0);\n"
    "        col = lerp(col, float3(0.015, 0.014, 0.013), fy * 0.68);\n"
    "        col += (accent.rgb * 0.35 + float3(0.55, 0.34, 0.14)) * ring * 0.20;\n"
    "    }\n"
    "    /* Fine tactical scanline texture */\n"
    "    float scan = 0.988 + 0.012 * sin(uv.y * 420.0);\n"
    "    /* Soft vignette framing the AC */\n"
    "    float2 v = uv * 2.0 - 1.0;\n"
    "    float vig = 1.0 - saturate(dot(v * float2(0.74, 0.68), v * float2(0.74, 0.68))) * 0.54;\n"
    "    return float4(col * scan * vig, 1.0);\n"
    "}\n";

/* ---- Armored Core V Authentic Paint + Decal + Warm Hangar Mech Shader ---- */
static const char s_ac_vs[] =
    "cbuffer AcCB : register(b0) {\n"
    "    row_major float4x4 mvp;\n"
    "    row_major float4x4 model;\n"
    "    float4 cam_pos;\n"
    "    float4 paint_main;\n"
    "    float4 paint_sub;\n"
    "    float4 paint_sup;\n"
    "    float4 paint_opt;\n"
    "    float4 paint_joint;\n"
    "    float4 paint_glow;\n"
    "    float4 flags;\n"
    "};\n"
    "struct VSIn {\n"
    "    float3 pos     : POSITION;\n"
    "    float3 normal  : NORMAL;\n"
    "    float4 tangent : TANGENT;\n"
    "    float2 uv      : TEXCOORD0;\n"
    "    float2 uv1     : TEXCOORD1;\n"
    "};\n"
    "struct VSOut {\n"
    "    float4 pos   : SV_Position;\n"
    "    float3 wpos  : TEXCOORD0;\n"
    "    float3 wnrm  : TEXCOORD1;\n"
    "    float4 wtan  : TEXCOORD2;\n"
    "    float4 uv01  : TEXCOORD3;\n"
    "};\n"
    "VSOut main(VSIn i) {\n"
    "    VSOut o;\n"
    "    float4 wp = mul(model, float4(i.pos, 1.0));\n"
    "    o.pos  = mul(mvp, float4(i.pos, 1.0));\n"
    "    o.wpos = wp.xyz;\n"
    "    o.wnrm = normalize(mul((float3x3)model, i.normal));\n"
    "    o.wtan = float4(normalize(mul((float3x3)model, i.tangent.xyz)), i.tangent.w);\n"
    "    o.uv01 = float4(i.uv, i.uv1);\n"
    "    return o;\n"
    "}\n";

static const char s_ac_ps[] =
    "Texture2D<float4> t_diff  : register(t0);\n"
    "Texture2D<float4> t_mask  : register(t1);\n"
    "Texture2D<float4> t_nrm   : register(t2);\n"
    "Texture2D<float4> t_spec  : register(t3);\n"
    "Texture2D<float4> t_decal : register(t4);\n"
    "SamplerState smp       : register(s0);\n"
    "SamplerState smp_pt    : register(s1);\n"
    "SamplerState smp_decal : register(s2);\n"
    "cbuffer AcCB : register(b0) {\n"
    "    row_major float4x4 mvp;\n"
    "    row_major float4x4 model;\n"
    "    float4 cam_pos;\n"
    "    float4 paint_main;\n"
    "    float4 paint_sub;\n"
    "    float4 paint_sup;\n"
    "    float4 paint_opt;\n"
    "    float4 paint_joint;\n"
    "    float4 paint_glow;\n"
    "    float4 flags;\n"
    "};\n"
    "struct PSIn {\n"
    "    float4 pos   : SV_Position;\n"
    "    float3 wpos  : TEXCOORD0;\n"
    "    float3 wnrm  : TEXCOORD1;\n"
    "    float4 wtan  : TEXCOORD2;\n"
    "    float4 uv01  : TEXCOORD3;\n"
    "};\n"
    "float3 srgb_to_lin(float3 c) { return pow(max(c, 0.0001), 2.2); }\n"
    "float3 lin_to_srgb(float3 c) { return pow(max(c, 0.0), 1.0 / 2.2); }\n"
    "float3 aces_tonemap(float3 x) {\n"
    "    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));\n"
    "}\n"
    "float4 main(PSIn i, bool front_face : SV_IsFrontFace) : SV_Target {\n"
    "    float2 uv0 = i.uv01.xy;\n"
    "    float2 uv1 = i.uv01.zw;\n"
    "    float4 diff_s = t_diff.Sample(smp, uv0);\n"
    "    /* Point-sample discrete *_c paint zone mask so zone IDs never bleed across UV seams. */\n"
    "    float4 mask_s = t_mask.Sample(smp_pt, uv0);\n"
    "    float4 nrm_s  = t_nrm.Sample(smp, uv0);\n"
    "    float4 spec_s = t_spec.Sample(smp, uv0);\n"
    "    float3 N0 = normalize(i.wnrm) * (front_face ? 1.0 : -1.0);\n"
    "    float3 N = N0;\n"
    "    if (flags.w > 0.5) {\n"
    "        float3 T = i.wtan.xyz - N0 * dot(i.wtan.xyz, N0);\n"
    "        float tl = length(T);\n"
    "        if (tl > 0.001) {\n"
    "            T /= tl;\n"
    "            float3 B = cross(N0, T) * (i.wtan.w < 0.0 ? -1.0 : 1.0);\n"
    "            /* Exact ACV Flver_AC_ColDifSpcBmpColor normal unpack (DXT1/DXT5 compatible) */\n"
    "            float nx = (nrm_s.r * nrm_s.a - 0.5) * 2.0;\n"
    "            float ny = (nrm_s.g * nrm_s.b - 0.5) * 2.0;\n"
    "            float nz = sqrt(saturate(1.0 - nx * nx - ny * ny));\n"
    "            N = normalize(T * (nx * 0.85) + B * (ny * 0.85) + N0 * max(nz, 0.12));\n"
    "        }\n"
    "    }\n"
    "    float3 V = normalize(cam_pos.xyz - i.wpos);\n"
    "    /* Emissive visor / optical sensor shader (ACParts_phong) — preserve vivid saturated hue */\n"
    "    if (flags.x > 0.5) {\n"
    "        float lum = max(diff_s.r, max(diff_s.g, diff_s.b));\n"
    "        float3 glow_lin = srgb_to_lin(paint_glow.rgb);\n"
    "        float ndv = saturate(dot(N, V));\n"
    "        float3 core_hot = glow_lin * 4.4 + float3(0.32, 0.24, 0.16) * pow(saturate(lum), 3.0);\n"
    "        float3 emissive = core_hot * (0.45 + 1.85 * lum) * (0.85 + 0.35 * ndv);\n"
    "        return float4(lin_to_srgb(aces_tonemap(emissive)), 1.0);\n"
    "    }\n"
    "    /* Exact ACV/ACVD Flver_AC_ColDifSpcBmpColorDecal paint zone formula: floor((R - 0.025)*8 + 0.5)\n"
    "     * ACV parts encode Main at zone 6 (R~192); ACVD parts encode Main at zone 7 (R~230). */\n"
    "    int zone = (int)floor((mask_s.r - 0.025) * 8.0 + 0.5);\n"
    "    float3 pcol = float3(0.5, 0.5, 0.5);\n"
    "    if (zone >= 6) {\n"
    "        pcol = paint_main.rgb;\n"
    "    } else if (zone == 5) {\n"
    "        pcol = paint_sub.rgb;\n"
    "    } else if (zone == 4) {\n"
    "        pcol = paint_sup.rgb;\n"
    "    } else if (zone == 3) {\n"
    "        pcol = paint_joint.rgb;\n"
    "    } else if (zone == 2) {\n"
    "        pcol = paint_opt.rgb;\n"
    "    } else if (zone == 1) {\n"
    "        pcol = paint_glow.rgb;\n"
    "    } else if (zone == 0) {\n"
    "        pcol = float3(paint_main.w, paint_sub.w, paint_sup.w);\n"
    "    }\n"
    "    /* Exact ACV StaticDrawParam (+0x228/+0x22C = [0.20, 0.80]) color range and\n"
    "     * exact Flver_AC_ColDifSpcBmpColorDecal.fpo blend (0.5 >= pcol -> Screen,\n"
    "     * pcol > 0.5 -> Multiply): preserves dark cloth folds & crevices on vivid\n"
    "     * red/white paints while delivering deep saturated navy/charcoal on dark paints. */\n"
    "    pcol = lerp(0.20, 0.80, pcol);\n"
    "    float3 hl_mul = 2.0 * diff_s.rgb * pcol;\n"
    "    float3 hl_scr = 1.0 - 2.0 * (1.0 - diff_s.rgb) * (1.0 - pcol);\n"
    "    float3 painted_srgb = saturate(lerp(hl_mul, hl_scr, step(pcol, 0.5)));\n"
    "    float3 base_srgb = lerp(diff_s.rgb, painted_srgb, mask_s.g);\n"
    "    /* Exact ACV g_Decal premultiplied alpha composite on UV1 before lighting. */\n"
    "    float4 decal_s = t_decal.Sample(smp_decal, uv1);\n"
    "    base_srgb = saturate(base_srgb * (1.0 - decal_s.a) + decal_s.rgb);\n"
    "    float3 albedo = pow(max(base_srgb, 0.0001), 1.95);\n"
    "    /* Warm, front-lit ACV Garage Workshop lighting (derived from GarageLighting.bin):\n"
    "     * - Warm tungsten front-three-quarter key illuminating armor plates & decals\n"
    "     * - Warm amber front-left fill so left armor/shield read clearly without dark side\n"
    "     * - Neutral-warm hangar hemisphere ambient + warm deck up-bounce\n"
    "     * - Restrained warm rear edge separation (no icy-blue backlit silhouette) */\n"
    "    float3 L_key    = normalize(float3( 0.40,  0.50, -0.77));\n"
    "    float3 L_fill   = normalize(float3(-0.62,  0.22, -0.75));\n"
    "    float3 L_bounce = normalize(float3( 0.14, -0.82, -0.55));\n"
    "    float3 L_rim    = normalize(float3(-0.52,  0.50,  0.69));\n"
    "    float ndl_k = saturate(dot(N, L_key));\n"
    "    float ndl_f = saturate(dot(N, L_fill));\n"
    "    float ndl_b = saturate(dot(N, L_bounce));\n"
    "    float ndl_r = saturate(dot(N, L_rim));\n"
    "    float ndv   = saturate(dot(N, V));\n"
    "    /* Drive specular from ACV *_s map so matte paint stays grounded & metal edges gleam. */\n"
    "    float spec_val  = saturate(dot(spec_s.rgb, float3(0.333, 0.333, 0.333)));\n"
    "    float shininess = lerp(18.0, 88.0, spec_val);\n"
    "    float3 H_key  = normalize(L_key  + V);\n"
    "    float3 H_fill = normalize(L_fill + V);\n"
    "    float3 H_rim  = normalize(L_rim  + V);\n"
    "    float sp_k = pow(saturate(dot(N, H_key)),  shininess) * (spec_val * spec_val * 2.30);\n"
    "    float sp_b = pow(saturate(dot(N, H_key)),  10.0)      * (0.03 + 0.12 * spec_val);\n"
    "    float sp_f = pow(saturate(dot(N, H_fill)), 28.0)      * (spec_val * 0.50);\n"
    "    float sp_r = pow(saturate(dot(N, H_rim)),  26.0)      * (spec_val * 0.26);\n"
    "    float fres = pow(1.0 - ndv, 3.8) * (0.05 + 0.22 * spec_val);\n"
    "    /* Warm industrial hangar hemisphere ambient */\n"
    "    float3 amb = lerp(float3(0.115, 0.096, 0.080), float3(0.245, 0.228, 0.208), N.y * 0.5 + 0.5);\n"
    "    float3 spec_tint = lerp(float3(1.00, 0.94, 0.87), albedo * 1.25 + 0.32, 0.24);\n"
    "    float3 key_c    = float3(1.13, 1.01, 0.88) * 2.50;\n"
    "    float3 fill_c   = float3(0.98, 0.88, 0.76) * 0.86;\n"
    "    float3 bounce_c = float3(1.00, 0.78, 0.56) * 0.32;\n"
    "    float3 rim_c    = float3(1.00, 0.82, 0.62) * 0.42;\n"
    "    float3 lit;\n"
    "    if (cam_pos.w < 0.5) {\n"
    "        /* Holographic tactical projection behind Hub logos: flat key + strong Fresnel rim + scanlines */\n"
    "        float3 L_holo  = normalize(float3(-0.78, 0.36, -0.50));\n"
    "        float  ndl_h   = saturate(dot(N, L_holo));\n"
    "        float  rim_h   = pow(1.0 - ndv, 2.15);\n"
    "        float  luma    = saturate(dot(albedo, float3(0.299, 0.587, 0.114)));\n"
    "        float  scan    = 0.78 + 0.22 * sin(i.pos.y * 1.570796);\n"
    "        float3 holo_c  = float3(0.16, 0.74, 1.00);\n"
    "        float3 core_c  = float3(0.58, 0.94, 1.00);\n"
    "        float  shade   = (0.20 + 0.55 * ndl_h + 0.30 * luma) * scan;\n"
    "        float3 col_h   = (holo_c * shade + core_c * rim_h * 1.35 * scan) * 1.15;\n"
    "        float  alpha_h = saturate((0.34 + 0.52 * rim_h + 0.18 * ndl_h) * scan);\n"
    "        return float4(lin_to_srgb(aces_tonemap(col_h)), alpha_h);\n"
    "    } else {\n"
    "        float key_wrap  = pow(ndl_k, 1.02);\n"
    "        lit = albedo * (amb + key_c * key_wrap + fill_c * ndl_f + bounce_c * ndl_b + rim_c * ndl_r * 0.15);\n"
    "        lit += spec_tint * (key_c * (sp_k * 0.72 + sp_b * 0.45) + fill_c * sp_f * 0.45 + rim_c * sp_r * 0.28);\n"
    "        lit += rim_c * fres * (0.16 + 0.45 * saturate(dot(N, L_rim) * 0.5 + 0.5));\n"
    "        float ground_ao = lerp(0.58, 1.0, smoothstep(flags.y, flags.y + 1.25, i.wpos.y));\n"
    "        lit *= ground_ao;\n"
    "    }\n"
    "    return float4(lin_to_srgb(aces_tonemap(lit)), 1.0);\n"
    "}\n";

/* ---- Math Helpers (Row-Major 4x4, Right-Handed D3D12 Clip Z in [0..1]) ---- */
static Mat4 mat4_mul(const Mat4* a, const Mat4* b)
{
    Mat4 r;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a->m[i * 4 + k] * b->m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    }
    return r;
}

static Mat4 mat4_rot_y(float angle, float pivot_x, float pivot_z)
{
    const float c = cosf(angle), s = sinf(angle);
    Mat4 r;
    memset(&r, 0, sizeof r);
    r.m[0]  =  c; r.m[2]  = s; r.m[3]  = pivot_x - c * pivot_x - s * pivot_z;
    r.m[5]  = 1.0f;
    r.m[8]  = -s; r.m[10] = c; r.m[11] = pivot_z + s * pivot_x - c * pivot_z;
    r.m[15] = 1.0f;
    return r;
}

static Mat4 mat4_look_at_rh(const float eye[3], const float target[3], const float up[3])
{
    float f[3] = { target[0] - eye[0], target[1] - eye[1], target[2] - eye[2] };
    float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (fl < 1e-6f) fl = 1.0f;
    f[0] /= fl; f[1] /= fl; f[2] /= fl;

    float r[3] = {
        f[1] * up[2] - f[2] * up[1],
        f[2] * up[0] - f[0] * up[2],
        f[0] * up[1] - f[1] * up[0]
    };
    float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    if (rl < 1e-6f) rl = 1.0f;
    r[0] /= rl; r[1] /= rl; r[2] /= rl;

    float u[3] = {
        r[1] * f[2] - r[2] * f[1],
        r[2] * f[0] - r[0] * f[2],
        r[0] * f[1] - r[1] * f[0]
    };

    Mat4 M;
    M.m[0]  =  r[0]; M.m[1]  =  r[1]; M.m[2]  =  r[2]; M.m[3]  = -(r[0]*eye[0] + r[1]*eye[1] + r[2]*eye[2]);
    M.m[4]  =  u[0]; M.m[5]  =  u[1]; M.m[6]  =  u[2]; M.m[7]  = -(u[0]*eye[0] + u[1]*eye[1] + u[2]*eye[2]);
    M.m[8]  = -f[0]; M.m[9]  = -f[1]; M.m[10] = -f[2]; M.m[11] =  (f[0]*eye[0] + f[1]*eye[1] + f[2]*eye[2]);
    M.m[12] =  0.0f; M.m[13] =  0.0f; M.m[14] =  0.0f; M.m[15] =  1.0f;
    return M;
}

static Mat4 mat4_persp_rh_zo(float fov_y_rad, float aspect, float zn, float zf)
{
    const float f = 1.0f / tanf(fov_y_rad * 0.5f);
    Mat4 M;
    memset(&M, 0, sizeof M);
    M.m[0]  = f / aspect;
    M.m[5]  = f;
    M.m[10] = zf / (zn - zf);
    M.m[11] = (zf * zn) / (zn - zf);
    M.m[14] = -1.0f;
    return M;
}

static void unpack_rgba_f(uint32_t rgba, float out[4])
{
    out[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f;
    out[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f;
    out[2] = (float)((rgba >>  8) & 0xFFu) / 255.0f;
    out[3] = (float)((rgba >>  0) & 0xFFu) / 255.0f;
}

static int prev_device_removed(const AcvAcPreviewD3D12* p)
{
    return (p && p->dev && p->dev->lpVtbl->GetDeviceRemovedReason(p->dev) != S_OK) ? 1 : 0;
}

static int prev_wait_fence(AcvAcPreviewD3D12* p, uint64_t val, DWORD timeout_ms)
{
    if (val == 0) return 1;
    if (!p || !p->fence || !p->fence_ev || val == UINT64_MAX || p->gpu_lost) return 0;
    UINT64 cur = p->fence->lpVtbl->GetCompletedValue(p->fence);
    if (cur == UINT64_MAX) { p->gpu_lost = 1; return 0; }
    if (cur >= val) return 1;
    if (FAILED(p->fence->lpVtbl->SetEventOnCompletion(p->fence, val, p->fence_ev))) return 0;
    WaitForSingleObject(p->fence_ev, timeout_ms);
    cur = p->fence->lpVtbl->GetCompletedValue(p->fence);
    if (cur == UINT64_MAX) { p->gpu_lost = 1; return 0; }
    return cur >= val ? 1 : 0;
}

static int prev_create_rtts(AcvAcPreviewD3D12* p)
{
    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    const unsigned ws[2] = { ACV_PREV_HEAD_W, ACV_PREV_FULL_W };
    const unsigned hs[2] = { ACV_PREV_HEAD_H, ACV_PREV_FULL_H };
    ID3D12Resource** rtts[2] = { &p->rtt_head, &p->rtt_full };
    ID3D12Resource** dsvs[2] = { &p->dsv_head, &p->dsv_full };

    D3D12_CPU_DESCRIPTOR_HANDLE rtv_h, dsv_h;
    p->rtv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(p->rtv_heap, &rtv_h);
    p->dsv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(p->dsv_heap, &dsv_h);

    for (int i = 0; i < 2; i++) {
        D3D12_RESOURCE_DESC cd;
        memset(&cd, 0, sizeof cd);
        cd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        cd.Width = ws[i];
        cd.Height = hs[i];
        cd.DepthOrArraySize = 1;
        cd.MipLevels = 1;
        cd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        cd.SampleDesc.Count = 1;
        cd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE cv;
        memset(&cv, 0, sizeof cv);
        cv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (i == 0) {
            /* Headshot renders on transparent alpha so it composites cleanly in front of the centered Hub logo. */
            cv.Color[0] = 0.0f; cv.Color[1] = 0.0f; cv.Color[2] = 0.0f; cv.Color[3] = 0.0f;
        } else {
            cv.Color[0] = 0.03f; cv.Color[1] = 0.042f; cv.Color[2] = 0.058f; cv.Color[3] = 1.0f;
        }

        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &cd,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv, &IID_ID3D12Resource, (void**)rtts[i]))) {
            return 0;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE rh = rtv_h;
        rh.ptr += (SIZE_T)i * p->rtv_inc;
        p->dev->lpVtbl->CreateRenderTargetView(p->dev, *rtts[i], NULL, rh);

        D3D12_RESOURCE_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        dd.Width = ws[i];
        dd.Height = hs[i];
        dd.DepthOrArraySize = 1;
        dd.MipLevels = 1;
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.SampleDesc.Count = 1;
        dd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

        D3D12_CLEAR_VALUE dcv;
        memset(&dcv, 0, sizeof dcv);
        dcv.Format = DXGI_FORMAT_D32_FLOAT;
        dcv.DepthStencil.Depth = 1.0f;

        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &dd,
                D3D12_RESOURCE_STATE_DEPTH_WRITE, &dcv, &IID_ID3D12Resource, (void**)dsvs[i]))) {
            return 0;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE dh = dsv_h;
        dh.ptr += (SIZE_T)i * p->dsv_inc;
        p->dev->lpVtbl->CreateDepthStencilView(p->dev, *dsvs[i], NULL, dh);
    }
    return 1;
}

static int prev_create_fallbacks(AcvAcPreviewD3D12* p)
{
    static const uint8_t px[5][4] = {
        { 180, 180, 180, 255 }, /* 0: neutral grey diffuse */
        { 193, 255,   0, 255 }, /* 1: Main paint zone mask (idx=6, full paint weight) */
        { 128, 128, 255, 255 }, /* 2: flat tangent normal */
        {  64,  64,  64, 255 }, /* 3: neutral specular */
        {   0,   0,   0,   0 }, /* 4: empty transparent decal atlas */
    };
    D3D12_HEAP_PROPERTIES hp, hu;
    memset(&hp, 0, sizeof hp); hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&hu, 0, sizeof hu); hu.Type = D3D12_HEAP_TYPE_UPLOAD;

    for (int i = 0; i < 5; i++) {
        D3D12_RESOURCE_DESC td;
        memset(&td, 0, sizeof td);
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = 1; td.Height = 1; td.DepthOrArraySize = 1; td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&p->fb_tex[i])))
            return 0;

        D3D12_RESOURCE_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = 256; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&p->fb_up[i])))
            return 0;

        void* mp = NULL;
        D3D12_RANGE nr = { 0, 0 };
        if (FAILED(p->fb_up[i]->lpVtbl->Map(p->fb_up[i], 0, &nr, &mp)) || !mp) return 0;
        memcpy(mp, px[i], 4);
        p->fb_up[i]->lpVtbl->Unmap(p->fb_up[i], 0, NULL);
    }
    return 1;
}

static int prev_build_pipelines(AcvAcPreviewD3D12* p)
{
    ID3DBlob *bg_vb = NULL, *bg_pb = NULL, *ac_vb = NULL, *ac_pb = NULL, *rsb = NULL, *err = NULL;
    HRESULT hr = D3DCompile(s_bg_vs, sizeof(s_bg_vs) - 1, "acv_prev_bg_vs", NULL, NULL,
                            "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bg_vb, &err);
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_bg_ps, sizeof(s_bg_ps) - 1, "acv_prev_bg_ps", NULL, NULL,
                        "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bg_pb, &err);
    }
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_ac_vs, sizeof(s_ac_vs) - 1, "acv_prev_ac_vs", NULL, NULL,
                        "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ac_vb, &err);
    }
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_ac_ps, sizeof(s_ac_ps) - 1, "acv_prev_ac_ps", NULL, NULL,
                        "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ac_pb, &err);
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[ACV-3D] shader compile failed: %s\n",
                err ? (const char*)err->lpVtbl->GetBufferPointer(err) : "?");
        goto fail;
    }

    /* 1. Backdrop root signature (8 32-bit constants at b0) & PSO */
    {
        D3D12_ROOT_PARAMETER rp;
        memset(&rp, 0, sizeof rp);
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp.Constants.ShaderRegister = 0;
        rp.Constants.Num32BitValues = 8;
        rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd;
        memset(&rsd, 0, sizeof rsd);
        rsd.NumParameters = 1;
        rsd.pParameters = &rp;
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err);
        if (SUCCEEDED(hr))
            hr = p->dev->lpVtbl->CreateRootSignature(p->dev, 0,
                rsb->lpVtbl->GetBufferPointer(rsb), rsb->lpVtbl->GetBufferSize(rsb),
                &IID_ID3D12RootSignature, (void**)&p->rs_bg);
        if (rsb) { rsb->lpVtbl->Release(rsb); rsb = NULL; }
        if (FAILED(hr)) goto fail;

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
        memset(&pd, 0, sizeof pd);
        pd.pRootSignature = p->rs_bg;
        pd.VS.pShaderBytecode = bg_vb->lpVtbl->GetBufferPointer(bg_vb);
        pd.VS.BytecodeLength  = bg_vb->lpVtbl->GetBufferSize(bg_vb);
        pd.PS.pShaderBytecode = bg_pb->lpVtbl->GetBufferPointer(bg_pb);
        pd.PS.BytecodeLength  = bg_pb->lpVtbl->GetBufferSize(bg_pb);
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = FALSE;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.DepthStencilState.DepthEnable = FALSE;
        pd.SampleMask = UINT_MAX;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        pd.SampleDesc.Count = 1;
        hr = p->dev->lpVtbl->CreateGraphicsPipelineState(p->dev, &pd,
            &IID_ID3D12PipelineState, (void**)&p->pso_bg);
        if (FAILED(hr)) goto fail;
    }

    /* 2. 3D AC root signature (CBV b0 + 5-SRV descriptor table t0..t4 + 3 static samplers) & PSO */
    {
        D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, ACV_PREV_SRVS_PER_MAT, 0, 0,
                                         D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
        D3D12_ROOT_PARAMETER rp[2];
        memset(rp, 0, sizeof rp);
        rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rp[0].Descriptor.ShaderRegister = 0;
        rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp[1].DescriptorTable.NumDescriptorRanges = 1;
        rp[1].DescriptorTable.pDescriptorRanges = &range;
        rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC smps[3];
        memset(smps, 0, sizeof smps);
        /* s0: Anisotropic wrap sampler for diffuse, normal, and specular maps */
        smps[0].Filter = D3D12_FILTER_ANISOTROPIC;
        smps[0].MaxAnisotropy = 8;
        smps[0].AddressU = smps[0].AddressV = smps[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        smps[0].MaxLOD = D3D12_FLOAT32_MAX;
        smps[0].ShaderRegister = 0;
        smps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        /* s1: Point wrap sampler for discrete *_c paint zone masks (zero color-zone bleed) */
        smps[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        smps[1].AddressU = smps[1].AddressV = smps[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        smps[1].MaxLOD = D3D12_FLOAT32_MAX;
        smps[1].ShaderRegister = 1;
        smps[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        /* s2: Linear transparent-border sampler for UV1 g_Decal atlas (prevents out-of-range UV1 wrap) */
        smps[2].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        smps[2].AddressU = smps[2].AddressV = smps[2].AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        smps[2].BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
        smps[2].MaxLOD = D3D12_FLOAT32_MAX;
        smps[2].ShaderRegister = 2;
        smps[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsd;
        memset(&rsd, 0, sizeof rsd);
        rsd.NumParameters = 2;
        rsd.pParameters = rp;
        rsd.NumStaticSamplers = 3;
        rsd.pStaticSamplers = smps;
        rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err);
        if (SUCCEEDED(hr))
            hr = p->dev->lpVtbl->CreateRootSignature(p->dev, 0,
                rsb->lpVtbl->GetBufferPointer(rsb), rsb->lpVtbl->GetBufferSize(rsb),
                &IID_ID3D12RootSignature, (void**)&p->rs_ac);
        if (rsb) { rsb->lpVtbl->Release(rsb); rsb = NULL; }
        if (FAILED(hr)) goto fail;

        static const D3D12_INPUT_ELEMENT_DESC il[5] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TANGENT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 40, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
        memset(&pd, 0, sizeof pd);
        pd.pRootSignature = p->rs_ac;
        pd.VS.pShaderBytecode = ac_vb->lpVtbl->GetBufferPointer(ac_vb);
        pd.VS.BytecodeLength  = ac_vb->lpVtbl->GetBufferSize(ac_vb);
        pd.PS.pShaderBytecode = ac_pb->lpVtbl->GetBufferPointer(ac_pb);
        pd.PS.BytecodeLength  = ac_pb->lpVtbl->GetBufferSize(ac_pb);
        pd.InputLayout.pInputElementDescs = il;
        pd.InputLayout.NumElements = 5;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.FrontCounterClockwise = TRUE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.DepthStencilState.DepthEnable = TRUE;
        pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        pd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        pd.SampleMask = UINT_MAX;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        pd.SampleDesc.Count = 1;
        hr = p->dev->lpVtbl->CreateGraphicsPipelineState(p->dev, &pd,
            &IID_ID3D12PipelineState, (void**)&p->pso_ac);
        if (FAILED(hr)) goto fail;
    }

    bg_vb->lpVtbl->Release(bg_vb);
    bg_pb->lpVtbl->Release(bg_pb);
    ac_vb->lpVtbl->Release(ac_vb);
    ac_pb->lpVtbl->Release(ac_pb);
    if (err) err->lpVtbl->Release(err);
    return 1;

fail:
    if (bg_vb) bg_vb->lpVtbl->Release(bg_vb);
    if (bg_pb) bg_pb->lpVtbl->Release(bg_pb);
    if (ac_vb) ac_vb->lpVtbl->Release(ac_vb);
    if (ac_pb) ac_pb->lpVtbl->Release(ac_pb);
    if (rsb)   rsb->lpVtbl->Release(rsb);
    if (err)   err->lpVtbl->Release(err);
    return 0;
}

AcvAcPreviewD3D12* acv_ac_preview_create(void* device, void* queue, unsigned buffer_count)
{
    if (!device || !queue) return NULL;
    AcvAcPreviewD3D12* p = (AcvAcPreviewD3D12*)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->dev = (ID3D12Device*)device;
    p->queue = (ID3D12CommandQueue*)queue;
    p->buf_count = buffer_count ? (buffer_count > ACV_PREV_MAX_BUFFERS ? ACV_PREV_MAX_BUFFERS : buffer_count) : 2u;
    p->glow_accent[0] = 0.90f; p->glow_accent[1] = 0.45f; p->glow_accent[2] = 0.14f;

    D3D12_DESCRIPTOR_HEAP_DESC hd;
    memset(&hd, 0, sizeof hd);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 2;
    if (FAILED(p->dev->lpVtbl->CreateDescriptorHeap(p->dev, &hd, &IID_ID3D12DescriptorHeap, (void**)&p->rtv_heap))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    p->rtv_inc = p->dev->lpVtbl->GetDescriptorHandleIncrementSize(p->dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    memset(&hd, 0, sizeof hd);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    hd.NumDescriptors = 2;
    if (FAILED(p->dev->lpVtbl->CreateDescriptorHeap(p->dev, &hd, &IID_ID3D12DescriptorHeap, (void**)&p->dsv_heap))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    p->dsv_inc = p->dev->lpVtbl->GetDescriptorHandleIncrementSize(p->dev, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    memset(&hd, 0, sizeof hd);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = ACV_PREV_MAX_MATS * ACV_PREV_SRVS_PER_MAT;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(p->dev->lpVtbl->CreateDescriptorHeap(p->dev, &hd, &IID_ID3D12DescriptorHeap, (void**)&p->srv_heap))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    p->srv_inc = p->dev->lpVtbl->GetDescriptorHandleIncrementSize(p->dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    for (unsigned i = 0; i < p->buf_count; i++) {
        if (FAILED(p->dev->lpVtbl->CreateCommandAllocator(p->dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
                &IID_ID3D12CommandAllocator, (void**)&p->alloc[i]))) {
            acv_ac_preview_destroy(p); return NULL;
        }
    }
    if (FAILED(p->dev->lpVtbl->CreateCommandList(p->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            p->alloc[0], NULL, &IID_ID3D12GraphicsCommandList, (void**)&p->cl))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    p->cl->lpVtbl->Close(p->cl);

    if (FAILED(p->dev->lpVtbl->CreateFence(p->dev, 0, D3D12_FENCE_FLAG_NONE,
            &IID_ID3D12Fence, (void**)&p->fence))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    p->fence_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!p->fence_ev) { acv_ac_preview_destroy(p); return NULL; }

    /* CB upload ring: buf_count * 2 views * ACV_PREV_MAX_MATS * 256B */
    D3D12_HEAP_PROPERTIES hu;
    memset(&hu, 0, sizeof hu); hu.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)p->buf_count * 2u * ACV_PREV_MAX_MATS * ACV_PREV_CB_STRIDE;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&p->cb_buf))) {
        acv_ac_preview_destroy(p); return NULL;
    }
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(p->cb_buf->lpVtbl->Map(p->cb_buf, 0, &nr, (void**)&p->cb_mapped)) || !p->cb_mapped) {
        acv_ac_preview_destroy(p); return NULL;
    }

    if (!prev_create_rtts(p) || !prev_create_fallbacks(p) || !prev_build_pipelines(p)) {
        acv_ac_preview_destroy(p); return NULL;
    }
    return p;
}

static int prev_clear_scene_internal(AcvAcPreviewD3D12* p)
{
    if (!p) return 0;
    if (p->fence_seq > 0 && !prev_wait_fence(p, p->fence_seq, 5000)) {
        if (!prev_device_removed(p)) {
            p->has_scene = 0;
            return 0; /* Keep GPU objects alive while queue may still read them */
        }
    }
    if (p->vb) { p->vb->lpVtbl->Release(p->vb); p->vb = NULL; }
    if (p->ib) { p->ib->lpVtbl->Release(p->ib); p->ib = NULL; }
    for (uint32_t i = 0; i < p->scene_tex_count; i++) {
        if (p->scene_tex[i]) {
            p->scene_tex[i]->lpVtbl->Release(p->scene_tex[i]);
            p->scene_tex[i] = NULL;
        }
    }
    p->scene_tex_count = 0;
    free(p->submeshes);
    p->submeshes = NULL;
    p->submesh_count = 0;
    p->material_count = 0;
    p->has_scene = 0;
    return 1;
}

void acv_ac_preview_clear_scene(AcvAcPreviewD3D12* p)
{
    (void)prev_clear_scene_internal(p);
}

void acv_ac_preview_destroy(AcvAcPreviewD3D12* p)
{
    if (!p) return;
    int gpu_idle = 1;
    if (p->fence && p->fence_seq > 0) {
        gpu_idle = prev_wait_fence(p, p->fence_seq, 5000);
        if (!gpu_idle && prev_device_removed(p)) {
            gpu_idle = 1;
        }
    }
    if (gpu_idle) {
        prev_clear_scene_internal(p);
        if (p->cb_buf) {
            if (p->cb_mapped) p->cb_buf->lpVtbl->Unmap(p->cb_buf, 0, NULL);
            p->cb_buf->lpVtbl->Release(p->cb_buf);
        }
        for (int i = 0; i < 5; i++) {
            if (p->fb_up[i])  p->fb_up[i]->lpVtbl->Release(p->fb_up[i]);
            if (p->fb_tex[i]) p->fb_tex[i]->lpVtbl->Release(p->fb_tex[i]);
        }
        if (p->rtt_head) p->rtt_head->lpVtbl->Release(p->rtt_head);
        if (p->dsv_head) p->dsv_head->lpVtbl->Release(p->dsv_head);
        if (p->rtt_full) p->rtt_full->lpVtbl->Release(p->rtt_full);
        if (p->dsv_full) p->dsv_full->lpVtbl->Release(p->dsv_full);
        if (p->srv_heap) p->srv_heap->lpVtbl->Release(p->srv_heap);
        if (p->dsv_heap) p->dsv_heap->lpVtbl->Release(p->dsv_heap);
        if (p->rtv_heap) p->rtv_heap->lpVtbl->Release(p->rtv_heap);
        if (p->pso_ac)   p->pso_ac->lpVtbl->Release(p->pso_ac);
        if (p->rs_ac)    p->rs_ac->lpVtbl->Release(p->rs_ac);
        if (p->pso_bg)   p->pso_bg->lpVtbl->Release(p->pso_bg);
        if (p->rs_bg)    p->rs_bg->lpVtbl->Release(p->rs_bg);
        if (p->cl)       p->cl->lpVtbl->Release(p->cl);
        for (unsigned i = 0; i < ACV_PREV_MAX_BUFFERS; i++)
            if (p->alloc[i]) p->alloc[i]->lpVtbl->Release(p->alloc[i]);
        if (p->fence)    p->fence->lpVtbl->Release(p->fence);
        if (p->fence_ev) CloseHandle(p->fence_ev);
    }
    free(p);
}

int acv_ac_preview_upload_scene(AcvAcPreviewD3D12* p, const AcvAcPreviewSceneDesc* desc)
{
    if (!p || p->gpu_lost || !desc || !desc->vertices || !desc->vertex_count ||
        !desc->indices || !desc->index_count || !desc->submeshes || !desc->submesh_count ||
        desc->submesh_count > 4096u ||
        desc->vertex_count > UINT32_MAX / (uint32_t)sizeof(AcvAcPreviewVertex) ||
        desc->index_count  > UINT32_MAX / (uint32_t)sizeof(uint32_t)) {
        return 0;
    }
    for (uint32_t i = 0; i < desc->submesh_count; i++) {
        const AcvAcPreviewSubmesh* sm = &desc->submeshes[i];
        if (sm->index_offset > desc->index_count ||
            sm->index_count > desc->index_count - sm->index_offset) {
            return 0;
        }
    }

    if (!prev_clear_scene_internal(p)) return 0;

    D3D12_HEAP_PROPERTIES hp, hu;
    memset(&hp, 0, sizeof hp); hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&hu, 0, sizeof hu); hu.Type = D3D12_HEAP_TYPE_UPLOAD;

    ID3D12Resource* vb_up = NULL;
    ID3D12Resource* ib_up = NULL;
    ID3D12Resource* tex_up[ACV_PREV_MAX_TEX];
    memset(tex_up, 0, sizeof tex_up);

    const uint32_t vb_sz = desc->vertex_count * (uint32_t)sizeof(AcvAcPreviewVertex);
    const uint32_t ib_sz = desc->index_count * (uint32_t)sizeof(uint32_t);
    p->vb_bytes = vb_sz;
    p->ib_bytes = ib_sz;

    /* Create VB + IB in DEFAULT heap and temporary UPLOAD staging buffers. */
    D3D12_RESOURCE_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    bd.Width = vb_sz;
    if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&p->vb)) ||
        FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&vb_up))) {
        goto fail;
    }
    {
        void* mp = NULL; D3D12_RANGE nr = { 0, 0 };
        if (FAILED(vb_up->lpVtbl->Map(vb_up, 0, &nr, &mp)) || !mp) goto fail;
        memcpy(mp, desc->vertices, vb_sz);
        vb_up->lpVtbl->Unmap(vb_up, 0, NULL);
    }

    bd.Width = ib_sz;
    if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&p->ib)) ||
        FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ib_up))) {
        goto fail;
    }
    {
        void* mp = NULL; D3D12_RANGE nr = { 0, 0 };
        if (FAILED(ib_up->lpVtbl->Map(ib_up, 0, &nr, &mp)) || !mp) goto fail;
        memcpy(mp, desc->indices, ib_sz);
        ib_up->lpVtbl->Unmap(ib_up, 0, NULL);
    }

    /* Create textures in DEFAULT heap + temporary UPLOAD staging buffers. */
    const uint32_t tcnt = desc->texture_count > ACV_PREV_MAX_TEX ? ACV_PREV_MAX_TEX : desc->texture_count;
    p->scene_tex_count = tcnt;
    for (uint32_t i = 0; i < tcnt; i++) {
        const AcvAcPreviewTexture* t = &desc->textures[i];
        if (!t->rgba || t->width == 0 || t->height == 0 || t->width > 2048 || t->height > 2048) continue;
        const UINT pitch = ((t->width * 4u) + 255u) & ~255u;

        D3D12_RESOURCE_DESC td;
        memset(&td, 0, sizeof td);
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = t->width; td.Height = t->height; td.DepthOrArraySize = 1; td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&p->scene_tex[i])))
            continue;

        bd.Width = (UINT64)pitch * t->height;
        if (FAILED(p->dev->lpVtbl->CreateCommittedResource(p->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&tex_up[i]))) {
            p->scene_tex[i]->lpVtbl->Release(p->scene_tex[i]);
            p->scene_tex[i] = NULL;
            continue;
        }
        void* mp = NULL; D3D12_RANGE nr = { 0, 0 };
        if (SUCCEEDED(tex_up[i]->lpVtbl->Map(tex_up[i], 0, &nr, &mp)) && mp) {
            for (uint32_t y = 0; y < t->height; y++) {
                memcpy((uint8_t*)mp + (size_t)y * pitch,
                       t->rgba + (size_t)y * (size_t)t->width * 4u, (size_t)t->width * 4u);
            }
            tex_up[i]->lpVtbl->Unmap(tex_up[i], 0, NULL);
        }
    }

    /* Record and execute synchronous one-time upload command list so staging buffers can be freed cleanly. */
    if (FAILED(p->alloc[0]->lpVtbl->Reset(p->alloc[0]))) goto fail;
    if (FAILED(p->cl->lpVtbl->Reset(p->cl, p->alloc[0], NULL))) goto fail;

    if (!p->fb_uploaded) {
        for (int i = 0; i < 5; i++) {
            D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
            memset(&dloc, 0, sizeof dloc); memset(&sloc, 0, sizeof sloc);
            dloc.pResource = p->fb_tex[i];
            dloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            sloc.pResource = p->fb_up[i];
            sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            sloc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sloc.PlacedFootprint.Footprint.Width = 1;
            sloc.PlacedFootprint.Footprint.Height = 1;
            sloc.PlacedFootprint.Footprint.Depth = 1;
            sloc.PlacedFootprint.Footprint.RowPitch = 256;
            p->cl->lpVtbl->CopyTextureRegion(p->cl, &dloc, 0, 0, 0, &sloc, NULL);

            D3D12_RESOURCE_BARRIER b;
            memset(&b, 0, sizeof b);
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = p->fb_tex[i];
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            p->cl->lpVtbl->ResourceBarrier(p->cl, 1, &b);
        }
    }

    p->cl->lpVtbl->CopyBufferRegion(p->cl, p->vb, 0, vb_up, 0, vb_sz);
    p->cl->lpVtbl->CopyBufferRegion(p->cl, p->ib, 0, ib_up, 0, ib_sz);
    {
        D3D12_RESOURCE_BARRIER b[2];
        memset(b, 0, sizeof b);
        b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[0].Transition.pResource = p->vb;
        b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[1].Transition.pResource = p->ib;
        b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_INDEX_BUFFER;
        b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        p->cl->lpVtbl->ResourceBarrier(p->cl, 2, b);
    }

    for (uint32_t i = 0; i < tcnt; i++) {
        if (!p->scene_tex[i] || !tex_up[i]) continue;
        const AcvAcPreviewTexture* t = &desc->textures[i];
        const UINT pitch = ((t->width * 4u) + 255u) & ~255u;
        D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
        memset(&dloc, 0, sizeof dloc); memset(&sloc, 0, sizeof sloc);
        dloc.pResource = p->scene_tex[i];
        dloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        sloc.pResource = tex_up[i];
        sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sloc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sloc.PlacedFootprint.Footprint.Width = t->width;
        sloc.PlacedFootprint.Footprint.Height = t->height;
        sloc.PlacedFootprint.Footprint.Depth = 1;
        sloc.PlacedFootprint.Footprint.RowPitch = pitch;
        p->cl->lpVtbl->CopyTextureRegion(p->cl, &dloc, 0, 0, 0, &sloc, NULL);

        D3D12_RESOURCE_BARRIER tb;
        memset(&tb, 0, sizeof tb);
        tb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        tb.Transition.pResource = p->scene_tex[i];
        tb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        tb.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        tb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        p->cl->lpVtbl->ResourceBarrier(p->cl, 1, &tb);
    }

    if (FAILED(p->cl->lpVtbl->Close(p->cl))) goto fail;
    {
        ID3D12CommandList* lists[1] = { (ID3D12CommandList*)p->cl };
        rsx_d3d12_queue_lock();
        p->queue->lpVtbl->ExecuteCommandLists(p->queue, 1, lists);
        const uint64_t seq = p->fence_seq + 1;
        const HRESULT sig_hr = p->queue->lpVtbl->Signal(p->queue, p->fence, seq);
        rsx_d3d12_queue_unlock();
        if (FAILED(sig_hr)) {
            p->gpu_lost = 1;
            p->fence_seq = UINT64_MAX;
            /* Retain staging buffers if GPU may still be executing copy commands. */
            if (!prev_device_removed(p)) return 0;
            goto fail;
        }
        p->fence_seq = seq;
        if (!prev_wait_fence(p, seq, 5000)) {
            p->gpu_lost = 1;
            if (!prev_device_removed(p)) return 0;
            goto fail;
        }
        p->fb_uploaded = 1;
    }

    /* Release temporary upload buffers now that GPU upload completed. */
    vb_up->lpVtbl->Release(vb_up); vb_up = NULL;
    ib_up->lpVtbl->Release(ib_up); ib_up = NULL;
    for (uint32_t i = 0; i < tcnt; i++) {
        if (tex_up[i]) { tex_up[i]->lpVtbl->Release(tex_up[i]); tex_up[i] = NULL; }
    }

    /* Populate material SRV table (5 SRVs per material: diffuse, mask, normal, spec, decal). */
    const uint32_t mcnt = desc->material_count > ACV_PREV_MAX_MATS ? ACV_PREV_MAX_MATS : desc->material_count;
    p->material_count = mcnt ? mcnt : 1u;
    D3D12_CPU_DESCRIPTOR_HANDLE sh_base;
    p->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(p->srv_heap, &sh_base);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;

    for (uint32_t m = 0; m < p->material_count; m++) {
        const AcvAcPreviewMaterial* src = (m < desc->material_count) ? &desc->materials[m] : NULL;
        GpuMaterial* gm = &p->materials[m];
        memset(gm, 0, sizeof *gm);
        ID3D12Resource* res[5] = { p->fb_tex[0], p->fb_tex[1], p->fb_tex[2], p->fb_tex[3], p->fb_tex[4] };
        if (src) {
            for (int k = 0; k < 6; k++) unpack_rgba_f(src->paint_rgba[k], gm->paint[k]);
            unpack_rgba_f(src->extra_rgba ? src->extra_rgba : 0x808080FFu, gm->extra);
            gm->is_emissive = src->is_emissive;
            if (src->diffuse_tex >= 0 && (uint32_t)src->diffuse_tex < tcnt && p->scene_tex[src->diffuse_tex])
                res[0] = p->scene_tex[src->diffuse_tex];
            if (src->mask_tex >= 0 && (uint32_t)src->mask_tex < tcnt && p->scene_tex[src->mask_tex])
                res[1] = p->scene_tex[src->mask_tex];
            if (src->normal_tex >= 0 && (uint32_t)src->normal_tex < tcnt && p->scene_tex[src->normal_tex]) {
                res[2] = p->scene_tex[src->normal_tex];
                gm->has_normal = 1;
            }
            if (src->spec_tex >= 0 && (uint32_t)src->spec_tex < tcnt && p->scene_tex[src->spec_tex])
                res[3] = p->scene_tex[src->spec_tex];
            if (src->decal_tex >= 0 && (uint32_t)src->decal_tex < tcnt && p->scene_tex[src->decal_tex])
                res[4] = p->scene_tex[src->decal_tex];
        } else {
            for (int k = 0; k < 6; k++) unpack_rgba_f(0x808080FFu, gm->paint[k]);
            unpack_rgba_f(0x808080FFu, gm->extra);
        }
        for (uint32_t s = 0; s < ACV_PREV_SRVS_PER_MAT; s++) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = sh_base;
            h.ptr += (SIZE_T)(m * ACV_PREV_SRVS_PER_MAT + s) * p->srv_inc;
            p->dev->lpVtbl->CreateShaderResourceView(p->dev, res[s], &sv, h);
        }
    }

    p->submeshes = (GpuSubmesh*)calloc(desc->submesh_count, sizeof(GpuSubmesh));
    if (!p->submeshes) goto fail;
    p->submesh_count = desc->submesh_count;
    for (uint32_t i = 0; i < desc->submesh_count; i++) {
        p->submeshes[i].vertex_offset  = desc->submeshes[i].vertex_offset;
        p->submeshes[i].vertex_count   = desc->submeshes[i].vertex_count;
        p->submeshes[i].index_offset   = desc->submeshes[i].index_offset;
        p->submeshes[i].index_count    = desc->submeshes[i].index_count;
        p->submeshes[i].material_index = desc->submeshes[i].material_index < p->material_count
                                             ? desc->submeshes[i].material_index : 0u;
    }

    memcpy(p->full_bb_min, desc->full_bb_min, sizeof p->full_bb_min);
    memcpy(p->full_bb_max, desc->full_bb_max, sizeof p->full_bb_max);
    memcpy(p->bust_bb_min, desc->bust_bb_min, sizeof p->bust_bb_min);
    memcpy(p->bust_bb_max, desc->bust_bb_max, sizeof p->bust_bb_max);
    memcpy(p->head_center, desc->head_center, sizeof p->head_center);
    p->head_radius = desc->head_radius > 0.25f ? desc->head_radius : 0.7f;
    if (p->material_count > 0) {
        p->glow_accent[0] = p->materials[0].paint[5][0];
        p->glow_accent[1] = p->materials[0].paint[5][1];
        p->glow_accent[2] = p->materials[0].paint[5][2];
    }

    p->has_scene = 1;
    return 1;

fail:
    if (vb_up) vb_up->lpVtbl->Release(vb_up);
    if (ib_up) ib_up->lpVtbl->Release(ib_up);
    for (uint32_t i = 0; i < ACV_PREV_MAX_TEX; i++) {
        if (tex_up[i]) tex_up[i]->lpVtbl->Release(tex_up[i]);
    }
    acv_ac_preview_clear_scene(p);
    return 0;
}

int acv_ac_preview_has_scene(const AcvAcPreviewD3D12* p)
{
    return (p && p->has_scene) ? 1 : 0;
}

static void prev_draw_view(AcvAcPreviewD3D12* p, unsigned slot, int view_idx,
                           ID3D12Resource* rtt, unsigned w, unsigned h, float time_sec)
{
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof b);
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = rtt;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    p->cl->lpVtbl->ResourceBarrier(p->cl, 1, &b);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv, dsv;
    p->rtv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(p->rtv_heap, &rtv);
    p->dsv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(p->dsv_heap, &dsv);
    rtv.ptr += (SIZE_T)view_idx * p->rtv_inc;
    dsv.ptr += (SIZE_T)view_idx * p->dsv_inc;

    const float clr_head[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    const float clr_full[4] = { 0.03f, 0.042f, 0.058f, 1.0f };
    p->cl->lpVtbl->ClearRenderTargetView(p->cl, rtv, (view_idx == 0) ? clr_head : clr_full, 0, NULL);
    p->cl->lpVtbl->ClearDepthStencilView(p->cl, dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
    p->cl->lpVtbl->OMSetRenderTargets(p->cl, 1, &rtv, FALSE, &dsv);

    const D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    const D3D12_RECT sc = { 0, 0, (LONG)w, (LONG)h };
    p->cl->lpVtbl->RSSetViewports(p->cl, 1, &vp);
    p->cl->lpVtbl->RSSetScissorRects(p->cl, 1, &sc);

    /* 1. Hangar backdrop (full-body view only; headshot keeps transparent alpha to composite in front of the Hub logo) */
    if (view_idx != 0) {
        AcvAcBgCB bg;
        bg.params[0] = (float)view_idx;
        bg.params[1] = time_sec;
        bg.params[2] = (float)w / (float)h;
        bg.params[3] = 0.0f;
        bg.accent[0] = p->glow_accent[0];
        bg.accent[1] = p->glow_accent[1];
        bg.accent[2] = p->glow_accent[2];
        bg.accent[3] = 1.0f;
        p->cl->lpVtbl->SetGraphicsRootSignature(p->cl, p->rs_bg);
        p->cl->lpVtbl->SetPipelineState(p->cl, p->pso_bg);
        p->cl->lpVtbl->SetGraphicsRoot32BitConstants(p->cl, 0, 8, &bg, 0);
        p->cl->lpVtbl->IASetPrimitiveTopology(p->cl, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        p->cl->lpVtbl->DrawInstanced(p->cl, 3, 1, 0, 0);
    }

    /* 2. Auto-framed camera & subtle hero motion (ACV faces -Z) */
    const float aspect = (float)w / (float)h;
    float target[3], eye[3];
    const float up[3] = { 0.0f, 1.0f, 0.0f };
    float fov_deg = 34.0f;
    float yaw = 0.0f;
    float pivot_x = 0.0f, pivot_z = 0.0f;

    if (view_idx == 0) {
        /* Heroic Close-Up 3/4 Headshot (fixed lens/distance, zero sway, matched vertical anchor) */
        target[0] = p->head_center[0];
        target[1] = p->head_center[1] - 0.14f; /* visor/head aligned consistently across all head shapes */
        target[2] = p->head_center[2] - 0.05f;
        pivot_x = p->head_center[0];
        pivot_z = p->head_center[2];
        fov_deg = 26.0f; /* telephoto mecha portrait lens */
        const float dist = 4.2f; /* identical zoom across both cards regardless of shoulder/weapon width */
        yaw = (p->head_yaw != 0.0f) ? p->head_yaw : 0.46f; /* static mirrored 3/4 hero angle */
        eye[0] = target[0];
        eye[1] = target[1] - 0.28f; /* subtle low-angle hero look-up */
        eye[2] = target[2] - dist;
    } else {
        /* Full-body Garage Workshop Hero Shot (Play Select) */
        const float fw = p->full_bb_max[0] - p->full_bb_min[0];
        const float fh = p->full_bb_max[1] - p->full_bb_min[1];
        target[0] = 0.5f * (p->full_bb_min[0] + p->full_bb_max[0]);
        /* Aim slightly above vertical midpoint so the top mode badges sit in open air above the AC */
        target[1] = p->full_bb_min[1] + fh * 0.55f;
        target[2] = 0.10f * (p->full_bb_min[2] + p->full_bb_max[2]);
        pivot_x = target[0];
        pivot_z = 0.0f;
        fov_deg = 32.0f;
        const float half_fov_v = (fov_deg * 0.5f) * 0.01745329f;
        const float dist_v = (fh * 0.68f) / tanf(half_fov_v);
        const float dist_h = (fw * 0.66f) / (tanf(half_fov_v) * aspect);
        const float dist = fmaxf(fmaxf(dist_v, dist_h), 12.2f);
        yaw = -0.08f + 0.15f * sinf(time_sec * 0.35f);
        eye[0] = target[0];
        eye[1] = target[1] + fh * 0.02f;
        eye[2] = target[2] - dist;
    }

    const Mat4 M_model = mat4_rot_y(yaw, pivot_x, pivot_z);
    const Mat4 M_view  = mat4_look_at_rh(eye, target, up);
    const Mat4 M_proj  = mat4_persp_rh_zo(fov_deg * 0.01745329f, aspect, 0.15f, 120.0f);
    const Mat4 M_vp    = mat4_mul(&M_proj, &M_view);
    const Mat4 M_mvp   = mat4_mul(&M_vp, &M_model);

    /* 3. Draw all AC submeshes */
    p->cl->lpVtbl->SetGraphicsRootSignature(p->cl, p->rs_ac);
    p->cl->lpVtbl->SetPipelineState(p->cl, p->pso_ac);
    p->cl->lpVtbl->SetDescriptorHeaps(p->cl, 1, &p->srv_heap);
    p->cl->lpVtbl->IASetPrimitiveTopology(p->cl, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D12_VERTEX_BUFFER_VIEW vbv;
    vbv.BufferLocation = p->vb->lpVtbl->GetGPUVirtualAddress(p->vb);
    vbv.SizeInBytes    = p->vb_bytes;
    vbv.StrideInBytes  = (UINT)sizeof(AcvAcPreviewVertex);
    p->cl->lpVtbl->IASetVertexBuffers(p->cl, 0, 1, &vbv);

    D3D12_INDEX_BUFFER_VIEW ibv;
    ibv.BufferLocation = p->ib->lpVtbl->GetGPUVirtualAddress(p->ib);
    ibv.SizeInBytes    = p->ib_bytes;
    ibv.Format         = DXGI_FORMAT_R32_UINT;
    p->cl->lpVtbl->IASetIndexBuffer(p->cl, &ibv);

    const D3D12_GPU_VIRTUAL_ADDRESS cb_gpu_base = p->cb_buf->lpVtbl->GetGPUVirtualAddress(p->cb_buf);
    const uint32_t cb_view_base = (slot * 2u + (uint32_t)view_idx) * ACV_PREV_MAX_MATS;
    D3D12_GPU_DESCRIPTOR_HANDLE gh_base;
    p->srv_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(p->srv_heap, &gh_base);

    /* Pre-fill per-material constant buffers for this view. */
    for (uint32_t m = 0; m < p->material_count; m++) {
        const GpuMaterial* gm = &p->materials[m];
        AcvAcDrawCB* cb = (AcvAcDrawCB*)(p->cb_mapped + (size_t)(cb_view_base + m) * ACV_PREV_CB_STRIDE);
        memcpy(cb->mvp,   M_mvp.m,   sizeof cb->mvp);
        memcpy(cb->model, M_model.m, sizeof cb->model);
        cb->cam_pos[0] = eye[0]; cb->cam_pos[1] = eye[1]; cb->cam_pos[2] = eye[2];
        cb->cam_pos[3] = (float)view_idx;
        /* Exact ACV GPROG.DAT -> RSX shader param order (verified against EBOOT func_01059D60):
         * [0]=Main (zone 6), [1]=Sub (zone 5), [2]=Support (zone 4),
         * [3]=Joint/Frame (zone 3), [4]=Optional (zone 2), [5]=Glow (zone 1).
         * Pack zone 0 extra RGB (Head) into paint_main.w, paint_sub.w, paint_sup.w. */
        memcpy(cb->paint_main,  gm->paint[0], 16);
        memcpy(cb->paint_sub,   gm->paint[1], 16);
        memcpy(cb->paint_sup,   gm->paint[2], 16);
        memcpy(cb->paint_joint, gm->paint[3], 16);
        memcpy(cb->paint_opt,   gm->paint[4], 16);
        memcpy(cb->paint_glow,  gm->paint[5], 16);
        cb->paint_main[3] = gm->extra[0];
        cb->paint_sub[3]  = gm->extra[1];
        cb->paint_sup[3]  = gm->extra[2];
        cb->flags[0] = gm->is_emissive ? 1.0f : 0.0f;
        cb->flags[1] = p->full_bb_min[1];
        cb->flags[2] = time_sec;
        cb->flags[3] = gm->has_normal ? 1.0f : 0.0f;
    }

    uint32_t bound_mat = UINT32_MAX;
    for (uint32_t si = 0; si < p->submesh_count; si++) {
        const GpuSubmesh* sm = &p->submeshes[si];
        if (sm->index_count == 0) continue;
        if (sm->material_index != bound_mat) {
            bound_mat = sm->material_index;
            p->cl->lpVtbl->SetGraphicsRootConstantBufferView(
                p->cl, 0, cb_gpu_base + (UINT64)(cb_view_base + bound_mat) * ACV_PREV_CB_STRIDE);
            D3D12_GPU_DESCRIPTOR_HANDLE gh = gh_base;
            gh.ptr += (UINT64)(bound_mat * ACV_PREV_SRVS_PER_MAT) * p->srv_inc;
            p->cl->lpVtbl->SetGraphicsRootDescriptorTable(p->cl, 1, gh);
        }
        p->cl->lpVtbl->DrawIndexedInstanced(p->cl, sm->index_count, 1, sm->index_offset, 0, 0);
    }

    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    p->cl->lpVtbl->ResourceBarrier(p->cl, 1, &b);
}

void acv_ac_preview_render(AcvAcPreviewD3D12* p, unsigned frame_index, float time_sec,
                           int render_head, int render_full)
{
    if (!p || p->gpu_lost || !p->has_scene || (!render_head && !render_full)) return;
    const unsigned slot = frame_index % p->buf_count;
    if (!prev_wait_fence(p, p->slot_fence[slot], 5000)) return;
    if (FAILED(p->alloc[slot]->lpVtbl->Reset(p->alloc[slot]))) return;
    if (FAILED(p->cl->lpVtbl->Reset(p->cl, p->alloc[slot], NULL))) return;

    if (render_head) prev_draw_view(p, slot, 0, p->rtt_head, ACV_PREV_HEAD_W, ACV_PREV_HEAD_H, time_sec);
    if (render_full) prev_draw_view(p, slot, 1, p->rtt_full, ACV_PREV_FULL_W, ACV_PREV_FULL_H, time_sec);

    if (SUCCEEDED(p->cl->lpVtbl->Close(p->cl))) {
        ID3D12CommandList* lists[1] = { (ID3D12CommandList*)p->cl };
        rsx_d3d12_queue_lock();
        p->queue->lpVtbl->ExecuteCommandLists(p->queue, 1, lists);
        const uint64_t next_seq = p->fence_seq + 1;
        const HRESULT sig_hr = p->queue->lpVtbl->Signal(p->queue, p->fence, next_seq);
        rsx_d3d12_queue_unlock();
        if (SUCCEEDED(sig_hr)) {
            p->fence_seq = next_seq;
            p->slot_fence[slot] = next_seq;
        } else {
            p->gpu_lost = 1;
            p->fence_seq = UINT64_MAX;
            p->slot_fence[slot] = UINT64_MAX;
        }
    }
}

void* acv_ac_preview_head_resource(const AcvAcPreviewD3D12* p, unsigned* out_w, unsigned* out_h)
{
    if (!p || !p->rtt_head) return NULL;
    if (out_w) *out_w = ACV_PREV_HEAD_W;
    if (out_h) *out_h = ACV_PREV_HEAD_H;
    return p->rtt_head;
}

void* acv_ac_preview_full_resource(const AcvAcPreviewD3D12* p, unsigned* out_w, unsigned* out_h)
{
    if (!p || !p->rtt_full) return NULL;
    if (out_w) *out_w = ACV_PREV_FULL_W;
    if (out_h) *out_h = ACV_PREV_FULL_H;
    return p->rtt_full;
}

void acv_ac_preview_set_head_yaw(AcvAcPreviewD3D12* p, float yaw_rad)
{
    if (p) p->head_yaw = yaw_rad;
}

#else

AcvAcPreviewD3D12* acv_ac_preview_create(void* d, void* q, unsigned n)
{ (void)d; (void)q; (void)n; return NULL; }
void acv_ac_preview_destroy(AcvAcPreviewD3D12* p) { (void)p; }
int acv_ac_preview_upload_scene(AcvAcPreviewD3D12* p, const AcvAcPreviewSceneDesc* d)
{ (void)p; (void)d; return 0; }
void acv_ac_preview_clear_scene(AcvAcPreviewD3D12* p) { (void)p; }
int acv_ac_preview_has_scene(const AcvAcPreviewD3D12* p) { (void)p; return 0; }
void acv_ac_preview_render(AcvAcPreviewD3D12* p, unsigned i, float t, int h, int f)
{ (void)p; (void)i; (void)t; (void)h; (void)f; }
void acv_ac_preview_set_head_yaw(AcvAcPreviewD3D12* p, float y) { (void)p; (void)y; }
void* acv_ac_preview_head_resource(const AcvAcPreviewD3D12* p, unsigned* w, unsigned* h)
{ (void)p; (void)w; (void)h; return NULL; }
void* acv_ac_preview_full_resource(const AcvAcPreviewD3D12* p, unsigned* w, unsigned* h)
{ (void)p; (void)w; (void)h; return NULL; }

#endif
