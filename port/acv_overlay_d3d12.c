#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
/*
 * Native D3D12 2D batched UI renderer for the OveredV in-window launcher
 * and in-game overlay. Uses rsx_d3d12_backend's public overlay hooks with its
 * own command allocator/list, fence, RTV heap, SRV heap, font atlas, and
 * per-frame upload vertex buffer. Zero ps3recomp/ modifications required.
 */
#include "acv_overlay_d3d12.h"
#include "acv_font.h"
#include "acv_cjk_font.h"
#include "rsx_d3d12_backend.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <d3d12.h>
#  include <dxgi1_4.h>
#  include <d3dcompiler.h>
#elif defined(PS3RECOMP_RSX_D3D12_VKD3D)
#  include "rsx_vkd3d_host.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) || defined(PS3RECOMP_RSX_D3D12_VKD3D)

#define ACV_UI_MAX_BUFFERS 4
#define ACV_UI_MAX_VERTS   (16384 * 6) /* 16,384 quads per frame */
#define ACV_UI_MAX_TEX     64          /* slot 0 = SDF font atlas, 1..62 = RGBA8 images, 63 = CJK glyph atlas */
#define ACV_UI_CJK_SLOT    (ACV_UI_MAX_TEX - 1)
#define ACV_UI_MAX_RUNS    512
#define ACV_UI_MAX_SCISSOR 16
#define ACV_UI_ATLAS_W     512
#define ACV_UI_ATLAS_H     256
#define ACV_UI_WHITE_U     (504.0f / 512.0f)
#define ACV_UI_WHITE_V     (248.0f / 256.0f)
#define ACV_UI_SDF_SPREAD  4.0f

typedef struct {
    float x, y;
    float u, v;
    float r, g, b, a;
} AcvUiVert;

typedef struct {
    ID3D12Resource* tex;
    ID3D12Resource* up;
    unsigned        w;
    unsigned        h;
    UINT            row_pitch;
    UINT            dirty_y0;
    UINT            dirty_y1;
    int             in_use;
    int             dirty;
    int             state_is_srv;
    int             is_external;
} AcvUiTexSlot;

typedef struct {
    uint32_t   start;
    uint32_t   count;
    int        tex_id;
    D3D12_RECT scissor;
} AcvUiRun;

struct AcvUiDraw {
    ID3D12Device*              dev;
    ID3D12CommandQueue*        queue;
    unsigned                   buf_count;

    ID3D12RootSignature*       rs;
    ID3D12PipelineState*       pso_rgba8;
    ID3D12PipelineState*       pso_fp16;
    ID3D12PipelineState*       pso_tex_rgba8;
    ID3D12PipelineState*       pso_tex_fp16;

    ID3D12DescriptorHeap*      rtv_heap;
    UINT                       rtv_inc;
    ID3D12Resource*            rt_seen[ACV_UI_MAX_BUFFERS];

    ID3D12DescriptorHeap*      srv_heap;
    UINT                       srv_inc;
    ID3D12Resource*            font_tex;
    ID3D12Resource*            font_up;
    int                        font_uploaded;
    uint32_t                   cjk_uploaded_ver;
    AcvUiTexSlot               tex[ACV_UI_MAX_TEX];

    ID3D12CommandAllocator*    alloc[ACV_UI_MAX_BUFFERS];
    ID3D12GraphicsCommandList* cl;
    ID3D12Fence*               fence;
    HANDLE                     fence_ev;
    uint64_t                   fence_seq;
    uint64_t                   slot_fence[ACV_UI_MAX_BUFFERS];

    ID3D12Resource*            vb;
    AcvUiVert*                 vb_mapped;

    /* Current frame staging (CPU-side before copying into slot slice) */
    AcvUiVert*                 cpu_verts;
    uint32_t                   vert_n;
    AcvUiRun                   runs[ACV_UI_MAX_RUNS];
    uint32_t                   run_n;
    D3D12_RECT                 scissor_stack[ACV_UI_MAX_SCISSOR];
    int                        scissor_sp;
    unsigned                   cur_w, cur_h;
};

