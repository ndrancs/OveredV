#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AcvAcPreviewD3D12 AcvAcPreviewD3D12;

typedef struct {
    float pos[3];
    float normal[3];
    float tangent[4];
    float uv[2];
    float uv1[2];
} AcvAcPreviewVertex;

typedef struct {
    uint32_t vertex_offset;
    uint32_t vertex_count;
    uint32_t index_offset;
    uint32_t index_count;
    uint32_t material_index;
} AcvAcPreviewSubmesh;

typedef struct {
    int32_t  diffuse_tex;
    int32_t  mask_tex;
    int32_t  normal_tex;
    int32_t  spec_tex;
    int32_t  decal_tex;
    uint32_t paint_rgba[6]; /* 0xRRGGBBAA: Main, Sub, Support, Joint, Optional, Glow */
    uint32_t extra_rgba;    /* 0xRRGGBBAA: Head zone 0 extra paint (0x808080FF default) */
    int      is_emissive;
} AcvAcPreviewMaterial;

typedef struct {
    uint32_t       width;
    uint32_t       height;
    const uint8_t* rgba;
} AcvAcPreviewTexture;

typedef struct {
    const AcvAcPreviewVertex*   vertices;
    uint32_t                    vertex_count;
    const uint32_t*             indices;
    uint32_t                    index_count;
    const AcvAcPreviewSubmesh*  submeshes;
    uint32_t                    submesh_count;
    const AcvAcPreviewMaterial* materials;
    uint32_t                    material_count;
    const AcvAcPreviewTexture*  textures;
    uint32_t                    texture_count;
    float                       full_bb_min[3];
    float                       full_bb_max[3];
    float                       bust_bb_min[3];
    float                       bust_bb_max[3];
    float                       head_center[3];
    float                       head_radius;
} AcvAcPreviewSceneDesc;

/* Render-thread lifecycle (shares rsx_d3d12_device() and rsx_d3d12_queue()). */
AcvAcPreviewD3D12* acv_ac_preview_create(void* device, void* queue, unsigned buffer_count);
void               acv_ac_preview_destroy(AcvAcPreviewD3D12* p);

/* Upload an assembled 3D AC scene onto the GPU (replaces any prior scene).
 * Returns 1 on success, 0 on failure. */
int  acv_ac_preview_upload_scene(AcvAcPreviewD3D12* p, const AcvAcPreviewSceneDesc* desc);
void acv_ac_preview_clear_scene(AcvAcPreviewD3D12* p);
int  acv_ac_preview_has_scene(const AcvAcPreviewD3D12* p);

/* Render requested offscreen views on the command queue (transitions targets back to
 * PIXEL_SHADER_RESOURCE before returning, ready for AcvUiDraw in the same frame). */
void acv_ac_preview_render(AcvAcPreviewD3D12* p, unsigned frame_index, float time_sec,
                           int render_head, int render_full);
void acv_ac_preview_set_head_yaw(AcvAcPreviewD3D12* p, float yaw_rad);

/* Obtain offscreen Texture2D resources for acv_ui_tex_bind_external_srv(). */
void* acv_ac_preview_head_resource(const AcvAcPreviewD3D12* p, unsigned* out_w, unsigned* out_h);
void* acv_ac_preview_full_resource(const AcvAcPreviewD3D12* p, unsigned* out_w, unsigned* out_h);

#ifdef __cplusplus
}
#endif