static const char s_ui_vs[] =
    "cbuffer UiCB : register(b0) { float2 inv_size; float ui_scale; float hdr_srgb; };\n"
    "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "VSOut main(VSIn i) {\n"
    "    VSOut o;\n"
    "    float2 ndc = i.pos * inv_size * float2(2.0, -2.0) + float2(-1.0, 1.0);\n"
    "    o.pos = float4(ndc, 0.0, 1.0);\n"
    "    o.uv = i.uv;\n"
    "    o.col = i.col;\n"
    "    return o;\n"
    "}\n";

static const char s_ui_ps[] =
    "Texture2D<float> atlas : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "cbuffer UiCB : register(b0) { float2 inv_size; float ui_scale; float hdr_mode; };\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float3 srgb_to_lin(float3 c) {\n"
    "    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);\n"
    "}\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float2 du = ddx(i.uv) * 0.25;\n"
    "    float2 dv = ddy(i.uv) * 0.25;\n"
    "    float d = 0.25 * (\n"
    "        atlas.SampleLevel(smp, i.uv + du * 0.5 + dv * 1.5, 0) +\n"
    "        atlas.SampleLevel(smp, i.uv - du * 0.5 - dv * 1.5, 0) +\n"
    "        atlas.SampleLevel(smp, i.uv + du * 1.5 - dv * 0.5, 0) +\n"
    "        atlas.SampleLevel(smp, i.uv - du * 1.5 + dv * 0.5, 0));\n"
    "    float w = clamp(fwidth(d) * 0.96, 0.048, 0.28);\n"
    "    float cov = (d > 0.995) ? 1.0 : smoothstep(0.500 - w, 0.500 + w, d);\n"
    "    float3 rgb = i.col.rgb;\n"
    "    if (hdr_mode > 1.5) rgb = srgb_to_lin(rgb) * ui_scale;\n"
    "    else if (hdr_mode > 0.5) rgb = pow(max(rgb, 0.0), 2.2) * ui_scale;\n"
    "    return float4(rgb, i.col.a * cov);\n"
    "}\n";

static const char s_ui_tex_ps[] =
    "Texture2D<float4> img : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "cbuffer UiCB : register(b0) { float2 inv_size; float ui_scale; float hdr_mode; };\n"
    "struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
    "float3 srgb_to_lin(float3 c) {\n"
    "    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);\n"
    "}\n"
    "float4 main(PSIn i) : SV_Target {\n"
    "    float2 du = ddx(i.uv) * 0.35;\n"
    "    float2 dv = ddy(i.uv) * 0.35;\n"
    "    float4 s = 0.25 * (\n"
    "        img.SampleLevel(smp, i.uv + du * 0.375 + dv * 0.875, 0) +\n"
    "        img.SampleLevel(smp, i.uv - du * 0.375 - dv * 0.875, 0) +\n"
    "        img.SampleLevel(smp, i.uv + du * 0.875 - dv * 0.375, 0) +\n"
    "        img.SampleLevel(smp, i.uv - du * 0.875 + dv * 0.375, 0)) * i.col;\n"
    "    float3 rgb = s.rgb;\n"
    "    if (hdr_mode > 1.5) rgb = srgb_to_lin(rgb) * ui_scale;\n"
    "    else if (hdr_mode > 0.5) rgb = pow(max(rgb, 0.0), 2.2) * ui_scale;\n"
    "    return float4(rgb, s.a);\n"
    "}\n";

static int acv_ui_wait_fence(AcvUiDraw* ui, uint64_t val, DWORD timeout_ms)
{
    if (val == 0) return 1;
    if (!ui || !ui->fence || !ui->fence_ev || val == UINT64_MAX) return 0;
    if (ui->fence->lpVtbl->GetCompletedValue(ui->fence) >= val) return 1;
    if (FAILED(ui->fence->lpVtbl->SetEventOnCompletion(ui->fence, val, ui->fence_ev)))
        return 0;
    WaitForSingleObject(ui->fence_ev, timeout_ms);
    return ui->fence->lpVtbl->GetCompletedValue(ui->fence) >= val ? 1 : 0;
}

static void acv_ui_unpack_rgba(uint32_t rgba, float out[4])
{
    out[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f;
    out[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f;
    out[2] = (float)((rgba >>  8) & 0xFFu) / 255.0f;
    out[3] = (float)((rgba >>  0) & 0xFFu) / 255.0f;
}

static D3D12_RECT acv_ui_cur_scissor(const AcvUiDraw* ui)
{
    if (ui && ui->scissor_sp > 0) return ui->scissor_stack[ui->scissor_sp - 1];
    D3D12_RECT r = { 0, 0, (LONG)(ui ? ui->cur_w : 1280u), (LONG)(ui ? ui->cur_h : 720u) };
    return r;
}

static int acv_ui_reserve_run(AcvUiDraw* ui, int tex_id, uint32_t add_verts)
{
    if (!ui || !ui->cpu_verts || ui->vert_n + add_verts > ACV_UI_MAX_VERTS) return 0;
    const D3D12_RECT sc = acv_ui_cur_scissor(ui);
    if (sc.right <= sc.left || sc.bottom <= sc.top) return 0;
    if (ui->run_n > 0) {
        AcvUiRun* cur = &ui->runs[ui->run_n - 1];
        if (cur->tex_id == tex_id &&
            cur->scissor.left == sc.left && cur->scissor.top == sc.top &&
            cur->scissor.right == sc.right && cur->scissor.bottom == sc.bottom &&
            cur->start + cur->count == ui->vert_n) {
            cur->count += add_verts;
            return 1;
        }
    }
    if (ui->run_n >= ACV_UI_MAX_RUNS) return 0;
    AcvUiRun* r = &ui->runs[ui->run_n++];
    r->start = ui->vert_n;
    r->count = add_verts;
    r->tex_id = tex_id;
    r->scissor = sc;
    return 1;
}

static void acv_ui_push_quad_tex(AcvUiDraw* ui, int tex_id,
                                 float x0, float y0, float x1, float y1,
                                 float u0, float v0, float u1, float v1,
                                 const float ct[4], const float cb[4])
{
    if (!acv_ui_reserve_run(ui, tex_id, 6)) return;
    AcvUiVert* v = &ui->cpu_verts[ui->vert_n];
    v[0] = (AcvUiVert){ x0, y0, u0, v0, ct[0], ct[1], ct[2], ct[3] };
    v[1] = (AcvUiVert){ x1, y0, u1, v0, ct[0], ct[1], ct[2], ct[3] };
    v[2] = (AcvUiVert){ x1, y1, u1, v1, cb[0], cb[1], cb[2], cb[3] };
    v[3] = (AcvUiVert){ x0, y0, u0, v0, ct[0], ct[1], ct[2], ct[3] };
    v[4] = (AcvUiVert){ x1, y1, u1, v1, cb[0], cb[1], cb[2], cb[3] };
    v[5] = (AcvUiVert){ x0, y1, u0, v1, cb[0], cb[1], cb[2], cb[3] };
    ui->vert_n += 6;
}

static void acv_ui_push_quad(AcvUiDraw* ui,
                             float x0, float y0, float x1, float y1,
                             float u0, float v0, float u1, float v1,
                             const float ct[4], const float cb[4])
{
    acv_ui_push_quad_tex(ui, 0, x0, y0, x1, y1, u0, v0, u1, v1, ct, cb);
}

static int acv_ui_build_pipelines(AcvUiDraw* ui)
{
    ID3DBlob *vb = NULL, *pb = NULL, *pb_tex = NULL, *rsb = NULL, *err = NULL;
    HRESULT hr = D3DCompile(s_ui_vs, sizeof(s_ui_vs) - 1, "acv_ui_vs", NULL, NULL,
                            "main", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vb, &err);
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_ui_ps, sizeof(s_ui_ps) - 1, "acv_ui_ps", NULL, NULL,
                        "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pb, &err);
    }
    if (SUCCEEDED(hr)) {
        if (err) { err->lpVtbl->Release(err); err = NULL; }
        hr = D3DCompile(s_ui_tex_ps, sizeof(s_ui_tex_ps) - 1, "acv_ui_tex_ps", NULL, NULL,
                        "main", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pb_tex, &err);
    }
    if (FAILED(hr)) {
        fprintf(stderr, "[ACV-UI] shader compile failed: %s\n",
                err ? (const char*)err->lpVtbl->GetBufferPointer(err) : "?");
        goto fail;
    }

    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
                                     D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_ROOT_PARAMETER rp[2];
    memset(rp, 0, sizeof rp);
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants.ShaderRegister = 0;
    rp[0].Constants.Num32BitValues = 4;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rp[1].DescriptorTable.NumDescriptorRanges = 1;
    rp[1].DescriptorTable.pDescriptorRanges = &range;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC smp;
    memset(&smp, 0, sizeof smp);
    smp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    smp.MaxLOD = D3D12_FLOAT32_MAX;
    smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rsd;
    memset(&rsd, 0, sizeof rsd);
    rsd.NumParameters = 2;
    rsd.pParameters = rp;
    rsd.NumStaticSamplers = 1;
    rsd.pStaticSamplers = &smp;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    if (err) { err->lpVtbl->Release(err); err = NULL; }
    hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err);
    if (SUCCEEDED(hr))
        hr = ui->dev->lpVtbl->CreateRootSignature(ui->dev, 0,
            rsb->lpVtbl->GetBufferPointer(rsb), rsb->lpVtbl->GetBufferSize(rsb),
            &IID_ID3D12RootSignature, (void**)&ui->rs);
    if (FAILED(hr)) goto fail;

    static const D3D12_INPUT_ELEMENT_DESC il[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0,  8, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
    memset(&pd, 0, sizeof pd);
    pd.pRootSignature = ui->rs;
    pd.VS.pShaderBytecode = vb->lpVtbl->GetBufferPointer(vb);
    pd.VS.BytecodeLength  = vb->lpVtbl->GetBufferSize(vb);
    pd.PS.pShaderBytecode = pb->lpVtbl->GetBufferPointer(pb);
    pd.PS.BytecodeLength  = pb->lpVtbl->GetBufferSize(pb);
    pd.InputLayout.pInputElementDescs = il;
    pd.InputLayout.NumElements = 3;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.BlendState.RenderTarget[0].BlendEnable = TRUE;
    pd.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    pd.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    pd.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    pd.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;

    hr = ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
        &IID_ID3D12PipelineState, (void**)&ui->pso_rgba8);
    if (FAILED(hr)) goto fail;

    pd.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (FAILED(ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
            &IID_ID3D12PipelineState, (void**)&ui->pso_fp16))) {
        ui->pso_fp16 = NULL;
    }

    pd.PS.pShaderBytecode = pb_tex->lpVtbl->GetBufferPointer(pb_tex);
    pd.PS.BytecodeLength  = pb_tex->lpVtbl->GetBufferSize(pb_tex);
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    hr = ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
        &IID_ID3D12PipelineState, (void**)&ui->pso_tex_rgba8);
    if (FAILED(hr)) goto fail;

    pd.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (FAILED(ui->dev->lpVtbl->CreateGraphicsPipelineState(ui->dev, &pd,
            &IID_ID3D12PipelineState, (void**)&ui->pso_tex_fp16))) {
        ui->pso_tex_fp16 = NULL;
    }

    vb->lpVtbl->Release(vb);
    pb->lpVtbl->Release(pb);
    pb_tex->lpVtbl->Release(pb_tex);
    rsb->lpVtbl->Release(rsb);
    if (err) err->lpVtbl->Release(err);
    return 1;

fail:
    if (vb) vb->lpVtbl->Release(vb);
    if (pb) pb->lpVtbl->Release(pb);
    if (pb_tex) pb_tex->lpVtbl->Release(pb_tex);
    if (rsb) rsb->lpVtbl->Release(rsb);
    if (err) err->lpVtbl->Release(err);
    return 0;
}

static int acv_ui_build_font_atlas(AcvUiDraw* ui)
{
    uint8_t* pixels = (uint8_t*)calloc((size_t)ACV_UI_ATLAS_W * ACV_UI_ATLAS_H, 1);
    if (!pixels) return 0;

    /* Copy precomputed 8x-supersampled 8-bit SDF glyphs directly into the 512x256 atlas. */
    for (int g = 0; g < ACV_FONT_COUNT; g++) {
        int gx = (g % 16) * ACV_FONT_CELL;
        int gy = (g / 16) * ACV_FONT_CELL;
        const uint8_t* src = g_acv_font_sdf[g];
        for (int y = 0; y < ACV_FONT_CELL; y++) {
            memcpy(pixels + (size_t)(gy + y) * ACV_UI_ATLAS_W + (size_t)gx,
                   src + (size_t)y * ACV_FONT_CELL,
                   ACV_FONT_CELL);
        }
    }
    /* Solid white 16x16 block in bottom-right corner (d = 1.0 -> exact cov = 1.0) */
    for (int y = ACV_UI_ATLAS_H - 16; y < ACV_UI_ATLAS_H; y++) {
        for (int x = ACV_UI_ATLAS_W - 16; x < ACV_UI_ATLAS_W; x++) {
            pixels[(size_t)y * ACV_UI_ATLAS_W + (size_t)x] = 255u;
        }
    }

    D3D12_HEAP_PROPERTIES hp;
    memset(&hp, 0, sizeof hp);
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC td;
    memset(&td, 0, sizeof td);
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = ACV_UI_ATLAS_W;
    td.Height = ACV_UI_ATLAS_H;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&ui->font_tex))) {
        free(pixels);
        return 0;
    }

    const UINT row_pitch = ACV_UI_ATLAS_W; /* 512, aligned to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256) */
    D3D12_HEAP_PROPERTIES hu;
    memset(&hu, 0, sizeof hu);
    hu.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = (UINT64)row_pitch * ACV_UI_ATLAS_H;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ui->font_up))) {
        free(pixels);
        return 0;
    }

    void* mp = NULL;
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ui->font_up->lpVtbl->Map(ui->font_up, 0, &nr, &mp)) || !mp) {
        free(pixels);
        return 0;
    }
    for (int y = 0; y < ACV_UI_ATLAS_H; y++) {
        memcpy((uint8_t*)mp + (size_t)y * row_pitch,
               pixels + (size_t)y * ACV_UI_ATLAS_W, ACV_UI_ATLAS_W);
    }
    ui->font_up->lpVtbl->Unmap(ui->font_up, 0, NULL);
    free(pixels);

    D3D12_DESCRIPTOR_HEAP_DESC shd;
    memset(&shd, 0, sizeof shd);
    shd.NumDescriptors = ACV_UI_MAX_TEX;
    shd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    shd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(ui->dev->lpVtbl->CreateDescriptorHeap(ui->dev, &shd,
            &IID_ID3D12DescriptorHeap, (void**)&ui->srv_heap)))
        return 0;
    ui->srv_inc = ui->dev->lpVtbl->GetDescriptorHandleIncrementSize(
        ui->dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_R8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE sh;
    ui->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->srv_heap, &sh);
    ui->dev->lpVtbl->CreateShaderResourceView(ui->dev, ui->font_tex, &sv, sh);
    return 1;
}

AcvUiDraw* acv_ui_create(void* device, void* queue, unsigned buffer_count)
{
    if (!device || !queue || buffer_count == 0) return NULL;
    if (buffer_count > ACV_UI_MAX_BUFFERS) buffer_count = ACV_UI_MAX_BUFFERS;

    AcvUiDraw* ui = (AcvUiDraw*)calloc(1, sizeof *ui);
    if (!ui) return NULL;
    ui->dev = (ID3D12Device*)device;
    ui->queue = (ID3D12CommandQueue*)queue;
    ui->buf_count = buffer_count;

    ui->cpu_verts = (AcvUiVert*)malloc((size_t)ACV_UI_MAX_VERTS * sizeof(AcvUiVert));
    if (!ui->cpu_verts) { acv_ui_destroy(ui); return NULL; }

    D3D12_DESCRIPTOR_HEAP_DESC rhd;
    memset(&rhd, 0, sizeof rhd);
    rhd.NumDescriptors = buffer_count;
    rhd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    if (FAILED(ui->dev->lpVtbl->CreateDescriptorHeap(ui->dev, &rhd,
            &IID_ID3D12DescriptorHeap, (void**)&ui->rtv_heap))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->rtv_inc = ui->dev->lpVtbl->GetDescriptorHandleIncrementSize(
        ui->dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    for (unsigned i = 0; i < buffer_count; i++) {
        if (FAILED(ui->dev->lpVtbl->CreateCommandAllocator(ui->dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
                &IID_ID3D12CommandAllocator, (void**)&ui->alloc[i]))) {
            acv_ui_destroy(ui); return NULL;
        }
    }
    if (FAILED(ui->dev->lpVtbl->CreateCommandList(ui->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            ui->alloc[0], NULL, &IID_ID3D12GraphicsCommandList, (void**)&ui->cl))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->cl->lpVtbl->Close(ui->cl);

    if (FAILED(ui->dev->lpVtbl->CreateFence(ui->dev, 0, D3D12_FENCE_FLAG_NONE,
            &IID_ID3D12Fence, (void**)&ui->fence))) {
        acv_ui_destroy(ui); return NULL;
    }
    ui->fence_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!ui->fence_ev) { acv_ui_destroy(ui); return NULL; }

    D3D12_HEAP_PROPERTIES hu;
    memset(&hu, 0, sizeof hu);
    hu.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC vbd;
    memset(&vbd, 0, sizeof vbd);
    vbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    vbd.Width = (UINT64)buffer_count * ACV_UI_MAX_VERTS * sizeof(AcvUiVert);
    vbd.Height = 1;
    vbd.DepthOrArraySize = 1;
    vbd.MipLevels = 1;
    vbd.SampleDesc.Count = 1;
    vbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &vbd,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ui->vb))) {
        acv_ui_destroy(ui); return NULL;
    }
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ui->vb->lpVtbl->Map(ui->vb, 0, &nr, (void**)&ui->vb_mapped)) || !ui->vb_mapped) {
        acv_ui_destroy(ui); return NULL;
    }

    if (!acv_ui_build_pipelines(ui) || !acv_ui_build_font_atlas(ui)) {
        acv_ui_destroy(ui); return NULL;
    }
    return ui;
}

void acv_ui_destroy(AcvUiDraw* ui)
{
    if (!ui) return;
    int gpu_idle = 1;
    if (ui->fence && ui->fence_seq > 0) {
        gpu_idle = acv_ui_wait_fence(ui, ui->fence_seq, 5000);
        if (!gpu_idle && ui->dev &&
            ui->dev->lpVtbl->GetDeviceRemovedReason(ui->dev) != S_OK) {
            gpu_idle = 1; /* device removed: safe to release host objects */
        }
    }
    if (gpu_idle) {
        if (ui->vb) {
            if (ui->vb_mapped) ui->vb->lpVtbl->Unmap(ui->vb, 0, NULL);
            ui->vb->lpVtbl->Release(ui->vb);
        }
        for (int i = 1; i < ACV_UI_MAX_TEX; i++) {
            if (ui->tex[i].up)  ui->tex[i].up->lpVtbl->Release(ui->tex[i].up);
            if (ui->tex[i].tex && !ui->tex[i].is_external) {
                ui->tex[i].tex->lpVtbl->Release(ui->tex[i].tex);
            }
        }
        if (ui->font_up)   ui->font_up->lpVtbl->Release(ui->font_up);
        if (ui->font_tex)  ui->font_tex->lpVtbl->Release(ui->font_tex);
        if (ui->srv_heap)  ui->srv_heap->lpVtbl->Release(ui->srv_heap);
        if (ui->rtv_heap)  ui->rtv_heap->lpVtbl->Release(ui->rtv_heap);
        if (ui->pso_tex_fp16)  ui->pso_tex_fp16->lpVtbl->Release(ui->pso_tex_fp16);
        if (ui->pso_tex_rgba8) ui->pso_tex_rgba8->lpVtbl->Release(ui->pso_tex_rgba8);
        if (ui->pso_fp16)  ui->pso_fp16->lpVtbl->Release(ui->pso_fp16);
        if (ui->pso_rgba8) ui->pso_rgba8->lpVtbl->Release(ui->pso_rgba8);
        if (ui->rs)        ui->rs->lpVtbl->Release(ui->rs);
        if (ui->cl)        ui->cl->lpVtbl->Release(ui->cl);
        for (unsigned i = 0; i < ACV_UI_MAX_BUFFERS; i++)
            if (ui->alloc[i]) ui->alloc[i]->lpVtbl->Release(ui->alloc[i]);
        if (ui->fence)     ui->fence->lpVtbl->Release(ui->fence);
        if (ui->fence_ev)  CloseHandle(ui->fence_ev);
    }
    free(ui->cpu_verts);
    free(ui);
}

void acv_ui_begin(AcvUiDraw* ui, unsigned win_w, unsigned win_h)
{
    if (!ui) return;
    ui->vert_n = 0;
    ui->run_n = 0;
    ui->cur_w = win_w ? win_w : 1280u;
    ui->cur_h = win_h ? win_h : 720u;
    ui->scissor_stack[0] = (D3D12_RECT){ 0, 0, (LONG)ui->cur_w, (LONG)ui->cur_h };
    ui->scissor_sp = 1;
}

void acv_ui_scissor_push(AcvUiDraw* ui, int x, int y, int w, int h)
{
    if (!ui || ui->scissor_sp >= ACV_UI_MAX_SCISSOR) return;
    const D3D12_RECT parent = acv_ui_cur_scissor(ui);
    LONG l = (LONG)x;
    LONG t = (LONG)y;
    LONG r = (LONG)(x + (w > 0 ? w : 0));
    LONG b = (LONG)(y + (h > 0 ? h : 0));
    if (l < parent.left)   l = parent.left;
    if (t < parent.top)    t = parent.top;
    if (r > parent.right)  r = parent.right;
    if (b > parent.bottom) b = parent.bottom;
    if (r < l) r = l;
    if (b < t) b = t;
    ui->scissor_stack[ui->scissor_sp++] = (D3D12_RECT){ l, t, r, b };
}

void acv_ui_scissor_pop(AcvUiDraw* ui)
{
    if (!ui || ui->scissor_sp <= 1) return;
    ui->scissor_sp--;
}

int acv_ui_tex_upload_rgba8(AcvUiDraw* ui, int slot, unsigned w, unsigned h,
                            const uint8_t* rgba)
{
    if (!ui || !ui->dev || !ui->srv_heap || !rgba || w == 0 || h == 0 || w > 4096 || h > 4096)
        return 0;

    int idx = slot;
    if (idx < 0) {
        for (int i = 1; i < ACV_UI_CJK_SLOT; i++) {
            if (!ui->tex[i].in_use) { idx = i; break; }
        }
        if (idx <= 0) return 0;
    } else if (idx == 0 || idx >= ACV_UI_CJK_SLOT) {
        return 0;
    }

    AcvUiTexSlot* ts = &ui->tex[idx];
    const UINT row_pitch = ((w * 4u) + 255u) & ~255u;

    /* Ensure any prior GPU command list referencing the shader-visible SRV heap has retired
     * before modifying a slot's upload buffer, recreating its resource, or writing its SRV. */
    if (ui->fence_seq > 0) {
        if (!acv_ui_wait_fence(ui, ui->fence_seq, 5000)) return 0;
    }

    if (ts->is_external || !ts->tex || !ts->up || ts->w != w || ts->h != h) {
        if (ts->up)  { ts->up->lpVtbl->Release(ts->up);   ts->up = NULL; }
        if (ts->tex && !ts->is_external) { ts->tex->lpVtbl->Release(ts->tex); }
        ts->tex = NULL;
        ts->is_external = 0;
        ts->state_is_srv = 0;

        D3D12_HEAP_PROPERTIES hp;
        memset(&hp, 0, sizeof hp);
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td;
        memset(&td, 0, sizeof td);
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&ts->tex))) {
            ts->in_use = 0;
            return 0;
        }

        D3D12_HEAP_PROPERTIES hu;
        memset(&hu, 0, sizeof hu);
        hu.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = (UINT64)row_pitch * h;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ts->up))) {
            ts->tex->lpVtbl->Release(ts->tex);
            ts->tex = NULL;
            ts->in_use = 0;
            return 0;
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC sv;
        memset(&sv, 0, sizeof sv);
        sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE sh;
        ui->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->srv_heap, &sh);
        sh.ptr += (SIZE_T)idx * ui->srv_inc;
        ui->dev->lpVtbl->CreateShaderResourceView(ui->dev, ts->tex, &sv, sh);

        ts->w = w;
        ts->h = h;
        ts->row_pitch = row_pitch;
    }

    void* mp = NULL;
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ts->up->lpVtbl->Map(ts->up, 0, &nr, &mp)) || !mp) return 0;
    for (unsigned y = 0; y < h; y++) {
        memcpy((uint8_t*)mp + (size_t)y * row_pitch,
               rgba + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }
    ts->up->lpVtbl->Unmap(ts->up, 0, NULL);
    ts->dirty_y0 = 0;
    ts->dirty_y1 = h;
    ts->in_use = 1;
    ts->dirty = 1;
    return idx;
}

int acv_ui_tex_bind_external_srv(AcvUiDraw* ui, int slot, void* d3d12_resource,
                                 unsigned w, unsigned h)
{
    if (!ui || !ui->dev || !ui->srv_heap || !d3d12_resource ||
        slot <= 0 || slot >= ACV_UI_CJK_SLOT || w == 0 || h == 0)
        return 0;

    AcvUiTexSlot* ts = &ui->tex[slot];
    if (ui->fence_seq > 0) {
        if (!acv_ui_wait_fence(ui, ui->fence_seq, 5000)) return 0;
    }
    if (ts->up)  { ts->up->lpVtbl->Release(ts->up);   ts->up = NULL; }
    if (ts->tex && !ts->is_external) { ts->tex->lpVtbl->Release(ts->tex); }
    ts->tex = (ID3D12Resource*)d3d12_resource;
    ts->w = w;
    ts->h = h;
    ts->row_pitch = 0;
    ts->in_use = 1;
    ts->dirty = 0;
    ts->state_is_srv = 1;
    ts->is_external = 1;

    D3D12_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&sv, 0, sizeof sv);
    sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE sh;
    ui->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->srv_heap, &sh);
    sh.ptr += (SIZE_T)slot * ui->srv_inc;
    ui->dev->lpVtbl->CreateShaderResourceView(ui->dev, ts->tex, &sv, sh);
    return slot;
}

int acv_ui_wait_idle(AcvUiDraw* ui)
{
    if (!ui || !ui->fence || ui->fence_seq == 0) return 1;
    if (acv_ui_wait_fence(ui, ui->fence_seq, 5000)) return 1;
    if (ui->dev && ui->dev->lpVtbl->GetDeviceRemovedReason(ui->dev) != S_OK) return 1;
    return 0;
}

void acv_ui_tex_free(AcvUiDraw* ui, int slot)
{
    if (!ui || slot <= 0 || slot >= ACV_UI_MAX_TEX) return;
    AcvUiTexSlot* ts = &ui->tex[slot];
    if (!ts->in_use && !ts->tex && !ts->up) return;
    if (!acv_ui_wait_idle(ui)) return;
    if (ts->up)  { ts->up->lpVtbl->Release(ts->up);   ts->up = NULL; }
    if (ts->tex && !ts->is_external) { ts->tex->lpVtbl->Release(ts->tex); }
    ts->tex = NULL;
    memset(ts, 0, sizeof *ts);
}

void acv_ui_image(AcvUiDraw* ui, int tex_id, float x, float y, float w, float h,
                  float u0, float v0, float u1, float v1, uint32_t tint_rgba)
{
    if (!ui || tex_id <= 0 || tex_id >= ACV_UI_MAX_TEX || !ui->tex[tex_id].in_use) return;
    float c[4];
    acv_ui_unpack_rgba(tint_rgba, c);
    acv_ui_push_quad_tex(ui, tex_id, x, y, x + w, y + h, u0, v0, u1, v1, c, c);
}

void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t rgba)
{
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    acv_ui_push_quad(ui, x, y, x + w, y + h,
                     ACV_UI_WHITE_U, ACV_UI_WHITE_V, ACV_UI_WHITE_U, ACV_UI_WHITE_V, c, c);
}

void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t top_rgba, uint32_t bot_rgba)
{
    float ct[4], cb[4];
    acv_ui_unpack_rgba(top_rgba, ct);
    acv_ui_unpack_rgba(bot_rgba, cb);
    acv_ui_push_quad(ui, x, y, x + w, y + h,
                     ACV_UI_WHITE_U, ACV_UI_WHITE_V, ACV_UI_WHITE_U, ACV_UI_WHITE_V, ct, cb);
}

void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t left_rgba, uint32_t right_rgba)
{
    if (!acv_ui_reserve_run(ui, 0, 6)) return;
    float cl[4], cr[4];
    acv_ui_unpack_rgba(left_rgba, cl);
    acv_ui_unpack_rgba(right_rgba, cr);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    const float x1 = x + w, y1 = y + h;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    out[0] = (AcvUiVert){ x,  y,  u, v, cl[0], cl[1], cl[2], cl[3] };
    out[1] = (AcvUiVert){ x1, y,  u, v, cr[0], cr[1], cr[2], cr[3] };
    out[2] = (AcvUiVert){ x1, y1, u, v, cr[0], cr[1], cr[2], cr[3] };
    out[3] = (AcvUiVert){ x,  y,  u, v, cl[0], cl[1], cl[2], cl[3] };
    out[4] = (AcvUiVert){ x1, y1, u, v, cr[0], cr[1], cr[2], cr[3] };
    out[5] = (AcvUiVert){ x,  y1, u, v, cl[0], cl[1], cl[2], cl[3] };
    ui->vert_n += 6;
}

void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                float x2, float y2, uint32_t rgba)
{
    if (!acv_ui_reserve_run(ui, 0, 3)) return;
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    out[0] = (AcvUiVert){ x0, y0, u, v, c[0], c[1], c[2], c[3] };
    out[1] = (AcvUiVert){ x1, y1, u, v, c[0], c[1], c[2], c[3] };
    out[2] = (AcvUiVert){ x2, y2, u, v, c[0], c[1], c[2], c[3] };
    ui->vert_n += 3;
}

void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                 float thickness, uint32_t rgba)
{
    if (!ui || thickness <= 0.0f) return;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f) return;
    /* 3-strip analytical anti-aliased line: solid core + 1.25px feathered alpha fringes. */
    if (!acv_ui_reserve_run(ui, 0, 18)) return;
    const float ux = -dy / len;
    const float uy =  dx / len;
    const float core_half = (thickness > 1.0f) ? (thickness * 0.5f - 0.35f) : (thickness * 0.35f);
    const float aa_half   = core_half + 1.25f;
    const float nx0 = ux * core_half, ny0 = uy * core_half;
    const float nx1 = ux * aa_half,   ny1 = uy * aa_half;
    float c[4];
    acv_ui_unpack_rgba(rgba, c);
    const float u = ACV_UI_WHITE_U, v = ACV_UI_WHITE_V;
    AcvUiVert* out = &ui->cpu_verts[ui->vert_n];
    /* Outer positive fringe (alpha 0 -> c[3]) */
    out[0]  = (AcvUiVert){ x0 + nx1, y0 + ny1, u, v, c[0], c[1], c[2], 0.0f };
    out[1]  = (AcvUiVert){ x1 + nx1, y1 + ny1, u, v, c[0], c[1], c[2], 0.0f };
    out[2]  = (AcvUiVert){ x1 + nx0, y1 + ny0, u, v, c[0], c[1], c[2], c[3] };
    out[3]  = (AcvUiVert){ x0 + nx1, y0 + ny1, u, v, c[0], c[1], c[2], 0.0f };
    out[4]  = (AcvUiVert){ x1 + nx0, y1 + ny0, u, v, c[0], c[1], c[2], c[3] };
    out[5]  = (AcvUiVert){ x0 + nx0, y0 + ny0, u, v, c[0], c[1], c[2], c[3] };
    /* Solid core */
    out[6]  = (AcvUiVert){ x0 + nx0, y0 + ny0, u, v, c[0], c[1], c[2], c[3] };
    out[7]  = (AcvUiVert){ x1 + nx0, y1 + ny0, u, v, c[0], c[1], c[2], c[3] };
    out[8]  = (AcvUiVert){ x1 - nx0, y1 - ny0, u, v, c[0], c[1], c[2], c[3] };
    out[9]  = (AcvUiVert){ x0 + nx0, y0 + ny0, u, v, c[0], c[1], c[2], c[3] };
    out[10] = (AcvUiVert){ x1 - nx0, y1 - ny0, u, v, c[0], c[1], c[2], c[3] };
    out[11] = (AcvUiVert){ x0 - nx0, y0 - ny0, u, v, c[0], c[1], c[2], c[3] };
    /* Outer negative fringe (c[3] -> alpha 0) */
    out[12] = (AcvUiVert){ x0 - nx0, y0 - ny0, u, v, c[0], c[1], c[2], c[3] };
    out[13] = (AcvUiVert){ x1 - nx0, y1 - ny0, u, v, c[0], c[1], c[2], c[3] };
    out[14] = (AcvUiVert){ x1 - nx1, y1 - ny1, u, v, c[0], c[1], c[2], 0.0f };
    out[15] = (AcvUiVert){ x0 - nx0, y0 - ny0, u, v, c[0], c[1], c[2], c[3] };
    out[16] = (AcvUiVert){ x1 - nx1, y1 - ny1, u, v, c[0], c[1], c[2], 0.0f };
    out[17] = (AcvUiVert){ x0 - nx1, y0 - ny1, u, v, c[0], c[1], c[2], 0.0f };
    ui->vert_n += 18;
}

void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h,
                   float thickness, uint32_t rgba)
{
    if (thickness <= 0.0f) return;
    acv_ui_rect(ui, x, y, w, thickness, rgba);
    acv_ui_rect(ui, x, y + h - thickness, w, thickness, rgba);
    acv_ui_rect(ui, x, y + thickness, thickness, h - 2.0f * thickness, rgba);
    acv_ui_rect(ui, x + w - thickness, y + thickness, thickness, h - 2.0f * thickness, rgba);
}

static int acv_glyph_index_cp(uint32_t cp)
{
    if (cp < (uint32_t)ACV_FONT_FIRST || cp >= (uint32_t)(ACV_FONT_FIRST + ACV_FONT_COUNT))
        cp = (uint32_t)'?';
    return (int)(cp - (uint32_t)ACV_FONT_FIRST);
}

static float acv_glyph_advance(int g, float scale)
{
    return ((float)g_acv_font_adv16[g] / 16.0f) * scale;
}

static void acv_push_glyph(AcvUiDraw* ui, int g, float cx, float y, float scale, const float c[4])
{
    if (g <= 0) return;
    const float cell_px = ((float)ACV_FONT_CELL / (float)ACV_FONT_INNER) * (float)ACV_FONT_H * scale;
    const float pad_px  = ((float)ACV_FONT_PAD  / (float)ACV_FONT_INNER) * (float)ACV_FONT_H * scale;
    const float xoff_px = ((float)g_acv_font_xoff16[g] / 16.0f) * scale;

    /* Snap glyph quad origin to integer pixels so stems stay sharp and evenly weighted. */
    const float gx0 = floorf(cx - xoff_px + 0.5f);
    const float gy0 = floorf(y - pad_px + 0.5f);
    const float gx1 = gx0 + cell_px;
    const float gy1 = gy0 + cell_px;

    const float tx = (float)((g % 16) * ACV_FONT_CELL);
    const float ty = (float)((g / 16) * ACV_FONT_CELL);
    const float u0 = (tx + 0.5f) / (float)ACV_UI_ATLAS_W;
    const float v0 = (ty + 0.5f) / (float)ACV_UI_ATLAS_H;
    const float u1 = (tx + (float)ACV_FONT_CELL - 0.5f) / (float)ACV_UI_ATLAS_W;
    const float v1 = (ty + (float)ACV_FONT_CELL - 0.5f) / (float)ACV_UI_ATLAS_H;
    acv_ui_push_quad(ui, gx0, gy0, gx1, gy1, u0, v0, u1, v1, c, c);
}

static void acv_push_cjk_glyph(AcvUiDraw* ui, const AcvCjkGlyph* gl, float cx, float y,
                               float scale, const float c[4])
{
    if (!gl || gl->slot == 0u) return;
    const float w_px = gl->draw_w16 * scale;
    const float h_px = gl->draw_h16 * scale;
    const float xoff = gl->xoff16 * scale;
    const float yoff = (h_px - 17.0f * scale) * 0.5f;

    const float gx0 = floorf(cx - xoff + 0.5f);
    const float gy0 = floorf(y - yoff + 0.5f);
    const float gx1 = gx0 + w_px;
    const float gy1 = gy0 + h_px;

    const float tx = (float)((gl->slot % ACV_CJK_COLS) * ACV_CJK_CELL);
    const float ty = (float)((gl->slot / ACV_CJK_COLS) * ACV_CJK_CELL);
    const float u0 = (tx + 0.5f) / (float)ACV_CJK_TEX_W;
    const float v0 = (ty + 0.5f) / (float)ACV_CJK_TEX_H;
    const float u1 = (tx + (float)ACV_CJK_CELL - 0.5f) / (float)ACV_CJK_TEX_W;
    const float v1 = (ty + (float)ACV_CJK_CELL - 0.5f) / (float)ACV_CJK_TEX_H;
    acv_ui_push_quad_tex(ui, ACV_UI_CJK_SLOT, gx0, gy0, gx1, gy1, u0, v0, u1, v1, c, c);
}

float acv_ui_text_width(const char* text, float scale)
{
    if (!text || scale <= 0.0f) return 0.0f;
    float w = 0.0f;
    const char* p = text;
    while (*p) {
        const uint32_t cp = acv_utf8_next(&p);
        if (cp < 0x80u) {
            w += acv_glyph_advance(acv_glyph_index_cp(cp), scale);
        } else {
            AcvCjkGlyph gl;
            if (acv_cjk_get_glyph(cp, &gl)) {
                w += gl.adv16 * scale;
            } else {
                w += acv_glyph_advance(acv_glyph_index_cp('?'), scale);
            }
        }
    }
    return w;
}

void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float scale, float max_w,
                         uint32_t rgba, const char* text)
{
    if (!ui || !text || scale <= 0.0f) return;
    float c[4];
    acv_ui_unpack_rgba(rgba, c);

    const float dot_adv = acv_glyph_advance(acv_glyph_index_cp('.'), scale);
    const float ellip_w = dot_adv * 3.0f;
    const int need_clip = (max_w > 0.0f && acv_ui_text_width(text, scale) > max_w + 0.5f);
    const float limit = need_clip ? (max_w > ellip_w ? (max_w - ellip_w) : max_w) : 0.0f;

    float cx = x;
    int clipped = 0;
    const char* p = text;
    while (*p) {
        const uint32_t cp = acv_utf8_next(&p);
        if (cp < 0x80u) {
            const int g = acv_glyph_index_cp(cp);
            const float adv = acv_glyph_advance(g, scale);
            if (need_clip && (cx + adv - x) > limit) {
                clipped = 1;
                break;
            }
            acv_push_glyph(ui, g, cx, y, scale, c);
            cx += adv;
        } else {
            AcvCjkGlyph gl;
            if (acv_cjk_get_glyph(cp, &gl)) {
                const float adv = gl.adv16 * scale;
                if (need_clip && (cx + adv - x) > limit) {
                    clipped = 1;
                    break;
                }
                acv_push_cjk_glyph(ui, &gl, cx, y, scale, c);
                cx += adv;
            } else {
                const int g = acv_glyph_index_cp('?');
                const float adv = acv_glyph_advance(g, scale);
                if (need_clip && (cx + adv - x) > limit) {
                    clipped = 1;
                    break;
                }
                acv_push_glyph(ui, g, cx, y, scale, c);
                cx += adv;
            }
        }
    }
    if (clipped && max_w > ellip_w) {
        int dg = acv_glyph_index_cp('.');
        for (int i = 0; i < 3; i++) {
            acv_push_glyph(ui, dg, cx, y, scale, c);
            cx += dot_adv;
        }
    }
}

static void acv_ui_sync_cjk_atlas(AcvUiDraw* ui)
{
    if (!ui || !ui->dev || !ui->srv_heap) return;
    int uses_cjk = 0;
    for (uint32_t ri = 0; ri < ui->run_n; ri++) {
        if (ui->runs[ri].tex_id == ACV_UI_CJK_SLOT) { uses_cjk = 1; break; }
    }
    if (!uses_cjk) return;

    const uint32_t ver = acv_cjk_version();
    if (ver == 0u) return;
    AcvUiTexSlot* ts = &ui->tex[ACV_UI_CJK_SLOT];
    if (ts->in_use && ui->cjk_uploaded_ver == ver) return;
    const uint8_t* rgba = acv_cjk_pixels();
    if (!rgba) return;

    const unsigned w = ACV_CJK_TEX_W;
    const unsigned h = ACV_CJK_TEX_H;
    const UINT row_pitch = ((w * 4u) + 255u) & ~255u;

    int first_alloc = 0;
    if (!ts->tex || !ts->up) {
        D3D12_HEAP_PROPERTIES hp;
        memset(&hp, 0, sizeof hp);
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td;
        memset(&td, 0, sizeof td);
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hp, D3D12_HEAP_FLAG_NONE, &td,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&ts->tex))) {
            return;
        }
        D3D12_HEAP_PROPERTIES hu;
        memset(&hu, 0, sizeof hu);
        hu.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = (UINT64)row_pitch * h;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ui->dev->lpVtbl->CreateCommittedResource(ui->dev, &hu, D3D12_HEAP_FLAG_NONE, &bd,
                D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource, (void**)&ts->up))) {
            ts->tex->lpVtbl->Release(ts->tex);
            ts->tex = NULL;
            return;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC sv;
        memset(&sv, 0, sizeof sv);
        sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sv.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE sh;
        ui->srv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->srv_heap, &sh);
        sh.ptr += (SIZE_T)ACV_UI_CJK_SLOT * ui->srv_inc;
        ui->dev->lpVtbl->CreateShaderResourceView(ui->dev, ts->tex, &sv, sh);
        ts->w = w;
        ts->h = h;
        ts->row_pitch = row_pitch;
        ts->state_is_srv = 0;
        ts->is_external = 0;
        first_alloc = 1;
    } else if (ui->fence_seq > 0) {
        if (!acv_ui_wait_fence(ui, ui->fence_seq, 5000)) return;
    }

    int min_row = 0;
    int max_row = ACV_CJK_ROWS - 1;
    if (!first_alloc && ui->cjk_uploaded_ver > 0u) {
        min_row = ACV_CJK_ROWS;
        max_row = -1;
        for (int r = 0; r < ACV_CJK_ROWS; ++r) {
            if (acv_cjk_row_version(r) > ui->cjk_uploaded_ver) {
                if (r < min_row) min_row = r;
                if (r > max_row) max_row = r;
            }
        }
        if (min_row > max_row) {
            ui->cjk_uploaded_ver = ver;
            return;
        }
    }

    const unsigned y0 = (unsigned)(min_row * ACV_CJK_CELL);
    const unsigned y1 = (unsigned)((max_row + 1) * ACV_CJK_CELL);
    void* mp = NULL;
    D3D12_RANGE nr = { 0, 0 };
    if (FAILED(ts->up->lpVtbl->Map(ts->up, 0, &nr, &mp)) || !mp) return;
    for (unsigned y = y0; y < y1; y++) {
        memcpy((uint8_t*)mp + (size_t)y * row_pitch,
               rgba + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }
    D3D12_RANGE wr = { (SIZE_T)y0 * row_pitch, (SIZE_T)y1 * row_pitch };
    ts->up->lpVtbl->Unmap(ts->up, 0, &wr);
    ts->dirty_y0 = y0;
    ts->dirty_y1 = y1;
    ts->in_use = 1;
    ts->dirty = 1;
    ui->cjk_uploaded_ver = ver;
}

void acv_ui_end_and_submit(AcvUiDraw* ui, void* back_buffer, unsigned index,
                           unsigned win_w, unsigned win_h)
{
    if (!ui || !back_buffer || ui->vert_n == 0 || !win_w || !win_h) return;
    acv_ui_sync_cjk_atlas(ui);
    const unsigned slot = index % ui->buf_count;
    if (!acv_ui_wait_fence(ui, ui->slot_fence[slot], 5000)) return;

    ID3D12Resource* bb = (ID3D12Resource*)back_buffer;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    ui->rtv_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(ui->rtv_heap, &rtv);
    rtv.ptr += (SIZE_T)slot * ui->rtv_inc;
    if (ui->rt_seen[slot] != bb) {
        ui->dev->lpVtbl->CreateRenderTargetView(ui->dev, bb, NULL, rtv);
        ui->rt_seen[slot] = bb;
    }

    AcvUiVert* dst = ui->vb_mapped + (size_t)slot * ACV_UI_MAX_VERTS;
    memcpy(dst, ui->cpu_verts, (size_t)ui->vert_n * sizeof(AcvUiVert));

    if (FAILED(ui->alloc[slot]->lpVtbl->Reset(ui->alloc[slot]))) return;
    if (FAILED(ui->cl->lpVtbl->Reset(ui->cl, ui->alloc[slot], NULL))) return;

    int uploading_font = 0;
    if (!ui->font_uploaded) {
        D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
        memset(&dloc, 0, sizeof dloc);
        memset(&sloc, 0, sizeof sloc);
        dloc.pResource = ui->font_tex;
        dloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        sloc.pResource = ui->font_up;
        sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sloc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM;
        sloc.PlacedFootprint.Footprint.Width = ACV_UI_ATLAS_W;
        sloc.PlacedFootprint.Footprint.Height = ACV_UI_ATLAS_H;
        sloc.PlacedFootprint.Footprint.Depth = 1;
        sloc.PlacedFootprint.Footprint.RowPitch = ACV_UI_ATLAS_W;
        ui->cl->lpVtbl->CopyTextureRegion(ui->cl, &dloc, 0, 0, 0, &sloc, NULL);

        D3D12_RESOURCE_BARRIER fb;
        memset(&fb, 0, sizeof fb);
        fb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        fb.Transition.pResource = ui->font_tex;
        fb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        fb.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        fb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &fb);
        uploading_font = 1;
    }

    int uploaded_tex[ACV_UI_MAX_TEX];
    int uploaded_tex_n = 0;
    for (int i = 1; i < ACV_UI_MAX_TEX; i++) {
        AcvUiTexSlot* ts = &ui->tex[i];
        if (!ts->in_use || !ts->dirty || !ts->tex || !ts->up) continue;
        if (ts->state_is_srv) {
            D3D12_RESOURCE_BARRIER tb;
            memset(&tb, 0, sizeof tb);
            tb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            tb.Transition.pResource = ts->tex;
            tb.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            tb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            tb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &tb);
        }
        D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
        memset(&dloc, 0, sizeof dloc);
        memset(&sloc, 0, sizeof sloc);
        dloc.pResource = ts->tex;
        dloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        sloc.pResource = ts->up;
        sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        sloc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sloc.PlacedFootprint.Footprint.Width = ts->w;
        sloc.PlacedFootprint.Footprint.Height = ts->h;
        sloc.PlacedFootprint.Footprint.Depth = 1;
        sloc.PlacedFootprint.Footprint.RowPitch = ts->row_pitch;
        if (ts->dirty_y1 > ts->dirty_y0 && (ts->dirty_y0 > 0u || ts->dirty_y1 < ts->h)) {
            D3D12_BOX box = { 0u, ts->dirty_y0, 0u, ts->w, ts->dirty_y1, 1u };
            ui->cl->lpVtbl->CopyTextureRegion(ui->cl, &dloc, 0, ts->dirty_y0, 0, &sloc, &box);
        } else {
            ui->cl->lpVtbl->CopyTextureRegion(ui->cl, &dloc, 0, 0, 0, &sloc, NULL);
        }
        ts->dirty_y0 = 0;
        ts->dirty_y1 = ts->h;

        D3D12_RESOURCE_BARRIER tb;
        memset(&tb, 0, sizeof tb);
        tb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        tb.Transition.pResource = ts->tex;
        tb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        tb.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        tb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &tb);
        uploaded_tex[uploaded_tex_n++] = i;
    }

    D3D12_RESOURCE_BARRIER br;
    memset(&br, 0, sizeof br);
    br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    br.Transition.pResource = bb;
    br.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    br.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);

    const unsigned fmt = rsx_d3d12_back_buffer_format();
    const int is_fp16 = (fmt == (unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT);
    ID3D12PipelineState* pso_sdf = is_fp16 ? ui->pso_fp16 : ui->pso_rgba8;
    ID3D12PipelineState* pso_tex = is_fp16 ? ui->pso_tex_fp16 : ui->pso_tex_rgba8;
    if (!pso_sdf) {
        br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);
        ui->cl->lpVtbl->Close(ui->cl);
        return;
    }
    float ui_scale = 1.0f;
    int srgb = 0;
    const int hdr = rsx_d3d12_hdr(&ui_scale, &srgb);
    const float cb[4] = {
        1.0f / (float)win_w,
        1.0f / (float)win_h,
        hdr ? ui_scale : 1.0f,
        hdr ? (srgb ? 2.0f : 1.0f) : 0.0f
    };

    const D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)win_w, (float)win_h, 0.0f, 1.0f };
    ui->cl->lpVtbl->OMSetRenderTargets(ui->cl, 1, &rtv, FALSE, NULL);
    ui->cl->lpVtbl->RSSetViewports(ui->cl, 1, &vp);
    ui->cl->lpVtbl->SetGraphicsRootSignature(ui->cl, ui->rs);
    ui->cl->lpVtbl->SetDescriptorHeaps(ui->cl, 1, &ui->srv_heap);
    ui->cl->lpVtbl->SetGraphicsRoot32BitConstants(ui->cl, 0, 4, cb, 0);

    D3D12_VERTEX_BUFFER_VIEW vbv;
    vbv.BufferLocation = ui->vb->lpVtbl->GetGPUVirtualAddress(ui->vb)
                       + (UINT64)slot * ACV_UI_MAX_VERTS * sizeof(AcvUiVert);
    vbv.SizeInBytes = ui->vert_n * (UINT)sizeof(AcvUiVert);
    vbv.StrideInBytes = (UINT)sizeof(AcvUiVert);
    ui->cl->lpVtbl->IASetVertexBuffers(ui->cl, 0, 1, &vbv);
    ui->cl->lpVtbl->IASetPrimitiveTopology(ui->cl, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D12_GPU_DESCRIPTOR_HANDLE gh_base;
    ui->srv_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(ui->srv_heap, &gh_base);

    ID3D12PipelineState* bound_pso = NULL;
    int bound_tex = -1;
    D3D12_RECT bound_sc = { -1, -1, -1, -1 };
    for (uint32_t ri = 0; ri < ui->run_n; ri++) {
        const AcvUiRun* run = &ui->runs[ri];
        if (run->count == 0 ||
            run->scissor.right <= run->scissor.left ||
            run->scissor.bottom <= run->scissor.top) continue;
        ID3D12PipelineState* want_pso = (run->tex_id > 0) ? pso_tex : pso_sdf;
        if (!want_pso) continue;
        if (want_pso != bound_pso) {
            ui->cl->lpVtbl->SetPipelineState(ui->cl, want_pso);
            bound_pso = want_pso;
        }
        if (run->tex_id != bound_tex) {
            D3D12_GPU_DESCRIPTOR_HANDLE gh = gh_base;
            gh.ptr += (UINT64)(unsigned)run->tex_id * ui->srv_inc;
            ui->cl->lpVtbl->SetGraphicsRootDescriptorTable(ui->cl, 1, gh);
            bound_tex = run->tex_id;
        }
        if (run->scissor.left != bound_sc.left || run->scissor.top != bound_sc.top ||
            run->scissor.right != bound_sc.right || run->scissor.bottom != bound_sc.bottom) {
            ui->cl->lpVtbl->RSSetScissorRects(ui->cl, 1, &run->scissor);
            bound_sc = run->scissor;
        }
        ui->cl->lpVtbl->DrawInstanced(ui->cl, run->count, 1, run->start, 0);
    }

    static int s_shot_frames = 0;
    static int s_shot_done = 0;
    static int s_trig_init = 0;
    static const char* s_trig_env = NULL;
    if (!s_trig_init) {
        s_trig_env = getenv("ACV_OVERLAY_SHOT_TRIGGER");
        s_trig_init = 1;
    }
    char trig_out[512];
    trig_out[0] = '\0';
    int is_trigger_shot = 0;
    if (s_trig_env && s_trig_env[0] && !hdr) {
        FILE* tf = fopen(s_trig_env, "rb");
        if (tf) {
            if (fgets(trig_out, (int)sizeof trig_out, tf)) {
                size_t len = strlen(trig_out);
                while (len > 0 && (trig_out[len - 1] == '\n' || trig_out[len - 1] == '\r' || trig_out[len - 1] == ' ')) {
                    trig_out[--len] = '\0';
                }
                if (len > 0) is_trigger_shot = 1;
            }
            fclose(tf);
            if (is_trigger_shot) {
                FILE* wf = fopen(s_trig_env, "wb");
                if (wf) fclose(wf);
            }
        }
    }
    const char* shot_path = is_trigger_shot ? trig_out : ((!s_shot_done) ? getenv("ACV_OVERLAY_SHOT_PATH") : NULL);
    ID3D12Resource* shot_rb = NULL;
    UINT shot_pitch = 0;
    DXGI_FORMAT shot_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (shot_path && shot_path[0] && !hdr && (is_trigger_shot || ++s_shot_frames >= 45)) {
        shot_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        {
            shot_pitch = ((win_w * 4u) + 255u) & ~255u;
            D3D12_HEAP_PROPERTIES rhp = { D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                          D3D12_MEMORY_POOL_UNKNOWN, 1, 1 };
            D3D12_RESOURCE_DESC rbd;
            memset(&rbd, 0, sizeof rbd);
            rbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rbd.Width = (UINT64)shot_pitch * (UINT64)win_h;
            rbd.Height = 1;
            rbd.DepthOrArraySize = 1;
            rbd.MipLevels = 1;
            rbd.SampleDesc.Count = 1;
            rbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (SUCCEEDED(ui->dev->lpVtbl->CreateCommittedResource(
                    ui->dev, &rhp, D3D12_HEAP_FLAG_NONE, &rbd,
                    D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&shot_rb)) && shot_rb) {
                br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                br.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);

                D3D12_TEXTURE_COPY_LOCATION dloc, sloc;
                memset(&dloc, 0, sizeof dloc);
                memset(&sloc, 0, sizeof sloc);
                dloc.pResource = shot_rb;
                dloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dloc.PlacedFootprint.Footprint.Format = shot_fmt;
                dloc.PlacedFootprint.Footprint.Width = win_w;
                dloc.PlacedFootprint.Footprint.Height = win_h;
                dloc.PlacedFootprint.Footprint.Depth = 1;
                dloc.PlacedFootprint.Footprint.RowPitch = shot_pitch;
                sloc.pResource = bb;
                sloc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                sloc.SubresourceIndex = 0;
                ui->cl->lpVtbl->CopyTextureRegion(ui->cl, &dloc, 0, 0, 0, &sloc, NULL);

                br.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
                ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);
            }
        }
    }
    if (!shot_rb) {
        br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        ui->cl->lpVtbl->ResourceBarrier(ui->cl, 1, &br);
    }

    if (SUCCEEDED(ui->cl->lpVtbl->Close(ui->cl))) {
        ID3D12CommandList* lists[1] = { (ID3D12CommandList*)ui->cl };
        rsx_d3d12_queue_lock();
        ui->queue->lpVtbl->ExecuteCommandLists(ui->queue, 1, lists);
        if (uploading_font) ui->font_uploaded = 1;
        for (int k = 0; k < uploaded_tex_n; k++) {
            int ti = uploaded_tex[k];
            ui->tex[ti].dirty = 0;
            ui->tex[ti].state_is_srv = 1;
        }
        const uint64_t next_seq = ui->fence_seq + 1;
        const int sig_ok = SUCCEEDED(ui->queue->lpVtbl->Signal(ui->queue, ui->fence, next_seq));
        rsx_d3d12_queue_unlock();
        if (sig_ok) {
            ui->fence_seq = next_seq;
            ui->slot_fence[slot] = next_seq;
        } else {
            ui->slot_fence[slot] = UINT64_MAX;
        }
        if (shot_rb) {
            int shot_ok = 0;
            int rb_safe_to_release = 0;
            if (sig_ok && acv_ui_wait_fence(ui, next_seq, 5000)) {
                rb_safe_to_release = 1;
                void* mapped = NULL;
                D3D12_RANGE rr = { 0, (SIZE_T)shot_pitch * (SIZE_T)win_h };
                if (SUCCEEDED(shot_rb->lpVtbl->Map(shot_rb, 0, &rr, &mapped)) && mapped) {
                    uint8_t* row = (uint8_t*)calloc(1, ((win_w * 3u) + 3u) & ~3u);
                    FILE* fp = row ? fopen(shot_path, "wb") : NULL;
                    if (fp && row) {
                        const uint32_t row_b = ((win_w * 3u) + 3u) & ~3u;
                        const uint32_t img_sz = row_b * win_h;
                        const uint32_t file_sz = 54u + img_sz;
                        uint8_t hdr_bmp[54];
                        memset(hdr_bmp, 0, sizeof hdr_bmp);
                        hdr_bmp[0] = 'B'; hdr_bmp[1] = 'M';
                        memcpy(hdr_bmp + 2, &file_sz, 4);
                        hdr_bmp[10] = 54; hdr_bmp[14] = 40;
                        memcpy(hdr_bmp + 18, &win_w, 4);
                        memcpy(hdr_bmp + 22, &win_h, 4);
                        hdr_bmp[26] = 1; hdr_bmp[28] = 24;
                        memcpy(hdr_bmp + 34, &img_sz, 4);
                        fwrite(hdr_bmp, 1, 54, fp);
                        const int is_bgra = (shot_fmt == DXGI_FORMAT_B8G8R8A8_UNORM);
                        for (int y = (int)win_h - 1; y >= 0; --y) {
                            const uint8_t* src = (const uint8_t*)mapped + (size_t)y * shot_pitch;
                            for (unsigned x = 0; x < win_w; ++x) {
                                const uint8_t* p = src + (size_t)x * 4u;
                                row[x * 3u + 0u] = is_bgra ? p[0] : p[2];
                                row[x * 3u + 1u] = p[1];
                                row[x * 3u + 2u] = is_bgra ? p[2] : p[0];
                            }
                            fwrite(row, 1, row_b, fp);
                        }
                        fclose(fp);
                        shot_ok = 1;
                        fprintf(stderr, "[acv-ui] wrote overlay shot: %s (%ux%u)\n", shot_path, win_w, win_h);
                        fflush(stderr);
                    } else if (fp) {
                        fclose(fp);
                    }
                    free(row);
                    D3D12_RANGE wr = { 0, 0 };
                    shot_rb->lpVtbl->Unmap(shot_rb, 0, &wr);
                }
            } else if (ui->dev && ui->dev->lpVtbl->GetDeviceRemovedReason(ui->dev) != S_OK) {
                rb_safe_to_release = 1;
            }
            if (rb_safe_to_release) {
                shot_rb->lpVtbl->Release(shot_rb);
            }
            if (shot_ok && !is_trigger_shot) s_shot_done = 1;
        }
    } else if (shot_rb) {
        shot_rb->lpVtbl->Release(shot_rb);
    }
}

#else
AcvUiDraw* acv_ui_create(void* d, void* q, unsigned n) { (void)d; (void)q; (void)n; return NULL; }
void acv_ui_destroy(AcvUiDraw* ui) { (void)ui; }
void acv_ui_begin(AcvUiDraw* ui, unsigned w, unsigned h) { (void)ui; (void)w; (void)h; }
void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t c)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)c; }
void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t t, uint32_t b)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)t; (void)b; }
void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t l, uint32_t r)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)l; (void)r; }
void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1, float x2, float y2, uint32_t c)
{ (void)ui; (void)x0; (void)y0; (void)x1; (void)y1; (void)x2; (void)y2; (void)c; }
void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1, float t, uint32_t c)
{ (void)ui; (void)x0; (void)y0; (void)x1; (void)y1; (void)t; (void)c; }
void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h, float t, uint32_t c)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; (void)t; (void)c; }
void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float s, float m, uint32_t c, const char* t)
{ (void)ui; (void)x; (void)y; (void)s; (void)m; (void)c; (void)t; }
float acv_ui_text_width(const char* t, float s) { return acv_cjk_measure_utf8(t, s); }
int acv_ui_tex_upload_rgba8(AcvUiDraw* ui, int s, unsigned w, unsigned h, const uint8_t* p)
{ (void)ui; (void)s; (void)w; (void)h; (void)p; return 0; }
int acv_ui_tex_bind_external_srv(AcvUiDraw* ui, int s, void* r, unsigned w, unsigned h)
{ (void)ui; (void)s; (void)r; (void)w; (void)h; return 0; }
int acv_ui_wait_idle(AcvUiDraw* ui) { (void)ui; return 1; }
void acv_ui_tex_free(AcvUiDraw* ui, int s) { (void)ui; (void)s; }
void acv_ui_image(AcvUiDraw* ui, int t, float x, float y, float w, float h,
                  float u0, float v0, float u1, float v1, uint32_t c)
{ (void)ui; (void)t; (void)x; (void)y; (void)w; (void)h; (void)u0; (void)v0; (void)u1; (void)v1; (void)c; }
void acv_ui_scissor_push(AcvUiDraw* ui, int x, int y, int w, int h)
{ (void)ui; (void)x; (void)y; (void)w; (void)h; }
void acv_ui_scissor_pop(AcvUiDraw* ui) { (void)ui; }
void acv_ui_end_and_submit(AcvUiDraw* ui, void* bb, unsigned i, unsigned w, unsigned h)
{ (void)ui; (void)bb; (void)i; (void)w; (void)h; }
#endif
